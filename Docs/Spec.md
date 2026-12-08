# Pare functional specification

Version 1.0, draft for phase 1. Written in the spec room on 2026-12-08 for
Polefront-Software/Maestereo-client#264.

This document is the only source the build room may use for how Pare works.
It was written from general signal-processing and psychoacoustics knowledge
and the method description in issue #264. No LossyWAV code, constants or
code comments were consulted. Every external page opened is listed in
[Sources](#16-sources) and in [Provenance.md](Provenance.md).

Words like **must**, **must not** and **should** have their usual meaning
in specs: **must** is required for a conforming implementation, **should**
is a strong default that may be changed with a written reason.

Values marked **starting point** are the spec room's own reasoned guesses.
Phase 3 (benchmark and tuning) is expected to change them.

## Contents

1. Purpose
2. Terms
3. Input and output
4. Overview of the processing
5. Analysis
6. Bit removal
7. Guards and special cases
8. Channels
9. Quality presets
10. Correction file
11. Determinism
12. Performance notes
13. Later phases (phase 2 and later)
14. Test plan
15. Open questions
16. Sources

## 1. Purpose

Pare is a preprocessor for lossless audio codecs. It makes a lossless codec
behave like a quality-driven, variable-bitrate lossy codec, while every FLAC
or WavPack decoder can still play the result.

Pare splits audio into blocks of 512 samples. For each block and each
channel it measures the spectrum and finds the quietest level in the
audible band. It then rounds the samples to a coarser step, so that the
lowest bits of every sample are zero. The step is as large as possible
while the noise the rounding adds stays a safety margin below that quietest
level. FLAC stores zero low bits almost for free ("wasted bits" in the FLAC
format), so the file gets much smaller.

The difference between the original and the processed audio can be stored
as a **correction file**. Processed plus correction gives back the original,
bit for bit.

Pare does not change the sample rate, the bit depth, the number of channels
or the length of the audio.

## 2. Terms

| Term | Meaning |
|---|---|
| Sample | One integer value of one channel at one point in time. |
| Frame | One sample for every channel at one point in time. |
| Channel | One mono signal in the file. Channel *c* is numbered from 0. |
| Bit depth *d* | Bits per sample in the input: 16 or 24. |
| Sample rate *fs* | Frames per second, an integer in Hz. |
| Block | A run of *B* = 512 consecutive frames. Block *j* starts at frame 512·*j*. The last block may be shorter. |
| Block length *N* | Number of real frames in a block: 512, or fewer for the last block. |
| Bits removed *b* | For one block and one channel: the number of low bits that are zero in every processed sample. The rounding step is Δ = 2^*b*. *b* = 0 means the block is unchanged. |
| Analysis | One windowed FFT of one channel at one size and one position. |
| Noise floor *F* | For one block and one channel: the quietest smoothed spectral level in the band, over all analyses of that block, expressed as the variance of white noise that would give the same level (unit: LSB², see 5.6). |
| Margin *m* | How far (in dB) the added rounding noise must stay below the noise floor *F*. Set by the quality preset. |
| Gain *g* | The margin as a linear power factor: *g* = 10^(−*m*/10). |
| Original *x* | Input samples, signed integers. |
| Processed *y* | Output samples, signed integers, multiples of 2^*b* within each block and channel. |
| Correction *c* | *c* = *x* − *y*, per sample. |
| LSB | Least significant bit of the input bit depth. All levels in this spec are in LSB units of the input. |

## 3. Input and output

### 3.1 Audio formats

| Property | Required | Notes |
|---|---|---|
| Bit depth | 16 and 24 bit signed integer PCM | 8-bit, 32-bit integer and floating-point input must be rejected with a clear error in phase 1. |
| Valid bits smaller than container | Accepted | For example 20 valid bits in a 24-bit container. Pare works on the container depth *d*. The padding bits are zero and Pare reports them. |
| Sample rate | 44100 to 192000 Hz must work and be tested | Any integer rate from 32000 to 384000 Hz must be accepted and uses the same rules (see 5.2). Other rates must be rejected. |
| Channels | 1 to 8 | FLAC supports at most 8 channels. |
| Length | Any, including 0 frames and files shorter than one block | |

### 3.2 File formats of the reference tool

- **Input:** WAV (RIFF, `WAVE_FORMAT_PCM` or `WAVE_FORMAT_EXTENSIBLE` with
  PCM subformat) is required. FLAC and AIFF input are optional. Any decoder
  used must have a permissive licence (no GPL).
- **Output:** WAV with the same sample rate, bit depth, channel count,
  channel mask and length as the input. The tool writes:
  - the processed file, and
  - optionally the correction file (section 10).
- Unknown RIFF chunks in the input should be copied to the processed output
  unchanged, except chunks that hold a checksum of the audio, which must be
  dropped.
- Pare adds a `pare` chunk to every file it writes (section 10.3).
- Files over 4 GiB may use RF64. This is optional in phase 1.

Encoding to FLAC is not part of Pare. The importer encodes the processed WAV
with a fixed block size of 512 (`flac -b 512` or the same setting in the
library), so FLAC frames line up with Pare blocks. The correction file
should be encoded the same way.

### 3.3 Sample representation inside Pare

Samples are signed integers *x* with −2^(*d*−1) ≤ *x* ≤ 2^(*d*−1) − 1. For
analysis they are converted to IEEE 754 binary64 (exact for 16 and 24 bit).
All levels are in LSB² of the input bit depth. Nothing is scaled to ±1.0;
this keeps the maths exact where it can be.

### 3.4 Blocks

- Block *j* covers frames 512·*j* to 512·*j* + 511.
- The last block covers the remaining *N* < 512 frames, if any. It is
  processed with the same rules (see 7.6).
- Blocks start at frame 0 and are never shifted. This matches FLAC's
  fixed block size of 512, where every frame except the last has 512
  samples and the last frame may be shorter.

## 4. Overview of the processing

For each block *j* and each channel *c*:

1. **Analyse** (section 5): run a set of windowed FFTs around the block on
   the original samples, smooth each power spectrum, and take the smallest
   smoothed value in the band. The smallest value over all analyses is the
   noise floor *F*.
2. **Decide** (section 6): turn *F* and the preset gain *g* into the
   largest *b* whose rounding noise stays at or below *g*·*F*.
3. **Guard** (section 7): lower *b* if the block is too quiet for rounding
   noise to behave like noise, or if rounding and the clipping guard add
   more error than expected.
4. **Round** (section 6.3): round every sample of the block to a multiple
   of 2^*b*, with the clipping guard.
5. **Correction** (section 10): optionally write *c* = *x* − *y*.

The analysis always reads the **original** input, never processed samples.
So every block can be decided independently once its neighbourhood of input
is available. This keeps the method simple, parallel and deterministic.

## 5. Analysis

### 5.1 Goal

We need, for each block, the lowest level of the signal's spectrum within
the audible band, measured close to the block in both time and frequency.
Rounding noise is roughly white: it has the same level at every frequency.
If it stays below the quietest part of the signal's spectrum, it stays below
the signal everywhere in the band, so the signal masks it.

Two needs pull in opposite directions:

- **Frequency detail.** Music often has quiet gaps between harmonics, and a
  quiet top octave. A long FFT is needed to see narrow quiet regions,
  especially at low frequencies, where the ear's critical bands are about
  100 Hz wide.
- **Time detail.** A block can be loud in one half and quiet in the other,
  for example just before a drum hit. A long FFT averages over the loud
  part and would report a level that is too high for the quiet part. The
  ear's pre-masking (a later loud sound hiding an earlier quiet one) lasts
  only up to about 20 ms, so noise just before a transient is easy to hear.
  Short FFTs at several positions in the block find quiet moments.

Pare therefore uses three FFT sizes and takes the minimum over all of them.
Each size can only make the floor lower, never higher, so adding an
analysis can only make Pare more careful.

### 5.2 Sample-rate scale factor *k*

FFT sizes scale with the sample rate so that each analysis covers about the
same time and has about the same bin width in Hz at every rate. The scale
factor *k* is a power of two chosen by these thresholds (integer
comparisons, no logarithms):

| Sample rate *fs* (Hz) | *k* |
|---|---|
| 32000 ≤ *fs* < 66150 | 1 |
| 66150 ≤ *fs* < 132300 | 2 |
| 132300 ≤ *fs* < 264600 | 4 |
| 264600 ≤ *fs* ≤ 384000 | 8 |

The thresholds are 1.5 × 44100 × 2^*i*. No common sample rate lies close to
them.

Note that the block size stays 512 samples at every rate. At 192 kHz a
block lasts only 2.7 ms. Other block sizes are a later phase (13.3).

### 5.3 FFT sizes, smoothing widths and positions

| Analysis | FFT size *n* | Time span at *k* = 1 (44.1 kHz) | Bin width | Smoothing width *s* (bins) | Smoothed width in Hz |
|---|---|---|---|---|---|
| Long | 2048·*k* | 46 ms | 21.5 Hz | 5 | 108 Hz |
| Medium | 512·*k* | 11.6 ms | 86 Hz | 3 | 258 Hz |
| Short | 128·*k* | 2.9 ms | 345 Hz | 3 | 1034 Hz |

These are **starting points**. Reasons:

- **Long, 2048·*k*.** The bin width of about 21.5 to 23.4 Hz is a fifth of
  the narrowest critical band (about 100 Hz below 500 Hz). With a smoothing
  width of 5 bins the smoothed bandwidth is about 108 Hz, close to one
  critical band at low frequencies and narrower than a critical band higher
  up (about 0.2 × *f* above 500 Hz). Narrower than a critical band is the
  careful direction. A 1024-point long FFT would make the lowest usable
  frequency rise to about 170 Hz (see 5.5); 4096 points would smear over
  93 ms, much longer than the block, for little gain.
- **Medium, 512·*k*.** At *k* = 1 this is the block length, so one window
  sees about one block. It fills the gap between the long and the short
  analysis.
- **Short, 128·*k*.** About 2.9 ms, well inside the 20 ms pre-masking time.
  Nine positions cover the block (5.4), so a quiet stretch of a few
  milliseconds anywhere in the block is seen.
- The sizes are powers of two, a factor of 4 apart. Powers of two keep the
  FFT simple (5.7).
- The smoothing width is in bins, and the bin width in Hz is the same at
  every *k*, so the smoothing in Hz does not depend on the sample rate.

### 5.4 Window and positions

**Window.** Every analysis uses the periodic Hann window of length *n*:

    w[i] = 0.5 − 0.5 · cos(2π·i / n),   i = 0 … n − 1

The window's peak is at *i* = *n*/2. Reasons:

- Spectral leakage from loud frequencies into quiet regions makes a quiet
  region look louder than it is. That is the **unsafe** direction: Pare
  would then remove too many bits. The Hann window's side lobes fall off
  at about 18 dB per octave, so leakage far from a loud peak is small.
- Its main lobe is narrow enough (±2 bins) for the bin widths above.
- With the periodic Hann window a constant (DC) signal leaks only into
  bins 0 and ±1, which are outside the band anyway (5.5).
- Analyses that do leak only raise their own estimate. Because Pare takes
  the minimum over all analyses, another analysis with less leakage (in
  practice the long one) still sets the floor.

**Positions.** An analysis at centre *p* (a frame index) uses input frames
*p* − *n*/2 to *p* + *n*/2 − 1, with window sample *i* applied to frame
*p* − *n*/2 + *i*. Let *s0* = 512·*j* be the first frame of block *j*.

- If *n* > 512: one analysis, centred at *p* = *s0* + 256 (the middle of a
  full block).
- If *n* ≤ 512: analyses at hop *n*/2, centred at *p* = *s0* + *h*·*n*/2 for
  *h* = 0, 1, …, 1024/*n*. The first is centred on the first frame of the
  block and the last on the first frame of the next block.

| *k* | Long | Medium | Short |
|---|---|---|---|
| 1 | 1 × 2048 | 3 × 512 (centres 0, 256, 512) | 9 × 128 (centres 0, 64, …, 512) |
| 2 | 1 × 4096 | 1 × 1024 | 5 × 256 |
| 4 | 1 × 8192 | 1 × 2048 | 3 × 512 |
| 8 | 1 × 16384 | 1 × 4096 | 1 × 1024 |

The rule above is normative; the table only shows its result. At *k* = 8
the short size is 1024 > 512, so it is a single window, like the medium
one.

Reasons for the overlap with neighbouring blocks:

- The Hann window is near zero at its ends. Windows centred only inside the
  block would give the first and last few milliseconds of the block almost
  no weight, so a quiet start or end of the block would be missed. Windows
  centred on the block edges cover them.
- The rounding step changes at block edges. Looking a little into the
  neighbours makes the floor near an edge reflect the signal on both sides.
- Overlap can only lower the floor, which is the careful direction.

**Samples outside the file.** Frames before frame 0 and from the end of the
file onwards are taken as 0. Zero padding lowers the measured level of any
window that reaches outside the file, so it makes Pare more careful at the
start and end of a file, never less.

**Look-ahead.** The long analysis at *k* = 1 needs 768 frames after the end
of the block (and 768 before its start). An implementation must buffer at
least (2048·*k* − 512)/2 frames on each side.

### 5.5 Band limits

The audible band for the floor search is nominally 20 Hz to *f_hi* =
16000 Hz at every sample rate. *f_hi* is a preset parameter (9.1);
16000 Hz is the **starting point** for all presets.

For an analysis of size *n* with smoothing width *s* and half-width
*r* = (*s* − 1)/2, the bins searched are *lo* … *hi* with

    lo = max( ceil(20 · n / fs),  2 + r )
    hi = min( floor(f_hi · n / fs),  n/2 − 1 − r )

computed in integer arithmetic. Reasons:

- **Upper limit 16 kHz.** Hearing sensitivity falls steeply above about
  15 to 16 kHz, many adult listeners hear nothing above it, and many
  recordings have very little content there. Including empty high bands
  would drive the floor towards zero and remove almost nothing, for no
  audible gain. The limit is in Hz, so it does not move with the sample
  rate. Everything above it, including all ultrasonic content at high
  sample rates, is ignored. Rounding noise spreads over the whole range up
  to *fs*/2, so at high sample rates a large part of it lands above the
  band where it cannot be heard; the per-bin comparison in 5.6 accounts for
  this automatically.
- **Lower limit.** The bins 0 and 1 carry the DC main lobe of the Hann
  window, and the smoothing reaches *r* bins down, so the lowest centre bin
  is 2 + *r*. In practice this makes the lowest searched frequency about
  86 Hz (long analysis), 258 Hz (medium) and about 1 kHz (short). The
  20 Hz term only matters if a later change makes the bins narrower. Below
  about 100 Hz the ear's threshold of hearing is far higher than in the
  1 to 5 kHz region, so noise at the level set by the rest of the band is
  much less audible there. A quiet region below 86 Hz is therefore not
  allowed to limit the block. This is a deliberate choice for size; the
  phase 3 listening tests must include bass-heavy and organ material to
  check it.
- The short analysis does not search below about 1 kHz. Its purpose is
  time detail, and quiet moments before transients matter most in the mid
  and high frequencies.

### 5.6 Power spectrum, smoothing and the floor

For each analysis:

1. Form the windowed frame *u[i]* = *x*[*p* − *n*/2 + *i*] · *w[i]*.
2. Compute the DFT *X*[*q*] = Σ over *i* of *u[i]* · e^(−2π·√−1·*q*·*i*/*n*),
   using the FFT in 5.7.
3. Power per bin: *P*[*q*] = Re(*X*[*q*])² + Im(*X*[*q*])².
4. Smoothed power, a centred moving average of *s* bins, for *q* in
   *lo* … *hi*:

        S[q] = ( P[q − r] + P[q − r + 1] + … + P[q + r] ) / s

   summed in increasing bin order, then divided by *s*.
5. The analysis level is *L* = min over *q* in *lo* … *hi* of *S*[*q*],
   divided by *W* = Σ *w[i]*² (the window's energy, from the table, see
   11.3).

The **noise floor** of the block and channel is

    F = min over all analyses of the block (all sizes, all positions) of L

**Why divide by *W*.** For white noise with variance σ² per sample, the
expected power in any bin is σ²·*W*. So *L* is "the variance of white noise
that would just reach the quietest smoothed bin". Rounding noise with step
Δ has variance Δ²/12 and is roughly white, so it can be compared with *F*
directly, at every FFT size and every sample rate.

**Why smooth.** A single FFT bin of a noise-like signal has a very uneven
power: its value follows an exponential distribution, and the minimum over
hundreds of bins is far below the true level. Averaging a few neighbouring
bins reduces this spread. The widths are chosen so the smoothed band is not
wider than a critical band at the low end (5.3), because the ear itself
does not resolve finer detail than about a critical band.

**Why the minimum, and its bias.** The floor must protect the quietest
region, so Pare takes a minimum, not an average. Even after smoothing, the
minimum of many noisy estimates is lower than the true level. The spec room
estimated this with a simulation of white noise at 44.1 kHz (our own work,
not from any source): with the sizes and widths above, the median of *F* is
about 14 dB below the true noise variance, and 5% of blocks are more than
about 18 dB below it. For a noise-like signal this works as a built-in
extra margin of roughly 14 dB on top of the preset margin. The presets in
section 9 take this into account. Phase 3 must measure the same bias on the
reference implementation and record it.

**Why power-domain smoothing, not dB.** Averaging power is a plain sum,
cheap and exactly specified. Averaging in dB would need logarithms, which
are not reproducible across platforms (section 11).

### 5.7 FFT

Any correct DFT gives the same values up to rounding. Because the result
must be bit-identical on every platform, the normative FFT is fixed:

- A complex, radix-2, decimation-in-time FFT of size *n*, applied to the
  windowed real frame with imaginary parts 0.
- Step 1: put the input in bit-reversed index order.
- Step 2: for *len* = 2, 4, 8, …, *n*, for each group start *g* = 0, *len*,
  2·*len*, …, and for *t* = 0 … *len*/2 − 1:

        (wr, wi) = twiddle(t · n / len)        from the table, see 11.3
        (br, bi) = a[g + t + len/2]
        tr = wr·br − wi·bi
        ti = wr·bi + wi·br
        a[g + t + len/2] = a[g + t] − (tr, ti)
        a[g + t]         = a[g + t] + (tr, ti)

  where twiddle(*m*) = (cos(2π·*m*/*n*), −sin(2π·*m*/*n*)).
- Every product and every sum is a separate binary64 operation, rounded to
  nearest-even. No fused multiply-add. Butterflies within one stage are
  independent, so their order does not change the result; stage order does
  and must be as above.

Only bins 0 … *n*/2 are used. A real-input FFT that packs two halves into a
half-size complex FFT is faster, but its arithmetic differs, so it may only
be used in the fast path of 11.5.

## 6. Bit removal

### 6.1 From noise floor to allowed noise

The allowed noise variance is

    A = g · F,   with g = 10^(−m/10)

where *m* is the preset margin in dB (section 9). A positive *m* keeps the
noise below the floor, a negative *m* lets it rise above the measured
floor (which is itself biased low, see 5.6).

### 6.2 From allowed noise to bits

Rounding to a multiple of Δ = 2^*b* adds an error that, for a signal much
larger than Δ, is close to uniform on [−Δ/2, Δ/2]. Its variance is

    σ_e² = Δ² / 12 = 4^b / 12

We want the largest *b* with σ_e² ≤ *A*:

    4^b / 12 ≤ A
    ⇔ 4^b ≤ 12 · A
    ⇔ b ≤ ½ · log2(12 · A)
    b0 = floor( ½ · log2(12 · A) ),  and b0 = 0 if 12·A < 1

Each extra bit adds 6.02 dB of noise (a factor 4 in variance).

To avoid logarithms, the normative computation is:

    T = (F · g) · 12.0                (binary64, in this order)
    b0 = largest integer b in 0 … d with 4^b ≤ T, or 0 if T < 1

4^*b* is exactly representable in binary64 for every *b* ≤ 24, and the
comparison is exact. *b0* is then limited by the guards in section 7.

Worked example (16 bit, 44.1 kHz, standard preset, *g* = 1): a white-noise
signal with standard deviation 1000 LSB has *F* ≈ 1000² × 10^(−1.4) ≈
4.0 × 10^4. Then *T* ≈ 4.8 × 10^5, 4^9 = 262144 ≤ *T* < 4^10, so *b0* = 9.
The added noise variance is 4^9/12 ≈ 21845 LSB², about 16.6 dB below the
signal variance of 10^6 LSB².

### 6.3 Rounding rule

For a sample *x* and *b* ≥ 1, with Δ = 2^*b* and integer arithmetic only:

    q  = floor(x / Δ)                  (arithmetic shift right by b)
    rm = x − q·Δ                       (0 ≤ rm < Δ)
    if rm > Δ/2, or (rm == Δ/2 and q is odd): q = q + 1
    y  = q · Δ

This is round to nearest, ties to even. Reasons:

- Round to nearest gives the smallest error and the Δ²/12 noise of 6.2.
  Truncation would double the error power on average and add a DC offset.
- Ties to even avoids a small DC bias from always rounding ties the same
  way. Ties happen for about one sample in 2^*b*.
- It is pure integer arithmetic, so it is exact on every platform.

For *b* = 0, *y* = *x*.

No dither is added. Dither would add noise on top of the rounding noise,
and Pare only removes bits that lie below a floor where the signal is busy
enough for rounding error to act like noise (guard 7.2). Dither may be
studied in phase 3 but is not part of version 1.

### 6.4 Clipping guard

The largest sample value is *x_max* = 2^(*d*−1) − 1, which is odd. Rounding
a value near *x_max* up can give 2^(*d*−1), which does not fit. In that case
the sample is set to the largest multiple of Δ that fits:

    if y > x_max: y = y − Δ            (now y = 2^(d−1) − Δ)

The smallest value −2^(*d*−1) is a multiple of every Δ, so rounding never
goes below it, and no guard is needed at the low end.

A guarded sample has an error of up to Δ − 1 instead of Δ/2. Loud, heavily
limited masters can hit *x_max* often, so the guard must not simply force
*b* = 0; instead the realised-error check (7.3) limits the extra noise.

## 7. Guards and special cases

The final *b* for a block and channel is found in this order:

1. *b0* from 6.2.
2. *b1* = min(*b0*, guard 7.1, guard 7.2), and not below 0.
3. Starting at *b* = *b1*: round the block (6.3 and 6.4), run the check in
   7.3, and if it fails, lower *b* by 1 and repeat. *b* = 0 always passes.

### 7.1 Depth limit

*b* ≤ *d* − *G*, where *G* is the guard of 7.2. With *G* = 3 this is 13 bits
for 16-bit and 21 bits for 24-bit input. It guarantees the correction
values fit in *d* bits (10.1). Tuning may change *G*, but *G* must stay at
least 1.

### 7.2 Busy-signal guard (very quiet passages)

The Δ²/12 model only holds if the signal moves over many steps. If a block
is so quiet that it spans only a few steps, rounding error follows the
signal and becomes distortion, not noise. So:

    peak = max over the block of |x|          (as an integer; |−2^(d−1)| = 2^(d−1))
    b ≤ bitlen(peak) − G

where bitlen(*v*) is the number of bits needed to write *v* in binary
(bitlen(0) = 0, bitlen(1) = 1, bitlen(32768) = 16). With *G* = 3
(**starting point**) the block's peak is at least 4 steps, and usually more.
In normal music the spectral floor limits *b* long before this guard does;
it matters for fade-outs, very quiet intros and synthetic test signals.

### 7.3 Realised-error check

After rounding the block at a candidate *b*, compute exactly in 64-bit
integers:

    E = Σ over the N samples of the block of (x − y)²

The block passes if

    12 · E ≤ R · N · 4^b

with *R* = 2 (**starting point**). This says: the real error power may be at
most twice (3 dB above) the model value Δ²/12. Reasons:

- For a busy signal the real error power of 512 samples is within a few
  percent of the model, so the check passes.
- It catches blocks where many samples hit the clipping guard (6.4).
- It also catches signals that are not busy, for example a near-constant
  value whose remainder is always close to Δ/2: their error power can reach
  Δ²/4, three times the model.

All terms are integers: for *d* = 24 and *b* ≤ 21, *E* < 2^55 and
*R*·*N*·4^*b* < 2^55, so signed 64-bit integers do not overflow.

### 7.4 Digital silence

If every sample of the block in this channel is 0, then *F* = 0, *T* = 0
and *b* = 0. The output is all zeros, the same as the input, and FLAC
stores it as a constant subframe. Pare reports such blocks as silent.

### 7.5 Full scale and clipped input

Blocks with samples at or near full scale are handled by the clipping guard
(6.4) and the check (7.3). Pare never changes a sample by more than Δ − 1
and never produces a value outside the input range.

### 7.6 Block edges and the last block

- Every block is analysed with windows that reach into its neighbours
  (5.4). Frames outside the file are 0.
- The last block, with *N* < 512 frames, uses the same analysis positions
  as a full block (relative to its first frame), with zeros beyond the end
  of the file. The guards 7.2 and 7.3 use only its *N* real samples.
- A file shorter than 512 frames is one partial block. A file of 0 frames
  gives an output of 0 frames.
- The rounding step can change from one block to the next. Phase 1 does
  not smooth this. Each block's noise is already limited by a floor that
  looks into its neighbours.

### 7.7 Input that already has zero low bits

If the input already has *z* zero low bits in a block (for example 16-bit
audio in a 24-bit file), rounding with *b* ≤ *z* changes nothing. Pare
treats this like any other block. It reports *z* per block as a statistic.

## 8. Channels

### 8.1 Per channel (default)

Each channel is analysed and decided on its own: its own *F*, *b0*, guards
and *b*. This removes the most bits from each channel, and FLAC records
wasted bits per channel (per subframe).

### 8.2 Linked (option)

With the option `linked`, all channels of a block share one *b*:

1. Compute *b1* for every channel as in section 7, steps 1 and 2.
2. *b* = the smallest *b1* over all channels.
3. Round every channel with this *b*. If the check in 7.3 fails in any
   channel, lower *b* by 1 for all channels and repeat.

Reason for the option: FLAC may code a stereo pair as left and side, or
mid and side. The side channel (left minus right) only has as many zero low
bits as the channel with fewer zero low bits, so different *b* per channel
can waste some of the gain. Linked mode loses bits in one channel but may
make the stereo coding work better. Phase 3 measures which gives smaller
files; per channel stays the default until then.

## 9. Quality presets

### 9.1 Parameters

| Parameter | Meaning | Where |
|---|---|---|
| *m* (dB), as *g* | Margin of the rounding noise below the floor | 6.1 |
| *f_hi* (Hz) | Top of the band searched | 5.5 |
| *G* | Busy-signal guard, in bits | 7.2 |
| *R* | Realised-error allowance | 7.3 |
| Channel mode | per channel or linked | 8 |

### 9.2 Starting values

All values in this table are **starting points**, the spec room's own
reasoned guesses. They are not tuned yet.

| Preset | Margin *m* | Gain *g* (exact binary64) | Effective margin for noise-like music | *f_hi* | *G* | *R* | Channels |
|---|---|---|---|---|---|---|---|
| high | +6.02 dB | 0.25 | about 20 dB | 16000 Hz | 3 | 2 | per channel |
| standard | 0 dB | 1.0 | about 14 dB | 16000 Hz | 3 | 2 | per channel |
| portable | −6.02 dB | 4.0 | about 8 dB | 16000 Hz | 3 | 2 | per channel |

Reasons:

- The measured floor is already about 14 dB below the true level of a
  noise-like band (5.6). So *m* = 0 dB still keeps rounding noise well under
  the signal in its quietest smoothed band, and far under it everywhere else.
- The presets are exactly one bit apart (6.02 dB, a factor of 4 in noise
  power). Before guards, high removes one bit less than standard, and
  portable one bit more. This makes the presets easy to understand and
  easy to compare in listening tests.
- Gains of 0.25, 1 and 4 are powers of two, so *F*·*g* is exact in binary64.
  Tuned values in phase 3 may be any binary64 number; the spec will then
  give each one as an exact hexadecimal float, with the dB value as a note.
- **high** is for listeners who want a wide safety net, for example for
  further processing or very revealing equipment.
- **standard** aims at "not distinguishable from the original by trained
  listeners in blind tests on normal music".
- **portable** aims at "no annoying artefacts on headphones or in a car",
  for the smallest files.

### 9.3 How the presets will be tuned (phase 3)

1. **Material.** About 100 albums kept on the Mac, never committed, split
   at random by album into a tuning set (about 70%) and a hidden
   validation set (about 30%). Add a list of known hard samples: solo
   harpsichord, castanets and other sharp transients, applause, sparse
   electronic music with pure tones, solo piano with long decays, quiet
   fade-outs, heavily limited modern masters, and bass-heavy or organ
   music (5.5). Hard samples belong to the tuning set.
2. **Objective metrics** on every track and preset: ViSQOL (audio mode)
   and PEAQ (objective difference grade), compared with the original. These
   tools are only run on the Mac for measurement; they are never shipped.
   Track the worst 5% of tracks, not only the average.
3. **Size.** Encode with FLAC at a fixed block size of 512 and report
   kbit/s per preset, and the distribution of *b* per block.
4. **Blind ABX tests** on short excerpts, at least 16 trials per excerpt,
   with at least one trained listener. An excerpt counts as heard if the
   result is significant at p < 0.05.
5. **Search.** For each preset, step the margin in half-bit steps
   (3.01 dB) and pick the most aggressive value that meets its target:
   - high: no hard sample heard by any listener, and an extra half bit of
     margin on top;
   - standard: no excerpt from normal music heard, at most a small number
     of hard samples heard only by trained listeners;
   - portable: no artefact rated annoying in a short listening session on
     headphones.
   Then tune *f_hi*, *G*, *R*, the FFT sizes and smoothing widths only if
   the tests point at them.
6. **Validation.** Run the chosen values once on the hidden validation set
   (metrics and an ABX sample). If they fail there, the tuning is redone;
   the validation set must not be used for tuning.
7. **Record** all results and the final values in this spec with a new
   version number. Changed values must stay the project's own, justified by
   the tests.

## 10. Correction file

### 10.1 Definition

For every sample: *c* = *x* − *y*.

Within a block, |*c*| ≤ Δ/2 for a normally rounded sample and |*c*| ≤ Δ − 1
for a sample changed by the clipping guard. Since *b* ≤ *d* − *G* (7.1),
|*c*| < 2^(*d*−*G*) ≤ 2^(*d*−1), so the correction fits in a signed integer of the same
bit depth *d* as the original, with room to spare. Where *b* = 0, *c* = 0.

### 10.2 File format

The correction file is a WAV file (and in Maestereo a FLAC file made from
it) with:

- the same sample rate, bit depth *d*, channel count, channel mask and
  number of frames as the original;
- signed PCM samples *c*;
- a `pare` chunk with role "correction" (10.3).

Encoded with FLAC at block size 512, most of the correction is low-level
noise of known width, which FLAC stores reasonably well. Its size is
measured in phase 3.

### 10.3 The `pare` chunk

Both the processed file and the correction file carry a RIFF chunk with ID
`pare` (lowercase), little-endian:

| Offset | Size | Field |
|---|---|---|
| 0 | 2 | Spec version, 1 |
| 2 | 1 | Role: 0 = processed, 1 = correction |
| 3 | 1 | Preset: 0 = high, 1 = standard, 2 = portable, 255 = custom |
| 4 | 1 | Channel mode: 0 = per channel, 1 = linked |
| 5 | 3 | Reserved, 0 |
| 8 | 8 | Gain *g*, binary64 |
| 16 | 4 | *f_hi* in Hz |
| 20 | 1 | *G* |
| 21 | 1 | *R* |
| 22 | 2 | Reserved, 0 |
| 24 | 8 | Number of frames |
| 32 | 32 | SHA-256 of the original PCM |
| 64 | 32 | SHA-256 of the processed PCM |

"PCM" for the hashes means the samples as interleaved, little-endian,
signed integers of *d*/8 bytes each, frame by frame, channel 0 first. The
hashes tie a correction file to its processed file and let a restore prove
it got the original back.

In FLAC files the same fields are stored as Vorbis comments: `PARE_VERSION`,
`PARE_ROLE`, `PARE_PRESET`, `PARE_CHANNEL_MODE`, `PARE_GAIN` (hexadecimal
float), `PARE_F_HI`, `PARE_G`, `PARE_R`, `PARE_FRAMES`,
`PARE_ORIGINAL_SHA256` and `PARE_PROCESSED_SHA256` (lowercase hex). In
Maestereo these sit inside the encrypted container like all other tags.

### 10.4 Restoring the original

1. Check both files have the same sample rate, bit depth, channels and
   frame count, and that the processed file's hash matches
   `PARE_PROCESSED_SHA256` in the correction file. If not, stop with an
   error.
2. For every sample: *x* = *y* + *c*, computed in a 32-bit signed integer.
3. Check every *x* is in the range of bit depth *d*. If not, stop with an
   error (the files do not belong together).
4. Check the SHA-256 of the result against `PARE_ORIGINAL_SHA256`.

The restore is exact by construction: it is integer addition of the two
values whose difference was stored. It does not depend on repeating the
analysis, so it works even if the processed file came from a different
implementation or platform.

### 10.5 Playback of processed plus correction

A player (Hone in Maestereo) plays the lossless version by decoding both
FLAC streams side by side and adding them sample by sample, in integers,
before any volume, resampling or format conversion. Because both streams
use the same block size of 512 and the same frame count, the player can
decode frame *i* of each and add them. If the correction stream is missing
or late, the player can play the processed stream alone; this is a lossy
but valid version of the same music. Seeking works the same as for one FLAC
stream, done in both.

## 11. Determinism

### 11.1 Why

Restoring the original only needs exact integer addition (10.4), which is
always bit-exact. But Pare's output itself must also be identical on every
platform and in every build, because:

- the importer on iPhone, iPad and Mac must make the same `pare` rendition
  from the same source, so files can be matched, checked and deduplicated;
- the test vectors (14.1) must be checkable everywhere;
- a correction file made on one device must match a processed file made on
  another.

The output depends only on the integer *b* of each block and channel, and
the rounding is integer arithmetic. So determinism comes down to computing
*F* identically everywhere: a difference in the last bit of *F* can move
*T* across a threshold 4^*b* and change *b*.

### 11.2 Floating-point rules (normative path)

- All analysis arithmetic is IEEE 754 binary64 with round to nearest-even.
- Only these operations are used: +, −, ×, ÷ and comparisons. These are
  correctly rounded on every IEEE 754 platform, so the same operations in
  the same order give the same bits.
- No fused multiply-add. C sources must be compiled with
  `-ffp-contract=off` (and should also contain `#pragma STDC FP_CONTRACT
  OFF`), because some compilers fuse `a*b + c` by default. No `-ffast-math`
  or similar options. No x87 extended precision (use SSE2 on x86-64; arm64
  is fine).
- No calls to `sin`, `cos`, `exp`, `log`, `pow` or `sqrt` at run time. Their
  results differ between maths libraries.
- Every sum is evaluated in the order given in this spec: FFT stages as in
  5.7, smoothing sums in increasing bin order, *W* as in 11.3. No
  re-association, no tree reductions, no SIMD reductions unless they are
  proven bit-identical.
- Minimum and comparisons are exact and order-independent.
- Expressions are computed exactly as written, for example *T* =
  (*F*·*g*)·12.0.

### 11.3 Tables

- One table holds cos(2π·*i*/16384) for *i* = 0 … 16383, each value the
  binary64 number nearest to the true value. It is generated once with
  arbitrary-precision arithmetic (at least 40 significant digits) by a
  generator script in the repository, stored as hexadecimal floats, and
  checked by a SHA-256 in the build.
- For an FFT of size *n* ≤ 16384, cos(2π·*m*/*n*) is table entry
  *m*·(16384/*n*), and sin(2π·*m*/*n*) = cos(2π·(*m* − *n*/4)/*n*), taken
  from the table with the index wrapped modulo 16384.
- The Hann window is computed from the table as w[*i*] = 0.5 − 0.5·cos[...]
  (0.5·cos is exact; the subtraction is one rounded operation).
- *W* = Σ w[*i*]² is summed in increasing *i*, each square rounded, and
  stored per size.

### 11.4 Integer parts

Block splitting, *k*, band limits (*lo*, *hi*), positions, the rounding rule,
the clipping guard, bitlen, the guards and the realised-error check are all
integer arithmetic and exact.

### 11.5 Optional fast path

An implementation may offer a faster analysis (for example a real-input FFT,
SIMD, or Accelerate's double-precision FFT on Apple platforms) **only** if
the final *b* values stay identical to the normative path. One safe way:

1. Compute *T* with the fast path.
2. If *T* lies within a relative distance ε of any threshold 4^*b*
   (|*T* − 4^*b*| ≤ ε·4^*b*), recompute this block and channel with the
   normative path and use that result.
3. ε must be larger than the fast path's proven worst-case relative error
   in *T*, and is at least 2^−20.

Single-precision (binary32) FFTs must not be used: the quietest bins can be
more than 100 dB below the loudest, and binary32 rounding error relative to
the loudest bin can then exceed the quiet bins themselves.

Output made by a fast path must pass the same test vectors.

## 12. Performance notes

The normative path is expected to be fast enough on its own. For 44.1 kHz
(*k* = 1), each block and channel needs one 2048-point, three 512-point and
nine 128-point complex FFTs: roughly 2 × 10^5 floating-point operations.
Stereo at 44.1 kHz has about 172 block-channels per second, so about
4 × 10^7 operations per second of audio. A recent phone does several
billion scalar binary64 operations per second, so 20 times real time leaves
a wide margin.

At 192 kHz (*k* = 4) the cost per second of audio is roughly 15 times
higher, mostly from the long analysis, which overlaps 16 blocks. Phase 1
accepts this. Phase 2 can lower it (13.3).

Blocks are independent once their input neighbourhood is read, so they can
be processed in parallel. The output must be the same with any number of
threads.

## 13. Later phases (phase 2 and later)

These are described so the design leaves room for them. They are not part
of version 1 and must not be implemented in the phase 1 reference.

### 13.1 Adaptive noise shaping (phase 2+)

Instead of white rounding noise, shape the noise spectrum to follow the
measured floor: more noise where the signal is loud, less where it is
quiet. This lets Pare remove more bits for the same audibility.

- Per block and channel, derive a short error-feedback filter from the
  smoothed spectrum (for example by fitting a low-order all-pole model to
  the floor shape).
- Quantise with error feedback: subtract the filtered past rounding errors
  from each input sample before rounding it to a multiple of 2^*b*. The
  output is still a multiple of 2^*b*, so FLAC still sees wasted bits, and
  the correction file still works unchanged.
- The decision rule becomes: shaped noise level ≤ *g* × smoothed signal
  level in **every** band, not just the quietest.
- Risks: the filter must be stable, the error state must be carried across
  block edges in a specified way, and everything must stay deterministic
  (11). The clipping guard must take the feedback into account.

### 13.2 Linked channels tuning (phase 2+)

Measure per channel against linked (8.2) on the test set for file size,
including FLAC's stereo modes. Possible refinements: link only channel
pairs; link only when the *b* values differ by one; or choose per block the
mode that gives fewer total bits after FLAC.

### 13.3 Other block sizes (phase 2+)

512 samples is 11.6 ms at 44.1 kHz but only 2.7 ms at 192 kHz, where FLAC
frame overhead and the long analysis's 16-block overlap become costly.
Options: block size 512·*k* (with FLAC `-b` to match), so a block always
lasts about 11.6 ms; or 1024 or 4096 for high sample rates. Any change must
keep Pare blocks and FLAC frames aligned, and must update the positions in
5.4 and the test vectors.

### 13.4 Other ideas to test later

- Weighting the floor with a threshold-of-hearing curve, so quiet regions
  where hearing is less sensitive limit less.
- Limiting how much *b* may change from one block to the next.
- Dither, if listening tests show rounding artefacts on very sparse music.

## 14. Test plan

Test signals are generated by code in the repository. Real music stays
outside the repository.

### 14.1 Bit-exact restore (phase 2, must pass)

For each of 16-bit/44.1 kHz, 24-bit/96 kHz and 24-bit/192 kHz, and for
mono, stereo and 6 channels:

- processed + correction == original, for every sample, and the SHA-256
  values in the `pare` chunks match;
- also after encoding both files to FLAC at block size 512 and decoding
  them again;
- signals: white noise at several levels, pink noise, sine sweeps, single
  tones (including at 15.9 kHz and 50 Hz), impulses, digital silence,
  silence with a DC offset, full-scale square waves and clipped noise
  (clipping guard), a fade from full scale to silence, very short files
  (0, 1, 511, 512 and 513 frames), and a file whose length is not a
  multiple of 512.

### 14.2 Correctness of decisions

- Unit tests for each step: *k* thresholds, band limits *lo* and *hi* at
  every supported rate, positions, window and table checksums, FFT against
  a known DFT, bitlen, the rounding rule (including ties and negative
  numbers), the clipping guard, and the realised-error check.
- Digital silence gives *b* = 0. White noise of known variance gives the
  *b* expected from 6.2 in most blocks, with the bias of 5.6.
- Every processed sample in a block is a multiple of 2^*b*, and *b* matches
  the reported value.
- Presets are ordered: for every block, *b*(high) ≤ *b*(standard) ≤
  *b*(portable).
- Linked mode gives the same *b* in every channel of a block.

### 14.3 Determinism

- Test vectors: for each generated signal and preset, the list of *b* per
  block and channel, and the SHA-256 of the processed output, made with the
  reference implementation.
- They must match on macOS arm64, iOS arm64 and one x86-64 platform, in
  debug and release builds, with 1 thread and with many threads.
- A fast path (11.5) must give the same vectors.

### 14.4 Bits removed and bitrate (phase 3)

- Per preset: average *b* per channel, a histogram of *b*, the share of
  silent blocks, how often each guard limited *b*, and how often the
  clipping guard fired.
- File size after FLAC at block size 512, as kbit/s, for the processed file
  and the correction file, per preset, per album and in total.
- Compare with the original FLAC and with the WavPack hybrid core and
  correction file (the decision gate in issue #264).

### 14.5 Speed

Report times real time for 16/44.1 stereo, 24/96 and 24/192, on a Mac and
on an iPhone 15 or newer (target: at least 20 times real time for 16/44.1).

### 14.6 Quality

As in 9.3: ViSQOL and PEAQ per track and preset, worst 5% reported; blind
ABX tests on the tuning set's hard samples and on a sample of the hidden
validation set.

## 15. Open questions

These are for the build room and phase 3. The build room must add new
questions to `Docs/Spec-questions.md` and choose a documented default.

1. Is the 14 dB bias of the minimum (5.6) stable across real music, or
   should each analysis size get its own bias correction?
2. Is ignoring quiet regions below about 86 Hz (5.5) safe for organ and
   electronic bass music?
3. Does the short analysis need a window with lower side lobes than Hann to
   avoid leakage from loud bass?
4. Does linked mode (8.2) give smaller FLAC files than per channel for
   typical stereo music?
5. How large are correction files compared with WavPack's correction files?

## 16. Sources

All pages were opened on 2026-12-08 by the spec room. No page contained
LossyWAV code or constants. No LossyWAV-specific page (no repository, wiki,
forum thread or article about LossyWAV) was opened at all.

### Pages opened

| URL | What was taken from it |
|---|---|
| https://ccrma.stanford.edu/~jos/mdft/Round_Off_Error_Variance.html | Confirmation that rounding error, modelled as uniform on [−q/2, q/2], has variance q²/12 (used in 6.2). |
| https://www.rfc-editor.org/rfc/rfc9639 | FLAC format: wasted bits are signalled per subframe and restored by a left shift; the side channel needs one extra bit; fixed block size 512 is allowed and the last frame may be shorter (used in 1, 3.4 and 8.2). |
| https://ccrma.stanford.edu/~jos/bosse/Critical_Bandwidths.html | Critical bandwidth is about 100 Hz below 500 Hz and about 0.2·*f* above (used for the smoothing widths in 5.3). |
| https://ccrma.stanford.edu/~jos/bosse/Temporal_Masking.html | Pre-masking lasts up to about 20 ms, post-masking up to about 200 ms (used for the short analysis in 5.1 and 5.3). |
| https://discourse.llvm.org/t/fp-contraction-fma-on-by-default/64975 | Clang allows fusing `a*b + c` into a fused multiply-add by default within one expression; `#pragma STDC FP_CONTRACT OFF` turns it off (used in 11.2). |

### Requested but not read

| URL | Note |
|---|---|
| https://Www.wikipedia.org/wiki/Hann_window | Returned only a redirect to en.wikipedia.org; no content read. |
| https://en.wikipedia.org/wiki/Hann_window | The fetch was not allowed; no content read. The Hann window properties in 5.4 come from general signal-processing knowledge. |

### Web searches

Six searches were run. They showed only titles and links, and only the
pages above were opened from them:

1. "quantization noise power uniform step squared over 12 rounding"
2. "RFC 9639 FLAC wasted bits per sample subframe header"
3. "critical bandwidth hearing 100 Hz below 500 Hz 20 percent above
   psychoacoustics"
4. "clang -ffp-contract default on fused multiply-add C"
5. "Hann window equivalent noise bandwidth sidelobe falloff window
   function"
6. "temporal masking pre-masking duration milliseconds post-masking
   psychoacoustics"

None of the searches named LossyWAV.

### Own work

- The simulation of the bias of the minimum (5.6) was written and run by
  the spec room on generated white noise. Its code is not part of the
  repository and is not needed to implement Pare.
- All other values (FFT sizes, smoothing widths, positions, thresholds,
  guards, margins and the file layout) were chosen and justified in this
  document by the spec room.

### Internal sources

- Polefront-Software/Maestereo-client#264: the method description in our
  own words, the phases and the acceptance criteria.
