# Opus in YRemote

- Source: libopus 1.5.2, https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz
  (SHA-256 65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1). License: BSD 3-clause (COPYING).
- Kept: the library's sources, its CMake files `Makefile.am` and `configure.ac` (CMake reads the source lists and the version from them). Left out: docs, tests, the autotools build, and the neural network
  model data of `dnn/` (DRED, OSCE and deep PLC are off: `OPUS_DRED`, `OPUS_OSCE`, `OPUS_DEEP_PLC` unset).
- Not changed.
