/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/*
 * Streaming encoder: buffering with look-ahead (Spec 5.4), the per-block
 * decision with all guards (Spec 6 and 7), per-channel and linked modes
 * (Spec 8), the correction signal (Spec 10.1) and the PCM hashes (10.3).
 */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

#include "pare_internal.h"

#include <stdlib.h>
#include <string.h>

/* Input is taken in pieces of this many frames, so the input buffer stays
 * small whatever the caller passes to pare_encoder_write. */
#define PARE_WRITE_PIECE 8192u

struct pare_encoder {
    pare_config config;
    unsigned bits;
    unsigned channels;
    uint32_t rate;
    pare_analysis analysis;

    /* Input, one buffer per channel, holding frames
     * [in_base, in_base + in_len). */
    int32_t *in[PARE_MAX_CHANNELS];
    int64_t in_base;
    size_t in_len, in_cap;
    uint64_t total;
    int finished;

    uint64_t next_block;      /* first frame of the next block to process */
    uint64_t block_index;

    /* Output FIFO, interleaved: frames [out_pos, out_len) are unread. */
    int32_t *out_proc, *out_corr;
    size_t out_pos, out_len, out_cap;

    /* Per-block scratch, one row of 512 per channel. */
    int32_t *y;

    pare_sha256 hash_original, hash_processed;
    uint8_t digest_original[32], digest_processed[32];

    pare_block_callback callback;
    void *callback_user;
};

pare_status pare_encoder_create(const pare_config *config, unsigned bit_depth,
                                uint32_t sample_rate, unsigned channels,
                                pare_encoder **out)
{
    pare_encoder *e;
    pare_status st;
    unsigned c;

    if (!config || !out)
        return PARE_ERR_ARGUMENT;
    *out = NULL;
    st = pare_config_validate(config);
    if (st != PARE_OK)
        return st;
    if (bit_depth != 16u && bit_depth != 24u)
        return PARE_ERR_BIT_DEPTH;
    if (pare_rate_factor(sample_rate) == 0)
        return PARE_ERR_SAMPLE_RATE;
    if (channels < 1u || channels > PARE_MAX_CHANNELS)
        return PARE_ERR_CHANNELS;
    st = pare_self_check();
    if (st != PARE_OK)
        return st;

    e = calloc(1, sizeof(*e));
    if (!e)
        return PARE_ERR_MEMORY;
    e->config = *config;
    e->bits = bit_depth;
    e->channels = channels;
    e->rate = sample_rate;
    st = pare_analysis_init(&e->analysis, sample_rate, config->f_hi);
    if (st != PARE_OK) {
        free(e);
        return st;
    }
    e->in_cap = (size_t)e->analysis.reach_before + PARE_BLOCK_FRAMES +
                (size_t)e->analysis.reach_after + PARE_WRITE_PIECE;
    for (c = 0; c < channels; c++) {
        e->in[c] = malloc(sizeof(int32_t) * e->in_cap);
        if (!e->in[c]) {
            pare_encoder_destroy(e);
            return PARE_ERR_MEMORY;
        }
    }
    e->y = malloc(sizeof(int32_t) * PARE_BLOCK_FRAMES * channels);
    if (!e->y) {
        pare_encoder_destroy(e);
        return PARE_ERR_MEMORY;
    }
    pare_sha256_init(&e->hash_original);
    pare_sha256_init(&e->hash_processed);
    *out = e;
    return PARE_OK;
}

void pare_encoder_destroy(pare_encoder *e)
{
    unsigned c;
    if (!e)
        return;
    pare_analysis_free(&e->analysis);
    for (c = 0; c < PARE_MAX_CHANNELS; c++)
        free(e->in[c]);
    free(e->out_proc);
    free(e->out_corr);
    free(e->y);
    free(e);
}

void pare_encoder_set_block_callback(pare_encoder *e, pare_block_callback callback, void *user)
{
    if (!e)
        return;
    e->callback = callback;
    e->callback_user = user;
}

uint64_t pare_encoder_frames(const pare_encoder *e)
{
    return e ? e->total : 0;
}

size_t pare_encoder_available(const pare_encoder *e)
{
    return e ? e->out_len - e->out_pos : 0;
}

