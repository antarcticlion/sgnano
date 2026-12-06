# Dhrystone 2.1（C 版）

- 作者: Reinhold P. Weicker（1988）。元の Ada 版は Communications of the ACM vol. 27 no. 10（1984）。
- 出所: netlib の `dhry-c`（シェルの書庫）。buildroot の dhrystone パッケージが取ってきたものと同じ
  （sha256 `038a7e9169787125c3451a6c941f3aca5db2d2f3863871afcdce154ef17f4e3e`）。
  書庫を `sh` で走らせず、`sed 's/^-//'` と同じ処理で `dhry.h`・`dhry_1.c`・`dhry_2.c`・`README_C`・`RATIONALE` を取り出した（2026-11-20）。
- 配布の条件: 書かれた使用許諾は無い。ベンチマークとして自由に配られてきたもので、コピーレフトではない。
- 手直し: **無し**。SGX で組むときの定義（`apps/CMakeLists.txt`）で `main` / `scanf` / `printf` / `malloc` / `time` を
  `apps/cpubench/bench_dhry.c` のつなぎへ名前を替え、`-std=gnu89`・`-DTIME` で組む。
- 使い手: `apps/cpubench`（cpubench.sgx。ファームには入れない）。
