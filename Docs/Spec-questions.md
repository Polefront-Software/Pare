# Spec questions from the build room

Questions the build room met while implementing `Docs/Spec.md` version 1.0,
with the default it chose. The spec itself was not changed: answers belong
in a separate spec pull request. Each default is written so that it is
safe (never removes more bits than a literal reading would) and easy to
change.

Session: build room, 2026-12-08, branch `reference`.

## Behaviour

### Q1. Linked mode when one channel is silent or very quiet (8.2)

The spec says the shared *b* is the smallest *b1* over all channels. A
silent channel has *b1* = 0 (7.2 and 7.4), so in linked mode one silent
channel (for example a mono recording stored in the left channel only)
stops bit removal in every other channel of that block. A very quiet
channel has the same effect through the busy-signal guard.

**Default:** implemented literally. The phase 3 comparison of linked and
per-channel mode (15, question 4) should include such files. A possible
rule: ignore silent channels when taking the minimum, since rounding with
any *b* leaves a silent channel unchanged.

### Q2. Empty search band (5.5)

With a custom *f_hi* that is low, or a future change of sizes, *lo* can be
larger than *hi* for some analysis sizes. The spec does not say what *L*
is then.

**Default:** an analysis with no searchable bins is skipped. If no
analysis of a block has searchable bins, *F* = 0, so *b* = 0 (nothing is
removed). This cannot happen with the preset values (*f_hi* = 16000 Hz) at
any supported rate; the tests check this at nine rates.

### Q3. Floor of a silent block (7.4)

7.4 says a block that is all zeros has *F* = 0. With the overlapping
windows of 5.4 the analysis would usually see its neighbours and give
*F* > 0. The final *b* is 0 either way (the busy-signal guard with
peak 0 gives *b* ≤ 0).

**Default:** for a silent block (in one channel) the analysis is skipped and
*F* = 0 is reported, as 7.4 says. The output is the same as with the
analysis, and it saves time on silence.

### Q4. Which guard "limited" *b* (14.4)

14.4 asks how often each guard limited *b*. When the floor and a guard give
the same value, or both guards give the same value, the spec does not say
which one to count.

**Default:** the floor counts if *b0* ≤ both guard limits; otherwise the
busy-signal guard counts if its limit ≤ the depth limit; otherwise the depth
limit. If the realised-error check lowered *b* it counts as "check"; in
linked mode a channel whose own *b1* was higher than the shared value
counts as "linked". The tool reports these as `set_by`.

### Q5. Determinism vectors: full *b* lists or hashes (14.3)

14.3 asks for "the list of *b* per block and channel" as a test vector.

**Default:** the vector file stores, per signal, preset and channel mode,
the SHA-256 of the processed PCM, the SHA-256 of the *b* list (one byte per
block and channel, block order, channel 0 first), the sum of *b* and the
number of block-channels. This keeps the file small (160 lines) and still
pins every *b*. A full list can be printed with `pare stats`.

### Q6. Threads (12, 14.3)

12 says the output must be the same with any number of threads, and 14.3
asks for tests with one and with many threads.

**Default:** the reference encoder is single-threaded. Each block's result
depends only on the original input around it, so a threaded version is
possible later; the vectors will then check it.

## Files

### Q7. Which chunks "hold a checksum of the audio" (3.2)

**Default:** `md5 ` and `MD5 ` chunks are dropped. A `pare` chunk already in
the input is not copied (a new one is written, and the tool warns). All other
chunks are copied unchanged, in their original order, before or after the
data chunk as in the input. The correction file gets only `fmt `, `pare` and
`data`. A list of other checksum chunk IDs would be welcome.

### Q8. Position of the `pare` chunk (10.3)

The spec does not say where the chunk goes. Its hashes are only known after
the last block.

**Default:** the `pare` chunk is written before the `data` chunk with zero
hashes and filled in at the end (the tool writes to a seekable file). Some
players handle chunks after `data` badly, so before is the safer place.

### Q9. Restore order of checks (10.4)

10.4 says to check the processed file's hash first, then restore. Checking
first needs a full extra pass over the processed file.

**Default:** the tool restores in one pass, computing both hashes on the way,
and checks both at the end. If any check fails it deletes the output and
exits with an error. If the processed file has its own `pare` chunk, its
processed hash is compared with the correction file's before any audio is
read, which catches the common case (wrong pair of files) at once.

### Q10. Restore when the correction file has no `pare` chunk

A correction file decoded from FLAC by a tool that does not know the
`PARE_*` Vorbis comments has no `pare` chunk, so the hashes cannot be
checked.

**Default:** the tool restores anyway and prints a warning that the result
is not verified. The range check of 10.4 step 3 still applies. A `--strict`
option that refuses such files could be added if the importer wants it.

### Q11. Chunks in the restored file

**Default:** the restored WAV gets the processed file's `fmt ` chunk and its
other chunks (the ones copied from the original), but no `pare` chunk. For
an original without extra chunks the restored file is byte for byte the
same as the original (tested).

### Q12. Valid bits with non-zero padding (3.1)

3.1 says padding bits are zero and Pare reports them. Real files sometimes
have non-zero padding.

**Default:** Pare always works on the container depth and does not check
the padding. The tool reports the valid bits from the extensible header,
and the per-block statistic *z* (zero low bits in the input) shows what the
data really holds.

### Q13. Preset field when `--linked` is used (10.3)

The preset table lists "per channel" for every preset, but the `pare` chunk
has separate preset and channel-mode fields.

**Default:** the preset field keeps the preset (0, 1 or 2) and the
channel-mode field says linked. Only changed margins, *f_hi*, *G* or *R*
make the preset "custom" (255).

### Q14. *R* as an integer (7.3, 10.3)

*R* is one byte in the `pare` chunk and the check uses integer arithmetic,
so *R* can only be a whole number. Tuning in phase 3 may want, for
example, 1.5.

**Default:** whole numbers only, as specified. A fractional *R* could be
stored as a ratio (for example *R* = *Rn*/2) in a later spec version.

## Scope

### Q15. FLAC and AIFF input (3.2) and FFT fast path (11.5)

Both are optional in the spec. Issue #264's prompt mentions Accelerate
(vDSP) with a plain C fallback.

**Default:** not implemented in this pull request. The CLI reads WAV only;
FLAC and AIFF would need a permissively licensed decoder. Only the
normative FFT is used; it already runs well above real time (see
`Docs/Build-notes.md`). A vDSP fast path would have to follow 11.5
(recompute near thresholds) and pass the same vectors.

### Q16. RF64 (3.2)

**Default:** not implemented (optional in phase 1). The tool refuses to
write a WAV file over 4 GiB with a clear error.
