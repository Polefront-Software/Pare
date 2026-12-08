# Pare

Pare removes what you can't hear. For each block of 512 samples it finds the
quietest part of the spectrum and drops the low bits whose noise stays below
it, so FLAC or WavPack stores the music much smaller. An optional correction
file brings back every bit: processed plus correction equals the original.

Pare is a clean-room implementation of the LossyWAV method, written from a
functional spec ([Docs/Spec.md](Docs/Spec.md)) without using LossyWAV's code.
How that process works, and every source used, is in
[Docs/Provenance.md](Docs/Provenance.md).

Status: in development for [Maestereo](https://github.com/Polefront-Software/Maestereo-client)
(issue #264). Not ready for use.

Licence: BSD-2-Clause, see [LICENSE](LICENSE).
