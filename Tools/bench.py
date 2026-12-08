#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Polefront Software
"""Benchmark for the Pare reference implementation.

For each input and each preset (per channel and linked) it runs
`pare encode` with a correction file, encodes the original, the processed
and the correction file with ffmpeg's FLAC encoder at a fixed block size
of 512, and reports:

- average bits removed per block and channel,
- bitrate of the processed FLAC and of the correction FLAC in kbit/s,
- size of processed + correction against the original FLAC,
- speed of `pare encode` in times real time (best of several runs; this
  includes reading and writing WAV files).

It also checks, frame by frame, that the FLAC encoder really stores Pare's
zero low bits as wasted bits. If it does not, sizes are reported from a
simple estimate instead (original FLAC size minus the removed bits).

Inputs: generated signals (always), and audio files from the directory in
the environment variable PARE_CORPUS if it is set (WAV, FLAC, AIFF; they
are decoded to WAV in a temporary folder outside the repository and never
committed).

ffmpeg is an external tool used only here and in the tests; it is not a
dependency of Pare.

Usage: python3 Tools/bench.py [--build build] [--seconds 30] [--json out.json]
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import flacinfo  # noqa: E402

PRESETS = ("high", "standard", "portable")
FORMATS = (  # bits, rate, channels, duration factor
    (16, 44100, 2, 1.0),
    (24, 96000, 2, 0.5),
    (24, 192000, 2, 0.25),
)
SIGNALS = (  # name, signal, level
    ("mix", "mix", 0.8),
    ("pink", "pink", 0.1),
    ("white_quiet", "white", 0.003),
    ("sweep", "sweep", 0.5),
)


def run(cmd, **kw):
    return subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL, **kw)


def flac(src, dst):
    run(["ffmpeg", "-v", "error", "-y", "-i", src, "-c:a", "flac", "-frame_size", "512", dst])
    return os.path.getsize(dst)


def stats_bits(pare, wav, preset, linked):
    cmd = [pare, "stats", wav, "--preset", preset] + (["--linked"] if linked else [])
    out = subprocess.run(cmd, check=True, capture_output=True, text=True).stdout
    return [[int(v) for v in line.split("\t")[3:]]
            for line in out.splitlines() if not line.startswith("#")]


def wasted_check(flac_path, bits_rows):
    """Count frames whose first subframe stores at least Pare's b."""
    info = flacinfo.read(flac_path)
    checked = ok = 0
    for j, f in enumerate(info["frames"][:len(bits_rows)]):
        if f["channel_code"] <= 8 and bits_rows[j][0] > 0:
            checked += 1
            ok += f["wasted0"] >= bits_rows[j][0]
    return checked, ok, info


def probe_bits(path):
    out = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "a:0", "-show_entries",
                          "stream=bits_per_raw_sample,bits_per_sample,sample_fmt",
                          "-of", "default=nw=1", path],
                         capture_output=True, text=True).stdout
    vals = dict(line.split("=", 1) for line in out.splitlines() if "=" in line)
    for key in ("bits_per_raw_sample", "bits_per_sample"):
        try:
            b = int(vals.get(key, "0"))
        except ValueError:
            b = 0
        if b:
            return b
    return 16 if vals.get("sample_fmt", "").startswith("s16") else 24


