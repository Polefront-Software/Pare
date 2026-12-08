#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Polefront Software
"""Read the block sizes and per-frame wasted bits of a FLAC file.

Only the frame headers and the header of the first subframe of each frame
are read, following the FLAC format (RFC 9639). This is enough to check
that an encoder uses a fixed block size of 512 and stores the zero low
bits Pare makes as "wasted bits".

Usage: python3 Tools/flacinfo.py FILE.flac
"""

import sys


def crc8(data):
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def _coded_number_length(first):
    """Length in bytes of the UTF-8-like coded frame number."""
    if first < 0x80:
        return 1
    ones = 0
    mask = 0x80
    while first & mask and ones < 8:
        ones += 1
        mask >>= 1
    if ones < 2 or ones > 7:
        return None
    return ones


def parse_frame_header(d, i):
    """Return (header_length, block_size, channels_code, number) or None."""
    if i + 6 > len(d) or d[i] != 0xFF or (d[i + 1] & 0xFE) != 0xF8:
        return None
    bs_code = d[i + 2] >> 4
    sr_code = d[i + 2] & 15
    ch_code = d[i + 3] >> 4
    if sr_code == 15 or ch_code > 10 or bs_code == 0 or (d[i + 3] & 1):
        return None
    j = i + 4
    n = _coded_number_length(d[j])
    if n is None or j + n > len(d):
        return None
    if n == 1:
        number = d[j]
    else:
        number = d[j] & (0x7F >> n)
        for k in range(1, n):
            if d[j + k] & 0xC0 != 0x80:
                return None
            number = (number << 6) | (d[j + k] & 0x3F)
    j += n
    if bs_code == 6:
        block = d[j] + 1
        j += 1
    elif bs_code == 7:
        block = int.from_bytes(d[j:j + 2], "big") + 1
        j += 2
    elif bs_code == 1:
        block = 192
    elif 2 <= bs_code <= 5:
        block = 576 << (bs_code - 2)
    else:
        block = 256 << (bs_code - 8)
    if sr_code == 12:
        j += 1
    elif sr_code in (13, 14):
        j += 2
    if j >= len(d) or crc8(d[i:j]) != d[j]:
        return None
    return j + 1 - i, block, ch_code, number


def first_subframe_wasted(d, i):
    """Wasted bits of the subframe starting at byte i (byte aligned)."""
    h = d[i]
    if not h & 1:
        return 0
    # unary: count zero bits after the flag, then a one
    count = 0
    pos = (i + 1) * 8
    while True:
        byte = d[pos // 8]
        bit = (byte >> (7 - pos % 8)) & 1
        pos += 1
        if bit:
            return count + 1
        count += 1


def read(path):
    with open(path, "rb") as f:
        d = f.read()
    if d[:4] != b"fLaC":
        raise ValueError("not a FLAC file")
    i = 4
    info = {}
    while True:
        last = d[i] & 0x80
        kind = d[i] & 0x7F
        length = int.from_bytes(d[i + 1:i + 4], "big")
        if kind == 0:
            s = d[i + 4:i + 4 + length]
            info["min_block"] = int.from_bytes(s[0:2], "big")
            info["max_block"] = int.from_bytes(s[2:4], "big")
            packed = int.from_bytes(s[10:18], "big")
            info["sample_rate"] = packed >> 44
            info["channels"] = ((packed >> 41) & 7) + 1
            info["bits"] = ((packed >> 36) & 31) + 1
            info["total_samples"] = packed & ((1 << 36) - 1)
        i += 4 + length
        if last:
            break
    frames = []
    while i < len(d):
        h = parse_frame_header(d, i)
        if h is None:
            i += 1
            continue
        hlen, block, ch_code, number = h
        # A sync code with a valid CRC-8 can occur inside compressed data;
        # a real frame header (fixed block size) carries the next frame
        # number.
        if number != len(frames):
            i += 1
            continue
        frames.append({"offset": i, "block": block, "channel_code": ch_code,
                       "wasted0": first_subframe_wasted(d, i + hlen)})
        i += hlen + 1
    info["frames"] = frames
    return info


def main():
    info = read(sys.argv[1])
    frames = info.pop("frames")
    print(info)
    print("frames:", len(frames))
    sizes = sorted({f["block"] for f in frames})
    print("block sizes:", sizes)
    wasted = [f["wasted0"] for f in frames]
    if wasted:
        print("average wasted bits (first subframe):", sum(wasted) / len(wasted))


if __name__ == "__main__":
    main()
