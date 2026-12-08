/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/*
 * C tests for Pare: unit tests for each step, bit-exact restore on
 * generated signals, invariants of the decisions, WAV round trips and the
 * determinism vectors (Spec 14.1 to 14.3).
 *
 * Usage: pare-tests [path/to/determinism.txt] [--quick]
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1   /* clock_gettime and friends on macOS */
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pare.h"
#include "pare_test_support.h"
#include "../../Sources/CPare/pare_internal.h"
#include "../../Sources/pare-cli/wav.h"

static unsigned g_checks, g_failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_failures++;                                                        \
            if (g_failures <= 50)                                                \
                fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                        \
    } while (0)

#define CHECK_MSG(cond, ...)                                                     \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_failures++;                                                        \
            if (g_failures <= 50) {                                              \
                fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);  \
                fprintf(stderr, __VA_ARGS__);                                    \
                fputc('\n', stderr);                                             \
            }                                                                    \
        }                                                                        \
    } while (0)

/* ---- Unit tests -------------------------------------------------------- */

static void test_self_check(void)
{
    CHECK(pare_self_check() == PARE_OK);
    CHECK(pare_fp_contract_is_off());
    CHECK(pare_costab[0] == 1.0);
    CHECK(pare_costab[4096] == 0.0);
    CHECK(pare_costab[8192] == -1.0);
    CHECK(pare_costab[12288] == 0.0);
    CHECK(pare_costab[2048] == pare_costab[14336]);
    CHECK(pare_costab[1] == pare_costab[16383]);
    CHECK(pare_costab[100] == -pare_costab[8192 - 100]);
}

static void test_sha256(void)
{
    /* FIPS 180-4 examples. */
    static const char *abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    static const char *empty = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    static const char *two = "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1";
    pare_sha256 h;
    uint8_t d[32];
    char hex[65];
    const char *msg = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    size_t i;

    pare_sha256_init(&h);
    pare_sha256_update(&h, "abc", 3);
    pare_sha256_final(&h, d);
    pts_hex(d, 32, hex);
    CHECK(strcmp(hex, abc) == 0);

    pare_sha256_init(&h);
    pare_sha256_final(&h, d);
    pts_hex(d, 32, hex);
    CHECK(strcmp(hex, empty) == 0);

    pare_sha256_init(&h);
    for (i = 0; i < strlen(msg); i++)   /* byte by byte, to test buffering */
        pare_sha256_update(&h, msg + i, 1);
    pare_sha256_final(&h, d);
    pts_hex(d, 32, hex);
    CHECK(strcmp(hex, two) == 0);
}

static void test_rate_factor(void)
{
    static const struct { uint32_t fs; unsigned k; } t[] = {
        { 31999, 0 }, { 32000, 1 }, { 44100, 1 }, { 48000, 1 }, { 66149, 1 },
        { 66150, 2 }, { 88200, 2 }, { 96000, 2 }, { 132299, 2 }, { 132300, 4 },
        { 176400, 4 }, { 192000, 4 }, { 264599, 4 }, { 264600, 8 }, { 352800, 8 },
        { 384000, 8 }, { 384001, 0 }, { 0, 0 }
    };
    size_t i;
    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        CHECK_MSG(pare_rate_factor(t[i].fs) == t[i].k, "fs=%u", (unsigned)t[i].fs);
}

static void test_band_limits(void)
{
    static const uint32_t rates[] = { 32000, 44100, 48000, 88200, 96000, 176400, 192000,
                                      352800, 384000 };
    static const unsigned base[3] = { 2048, 512, 128 }, smooth[3] = { 5, 3, 3 };
    unsigned lo, hi;
    size_t i;
    unsigned j;

    /* Hand-computed values at 44.1 kHz (Spec 5.5). */
    pare_band_limits(2048, 5, 44100, 16000, &lo, &hi);
    CHECK(lo == 4 && hi == 743);
    pare_band_limits(512, 3, 44100, 16000, &lo, &hi);
    CHECK(lo == 3 && hi == 185);
    pare_band_limits(128, 3, 44100, 16000, &lo, &hi);
    CHECK(lo == 3 && hi == 46);
    pare_band_limits(4096, 5, 96000, 16000, &lo, &hi);
    CHECK(lo == 4 && hi == 682);
    pare_band_limits(128, 3, 32000, 16000, &lo, &hi);
    CHECK(lo == 3 && hi == 62);   /* limited by n/2 - 1 - r */
    pare_band_limits(128, 3, 44100, 100, &lo, &hi);
    CHECK(lo > hi);               /* empty band */

    /* Against the formula with exact rational comparisons, every rate. */
    for (i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        unsigned k = pare_rate_factor(rates[i]);
        for (j = 0; j < 3; j++) {
            unsigned n = base[j] * k, r = (smooth[j] - 1) / 2, el, eh;
            pare_band_limits(n, smooth[j], rates[i], 16000, &lo, &hi);
            el = 0;
            while ((uint64_t)el * rates[i] < 20ull * n)
                el++;
            if (el < 2 + r)
                el = 2 + r;
            eh = 0;
            while ((uint64_t)(eh + 1) * rates[i] <= 16000ull * n)
                eh++;
            if (eh > n / 2 - 1 - r)
                eh = n / 2 - 1 - r;
            CHECK_MSG(lo == el && hi == eh, "fs=%u n=%u lo=%u hi=%u", (unsigned)rates[i], n, lo, hi);
            /* lowest searched frequency of the long analysis: about 86 Hz
             * at 44.1 kHz; 62.5 Hz at 32 kHz, 94 Hz at 48 kHz */
            if (j == 0)
                CHECK((double)lo * rates[i] / n > 60.0 && (double)lo * rates[i] / n < 100.0);
        }
    }
}

