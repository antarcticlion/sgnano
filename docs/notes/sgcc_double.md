# sgcc の倍精度 double（RP2350 DCP）

## 2026-12-14〜15: double を本物の 64 ビットにした（第 1 段）

それまでの sgcc は `double` を 4 バイトの単精度として扱い、FPv5-SP の命令で計算していた。
これを **IEEE 754 binary64（8 バイト、整列 8）** に変え、演算はファームの倍精度の表
（`sgx_api->double_funcs(&count)`、RP2350 の DCP を使う pico_double の版、並びは
`sdk/sgx/include/sgx_dfuncs.inc`）を呼ぶようにした。`float` は今までどおり FPv5-SP の命令。

### 作り

- 値の置き場: double は **r0（下位）: r1（上位）**（AAPCS の softfp と同じ）。式の途中の値は
  `PUSH {r0, r1}` で 2 語ずつ積む（int / float も 2 語ずつ。スタックをいつも 8 バイト境界に保つため）。
- 読み書き: `LDRD r0, r1, [r0]` / `STRD r0, r1, [r2]`。`emit_store_typed` の宛先は **r1 から r2 に変えた**
  （値が r0:r1 を使うため）。構造体の写しも r0 → r2、作業は r3。
- 表の呼び出し（`emit_dcall`）: `r12 = *__sgcc_dtab_var; r12 = r12[idx]; BLX r12`。
  使う番号: dadd 0、ddiv 1、dmul 2、dsub 4、dcmpeq 8、dcmplt 9、dcmple 10、i2d 14、ui2d 16、
  d2iz 18、d2uiz 20、d2f 22、sqrt 23。`!=` は dcmpeq の結果を反転（NaN でも真）。`>` `>=` はパーサーが
  左右を入れ替えて `<` `<=` にしている。
- 起動（`_sgcc_start`）で `api->double_funcs(&count)` を呼び、`count >= 24` なら表の番地を
  `__sgcc_dtab_var`（.bss）に入れる。足りない・関数が無いときは 0 のまま（**そのとき double を使うと落ちる**。
  ABI 1.1 以降のファームなら表はある）。
- 型の変換は `emit_convert(from, to)` に 1 本化（キャスト・代入・return・引数・`?:`・二項演算で使う）。
  float → double は表に無いので自前の `__sgcc_f2d`（整数の演算で組み立て、非正規化数は VMUL で 2^64 倍して正規化）。
- 呼び出し: **AAPCS の置き場**（`aapcs_slot`）。double は偶数番のレジスタの組（r0:r1 / r2:r3）、あふれたら
  スタックの 8 バイト境界（以後 NCRN = 4）。呼ぶ側は `4 + スタック語数（偶数）` 語を sp から取って
  `STR.W` で並べ、`POP {r0-r3}` してから呼ぶ。受ける側（プロローグ）も同じ決め方で仮引数を写す。
  プロトタイプの仮引数の型へ変換し、可変長の部分とプロトタイプが無いときは float を double に上げる。
- パーサー: 関数型に `param_tys` / `n_params` / `is_variadic` / `has_proto` を持たせた（宣言子の
  `(...)` と関数定義の両方で記録）。浮動小数点の定数の `f` / `F` は float 型になる（それまでは全部 double）。
  大域変数の double の初期値は 8 バイトで書き、`eval_const_fp` で `-1.5`・`1.0 / 3.0` などを畳む。
- 定数の double → float は **`sgcc_f64_to_f32_bits`（整数だけ、最近接偶数、非正規化数を保つ）**
  （`sgcc_type.c`）。実機で動く sgcc では C の `(float)` キャストがファームの d2f になり、
  **非正規化数が 0 になった**（下の確かめ）ため。ホストで gcc の `(float)` と乱数 2000 万個 + 端の値で一致を確認。
- `<float.h>` の `DBL_*` を binary64 の値にした。`fabs(double)` は r1 のビット 31 を落とすだけ、
  `sqrt(double)` は表の 23 番へ飛ぶ。`fabsf` / `sqrtf` は単精度の命令のまま。

### 確かめたこと

- ホスト: `test_sgcc` 100 OK / 0 NG（phase4 に float だけの関数と、double の `blx ip`・`ldrd`・`strd` の
  逆アセンブル確認を足した）、`c-testsuite` 220 / 220、CRASH/UB 0、cppcheck 0 件。
