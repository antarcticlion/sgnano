# sgas の x86（8086/186/286 + 8087/287、DOS .COM）

2026-12-15。ユーザーの指示「次は x86 のアセンブラを用意しましょう。これも 286/287 までで
お願いします」による。ARM 用の既存 `sgas` に `x86asm.c` を足し、`--target=x86` で切り替える。

## 作ったもの

- `apps/sgas/x86asm.c` / `x86asm.h`: 16 ビット x86（Intel 構文）のアセンブラ本体。
- `apps/sgas/sgas.c`: `--target=m33-sgx|x86`、`--cpu=8086|186|286`、`--fpu=none|8087|287`、
  `--list-targets` の受け口。既定は従来どおり `m33-sgx`。
- 出力: x86 は既定で DOS `.COM`（起点 `0x100`、既定名 `<input>.com`）。
  `--raw` は起点 0 のフラットな生バイナリ（既定名 `<input>.bin`）。
- `.org` は先頭なら起点を変え（`.org 0x7C00` など）、途中なら 0 で埋める。
- 命令は 8086 の整数命令を基本に、186（`push imm`、`imul r,r[,imm]`、`C0/C1` 即値シフト、
  `pusha/popa`、`enter/leave`、`bound`、`ins*/outs*`）と 286（`lgdt/lidt/sgdt/sidt`、
  `sldt/str`、`lldt/ltr`、`verr/verw`、`lmsw/smsw`、`lar/lsl`、`arpl`、`clts`）を
  `--cpu` で検査する。32 ビットレジスタと 386 以降の命令は拒否する。
- FPU は `--fpu=8087`/`287` のときだけ x87 命令を許し、`--fpu=none` ではエラーにする。
  `fsetpm` は 287 のときだけ許す。387 以降の `fsin/fcos/fsincos/fprem1/fucom*` は拒否する。
- 条件分岐は 286 までに合わせ、範囲外なら次のパスで自動的に広げる:
  `jmp` は `E9 rel16`、`jcc` は「逆の短い Jcc +3; JMP rel16」の 5 バイト。
  `loop*`/`jcxz` と明示 `short` は短い形だけで、範囲外はエラー。明示 `near` の `jcc` は
  最初から 5 バイトの拡張形にする。
- ディレクティブ: `.org`、`.equ/.set/.equiv` と `NAME equ EXPR`/`NAME = EXPR`、
  `db/dw/dd/dq`、`.byte/.word/.long/.quad`、`.ascii/.asciz/.string`、
  `.space/.skip/.zero/resb/resw/resd`、`.align/.balign/.p2align`、`.text/.data` など。
  数値ローカルラベル `1:` と `1f`/`1b` に対応。
- 構文は Intel（`.intel_syntax noprefix` 風）。裸のシンボルは GNU as の Intel 構文と同じく
  直接メモリ参照、即値アドレスは `offset sym`。`rep`/`lock`/セグメント上書きの接頭辞に対応。

## 調べたこと・決めたこと

- **GNU as との比較**: ホストの `as --32` に `.intel_syntax noprefix`・`.code16`・`.arch i286`
  を与えた基準と、286 の幅広い整数命令が **349 B 完全一致**した。x87 は `.arch i686` を
  基準にして、四則・pop 版・比較・メモリ転送・制御・定数・超越関数などが **完全一致**した
  （GNU as は `fsetpm` を受け付けないため、`fsetpm` だけは Intel のバイト `DB E4` を直接確認）。
- **命令選択の癖**: GNU as は `add ax, 1` を `83 C0 01`、`add ax, 0x1234` を `05 34 12`、
  `shl ax, 1` を `D1 E0`、`shl ax, 3` を `C1 E0 03`（186 以降）にする。直接メモリと
  `AL/AX` は `A0..A3` の専用形を使う。同じ規則にすると `x86_runtime.s` の 1194 B が
  `target_x86_rt.inc` と完全一致した。
