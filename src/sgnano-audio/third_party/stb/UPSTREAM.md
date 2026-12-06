# stb_vorbis (vendored)

- Upstream: https://github.com/nothings/stb
- Commit: `d14d46f6b44456eb88beac58cba833a4135d4c89` (2026-11-01)
- License: MIT / Public Domain (see the header of `stb_vorbis.c` and `LICENSE`)
- Vendored date: 2026-11-06

## Local use

- Compiled directly as `third_party/stb/stb_vorbis.c`.
- The decoder is opened with a caller-provided `stb_vorbis_alloc` arena
  (`sgn_codec_t`), so setup allocations do not use `malloc`.
- `stb_vorbis` still uses libc `qsort` and the math functions at setup time.

## Update procedure

1. Replace `stb_vorbis.c` with the new upstream file.
2. Rebuild and run the host codec tests and the QEMU benchmark.