static void test_positions(void)
{
    pare_analysis a;
    unsigned i;
    CHECK(pare_analysis_init(&a, 44100, 16000) == PARE_OK);
    CHECK(a.k == 1);
    CHECK(a.plans[0].n == 2048 && a.plans[0].positions == 1 && a.plans[0].offsets[0] == 256);
    CHECK(a.plans[1].n == 512 && a.plans[1].positions == 3);
    CHECK(a.plans[1].offsets[0] == 0 && a.plans[1].offsets[1] == 256 && a.plans[1].offsets[2] == 512);
    CHECK(a.plans[2].n == 128 && a.plans[2].positions == 9);
    for (i = 0; i < 9; i++)
        CHECK(a.plans[2].offsets[i] == (int)(64 * i));
    CHECK(a.reach_before == 768 && a.reach_after == 768);
    pare_analysis_free(&a);

    CHECK(pare_analysis_init(&a, 96000, 16000) == PARE_OK);
    CHECK(a.plans[0].positions == 1 && a.plans[1].positions == 1 && a.plans[2].positions == 5);
    pare_analysis_free(&a);
    CHECK(pare_analysis_init(&a, 192000, 16000) == PARE_OK);
    CHECK(a.plans[0].n == 8192 && a.plans[2].n == 512 && a.plans[2].positions == 3);
    pare_analysis_free(&a);
    CHECK(pare_analysis_init(&a, 384000, 16000) == PARE_OK);
    CHECK(a.plans[0].n == 16384 && a.plans[2].n == 1024 && a.plans[2].positions == 1);
    CHECK(a.reach_before == 8192 - 256 && a.reach_after == 8192 - 256);
    pare_analysis_free(&a);
    CHECK(pare_analysis_init(&a, 22050, 16000) == PARE_ERR_SAMPLE_RATE);
}

static void test_window(void)
{
    pare_analysis a;
    unsigned j;
    CHECK(pare_analysis_init(&a, 384000, 16000) == PARE_OK);
    for (j = 0; j < 3; j++) {
        const pare_fft_plan *p = &a.plans[j];
        double expect = 3.0 * p->n / 8.0;   /* sum of periodic Hann squared */
        CHECK(p->window[0] == 0.0);
        CHECK(p->window[p->n / 2] == 1.0);
        CHECK(p->window[p->n / 4] == 0.5);
        CHECK(p->window[1] == p->window[p->n - 1]);
        CHECK(fabs(p->window_energy - expect) <= expect * 1e-12);
    }
    pare_analysis_free(&a);
}

static void test_fft(void)
{
    /* The normative FFT against a direct DFT computed with libm (tests
     * only; libm is never used in the library). */
    pare_analysis a;
    unsigned j;
    CHECK(pare_analysis_init(&a, 44100, 16000) == PARE_OK);
    for (j = 0; j < 3; j++) {
        const pare_fft_plan *p = &a.plans[j];
        const unsigned n = p->n;
        double *x = malloc(sizeof(double) * n);
        double maxerr = 0.0, maxmag = 0.0;
        uint64_t rng = 12345 + j;
        unsigned i, q;
        for (i = 0; i < n; i++) {
            rng = rng * 6364136223846793005ull + 1442695040888963407ull;
            x[i] = (double)(int32_t)(rng >> 40) / 256.0;
        }
        for (i = 0; i < n; i++) {
            a.re[p->bitrev[i]] = x[i];
            a.im[p->bitrev[i]] = 0.0;
        }
        pare_fft(p, a.re, a.im);
        for (q = 0; q <= n / 2; q += (q < 40 ? 1 : 37)) {
            long double sr = 0.0L, si = 0.0L;
            for (i = 0; i < n; i++) {
                long double ang = -2.0L * 3.14159265358979323846264338327950288L *
                                  (long double)((uint64_t)q * i % n) / (long double)n;
                sr += x[i] * cosl(ang);
                si += x[i] * sinl(ang);
            }
            maxerr = fmax(maxerr, fabs((double)(sr - a.re[q])));
            maxerr = fmax(maxerr, fabs((double)(si - a.im[q])));
            maxmag = fmax(maxmag, fabs((double)sr) + fabs((double)si));
        }
        /* long double is only binary64 on some platforms (Apple arm64), so
         * the reference itself carries about n * 2^-53 relative error. */
        CHECK_MSG(maxerr <= maxmag * 1e-10, "n=%u err=%g mag=%g", n, maxerr, maxmag);
        free(x);
    }
    pare_analysis_free(&a);
}

static void test_bitlen(void)
{
    CHECK(pare_bitlen(0) == 0);
    CHECK(pare_bitlen(1) == 1);
    CHECK(pare_bitlen(2) == 2);
    CHECK(pare_bitlen(3) == 2);
    CHECK(pare_bitlen(4) == 3);
    CHECK(pare_bitlen(32767) == 15);
    CHECK(pare_bitlen(32768) == 16);
    CHECK(pare_bitlen(8388608) == 24);
}

