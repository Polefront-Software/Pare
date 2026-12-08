/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/*
 * Presets, bit decisions, rounding, self-check and restore
 * (Spec 6, 7, 9, 10.4 and 11).
 */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

#include "pare_internal.h"

#include <string.h>

const char *pare_status_string(pare_status status)
{
    switch (status) {
    case PARE_OK: return "ok";
    case PARE_ERR_ARGUMENT: return "invalid argument";
    case PARE_ERR_BIT_DEPTH: return "unsupported bit depth (only 16 and 24 bit integer PCM)";
    case PARE_ERR_SAMPLE_RATE: return "unsupported sample rate (32000 to 384000 Hz)";
    case PARE_ERR_CHANNELS: return "unsupported channel count (1 to 8)";
    case PARE_ERR_MEMORY: return "out of memory";
    case PARE_ERR_STATE: return "call not allowed in this state";
    case PARE_ERR_SELF_CHECK: return "self-check failed (cosine table or floating-point contraction)";
    case PARE_ERR_SAMPLE_RANGE: return "sample outside the range of the bit depth";
    case PARE_ERR_MISMATCH: return "files do not belong together";
    case PARE_ERR_FORMAT: return "malformed pare chunk";
    }
    return "unknown status";
}

pare_status pare_config_preset(pare_preset preset, pare_config *out)
{
    /* Spec 9.2, starting values. The gains are powers of two, exact in
     * binary64: high +6.02 dB, standard 0 dB, portable -6.02 dB. */
    if (!out)
        return PARE_ERR_ARGUMENT;
    memset(out, 0, sizeof(*out));
    switch (preset) {
    case PARE_PRESET_HIGH: out->gain = 0x1p-2; break;
    case PARE_PRESET_STANDARD: out->gain = 0x1p+0; break;
    case PARE_PRESET_PORTABLE: out->gain = 0x1p+2; break;
    case PARE_PRESET_CUSTOM:
    default:
        return PARE_ERR_ARGUMENT;
    }
    out->preset = preset;
    out->f_hi = 16000u;
    out->guard_bits = 3u;
    out->error_allowance = 2u;
    out->channel_mode = PARE_CHANNELS_INDEPENDENT;
    return PARE_OK;
}

pare_status pare_config_validate(const pare_config *c)
{
    if (!c)
        return PARE_ERR_ARGUMENT;
    /* gain must be finite and > 0; written so that NaN fails too. */
    if (!(c->gain > 0.0) || !(c->gain <= DBL_MAX))
        return PARE_ERR_ARGUMENT;
    if (c->f_hi <= 20u)
        return PARE_ERR_ARGUMENT;
    if (c->guard_bits < 1u || c->error_allowance < 1u)
        return PARE_ERR_ARGUMENT;
    if (c->channel_mode != PARE_CHANNELS_INDEPENDENT && c->channel_mode != PARE_CHANNELS_LINKED)
        return PARE_ERR_ARGUMENT;
    if (c->preset != PARE_PRESET_HIGH && c->preset != PARE_PRESET_STANDARD &&
        c->preset != PARE_PRESET_PORTABLE && c->preset != PARE_PRESET_CUSTOM)
        return PARE_ERR_ARGUMENT;
    return PARE_OK;
}

unsigned pare_bitlen(uint32_t v)
{
    unsigned n = 0;
    while (v) {
        n++;
        v >>= 1;
    }
    return n;
}

int32_t pare_round_sample(int32_t x, unsigned b, unsigned bit_depth, int *clipped)
{
    int c = 0;
    int32_t y = pare_round_inline(x, b, bit_depth, &c);
    if (clipped)
        *clipped = c;
    return y;
}

unsigned pare_bits_from_floor(double noise_floor, double gain, unsigned bit_depth)
{
    /* Spec 6.2: T = (F * g) * 12.0; largest b in 0 ... d with 4^b <= T. */
    const double fg = noise_floor * gain;
    const double t = fg * 12.0;
    unsigned b;
    if (!(t >= 1.0))
        return 0;
    for (b = bit_depth; b > 0; b--) {
        const double p4 = (double)((uint64_t)1 << (2u * b));   /* exact for b <= 26 */
        if (p4 <= t)
            return b;
    }
    return 0;
}

pare_status pare_self_check(void)
{
    pare_sha256 ctx;
    uint8_t digest[32];
    char hex[65];
    static const char digits[] = "0123456789abcdef";
    unsigned i;

    if (!pare_fp_contract_is_off())
        return PARE_ERR_SELF_CHECK;

    pare_sha256_init(&ctx);
    for (i = 0; i < PARE_COSTAB_SIZE; i++) {
        uint64_t bits;
        uint8_t le[8];
        unsigned j;
        memcpy(&bits, &pare_costab[i], sizeof(bits));
        for (j = 0; j < 8; j++)
            le[j] = (uint8_t)(bits >> (8u * j));
        pare_sha256_update(&ctx, le, sizeof(le));
    }
    pare_sha256_final(&ctx, digest);
    for (i = 0; i < 32; i++) {
        hex[2 * i] = digits[digest[i] >> 4];
        hex[2 * i + 1] = digits[digest[i] & 15u];
    }
    hex[64] = '\0';
    if (memcmp(hex, pare_costab_sha256_hex, 64) != 0)
        return PARE_ERR_SELF_CHECK;
    return PARE_OK;
}

pare_status pare_restore_samples(const int32_t *processed, const int32_t *correction,
                                 size_t samples, unsigned bit_depth, int32_t *out)
{
    /* Spec 10.4 steps 2 and 3. */
    int64_t lo, hi;
    size_t i;
    pare_status status = PARE_OK;

    if (bit_depth != 16u && bit_depth != 24u)
        return PARE_ERR_BIT_DEPTH;
    if (samples && (!processed || !correction || !out))
        return PARE_ERR_ARGUMENT;
    lo = -((int64_t)1 << (bit_depth - 1u));
    hi = ((int64_t)1 << (bit_depth - 1u)) - 1;
    for (i = 0; i < samples; i++) {
        int64_t x = (int64_t)processed[i] + (int64_t)correction[i];
        if (x < lo || x > hi) {
            status = PARE_ERR_SAMPLE_RANGE;
            x = 0;
        }
        out[i] = (int32_t)x;
    }
    return status;
}