static pare_status out_reserve(pare_encoder *e, size_t frames)
{
    const size_t ch = e->channels;
    if (e->out_pos > 0) {
        size_t left = e->out_len - e->out_pos;
        memmove(e->out_proc, e->out_proc + e->out_pos * ch, sizeof(int32_t) * left * ch);
        memmove(e->out_corr, e->out_corr + e->out_pos * ch, sizeof(int32_t) * left * ch);
        e->out_len = left;
        e->out_pos = 0;
    }
    if (e->out_len + frames > e->out_cap) {
        size_t cap = e->out_cap ? e->out_cap : 4096u;
        int32_t *p, *c;
        while (cap < e->out_len + frames)
            cap *= 2u;
        p = realloc(e->out_proc, sizeof(int32_t) * cap * ch);
        if (!p)
            return PARE_ERR_MEMORY;
        e->out_proc = p;
        c = realloc(e->out_corr, sizeof(int32_t) * cap * ch);
        if (!c)
            return PARE_ERR_MEMORY;
        e->out_corr = c;
        e->out_cap = cap;
    }
    return PARE_OK;
}

/* Round one channel of a block at step 2^b. Returns the error energy E
 * (Spec 7.3) and the number of samples changed by the clipping guard. */
static uint64_t round_channel(const int32_t *x, int32_t *y, unsigned n, unsigned b,
                              unsigned bits, unsigned *clips)
{
    uint64_t energy = 0;
    unsigned i, count = 0;
    for (i = 0; i < n; i++) {
        int clipped;
        int64_t err;
        y[i] = pare_round_inline(x[i], b, bits, &clipped);
        err = (int64_t)x[i] - (int64_t)y[i];
        energy += (uint64_t)(err * err);
        count += (unsigned)clipped;
    }
    *clips = count;
    return energy;
}

/* Spec 7.3: pass if 12 * E <= R * N * 4^b. b = 0 always passes. */
static int error_check(uint64_t energy, unsigned r, unsigned n, unsigned b)
{
    if (b == 0)
        return 1;
    return 12u * energy <= (uint64_t)r * (uint64_t)n * ((uint64_t)1 << (2u * b));
}