static void test_rounding(void)
{
    static const struct { int32_t x; unsigned b, d; int32_t y; int clip; } t[] = {
        { 5, 1, 16, 4, 0 },        /* tie, q = 2 even: stays */
        { 7, 1, 16, 8, 0 },        /* tie, q = 3 odd: up */
        { -5, 1, 16, -4, 0 },      /* floor(-2.5) = -3, odd: up to -2 */
        { -7, 1, 16, -8, 0 },      /* floor(-3.5) = -4, even: stays */
        { 6, 2, 16, 8, 0 },        /* tie, q = 1 odd: up */
        { 10, 2, 16, 8, 0 },       /* tie, q = 2 even: stays */
        { -6, 2, 16, -8, 0 },      /* q = -2 even: stays */
        { -2, 2, 16, 0, 0 },       /* q = -1 odd: up to 0 */
        { 9, 3, 16, 8, 0 },
        { 13, 3, 16, 16, 0 },
        { -13, 3, 16, -16, 0 },
        { 123, 0, 16, 123, 0 },
        { 32767, 1, 16, 32766, 1 },     /* rounds to 32768: guard */
        { 32767, 4, 16, 32752, 1 },
        { 32760, 4, 16, 32752, 0 },     /* tie at 32760: q = 2047 odd -> 32768 -> guard? */
        { -32768, 13, 16, -32768, 0 },
        { 8388607, 21, 24, 6291456, 1 },
        { -8388608, 21, 24, -8388608, 0 },
        { 8388600, 3, 24, 8388600, 0 },
    };
    size_t i;
    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        int clip = -1;
        int32_t y = pare_round_sample(t[i].x, t[i].b, t[i].d, &clip);
        if (i == 14) {
            /* 32760 = 2047.5 * 16: tie, q = 2047 is odd, so q = 2048,
             * y = 32768 > max: the guard gives 32752. */
            CHECK(y == 32752 && clip == 1);
            continue;
        }
        CHECK_MSG(y == t[i].y && clip == t[i].clip, "x=%d b=%u -> %d (clip %d), want %d",
                  (int)t[i].x, t[i].b, (int)y, clip, (int)t[i].y);
    }

    /* Exhaustive for 16 bit: every x, every b from 1 to 15. */
    {
        unsigned b;
        long bad = 0;
        for (b = 1; b <= 15; b++) {
            const int64_t delta = (int64_t)1 << b;
            int32_t x;
            for (x = -32768; x <= 32767; x++) {
                int clip;
                int32_t y = pare_round_sample(x, b, 16, &clip);
                /* reference: nearest multiple, ties to even multiple */
                int64_t fl = (int64_t)floor((double)x / (double)delta);
                int64_t lo = fl * delta, hi = lo + delta, ref;
                int64_t dl = x - lo, dh = hi - x;
                if (dl < dh)
                    ref = lo;
                else if (dh < dl)
                    ref = hi;
                else
                    ref = ((fl & 1) == 0) ? lo : hi;
                if (ref > 32767) {
                    ref -= delta;
                    if (!clip)
                        bad++;
                } else if (clip) {
                    bad++;
                }
                if (y != ref || y % delta != 0 || y < -32768 || y > 32767)
                    bad++;
            }
        }
        CHECK_MSG(bad == 0, "%ld bad roundings", bad);
    }
}

static void test_bits_from_floor(void)
{
    /* 4^b <= T = F * g * 12 */
    CHECK(pare_bits_from_floor(0.0, 1.0, 16) == 0);
    CHECK(pare_bits_from_floor(1.0 / 12.0 * 0.99, 1.0, 16) == 0);
    CHECK(pare_bits_from_floor(4.0e4, 1.0, 16) == 9);       /* worked example, Spec 6.2 */
    CHECK(pare_bits_from_floor(4.0e4, 0.25, 16) == 8);
    CHECK(pare_bits_from_floor(4.0e4, 4.0, 16) == 10);
    CHECK(pare_bits_from_floor(1.0, 4.0, 16) == 2);          /* T = 48: 16 <= 48 < 64 */
    CHECK(pare_bits_from_floor(16.0, 1.0, 16) == 3);         /* T = 192 */
    /* Against the definition, around every threshold. */
    {
        unsigned b, bad = 0;
        for (b = 1; b <= 16; b++) {
            double f0 = (double)((uint64_t)1 << (2 * b)) / 12.0;
            int s;
            for (s = -3; s <= 3; s++) {
                double f = f0 + (double)s * f0 * 0x1p-50;
                double t = (f * 1.0) * 12.0;
                unsigned want = 0, k;
                for (k = 0; k <= 16; k++)
                    if ((double)((uint64_t)1 << (2 * k)) <= t)
                        want = k;
                if (pare_bits_from_floor(f, 1.0, 16) != want)
                    bad++;
            }
        }
        CHECK(bad == 0);
    }
    CHECK(pare_bits_from_floor(1e30, 1.0, 16) == 16);        /* capped at d */
    CHECK(pare_bits_from_floor(1e30, 1.0, 24) == 24);
}

