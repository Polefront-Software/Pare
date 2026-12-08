/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/*
 * pare: command-line tool for the Pare reference implementation.
 *
 *   pare encode in.wav out.wav [--preset high|standard|portable]
 *               [--correction corr.wav] [--linked] [--report r.json] [--quiet]
 *   pare restore out.wav corr.wav restored.wav [--quiet]
 *   pare stats in.wav [--preset P] [--linked] [--detail] [--report r.json]
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1   /* clock_gettime and friends on macOS */
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pare.h"
#include "wav.h"

#define IO_FRAMES 65536u

static const char *limit_names[6] = { "silent", "floor", "depth", "busy", "check", "linked" };

typedef struct run_stats {
    unsigned channels;
    uint64_t blocks;
    uint64_t sum_b[PARE_MAX_CHANNELS];
    uint64_t hist[25];
    uint64_t silent;
    uint64_t limits[6];
    uint64_t clip_samples;
    uint64_t clip_blocks;
    uint64_t sum_z;
    FILE *table;
    int detail;
    pare_block_info row[PARE_MAX_CHANNELS];
} run_stats;

static double now_seconds(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void on_block(void *user, const pare_block_info *info)
{
    run_stats *s = user;
    s->sum_b[info->channel] += info->bits_removed;
    s->hist[info->bits_removed < 25 ? info->bits_removed : 24]++;
    s->silent += info->silent;
    s->limits[info->limit < 6 ? info->limit : 0]++;
    s->clip_samples += info->clip_guard_count;
    s->clip_blocks += info->clip_guard_count ? 1u : 0u;
    s->sum_z += info->input_zero_bits;
    if (info->channel == 0)
        s->blocks++;
    if (s->table) {
        s->row[info->channel] = *info;
        if (info->channel + 1u == s->channels) {
            unsigned c;
            fprintf(s->table, "%llu\t%llu\t%u", (unsigned long long)info->block_index,
                    (unsigned long long)info->first_frame, info->frames);
            for (c = 0; c < s->channels; c++) {
                const pare_block_info *r = &s->row[c];
                if (s->detail)
                    fprintf(s->table, "\t%u/%u/%u/%s/z%u/F%.6g", r->bits_removed, r->b0, r->b1,
                            limit_names[r->limit < 6 ? r->limit : 0], r->input_zero_bits,
                            r->noise_floor);
                else
                    fprintf(s->table, "\t%u", r->bits_removed);
            }
            fputc('\n', s->table);
        }
    }
}

static const char *preset_name(pare_preset p)
{
    switch (p) {
    case PARE_PRESET_HIGH: return "high";
    case PARE_PRESET_STANDARD: return "standard";
    case PARE_PRESET_PORTABLE: return "portable";
    default: return "custom";
    }
}

static int parse_preset(const char *s, pare_preset *out)
{
    if (strcmp(s, "high") == 0)
        *out = PARE_PRESET_HIGH;
    else if (strcmp(s, "standard") == 0)
        *out = PARE_PRESET_STANDARD;
    else if (strcmp(s, "portable") == 0)
        *out = PARE_PRESET_PORTABLE;
    else
        return -1;
    return 0;
}

static void print_summary(FILE *out, const run_stats *s, const wav_reader *r,
                          const pare_config *cfg, double seconds)
{
    const uint64_t bc = s->blocks * s->channels;
    const double duration = (double)r->frames / (double)r->sample_rate;
    uint64_t total_b = 0;
    unsigned c, i;
    for (c = 0; c < s->channels; c++)
        total_b += s->sum_b[c];
    fprintf(out, "pare: %llu frames, %u ch, %u bit, %u Hz, preset %s, %s\n",
            (unsigned long long)r->frames, r->channels, r->bits, (unsigned)r->sample_rate,
            preset_name(cfg->preset),
            cfg->channel_mode == PARE_CHANNELS_LINKED ? "linked" : "per channel");
    if (r->valid_bits < r->bits)
        fprintf(out, "  input: %u valid bits in a %u-bit container (%u padding bits)\n",
                r->valid_bits, r->bits, r->bits - r->valid_bits);
    fprintf(out, "  blocks: %llu\n", (unsigned long long)s->blocks);
    if (!bc) {
        fprintf(out, "  (no audio)\n");
        return;
    }
    fprintf(out, "  average bits removed: %.3f (", (double)total_b / (double)bc);
    for (c = 0; c < s->channels; c++)
        fprintf(out, "%sch%u %.3f", c ? ", " : "", c,
                (double)s->sum_b[c] / (double)s->blocks);
    fprintf(out, ")\n");
    fprintf(out, "  average zero low bits in input: %.3f\n", (double)s->sum_z / (double)bc);
    fprintf(out, "  silent blocks: %.2f%%\n", 100.0 * (double)s->silent / (double)bc);
    fprintf(out, "  set by:");
    for (i = 0; i < 6; i++)
        fprintf(out, " %s %.2f%%", limit_names[i], 100.0 * (double)s->limits[i] / (double)bc);
    fprintf(out, "\n  clipping guard: %llu samples in %llu block-channels\n",
            (unsigned long long)s->clip_samples, (unsigned long long)s->clip_blocks);
    fprintf(out, "  histogram of b:");
    for (i = 0; i < 25; i++)
        if (s->hist[i])
            fprintf(out, " %u:%llu", i, (unsigned long long)s->hist[i]);
    fprintf(out, "\n");
    if (seconds > 0.0)
        fprintf(out, "  time: %.3f s, %.1fx real time\n", seconds, duration / seconds);
}

static int write_report(const char *path, const run_stats *s, const wav_reader *r,
                        const pare_config *cfg, double seconds)
{
    const uint64_t bc = s->blocks * s->channels;
    const double duration = (double)r->frames / (double)r->sample_rate;
    uint64_t total_b = 0;
    unsigned c, i;
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    for (c = 0; c < s->channels; c++)
        total_b += s->sum_b[c];
    fprintf(f, "{\n  \"frames\": %llu,\n  \"channels\": %u,\n  \"bits\": %u,\n"
               "  \"sample_rate\": %u,\n  \"preset\": \"%s\",\n  \"linked\": %s,\n"
               "  \"blocks\": %llu,\n",
            (unsigned long long)r->frames, r->channels, r->bits, (unsigned)r->sample_rate,
            preset_name(cfg->preset),
            cfg->channel_mode == PARE_CHANNELS_LINKED ? "true" : "false",
            (unsigned long long)s->blocks);
    fprintf(f, "  \"average_bits_removed\": %.6f,\n", bc ? (double)total_b / (double)bc : 0.0);
    fprintf(f, "  \"average_bits_removed_per_channel\": [");
    for (c = 0; c < s->channels; c++)
        fprintf(f, "%s%.6f", c ? ", " : "", s->blocks ? (double)s->sum_b[c] / (double)s->blocks : 0.0);
    fprintf(f, "],\n  \"silent_share\": %.6f,\n", bc ? (double)s->silent / (double)bc : 0.0);
    fprintf(f, "  \"set_by\": {");
    for (i = 0; i < 6; i++)
        fprintf(f, "%s\"%s\": %llu", i ? ", " : "", limit_names[i], (unsigned long long)s->limits[i]);
    fprintf(f, "},\n  \"clip_guard_samples\": %llu,\n", (unsigned long long)s->clip_samples);
    fprintf(f, "  \"histogram\": [");
    for (i = 0; i < 25; i++)
        fprintf(f, "%s%llu", i ? ", " : "", (unsigned long long)s->hist[i]);
    fprintf(f, "],\n  \"seconds\": %.6f,\n  \"duration\": %.6f\n}\n", seconds, duration);
    return fclose(f) == 0 ? 0 : -1;
}

static void usage(FILE *out)
{
    fprintf(out,
            "usage:\n"
            "  pare encode IN.wav OUT.wav [--preset high|standard|portable]\n"
            "              [--correction CORR.wav] [--linked] [--report R.json] [--quiet]\n"
            "  pare restore OUT.wav CORR.wav RESTORED.wav [--quiet]\n"
            "  pare stats IN.wav [--preset P] [--linked] [--detail] [--report R.json]\n"
            "  pare version\n");
}

/* Shared by encode and stats: run the encoder over the reader. Output
 * writers may be NULL. */
static int run_encoder(wav_reader *r, const pare_config *cfg, run_stats *stats,
                       wav_writer *proc_w, wav_writer *corr_w, pare_chunk *proc_chunk,
                       pare_chunk *corr_chunk)
{
    pare_encoder *enc = NULL;
    int32_t *in = NULL, *proc = NULL, *corr = NULL;
    pare_status st;
    int rc = -1;
    size_t cap = IO_FRAMES;

    st = pare_encoder_create(cfg, r->bits, r->sample_rate, r->channels, &enc);
    if (st != PARE_OK) {
        fprintf(stderr, "pare: %s\n", pare_status_string(st));
        return -1;
    }
    pare_encoder_set_block_callback(enc, on_block, stats);
    in = malloc(sizeof(int32_t) * cap * r->channels);
    proc = malloc(sizeof(int32_t) * cap * r->channels);
    corr = malloc(sizeof(int32_t) * cap * r->channels);
    if (!in || !proc || !corr) {
        fprintf(stderr, "pare: out of memory\n");
        goto done;
    }
    for (;;) {
        size_t n = wav_read_frames(r, in, cap), m;
        int last = n < cap;
        if (n) {
            st = pare_encoder_write(enc, in, n);
            if (st != PARE_OK) {
                fprintf(stderr, "pare: %s\n", pare_status_string(st));
                goto done;
            }
        }
        if (last) {
            st = pare_encoder_finish(enc);
            if (st != PARE_OK) {
                fprintf(stderr, "pare: %s\n", pare_status_string(st));
                goto done;
            }
        }
        while ((m = pare_encoder_read(enc, proc, corr, cap)) > 0) {
            if ((proc_w && wav_write_frames(proc_w, proc, m) != 0) ||
                (corr_w && wav_write_frames(corr_w, corr, m) != 0)) {
                fprintf(stderr, "pare: write error\n");
                goto done;
            }
        }
        if (last)
            break;
    }
    if (r->frames_read != r->frames) {
        fprintf(stderr, "pare: input ended after %llu of %llu frames\n",
                (unsigned long long)r->frames_read, (unsigned long long)r->frames);
        goto done;
    }
    if (proc_chunk)
        pare_encoder_chunk(enc, 0, proc_chunk);
    if (corr_chunk)
        pare_encoder_chunk(enc, 1, corr_chunk);
    rc = 0;
done:
    free(in);
    free(proc);
    free(corr);
    pare_encoder_destroy(enc);
    return rc;
}

static int check_input(const wav_reader *r, const char *path)
{
    if (pare_rate_factor(r->sample_rate) == 0) {
        fprintf(stderr, "pare: %s: sample rate %u Hz is not supported (32000 to 384000 Hz)\n",
                path, (unsigned)r->sample_rate);
        return -1;
    }
    if (r->data_truncated)
        fprintf(stderr, "pare: warning: %s: data chunk is cut short; using %llu whole frames\n",
                path, (unsigned long long)r->frames);
    if (r->has_pare)
        fprintf(stderr, "pare: warning: %s already has a pare chunk; it is not copied\n", path);
    return 0;
}

static int cmd_encode(int argc, char **argv)
{
    const char *in_path = NULL, *out_path = NULL, *corr_path = NULL, *report = NULL;
    pare_preset preset = PARE_PRESET_STANDARD;
    int linked = 0, quiet = 0, i, rc = 1;
    pare_config cfg;
    wav_reader r;
    wav_writer pw, cw;
    run_stats stats;
    pare_chunk pc, cc;
    char err[256];
    double t0;

    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--preset") == 0 && i + 1 < argc) {
            if (parse_preset(argv[++i], &preset) != 0) {
                fprintf(stderr, "pare: unknown preset '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--correction") == 0 && i + 1 < argc) {
            corr_path = argv[++i];
        } else if (strcmp(argv[i], "--report") == 0 && i + 1 < argc) {
            report = argv[++i];
        } else if (strcmp(argv[i], "--linked") == 0) {
            linked = 1;
        } else if (strcmp(argv[i], "--quiet") == 0) {
            quiet = 1;
        } else if (argv[i][0] == '-' && argv[i][1]) {
            fprintf(stderr, "pare: unknown option '%s'\n", argv[i]);
            return 2;
        } else if (!in_path) {
            in_path = argv[i];
        } else if (!out_path) {
            out_path = argv[i];
        } else {
            usage(stderr);
            return 2;
        }
    }
    if (!in_path || !out_path) {
        usage(stderr);
        return 2;
    }
    if (strcmp(in_path, out_path) == 0 || (corr_path && (strcmp(corr_path, in_path) == 0 ||
                                                        strcmp(corr_path, out_path) == 0))) {
        fprintf(stderr, "pare: input and output files must differ\n");
        return 2;
    }
    pare_config_preset(preset, &cfg);
    cfg.channel_mode = linked ? PARE_CHANNELS_LINKED : PARE_CHANNELS_INDEPENDENT;

    if (wav_open_read(&r, in_path, err, sizeof(err)) != 0) {
        fprintf(stderr, "pare: %s\n", err);
        return 1;
    }
    if (check_input(&r, in_path) != 0) {
        wav_close_read(&r);
        return 1;
    }
    if (r.dropped_checksum_chunks && !quiet)
        fprintf(stderr, "pare: dropped %u checksum chunk(s) from the output\n",
                r.dropped_checksum_chunks);

    memset(&stats, 0, sizeof(stats));
    stats.channels = r.channels;
    if (wav_open_write(&pw, out_path, r.fmt, r.fmt_size, r.channels, r.bits, r.frames,
                       r.chunks, r.chunk_count, 1, err, sizeof(err)) != 0) {
        fprintf(stderr, "pare: %s\n", err);
        wav_close_read(&r);
        return 1;
    }
    if (corr_path && wav_open_write(&cw, corr_path, r.fmt, r.fmt_size, r.channels, r.bits,
                                    r.frames, NULL, 0, 1, err, sizeof(err)) != 0) {
        fprintf(stderr, "pare: %s\n", err);
        wav_abort_write(&pw);
        remove(out_path);
        wav_close_read(&r);
        return 1;
    }

    t0 = now_seconds();
    if (run_encoder(&r, &cfg, &stats, &pw, corr_path ? &cw : NULL, &pc, &cc) != 0) {
        wav_abort_write(&pw);
        remove(out_path);
        if (corr_path) {
            wav_abort_write(&cw);
            remove(corr_path);
        }
        goto out;
    }
    if (wav_close_write(&pw, &pc, err, sizeof(err)) != 0) {
        fprintf(stderr, "pare: %s: %s\n", out_path, err);
        if (corr_path)
            wav_abort_write(&cw);
        goto out;
    }
    if (corr_path && wav_close_write(&cw, &cc, err, sizeof(err)) != 0) {
        fprintf(stderr, "pare: %s: %s\n", corr_path, err);
        goto out;
    }
    {
        double secs = now_seconds() - t0;
        if (!quiet)
            print_summary(stderr, &stats, &r, &cfg, secs);
        if (report && write_report(report, &stats, &r, &cfg, secs) != 0) {
            fprintf(stderr, "pare: cannot write %s\n", report);
            goto out;
        }
    }
    rc = 0;
out:
    wav_close_read(&r);
    return rc;
}