static pare_status process_block(pare_encoder *e)
{
    const unsigned ch = e->channels;
    const unsigned d = e->bits;
    const unsigned G = e->config.guard_bits;
    const unsigned R = e->config.error_allowance;
    const uint64_t s0 = e->next_block;
    const unsigned n = (unsigned)((e->total - s0) < PARE_BLOCK_FRAMES ? (e->total - s0)
                                                                      : PARE_BLOCK_FRAMES);
    pare_block_info info[PARE_MAX_CHANNELS];
    unsigned clips[PARE_MAX_CHANNELS] = {0};
    unsigned b1[PARE_MAX_CHANNELS] = {0}, bfinal[PARE_MAX_CHANNELS] = {0};
    const int32_t *x[PARE_MAX_CHANNELS];
    unsigned c, i;
    pare_status st;

    for (c = 0; c < ch; c++) {
        pare_frames src;
        uint32_t peak = 0, ormask = 0;
        unsigned lim_depth, lim_busy, b0, b;
        double floor_value = 0.0;

        x[c] = e->in[c] + ((int64_t)s0 - e->in_base);
        for (i = 0; i < n; i++) {
            int32_t v = x[c][i];
            uint32_t a = v < 0 ? (uint32_t)(-(int64_t)v) : (uint32_t)v;
            if (a > peak)
                peak = a;
            ormask |= (uint32_t)v;
        }

        memset(&info[c], 0, sizeof(info[c]));
        info[c].block_index = e->block_index;
        info[c].first_frame = s0;
        info[c].frames = n;
        info[c].channel = c;
        info[c].silent = ormask == 0;
        if (ormask == 0) {
            info[c].input_zero_bits = (uint8_t)d;
        } else {
            unsigned z = 0;
            while (!(ormask & 1u)) {
                z++;
                ormask >>= 1;
            }
            info[c].input_zero_bits = (uint8_t)z;
        }

        /* Spec 7.4: digital silence has F = 0 and b = 0. The analysis is
         * skipped; the busy guard gives b = 0 for it anyway. */
        if (!info[c].silent) {
            src.base = e->in[c];
            src.base_frame = e->in_base;
            src.valid_from = 0;
            src.valid_to = (int64_t)e->total;
            floor_value = pare_noise_floor(&e->analysis, &src, (int64_t)s0);
        }
        b0 = pare_bits_from_floor(floor_value, e->config.gain, d);

        lim_depth = d > G ? d - G : 0;                      /* 7.1 */
        lim_busy = pare_bitlen(peak);                       /* 7.2 */
        lim_busy = lim_busy > G ? lim_busy - G : 0;
        b = b0;
        if (lim_depth < b)
            b = lim_depth;
        if (lim_busy < b)
            b = lim_busy;
        b1[c] = b;

        info[c].noise_floor = floor_value;
        info[c].b0 = (uint8_t)b0;
        info[c].b1 = (uint8_t)b;
        if (info[c].silent)
            info[c].limit = PARE_LIMIT_SILENT;
        else if (b == b0)
            info[c].limit = PARE_LIMIT_FLOOR;
        else if (lim_busy <= lim_depth)
            info[c].limit = PARE_LIMIT_BUSY;
        else
            info[c].limit = PARE_LIMIT_DEPTH;
    }

    if (e->config.channel_mode == PARE_CHANNELS_LINKED) {
        /* Spec 8.2: one shared b, lowered for all channels until every
         * channel passes the check. */
        unsigned b = b1[0], shared;
        for (c = 1; c < ch; c++)
            if (b1[c] < b)
                b = b1[c];
        shared = b;
        for (;;) {
            int pass = 1;
            for (c = 0; c < ch; c++) {
                uint64_t energy = round_channel(x[c], e->y + c * PARE_BLOCK_FRAMES, n, b, d,
                                                &clips[c]);
                if (!error_check(energy, R, n, b))
                    pass = 0;
            }
            if (pass)
                break;
            b--;
        }
        for (c = 0; c < ch; c++) {
            bfinal[c] = b;
            if (b < shared)
                info[c].limit = PARE_LIMIT_CHECK;
            else if (b < b1[c])
                info[c].limit = PARE_LIMIT_LINKED;
        }
    } else {
        /* Spec 7, step 3, per channel (8.1). */
        for (c = 0; c < ch; c++) {
            unsigned b = b1[c];
            for (;;) {
                uint64_t energy = round_channel(x[c], e->y + c * PARE_BLOCK_FRAMES, n, b, d,
                                                &clips[c]);
                if (error_check(energy, R, n, b))
                    break;
                b--;
            }
            bfinal[c] = b;
            if (b < b1[c])
                info[c].limit = PARE_LIMIT_CHECK;
        }
    }

    st = out_reserve(e, n);
    if (st != PARE_OK)
        return st;
    {
        int32_t *op = e->out_proc + e->out_len * ch;
        int32_t *oc = e->out_corr + e->out_len * ch;
        for (i = 0; i < n; i++) {
            for (c = 0; c < ch; c++) {
                int32_t xv = x[c][i];
                int32_t yv = e->y[c * PARE_BLOCK_FRAMES + i];
                op[i * ch + c] = yv;
                oc[i * ch + c] = xv - yv;   /* Spec 10.1 */
            }
        }
        pare_sha256_update_pcm(&e->hash_processed, op, (size_t)n * ch, d);
        e->out_len += n;
    }

    for (c = 0; c < ch; c++) {
        info[c].bits_removed = (uint8_t)bfinal[c];
        info[c].clip_guard_count = (uint16_t)clips[c];
        if (e->callback)
            e->callback(e->callback_user, &info[c]);
    }
    e->next_block += n;
    e->block_index++;
    return PARE_OK;
}

static pare_status process_ready(pare_encoder *e)
{
    while (e->next_block < e->total) {
        uint64_t need = e->next_block + PARE_BLOCK_FRAMES + (uint64_t)e->analysis.reach_after;
        pare_status st;
        if (!e->finished && e->total < need)
            break;
        st = process_block(e);
        if (st != PARE_OK)
            return st;
    }
    return PARE_OK;
}

/* Drop input frames no later block can read. */
static void compact_input(pare_encoder *e)
{
    int64_t keep = (int64_t)e->next_block - e->analysis.reach_before;
    size_t drop;
    unsigned c;
    if (keep <= e->in_base)
        return;
    drop = (size_t)(keep - e->in_base);
    if (drop > e->in_len)
        drop = e->in_len;
    for (c = 0; c < e->channels; c++)
        memmove(e->in[c], e->in[c] + drop, sizeof(int32_t) * (e->in_len - drop));
    e->in_len -= drop;
    e->in_base += (int64_t)drop;
}

