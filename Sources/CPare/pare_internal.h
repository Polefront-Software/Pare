/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/* Internal declarations of the Pare core. Not part of the public API. */
#ifndef PARE_INTERNAL_H
#define PARE_INTERNAL_H

#include "pare.h"

#include <float.h>

/* Spec 11.2: binary64 with round to nearest-even, no extended precision. */
#if FLT_EVAL_METHOD != 0
#error "Pare needs FLT_EVAL_METHOD == 0 (no x87 extended precision; use SSE2 on x86)"
#endif
#if DBL_MANT_DIG != 53
#error "Pare needs IEEE 754 binary64 doubles"
#endif

#define PARE_COSTAB_SIZE 16384

extern const double pare_costab[PARE_COSTAB_SIZE];
extern const char pare_costab_sha256_hex[65];

/* One FFT size with its window, twiddles and band limits (Spec 5.3 to 5.5). */
typedef struct pare_fft_plan {
    unsigned n;            /* FFT size */
    unsigned log2n;
    unsigned smooth;       /* s, odd */
    unsigned lo, hi;       /* searched centre bins, lo > hi means none */
    unsigned positions;    /* number of analyses per block */
    int offsets[16];       /* centre offsets from the block start */
    double window_energy;  /* W = sum of w[i]^2 */
    double *window;        /* n values */
    double *tw_re;         /* n/2 values: cos(2 pi m / n) */
    double *tw_im;         /* n/2 values: -sin(2 pi m / n) */
    uint32_t *bitrev;      /* n values */
} pare_fft_plan;

/* The three analyses of one sample rate. */
typedef struct pare_analysis {
    unsigned k;
    pare_fft_plan plans[3];  /* long, medium, short */
    int reach_before;        /* frames needed before the block start */
    int reach_after;         /* frames needed after the block end */
    double *re, *im;         /* scratch, largest n */
    double *power;           /* scratch, largest n/2 + 1 */
} pare_analysis;

pare_status pare_analysis_init(pare_analysis *a, uint32_t sample_rate, uint32_t f_hi);
void pare_analysis_free(pare_analysis *a);

/* Frame accessor for the analysis: returns sample `frame` of the channel,
 * 0 outside the file. `base` points at frame `base_frame`; frames
 * [valid_from, valid_to) are readable. */
typedef struct pare_frames {
    const int32_t *base;
    int64_t base_frame;
    int64_t valid_from;
    int64_t valid_to;
} pare_frames;

/* Noise floor F of one block of one channel (Spec 5.6). */
double pare_noise_floor(pare_analysis *a, const pare_frames *src, int64_t block_start);

/* Normative FFT (Spec 5.7), in place on re/im of size plan->n. The input
 * must already be in bit-reversed order. */
void pare_fft(const pare_fft_plan *plan, double *re, double *im);

/* Band limits (Spec 5.5). Returns 0 and sets lo > hi if empty. */
void pare_band_limits(unsigned n, unsigned smooth, uint32_t sample_rate, uint32_t f_hi,
                      unsigned *lo, unsigned *hi);

/* Round one sample (Spec 6.3) with the clipping guard (6.4), integer
 * arithmetic only. q = floor(x / 2^b) is computed on an offset value, so no
 * right shift of a negative number is needed (that is implementation-
 * defined in C). *clipped is set to 1 when the guard fires. */
static inline int32_t pare_round_inline(int32_t x, unsigned b, unsigned bit_depth, int *clipped)
{
    const int64_t delta = (int64_t)1 << b;
    const int64_t x_max = ((int64_t)1 << (bit_depth - 1u)) - 1;
    const uint64_t offset = (uint64_t)1 << 40;   /* a multiple of every delta */
    int64_t q, rm, y;

    *clipped = 0;
    if (b == 0)
        return x;
    q = (int64_t)(((uint64_t)((int64_t)x + (int64_t)offset)) >> b) - (int64_t)(offset >> b);
    rm = (int64_t)x - q * delta;
    if (rm > delta / 2 || (rm == delta / 2 && (q & 1)))
        q = q + 1;
    y = q * delta;
    if (y > x_max) {
        y = y - delta;
        *clipped = 1;
    }
    return (int32_t)y;
}

/* Floating-point contraction check (11.2), defined in pare_analysis.c. */
int pare_fp_contract_is_off(void);

#endif /* PARE_INTERNAL_H */
