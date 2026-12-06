# Linpack ベンチマーク（C 版）

- 作者: Bonnie Toy の C への移植（1988）、Will Menninger の手直し（1993）、Jack Dongarra の daxpy の直し（1994）。
- 出所: netlib の `benchmark/linpackc.new`（https://netlib.org/benchmark/linpackc.new、2026-11-20 に取得）を `linpack.c` として置いた。
- 配布の条件: 書かれた使用許諾は無い。netlib で自由に配られているもので、コピーレフトではない。
- 手直し（1 つ）:
  1. 30 行目の `#define DP` を `#ifndef SP` で囲んだ（単精度の殻 `apps/cpubench/lp_sp.c` が `SP` を定義すると、元は `DP` も立って
     `REAL` の型がぶつかった。元の版は単精度にするときこの行を書き換える前提）。
- 使い方: `apps/cpubench/lp_body.inc` が同じ翻訳単位に読み込み、static な `matgen`・`dgefa`・`dgesl` を直接呼ぶ。元の `main` は名前を替えて使わない。
- 使い手: `apps/cpubench`（cpubench.sgx。ファームには入れない）。
