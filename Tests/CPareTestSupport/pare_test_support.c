/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/* Generated test signals and determinism vectors. See the header. */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

#include "pare_test_support.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* From the Pare core (pare_costab.c). */
extern const double pare_costab[16384];
extern const char pare_costab_sha256_hex[65];

static const char *const signal_names[PTS_SIGNAL_COUNT] = {
    "silence", "dc", "white", "pink", "sine", "sweep", "impulses",
    "square_fs", "clipped_noise", "fade", "mix"
};

const char *pts_signal_name(pts_signal kind)
{
    return (unsigned)kind < PTS_SIGNAL_COUNT ? signal_names[kind] : "unknown";
}

int pts_signal_parse(const char *name, pts_signal *out)
{
    unsigned i;
    for (i = 0; i < PTS_SIGNAL_COUNT; i++) {
        if (strcmp(name, signal_names[i]) == 0) {
            *out = (pts_signal)i;
            return 0;
        }
    }
    return -1;
}

void pts_hex(const uint8_t *data, size_t size, char *out)
{
    static const char digits[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < size; i++) {
        out[2 * i] = digits[data[i] >> 4];
        out[2 * i + 1] = digits[data[i] & 15u];
    }
    out[2 * size] = '\0';
}

/* ---- Deterministic building blocks ------------------------------------ */

