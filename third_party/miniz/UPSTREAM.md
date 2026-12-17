# miniz（vendored）

- Upstream: https://github.com/richgel999/miniz
- Version: 3.1.2（`sgnano_povray` の `third_party/miniz` から 2026-11-07 に写した。deflate は 2026-11-14 追加）
- License: MIT（`third_party/miniz/LICENSE`）
- 使い手: `miniz_tinfl.c` はファームの `.vgz`（gzip）展開と `src/gfx/gfx_tiff.c` の Deflate、
  `miniz_tdef.c` は `apps/smf2vgm` の `.vgz` 書き出し（ファームには入れない）。
- 手直し: なし。版は `third_party/VERSIONS.md` も参照。
