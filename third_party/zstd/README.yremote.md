# zstd in YRemote

- Source: Zstandard 1.5.6, https://github.com/facebook/zstd/releases/download/v1.5.6/zstd-1.5.6.tar.gz
  (SHA-256 8c29e06cf42aacc1eafc4077ae2ec6c6fcb96a626157e0593d5e82a34fd403c1, as its `.sha256` says). License: dual BSD or
  GPLv2; YRemote takes it under the BSD license (`LICENSE`).
- Kept: `lib/common`, `lib/compress`, `lib/decompress`, `lib/zstd.h`, `lib/zstd_errors.h`. Left out: the programs, the
  tests, the dictionary builder, the legacy formats, and `huf_decompress_amd64.S` (built with `ZSTD_DISABLE_ASM`: MSVC
  does not take the `.S`, and one 60000-byte block at a time does not need it).
- Not changed. Used by the files channel (docs/files.md: each DATA block compressed on its own).