static void test_config(void)
{
    pare_config c;
    CHECK(pare_config_preset(PARE_PRESET_HIGH, &c) == PARE_OK && c.gain == 0.25);
    CHECK(pare_config_preset(PARE_PRESET_STANDARD, &c) == PARE_OK && c.gain == 1.0);
    CHECK(pare_config_preset(PARE_PRESET_PORTABLE, &c) == PARE_OK && c.gain == 4.0);
    CHECK(c.f_hi == 16000 && c.guard_bits == 3 && c.error_allowance == 2);
    CHECK(c.channel_mode == PARE_CHANNELS_INDEPENDENT);
    CHECK(pare_config_preset(PARE_PRESET_CUSTOM, &c) == PARE_ERR_ARGUMENT);
    pare_config_preset(PARE_PRESET_STANDARD, &c);
    c.gain = 0.0;
    CHECK(pare_config_validate(&c) == PARE_ERR_ARGUMENT);
    c.gain = NAN;
    CHECK(pare_config_validate(&c) == PARE_ERR_ARGUMENT);
    c.gain = INFINITY;
    CHECK(pare_config_validate(&c) == PARE_ERR_ARGUMENT);
    c.gain = 1.0;
    c.guard_bits = 0;
    CHECK(pare_config_validate(&c) == PARE_ERR_ARGUMENT);
}

static void test_encoder_errors(void)
{
    pare_config c;
    pare_encoder *e = NULL;
    int32_t bad[2] = { 40000, 0 };
    pare_config_preset(PARE_PRESET_STANDARD, &c);
    CHECK(pare_encoder_create(&c, 8, 44100, 2, &e) == PARE_ERR_BIT_DEPTH && !e);
    CHECK(pare_encoder_create(&c, 32, 44100, 2, &e) == PARE_ERR_BIT_DEPTH);
    CHECK(pare_encoder_create(&c, 16, 22050, 2, &e) == PARE_ERR_SAMPLE_RATE);
    CHECK(pare_encoder_create(&c, 16, 400000, 2, &e) == PARE_ERR_SAMPLE_RATE);
    CHECK(pare_encoder_create(&c, 16, 44100, 0, &e) == PARE_ERR_CHANNELS);
    CHECK(pare_encoder_create(&c, 16, 44100, 9, &e) == PARE_ERR_CHANNELS);
    CHECK(pare_encoder_create(&c, 16, 44100, 2, &e) == PARE_OK && e);
    CHECK(pare_encoder_write(e, bad, 1) == PARE_ERR_SAMPLE_RANGE);
    CHECK(pare_encoder_digests(e, NULL, NULL) == PARE_ERR_STATE);
    CHECK(pare_encoder_finish(e) == PARE_OK);
    CHECK(pare_encoder_finish(e) == PARE_ERR_STATE);
    CHECK(pare_encoder_write(e, bad, 0) == PARE_ERR_STATE);
    pare_encoder_destroy(e);
}

static void test_restore_range(void)
{
    int32_t p[3] = { 32767, -32768, 100 }, c[3] = { 1, 0, -5 }, o[3];
    CHECK(pare_restore_samples(p, c, 3, 16, o) == PARE_ERR_SAMPLE_RANGE);
    c[0] = 0;
    CHECK(pare_restore_samples(p, c, 3, 16, o) == PARE_OK && o[2] == 95);
    CHECK(pare_restore_samples(p, c, 3, 20, o) == PARE_ERR_BIT_DEPTH);
}

static void test_chunk(void)
{
    pare_chunk a, b;
    uint8_t buf[PARE_CHUNK_SIZE];
    char text[600];
    unsigned i;
    memset(&a, 0, sizeof(a));
    a.version = 1;
    a.role = 1;
    a.preset = 2;
    a.channel_mode = 1;
    a.gain = 4.0;
    a.f_hi = 16000;
    a.guard_bits = 3;
    a.error_allowance = 2;
    a.frames = 0x123456789ull;
    for (i = 0; i < 32; i++) {
        a.original_sha256[i] = (uint8_t)i;
        a.processed_sha256[i] = (uint8_t)(255 - i);
    }
    pare_chunk_encode(&a, buf);
    CHECK(buf[0] == 1 && buf[1] == 0 && buf[2] == 1 && buf[3] == 2 && buf[4] == 1);
    CHECK(buf[5] == 0 && buf[6] == 0 && buf[7] == 0 && buf[22] == 0 && buf[23] == 0);
    CHECK(buf[15] == 0x40 && buf[14] == 0x10);   /* 4.0 = 0x4010000000000000 */
    CHECK(buf[16] == 0x80 && buf[17] == 0x3e);   /* 16000 */
    CHECK(buf[24] == 0x89 && buf[28] == 0x01);
    CHECK(buf[32] == 0 && buf[64] == 255);
    CHECK(pare_chunk_decode(buf, sizeof(buf), &b) == PARE_OK);
    CHECK(memcmp(&a.gain, &b.gain, 8) == 0 && b.frames == a.frames && b.f_hi == 16000);
    CHECK(memcmp(a.processed_sha256, b.processed_sha256, 32) == 0);
    CHECK(pare_chunk_decode(buf, 95, &b) == PARE_ERR_FORMAT);
    buf[0] = 2;
    CHECK(pare_chunk_decode(buf, sizeof(buf), &b) == PARE_ERR_FORMAT);

    pare_chunk_format_vorbis(&a, text, sizeof(text));
    CHECK(strstr(text, "PARE_GAIN=0x1p+2\n") != NULL);
    CHECK(strstr(text, "PARE_ROLE=1\n") != NULL);
    CHECK(strstr(text, "PARE_FRAMES=4886718345\n") != NULL);
    CHECK(strstr(text, "PARE_ORIGINAL_SHA256=000102") != NULL);
    a.gain = 0.25;
    pare_chunk_format_vorbis(&a, text, sizeof(text));
    CHECK(strstr(text, "PARE_GAIN=0x1p-2\n") != NULL);
    a.gain = 1.5;
    pare_chunk_format_vorbis(&a, text, sizeof(text));
    CHECK(strstr(text, "PARE_GAIN=0x1.8p+0\n") != NULL);
}

