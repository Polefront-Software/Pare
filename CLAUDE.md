# Pare: notes for coding agents

Pare is a clean-room, BSD-licensed audio preprocessor in the style of the
LossyWAV *method*: per block of 512 samples it removes low bits that sit
below the quietest part of the spectrum, so a lossless codec (FLAC `-b 512`,
WavPack) stores the result much smaller. A correction file restores the
original bit for bit. It is built for Maestereo (issue
Polefront-Software/Maestereo-client#264).

## Clean-room rules (never break these)

1. **Never open, fetch, search for or quote LossyWAV source code**, its
   constants, its code comments, or any repository or archive that holds it.
   This includes forum posts with code or tables of internal constants.
2. **The spec is the only source** for how Pare works: `Docs/Spec.md`. If it
   does not answer something, add the question to `Docs/Spec-questions.md`
   and choose a documented, reasoned default.
3. **Log every external page you open** in `Docs/Provenance.md` (URL, date,
   why, what you used).
4. **No GPL code or dependencies.** Licence: BSD-2-Clause.
5. Spec changes and code changes go in separate pull requests, so the spec
   room and the build room stay apart.

## Layout

| Path | What |
|---|---|
| `Docs/Spec.md` | Functional spec, written in the spec room |
| `Docs/Provenance.md` | How the clean room works, and every source opened |
| `Sources/CPare/` | Portable C core: analysis, bit removal, correction |
| `Sources/Pare/` | Swift API |
| `Sources/pare-cli/` | Command-line tool for the Mac |
| `Tests/` | C and Swift tests, generated test signals only |

## How to work

- Output must be deterministic on every platform: the correction file has to
  restore the original bit for bit.
- Tests use generated signals; real music stays outside the repo (path from
  an environment variable) and is never committed.
- Plain English (B2) in docs and comments, sentence-case headings.
