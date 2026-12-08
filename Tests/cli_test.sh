#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Polefront Software
#
# Tests of the pare command-line tool on generated WAV files:
# encode, restore, stats, chunk handling and error cases.
# Usage: sh Tests/cli_test.sh BUILD_DIR

set -u
B=${1:-build}
PARE=$B/pare
GEN=$B/pare-gen
T=$B/cli-test
rm -rf "$T"
mkdir -p "$T"
pass=0
fail=0

ok() { pass=$((pass + 1)); }
bad() { fail=$((fail + 1)); echo "FAIL: $*" >&2; }

# roundtrip NAME GEN_ARGS... -- ENCODE_ARGS...
roundtrip() {
    name=$1
    shift
    gen_args=""
    while [ "$1" != "--" ]; do gen_args="$gen_args $1"; shift; done
    shift
    # shellcheck disable=SC2086
    "$GEN" $gen_args "$T/$name.wav" || { bad "$name: generate"; return; }
    if "$PARE" encode "$T/$name.wav" "$T/$name.p.wav" --correction "$T/$name.c.wav" --quiet "$@"; then ok; else bad "$name: encode"; return; fi
    if "$PARE" restore "$T/$name.p.wav" "$T/$name.c.wav" "$T/$name.r.wav" --quiet; then ok; else bad "$name: restore"; return; fi
    if "$GEN" --compare "$T/$name.wav" "$T/$name.r.wav"; then ok; else bad "$name: restored PCM differs"; fi
}

for preset in high standard portable; do
    for mode in "" --linked; do
        roundtrip "mix16_$preset$mode" mix 16 44100 2 88323 --level 0.8 -- --preset "$preset" $mode
        roundtrip "mix24_96_$preset$mode" mix 24 96000 2 48001 --level 0.8 -- --preset "$preset" $mode
        roundtrip "pink24_192_$preset$mode" pink 24 192000 2 24007 --level 0.1 -- --preset "$preset" $mode
    done
done
roundtrip ext6 white 24 96000 6 20000 --level 0.05 --extensible --valid-bits 20 --extra-chunks --
roundtrip square square_fs 16 44100 2 30000 --level 1 --freq 441 -- --preset portable
roundtrip clipped clipped_noise 24 48000 1 30000 --level 0.9 -- --preset portable
roundtrip silence silence 16 44100 2 5000 --
roundtrip empty white 16 44100 2 0 --
roundtrip one white 24 192000 1 1 --
roundtrip f511 white 16 44100 1 511 --
roundtrip f512 white 16 44100 1 512 --
roundtrip f513 white 16 44100 1 513 --
roundtrip r32k mix 16 32000 2 32000 --
roundtrip r384k mix 24 384000 1 40000 --

# A plain file with no extra chunks restores byte for byte.
if cmp -s "$T/mix16_standard.wav" "$T/mix16_standard.r.wav"; then ok; else bad "restored file not byte-identical"; fi

# The processed file keeps LIST and the chunk after the data, drops md5.
for id in LIST tail; do
    if grep -q "$id" "$T/ext6.p.wav"; then ok; else bad "chunk $id not copied"; fi
done
if grep -q "md5 " "$T/ext6.p.wav"; then bad "md5 chunk copied"; else ok; fi
if grep -q "pare" "$T/ext6.p.wav" && grep -q "pare" "$T/ext6.c.wav"; then ok; else bad "pare chunk missing"; fi

# Processed differs from the original where bits were removed.
if cmp -s "$T/mix16_standard.wav" "$T/mix16_standard.p.wav"; then bad "processed equals original"; else ok; fi

# Correction from another file is refused and leaves no output.
if "$PARE" restore "$T/mix16_standard.p.wav" "$T/mix16_high.c.wav" "$T/wrong.wav" --quiet 2>/dev/null; then
    bad "mismatched correction accepted"
else ok; fi
if [ -e "$T/wrong.wav" ]; then bad "output left after failed restore"; else ok; fi

# Swapped roles are refused.
if "$PARE" restore "$T/mix16_standard.c.wav" "$T/mix16_standard.p.wav" "$T/wrong2.wav" 2>/dev/null; then
    bad "swapped files accepted"
else ok; fi

# Unsupported sample rate.
"$GEN" white 16 22050 1 1000 "$T/r22k.wav"
if "$PARE" encode "$T/r22k.wav" "$T/r22k.p.wav" 2>/dev/null; then bad "22050 Hz accepted"; else ok; fi

# stats prints one line per block plus a header.
"$PARE" stats "$T/mix16_standard.wav" > "$T/stats.txt" 2>/dev/null
lines=$(wc -l < "$T/stats.txt")
if [ "$lines" -eq $((88323 / 512 + 1 + 1)) ]; then ok; else bad "stats line count $lines"; fi
"$PARE" stats "$T/mix16_standard.wav" --detail --report "$T/stats.json" > /dev/null 2>&1
if grep -q '"average_bits_removed"' "$T/stats.json"; then ok; else bad "stats report"; fi

# Same input, same output: encode twice and compare byte for byte.
"$PARE" encode "$T/mix16_standard.wav" "$T/again.wav" --quiet
if cmp -s "$T/mix16_standard.p.wav" "$T/again.wav"; then ok; else bad "encode not repeatable"; fi

echo "cli tests: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