/* ---- Encoder behaviour on generated signals ---------------------------- */

static unsigned bitlen_peak(const int32_t *x, size_t start, size_t n, unsigned ch, unsigned c)
{
    uint32_t peak = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        int32_t v = x[(start + i) * ch + c];
        uint32_t a = v < 0 ? (uint32_t)(-(int64_t)v) : (uint32_t)v;
        if (a > peak)
            peak = a;
    }
    return pare_bitlen(peak);
}

/* Checks every property that must hold for any run (Spec 6, 7, 8, 10). */
static void check_run(const char *what, const pare_config *cfg, unsigned bits, uint32_t rate,
                      unsigned ch, const int32_t *x, size_t frames, const pts_run *run)
{
    size_t blocks = (frames + 511) / 512, j, i;
    unsigned c;
    int32_t *restored = malloc(sizeof(int32_t) * (frames * ch + 1));
    pare_sha256 h;
    uint8_t d[32];
    long bad = 0;
    (void)rate;

    /* Bit-exact restore (10.4) and hashes (10.3). */
    CHECK_MSG(pare_restore_samples(run->processed, run->correction, frames * ch, bits, restored) ==
                  PARE_OK, "%s", what);
    CHECK_MSG(frames == 0 || memcmp(restored, x, sizeof(int32_t) * frames * ch) == 0,
              "%s: restore", what);
    pare_sha256_init(&h);
    pare_sha256_update_pcm(&h, x, frames * ch, bits);
    pare_sha256_final(&h, d);
    CHECK_MSG(memcmp(d, run->digest_original, 32) == 0, "%s: original hash", what);
    CHECK(memcmp(d, run->chunk_correction.original_sha256, 32) == 0);
    pare_sha256_init(&h);
    pare_sha256_update_pcm(&h, run->processed, frames * ch, bits);
    pare_sha256_final(&h, d);
    CHECK_MSG(memcmp(d, run->digest_processed, 32) == 0, "%s: processed hash", what);
    CHECK(memcmp(d, run->chunk_correction.processed_sha256, 32) == 0);
    CHECK(run->chunk_processed.role == 0 && run->chunk_correction.role == 1);
    CHECK(run->chunk_processed.frames == frames);
    CHECK(run->blocks == blocks);

    for (j = 0; j < blocks; j++) {
        size_t s0 = j * 512, n = frames - s0 < 512 ? frames - s0 : 512;
        unsigned shared = run->bits_removed[j * ch];
        for (c = 0; c < ch; c++) {
            unsigned b = run->bits_removed[j * ch + c];
            int64_t delta = (int64_t)1 << b;
            uint64_t energy = 0;
            unsigned clips = 0, bl = bitlen_peak(x, s0, n, ch, c);
            /* guards 7.1 and 7.2 */
            if (b > bits - cfg->guard_bits)
                bad++;
            if (b > 0 && b + cfg->guard_bits > bl)
                bad++;
            if (b > run->b1[j * ch + c])
                bad++;
            if (cfg->channel_mode == PARE_CHANNELS_LINKED && b != shared)
                bad++;
            for (i = 0; i < n; i++) {
                int32_t xv = x[(s0 + i) * ch + c], yv = run->processed[(s0 + i) * ch + c];
                int64_t e = (int64_t)xv - yv;
                if (yv % delta != 0)
                    bad++;
                if (e > delta / 2 || -e > delta / 2) {
                    /* only the clipping guard may exceed delta / 2 (6.4) */
                    if (yv != (int32_t)((1L << (bits - 1)) - delta) || e < -(delta - 1) ||
                        e > delta - 1)
                        bad++;
                    clips++;
                }
                if (run->correction[(s0 + i) * ch + c] != xv - yv)
                    bad++;
                energy += (uint64_t)(e * e);
            }
            /* every sample-level clip is counted by the encoder; some clipped
             * samples have an error <= delta / 2, so the count is >= ours */
            if (clips > run->clips[j * ch + c])
                bad++;
            /* realised-error check (7.3) holds for the final b */
            if (b > 0 && !(12u * energy <= (uint64_t)cfg->error_allowance * n * ((uint64_t)1 << (2 * b))))
                bad++;
        }
    }
    CHECK_MSG(bad == 0, "%s: %ld invariant violations", what, bad);
    free(restored);
}

