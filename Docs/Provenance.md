# Provenance

Pare is a clean-room implementation of a published audio-processing
*method*. LossyWAV implements the same general idea and is licensed under
the GPL, so Pare must not copy its code, its constants, its structure or its
names. This file records how Pare was made, so anyone can check that it was
built only from allowed sources.

## The clean-room process

The work is split into three rooms. Each room is a separate session (a
person or an AI agent) with its own rules.

| Room | Writes | May use | Must never use |
|---|---|---|---|
| Spec room | `Docs/Spec.md` | General signal-processing and psychoacoustics knowledge; prose descriptions of the method without code; the FLAC format spec | LossyWAV source code, its constants, its code comments, any repository, archive or forum post that holds them |
| Build room | `Sources/`, `Tests/`, `Docs/Spec-questions.md` | `Docs/Spec.md` only, for how Pare works; general programming references | The same as the spec room, and any LossyWAV page at all |
| Check room | A review report before release | LossyWAV and Pare side by side | Nothing is copied from LossyWAV; anything too close in Pare is redesigned by the spec room and the build room |

Further rules:

- Spec changes and code changes go in separate pull requests.
- Every external page a room opens is logged below: URL, date, why, and
  what (if anything) was used.
- If a page turns out to contain LossyWAV code or tables of its internal
  constants, the reader stops, uses nothing from it, and logs it as
  "opened, contained code, not used".
- A lawyer reviews this process and does a quick patent search before
  Pare ships.

**A note on AI training data.** The spec room and the build room are AI
agents (Claude). Claude has likely seen LossyWAV material during training.
The spec room did not try to recall LossyWAV's design and derived each
value in the spec from stated reasons, but it cannot prove what its training
contained. That is why the written log and the check room matter: the check
room compares the finished Pare with LossyWAV and changes anything that is
too close.

## Spec room log

Session: spec room, 2026-12-08, for Polefront-Software/Maestereo-client#264.
Output: `Docs/Spec.md` version 1.0 (draft).

No page opened contained LossyWAV code or constants. No LossyWAV-specific
page (repository, wiki, forum thread or article) was opened or searched for.

### Internal sources

| Source | Why | Used |
|---|---|---|
| Polefront-Software/Maestereo-client#264 (issue text) | Task, method in our own words, phases, acceptance criteria | The method outline, the block size 512, the band of roughly 20 Hz to 16 kHz, the correction-file idea and the presets' names |
| This repository's `CLAUDE.md` and `README.md` | Rules and layout | File locations and rules |

### Web searches

Each search showed only titles and links. Only the pages listed under
"Pages opened" were opened.

| Date | Query | Pages opened from it |
|---|---|---|
| 2026-12-08 | quantization noise power uniform step squared over 12 rounding | ccrma.stanford.edu round-off error variance |
| 2026-12-08 | RFC 9639 FLAC wasted bits per sample subframe header | rfc-editor.org RFC 9639 |
| 2026-12-08 | critical bandwidth hearing 100 Hz below 500 Hz 20 percent above psychoacoustics | ccrma.stanford.edu critical bandwidths |
| 2026-12-08 | clang -ffp-contract default on fused multiply-add C | discourse.llvm.org FP contraction thread |
| 2026-12-08 | Hann window equivalent noise bandwidth sidelobe falloff window function | none (see "Requested but not read") |
| 2026-12-08 | temporal masking pre-masking duration milliseconds post-masking psychoacoustics | ccrma.stanford.edu temporal masking |

### Pages opened