pare_status pare_encoder_write(pare_encoder *e, const int32_t *interleaved, size_t frames)
{
    const int32_t lo = -(int32_t)(1L << (e ? e->bits - 1u : 0));
    const int32_t hi = (int32_t)((1L << (e ? e->bits - 1u : 0)) - 1);
    size_t i, done = 0;

    if (!e || (frames && !interleaved))
        return PARE_ERR_ARGUMENT;
    if (e->finished)
        return PARE_ERR_STATE;
    for (i = 0; i < frames * e->channels; i++)
        if (interleaved[i] < lo || interleaved[i] > hi)
            return PARE_ERR_SAMPLE_RANGE;

    pare_sha256_update_pcm(&e->hash_original, interleaved, frames * e->channels, e->bits);

    while (done < frames) {
        size_t piece = frames - done;
        unsigned c;
        pare_status st;
        if (piece > PARE_WRITE_PIECE)
            piece = PARE_WRITE_PIECE;
        compact_input(e);
        if (e->in_len + piece > e->in_cap) {
            /* Only reached if look-ahead is larger than planned; grow. */
            size_t cap = e->in_cap * 2u;
            while (cap < e->in_len + piece)
                cap *= 2u;
            for (c = 0; c < e->channels; c++) {
                int32_t *p = realloc(e->in[c], sizeof(int32_t) * cap);
                if (!p)
                    return PARE_ERR_MEMORY;
                e->in[c] = p;
            }
            e->in_cap = cap;
        }
        for (i = 0; i < piece; i++)
            for (c = 0; c < e->channels; c++)
                e->in[c][e->in_len + i] = interleaved[(done + i) * e->channels + c];
        e->in_len += piece;
        e->total += piece;
        done += piece;
        st = process_ready(e);
        if (st != PARE_OK)
            return st;
    }
    return PARE_OK;
}

pare_status pare_encoder_finish(pare_encoder *e)
{
    pare_status st;
    pare_sha256 tmp;
    if (!e)
        return PARE_ERR_ARGUMENT;
    if (e->finished)
        return PARE_ERR_STATE;
    e->finished = 1;
    st = process_ready(e);
    if (st != PARE_OK)
        return st;
    tmp = e->hash_original;
    pare_sha256_final(&tmp, e->digest_original);
    tmp = e->hash_processed;
    pare_sha256_final(&tmp, e->digest_processed);
    return PARE_OK;
}

size_t pare_encoder_read(pare_encoder *e, int32_t *processed, int32_t *correction,
                         size_t max_frames)
{
    size_t n, ch;
    if (!e)
        return 0;
    ch = e->channels;
    n = e->out_len - e->out_pos;
    if (n > max_frames)
        n = max_frames;
    if (processed)
        memcpy(processed, e->out_proc + e->out_pos * ch, sizeof(int32_t) * n * ch);
    if (correction)
        memcpy(correction, e->out_corr + e->out_pos * ch, sizeof(int32_t) * n * ch);
    e->out_pos += n;
    if (e->out_pos == e->out_len)
        e->out_pos = e->out_len = 0;
    return n;
}

pare_status pare_encoder_digests(const pare_encoder *e, uint8_t original[32],
                                 uint8_t processed[32])
{
    if (!e)
        return PARE_ERR_ARGUMENT;
    if (!e->finished)
        return PARE_ERR_STATE;
    if (original)
        memcpy(original, e->digest_original, 32);
    if (processed)
        memcpy(processed, e->digest_processed, 32);
    return PARE_OK;
}

pare_status pare_encoder_chunk(const pare_encoder *e, uint8_t role, pare_chunk *out)
{
    if (!e || !out || role > 1u)
        return PARE_ERR_ARGUMENT;
    if (!e->finished)
        return PARE_ERR_STATE;
    memset(out, 0, sizeof(*out));
    out->version = PARE_SPEC_VERSION;
    out->role = role;
    out->preset = (uint8_t)e->config.preset;
    out->channel_mode = (uint8_t)e->config.channel_mode;
    out->gain = e->config.gain;
    out->f_hi = e->config.f_hi;
    out->guard_bits = e->config.guard_bits;
    out->error_allowance = e->config.error_allowance;
    out->frames = e->total;
    memcpy(out->original_sha256, e->digest_original, 32);
    memcpy(out->processed_sha256, e->digest_processed, 32);
    return PARE_OK;
}