static void test_restore_matrix(int quick)
{
    static const struct { unsigned bits; uint32_t rate; } fmts[] = {
        { 16, 44100 }, { 24, 96000 }, { 24, 192000 }
    };
    static const unsigned chans[] = { 1, 2, 6 };
    static const struct { pts_signal kind; double level; uint32_t freq; } sigs[] = {
        { PTS_WHITE, 0.1, 0 }, { PTS_WHITE, 0.001, 0 }, { PTS_WHITE, 0.00003, 0 },
        { PTS_PINK, 0.1, 0 }, { PTS_SINE, 0.5, 1000 }, { PTS_SINE, 0.5, 15900 },
        { PTS_SINE, 0.5, 50 }, { PTS_SWEEP, 0.7, 0 }, { PTS_IMPULSES, 1.0, 0 },
        { PTS_SILENCE, 0, 0 }, { PTS_DC, 0.0003, 0 }, { PTS_SQUARE_FS, 1.0, 441 },
        { PTS_CLIPPED_NOISE, 0.8, 0 }, { PTS_FADE, 1.0, 0 }, { PTS_MIX, 0.9, 0 },
    };
    size_t fi, ci, si;
    unsigned runs = 0, order_bad = 0, clip_seen = 0, silent_ok = 1;

    for (fi = 0; fi < 3; fi++) {
        for (ci = 0; ci < 3; ci++) {
            for (si = 0; si < sizeof(sigs) / sizeof(sigs[0]); si++) {
                const unsigned bits = fmts[fi].bits, ch = chans[ci];
                const uint32_t rate = fmts[fi].rate;
                /* a little over a quarter second, not a multiple of 512 */
                size_t frames = rate / (quick ? 16u : 4u) + 123u;
                pts_params p = { sigs[si].kind, sigs[si].level, sigs[si].freq, 1000u + si };
                int32_t *x;
                unsigned mode;
                if (ch == 6 && fi != 0 && si % 3 != 0)
                    continue;   /* keep the 6-channel high-rate set small */
                x = malloc(sizeof(int32_t) * frames * ch);
                pts_generate(&p, bits, rate, ch, frames, x);
                for (mode = 0; mode < 2; mode++) {
                    pts_run r[3];
                    unsigned preset;
                    size_t k;
                    for (preset = 0; preset < 3; preset++) {
                        pare_config cfg;
                        char what[128];
                        pare_config_preset((pare_preset)preset, &cfg);
                        cfg.channel_mode = mode ? PARE_CHANNELS_LINKED : PARE_CHANNELS_INDEPENDENT;
                        snprintf(what, sizeof(what), "%u/%u %uch %s %s preset %u", bits,
                                 (unsigned)rate, ch, pts_signal_name(p.kind),
                                 mode ? "linked" : "per-channel", preset);
                        CHECK_MSG(pts_encode(&cfg, bits, rate, ch, x, frames, 0, &r[preset]) ==
                                      PARE_OK, "%s", what);
                        check_run(what, &cfg, bits, rate, ch, x, frames, &r[preset]);
                        runs++;
                    }
                    /* presets are ordered for every block (14.2) */
                    for (k = 0; k < r[0].blocks * ch; k++) {
                        if (r[0].bits_removed[k] > r[1].bits_removed[k] ||
                            r[1].bits_removed[k] > r[2].bits_removed[k])
                            order_bad++;
                        if (r[2].clips[k])
                            clip_seen++;
                    }
                    if (p.kind == PTS_SILENCE)
                        for (k = 0; k < r[2].blocks * ch; k++)
                            if (r[2].bits_removed[k] != 0 || r[2].limit[k] != PARE_LIMIT_SILENT)
                                silent_ok = 0;
                    for (preset = 0; preset < 3; preset++)
                        pts_run_free(&r[preset]);
                }
                free(x);
            }
        }
    }
    CHECK_MSG(order_bad == 0, "%u blocks out of preset order", order_bad);
    CHECK(clip_seen > 0);   /* the clipping guard was exercised */
    CHECK(silent_ok);
    printf("  restore matrix: %u runs\n", runs);
}

static void test_short_files(void)
{
    static const size_t lengths[] = { 0, 1, 2, 511, 512, 513, 1023, 1025 };
    static const struct { unsigned bits; uint32_t rate; } fmts[] = {
        { 16, 44100 }, { 24, 96000 }, { 24, 192000 }, { 16, 32000 }, { 24, 384000 }
    };
    size_t li, fi;
    unsigned ch, mode;
    for (fi = 0; fi < sizeof(fmts) / sizeof(fmts[0]); fi++) {
        for (li = 0; li < sizeof(lengths) / sizeof(lengths[0]); li++) {
            for (ch = 1; ch <= 2; ch++) {
                for (mode = 0; mode < 2; mode++) {
                    size_t frames = lengths[li];
                    int32_t *x = malloc(sizeof(int32_t) * (frames * ch + 1));
                    pts_params p = { PTS_WHITE, 0.2, 0, 7 + li };
                    pare_config cfg;
                    pts_run r;
                    char what[96];
                    pts_generate(&p, fmts[fi].bits, fmts[fi].rate, ch, frames, x);
                    pare_config_preset(PARE_PRESET_PORTABLE, &cfg);
                    cfg.channel_mode = mode ? PARE_CHANNELS_LINKED : PARE_CHANNELS_INDEPENDENT;
                    snprintf(what, sizeof(what), "short %zu frames %u/%u %uch", frames,
                             fmts[fi].bits, (unsigned)fmts[fi].rate, ch);
                    CHECK_MSG(pts_encode(&cfg, fmts[fi].bits, fmts[fi].rate, ch, x, frames, 0, &r) ==
                                  PARE_OK, "%s", what);
                    check_run(what, &cfg, fmts[fi].bits, fmts[fi].rate, ch, x, frames, &r);
                    pts_run_free(&r);
                    free(x);
                }
            }
        }
    }
}

