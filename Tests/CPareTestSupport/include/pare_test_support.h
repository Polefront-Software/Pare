/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/*
 * Test support for Pare: generated test signals and determinism vectors.
 *
 * The generators use only integer arithmetic, +, -, *, / on binary64 and
 * the Pare cosine table, so they give the same samples on every platform.
 * That makes the determinism vectors checkable everywhere.
 */
#ifndef PARE_TEST_SUPPORT_H
#define PARE_TEST_SUPPORT_H

#include <stddef.h>
#include <stdint.h>

#include "pare.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum pts_signal {
    PTS_SILENCE = 0,
    PTS_DC,             /* constant value level * full scale */
    PTS_WHITE,          /* white noise, standard deviation level * full scale */
    PTS_PINK,           /* pink noise (Voss-McCartney), about level * full scale RMS */
    PTS_SINE,           /* sine of amplitude level * full scale at freq Hz */
    PTS_SWEEP,          /* linear sweep 20 Hz to 20 kHz (or 0.45 fs), amplitude level */
    PTS_IMPULSES,       /* zeros with impulses of height level * full scale, 10 per second */
    PTS_SQUARE_FS,      /* full-scale square wave at freq Hz (clipping guard) */
    PTS_CLIPPED_NOISE,  /* white noise of deviation level * full scale, clipped */
    PTS_FADE,           /* noise and tone from full scale fading to silence */
    PTS_MIX,            /* tones with overtones, pink noise and drum-like transients */
    PTS_SIGNAL_COUNT
} pts_signal;

typedef struct pts_params {
    pts_signal kind;
    double level;
    uint32_t freq;
    uint64_t seed;
} pts_params;

const char *pts_signal_name(pts_signal kind);
int pts_signal_parse(const char *name, pts_signal *out);

/* Fill out (interleaved, frames * channels) with a generated signal.
 * Returns 0 on success. */
int pts_generate(const pts_params *p, unsigned bits, uint32_t sample_rate,
                 unsigned channels, size_t frames, int32_t *out);

/* Result of one run of the encoder over a whole buffer. */
typedef struct pts_run {
    int32_t *processed;        /* frames * channels */
    int32_t *correction;
    uint8_t *bits_removed;     /* blocks * channels, block order */
    uint8_t *b1;               /* b after the depth and busy guards */
    uint8_t *limit;
    uint16_t *clips;
    size_t blocks;
    uint8_t digest_original[32];
    uint8_t digest_processed[32];
    pare_chunk chunk_processed;
    pare_chunk chunk_correction;
} pts_run;

/* Run the encoder. write_piece > 0 feeds the input in pieces of that many
 * frames (with a varying pattern), 0 feeds it in one call. Returns a
 * pare_status. */
pare_status pts_encode(const pare_config *cfg, unsigned bits, uint32_t sample_rate,
                       unsigned channels, const int32_t *in, size_t frames,
                       size_t write_piece, pts_run *out);
void pts_run_free(pts_run *run);

/* Determinism vectors (Spec 14.3). Each line is
 *   name preset mode processed_sha256 b_list_sha256 average_b
 * plus lines for the table hash and the window energies. */
size_t pts_vector_line_count(void);
/* Writes line `index` (without newline) to out. Returns 0 on success. */
int pts_vector_line(size_t index, char *out, size_t capacity);

void pts_hex(const uint8_t *data, size_t size, char *out);

#ifdef __cplusplus
}
#endif

#endif /* PARE_TEST_SUPPORT_H */