static int same_digest(const uint8_t a[32], const uint8_t b[32])
{
    return memcmp(a, b, 32) == 0;
}

static int cmd_restore(int argc, char **argv)
{
    const char *paths[3] = { NULL, NULL, NULL };
    int npaths = 0, quiet = 0, i, rc = 1, verify;
    wav_reader pr, cr;
    wav_writer w;
    char err[256];
    int32_t *pbuf = NULL, *cbuf = NULL, *obuf = NULL;
    pare_sha256 hp, ho;
    uint8_t dp[32], dor[32];

    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--quiet") == 0)
            quiet = 1;
        else if (argv[i][0] == '-' && argv[i][1]) {
            fprintf(stderr, "pare: unknown option '%s'\n", argv[i]);
            return 2;
        } else if (npaths < 3)
            paths[npaths++] = argv[i];
        else {
            usage(stderr);
            return 2;
        }
    }
    if (npaths != 3) {
        usage(stderr);
        return 2;
    }
    if (strcmp(paths[2], paths[0]) == 0 || strcmp(paths[2], paths[1]) == 0) {
        fprintf(stderr, "pare: input and output files must differ\n");
        return 2;
    }
    if (wav_open_read(&pr, paths[0], err, sizeof(err)) != 0) {
        fprintf(stderr, "pare: %s\n", err);
        return 1;
    }
    if (wav_open_read(&cr, paths[1], err, sizeof(err)) != 0) {
        fprintf(stderr, "pare: %s\n", err);
        wav_close_read(&pr);
        return 1;
    }

    /* Spec 10.4 step 1. */
    if (pr.sample_rate != cr.sample_rate || pr.bits != cr.bits || pr.channels != cr.channels ||
        pr.frames != cr.frames || pr.channel_mask != cr.channel_mask) {
        fprintf(stderr, "pare: the processed and correction files have different formats or lengths\n");
        goto out;
    }
    if (cr.has_pare && cr.pare.role != 1u) {
        fprintf(stderr, "pare: %s is not a correction file (pare chunk role %u)\n", paths[1],
                cr.pare.role);
        goto out;
    }
    if (pr.has_pare && pr.pare.role != 0u) {
        fprintf(stderr, "pare: %s is not a processed file (pare chunk role %u)\n", paths[0],
                pr.pare.role);
        goto out;
    }
    verify = cr.has_pare;
    if (!verify)
        fprintf(stderr, "pare: warning: %s has no pare chunk; the hashes cannot be checked\n",
                paths[1]);
    if (verify && cr.pare.frames != cr.frames) {
        fprintf(stderr, "pare: frame count in the pare chunk does not match the correction file\n");
        goto out;
    }
    if (verify && pr.has_pare &&
        !same_digest(pr.pare.processed_sha256, cr.pare.processed_sha256)) {
        fprintf(stderr, "pare: the correction file belongs to a different processed file\n");
        goto out;
    }

    if (wav_open_write(&w, paths[2], pr.fmt, pr.fmt_size, pr.channels, pr.bits, pr.frames,
                       pr.chunks, pr.chunk_count, 0, err, sizeof(err)) != 0) {
        fprintf(stderr, "pare: %s\n", err);
        goto out;
    }
    pbuf = malloc(sizeof(int32_t) * IO_FRAMES * pr.channels);
    cbuf = malloc(sizeof(int32_t) * IO_FRAMES * pr.channels);
    obuf = malloc(sizeof(int32_t) * IO_FRAMES * pr.channels);
    if (!pbuf || !cbuf || !obuf) {
        fprintf(stderr, "pare: out of memory\n");
        goto fail_out;
    }
    pare_sha256_init(&hp);
    pare_sha256_init(&ho);
    for (;;) {
        size_t n = wav_read_frames(&pr, pbuf, IO_FRAMES);
        size_t m = wav_read_frames(&cr, cbuf, IO_FRAMES);
        pare_status st;
        if (n != m) {
            fprintf(stderr, "pare: read error\n");
            goto fail_out;
        }
        if (!n)
            break;
        /* Spec 10.4 steps 2 and 3. */
        st = pare_restore_samples(pbuf, cbuf, n * pr.channels, pr.bits, obuf);
        if (st != PARE_OK) {
            fprintf(stderr, "pare: a restored sample is out of range; the files do not belong together\n");
            goto fail_out;
        }
        pare_sha256_update_pcm(&hp, pbuf, n * pr.channels, pr.bits);
        pare_sha256_update_pcm(&ho, obuf, n * pr.channels, pr.bits);
        if (wav_write_frames(&w, obuf, n) != 0) {
            fprintf(stderr, "pare: write error\n");
            goto fail_out;
        }
    }
    if (pr.frames_read != pr.frames || cr.frames_read != cr.frames) {
        fprintf(stderr, "pare: an input file ended early\n");
        goto fail_out;
    }
    pare_sha256_final(&hp, dp);
    pare_sha256_final(&ho, dor);
    if (verify && !same_digest(dp, cr.pare.processed_sha256)) {
        fprintf(stderr, "pare: the processed audio does not match the hash in the correction file\n");
        goto fail_out;
    }
    if (verify && !same_digest(dor, cr.pare.original_sha256)) {
        fprintf(stderr, "pare: the restored audio does not match the original hash\n");
        goto fail_out;
    }
    if (wav_close_write(&w, NULL, err, sizeof(err)) != 0) {
        fprintf(stderr, "pare: %s: %s\n", paths[2], err);
        remove(paths[2]);
        goto out;
    }
    if (!quiet)
        fprintf(stderr, "pare: restored %llu frames%s\n", (unsigned long long)pr.frames,
                verify ? "; original hash verified" : " (not verified)");
    rc = 0;
    goto out;