static void test_streaming(void)
{
    /* Writing in small, uneven pieces gives the same output as one write. */
    static const struct { unsigned bits; uint32_t rate; } fmts[] = {
        { 16, 44100 }, { 24, 192000 }
    };
    size_t fi;
    for (fi = 0; fi < 2; fi++) {
        size_t frames = fmts[fi].rate / 3 + 77;
        int32_t *x = malloc(sizeof(int32_t) * frames * 2);
        pts_params p = { PTS_MIX, 0.8, 0, 99 };
        pare_config cfg;
        pts_run a, b;
        pts_generate(&p, fmts[fi].bits, fmts[fi].rate, 2, frames, x);
        pare_config_preset(PARE_PRESET_STANDARD, &cfg);
        CHECK(pts_encode(&cfg, fmts[fi].bits, fmts[fi].rate, 2, x, frames, 0, &a) == PARE_OK);
        CHECK(pts_encode(&cfg, fmts[fi].bits, fmts[fi].rate, 2, x, frames, 300, &b) == PARE_OK);
        CHECK(memcmp(a.processed, b.processed, sizeof(int32_t) * frames * 2) == 0);
        CHECK(memcmp(a.digest_processed, b.digest_processed, 32) == 0);
        CHECK(memcmp(a.bits_removed, b.bits_removed, a.blocks * 2) == 0);
        pts_run_free(&a);
        pts_run_free(&b);
        free(x);
    }
}

static void test_white_noise_bits(void)
{
    /* Spec 6.2 worked example: 16 bit, 44.1 kHz, standard, white noise
     * with a deviation of 1000 LSB gives b = 9 in most blocks. */
    size_t frames = 44100 * 4, k, hist[17] = { 0 };
    int32_t *x = malloc(sizeof(int32_t) * frames);
    pts_params p = { PTS_WHITE, 1000.0 / 32768.0, 0, 4242 };
    pare_config cfg;
    pts_run r;
    double mean_floor_db = 0.0;
    (void)mean_floor_db;
    pts_generate(&p, 16, 44100, 1, frames, x);
    pare_config_preset(PARE_PRESET_STANDARD, &cfg);
    CHECK(pts_encode(&cfg, 16, 44100, 1, x, frames, 0, &r) == PARE_OK);
    for (k = 2; k + 2 < r.blocks; k++)   /* skip the edges (zero padding) */
        hist[r.bits_removed[k]]++;
    printf("  white noise sd 1000, standard: b=7: %zu, b=8: %zu, b=9: %zu, b=10: %zu of %zu blocks\n",
           hist[7], hist[8], hist[9], hist[10], r.blocks - 4);
    /* most blocks at 9; the minimum's bias (Spec 5.6) puts a few lower */
    CHECK(hist[9] * 2 > r.blocks - 4);
    CHECK(hist[10] + hist[11] + hist[12] == 0);
    CHECK((hist[7] + hist[8] + hist[9]) * 100 >= (r.blocks - 4) * 99);
    pts_run_free(&r);
    free(x);
}

static void test_check_lowers_b(void)
{
    /* Full-scale square wave: x_max rounds up and is clipped back, so the
     * realised-error check must lower b (Spec 6.4, 7.3). */
    size_t frames = 44100, k, checks = 0;
    int32_t *x = malloc(sizeof(int32_t) * frames);
    pts_params p = { PTS_SQUARE_FS, 1.0, 441, 1 };
    pare_config cfg;
    pts_run r;
    pts_generate(&p, 16, 44100, 1, frames, x);
    pare_config_preset(PARE_PRESET_PORTABLE, &cfg);
    CHECK(pts_encode(&cfg, 16, 44100, 1, x, frames, 0, &r) == PARE_OK);
    for (k = 0; k < r.blocks; k++)
        if (r.limit[k] == PARE_LIMIT_CHECK)
            checks++;
    printf("  full-scale square: check lowered b in %zu of %zu blocks\n", checks, r.blocks);
    CHECK(checks > 0);
    pts_run_free(&r);
    free(x);
}

/* ---- WAV round trip (CLI module) -------------------------------------- */

