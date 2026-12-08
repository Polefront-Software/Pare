/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 Polefront Software */
/* Minimal WAV (RIFF) reader and writer. See wav.h. */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1   /* clock_gettime and friends on macOS */
#endif
#define _FILE_OFFSET_BITS 64

#include "wav.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

/* Chunks larger than this (other than data) are refused, to keep memory
 * use bounded for malformed files. */
#define WAV_MAX_CHUNK (64u * 1024u * 1024u)

static const uint8_t pcm_guid_tail[14] = {
    0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71
};

static void set_err(char *err, size_t errlen, const char *fmt, ...)
{
    va_list ap;
    if (!err || !errlen)
        return;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static int is_checksum_chunk(const char id[4])
{
    /* Chunks that hold a checksum of the audio are dropped (Spec 3.2). */
    return memcmp(id, "md5 ", 4) == 0 || memcmp(id, "MD5 ", 4) == 0;
}

static int parse_fmt(wav_reader *r, char *err, size_t errlen)
{
    const uint8_t *p = r->fmt;
    unsigned block_align;
    if (r->fmt_size < 16) {
        set_err(err, errlen, "fmt chunk too short");
        return -1;
    }
    r->format_tag = le16(p);
    r->channels = le16(p + 2);
    r->sample_rate = le32(p + 4);
    block_align = le16(p + 12);
    r->bits = le16(p + 14);
    r->valid_bits = r->bits;
    r->channel_mask = 0;
    if (r->format_tag == 0xFFFEu) {
        if (r->fmt_size < 40) {
            set_err(err, errlen, "extensible fmt chunk too short");
            return -1;
        }
        r->valid_bits = le16(p + 18);
        r->channel_mask = le32(p + 20);
        if (le16(p + 24) != 1u || memcmp(p + 26, pcm_guid_tail, 14) != 0) {
            set_err(err, errlen, "only integer PCM is supported (sub-format is not PCM)");
            return -1;
        }
        if (r->valid_bits == 0)
            r->valid_bits = r->bits;
    } else if (r->format_tag == 3u) {
        set_err(err, errlen, "floating-point WAV is not supported (only 16 and 24-bit integer PCM)");
        return -1;
    } else if (r->format_tag != 1u) {
        set_err(err, errlen, "unsupported WAV format tag 0x%04x", r->format_tag);
        return -1;
    }
    if (r->bits != 16u && r->bits != 24u) {
        set_err(err, errlen, "%u-bit samples are not supported (only 16 and 24 bit)", r->bits);
        return -1;
    }
    if (r->valid_bits > r->bits) {
        set_err(err, errlen, "valid bits (%u) larger than container (%u)", r->valid_bits, r->bits);
        return -1;
    }
    if (r->channels < 1u || r->channels > PARE_MAX_CHANNELS) {
        set_err(err, errlen, "%u channels are not supported (1 to 8)", r->channels);
        return -1;
    }
    if (block_align != r->channels * (r->bits / 8u)) {
        set_err(err, errlen, "block align %u does not match %u channels of %u bits",
                block_align, r->channels, r->bits);
        return -1;
    }
    return 0;
}

int wav_open_read(wav_reader *r, const char *path, char *err, size_t errlen)
{
    uint8_t hdr[12];
    off_t file_size;
    int have_data = 0;

    memset(r, 0, sizeof(*r));
    r->f = fopen(path, "rb");
    if (!r->f) {
        set_err(err, errlen, "cannot open %s", path);
        return -1;
    }
    if (fseeko(r->f, 0, SEEK_END) != 0 || (file_size = ftello(r->f)) < 0 ||
        fseeko(r->f, 0, SEEK_SET) != 0) {
        set_err(err, errlen, "cannot seek in %s", path);
        goto fail;
    }
    if (fread(hdr, 1, 12, r->f) != 12 || memcmp(hdr, "RIFF", 4) != 0 ||
        memcmp(hdr + 8, "WAVE", 4) != 0) {
        set_err(err, errlen, "%s is not a RIFF WAVE file", path);
        goto fail;
    }

    for (;;) {
        uint8_t ch[8];
        char id[4];
        uint32_t size;
        off_t pos = ftello(r->f);
        uint64_t padded;
        if (pos < 0 || pos + 8 > file_size || fread(ch, 1, 8, r->f) != 8)
            break;
        memcpy(id, ch, 4);
        size = le32(ch + 4);
        padded = (uint64_t)size + (size & 1u);

        if (memcmp(id, "data", 4) == 0) {
            uint64_t avail = (uint64_t)(file_size - (pos + 8));
            if (have_data) {
                set_err(err, errlen, "more than one data chunk");
                goto fail;
            }
            have_data = 1;
            r->data_offset = (uint64_t)pos + 8u;
            r->data_size = size;
            if (r->data_size > avail) {
                r->data_size = avail;
                r->data_truncated = 1;
            }
            if (fseeko(r->f, (off_t)(r->data_offset + r->data_size + (r->data_size & 1u)),
                       SEEK_SET) != 0)
                break;
            continue;
        }

        if (size > WAV_MAX_CHUNK || (uint64_t)(file_size - (pos + 8)) < size) {
            set_err(err, errlen, "chunk '%.4s' is too large or cut short", id);
            goto fail;
        }

        if (memcmp(id, "fmt ", 4) == 0) {
            free(r->fmt);
            r->fmt = malloc(size ? size : 1u);
            if (!r->fmt || fread(r->fmt, 1, size, r->f) != size) {
                set_err(err, errlen, "cannot read fmt chunk");
                goto fail;
            }
            r->fmt_size = size;
        } else if (memcmp(id, "pare", 4) == 0) {
            uint8_t buf[PARE_CHUNK_SIZE];
            if (size >= PARE_CHUNK_SIZE && fread(buf, 1, PARE_CHUNK_SIZE, r->f) == PARE_CHUNK_SIZE &&
                pare_chunk_decode(buf, PARE_CHUNK_SIZE, &r->pare) == PARE_OK)
                r->has_pare = 1;
        } else if (is_checksum_chunk(id)) {
            r->dropped_checksum_chunks++;
        } else {
            wav_chunk *c;
            wav_chunk *grown = realloc(r->chunks, sizeof(wav_chunk) * (r->chunk_count + 1u));
            if (!grown) {
                set_err(err, errlen, "out of memory");
                goto fail;
            }
            r->chunks = grown;
            c = &r->chunks[r->chunk_count];
            memcpy(c->id, id, 4);
            c->size = size;
            c->after_data = have_data;
            c->data = malloc(size ? size : 1u);
            if (!c->data || fread(c->data, 1, size, r->f) != size) {
                free(c->data);
                set_err(err, errlen, "cannot read chunk '%.4s'", id);
                goto fail;
            }
            r->chunk_count++;
        }
        if (fseeko(r->f, pos + 8 + (off_t)padded, SEEK_SET) != 0)
            break;
    }

    if (!r->fmt) {
        set_err(err, errlen, "no fmt chunk");
        goto fail;
    }
    if (parse_fmt(r, err, errlen) != 0)
        goto fail;
    if (!have_data) {
        set_err(err, errlen, "no data chunk");
        goto fail;
    }
    {
        uint64_t frame_bytes = (uint64_t)r->channels * (r->bits / 8u);
        r->frames = r->data_size / frame_bytes;
    }
    if (fseeko(r->f, (off_t)r->data_offset, SEEK_SET) != 0) {
        set_err(err, errlen, "cannot seek to data");
        goto fail;
    }
    return 0;

fail:
    wav_close_read(r);
    return -1;
}

size_t wav_read_frames(wav_reader *r, int32_t *out, size_t frames)
{
    const unsigned bytes = r->bits / 8u;
    const size_t frame_bytes = (size_t)r->channels * bytes;
    size_t want, got, i, n;
    if (frames > r->frames - r->frames_read)
        frames = (size_t)(r->frames - r->frames_read);
    if (!frames)
        return 0;
    want = frames * frame_bytes;
    if (r->io_cap < want) {
        uint8_t *p = realloc(r->io, want);
        if (!p)
            return 0;
        r->io = p;
        r->io_cap = want;
    }
    got = fread(r->io, 1, want, r->f);
    n = got / frame_bytes;
    for (i = 0; i < n * r->channels; i++) {
        const uint8_t *p = r->io + i * bytes;
        if (bytes == 2u) {
            out[i] = (int32_t)(int16_t)le16(p);
        } else {
            uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
            if (v & 0x800000u)
                v |= 0xFF000000u;
            out[i] = (int32_t)v;
        }
    }
    r->frames_read += n;
    return n;
}

void wav_close_read(wav_reader *r)
{
    size_t i;
    if (r->f)
        fclose(r->f);
    free(r->fmt);
    for (i = 0; i < r->chunk_count; i++)
        free(r->chunks[i].data);
    free(r->chunks);
    free(r->io);
    memset(r, 0, sizeof(*r));
}

static int write_chunk(FILE *f, const char id[4], const uint8_t *data, uint32_t size)
{
    uint8_t h[8];
    memcpy(h, id, 4);
    put32(h + 4, size);
    if (fwrite(h, 1, 8, f) != 8)
        return -1;
    if (size && fwrite(data, 1, size, f) != size)
        return -1;
    if ((size & 1u) && fputc(0, f) == EOF)
        return -1;
    return 0;
}

int wav_open_write(wav_writer *w, const char *path, const uint8_t *fmt, uint32_t fmt_size,
                   unsigned channels, unsigned bits, uint64_t frames,
                   const wav_chunk *chunks, size_t chunk_count, int with_pare,
                   char *err, size_t errlen)
{
    uint64_t data_size = frames * channels * (bits / 8u);
    uint64_t riff = 4u + 8u + fmt_size + (fmt_size & 1u);
    uint8_t hdr[12];
    size_t i;

    memset(w, 0, sizeof(*w));
    w->pare_offset = -1;
    for (i = 0; i < chunk_count; i++)
        riff += 8u + (uint64_t)chunks[i].size + (chunks[i].size & 1u);
    if (with_pare)
        riff += 8u + PARE_CHUNK_SIZE;
    riff += 8u + data_size + (data_size & 1u);
    if (riff > 0xFFFFFFFFull) {
        set_err(err, errlen, "output would be larger than 4 GiB (RF64 is not supported yet)");
        return -1;
    }

    w->f = fopen(path, "wb");
    if (!w->f) {
        set_err(err, errlen, "cannot create %s", path);
        return -1;
    }
    w->channels = channels;
    w->bits = bits;
    w->frames_expected = frames;

    memcpy(hdr, "RIFF", 4);
    put32(hdr + 4, (uint32_t)riff);
    memcpy(hdr + 8, "WAVE", 4);
    if (fwrite(hdr, 1, 12, w->f) != 12 || write_chunk(w->f, "fmt ", fmt, fmt_size) != 0)
        goto io_fail;
    for (i = 0; i < chunk_count; i++)
        if (!chunks[i].after_data &&
            write_chunk(w->f, chunks[i].id, chunks[i].data, chunks[i].size) != 0)
            goto io_fail;
    if (with_pare) {
        uint8_t zero[PARE_CHUNK_SIZE];
        off_t pos;
        memset(zero, 0, sizeof(zero));
        pos = ftello(w->f);
        if (pos < 0 || write_chunk(w->f, "pare", zero, PARE_CHUNK_SIZE) != 0)
            goto io_fail;
        w->pare_offset = (int64_t)pos + 8;
    }
    {
        uint8_t dh[8];
        memcpy(dh, "data", 4);
        put32(dh + 4, (uint32_t)data_size);
        if (fwrite(dh, 1, 8, w->f) != 8)
            goto io_fail;
    }
    w->post = chunks;
    w->post_count = chunk_count;
    return 0;

io_fail:
    set_err(err, errlen, "write error on %s", path);
    fclose(w->f);
    w->f = NULL;
    return -1;
}

int wav_write_frames(wav_writer *w, const int32_t *in, size_t frames)
{
    const unsigned bytes = w->bits / 8u;
    const size_t n = frames * w->channels;
    size_t i;
    if (!frames)
        return 0;
    if (w->frames_written + frames > w->frames_expected)
        return -1;
    if (w->io_cap < n * bytes) {
        uint8_t *p = realloc(w->io, n * bytes);
        if (!p)
            return -1;
        w->io = p;
        w->io_cap = n * bytes;
    }
    for (i = 0; i < n; i++) {
        uint32_t v = (uint32_t)in[i];
        uint8_t *p = w->io + i * bytes;
        p[0] = (uint8_t)v;
        p[1] = (uint8_t)(v >> 8);
        if (bytes == 3u)
            p[2] = (uint8_t)(v >> 16);
    }
    if (fwrite(w->io, 1, n * bytes, w->f) != n * bytes)
        return -1;
    w->frames_written += frames;
    return 0;
}

int wav_close_write(wav_writer *w, const pare_chunk *pare, char *err, size_t errlen)
{
    uint64_t data_size = w->frames_expected * w->channels * (w->bits / 8u);
    size_t i;
    int rc = 0;

    if (w->frames_written != w->frames_expected) {
        set_err(err, errlen, "wrote %llu frames, expected %llu",
                (unsigned long long)w->frames_written, (unsigned long long)w->frames_expected);
        rc = -1;
        goto done;
    }
    if ((data_size & 1u) && fputc(0, w->f) == EOF)
        goto io_fail;
    for (i = 0; i < w->post_count; i++)
        if (w->post[i].after_data &&
            write_chunk(w->f, w->post[i].id, w->post[i].data, w->post[i].size) != 0)
            goto io_fail;
    if (w->pare_offset >= 0 && pare) {
        uint8_t buf[PARE_CHUNK_SIZE];
        pare_chunk_encode(pare, buf);
        if (fseeko(w->f, (off_t)w->pare_offset, SEEK_SET) != 0 ||
            fwrite(buf, 1, PARE_CHUNK_SIZE, w->f) != PARE_CHUNK_SIZE)
            goto io_fail;
    }
    if (fclose(w->f) != 0) {
        w->f = NULL;
        goto io_fail;
    }
    w->f = NULL;
    goto done;

io_fail:
    set_err(err, errlen, "write error");
    rc = -1;
done:
    if (w->f)
        fclose(w->f);
    w->f = NULL;
    free(w->io);
    w->io = NULL;
    return rc;
}

void wav_abort_write(wav_writer *w)
{
    if (w->f)
        fclose(w->f);
    w->f = NULL;
    free(w->io);
    w->io = NULL;
}