static uint64_t splitmix64(uint64_t *state)
{
    uint64_t z = (*state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/* Uniform in [-1, 1), exact. */
static double uniform(uint64_t *state)
{
    int64_t v = (int64_t)(splitmix64(state) >> 11);   /* 0 ... 2^53 - 1 */
    return (double)v * 0x1p-52 - 1.0;
}

/* Approximately Gaussian, unit variance: the sum of four uniforms has
 * variance 4/3; 0.8660254037844386 is sqrt(3)/2. */
static double gauss(uint64_t *state)
{
    double s = uniform(state);
    s = s + uniform(state);
    s = s + uniform(state);
    s = s + uniform(state);
    return s * 0.8660254037844386;
}

/* sin(2 pi phase / 2^32) from the cosine table with linear interpolation. */
static double table_sin(uint32_t phase)
{
    uint32_t p = phase - 0x40000000u;          /* sin(t) = cos(t - pi/2) */
    uint32_t idx = p >> 18;
    double frac = (double)(p & 0x3FFFFu) * 0x1p-18;
    double c0 = pare_costab[idx];
    double c1 = pare_costab[(idx + 1u) & 16383u];
    return c0 + (c1 - c0) * frac;
}

static uint32_t phase_step(double freq, uint32_t rate)
{
    /* freq / rate * 2^32, rounded down; only +, *, / and a conversion. */
    double inc = freq / (double)rate * 4294967296.0;
    if (inc < 0.0)
        inc = 0.0;
    if (inc > 4294967295.0)
        inc = 4294967295.0;
    return (uint32_t)inc;
}

static int32_t to_sample(double v, unsigned bits)
{
    const double hi = (double)((1L << (bits - 1u)) - 1);
    const double lo = -(double)(1L << (bits - 1u));
    double r;
    if (v >= hi)
        return (int32_t)hi;
    if (v <= lo)
        return (int32_t)lo;
    /* round half away from zero; the conversion truncates exactly */
    r = v >= 0.0 ? v + 0.5 : v - 0.5;
    return (int32_t)r;
}

typedef struct pink_state {
    double rows[16];
    double sum;
    uint32_t counter;
    uint64_t rng;
} pink_state;

static void pink_init(pink_state *ps, uint64_t seed)
{
    unsigned i;
    memset(ps, 0, sizeof(*ps));
    ps->rng = seed;
    for (i = 0; i < 16; i++) {
        ps->rows[i] = uniform(&ps->rng);
        ps->sum = ps->sum + ps->rows[i];
    }
}

/* Voss-McCartney: row i is renewed every 2^(i+1) samples. Unit RMS is
 * roughly reached with the factor 1/2.4. */
static double pink_next(pink_state *ps)
{
    uint32_t c = ++ps->counter;
    unsigned row = 0;
    double sum = 0.0;
    unsigned i;
    while (row < 15u && !(c & 1u)) {
        c >>= 1;
        row++;
    }
    ps->rows[row] = uniform(&ps->rng);
    for (i = 0; i < 16; i++)
        sum = sum + ps->rows[i];
    ps->sum = sum;
    return (sum + uniform(&ps->rng)) / 2.4;
}

int pts_generate(const pts_params *p, unsigned bits, uint32_t rate, unsigned channels,
                 size_t frames, int32_t *out)
{
    const double fs_amp = (double)(1L << (bits - 1u));
    const int32_t x_max = (int32_t)((1L << (bits - 1u)) - 1);
    const int32_t x_min = -(int32_t)(1L << (bits - 1u));
    unsigned c;
    size_t i;

    if ((bits != 16u && bits != 24u) || channels < 1u || channels > 8u || !rate)
        return -1;

    for (c = 0; c < channels; c++) {
        uint64_t rng = p->seed * 1000003ull + (uint64_t)c * 0x5851F42D4C957F2Dull + 1u;
        pink_state pink;
        uint32_t phase = (uint32_t)c * 0x15555555u;   /* a different phase per channel */
        const double amp = p->level * fs_amp;
        pink_init(&pink, rng ^ 0xA5A5A5A5ull);

        switch (p->kind) {
        case PTS_SILENCE:
            for (i = 0; i < frames; i++)
                out[i * channels + c] = 0;
            break;
        case PTS_DC:
            for (i = 0; i < frames; i++)
                out[i * channels + c] = to_sample(amp, bits);
            break;
        case PTS_WHITE:
        case PTS_CLIPPED_NOISE:
            for (i = 0; i < frames; i++)
                out[i * channels + c] = to_sample(gauss(&rng) * amp, bits);
            break;
        case PTS_PINK:
            for (i = 0; i < frames; i++)
                out[i * channels + c] = to_sample(pink_next(&pink) * amp, bits);
            break;
        case PTS_SINE: {
            uint32_t inc = phase_step((double)p->freq, rate);
            for (i = 0; i < frames; i++) {
                out[i * channels + c] = to_sample(table_sin(phase) * amp, bits);
                phase += inc;
            }
            break;
        }
        case PTS_SWEEP: {
            double f_end = (double)rate * 0.45;
            uint64_t inc0, inc1;
            if (f_end > 20000.0)
                f_end = 20000.0;
            inc0 = phase_step(20.0, rate);
            inc1 = phase_step(f_end, rate);
            for (i = 0; i < frames; i++) {
                uint64_t inc = inc0 + (frames ? (inc1 - inc0) * (uint64_t)i / (uint64_t)frames : 0u);
                out[i * channels + c] = to_sample(table_sin(phase) * amp, bits);
                phase += (uint32_t)inc;
            }
            break;
        }
        case PTS_IMPULSES: {
            size_t period = rate / 10u;
            for (i = 0; i < frames; i++) {
                size_t k = (i + c * 37u) % period;
                double v = 0.0;
                if (k == 0)
                    v = ((i / period) & 1u) ? -amp : amp;
                out[i * channels + c] = to_sample(v, bits);
            }
            break;
        }
        case PTS_SQUARE_FS: {
            uint32_t inc = phase_step((double)(p->freq ? p->freq : 441u), rate);
            for (i = 0; i < frames; i++) {
                out[i * channels + c] = (phase & 0x80000000u) ? x_min : x_max;
                phase += inc;
            }
            break;
        }
        case PTS_FADE: {
            /* Exponential fade to about -130 dB over the file. */
            double env = 1.0;
            double decay = frames ? 1.0 - 15.0 / (double)frames : 1.0;
            uint32_t inc = phase_step(997.0, rate);
            for (i = 0; i < frames; i++) {
                double v = table_sin(phase) * 0.7 + gauss(&rng) * 0.1;
                out[i * channels + c] = to_sample(v * env * fs_amp, bits);
                env = env * decay;
                phase += inc;
            }
            break;
        }
        case PTS_MIX: {
            /* Three notes with two overtones each, a pink noise bed at about
             * -46 dB, and a drum-like noise burst twice a second with a
             * sharp attack and an exponential decay. The burst noise is the
             * same in every channel (seeded by the file seed). */
            static const double notes[3] = { 220.0, 277.18, 329.63 };
            uint32_t ph[9], inc[9];
            uint64_t drum_rng = p->seed * 7919ull + 17u;
            size_t period = rate / 2u;
            double env = 0.0;
            double decay = 1.0 - 60.0 / (double)rate;   /* about 140 ms */
            unsigned j;
            for (j = 0; j < 9; j++) {
                double f = notes[j / 3u] * (double)(j % 3u + 1u);
                inc[j] = phase_step(f, rate);
                ph[j] = phase + (uint32_t)j * 0x0F0F0F0Fu;
            }
            for (i = 0; i < frames; i++) {
                double v = 0.0;
                double drum;
                for (j = 0; j < 9; j++) {
                    double partial = table_sin(ph[j]) * (0.12 / (double)(j % 3u + 1u));
                    v = v + partial;
                    ph[j] += inc[j];
                }
                v = v + pink_next(&pink) * 0.005;
                if (i % period == period / 4u)
                    env = 1.0;
                drum = gauss(&drum_rng) * 0.25 * env;
                env = env * decay;
                v = v + drum;
                out[i * channels + c] = to_sample(v * p->level * fs_amp, bits);
            }
            break;
        }
        default:
            return -1;
        }
        if (p->kind == PTS_CLIPPED_NOISE) {
            /* to_sample already clips; make sure both rails are hit often. */
            for (i = 0; i < frames; i++) {
                int32_t v = out[i * channels + c];
                if (v > x_max)
                    out[i * channels + c] = x_max;
                if (v < x_min)
                    out[i * channels + c] = x_min;
            }
        }
    }
    return 0;
}

/* ---- Running the encoder over a buffer -------------------------------- */

typedef struct collect {
    pts_run *run;
    unsigned channels;
    size_t cap;
} collect;

static void on_block(void *user, const pare_block_info *info)
{
    collect *col = user;
    size_t idx = (size_t)info->block_index * col->channels + info->channel;
    if (idx >= col->cap)
        return;
    col->run->bits_removed[idx] = info->bits_removed;
    col->run->b1[idx] = info->b1;
    col->run->limit[idx] = info->limit;
    col->run->clips[idx] = info->clip_guard_count;
    if (info->channel + 1u == col->channels)
        col->run->blocks = (size_t)info->block_index + 1u;
}

pare_status pts_encode(const pare_config *cfg, unsigned bits, uint32_t rate, unsigned channels,
                       const int32_t *in, size_t frames, size_t write_piece, pts_run *out)
{
    pare_encoder *enc = NULL;
    collect col;
    size_t blocks = (frames + PARE_BLOCK_FRAMES - 1u) / PARE_BLOCK_FRAMES;
    size_t done = 0, got = 0, step = 0;
    pare_status st;

    memset(out, 0, sizeof(*out));
    out->processed = malloc(sizeof(int32_t) * (frames * channels + 1u));
    out->correction = malloc(sizeof(int32_t) * (frames * channels + 1u));
    out->bits_removed = calloc(blocks * channels + 1u, 1);
    out->b1 = calloc(blocks * channels + 1u, 1);
    out->limit = calloc(blocks * channels + 1u, 1);
    out->clips = calloc(blocks * channels + 1u, sizeof(uint16_t));
    if (!out->processed || !out->correction || !out->bits_removed || !out->b1 || !out->limit ||
        !out->clips) {
        pts_run_free(out);
        return PARE_ERR_MEMORY;
    }
    st = pare_encoder_create(cfg, bits, rate, channels, &enc);
    if (st != PARE_OK) {
        pts_run_free(out);
        return st;
    }
    col.run = out;
    col.channels = channels;
    col.cap = blocks * channels;
    pare_encoder_set_block_callback(enc, on_block, &col);

    while (done < frames) {
        size_t n = frames - done;
        if (write_piece) {
            /* vary the piece size: piece, 1, piece * 3 + 7, ... */
            size_t pattern[4] = { write_piece, 1u, write_piece * 3u + 7u, 511u };
            size_t want = pattern[step++ % 4u];
            if (n > want)
                n = want;
        }
        st = pare_encoder_write(enc, in + done * channels, n);
        if (st != PARE_OK)
            goto fail;
        done += n;
        got += pare_encoder_read(enc, out->processed + got * channels,
                                 out->correction + got * channels, frames - got);
    }
    st = pare_encoder_finish(enc);
    if (st != PARE_OK)
        goto fail;
    got += pare_encoder_read(enc, out->processed + got * channels, out->correction + got * channels,
                             frames - got);
    if (got != frames || pare_encoder_available(enc) != 0) {
        st = PARE_ERR_STATE;
        goto fail;
    }
    pare_encoder_digests(enc, out->digest_original, out->digest_processed);
    pare_encoder_chunk(enc, 0, &out->chunk_processed);
    pare_encoder_chunk(enc, 1, &out->chunk_correction);
    out->blocks = blocks;
    pare_encoder_destroy(enc);
    return PARE_OK;
fail:
    pare_encoder_destroy(enc);
    pts_run_free(out);
    return st;
}

void pts_run_free(pts_run *run)
{
    free(run->processed);
    free(run->correction);
    free(run->bits_removed);
    free(run->b1);
    free(run->limit);
    free(run->clips);
    memset(run, 0, sizeof(*run));
}

/* ---- Determinism vectors ---------------------------------------------- */

typedef struct vec_signal {
    const char *name;
    pts_signal kind;
    double level;
    uint32_t freq;
    unsigned bits;
    uint32_t rate;
    unsigned channels;
    size_t frames;
} vec_signal;

static const vec_signal vec_signals[] = {
    { "w16_44_white", PTS_WHITE, 0.03, 0, 16, 44100, 2, 3u * 44100u + 77u },
    { "w16_44_white_quiet", PTS_WHITE, 0.0005, 0, 16, 44100, 2, 44100u },
    { "w16_44_pink", PTS_PINK, 0.1, 0, 16, 44100, 2, 2u * 44100u },
    { "w16_44_sine1k", PTS_SINE, 0.5, 1000, 16, 44100, 2, 44100u },
    { "w16_44_sine15900", PTS_SINE, 0.25, 15900, 16, 44100, 1, 44100u },
    { "w16_44_sine50", PTS_SINE, 0.5, 50, 16, 44100, 1, 44100u },
    { "w16_44_sweep", PTS_SWEEP, 0.5, 0, 16, 44100, 2, 2u * 44100u },
    { "w16_44_mix", PTS_MIX, 0.8, 0, 16, 44100, 2, 3u * 44100u + 300u },
    { "w16_44_fade", PTS_FADE, 1.0, 0, 16, 44100, 2, 2u * 44100u },
    { "w16_44_square_fs", PTS_SQUARE_FS, 1.0, 441, 16, 44100, 2, 44100u },
    { "w16_44_clipped", PTS_CLIPPED_NOISE, 0.7, 0, 16, 44100, 2, 44100u },
    { "w16_44_impulses", PTS_IMPULSES, 0.9, 0, 16, 44100, 2, 44100u },
    { "w16_44_dc", PTS_DC, 0.0002, 0, 16, 44100, 1, 20000u },
    { "w16_44_silence", PTS_SILENCE, 0.0, 0, 16, 44100, 2, 10000u },
    { "w16_44_6ch_mix", PTS_MIX, 0.7, 0, 16, 44100, 6, 44100u },
    { "w16_32_mix", PTS_MIX, 0.7, 0, 16, 32000, 2, 32000u },
    { "w24_48_white", PTS_WHITE, 0.01, 0, 24, 48000, 2, 48000u },
    { "w24_96_mix", PTS_MIX, 0.8, 0, 24, 96000, 2, 96000u + 5u },
    { "w24_96_sine15900", PTS_SINE, 0.3, 15900, 24, 96000, 1, 48000u },
    { "w24_96_pink", PTS_PINK, 0.05, 0, 24, 96000, 2, 48000u },
    { "w24_192_mix", PTS_MIX, 0.8, 0, 24, 192000, 2, 96000u + 3u },
    { "w24_192_white", PTS_WHITE, 0.001, 0, 24, 192000, 1, 48000u },
    { "w24_384_mix", PTS_MIX, 0.8, 0, 24, 384000, 1, 96000u },
    { "w16_44_short513", PTS_WHITE, 0.1, 0, 16, 44100, 1, 513u },
    { "w24_48_short1", PTS_WHITE, 0.1, 0, 24, 48000, 2, 1u },
    { "w16_44_empty", PTS_WHITE, 0.1, 0, 16, 44100, 2, 0u },
};

#define VEC_SIGNALS (sizeof(vec_signals) / sizeof(vec_signals[0]))
#define VEC_HEADER 4u   /* table hash + three window energies (k = 1) */

size_t pts_vector_line_count(void)
{
    return VEC_HEADER + VEC_SIGNALS * 3u * 2u;
}

static void window_energy_line(unsigned n, char *out, size_t cap)
{
    const unsigned step = 16384u / n;
    double energy = 0.0;
    uint64_t bits;
    unsigned i;
    for (i = 0; i < n; i++) {
        double w = 0.5 - 0.5 * pare_costab[i * step];
        double sq = w * w;
        energy = energy + sq;
    }
    memcpy(&bits, &energy, sizeof(bits));
    snprintf(out, cap, "window_energy %u %016llx", n, (unsigned long long)bits);
}

int pts_vector_line(size_t index, char *out, size_t capacity)
{
    static const char *preset_names[3] = { "high", "standard", "portable" };
    const vec_signal *s;
    pts_params p;
    pare_config cfg;
    pts_run run;
    int32_t *in;
    pare_sha256 h;
    uint8_t bdig[32];
    char phex[65], bhex[65];
    uint64_t sum = 0;
    size_t i, count;
    unsigned preset, linked;

    if (index == 0) {
        snprintf(out, capacity, "costab_sha256 %s", pare_costab_sha256_hex);
        return 0;
    }
    if (index < VEC_HEADER) {
        static const unsigned sizes[3] = { 2048u, 512u, 128u };
        window_energy_line(sizes[index - 1u], out, capacity);
        return 0;
    }
    index -= VEC_HEADER;
    if (index >= VEC_SIGNALS * 6u)
        return -1;
    s = &vec_signals[index / 6u];
    preset = (unsigned)(index % 6u) / 2u;
    linked = (unsigned)(index % 2u);

    memset(&p, 0, sizeof(p));
    p.kind = s->kind;
    p.level = s->level;
    p.freq = s->freq;
    p.seed = (uint64_t)(index / 6u) + 1u;
    in = malloc(sizeof(int32_t) * (s->frames * s->channels + 1u));
    if (!in)
        return -1;
    if (pts_generate(&p, s->bits, s->rate, s->channels, s->frames, in) != 0) {
        free(in);
        return -1;
    }
    pare_config_preset((pare_preset)preset, &cfg);
    cfg.channel_mode = linked ? PARE_CHANNELS_LINKED : PARE_CHANNELS_INDEPENDENT;
    if (pts_encode(&cfg, s->bits, s->rate, s->channels, in, s->frames, 0, &run) != PARE_OK) {
        free(in);
        return -1;
    }
    count = run.blocks * s->channels;
    pare_sha256_init(&h);
    pare_sha256_update(&h, run.bits_removed, count);
    pare_sha256_final(&h, bdig);
    for (i = 0; i < count; i++)
        sum += run.bits_removed[i];
    pts_hex(run.digest_processed, 32, phex);
    pts_hex(bdig, 32, bhex);
    snprintf(out, capacity, "%s %s %s %s %s b_sum=%llu blocks=%llu", s->name,
             preset_names[preset], linked ? "linked" : "per_channel", phex, bhex,
             (unsigned long long)sum, (unsigned long long)count);
    pts_run_free(&run);
    free(in);
    return 0;
}
