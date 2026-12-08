/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/*
 * Pare: a clean-room audio preprocessor for lossless codecs.
 *
 * Pare splits audio into blocks of 512 frames. For each block and channel
 * it finds the quietest smoothed level of the spectrum in the band and
 * rounds the samples to a step 2^b, so the low b bits are zero and a
 * lossless codec (FLAC with a block size of 512) stores them almost for
 * free. Original minus processed is the correction signal; processed plus
 * correction gives back the original, bit for bit.
 *
 * The behaviour is defined in Docs/Spec.md (version 1). Section numbers in
 * comments refer to that document.
 *
 * All samples cross the API as signed 32-bit integers in the range of the
 * stated bit depth (16 or 24), interleaved frame by frame, channel 0 first.
 */
#ifndef PARE_H
#define PARE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PARE_SPEC_VERSION 1
#define PARE_BLOCK_FRAMES 512
#define PARE_MAX_CHANNELS 8
#define PARE_MIN_RATE 32000u
#define PARE_MAX_RATE 384000u
#define PARE_CHUNK_SIZE 96

/* Status codes. Stable numbers; text from pare_status_string(). */
typedef enum pare_status {
    PARE_OK = 0,
    PARE_ERR_ARGUMENT = 1,       /* a null pointer or a value out of range */
    PARE_ERR_BIT_DEPTH = 2,      /* only 16 and 24 bit are supported */
    PARE_ERR_SAMPLE_RATE = 3,    /* outside 32000 ... 384000 Hz */
    PARE_ERR_CHANNELS = 4,       /* outside 1 ... 8 */
    PARE_ERR_MEMORY = 5,
    PARE_ERR_STATE = 6,          /* for example a write after finish */
    PARE_ERR_SELF_CHECK = 7,     /* table checksum or floating-point check failed */
    PARE_ERR_SAMPLE_RANGE = 8,   /* a sample outside the range of the bit depth */
    PARE_ERR_MISMATCH = 9,       /* files or hashes do not belong together */
    PARE_ERR_FORMAT = 10         /* a malformed `pare` chunk */
} pare_status;

const char *pare_status_string(pare_status status);

/* Quality presets (Spec 9). Numbers match the `pare` chunk field. */
typedef enum pare_preset {
    PARE_PRESET_HIGH = 0,
    PARE_PRESET_STANDARD = 1,
    PARE_PRESET_PORTABLE = 2,
    PARE_PRESET_CUSTOM = 255
} pare_preset;

/* Channel modes (Spec 8). Numbers match the `pare` chunk field. */
typedef enum pare_channel_mode {
    PARE_CHANNELS_INDEPENDENT = 0,
    PARE_CHANNELS_LINKED = 1
} pare_channel_mode;

/* Parameters of one run (Spec 9.1). */
typedef struct pare_config {
    pare_preset preset;             /* reported in the `pare` chunk only */
    double gain;                    /* g = 10^(-m/10), finite and > 0 */
    uint32_t f_hi;                  /* top of the searched band in Hz, > 20 */
    uint8_t guard_bits;             /* G, at least 1 */
    uint8_t error_allowance;        /* R, at least 1 */
    pare_channel_mode channel_mode;
} pare_config;

/* Fill *out with the values of a preset. PARE_PRESET_CUSTOM is refused. */
pare_status pare_config_preset(pare_preset preset, pare_config *out);

/* Check a configuration for valid values. */
pare_status pare_config_validate(const pare_config *config);

/* What set the final number of bits for a block and channel. */
typedef enum pare_limit {
    PARE_LIMIT_SILENT = 0,   /* digital silence */
    PARE_LIMIT_FLOOR = 1,    /* the noise floor and margin (6.2) */
    PARE_LIMIT_DEPTH = 2,    /* depth limit d - G (7.1) */
    PARE_LIMIT_BUSY = 3,     /* busy-signal guard (7.2) */
    PARE_LIMIT_CHECK = 4,    /* realised-error check lowered b (7.3) */
    PARE_LIMIT_LINKED = 5    /* another channel set the shared b (8.2) */
} pare_limit;

/* Statistics for one block and one channel (Spec 7.4, 7.7 and 14.4). */
typedef struct pare_block_info {
    uint64_t block_index;
    uint64_t first_frame;
    uint32_t frames;            /* N: 512, or fewer in the last block */
    uint32_t channel;
    double noise_floor;         /* F in LSB^2 */
    uint8_t b0;                 /* from the floor (6.2) */
    uint8_t b1;                 /* after the depth and busy guards */
    uint8_t bits_removed;       /* the final b */
    uint8_t input_zero_bits;    /* z: zero low bits already in the input (d if silent) */
    uint8_t silent;             /* 1 if every sample is 0 */
    uint8_t limit;              /* a pare_limit value */
    uint16_t clip_guard_count;  /* samples changed by the clipping guard (6.4) */
} pare_block_info;

typedef void (*pare_block_callback)(void *user, const pare_block_info *info);