- 実機（RP2350B、2026-12-14〜15）: ホストで作った試しのプログラムで、0.1 + 0.2、1 − 0.1、0.1 × 3、1 / 3、
  sqrt(2)、1e15 + 1、(double)123456789、(double)0.1f の**ビット列がホストの答えと全部一致**。
  比較・混在した引数（int と double を交互に 6 個）・double の return・(int) / (unsigned) への変換・
  大域変数の初期値・構造体の中の double・NaN の比較・調和数の足し上げも通った（`DCP_PASS`、code 0）。
- 実機の sgcc で同じ試しをコンパイルすると、**1e-40f（float の非正規化数）だけ 0 になって落ちた**。
  上の整数だけの変換に直したが、**直した sgcc を実機でもう一度確かめるのはまだ**。

### 気づいたこと（直していない）

- ファームの `vsnprintf` は `%.17g` などでも **有効数字が 10 桁ほどしか出ない**
  （0.30000000000000004 が `0.30000000000000000`、sqrt(2) が `1.4142135620000000`）。値そのものは正しい
  （ビット列で確認）。ファーム側の書式の作り。
- ホスト（64 ビット）で作った sgcc は `offsetof(sgx_api_t, …)` が 8 バイトのポインタで数えられ、
  実機で動かすと api の別の欄を読んで落ちる（ホストで作った sgcc で実機用の .sgx を作るなら `gcc -m32`）。
  `test_sgcc.py` は実機で動かさないので困らない。
- sgcc でコンパイルした**可変長引数の関数の中の `va_arg(ap, double)` は未対応**（`<stdarg.h>` が 4 バイトずつ進む）。
- `<math.h>` の sin / cos / exp / log / pow などは C で書いた static 関数で、double で計算されるようになったが、
  式（級数など）は単精度のつもりのまま。表の 24〜55 番に向けるのが第 2 段。
- `long long` は型が 8 バイトなのにコード生成が 32 ビットのまま（第 3 段、前からの不具合）。
- `a += b` は左辺を 2 回評価する（前からの作り。副作用のある左辺で違いが出る）。

## 2026-12-15: 第 2 段（`<math.h>` の表・可変長引数）・第 3 段（`long long`）・大きな関数のリテラル

### 第 2 段: `<math.h>` と可変長引数

- `<math.h>` の `sin`・`cos`・`tan`・`asin`・`acos`・`atan`・`atan2`・`sinh`・`cosh`・`tanh`・
  `asinh`・`acosh`・`atanh`・`exp`・`exp2`・`expm1`・`log`・`log2`・`log10`・`log1p`・`pow`・
  `hypot`・`cbrt`・`ldexp`・`copysign`・`trunc`・`floor`・`ceil`・`round`・`fmod`・`remainder`・
  `fma`・`sqrt` を、C の静的関数から**倍精度の表（`sgx_dfuncs.inc` の 23〜55 番）へのスタブ**に
  変えた。スタブは 33 本（`target_m33.c` の `k_math_stubs`／`addr_rt_dmath`）で、引数をそのまま
  表の関数へ尾で飛ぶ。起動の表の長さの確認を `DF_NEED = 56` にした。
- `float` 版（`sinf` など）は double 版へのマクロ（`sin((double)x)` を `float` に戻す）。
  `fabsf`/`sqrtf` は FPv5-SP の命令のまま。
- 定数を binary64 の値にし、`HUGE_VAL`・`INFINITY`・`NAN`・`isnan`・`isinf`・`isfinite`・
  `signbit`・`M_PI_2` などを足した。
- **利用者が書いた可変長関数**の可変長の部分は、呼ぶ側が**全部スタックへ 8 バイトずつ**積む
  （名前付き引数は AAPCS のまま）。プロローグで仮引数の後のスタック位置（`cur_va_off`）を
  決め、`__sgcc_va_start()` が `r7 + cur_va_off` を返す。`va_arg(ap, type)` は
  `(sizeof(type)+7)&~7` だけ進める（`va_arg(ap, double)` も 8 バイト境界）。`printf` などの
  実行系の可変長関数は従来どおり AAPCS の並び（`is_builtin_variadic` で分ける）。
- 実機（`apps/sgcc/hwtest/math_dcp.c`・`varargs_dcp.c`）: 表の関数 26 本と `sinf`、および
  `va_arg(double)`・`va_arg(int)`・名前付き引数 5 個の可変長関数で **`MATH_PASS`・`VAR_PASS`**。
  `log2(8.0)` は 2.9999999999999996 で 3.0 と完全一致しないため、テストは許容差にした。

