# mruby-json（vendored）

- Upstream: https://github.com/mattn/mruby-json
- Commit: `b9871a463a1c7b7c81a3100aa128a17539ad7e53`（2026-09-23 取得）
- License: MIT（mruby-json・同梱 Parson とも。`third_party/mruby-json/LICENSE`）
- 手直し: `README.sgnano` のとおり、Parson の malloc/free を mrb_malloc/mrb_free にし、
  `MRB_DISABLE_STDIO` でファイル入出力を外す。版は `third_party/VERSIONS.md` も参照。