| Date | URL | Why | What was used |
|---|---|---|---|
| 2026-12-08 | https://ccrma.stanford.edu/~jos/mdft/Round_Off_Error_Variance.html | Check the noise power of rounding | Rounding error modelled as uniform on [−q/2, q/2] has variance q²/12 |
| 2026-12-08 | https://www.rfc-editor.org/rfc/rfc9639 | How FLAC stores zero low bits and fixed block sizes | Wasted bits are per subframe and restored by a left shift; the side channel needs one extra bit; block size 512 is allowed and the last frame may be shorter |
| 2026-12-08 | https://ccrma.stanford.edu/~jos/bosse/Critical_Bandwidths.html | Choose smoothing widths | Critical bandwidth is about 100 Hz below 500 Hz and about 0.2·f above |
| 2026-12-08 | https://ccrma.stanford.edu/~jos/bosse/Temporal_Masking.html | Choose the short analysis length | Pre-masking lasts up to about 20 ms, post-masking up to about 200 ms |
| 2026-12-08 | https://discourse.llvm.org/t/fp-contraction-fma-on-by-default/64975 | Determinism rules for C builds | Clang may fuse `a*b + c` into a fused multiply-add by default within one expression; `#pragma STDC FP_CONTRACT OFF` turns this off |

### Requested but not read

| Date | URL | Note |
|---|---|---|
| 2026-12-08 | https://Www.wikipedia.org/wiki/Hann_window | Returned only a redirect; no content read |
| 2026-12-08 | https://en.wikipedia.org/wiki/Hann_window | Fetch not allowed; no content read. Hann window properties in the spec come from general knowledge |

### Own work

- A short simulation on generated white noise, written and run by the spec
  room outside the repository, to measure how far the minimum of the
  smoothed spectrum falls below the true noise level (about 14 dB median).
  It is described in `Docs/Spec.md` section 5.6.
- All FFT sizes, smoothing widths, positions, band limits, guards, margins,
  thresholds and the `pare` chunk layout were chosen by the spec room, with
  the reasons written in the spec.

## Build room log

### Session 1: reference implementation (phase 2)

Session: build room (Claude Code agent), 2026-12-08, branch `reference`,
for Polefront-Software/Maestereo-client#264. Output: `Sources/`, `Tests/`,
`Tools/`, `Makefile`, `Package.swift`, `Docs/Spec-questions.md` and
`Docs/Build-notes.md`.

**External pages opened: none.** No web page, web search, repository or
archive outside this repository was opened, fetched or searched. No
LossyWAV material of any kind was looked at.

#### Internal sources

| Source | Why | Used |
|---|---|---|
| `Docs/Spec.md` version 1.0 (branch `spec`, pull request #1) | The only source for how Pare works | Everything in `Sources/CPare/` and the tests |
| `Docs/Provenance.md`, `CLAUDE.md`, `README.md` | Rules and layout | Clean-room rules, file locations |
| Polefront-Software/Maestereo-client#264 (issue text, read with `gh api`) | Task and acceptance criteria | The list of criteria in the pull request; the CLI and test requirements |

#### Tools and general knowledge

- SHA-256 was written from the public standard (FIPS 180-4) from memory;
  its output is checked against the standard's published test vectors.
- The cosine table generator uses Python's `decimal` module, Machin's
  formula for π and the Taylor series for cosine (textbook mathematics).
- The FLAC frame-header reader in `Tools/flacinfo.py` follows the FLAC
  format (RFC 9639, the same document the spec room used); it was written
  from general knowledge of the format, without opening the RFC again.
- The WAV reader and writer follow the RIFF/WAVE and
  `WAVE_FORMAT_EXTENSIBLE` layouts from general knowledge.
- ffmpeg (already installed in the workspace, version 6.1.1) was run
  locally to encode and decode FLAC in the tests and the bench. It is an
  external test tool, not a dependency of Pare, and none of its code is
  used.
- No third-party code or library is included. Pare's only dependency is
  the C standard library (and XCTest for the Swift tests).

#### Own work

- All code, tests and test signals were written in this session from the
  spec. Where the spec did not answer a question, the default is recorded
  with its reason in `Docs/Spec-questions.md`.
- The bias measurement of the minimum (Spec 5.6) in
  `Docs/Build-notes.md` was made with the reference implementation on
  generated white noise.

## Check room log

Empty. The check room adds its review here before release.
