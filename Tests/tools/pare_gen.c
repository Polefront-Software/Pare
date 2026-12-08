/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/*
 * pare-gen: writes generated test signals as WAV files, and compares the
 * PCM of two WAV files. Used by the CLI tests and Tools/bench.py.
 *
 *   pare-gen SIGNAL BITS RATE CHANNELS FRAMES OUT.wav [--level L] [--freq F]
 *            [--seed S] [--extensible] [--valid-bits V] [--extra-chunks]
 *   pare-gen --compare A.wav B.wav
 *   pare-gen --list
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pare.h"
#include "pare_test_support.h"
#include "../../Sources/pare-cli/wav.h"

static int compare(const char *a, const char *b)
{
    wav_reader ra, rb;
    char err[256];
    int32_t *ba, *bb;
    int rc = 0;
    uint64_t frame = 0;
    if (wav_open_read(&ra, a, err, sizeof(err)) != 0) {
        fprintf(stderr, "pare-gen: %s\n", err);
        return 2;
    }
    if (wav_open_read(&rb, b, err, sizeof(err)) != 0) {
        fprintf(stderr, "pare-gen: %s\n", err);
        wav_close_read(&ra);
        return 2;
    }
    if (ra.channels != rb.channels || ra.bits != rb.bits || ra.sample_rate != rb.sample_rate ||
        ra.frames != rb.frames) {
        fprintf(stderr, "pare-gen: formats differ (%u/%u/%u/%llu vs %u/%u/%u/%llu)\n",
                ra.channels, ra.bits, (unsigned)ra.sample_rate, (unsigned long long)ra.frames,
                rb.channels, rb.bits, (unsigned)rb.sample_rate, (unsigned long long)rb.frames);
        wav_close_read(&ra);
        wav_close_read(&rb);
        return 1;
    }
    ba = malloc(sizeof(int32_t) * 65536 * ra.channels);
    bb = malloc(sizeof(int32_t) * 65536 * ra.channels);
    for (;;) {
        size_t na = wav_read_frames(&ra, ba, 65536), nb = wav_read_frames(&rb, bb, 65536);
        if (na != nb) {
            rc = 1;
            break;
        }
        if (!na)
            break;
        if (memcmp(ba, bb, sizeof(int32_t) * na * ra.channels) != 0) {
            size_t i;
            for (i = 0; i < na * ra.channels; i++)
                if (ba[i] != bb[i])
                    break;
            fprintf(stderr, "pare-gen: samples differ at frame %llu\n",
                    (unsigned long long)(frame + i / ra.channels));
            rc = 1;
            break;
        }
        frame += na;
    }
    free(ba);
    free(bb);
    wav_close_read(&ra);
    wav_close_read(&rb);
    return rc;
}

int main(int argc, char **argv)
{
    pts_params p;
    unsigned bits, channels, valid_bits = 0;
    uint32_t rate;
    size_t frames;
    int extensible = 0, extra = 0, i, npos = 0;
    const char *pos[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
    int32_t *x;
    uint8_t fmt[40];
    uint32_t fmt_size;
    wav_writer w;
    wav_chunk chunks[3];
    static uint8_t list_data[] = { 'I', 'N', 'F', 'O', 'I', 'C', 'M', 'T', 6, 0, 0, 0,
                                   't', 'e', 's', 't', '!', 0 };
    static uint8_t md5_data[16] = { 0 };
    static uint8_t tail_data[3] = { 'e', 'n', 'd' };
    char err[256];

    if (argc >= 2 && strcmp(argv[1], "--list") == 0) {
        for (i = 0; i < PTS_SIGNAL_COUNT; i++)
            printf("%s\n", pts_signal_name((pts_signal)i));
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "--compare") == 0)
        return compare(argv[2], argv[3]);
    if (argc < 2) {
        fprintf(stderr, "usage: pare-gen SIGNAL BITS RATE CHANNELS FRAMES OUT.wav [--level L]\n"
                        "                [--freq F] [--seed S] [--extensible] [--valid-bits V]\n"
                        "                [--extra-chunks]\n"
                        "       pare-gen --compare A.wav B.wav\n"
                        "       pare-gen --list\n");
        return 2;
    }
    memset(&p, 0, sizeof(p));
    p.level = 0.5;
    p.freq = 1000;
    p.seed = 1;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--level") == 0 && i + 1 < argc)
            p.level = atof(argv[++i]);
        else if (strcmp(argv[i], "--freq") == 0 && i + 1 < argc)
            p.freq = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc)
            p.seed = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--extensible") == 0)
            extensible = 1;
        else if (strcmp(argv[i], "--valid-bits") == 0 && i + 1 < argc)
            valid_bits = (unsigned)atoi(argv[++i]);
        else if (strcmp(argv[i], "--extra-chunks") == 0)
            extra = 1;
        else if (argv[i][0] == '-' && argv[i][1] == '-') {
            fprintf(stderr, "pare-gen: unknown option %s\n", argv[i]);
            return 2;
        } else if (npos < 6)
            pos[npos++] = argv[i];
        else {
            fprintf(stderr, "pare-gen: too many arguments\n");
            return 2;
        }
    }
    if (npos != 6) {
        fprintf(stderr, "pare-gen: expected SIGNAL BITS RATE CHANNELS FRAMES OUT.wav\n");
        return 2;
    }
    if (pts_signal_parse(pos[0], &p.kind) != 0) {
        fprintf(stderr, "pare-gen: unknown signal %s\n", pos[0]);
        return 2;
    }
    bits = (unsigned)atoi(pos[1]);
    rate = (uint32_t)strtoul(pos[2], NULL, 10);
    channels = (unsigned)atoi(pos[3]);
    frames = (size_t)strtoull(pos[4], NULL, 10);
    if ((bits != 16 && bits != 24) || channels < 1 || channels > 8 || !rate) {
        fprintf(stderr, "pare-gen: bad format\n");
        return 2;
    }
    x = malloc(sizeof(int32_t) * (frames * channels + 1));
    if (!x || pts_generate(&p, bits, rate, channels, frames, x) != 0) {
        fprintf(stderr, "pare-gen: cannot generate\n");
        return 1;
    }
    if (valid_bits && valid_bits < bits) {
        /* zero the padding bits, as a real 20-in-24 file has them */
        size_t k;
        int32_t mask = ~(int32_t)((1u << (bits - valid_bits)) - 1u);
        for (k = 0; k < frames * channels; k++)
            x[k] &= mask;
        extensible = 1;
    }

    memset(fmt, 0, sizeof(fmt));
    fmt[0] = extensible ? 0xFE : 1;
    fmt[1] = extensible ? 0xFF : 0;
    fmt[2] = (uint8_t)channels;
    fmt[4] = (uint8_t)rate;
    fmt[5] = (uint8_t)(rate >> 8);
    fmt[6] = (uint8_t)(rate >> 16);
    fmt[7] = (uint8_t)(rate >> 24);
    {
        uint32_t ba = channels * bits / 8, br = rate * ba;
        fmt[8] = (uint8_t)br;
        fmt[9] = (uint8_t)(br >> 8);
        fmt[10] = (uint8_t)(br >> 16);
        fmt[11] = (uint8_t)(br >> 24);
        fmt[12] = (uint8_t)ba;
    }
    fmt[14] = (uint8_t)bits;
    fmt_size = 16;
    if (extensible) {
        static const uint8_t guid[16] = { 1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38,
                                          0x9b, 0x71 };
        uint32_t mask = channels == 1 ? 0x4u : channels == 2 ? 0x3u : channels == 6 ? 0x3Fu : 0u;
        fmt[16] = 22;
        fmt[18] = (uint8_t)(valid_bits ? valid_bits : bits);
        fmt[20] = (uint8_t)mask;
        memcpy(fmt + 24, guid, 16);
        fmt_size = 40;
    }
    memcpy(chunks[0].id, "LIST", 4);
    chunks[0].size = sizeof(list_data);
    chunks[0].data = list_data;
    chunks[0].after_data = 0;
    memcpy(chunks[1].id, "md5 ", 4);
    chunks[1].size = sizeof(md5_data);
    chunks[1].data = md5_data;
    chunks[1].after_data = 0;
    memcpy(chunks[2].id, "tail", 4);
    chunks[2].size = sizeof(tail_data);
    chunks[2].data = tail_data;
    chunks[2].after_data = 1;

    if (wav_open_write(&w, pos[5], fmt, fmt_size, channels, bits, frames, chunks, extra ? 3 : 0,
                       0, err, sizeof(err)) != 0 ||
        wav_write_frames(&w, x, frames) != 0 || wav_close_write(&w, NULL, err, sizeof(err)) != 0) {
        fprintf(stderr, "pare-gen: %s\n", err);
        free(x);
        return 1;
    }
    free(x);
    return 0;
}
