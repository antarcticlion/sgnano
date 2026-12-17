# mruby-compiler2（vendored）

- Upstream: https://github.com/picoruby/mruby-compiler2
- Commit: `e5691e71cf1cf811ba301022375cb1de0d13caf4`（2026-10-10 取得）
- License: MIT（`third_party/mruby-compiler2/LICENSE`）
- 使い手: `SGNANO_RUBY_VM=mrubyc`（旧 mruby/c + バイトコードコンパイラ構成）のときだけ
  ファームに組み込む。既定の mruby 4.0.0 構成では使わない。
- 手直し: なし（sgnano 側の設定は `src/ruby/defines*.txt`）。版は `third_party/VERSIONS.md` も参照。