### 見つけて直した不具合: 大きな関数のリテラルプール

- `math_dcp.c` が実機で `_vsnprintf` の中の HardFault（`bfar=0x28002001`）になった。原因は
  関数末尾にまとめて吐いていたリテラルプールが `LDR.W [pc, #imm12]` の届く ±4KB を超え、
  `patch_ldr_pc` が imm12 を黙って切り詰めていたこと（形式文字列のポインタが別の命令語を指した）。
- `emit_load_sym_addr` を、その場に `.word` を置いて `B.W` で飛ばす形（LDR.W rt,[pc,#4] /
  B.W / .word）に変えた。これで距離の制限が無くなった。`test_sgcc` に 700 行の関数の試しを足した。

### 第 3 段: `long long` を 64 ビットにした

- 型は前から 8 バイト・整列 8 だったが、コード生成が 32 ビットのままだった。値を **r0（下位）:
  r1（上位）**で運び、読み書きは `LDRD`/`STRD`。AAPCS は double と同じ 2 語（偶数レジスタの組・
  8 バイト境界）、可変長引数は 8 バイト枠（`va_arg(ap, long long)` もそのまま）。`printf("%lld")`
  も通った（pico_printf の `long long`）。
- 加減算・乗算・ビット演算・比較はインライン、**シフトと除算・剰余はランタイム**（`target_m33.c`
  に埋めた命令列。`arm-none-eabi-as` で組んでバイト列にした）: `__sgcc_shl64`・`__sgcc_lsr64`・
  `__sgcc_asr64`・`__sgcc_udiv64`（商 r0:r1・余り r2:r3）・`__sgcc_sdiv64`。
- 変換: `long long` ⇔ `double` は表の `__aeabi_l2d`/`ul2d`/`d2lz`/`d2ulz`、`float` へは double 経由、
  32 ビット整数へは下位 32 ビット、32 ビット整数からは符号・ゼロ拡張。
- 字句・型: `LL`/`ULL` 接尾辞と 32 ビットを超える整数リテラルを 64 ビット型にした（`is_llong`）。
  `common_ty` が 8 バイトの unsigned を 4 バイトに落としていたのを直した。大域初期化子の定数式の
  シフトを 64 ビットでは `& 63` にした。
- 実機（`apps/sgcc/hwtest/ll64.c`・`ll64_ops.c`）: 四則・符号付き/なしの除算と余り（4 通りの符号）・
  シフト 0/31/32/63・比較（unsigned の境界を含む）・型変換・スタック渡しを含む 6 引数・構造体の
  メンバ・`printf("%lld"/"%llx")` を確認し **`LL_PASS`・`LL2_PASS`**。

### 結果

- ホスト: `scripts/test_sgcc.py` **140 OK / 0 NG**（数学表・可変長引数・`long long`・大きな関数の
  逆アセンブル確認を追加）、`scripts/eval_c_testsuite.py` **220 / 220**、CRASH/UB 0、`cppcheck` 0 件。
- `build/sgx/sgcc.sgx` は **134,484 B**（2026-12-15 00:56、定数式のシフト修正を含む）。
  この最終ビルドを実機 `A:/dcptest/sgcc.sgx` に送り、`math_dcp.c`/`varargs_dcp.c`/`ll64.c`/`ll64_ops.c`
  をコンパイル・実行して **4 本とも PASS**（`MATH_PASS`・`VAR_PASS`・`LL_PASS`・`LL2_PASS`）、既存の
  `phase4.c`・`stdhdr.c`・`all24.c` も **3 本とも PASS**（`STDHDR_PASS jr=77 sq=5`、`ALL24_PASS wc=0x3042 mag=5`）。
  そのあと `S:/bin/sgcc.sgx` を 134,484 B の新版へ差し替え（COPY で写し、ZGET で SHA-256 一致を確認）、
  実機 `A:/dcptest/` の試しのファイルとフォルダを削除し、ファイラーを `A:/` に戻した。
- まだやっていない: `va_arg` で構造体を渡す可変長関数（もともと構造体の値渡しが未対応）、
  `float` の可変長引数の `va_arg(ap, float)`（既定の実引数拡張で double になるので C では書かない）。
