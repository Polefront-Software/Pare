/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/* The `pare` chunk and its Vorbis comment form (Spec 10.3). */

#include "pare.h"

#include <stdio.h>
#include <string.h>

static void put_le(uint8_t *p, uint64_t v, unsigned bytes)
{
    unsigned i;
    for (i = 0; i < bytes; i++)
        p[i] = (uint8_t)(v >> (8u * i));
}

static uint64_t get_le(const uint8_t *p, unsigned bytes)
{
    uint64_t v = 0;
    unsigned i;
    for (i = 0; i < bytes; i++)
        v |= (uint64_t)p[i] << (8u * i);
    return v;
}

void pare_chunk_encode(const pare_chunk *c, uint8_t out[PARE_CHUNK_SIZE])
{
    uint64_t gain_bits;
    memset(out, 0, PARE_CHUNK_SIZE);
    memcpy(&gain_bits, &c->gain, sizeof(gain_bits));
    put_le(out + 0, c->version, 2);
    out[2] = c->role;
    out[3] = c->preset;
    out[4] = c->channel_mode;
    /* 5 ... 7 reserved, 0 */
    put_le(out + 8, gain_bits, 8);
    put_le(out + 16, c->f_hi, 4);
    out[20] = c->guard_bits;
    out[21] = c->error_allowance;
    /* 22 ... 23 reserved, 0 */
    put_le(out + 24, c->frames, 8);
    memcpy(out + 32, c->original_sha256, 32);
    memcpy(out + 64, c->processed_sha256, 32);
}

pare_status pare_chunk_decode(const uint8_t *data, size_t size, pare_chunk *c)
{
    uint64_t gain_bits;
    if (!data || !c)
        return PARE_ERR_ARGUMENT;
    if (size < PARE_CHUNK_SIZE)
        return PARE_ERR_FORMAT;
    memset(c, 0, sizeof(*c));
    c->version = (uint16_t)get_le(data, 2);
    if (c->version != PARE_SPEC_VERSION)
        return PARE_ERR_FORMAT;
    c->role = data[2];
    c->preset = data[3];
    c->channel_mode = data[4];
    gain_bits = get_le(data + 8, 8);
    memcpy(&c->gain, &gain_bits, sizeof(gain_bits));
    c->f_hi = (uint32_t)get_le(data + 16, 4);
    c->guard_bits = data[20];
    c->error_allowance = data[21];
    c->frames = get_le(data + 24, 8);
    memcpy(c->original_sha256, data + 32, 32);
    memcpy(c->processed_sha256, data + 64, 32);
    if (c->role > 1u || c->channel_mode > 1u)
        return PARE_ERR_FORMAT;
    return PARE_OK;
}

/* Hexadecimal float with a fixed form on every platform:
 * "0x1.8p+0", "0x1p-2", "0x0p+0". printf("%a") is not used because its
 * form differs between C libraries. */
static void format_hex_double(double v, char out[40])
{
    static const char digits[] = "0123456789abcdef";
    uint64_t bits, mant;
    int exp2;
    char *p = out;
    char frac[14];
    int nfrac = 0, i;

    memcpy(&bits, &v, sizeof(bits));
    if (bits >> 63)
        *p++ = '-';
    exp2 = (int)((bits >> 52) & 0x7ffu);
    mant = bits & 0xfffffffffffffull;
    if (exp2 == 0x7ff) {
        memcpy(p, mant ? "nan" : "inf", 4);
        return;
    }
    for (i = 0; i < 13; i++) {
        frac[i] = digits[(mant >> (48 - 4 * i)) & 15u];
        if (frac[i] != '0')
            nfrac = i + 1;
    }
    *p++ = '0';
    *p++ = 'x';
    if (exp2 == 0) {
        *p++ = '0';
        exp2 = mant ? -1022 : 0;
    } else {
        *p++ = '1';
        exp2 -= 1023;
    }
    if (nfrac) {
        *p++ = '.';
        memcpy(p, frac, (size_t)nfrac);
        p += nfrac;
    }
    snprintf(p, (size_t)(out + 40 - p), "p%+d", exp2);
}

size_t pare_chunk_format_vorbis(const pare_chunk *c, char *out, size_t capacity)
{
    static const char digits[] = "0123456789abcdef";
    char gain[40], orig[65], proc[65], text[512];
    unsigned i;
    int n;

    format_hex_double(c->gain, gain);
    for (i = 0; i < 32; i++) {
        orig[2 * i] = digits[c->original_sha256[i] >> 4];
        orig[2 * i + 1] = digits[c->original_sha256[i] & 15u];
        proc[2 * i] = digits[c->processed_sha256[i] >> 4];
        proc[2 * i + 1] = digits[c->processed_sha256[i] & 15u];
    }
    orig[64] = proc[64] = '\0';
    n = snprintf(text, sizeof(text),
                 "PARE_VERSION=%u\nPARE_ROLE=%u\nPARE_PRESET=%u\nPARE_CHANNEL_MODE=%u\n"
                 "PARE_GAIN=%s\nPARE_F_HI=%lu\nPARE_G=%u\nPARE_R=%u\nPARE_FRAMES=%llu\n"
                 "PARE_ORIGINAL_SHA256=%s\nPARE_PROCESSED_SHA256=%s\n",
                 (unsigned)c->version, (unsigned)c->role, (unsigned)c->preset,
                 (unsigned)c->channel_mode, gain, (unsigned long)c->f_hi,
                 (unsigned)c->guard_bits, (unsigned)c->error_allowance,
                 (unsigned long long)c->frames, orig, proc);
    if (n < 0)
        return 0;
    if (out && capacity) {
        size_t copy = (size_t)n < capacity - 1u ? (size_t)n : capacity - 1u;
        memcpy(out, text, copy);
        out[copy] = '\0';
    }
    return (size_t)n;
}