static void test_wav(void)
{
    static const uint8_t guid[16] = { 1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71 };
    const char *path = "build/test_wav_tmp.wav";
    uint8_t fmt[40];
    wav_chunk chunks[3];
    uint8_t list_data[5] = { 'a', 'b', 'c', 'd', 'e' };   /* odd size: pad byte */
    uint8_t tail_data[4] = { 1, 2, 3, 4 };
    uint8_t md5_data[16] = { 0 };
    int32_t in[7 * 3], out[7 * 3];
    wav_writer w;
    wav_reader r;
    pare_chunk pc;
    char err[200];
    size_t i;

    memset(fmt, 0, sizeof(fmt));
    fmt[0] = 0xFE; fmt[1] = 0xFF;            /* extensible */
    fmt[2] = 3;                              /* channels */
    fmt[4] = 0x00; fmt[5] = 0x77; fmt[6] = 0x01;   /* 96000 */
    fmt[12] = 9;                             /* block align */
    fmt[14] = 24;                            /* bits */
    fmt[16] = 22;                            /* cbSize */
    fmt[18] = 20;                            /* valid bits */
    fmt[20] = 0x07;                          /* mask FL FR FC */
    memcpy(fmt + 24, guid, 16);
    memcpy(chunks[0].id, "LIST", 4); chunks[0].size = 5; chunks[0].data = list_data; chunks[0].after_data = 0;
    memcpy(chunks[1].id, "md5 ", 4); chunks[1].size = 16; chunks[1].data = md5_data; chunks[1].after_data = 0;
    memcpy(chunks[2].id, "tail", 4); chunks[2].size = 4; chunks[2].data = tail_data; chunks[2].after_data = 1;
    for (i = 0; i < 21; i++)
        in[i] = (int32_t)((i * 977u) % 1000u) * 16 - 8388608 / 3;
    in[0] = -8388608;
    in[1] = 8388607;

    memset(&pc, 0, sizeof(pc));
    pc.version = 1;
    pc.gain = 1.0;
    pc.frames = 7;
    pc.processed_sha256[0] = 0xAB;
    CHECK(wav_open_write(&w, path, fmt, 40, 3, 24, 7, chunks, 3, 1, err, sizeof(err)) == 0);
    CHECK(wav_write_frames(&w, in, 3) == 0);
    CHECK(wav_write_frames(&w, in + 9, 4) == 0);
    CHECK(wav_close_write(&w, &pc, err, sizeof(err)) == 0);

    CHECK(wav_open_read(&r, path, err, sizeof(err)) == 0);
    CHECK(r.channels == 3 && r.bits == 24 && r.valid_bits == 20 && r.sample_rate == 96000);
    CHECK(r.channel_mask == 7 && r.frames == 7 && r.format_tag == 0xFFFE);
    CHECK(r.has_pare && r.pare.processed_sha256[0] == 0xAB && r.pare.frames == 7);
    CHECK(r.dropped_checksum_chunks == 1);
    CHECK(r.chunk_count == 2);
    CHECK(r.chunk_count == 2 && memcmp(r.chunks[0].id, "LIST", 4) == 0 && !r.chunks[0].after_data);
    CHECK(r.chunk_count == 2 && memcmp(r.chunks[1].id, "tail", 4) == 0 && r.chunks[1].after_data);
    CHECK(wav_read_frames(&r, out, 100) == 7);
    CHECK(memcmp(in, out, sizeof(in)) == 0);
    wav_close_read(&r);
    remove(path);

    /* Refused formats. */
    {
        FILE *f = fopen(path, "wb");
        static const uint8_t flt[] = { 'R', 'I', 'F', 'F', 36, 0, 0, 0, 'W', 'A', 'V', 'E',
                                       'f', 'm', 't', ' ', 16, 0, 0, 0, 3, 0, 1, 0,
                                       0x44, 0xAC, 0, 0, 0x10, 0xB1, 2, 0, 4, 0, 32, 0,
                                       'd', 'a', 't', 'a', 0, 0, 0, 0 };
        fwrite(flt, 1, sizeof(flt), f);
        fclose(f);
        CHECK(wav_open_read(&r, path, err, sizeof(err)) != 0);
        CHECK(strstr(err, "floating-point") != NULL);
        remove(path);
    }
}

/* ---- Determinism vectors ---------------------------------------------- */

static int test_vectors(const char *path, int write_mode)
{
    size_t n = pts_vector_line_count(), i;
    char line[512], want[512];
    FILE *f;
    unsigned mismatches = 0;

    if (write_mode) {
        f = fopen(path, "w");
        if (!f)
            return -1;
        fprintf(f, "# Pare determinism vectors (Spec 14.3). Generated by pare-tests --write-vectors.\n");
        fprintf(f, "# name preset mode processed_sha256 b_list_sha256 b_sum blocks\n");
        for (i = 0; i < n; i++) {
            if (pts_vector_line(i, line, sizeof(line)) != 0)
                return -1;
            fprintf(f, "%s\n", line);
        }
        fclose(f);
        printf("  wrote %zu vector lines to %s\n", n, path);
        return 0;
    }
    f = fopen(path, "r");
    CHECK_MSG(f != NULL, "cannot open %s", path);
    if (!f)
        return -1;
    i = 0;
    while (fgets(want, sizeof(want), f)) {
        size_t len = strlen(want);
        while (len && (want[len - 1] == '\n' || want[len - 1] == '\r'))
            want[--len] = '\0';
        if (!len || want[0] == '#')
            continue;
        if (i >= n) {
            mismatches++;
            break;
        }
        CHECK(pts_vector_line(i, line, sizeof(line)) == 0);
        if (strcmp(line, want) != 0) {
            mismatches++;
            if (mismatches <= 10)
                fprintf(stderr, "vector mismatch:\n  want %s\n  got  %s\n", want, line);
        }
        i++;
    }
    fclose(f);
    CHECK_MSG(i == n, "vector file has %zu lines, expected %zu", i, n);
    CHECK_MSG(mismatches == 0, "%u vector lines differ", mismatches);
    printf("  determinism vectors: %zu lines compared\n", i);
    return 0;
}

int main(int argc, char **argv)
{
    const char *vectors = "Tests/Vectors/determinism.txt";
    int quick = 0, write_vectors = 0, only_vectors = 0, i;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--quick") == 0)
            quick = 1;
        else if (strcmp(argv[i], "--write-vectors") == 0)
            write_vectors = 1;
        else if (strcmp(argv[i], "--vectors-only") == 0)
            only_vectors = 1;
        else
            vectors = argv[i];
    }
    if (write_vectors)
        return test_vectors(vectors, 1) == 0 ? 0 : 1;

    if (!only_vectors) {
        printf("unit tests\n");
        test_self_check();
        test_sha256();
        test_rate_factor();
        test_band_limits();
        test_positions();
        test_window();
        test_fft();
        test_bitlen();
        test_rounding();
        test_bits_from_floor();
        test_config();
        test_encoder_errors();
        test_restore_range();
        test_chunk();
        test_wav();
        printf("encoder tests\n");
        test_white_noise_bits();
        test_check_lowers_b();
        test_streaming();
        test_short_files();
        test_restore_matrix(quick);
    }
    printf("determinism\n");
    test_vectors(vectors, 0);

    printf("%u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