fail_out:
    wav_abort_write(&w);
    remove(paths[2]);
out:
    free(pbuf);
    free(cbuf);
    free(obuf);
    wav_close_read(&pr);
    wav_close_read(&cr);
    return rc;
}

static int cmd_stats(int argc, char **argv)
{
    const char *in_path = NULL, *report = NULL;
    pare_preset preset = PARE_PRESET_STANDARD;
    int linked = 0, detail = 0, i, rc = 1;
    pare_config cfg;
    wav_reader r;
    run_stats stats;
    char err[256];
    double t0;
    unsigned c;

    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--preset") == 0 && i + 1 < argc) {
            if (parse_preset(argv[++i], &preset) != 0) {
                fprintf(stderr, "pare: unknown preset '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--report") == 0 && i + 1 < argc) {
            report = argv[++i];
        } else if (strcmp(argv[i], "--linked") == 0) {
            linked = 1;
        } else if (strcmp(argv[i], "--detail") == 0) {
            detail = 1;
        } else if (argv[i][0] == '-' && argv[i][1]) {
            fprintf(stderr, "pare: unknown option '%s'\n", argv[i]);
            return 2;
        } else if (!in_path) {
            in_path = argv[i];
        } else {
            usage(stderr);
            return 2;
        }
    }
    if (!in_path) {
        usage(stderr);
        return 2;
    }
    pare_config_preset(preset, &cfg);
    cfg.channel_mode = linked ? PARE_CHANNELS_LINKED : PARE_CHANNELS_INDEPENDENT;
    if (wav_open_read(&r, in_path, err, sizeof(err)) != 0) {
        fprintf(stderr, "pare: %s\n", err);
        return 1;
    }
    if (check_input(&r, in_path) != 0)
        goto out;
    memset(&stats, 0, sizeof(stats));
    stats.channels = r.channels;
    stats.table = stdout;
    stats.detail = detail;
    printf("# block\tframe\tframes");
    for (c = 0; c < r.channels; c++)
        printf(detail ? "\tch%u b/b0/b1/set_by/z/F" : "\tb_ch%u", c);
    printf("\n");
    t0 = now_seconds();
    if (run_encoder(&r, &cfg, &stats, NULL, NULL, NULL, NULL) != 0)
        goto out;
    print_summary(stderr, &stats, &r, &cfg, now_seconds() - t0);
    if (report && write_report(report, &stats, &r, &cfg, now_seconds() - t0) != 0) {
        fprintf(stderr, "pare: cannot write %s\n", report);
        goto out;
    }
    rc = 0;
out:
    wav_close_read(&r);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage(stderr);
        return 2;
    }
    if (strcmp(argv[1], "encode") == 0)
        return cmd_encode(argc - 2, argv + 2);
    if (strcmp(argv[1], "restore") == 0)
        return cmd_restore(argc - 2, argv + 2);
    if (strcmp(argv[1], "stats") == 0)
        return cmd_stats(argc - 2, argv + 2);
    if (strcmp(argv[1], "version") == 0) {
        pare_status st = pare_self_check();
        printf("pare reference implementation, spec version %d, self-check %s\n",
               PARE_SPEC_VERSION, pare_status_string(st));
        return st == PARE_OK ? 0 : 1;
    }
    if (strcmp(argv[1], "help") == 0 || strcmp(argv[1], "--help") == 0 ||
        strcmp(argv[1], "-h") == 0) {
        usage(stdout);
        return 0;
    }
    usage(stderr);
    return 2;
}
