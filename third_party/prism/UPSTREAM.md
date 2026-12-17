# prism（vendored）

- Upstream: https://github.com/ruby/prism
- Commit: `c0e37816e97e23e92524a4070e1b99a4025bc63f`（v1.9.0、mruby-compiler2 のサブモジュールが指す版）
- License: MIT（`third_party/prism/LICENSE.md`）
- 使い手: `SGNANO_RUBY_VM=mrubyc` のときだけ mruby-compiler2 と一緒にファームへ組み込む。
- 手直し: `src/prism.c` の `pm_binding_powers` を `const` にした（スリープ中の SRAM 削減）。
  `src/node.c` などは ruby templates/template.rb の生成物。版は `third_party/VERSIONS.md` も参照。