def corpus_inputs(tmp):
    root = os.environ.get("PARE_CORPUS")
    if not root:
        return []
    found = []
    for dirpath, _, files in os.walk(root):
        for name in sorted(files):
            if name.lower().endswith((".wav", ".flac", ".aif", ".aiff")):
                found.append(os.path.join(dirpath, name))
    inputs = []
    for i, path in enumerate(sorted(found)):
        bits = probe_bits(path)
        codec = "pcm_s16le" if bits <= 16 else "pcm_s24le"
        dst = os.path.join(tmp, "corpus_%04d.wav" % i)
        try:
            run(["ffmpeg", "-v", "error", "-y", "-i", path, "-map", "0:a:0", "-c:a", codec, dst])
        except subprocess.CalledProcessError:
            print("  skipped (cannot decode): %s" % os.path.basename(path), file=sys.stderr)
            continue
        inputs.append(("corpus_%04d" % i, "corpus", dst))
    return inputs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default="build")
    ap.add_argument("--seconds", type=float, default=30.0,
                    help="length of generated signals at 44.1 kHz")
    ap.add_argument("--repeat", type=int, default=3, help="timing runs per encode (best is used)")
    ap.add_argument("--json", help="write all results to this file")
    args = ap.parse_args()

    pare = os.path.join(args.build, "pare")
    gen = os.path.join(args.build, "pare-gen")
    for tool in ("ffmpeg", "ffprobe"):
        if not shutil.which(tool):
            sys.exit("%s not found" % tool)

    tmp = tempfile.mkdtemp(prefix="pare-bench-")
    try:
        inputs = []
        for bits, rate, ch, factor in FORMATS:
            frames = int(rate * args.seconds * factor)
            for name, sig, level in SIGNALS:
                path = os.path.join(tmp, "%s_%d_%d.wav" % (name, bits, rate))
                run([gen, sig, str(bits), str(rate), str(ch), str(frames), path,
                     "--level", str(level), "--seed", "7"])
                inputs.append(("%s %d/%d" % (name, bits, rate // 1000), "%d/%d" % (bits, rate), path))
        inputs += corpus_inputs(tmp)

        results = []
        wasted_total = wasted_ok = 0
        for label, group, path in inputs:
            orig_flac = flac(path, path + ".orig.flac")
            for preset in PRESETS:
                for linked in (False, True):
                    out_p = path + ".p.wav"
                    out_c = path + ".c.wav"
                    report = path + ".json"
                    cmd = [pare, "encode", path, out_p, "--correction", out_c, "--preset", preset,
                           "--report", report, "--quiet"] + (["--linked"] if linked else [])
                    best = None
                    for _ in range(max(1, args.repeat)):
                        t0 = time.perf_counter()
                        run(cmd)
                        dt = time.perf_counter() - t0
                        best = dt if best is None else min(best, dt)
                    with open(report) as f:
                        rep = json.load(f)
                    p_size = flac(out_p, out_p + ".flac")
                    c_size = flac(out_c, out_c + ".flac")
                    rows = stats_bits(pare, path, preset, linked)
                    checked, ok, _ = wasted_check(out_p + ".flac", rows)
                    wasted_total += checked
                    wasted_ok += ok
                    duration = rep["duration"]
                    est = orig_flac - sum(sum(r) for r in rows) * 512 // 8
                    results.append({
                        "input": label, "group": group, "preset": preset, "linked": linked,
                        "duration": duration, "avg_bits": rep["average_bits_removed"],
                        "orig_flac": orig_flac, "proc_flac": p_size, "corr_flac": c_size,
                        "proc_estimate": est, "seconds": best, "speed": duration / best,
                        "wasted_checked": checked, "wasted_ok": ok,
                    })
                    print("  %-22s %-8s %-11s b=%.2f proc %7.1f kbps corr %7.1f kbps "
                          "sum %5.1f%% of orig, %6.1fx rt" %
                          (label, preset, "linked" if linked else "per-channel",
                           rep["average_bits_removed"], p_size * 8 / duration / 1000,
                           c_size * 8 / duration / 1000, 100.0 * (p_size + c_size) / orig_flac,
                           duration / best), file=sys.stderr)

        wasted_used = wasted_total > 0 and wasted_ok == wasted_total
        print("\nFLAC encoder: ffmpeg %s, block size 512, default compression level" %
              subprocess.run(["ffmpeg", "-version"], capture_output=True,
                             text=True).stdout.split()[2])
        print("Wasted bits: %s (%d of %d checked frames store at least Pare's b)" %
              ("used" if wasted_used else "NOT fully used; sizes below use an estimate",
               wasted_ok, wasted_total))
        print()

        groups = []
        for r in results:
            if r["group"] not in groups:
                groups.append(r["group"])
        print("| Inputs | Preset | Channels | Avg bits removed | Processed kbps | "
              "Correction kbps | Original kbps | Processed / original | "
              "Processed + correction / original | Speed (x real time) |")
        print("|---|---|---|---|---|---|---|---|---|---|")
        for group in groups:
            for preset in PRESETS:
                for linked in (False, True):
                    sel = [r for r in results if r["group"] == group and r["preset"] == preset
                           and r["linked"] == linked]
                    if not sel:
                        continue
                    dur = sum(r["duration"] for r in sel)
                    proc = sum(r["proc_flac"] if wasted_used else r["proc_estimate"] for r in sel)
                    corr = sum(r["corr_flac"] for r in sel)
                    orig = sum(r["orig_flac"] for r in sel)
                    bits = sum(r["avg_bits"] * r["duration"] for r in sel) / dur
                    speed = dur / sum(r["seconds"] for r in sel)
                    print("| %s | %s | %s | %.2f | %.1f | %.1f | %.1f | %.1f%% | %.1f%% | %.0f |" %
                          (group, preset, "linked" if linked else "per channel", bits,
                           proc * 8 / dur / 1000, corr * 8 / dur / 1000, orig * 8 / dur / 1000,
                           100.0 * proc / orig, 100.0 * (proc + corr) / orig, speed))
        if args.json:
            with open(args.json, "w") as f:
                json.dump({"wasted_bits_used": wasted_used, "results": results}, f, indent=1)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
