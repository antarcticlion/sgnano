# mruby/c（vendored）

- Upstream: https://github.com/mrubyc/mrubyc
- Version: tag `release4.0.0`（`434bccd`）
- License: BSD-3-Clause（`third_party/mrubyc/LICENSE`）
- 使い手: `SGNANO_RUBY_VM=mrubyc`（旧 mruby/c + バイトコードコンパイラ構成）で使う。
  既定の mruby 4.0.0 構成でも、割り当て器 `third_party/mrubyc/src/alloc.c`（TLSF）だけを使う。
- 手直し: `third_party/VERSIONS.md` の「こちらで手を入れたところ」のとおり
  （記号表の外部化、`MRBC_HAL_AFTER_SLICE`、`MRBC_TICK_ATTR`）。
