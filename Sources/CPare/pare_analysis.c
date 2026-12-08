/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/*
 * Analysis: sample-rate factor, band limits, Hann window, the normative
 * FFT and the noise floor (Spec 5 and 11).
 *
 * Determinism (Spec 11.2): only +, -, *, / and comparisons on binary64,
 * every expression evaluated as written, no fused multiply-add, sums in
 * the order the spec gives. Build with -ffp-contract=off as well.
 */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

#include "pare_internal.h"

#include <stdlib.h>
#include <string.h>

unsigned pare_rate_factor(uint32_t sample_rate)
{
    /* Spec 5.2: thresholds 1.5 * 44100 * 2^i, integer comparisons only. */
    if (sample_rate < PARE_MIN_RATE || sample_rate > PARE_MAX_RATE)
        return 0;
    if (sample_rate < 66150u)
        return 1;
    if (sample_rate < 132300u)
        return 2;
    if (sample_rate < 264600u)
        return 4;
    return 8;
}

void pare_band_limits(unsigned n, unsigned smooth, uint32_t sample_rate, uint32_t f_hi,
                      unsigned *lo, unsigned *hi)
{
    /* Spec 5.5, integer arithmetic only. */
    uint64_t r = (smooth - 1u) / 2u;
    uint64_t fs = sample_rate;
    uint64_t lo_hz = (20u * (uint64_t)n + fs - 1u) / fs;          /* ceil */
    uint64_t lo_min = 2u + r;
    uint64_t hi_hz = ((uint64_t)f_hi * (uint64_t)n) / fs;         /* floor */
    uint64_t hi_max = (uint64_t)n / 2u - 1u - r;
    uint64_t l = lo_hz > lo_min ? lo_hz : lo_min;
    uint64_t h = hi_hz < hi_max ? hi_hz : hi_max;
    if (l > h) {
        /* No bins: mark as empty (Spec-questions.md, Q2). */
        *lo = 1u;
        *hi = 0u;
        return;
    }
    *lo = (unsigned)l;
    *hi = (unsigned)h;
}

static unsigned log2_exact(unsigned n)
{
    unsigned b = 0;
    while ((1u << b) < n)
        b++;
    return b;
}

static void plan_free(pare_fft_plan *p)
{
    free(p->window);
    free(p->tw_re);
    free(p->tw_im);
    free(p->bitrev);
    memset(p, 0, sizeof(*p));
}

static pare_status plan_init(pare_fft_plan *p, unsigned n, unsigned smooth,
                             uint32_t sample_rate, uint32_t f_hi)
{
    unsigned i, step = PARE_COSTAB_SIZE / n;
    double energy = 0.0;

    memset(p, 0, sizeof(*p));
    p->n = n;
    p->log2n = log2_exact(n);
    p->smooth = smooth;
    pare_band_limits(n, smooth, sample_rate, f_hi, &p->lo, &p->hi);

    /* Positions (Spec 5.4). */
    if (n > PARE_BLOCK_FRAMES) {
        p->positions = 1;
        p->offsets[0] = PARE_BLOCK_FRAMES / 2;
    } else {
        unsigned h, count = 2u * PARE_BLOCK_FRAMES / n + 1u;
        p->positions = count;
        for (h = 0; h < count; h++)
            p->offsets[h] = (int)(h * (n / 2u));
    }

    p->window = malloc(sizeof(double) * n);
    p->tw_re = malloc(sizeof(double) * (n / 2u));
    p->tw_im = malloc(sizeof(double) * (n / 2u));
    p->bitrev = malloc(sizeof(uint32_t) * n);
    if (!p->window || !p->tw_re || !p->tw_im || !p->bitrev) {
        plan_free(p);
        return PARE_ERR_MEMORY;
    }

    /* Periodic Hann window from the table (Spec 11.3):
     * w[i] = 0.5 - 0.5 * cos(2 pi i / n). 0.5 * cos is exact. */
    for (i = 0; i < n; i++)
        p->window[i] = 0.5 - 0.5 * pare_costab[i * step];

    /* W = sum of w[i]^2 in increasing i, each square rounded. */
    for (i = 0; i < n; i++) {
        double sq = p->window[i] * p->window[i];
        energy = energy + sq;
    }
    p->window_energy = energy;

    /* Twiddles (Spec 5.7 and 11.3): (cos(2 pi m/n), -sin(2 pi m/n)), with
     * sin(2 pi m/n) = cos(2 pi (m - n/4)/n), index wrapped modulo 16384. */
    for (i = 0; i < n / 2u; i++) {
        unsigned c = i * step;
        unsigned s = (c + PARE_COSTAB_SIZE - PARE_COSTAB_SIZE / 4u) % PARE_COSTAB_SIZE;
        p->tw_re[i] = pare_costab[c];
        p->tw_im[i] = -pare_costab[s];
    }

    for (i = 0; i < n; i++) {
        uint32_t r = 0, v = i;
        unsigned b;
        for (b = 0; b < p->log2n; b++) {
            r = (r << 1) | (v & 1u);
            v >>= 1;
        }
        p->bitrev[i] = r;
    }
    return PARE_OK;
}

