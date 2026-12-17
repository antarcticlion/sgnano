# sgcc の x86（8086/186/286、DOS .COM）

2026-12-15。ユーザーの指示「x86 で COM ファイルを作れるように」「ターゲット CPU を指定できるように、
とりあえず 286 まで」「FPU の有無も最初から指定できるように」による。

## 使い方

```
sgcc --target=x86 --cpu=8086|186|286 --fpu=none|8087|287 input.c -o output.com
```

- `--cpu` を省くと 8086。`--cpu=186`/`286` では 186 以降の命令（即値シフトなど）を使ってよい。
- `--fpu` を省くと none。`none` で浮動小数点を使うとエラーになる。`8087`/`287`（`on` も可）で
  x87 の `float`/`double` を生成する。
- 出力は **DOS の .COM**。拡張子を省いた既定の出力は `a.com`（m33-sgx は `a.sgx` のまま）。
- プリプロセッサには `__SGCC_X86__`・`__X86__`・`__DOS__`・`__SMALL__`・`__SIZEOF_INT__=2`・
  `__SIZEOF_LONG__=4`・`__SIZEOF_POINTER__=2`、`__SGCC_CPU_8086__`/`186__`/`286__`、
  `__SGCC_FPU__`（0/1）と `__SGCC_FPU_NONE__`/`8087__`/`287__` を出す。

## 作り

- **1 セグメントの小さなモデル**: CS=DS=ES=SS、near 16 ビットポインタ。起動時に `DS=CS`・`ES=CS` にし、
  bss を `REP STOSW` で 0 にする。終了は `INT 21h AH=4Ch`、`main` の引数は 0（argc=0・argv=NULL）で
  呼ぶ。ファイルの先頭がセグメントの `0x100`。
- **型**: `int` は 16 ビット（`sgcc_target_t` に `int_size`/`int_align` を足した）、`long` は 32 ビット、
  `long long` は 8 バイト（まだコード生成しない）、ポインタは 16 ビット。`char` は符号なし。
- **関数**: 引数は呼ぶ側が右から左へスタックへ積み、呼ばれた側は `BP` の枠に写す。呼ぶ側が片づける。
  戻り値は 16 ビットが `AX`、32 ビットが `DX:AX`、浮動小数点は x87 の `ST0`。すべてのレジスタは
  呼び出しで壊れてよい（BP/SP を除く）。
- **式**: 16 ビットは AX、32 ビットは DX:AX。32 ビットの除算・余り・シフトは
  `apps/sgcc/x86_runtime.s` を `as` で組んだランタイム（`udiv32`/`sdiv32`/`shl32`/`lsr32`/`asr32`）を呼ぶ。
- **ランタイム**: `apps/sgcc/x86_runtime.s` を `.code16`（8086 の命令だけ）で組み、そのバイト列を
  `apps/sgcc/target_x86_rt.inc` に埋めている。`putchar`・`puts`・`putint`・`printf`（%c %s %d %u %x %X %o
  と l 修飾）・`exit`・`abort`・`strlen`/`strcmp`/`strcpy`/`strncpy`/`memcpy`/`memset`/`memcmp`。
  `stdin`/`stdout`/`stderr`/`errno` は bss の 0 の箱。`malloc`/`calloc`/`realloc` はまだ 0 を返すだけ。
- **x87**: `--fpu` があるときだけ。定数はデータ末尾の定数置き場から `FLD`、変数は `[BX]` から `FLD`、
  代入は `FST`/`FSTP`、四則は `FADDP`/`FSUBP`/`FMULP`/`FDIVP`、比較は `FCOMPP`+`FNSTSW`+`SAHF`、
  int/long ↔ double は `FILD`/`FISTP`（切り捨てにするため制御語を一時的に変える）。
- **大きな関数のリテラル**: m33 の DCP 作業で見つけた `LDR` の範囲の問題と同様、x86 では
  `MOV reg,imm16` にシンボルの絶対番地を埋める方式にした（リテラルプールを使わない）。

## 確かめたこと

