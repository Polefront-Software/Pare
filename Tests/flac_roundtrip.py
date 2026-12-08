#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Polefront Software
"""FLAC round trip (Spec 14.1): processed and correction files are encoded
to FLAC with a fixed block size of 512, decoded again, and restored; the
result must equal the original bit for bit. Also checks that every FLAC
frame is 512 samples (except the last) and that the encoder stores at
least Pare's removed bits as wasted bits.

Uses ffmpeg's FLAC encoder (an external tool used only for testing; it is
not a dependency of Pare).

Usage: python3 Tests/flac_roundtrip.py BUILD_DIR
"""

import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "Tools"))
import flacinfo  # noqa: E402

CASES = [
    # bits, rate, channels, signal, level, frames
    (16, 44100, 1, "mix", 0.8, 44100 * 2 + 300),
    (16, 44100, 2, "mix", 0.8, 44100 * 2 + 300),
    (24, 96000, 2, "mix", 0.8, 96000 + 77),
    (24, 192000, 2, "pink", 0.1, 96000 + 5),
    (24, 96000, 6, "white", 0.01, 48000 + 1),
    (16, 44100, 2, "square_fs", 1.0, 30000),
    (16, 44100, 1, "white", 0.2, 513),
]


def run(cmd):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def stats_bits(pare, wav, preset, linked):
    cmd = [pare, "stats", wav, "--preset", preset] + (["--linked"] if linked else [])
    out = subprocess.run(cmd, check=True, capture_output=True, text=True).stdout
    rows = []
    for line in out.splitlines():
        if line.startswith("#"):
            continue
        parts = line.split("\t")
        rows.append([int(v) for v in parts[3:]])
    return rows


def main():
    build = sys.argv[1] if len(sys.argv) > 1 else "build"
    pare = os.path.join(build, "pare")
    gen = os.path.join(build, "pare-gen")
    if not shutil.which("ffmpeg"):
        print("ffmpeg not found; FLAC round trip skipped")
        return 0
    tmp = os.path.join(build, "flac-test")
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    failures = 0
    checks = 0
    for n, (bits, rate, ch, sig, level, frames) in enumerate(CASES):
        for preset, linked in (("standard", False), ("portable", True)):
            name = "c%d_%s%s" % (n, preset, "_linked" if linked else "")
            base = os.path.join(tmp, name)
            run([gen, sig, str(bits), str(rate), str(ch), str(frames), base + ".wav",
                 "--level", str(level), "--freq", "441", "--seed", str(n + 1)])
            enc = [pare, "encode", base + ".wav", base + ".p.wav", "--correction",
                   base + ".c.wav", "--preset", preset, "--quiet"]
            run(enc + (["--linked"] if linked else []))
            pcm = "pcm_s16le" if bits == 16 else "pcm_s24le"
            for part in ("p", "c"):
                run(["ffmpeg", "-v", "error", "-y", "-i", "%s.%s.wav" % (base, part),
                     "-c:a", "flac", "-frame_size", "512", "%s.%s.flac" % (base, part)])
                run(["ffmpeg", "-v", "error", "-y", "-i", "%s.%s.flac" % (base, part),
                     "-c:a", pcm, "%s.%s.dec.wav" % (base, part)])
            problems = []

            # Decoded processed file equals the processed file.
            if subprocess.run([gen, "--compare", base + ".p.wav", base + ".p.dec.wav"]).returncode:
                problems.append("decoded processed differs")
            # Restore from the decoded files equals the original.
            r = subprocess.run([pare, "restore", base + ".p.dec.wav", base + ".c.dec.wav",
                                base + ".r.wav", "--quiet"], capture_output=True)
            if r.returncode or subprocess.run([gen, "--compare", base + ".wav",
                                               base + ".r.wav"]).returncode:
                problems.append("restore after FLAC failed")

            # Block size and wasted bits.
            info = flacinfo.read(base + ".p.flac")
            fr = info["frames"]
            expect_frames = (frames + 511) // 512
            if info["min_block"] != 512 or info["max_block"] != 512:
                problems.append("STREAMINFO block size %d/%d" % (info["min_block"], info["max_block"]))
            if len(fr) != expect_frames or any(f["block"] != 512 for f in fr[:-1]):
                problems.append("frame count or size (%d frames)" % len(fr))
            b = stats_bits(pare, base + ".wav", preset, linked)
            checked = short = 0
            for j, f in enumerate(fr[:len(b)]):
                # Channel 0's subframe is the left/first channel unless the
                # encoder chose side-right (9) or mid-side (10).
                if f["channel_code"] <= 8:
                    checked += 1
                    if f["wasted0"] < b[j][0]:
                        short += 1
            if short:
                problems.append("%d of %d frames store fewer wasted bits than Pare removed" %
                                (short, checked))
            sizes = [os.path.getsize("%s.%s" % (base, s)) for s in ("wav", "p.flac", "c.flac")]
            avg_w = sum(f["wasted0"] for f in fr) / max(1, len(fr))
            print("  %-26s %2d-bit %6d Hz %dch: frames %4d, wasted bits checked in %4d, "
                  "avg wasted (ch0) %.2f, flac %d + %d bytes%s" %
                  (name, bits, rate, ch, len(fr), checked, avg_w, sizes[1], sizes[2],
                   "" if not problems else "  <-- " + "; ".join(problems)))
            checks += 1
            failures += 1 if problems else 0
    print("flac round trip: %d cases, %d failed" % (checks, failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