/* ---- Encoder (streaming) ---------------------------------------------
 *
 * Write input with pare_encoder_write, then call pare_encoder_finish once
 * at the end of the input. Processed and correction samples become
 * available block by block; take them with pare_encoder_read. A block is
 * processed as soon as enough look-ahead has arrived (Spec 5.4), so the
 * memory use does not grow with the file length as long as the caller
 * reads the output.
 */
typedef struct pare_encoder pare_encoder;
struct pare_chunk;

pare_status pare_encoder_create(const pare_config *config, unsigned bit_depth,
                                uint32_t sample_rate, unsigned channels,
                                pare_encoder **out);
void pare_encoder_destroy(pare_encoder *encoder);

/* Called once per block and channel, in block order, as blocks are done. */
void pare_encoder_set_block_callback(pare_encoder *encoder,
                                     pare_block_callback callback, void *user);

pare_status pare_encoder_write(pare_encoder *encoder, const int32_t *interleaved,
                               size_t frames);
pare_status pare_encoder_finish(pare_encoder *encoder);

/* Frames ready to read. */
size_t pare_encoder_available(const pare_encoder *encoder);

/* Copy up to max_frames ready frames. Either output may be NULL.
 * Returns the number of frames copied. */
size_t pare_encoder_read(pare_encoder *encoder, int32_t *processed,
                         int32_t *correction, size_t max_frames);

/* After finish: SHA-256 of the original and the processed PCM (Spec 10.3). */
pare_status pare_encoder_digests(const pare_encoder *encoder,
                                 uint8_t original[32], uint8_t processed[32]);

/* Frames written so far. */
uint64_t pare_encoder_frames(const pare_encoder *encoder);

/* Fill a `pare` chunk for this run. role: 0 = processed, 1 = correction.
 * Valid after finish. */
pare_status pare_encoder_chunk(const pare_encoder *encoder, uint8_t role,
                               struct pare_chunk *out);

/* ---- Restore (Spec 10.4) ---------------------------------------------- */

/* out[i] = processed[i] + correction[i] for `samples` samples, with a
 * range check for the bit depth. out may equal processed or correction.
 * Returns PARE_ERR_SAMPLE_RANGE if a result does not fit. */
pare_status pare_restore_samples(const int32_t *processed, const int32_t *correction,
                                 size_t samples, unsigned bit_depth, int32_t *out);

/* ---- The `pare` chunk (Spec 10.3) ------------------------------------- */

typedef struct pare_chunk {
    uint16_t version;
    uint8_t role;               /* 0 = processed, 1 = correction */
    uint8_t preset;
    uint8_t channel_mode;
    double gain;
    uint32_t f_hi;
    uint8_t guard_bits;
    uint8_t error_allowance;
    uint64_t frames;
    uint8_t original_sha256[32];
    uint8_t processed_sha256[32];
} pare_chunk;

void pare_chunk_encode(const pare_chunk *chunk, uint8_t out[PARE_CHUNK_SIZE]);
pare_status pare_chunk_decode(const uint8_t *data, size_t size, pare_chunk *out);

/* Write the chunk as Vorbis comments for FLAC ("KEY=value", one per line,
 * each line ending in '\n'). Returns the length needed without the final
 * NUL; writes at most capacity bytes including the NUL. */
size_t pare_chunk_format_vorbis(const pare_chunk *chunk, char *out, size_t capacity);

/* ---- SHA-256 and PCM hashing ------------------------------------------ */

typedef struct pare_sha256 {
    uint32_t state[8];
    uint64_t length;
    uint8_t buffer[64];
    uint32_t used;
} pare_sha256;

void pare_sha256_init(pare_sha256 *ctx);
void pare_sha256_update(pare_sha256 *ctx, const void *data, size_t size);
void pare_sha256_final(pare_sha256 *ctx, uint8_t digest[32]);

/* Hash samples as little-endian signed integers of bit_depth/8 bytes. */
void pare_sha256_update_pcm(pare_sha256 *ctx, const int32_t *samples, size_t count,
                            unsigned bit_depth);

/* ---- Checks and building blocks (exposed for tests) ------------------- */

/* Checks the cosine table checksum and that floating-point contraction is
 * off in the analysis code. pare_encoder_create calls it too. */
pare_status pare_self_check(void);

/* Sample-rate scale factor k (Spec 5.2); 0 if the rate is not supported. */
unsigned pare_rate_factor(uint32_t sample_rate);

/* Number of bits needed to write v (Spec 7.2). */
unsigned pare_bitlen(uint32_t v);

/* Round one sample to a multiple of 2^b, ties to even, with the clipping
 * guard (Spec 6.3, 6.4). *clipped is set to 1 if the guard fired. */
int32_t pare_round_sample(int32_t x, unsigned b, unsigned bit_depth, int *clipped);

/* Largest b in 0 ... bit_depth with 4^b <= (floor * gain) * 12 (Spec 6.2). */
unsigned pare_bits_from_floor(double noise_floor, double gain, unsigned bit_depth);

#ifdef __cplusplus
}
#endif

#endif /* PARE_H */
