/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/* Minimal WAV (RIFF) reader and writer for 16 and 24-bit integer PCM,
 * including WAVE_FORMAT_EXTENSIBLE, with the `pare` chunk (Spec 3.2, 10.3). */
#ifndef PARE_WAV_H
#define PARE_WAV_H

#include <stdint.h>
#include <stdio.h>

#include "pare.h"

typedef struct wav_chunk {
    char id[4];
    uint32_t size;
    uint8_t *data;
    int after_data;     /* 1 if the chunk came after the data chunk */
} wav_chunk;

typedef struct wav_reader {
    FILE *f;
    uint8_t *fmt;
    uint32_t fmt_size;
    unsigned format_tag;      /* 1 = PCM, 0xFFFE = extensible */
    unsigned channels;
    uint32_t sample_rate;
    unsigned bits;            /* container bits per sample: 16 or 24 */
    unsigned valid_bits;      /* from the extensible header, else = bits */
    uint32_t channel_mask;    /* 0 if not given */
    uint64_t frames;
    uint64_t data_offset;
    uint64_t data_size;
    int data_truncated;       /* the data chunk was cut short */
    wav_chunk *chunks;        /* other chunks, in file order */
    size_t chunk_count;
    int has_pare;
    pare_chunk pare;
    unsigned dropped_checksum_chunks;
    uint64_t frames_read;
    uint8_t *io;              /* read buffer */
    size_t io_cap;
} wav_reader;

/* Returns 0 on success; on failure writes a message to err. */
int wav_open_read(wav_reader *r, const char *path, char *err, size_t errlen);
/* Reads up to `frames` frames, interleaved, sign-extended. Returns the
 * number of frames read; fewer than asked means the end of the data. */
size_t wav_read_frames(wav_reader *r, int32_t *out, size_t frames);
void wav_close_read(wav_reader *r);

typedef struct wav_writer {
    FILE *f;
    unsigned channels;
    unsigned bits;
    uint64_t frames_expected;
    uint64_t frames_written;
    int64_t pare_offset;      /* file offset of the `pare` payload, or -1 */
    const wav_chunk *post;
    size_t post_count;
    uint8_t *io;
    size_t io_cap;
} wav_writer;

/* Opens the file and writes everything up to the start of the sample data.
 * The `pare` chunk (if with_pare) is written as a placeholder and filled
 * in by wav_close_write. Chunks with after_data = 0 are written before the
 * data, the others after it. */
int wav_open_write(wav_writer *w, const char *path, const uint8_t *fmt, uint32_t fmt_size,
                   unsigned channels, unsigned bits, uint64_t frames,
                   const wav_chunk *chunks, size_t chunk_count, int with_pare,
                   char *err, size_t errlen);
int wav_write_frames(wav_writer *w, const int32_t *in, size_t frames);
/* Writes the chunks after the data and fills the `pare` chunk (may be NULL
 * if the writer has none). Returns 0 on success. */
int wav_close_write(wav_writer *w, const pare_chunk *pare, char *err, size_t errlen);
/* Closes without finishing (after an error). */
void wav_abort_write(wav_writer *w);

#endif /* PARE_WAV_H */