- ホスト: `scripts/test_sgcc.py` **155 OK / 0 NG**（x86 の CPU/FPU 指定・`.COM` の先頭・8086 と 186 の
  シフト命令の違い・FPU なしの拒否・x86 の `long`/構造体/関数のコンパイル）、`eval_c_testsuite.py`
  **220 / 220**、`cppcheck` 0 件。
- 実機の代わりの pcemu（FreeDOS 1.4 を起動したホスト診断ランナー、`.COM` を入れて FDAUTO.BAT から
  実行）: `scripts/test_sgcc_x86.py` **4 OK / 0 NG**。
  - 8086・FPU なし: 32 ビットの除算・余り・シフト、関数引数（long 3 個）、構造体、文字列ランタイム、
    `printf` の `%d`/`%s` が **`X86_OK`**。
  - 286・287: `float`/`double` の四則・比較・int/long との変換・`if (0.0)` が **`FPU_OK`**。
  - 8086/186 のシフト命令の違い、CPU 386 と FPU 387 の拒否はホストの試しで確認。
- **実機（RP2350B）**: 最新の `sgcc.sgx`（157,672 B）を `A:/x86t/` に送り、実機の sgcc で
  `--target=x86 --cpu=8086 --fpu=none`（9668 B）と `--target=x86 --cpu=286 --fpu=287`（6312 B）の
  `.COM` を作った。ZMODEM で PC へ戻すと、どちらもホストで同じソースから作った `.COM` と
  **SHA-256 が一致**した。その `.COM` を pcemu/FreeDOS（486DX）で実行し、`T2 PASS`・`F PASS` を確認。
  その後 `S:/bin/sgcc.sgx` を 157,672 B の最新版へ差し替え（SHA-256 一致を確認）、`A:/x86t/` を削除して
  ファイラーを `A:/` に戻した。

## まだできないこと（次の段）

- `long long` のコード生成（型と sizeof はあるが、式に使うとエラー）。
- `printf` の `%f`/`%g`（浮動小数点の書式。ランタイムの書式が未実装）。
- `malloc`/`free`/`calloc`/`realloc` の実体、`fopen` などのファイル I/O、`sprintf`/`snprintf`。
- 構造体・共用体の値渡しと戻り値（代入はバイト写しで対応）。
- `argc`/`argv` の実値（いまは 0/NULL）。
- DOS の EXE（MZ）、NE、PE。次の段で、まず EXE（MZ）を考える。

## 2026-12-15 近い条件ジャンプと --fpu=8087 の扱い

- **見つけたこと**: x86 アセンブラの準備で sgcc の `.COM` を逆アセンブルしたところ、
  条件ジャンプが 386 以降の近い `Jcc`（`0F 8x rel16`）になっていた。286 までの CPU では
  この命令は無い。また `--cpu=286 --fpu=8087` と明示しても 287 扱いになっていた。
- **対処**: `apps/sgcc/target_x86.c` の `xb_jcc_placeholder` を、8086/286 で動く
  「逆の短い Jcc +3; JMP rel16」の 5 バイトに変え、`xb_patch_jcc16` は `E9` の後ろの
  rel16 を書き換えるようにした。`--fpu=8087` は CPU が 286 でも 8087 のままにし、
  `on/yes/1/87` だけ CPU に合わせる（286 なら 287）ようにした。
- **確かめ**: `test_sgcc.py` 155 OK / 0 NG、`test_sgcc_x86.py` 4 OK / 0 NG（pcemu/FreeDOS で
  `X86_OK`・`FPU_OK`）、`cppcheck` 0 件。実機 RP2350B の sgcc（157,648 B、SHA-256
  `ee8843d0...`）で `--target=x86 --cpu=8086 --fpu=8087` により `X86F87.COM` を作り、
  ホストのビルドと SHA-256 が一致、pcemu で `F bad=0 q=10` / `F PASS` を確認した。
  `S:/bin/sgcc.sgx` を 157,648 B に更新した。
- **未確認**: 実機の 8086/80287 実チップでの実行は未確認（pcemu は 486DX 設定）。