- **FPU の構文**: `fsub st(1), st(0)` は `DC E9`、`fsubp` は `DE E9`、`fsubrp` は `DE E1`。
  演算の `pop` 版はオペランド無しで `st(1), st(0)` を既定にする。
- **sgcc の近い条件ジャンプ**: 準備の途中で、sgcc の x86 出力が 386 以降の近い `Jcc`
  （`0F 8x`）を使っているのを見つけた。286 では動かないので、sgcc 側も逆の短い Jcc +
  `JMP rel16` に直した（`target_x86.c`。詳細は `sgcc_x86.md` の 2026-12-15 の節）。
- **`--fpu=8087` の明示**: 以前は `--cpu=286 --fpu=8087` でも 287 扱いになっていた。
  `8087` は明示どおり 8087、`on/yes/1/87` だけ CPU に合わせる（286 なら 287）ようにした。
  sgcc 側も同じにそろえた。

## 確かめたこと

- ホスト: `scripts/test_sgas.py` **42 OK / 0 NG**（ASan + UBSan + `-Wall -Wextra -Werror`）。
  - 既存 ARM の 14 項目（DCP 41 命令の GNU as とのビット一致・`.sgx` 出力など）は維持。
  - x86: `x86_runtime.s` が `target_x86_rt.inc` の 1194 B と一致、286 整数命令が GNU as
    と一致、287 x87 命令が GNU as と一致、`fsetpm` の 8087/287 の区別、8086/186/286 の
    世代差、32 ビットレジスタ拒否、`.COM` の起点 0x100 と `--raw` の起点 0、`.org 0x7C00`、
    長い条件ジャンプの自動拡張が GNU as の `.arch i286` と一致、未定義シンボル・未定義
    ローカルラベル・`short` 範囲外のエラー。
- `cppcheck`（sgcc + sgas）: **0 件**。
- pcemu/FreeDOS: アセンブラで作った `.COM` を実行。
  - 8086・FPU なし: `X86ASM_OK`。
  - 286・287: `fild/fmulp/fistp` で 2×3 を計算し `6 FPU_OK`。
- 実機（RP2350B）: 新しい `sgas.sgx`（**100,588 B**）を `A:/x86st/` に送り、
  `--target=x86 --cpu=8086 --fpu=none` で `ASMINT.COM`（23 B）、
  `--target=x86 --cpu=286 --fpu=287` で `ASMFPU.COM`（58 B）を作った。
  ZMODEM で PC へ戻すと、どちらもホストで作ったものと **SHA-256 が一致**した
  （`8e7548af...`、`d1fb38ab...`）。同じバイト列を pcemu で実行して上記の出力を確認。
  その後 `S:/bin/sgas.sgx` を 100,588 B（SHA-256 `15b419f8...`）に更新し、`A:/x86st/` を削除した。
- 実機（RP2350B）: sgcc の修正版（157,648 B、SHA-256 `ee8843d0...`）を `A:/x86u/` に送り、
  `--target=x86 --cpu=8086 --fpu=8087` で `X86F87.COM`（6382 B）を作った。ホストの
  ビルドと SHA-256 が一致し、pcemu で `F bad=0 q=10` / `F PASS`。`S:/bin/sgcc.sgx` を
  157,648 B に更新し、`A:/x86u/` を削除した。

## まだできないこと（次の段）

- x86 の `.macro`/`.endm`（ARM 側のマクロ機構と DCP 組み込みマクロは x86 では使わない）。
- 再配置可能オブジェクト／リンカ、DOS EXE（MZ）、NE、PE の出力。
- 386 以降の命令・387 以降の x87 命令（`fsin/fcos/...` は明示エラー）。
- `incbin`、`times`/`%rep`、GNU の `.fill` などの拡張ディレクティブ。
- 実機の 8086/80287 実チップでの実行は未確認（pcemu は 486DX 設定で実行）。