pare_status pare_analysis_init(pare_analysis *a, uint32_t sample_rate, uint32_t f_hi)
{
    static const unsigned base_size[3] = { 2048u, 512u, 128u };
    static const unsigned smooth[3] = { 5u, 3u, 3u };
    unsigned i, j, max_n = 0;
    int before = 0, after = 0;

    memset(a, 0, sizeof(*a));
    a->k = pare_rate_factor(sample_rate);
    if (a->k == 0)
        return PARE_ERR_SAMPLE_RATE;

    for (i = 0; i < 3; i++) {
        unsigned n = base_size[i] * a->k;
        pare_status st = plan_init(&a->plans[i], n, smooth[i], sample_rate, f_hi);
        if (st != PARE_OK) {
            pare_analysis_free(a);
            return st;
        }
        if (n > max_n)
            max_n = n;
        for (j = 0; j < a->plans[i].positions; j++) {
            int start = a->plans[i].offsets[j] - (int)(n / 2u);
            int end = a->plans[i].offsets[j] + (int)(n / 2u);  /* exclusive */
            if (-start > before)
                before = -start;
            if (end - PARE_BLOCK_FRAMES > after)
                after = end - PARE_BLOCK_FRAMES;
        }
    }
    a->reach_before = before;
    a->reach_after = after;

    a->re = malloc(sizeof(double) * max_n);
    a->im = malloc(sizeof(double) * max_n);
    a->power = malloc(sizeof(double) * (max_n / 2u + 1u));
    if (!a->re || !a->im || !a->power) {
        pare_analysis_free(a);
        return PARE_ERR_MEMORY;
    }
    return PARE_OK;
}

void pare_analysis_free(pare_analysis *a)
{
    unsigned i;
    for (i = 0; i < 3; i++)
        plan_free(&a->plans[i]);
    free(a->re);
    free(a->im);
    free(a->power);
    a->re = a->im = a->power = NULL;
}

void pare_fft(const pare_fft_plan *plan, double *re, double *im)
{
    /* Spec 5.7: radix-2 decimation in time, stages len = 2, 4, ..., n. */
    const unsigned n = plan->n;
    unsigned len;
    for (len = 2; len <= n; len <<= 1) {
        const unsigned half = len / 2u;
        const unsigned step = n / len;
        unsigned g;
        for (g = 0; g < n; g += len) {
            unsigned t;
            for (t = 0; t < half; t++) {
                const double wr = plan->tw_re[t * step];
                const double wi = plan->tw_im[t * step];
                const unsigned top = g + t;
                const unsigned bot = g + t + half;
                const double br = re[bot];
                const double bi = im[bot];
                const double p1 = wr * br;
                const double p2 = wi * bi;
                const double p3 = wr * bi;
                const double p4 = wi * br;
                const double tr = p1 - p2;
                const double ti = p3 + p4;
                const double ar = re[top];
                const double ai = im[top];
                re[bot] = ar - tr;
                im[bot] = ai - ti;
                re[top] = ar + tr;
                im[top] = ai + ti;
            }
        }
    }
}

static inline int32_t frame_value(const pare_frames *src, int64_t f)
{
    if (f < src->valid_from || f >= src->valid_to)
        return 0;
    return src->base[f - src->base_frame];
}

double pare_noise_floor(pare_analysis *a, const pare_frames *src, int64_t block_start)
{
    double floor_value = 0.0;
    int have_floor = 0;
    unsigned pi;

    for (pi = 0; pi < 3; pi++) {
        const pare_fft_plan *p = &a->plans[pi];
        const unsigned n = p->n;
        const unsigned r = (p->smooth - 1u) / 2u;
        const double s = (double)p->smooth;
        unsigned pos;

        if (p->lo > p->hi)
            continue;

        for (pos = 0; pos < p->positions; pos++) {
            const int64_t start = block_start + p->offsets[pos] - (int64_t)(n / 2u);
            double best = 0.0, level;
            unsigned i, q;

            /* Windowed frame in bit-reversed order (Spec 5.6 step 1, 5.7 step 1). */
            for (i = 0; i < n; i++) {
                const double x = (double)frame_value(src, start + (int64_t)i);
                const uint32_t dst = p->bitrev[i];
                a->re[dst] = x * p->window[i];
                a->im[dst] = 0.0;
            }
            pare_fft(p, a->re, a->im);

            /* Power per bin (step 3), only where the smoothing needs it. */
            for (q = p->lo - r; q <= p->hi + r; q++) {
                const double rr = a->re[q] * a->re[q];
                const double ii = a->im[q] * a->im[q];
                a->power[q] = rr + ii;
            }

            /* Smoothed power and its minimum (steps 4 and 5). */
            for (q = p->lo; q <= p->hi; q++) {
                double sum = 0.0, smoothed;
                unsigned m;
                for (m = q - r; m <= q + r; m++)
                    sum = sum + a->power[m];
                smoothed = sum / s;
                if (q == p->lo || smoothed < best)
                    best = smoothed;
            }
            level = best / p->window_energy;
            if (!have_floor || level < floor_value) {
                floor_value = level;
                have_floor = 1;
            }
        }
    }
    /* No searchable bins at all: F = 0, so nothing is removed (Q2). */
    return have_floor ? floor_value : 0.0;
}

int pare_fp_contract_is_off(void)
{
    /* (1 + 2^-30)(1 - 2^-30) = 1 - 2^-60 exactly. Rounded, the product is
     * 1.0 and the sum is 0. A fused multiply-add gives -2^-60 instead. */
    volatile double va = 1.0 + 0x1p-30;
    volatile double vb = 1.0 - 0x1p-30;
    volatile double vc = -1.0;
    double a = va, b = vb, c = vc;
    double r = a * b + c;
    return r == 0.0;
}
