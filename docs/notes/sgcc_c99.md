# sgcc の C99 合致度の調査と直し（2026-12-16〜）

ユーザー指示（2026-12-16）: sgcc の C99 規格合致度を調べ、テストを通るだけでなく C99 に合うように直す。
見つけた問題はこのファイルに逐次書く（状態: 未 / 直し中 / 済）。

## 調べ方

- **c-testsuite の「220/220」はコンパイルが通った数だけ**（`scripts/eval_c_testsuite.py` は .sgx ができて
  magic が正しいかしか見ない。走らせて `.expected` と比べていない）。
- QEMU mps2-an505 で .sgx を走らせる小さなローダーを作った（作業場はスクラッチパッドの `c99/`:
  `run.c` = .sgx の再配置・API 表（term_write / vsnprintf / psram_alloc / double_funcs / exit など）、
  `runc.sh` = コンパイル→リンク→QEMU、`ct.sh` = c-testsuite を走らせて `.expected` と比べる、
  `p/*.c` = C99 の項目ごとの試し（期待値は `gcc -m32 -std=c99 -funsigned-char -trigraphs`）、`pt.sh`）。
- **ホストで 64 ビットとして組んだ sgcc は API 表の `offsetof(sgx_api_t, …)` を 64 ビットで計算し、
  出力の .sgx が API を呼ぶと HardFault する**（ホスト試験は逆アセンブルしか見ないので気づかなかった）。
  調査では `gcc -m32` で組んで回避した。実機の sgcc.sgx は 32 ビットなので影響なし。【未】ホスト試験の直し

## 直す前の結果（2026-12-16）

- c-testsuite を実行して比べると **209 / 220**。
  外れ: 00040（8 クイーン、QEMU で 20 秒の打ち切り。遅いだけか未確認）、00187（ファイル I/O。ローダーの
  スタブのせい）、00189（可変長の `fprintf` を関数ポインタで呼ぶと誤り）、00197（static 局所変数）、
  00204（構造体の値渡し・可変長の構造体）、00206（`#pragma push_macro`、GCC 拡張）、00211（main の戻り値）、
  00212（`__ILP32__` などの GCC の定義）、00216（HardFault、未調査）、00219（C11 `_Generic`）、
  00220（ワイド文字列）。
- 自作の試し 18 本で 3 本だけ一致（p11 流れ・p12 ポインタ・p16 long double）。

## 見つけた問題

| # | 問題 | C99 | 状態 |
|---|---|---|---|
| 1 | `static` の局所変数を自動変数として扱う（`parse_local_decl` が `is_static` を見ない）。呼ぶたびに初期化し直す | 6.2.4 | 未 |
| 2 | ビットフィールドの幅を読み飛ばし、ふつうのメンバーとして並べる（配置・切り詰め・符号拡張・格上げが誤り） | 6.7.2.1 | 未 |
| 3 | VLA の要素数が定数でないと **64 に決め打ち**（`sizeof` 誤り、64 を超えるとあふれる）。仮引数の `int m[r][c]` は「not a constant expression」 | 6.7.5.2 | 未 |
| 4 | 整数の値の型が 6.4.4.1 の表と違う（`0xFFFFFFFF` が int の -1、`2147483648` が int、`3000000000` が int） | 6.4.4.1 | 済（p03） |
| 5 | 16 進の浮動小数点の値（`0x1.8p3`）が読めない | 6.4.4.2 | 直し中（字句済み、未試験） |
| 6 | `__func__` が無い | 6.4.2.2 | 未 |
| 7 | `main` の終わりに達しても 0 を返さない（戻り値がごみ） | 5.1.2.2.3 | 未 |
| 8 | 比較・除算・剰余・右シフトの符号の有無を左の項だけで決める（`-1 < 1u` が真、`-1L < 1UL` が真） | 6.3.1.8 | 済（M33、p06） |
| 9 | 構造体の値渡し: 呼ぶ側は番地を渡し、呼ばれる側は番地の 1 語だけを局所に入れる（中身を読むとごみ） | 6.5.2.2 | 未 |
| 10 | 複合代入（`a[i++] += 1`）と前置・後置の `++` / `--` が左辺を 2 回評価する | 6.5.16.2 | 未 |
| 11 | 後置 `++` / `--` の値を `(x = x+1) - 1` で作るため、`unsigned char` の 255 が -1、`_Bool`・浮動小数点で誤る | 6.5.2.4 | 未 |
| 12 | 大域の初期化子で、連鎖した指示子（`.b.y`、`.tag[1]`）と配列の要素のメンバー（`[1].x`）が読めない | 6.7.8 | 未 |
| 13 | 大域の `int *gp = (int[]){3,4,5};` が読めない（括弧つき複合リテラルを剥がす GCC 拡張の処理が誤って働く） | 6.5.2.5 | 未 |
| 14 | K&R 形式の関数定義（`int f(a, b) int a; char *b; {…}`）が読めない | 6.9.1 | 未 |
| 15 | ワイド文字 `L'あ'` が「unterminated char literal」、`L"…"` は 1 バイトずつの `char` の並びになる | 6.4.4.4 / 6.4.5 | 済（p14） |
| 16 | 国際文字名（`é`）が文字列・識別子で使えない | 6.4.3 | 直し中（字句済み、未試験） |
| 17 | ダイグラフ（`<: :> <% %> %: %:%:`）とトライグラフ（`??=` など）が無い | 6.4.6 / 5.2.1.1 | 直し中（ダイグラフの字句だけ済み。前処理の `%:` とトライグラフは未） |
| 18 | `_Pragma` 演算子が無い | 6.10.9 | 未 |
| 19 | `__STDC_HOSTED__` が定義されていない | 6.10.8 | 未 |
| 20 | `#` の文字列化で空白の並びを 1 つにまとめない（`#x` の `a  +   b` がそのまま） | 6.10.3.2 | 未 |
| 21 | `#if` の算術が intmax_t / uintmax_t にならない（`(-1 < 0u) == 0`、`0x7fffffffffffffff > 0` が偽） | 6.10.1 | 未 |
| 22 | `<stdint.h>` に `intmax_t` などが無い | 7.18 | 未 |
| 23 | 可変長の組み込み（`printf` / `fprintf` など）を関数ポインタで呼ぶと引数が届かない（00189） | 6.5.2.2 | 未 |
| 24 | `_Complex` / `_Imaginary` は予約語だけで型が無い（`<complex.h>` は形だけ） | 6.2.5 | 未（**実装する**: 2026-12-16 ユーザー決定） |
| 25 | `sizeof` の結果が符号つきの int（size_t = unsigned int のはず） | 6.5.3.4 | 未 |
| 26 | 狭い文字定数で複数の文字（`'ab'`）が最後の 1 文字しか見ない | 6.4.4.4 | 直し中（字句済み、未試験） |
| 27 | エラーの行番号が #include で展開した行も数えるのでずれる（前処理が行の印を出さない）。規格の問題ではないが使いにくい | — | 未 |
| 28 | `__DATE__` / `__TIME__` が `"Dec 14 2026"` / `"00:00:00"` の決め打ち | 6.10.8 | 未 |
| 29 | 00216 が HardFault（原因は未調査） | — | 未 |
| 30 | **M33 の 64 ビット整数の比較で、下位の語を符号つきで比べていた**（`0 < 2147483648LL`・`b > 0` が偽）。上位の語が等しいときの下位の比較はいつも符号なし | 6.5.8 | 済（`emit_i64_compare`） |

## C99 では問題でないもの（記録だけ）

- `long double` を `double` と同じにする（6.2.5 で許される）。
- 配列の仮引数の `[static N]` / `[restrict]` を読み飛ばす（意味の上では許される）。
- `_Generic`（00219）・`#pragma push_macro`（00206）・`__ILP32__`（00212）は C11 / GCC 拡張。

## 申し送り（2026-12-16、使用量が尽きそうなので途中で引き継ぐ）

### いまの状態
- **リポジトリの変更はまだコミットしていない**（`alpha4`）。変えたファイル: `apps/sgcc/sgcc.h`・`sgcc_lex.c`・
  `sgcc_parse.c`・`sgcc_pp.c`・`sgcc_main.c`・`target_m33.c`、このノート。ホストの組み立ては通る。
- **既存の試し（`test_sgcc` 155・`test_sgcc_x86`・`_6502` 88・`_z80` 38・`_68000` 89・`_link` 56・
  `test_crossbench` 61・`eval_c_testsuite.py`）はまだ回していない**。コミットの前に必ず回す。
  特に字句（ダイグラフ・文字定数の多文字・整数の型）と前処理（トライグラフ・文字列化・`#if` の算術）は
  全バックエンドに効く。スタイル（`scripts/style_fix.py --write` → `scripts/check_style.py`）と cppcheck も。
- 自作の試し 18 本のうち通るのは 8 本（p03 p06 p10 p11 p12 p14 p16 p17）。c-testsuite の実行は直したあと回していない。

### 入れた直し（未試験の部分あり）
- 字句: 16 進の浮動小数点、整数の値の 10 進/8 進・16 進の区別（`is_dec`）、ワイド文字・ワイド文字列（`wstr`）、
  `\u` / `\U`（文字列は UTF-8、識別子は `sgcc_fold_ucn` を `sgcc_main.c` で字句の前に）、多文字の文字定数、
  エスケープ `\?`、ダイグラフ（字句）。
- パーサー: `int_const_type`（6.4.4.1 の表）、`read_str_lit`（狭い・ワイドの連結）、`new_wstr_literal`、
  局所・大域の配列の初期化子でワイド文字列。
- M33: 比較の符号の有無を両方の項から・除算などは結果の型から（`gen_expr` の整数の二項）、
  64 ビットの比較の下位の語は符号なし（`emit_i64_compare` の `cond_lo`）。**x86・6502・z80・68000 の
  バックエンドにも同じ誤り（#8・#30）があるかは見ていない。**
- 前処理（組み立ては通ったが試していない）: トライグラフ（`splice_lines`）、文字列化の空白と \ の付け方
  （`stringify_arg`、`__FILE__` は `quote_str`）、`_Pragma` を消す、`#if` を intmax/uintmax で（`pv_t`）、
  `%:` の指令とマクロ本体の `%:%:` / `%:`。

### 残り（表の「未」の行）と進め方の案
1. 前処理の残り: `__STDC_HOSTED__ 1`（`pp_init_predefs`）、`__DATE__` / `__TIME__` を実時刻に
   （実機は `sgx->utc_us()` + 9 時間、ホストは `time()`。`sgcc_main.c` に時刻の関数を置いて pp から呼ぶ）、
   #include のあとの行番号（pp が `#line N "file"` の印を出し、字句で読む。`-E` の出力が変わるので
   `test_sgcc*.py` の `-E` の試しを確かめる）。
2. `static` 局所（`parse_local_decl` で `is_static` のとき `name.Lsl_N` の大域を作り `parse_ginit_into` で初期化）。
3. `main` の終わりで `return 0`（`parse_toplevel` の関数定義の 2 か所）。
4. `__func__`（関数ごとの static const char 配列）。
5. 後置 `++`/`--`・複合代入の 2 回評価（パーサーで一時変数の文式 `({ T *tp = &x; T o = *tp; *tp = o + 1; o; })` に下ろす）。
6. 構造体の値渡し（M33 の呼ぶ側・呼ばれる側。p08）、可変長の組み込みを関数ポインタで（00189）。
7. 初期化子の指示子の連鎖（`parse_ginit_into` と局所の側）、大域の `(int[]){…}`。
8. ビットフィールド（`sgcc_member_t` に `bit_offset` / `bit_width`、読み書きをシフトとマスクに下ろす）。
9. VLA（隠れた局所に大きさ、M33 は SP を下げて取る。ほかのバックエンドは 64 の決め打ちをやめて誤りに）。
10. K&R の定義、`<stdint.h>` の `intmax_t`、`sizeof` を unsigned に、00216 の HardFault、00040 の打ち切り。
11. **`_Complex` は実装する**（2026-12-16 ユーザー決定）。`float` / `double` / `long double _Complex` の型
    （大きさは要素の 2 倍、整列は要素と同じ）、`_Complex_I` / `I`、実部・虚部の加減乗除（除算は C99 の付録 G に
    近い形で）、実数との通常の算術変換、`creal` / `cimag` / `conj` / `cabs` などの `<complex.h>`、
    値渡し・戻り値（M33 の AAPCS softfp では構造体と同じ扱い）。まず M33 で、ほかのバックエンドは誤りにする。
    試しは p15_complex。
12. ホスト試験の 64 ビットの API のずれ（上の「調べ方」）を直すか書き残す。
13. 終わったら `SPEC_sgcc.md` と CLAUDE.md の sgcc の行を更新し、`alpha4` にコミット（push はしない）。
    実機の `sgcc.sgx` を作り直して確かめるのは、実機を使ってよいかユーザーに聞いてから。

### 試しの道具とスクラッチパッド
- 調査と試しは、はじめセッションのスクラッチパッド `/tmp/claude-1000/s/361098504124/scratchpad/c99/`
  で行った（リリースエンジニアリング中でリポジトリに書けなかったため）。**スクラッチパッドは再起動や掃除で
  消えるし、次のエージェントのセッションからは別の場所になる**ので、中身を下のフォルダへ写した。
  スクラッチパッドにだけあって写していないもの: 組み立てた `sgcc`（`build_sgcc.sh` で作り直せる）、
  `run.o`（下の手順で作り直せる）、実行の出力 `pout/`・`ct_result.txt`、一行の試し `snip/`。
- `scripts/sgcc_c99_harness/`（未コミット。スクラッチパッドから写した）: `build_sgcc.sh`（`gcc -m32` で
  ホストの sgcc）、`runc.sh x.c`（sgcc → `run.c` とリンク → QEMU mps2-an505、`@@EXIT n`）、
  `ct.sh`（c-testsuite 220 本を実行して比べる）、`pt.sh`（`p/*.c` を `exp/*.txt` と比べる。`LINES=40` で長い差分）。
  **中のパスはスクラッチパッド（`/tmp/claude-1000/s/361098504124/scratchpad/c99`）を指している**ので、
  使う前に置き場の変数を直す。`run.o` は `run.c` を `arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb
  -mfloat-abi=softfp -mfpu=fpv5-sp-d16 -O1 -Isdk/sgx/include` で組み直す。QEMU は `build_tools/qemu`。


## 2026-12-16 全 CPU のソフト浮動小数点・複素数・64 ビット整数（途中まで）

### 作ったもの
- `apps/sgcc/sgcc_soft.c`（新規）: M33 以外の CPU 向けに、`float`/`double`/`long long`/`_Complex` の
  値を「置き場の番地を値として運ぶ」形へ下ろす。代入はバイト写し、演算・比較・キャスト・真偽値は
  `__sgcc_f32_*`/`__sgcc_f64_*`/`__sgcc_ll_*` の呼び出しにする。メモリ型の仮引数は呼び側が番地を 1 語渡し、
  呼ばれ側の先頭で局所へ複写する。メモリ型の戻り値は隠しの先頭引数（sret）で受け取り、呼び出しごとに
  局所を 1 つ作る。`__sgcc_std_*` の math.h / printf の呼び出しも、利用者が同じ名前を定義していないときだけ
  付け替える。x86 の整数・文字列だけの `printf` は従来の小さい実行時を使い続ける。
- `apps/sgcc/sgcc_soft_core.c`（新規）: 32 ビット演算だけの `__sgcc_ll_*` と、`unsigned long long` で書いた
  IEEE 754 binary32/binary64 の加減乗除・比較・整数変換・sqrt。`u64` の計算は変換器が `__sgcc_ll_*` に下ろす。
  ホスト gcc で 200 万件（加減乗除・sqrt・特殊値・変換）を照合し不一致 0。
- `apps/sgcc/sgcc_soft_lib.c`（新規）: `math.h` の関数（sqrt・三角・逆三角・exp/log/pow・hypot・cbrt・
  floor/ceil/trunc/round/fmod/remainder/ldexp/copysign/fma など）。ホスト gcc と照合した主な誤差は
  sin/cos/tan/asin/acos 1e-16 前後、atan 6e-15、log 1e-15 前後。
- `apps/sgcc/sgcc_soft_stdio.c`（新規）: `printf`/`sprintf`/`snprintf`/`vsnprintf`。整数・長さ修飾子・
  幅・精度・フラグ・`%s/%c/%p/%a/%e/%f/%g` を扱う。double→十進は 32 ビットの大きな整数で正確に変換する
  （`%.17g` の 1/3 や `%.0f` の 9007199254740992 がホストと一致）。
- `scripts/gen_sgcc_soft_rt.py`: 上の C ソースを sgcc に埋め込む `.inc` を作る。
- `sgcc.h`/`sgcc_parse.c`/`sgcc_main.c`: ユニットに `str_id` と隠し局所用の `ret_var` を足し、実行時ソースを
  既存ユニットへ足す `sgcc_parse_add_source`、`sgcc_soft_prepare` の呼び出し。
- 各バックエンド（x86/6502/6502/68000）: メモリ型を集約と同じ「番地を値」にする。呼び出しのメモリ型引数は
  番地 1 語、メモリ型戻り値は隠し sret。可変長引数は非 M33 の約束（メモリ型は番地 1 語、スカラは型の幅）に
  合わせて `va_start`/`va_arg` をそろえた。x86/68000 にも到達性の掃除を入れた。Z80/6502 の
  `__sgcc_ll_*` は固定の `ZP_ARGS`（32〜39、ZP 使用量 40）で引数を渡し、呼び先のプロローグは ZP から写す。
- 既存の試しの期待値更新: x86 の「FPU なしはエラー」を「組める」に、68000/6502/Z80 の float/long long の
  エラー期待をコンパイル成功に、6502 の ZP 使用量 40、Z80 のリンカースクリプトの開始番地 0x012B。

### 確かめたこと
- `test_sgcc_68000.py` 89 OK / 0 NG、`test_sgcc_x86.py` 6 OK / 0 NG、`test_sgcc_6502.py` 88 OK / 0 NG、
  `test_sgcc_z80.py` 38 OK / 0 NG、`test_sgcc_link.py` 56 OK / 0 NG、`test_comrun.py` 41 OK / 0 NG、
  `test_crossbench.py` 61 OK / 0 NG。
- 68000 フラット実行で `p04_float.c`・`p15_complex.c`・`p16_ldouble.c` がホスト gcc と同じ出力。自作の
  G 章相当（0.1+0.2、float の丸め、-0.0、NaN、非正規化、キャスト、`%a/%g/%f/%e/%Lf`、複素数の
  乗除・cabs、`float→double` の可変長引数と関数ポインタ、sin/cos/exp/log/pow/sqrt）も `bad=0`。
- x86 は整数・文字列だけの `printf` の既存の試しは通る。浮動小数点の `printf` を含む試しは実行時が
  大きくなり .COM の 64KB（実質 `X86_COM_LIMIT` 60KB）を越える。

### まだ足りないこと（重要）
- **大きさ**: 6502/Z80 は、double の加算 1 回と int 変換だけでも .COM が 46〜51KB になり、除算・比較・
  `printf`・math を入れると 64KB を越える。x86 も `p04_float` で 75KB、`p15_complex` で 72KB、G 章相当で
  90KB になり .COM に入らない。原因は、`u64` の演算を 1 回ごとにヘルパー呼び出しへ下ろしていることと、
  stdio の大きな整数・書式処理のコードが大きいこと。共通実行時を 32 ビットの組で書き直すか、
  各 CPU 向けに小さな実行時を作る必要がある。したがって「全 CPU で G・H が通る」は未達。
- `malloc/calloc/realloc/free`（89）と `setjmp/longjmp`（90）は未実装のまま。`long double` は
  `double` と同じ（`sizeof(long double)` は 8。`%Lf` は double として受ける）。
- 構造体の値渡し・ビットフィールド・VLA は非 M33 では未実装のまま。【訂正 2026-12-18】ビットフィールドは全ターゲットで動く（`apps/sgcc/sgcc_lower.inc` が前もってシフトとマスクに直す）。
- G 章の正式な項目ファイルと全 CPU の結果表はまだ作っていない（レビュー後の項目をそのまま使う）。
- `apps/sgcc` の Doxygen コメントの一括適用はまだ。

## 2026-12-16 非 M33 実行時の小型化（続き、x86 の .COM 上限内まで）

- `sgcc_soft_core.c` の浮動小数点の仮数を `unsigned long long` から 32 ビット 2 語組
  `(hi, lo)` に書き直し、64 ビット整数ヘルパー `__sgcc_ll_*` を浮動小数点の経路から外した。
  比較の `0.0 < 0.0` が真になっていた誤りも直した。ホスト gcc（`-m32 -mfpmath=sse`）と
  200 万件（加減乗除・sqrt・f32/f64、0 不一致）、340 万件（64 ビット整数・変換、0 不一致）。
- f32 の加減乗除・sqrt・比較は f64 で計算して f32 へ戻す形にした（binary64→binary32 の
  二重丸めは p=53>=2*24+2 より起きない）。200 万件照合で不一致 0。
- `sgcc_soft_stdio.c` は `unsigned long long` を使わない形にして、double→十進の桁生成を
  32 ビット 2 語組にした。内部の添字・幅・精度・指数を `int`（16 ビット CPU では 16 ビット）にし、
  `snprintf`/`vsnprintf` の第 2 引数を `unsigned int`（16 ビット CPU の `size_t` と同じ幅）へ直した。
  16 ビット int で `(unsigned int)(-3)` を長整数へ拡張して `%d` が壊れていたのを `(long)` 拡張に直した。
  `%a` の精度と桁上がり、`%.0d`/`%.0x`、`%#.0o`、`%A` の `0X`、指数が小さい `%g` の正規化も直した。
  ホスト gcc との書式照合（幅・精度・長さ修飾子・浮動小数点・`%a`・`*`）は不一致 0。
- `sgcc_soft_lib.c` のビット操作（`fabs`/`copysign`/`ldexp`/`trunc`/`log`）も 32 ビット組にした。
- 1 語の定数シフト `1u << k` は 16 ビット int の CPU で k>=16 が壊れるため `1UL << k` に直した
  （stdio の小数桁、lib の trunc）。
- 大きさ（x86 は `.COM` の上限 61440 バイト未満に収まった）:
  - x86 `--fpu=none`: p16_ldouble 51954 B、p04_float 59994 B、p15_complex 61238 B。
  - 実行で確認: p16_ldouble・p15_complex は comrun ホストでホスト gcc と完全一致。
    p04_float はホスト gcc（int 32 ビット）と比べると `(unsigned)3e9` と `FLT_EVAL_METHOD` だけが違う
    （x86 は int 16 ビット、ソフト浮動小数点で FLT_EVAL_METHOD=0）。それ以外の行は一致。
  - 68000 平坦: f1 8462 B、p16_ldouble 48256 B、p04_float 55472 B、p15_complex 58137 B。
  - 8 ビット CPU はまだ大きい: f1（double 加算+int 変換）Z80 41758 B、6502 45946 B。
    Z80 の p16/p04/p15 は 180〜220 KB で 64 KB に入らない。C をそのまま 8 ビット CPU で
    組むと関数呼び出し・局所アクセスが重いため、次は Z80/6502 向けに小さな実装（VIII の
    局所アクセス短縮か、専用アセンブリ/バイトコード）が必要。
- 既存試験: test_sgcc 155 OK、test_sgcc_x86 6 OK、test_sgcc_68000 89 OK、test_sgcc_6502 88 OK、
  test_sgcc_z80 38 OK、test_sgcc_link 56 OK、test_comrun 41 OK、test_crossbench 61 OK、test_make 10 OK。

## 2026-12-16 Z80 のネイティブ展開と全ターゲットのインラインアセンブラ

- **Z80 実行時の扱い**: `sgcc_soft_vm.c`（`sgcc_vm_ops.h`）は Z80 の soft runtime 関数
  （浮動小数点・複素数・64 ビット整数・stdio など）をコンパイル時にスタック型バイトコードへ
  下ろす。Z80 バックエンドは `target_z80_vm.inc` でそれを Z80 のネイティブ命令へ展開する。
  実行時解釈器は使わない（旧 `sgcc_soft_vm_run.c` / `sgcc_soft_vm.inc` は削除し、
  `scripts/gen_sgcc_soft_rt.py` の生成追加も戻した）。評価スタックは `IX` と BSS の
  `__sgcc_vm_stack`、VM の関数フレームは `__sgcc_vm_bss` の固定領域。
  6502 はこのコンパイル時バイトコード経路をまだ使っておらず、soft runtime を通常の C として
  6502 コードへコンパイルしている（サイズは大きい）。x86/68000 も soft runtime を C として
  そのままネイティブ生成し、M33 は soft runtime 変換を行わない。
- **インラインアセンブラ**（`asm("...")` / `__asm__("...")`、`volatile`/`__volatile__` 可、
  文字列リテラルの連結可）: パーサ（`sgcc_parse.c`）が `ND_ASM` 文と文字列を作り、各
  バックエンドが `sgcc_inline_<cpu>.inc` を include して現在のコードバッファへ組み込む。
  拡張オペランド付き（`: ...`）は現状明示エラー。
  - **6502/65C02** (`sgcc_inline_6502.inc`): sgas の 6502/65C02 命令表と同じ記法
    （ラベル、`.byte/.word/.ascii/.fill/.align/.equ`、`;` は後ろが命令らしいときだけ区切り、
    それ以外はコメント）。`--cpu=6502` では 65C02 命令（`stz` など）をエラーにする。
    ラベル走査の終端読み過ぎ（ASan で検出）を直した。
  - **Z80** (`sgcc_inline_z80.inc`): sgas `z80asm.c` の式・オペランド・命令・ディレクティブを
    取り込み、ローカルラベルは `.__sgcc_iaz_<id>_<name>`、外部シンボルは target_z80 の
    `FIX_ABS16` / `FIX_ABS_LO` / `FIX_BR8` へ回す。
  - **x86 (8086/186/286)** (`sgcc_inline_x86.inc`): 8086 の基本命令（MOV/ALU/TEST/INC/DEC/
    NOT/NEG/MUL/DIV/PUSH/POP/LEA/XCHG/JMP/CALL/Jcc/LOOP/IN/OUT/シフト/文字列/INT/分岐）、
    ディレクティブ、ローカルラベル。外部シンボルは `X86_FIX_ABS16` / `X86_FIX_REL16`。
    `--cpu=186/286` 限定の即値シフトなどは 8086 でエラーにする。
  - **68000** (`sgcc_inline_68000.inc`): sgas `m68kasm.c` のエンコーダ・ディレクティブ、
    ローカルラベル、外部シンボル（幅 4 は `M68K_FIX_ABS32`、相対分岐は `M68K_FIX_PCREL16`）。
    ローカル分岐はブロック内で直接パッチ。平坦・Human68k・CP/M-68K では絶対参照も動く。
    OS-9 PIC では相対分岐・ローカルラベルは動くが、絶対シンボル参照は明示エラー。
    数値ローカルラベル `1f`/`1b` は未対応（名前付きラベルのみ）。
  - **M33 (Thumb-2)** (`sgcc_inline_m33.inc`): sgas の Thumb-2 エンコーダ相当（MOV/MOVW/MOVT/
    ALU/CMP/シフト/MUL・除算/拡張/REV/RBIT/CLZ/LDR・STR の即値・レジスタ・事前/事後
    ライトバック/PUSH・POP/LDM・STM/ADR/B・BL・Bcc/CBZ・CBNZ の B.W 展開）、FPv5-SP FPU
    （VMOV/VADD/VSUB/VMUL/VDIV/VNEG/VABS/VSQRT/VCMP/VMRS/VMSR）、コプロセッサ命令
    （CDP/MRC/MCR/MRRC/MCRR）、MRS/MSR/CPSID/CPSIE/SVC/BKPT/UDF/WFI/WFE/SEV/SEVL/YIELD/
    DSB/DMB/ISB/CLREX/NOP、`.byte/.hword/.word/.quad/.ascii/.asciz/.space/.fill/.align/
    .p2align/.balign/.equ/.set`。ローカルラベル（名前付き・数値 `1:`/`1f`/`1b`）はブロック内、
    外部シンボルは target_m33 の fixup に `branch` 種別（BL/B.W/Bcc.W）と像内旧アドレス
    絶対値（OS9 相当のリンク時写像用）を足して扱う。`ldr rN, =sym` はその場に
    アラインメント＋`LDR.W [pc,#4]`＋`B.W`＋`.word` を置く。`.align` は sgas と同じ累乗指数、
    `.balign` はバイト数。
- **確かめたこと**（ホスト、2026-12-16。各スクリプトは ASan+UBSan 付き sgcc で実行）:
  - `scripts/test_sgcc.py`: **200 OK / 0 NG**（M33 インライン asm の逆アセンブル確認・
    エラー検査を追加）
  - `scripts/test_sgcc_6502.py`: **125 OK / 0 NG**（6502 実行・65C02 STZ・エラー検査を追加）
  - `scripts/test_sgcc_z80.py`: **47 OK / 0 NG**（Z80 実行・エラー検査を追加）
  - `scripts/test_sgcc_68000.py`: **105 OK / 0 NG**（平坦実行、Human68k/CP/M-68K 実行、
    OS-9 相対分岐、エラー検査を追加）
  - `scripts/test_sgcc_x86.py`: **12 OK / 0 NG**（pcemu/FreeDOS で `X86IA_66_4` を確認、
    186 限定シフトの拒否を追加）
  - `scripts/test_sgcc_link.py`: **56 OK / 0 NG**、`scripts/test_comrun.py`: **41 OK / 0 NG**
- **未確認・残り**:
  - 実機 RP2350B での Z80 ネイティブ展開・各 CPU のインライン asm の確認は未実施。
  - 拡張オペランド付きインライン asm（`: "=r"(x)` など）は未対応のまま明示エラー。
  - 6502 のコンパイル時バイトコード IR → ネイティブ展開はまだ。
  - ELF オブジェクト出力・複数オブジェクトのリンク・個別/全体逆アセンブリ・マップファイルは未着手。

## 2026-12-16 6502 のネイティブ展開

- **6502/65C02 実行時の扱い**: `sgcc_soft_vm.c` が Z80 と同じく soft runtime 関数をコンパイル時
  バイトコード IR（`sgcc_vm_ops.h`）に下ろし、`target_6502_vm.inc`（`target_6502.c` から include）が
  各 VM 命令を 6502 のネイティブ命令列へ展開する。実行時解釈器は置かず、複雑な処理は `JSR` で
  共有ヘルパーを呼ぶ。ゼロページの使用量は 40 バイト（VM 評価スタックポインタ `ZP_VSP` に
  26..27 を使い、`ZP_ARGS` 32..39 は従来のまま）。
- **VM の値とスタック**: 値は 4 バイト（リトルエンディアン）で、ゼロページ 26..27 が指す BSS の
  `__sgcc_vm_stack`（512 B、上向き）に積む。関数フレームは BSS の `__sgcc_vm_bss` に固定
  オフセットで置き、`ZP_FP` が指す（関数入口でハードウェアスタックへ退避し、終了時に戻す）。
  間接ジャンプ用に `__sgcc_vm_jmpvec`（2 B）を BSS に置く。
- **通常の C からの呼び出し**: VM 関数の入口は A/X に説明代置き（本体番地 2 B、引数の数、
  各引数の大きさ）を入れて `__sgcc_vm_enter` へ `JMP` する。`__sgcc_vm_enter` は呼び出し元の
  ソフトウェアスタック上の引数を 4 バイト値に変換して VM 評価スタックへ積み、本体へ間接
  ジャンプする。終了は `__sgcc_vm_top_to_res` と `DROP` で戻り値を `ZP_RES` に写して `RTS`。
  `__sgcc_vm_enter` が戻り先番地を 1 バイトずらして積んでいた（`RTS` が +1 する）のを
  `ラベル - 1` を積むよう直した。VM 展開される `__sgcc_ll_*` は固定の `ZP_ARGS` ではなく
  通常のソフトウェアスタックで引数を渡すようにした。
- **命令展開**: 定数・`DUP`/`DROP`・メモリ/ローカル load/store・32 ビット加減乗除/論理/
  シフト/比較・`JMP`/`JZ`/`JNZ`・`CALL`（`__sgcc_vmfn_<関数名>` への直接 `JSR`）・`RET`
  （末尾の後始末へ `JMP`）・`GADDR`（再配置つき即値番地）・`VASTART`/`MEMCOPY`/`PUTCHAR`
  を直接コード化する。条件分岐は `__sgcc_vm_pop_test` を呼んで `BEQ`/`BNE`。
- **大きさの工夫**: ソフトウェアスタック調整・2/4 バイト積み・FP 相対番地・ポインタ
  load/store を小さな共有ヘルパー `__t6502_*` にまとめ、`STORE*`/`LSTORE*` + `DROP` の
  融合ヘルパーと、後続が `DROP`・保存・0 判定なら `ZEXT16`/`SEXT16` を省く展開を入れた。
- **確かめたこと**（2026-12-16、ASan+UBSan 付き sgcc）:
  - `scripts/test_sgcc_6502.py`: **161 OK / 0 NG**（double 四則・`long long` の
    シフト/加算/除法/剰余/ビット演算と `printf`、65C02 の複素数（乗除・`cabs`・比較）の
    実行、`.COM` の TPA 上限内を追加）。
  - `scripts/test_sgcc_link.py`: **56 OK / 0 NG**、`scripts/test_comrun.py`: **41 OK / 0 NG**。
  - ホスト実行の `.COM` の大きさ: `p16_ldouble` 48,405 B、`p04_float` 55,634 B、
    `p15_complex` 63,020 B（CP/M-65 の TPA 上限 0xFD00=64,768 B 内）。`p16_ldouble` と
    `p15_complex` はホスト gcc の期待出力と完全一致、`p04_float` は 2 行だけ差がある
    （`(unsigned)3000000000.0 == 3000000000u` が 16 ビット `unsigned` のため 0、
    `FLT_EVAL_METHOD` がソフト浮動小数点で 0 に対して期待値は x87 の 2）。
  - `cppcheck --enable=warning`（`target_6502.c`）: 0 件。
- **未確認・残り**:
  - 実機 RP2350B での 6502 ネイティブ展開のコンパイル・実行は未実施。
  - `printf` の浮動小数点・ファイル I/O・構造体の値渡しと戻り値・`argc`/`argv` など、
    6502 の従来の制約は残っている。
  - ELF オブジェクト出力・複数オブジェクトのリンク・個別/全体逆アセンブリ・マップファイルは
    未着手。

## 2026-12-16 6502 の ELF オブジェクト・複数オブジェクトリンク・逆アセンブリ・マップ

- **1 ファイル→1 ELF オブジェクト**: `sgcc --target=6502 -c a.c -o a.o`（`-o` 省略時は
  `a.c` から `a.o`）で ELF32 リトルエンディアン ET_REL を出力する。`e_machine` は仮の
  `0x6502`、`e_flags` の下位 1 ビットが 65C02 かどうか（6502=0、65C02=1）。
  セクションは `.text.startup`（`main` があるファイルだけ）、`.text`、`.rodata`、`.data`、
  `.bss` と、各入力セクションの `.rela.<sec>`、`.symtab`/`.strtab`/`.shstrtab`。
  システムの `<elf.h>` には頼らず、`apps/sgcc/sgcc_link.c` に ELF32 の書き出し・読み込みを
  自前で実装した。再配置は `REL` ではなく `RELA` で、6502 用の自前型
  `R_6502_ABS16`(1)・`R_6502_ABS_LO`(2)・`R_6502_ABS_HI`(3)・`R_6502_BR8`(4)・
  `R_6502_ZP`(5) を持つ。`ZP` は値を持たず ZP 再配置表に位置を入れるだけの印。
  ラベル・`.L*`・実行時ヘルパーは LOCAL、ユーザーのグローバル関数・変数は GLOBAL、
  6502 の内蔵ランタイム関数（`putchar`/`puts`/`putint`/`str*`/`mem*`/`gfx_*` など）は WEAK。
- **実行時はリンク時に 1 回だけ**: `-c` では `sgcc_soft_prepare` が呼び名の付け替えと
  引数・戻り値・演算の変換だけを行い、実行時ソース（base / math / stdio）をオブジェクトに
  取り込まない。リンク時に未定義シンボルを走査し、必要な実行時だけを `sgcc_soft_build_runtime`
  で 1 つの ELF オブジェクトにまとめる。実行時オブジェクトは未定義シンボルから到達する関数だけを
  残す（`sgcc_unit_t.reach_roots`）。オブジェクト内の `__sgcc_ll_*` 呼び出しは通常のソフトウェア
  スタックで渡す（リンク時の実行時は 6502 の VM 展開済み関数で通常の C 呼び出しを受ける）。
  あわせて `sgcc_soft_prepare` は浮動小数点などの型がなくても `printf` 等の呼び出しがあれば
  実行時を足すようにし、6502 の整数だけの 1 ファイル `printf` も動くようになった。
- **複数オブジェクトのリンク**: `sgcc a.o b.o ... -o prog.com`（`-o` 省略時は `a.com`）で
  複数の ELF オブジェクトを CP/M-65 再配置可能 `.COM` にリンクする。ソース混在
  （`sgcc a.c b.c -o prog.com`）や単一 `.c` の `-Map` も同じ経路で、C はメモリ内で
  オブジェクトにしてからリンクする。
  - 配置は `.text.startup`（先頭 7 バイトのヘッダの直後）→ 実行可能セクション → 読取専用
    データ → 書込みデータ → `.bss` の順。`.text.startup` はちょうど 1 本（`main` のある
    オブジェクトだけが出す）必要。
  - シンボルは強定義の重複・未定義をエラーにし、弱定義は最初の 1 つ（強定義があればそれ）を採る。
    ローカルシンボルは各オブジェクト内で解決する。
  - 再配置を適用してヘッダ（ZP 使用量 40、TPA ページ数、再配置表位置、`4C 00 00`）と
    2 本の 4 ビット再配置表（ZP 用・絶対番地上位バイト用、位置 3 を必ず含む）を付け、
    従来と同じ上限（0xFF00 バイト・255 ページ）を検査する。
- **個別・全体の逆アセンブリ**:
  - `sgcc -d a.o`（`--disasm`/`--disassemble`）: ELF オブジェクトの実行可能セクションを
    ラベルと再配置シンボル（`; ABS16 main` など）付きで逆アセンブル。
  - `sgcc -d prog.com`: リンク済み `.COM` のヘッダ（ZP 使用量・ページ数）と再配置表位置までの
    像を逆アセンブル。`-o file` を付けるとファイルへ書く。
  - リンク時に `--disasm-out file` を付けると、オブジェクトのシンボルを使って関数ラベル付きの
    全体逆アセンブリを書く。
  - 命令表・記法は `src/filer/fdisasm.c` の 6502/65C02 表と同じ（未定義命令は `.byte $XX`）。
- **マップファイル**: `-Map file`（`-Mapfile`、`--map=file`、`--map file`）。
  出力の画像サイズ・ファイルサイズ・入口（0x0007）、配置セクション（番地・大きさ・
  オブジェクト:セクション・load/bss）、シンボル（番地・T/D/R/B・global/local・名前）を書く。
- **確かめたこと（2026-12-17、ASan+UBSan 付き sgcc）**:
  - `scripts/test_sgcc_6502.py`: **255 OK / 0 NG**（ELF ヘッダ・複数オブジェクトリンク・
    65C02 オブジェクト・printf/長整数の実行時リンク・個別/全体逆アセンブリ・マップ・
    未定義/重複/`main` なしのエラー・単一ファイルの整数 `printf` を追加）。
  - `scripts/test_sgcc_link.py`: **56 OK / 0 NG**。
  - `cppcheck --enable=warning`（`sgcc_link.c`・`sgcc_main.c`・`target_6502.c`）: 0 件。
  - 手動確認: `readelf -h -S -s -r` が ELF32 ET_REL として読めること、`objs` のリンク、
    同じヘルパー名の static 関数の同居、long long・printf の実行時 1 本化（`.COM` 49KB 前後）。
- **未確認・残り**:
  - 実機 RP2350B での `-c`・ELF リンク・逆アセンブリ・マップ出力は未実施。
  - `-c` と ELF オブジェクトリンクは 6502/65C02 のみ。ほかのターゲット（M33/x86/Z80/68000）の
    `-c` は未対応の明示エラー。
  - オブジェクトリンクでは `-T` リンカースクリプトは未使用（従来の単一ソースの `-T` はそのまま）。
  - オブジェクト内の実行時ヘルパー（小さな `__t6502_*` とスタブ）はオブジェクトごとに
    重複して残る（実用上は小さく、リンクで `.COM` に収まる範囲）。

## 2026-12-17 6502 以外の ELF オブジェクト出力（-c）

- **全ターゲットで `-c`**: `sgcc --target=<target> -c file.c -o file.o`（`-o` 省略時は
  `file.o`）が、6502/65C02 以外の全ターゲットでも ELF32 ET_REL を書くようになった。
  対象は `m33-sgx`、`x86`、`z80`、`68000`（`68000`/`68000-human`/`68000-cpm`/`68000-os9` の
  4 形式）、`6502`/`65C02`。`-c` はソース 1 本だけを受け付け、`main` の無いライブラリ用の
  オブジェクトも作れる。
- **ELF 書き出し**: `sgcc_link.c` の ELF32 writer にビッグエンディアン（ELFDATA2MSB）を足し、
  `sgcc_elf_module_new(machine, flags, big_endian, diag)` に拡張した。68000 系だけ MSB。
  再配置は RELA（`r_info` のシンボル番号・型、明示 addend）。読み込み側
  （`sgcc_elf_parse_memory`）はまだリトルエンディアンだけ（6502 リンク用）。
- **ターゲット別の ELF の約束**:
  - `m33-sgx`: `e_machine=EM_ARM(40)`、`e_flags=0x05000000`（EABI5）、LSB。Thumb 関数の
    `STT_FUNC` シンボル値は最下位ビットを 1 にする（ARM ELF の約束）。再配置は
    `R_ARM_ABS32`(2)、`R_ARM_THM_CALL`(10)、`R_ARM_THM_JUMP24`(30)、`R_ARM_THM_JUMP19`(51)。
    ローカルリテラルは `.Larmloc_<番号>`。`main` を定義するオブジェクトだけが起動コード
    （`_sgcc_start`、GLOBAL FUNC、値は奇数）と `.text` 先頭を持ち、残りのオブジェクトは
    起動コードを省く。実行時（`puts`/`putchar`/`malloc` など）と
    `stdin`/`stdout`/`stderr`/`errno`/`__sgx_api_var`/`__sgcc_dtab_var` は各オブジェクトに
    入り、すべて LOCAL シンボルなので複数オブジェクトで重複しない。外部関数呼び出しは
    UND の `R_ARM_THM_CALL`。ローカルラベルを指すリテラルは `.Larmloc_<番号>` の
    `R_ARM_ABS32`。
  - `x86`: `e_machine=EM_386(3)`、`e_flags = cpu | (fpu << 8)`（cpu 0=8086/1=186/2=286、
    fpu 0=none/1=8087/2=287）、LSB。再配置は `R_386_16`(20)、`R_386_PC16`(21)。
    `E8`/`E9 rel16` は再配置位置をオペコードの次の 2 バイト欄（命令 + 1）にし、PC が
    命令 + 3 なので addend を `-2` にした（ELF の `S + A - P` に合わせる）。起動コードは
    入れない。実行時（`putchar`〜`gfx_*`、`udiv32` など）と
    `stdin`/`stdout`/`stderr`/`errno` は各オブジェクトに LOCAL で入る。
    `int *p = &g;` のようなデータ初期化は `.data` の `R_386_16`。
  - `z80`: `e_machine=EM_Z80(220)`、`e_flags=0`、LSB。2 バイト絶対は `R_Z80_16`(2)、
    1 バイト下位は `R_Z80_8`(1)、上位バイトと相対 8 ビット分岐は sgcc 独自の
    `0x80`/`0x81`。固定の CP/M-80 先頭（0x0100 の JP と作業場）はオブジェクトに入れない。
    起動コードとスタックは `main` があるオブジェクトだけ。`__bdos` は絶対値 5 として残す。
    `-c` では soft runtime（base/math/stdio）をオブジェクトに入れず、浮動小数点・
    `long long` の呼び出しは未定義シンボルのまま（6502 と同じくリンク時に入れる想定。
    ただし Z80 のオブジェクトリンクは未実装）。
  - `68000` 系（4 形式）: `e_machine=EM_68K(4)`、`e_flags=0`、MSB。再配置は
    `R_68K_32`(1) と `R_68K_PC16`(5)（オブジェクトはフラットと同じ絶対 32 ビット再配置）。
    起動コードは入れず、`__bss_start`/`__bss_end` のような未リンクの絶対値はシンボルに
    入れない（参照があれば UND として残りリンカが解決する）。実行時の `__m68k_*` は LOCAL、
    組み込み名（`putchar` など）は WEAK。
  - `6502`/`65C02` は従来どおり（前の節）。
- **リンク・逆アセンブリとの関係**: オブジェクトのリンク（ELF 複数入力、`-Map`、
  `--disasm-out`）と逆アセンブリ（`-d`）はまだ 6502/65C02 のみ。他ターゲットで `-c` 以外の
  オブジェクト経路へ入ったときは「ELF object linking is only supported for 6502/65C02 yet」
  などと明示エラーにする。
- **確かめたこと（2026-12-17、ASan+UBSan 付き sgcc）**:
  - `scripts/test_sgcc.py`: **217 OK / 0 NG**（M33 `-c` の ELF ヘッダ・セクション・Thumb
    シンボル・再配置・ライブラリオブジェクト・外部呼び出し・既定出力名）。
  - `scripts/test_sgcc_z80.py`: **62 OK / 0 NG**、`scripts/test_sgcc_68000.py`:
    **148 OK / 0 NG**、`scripts/test_sgcc_x86.py`: **27 OK / 0 NG**、
    `scripts/test_sgcc_6502.py`: **255 OK / 0 NG**、`scripts/test_sgcc_link.py`:
    **56 OK / 0 NG**（各ターゲットの `-c` の ELF ヘッダ・セクション・シンボル・再配置・
    ライブラリオブジェクト・既定出力名を追加）。
  - `ninja -C build sgcc` 成功（`sgcc.sgx` **609,488 B**、再配置 **5,902**）。
  - `readelf -h -S -s -r` で各ターゲットのオブジェクトが ELF32 ET_REL として読めること、
    68000 は ELF32 ビッグエンディアン、x86 の PC16 が `E8` の直後で addend -2 であること、
    M33 の関数シンボルが奇数であることを確認。
- **未確認・残り**:
  - 実機 RP2350B での新ターゲット `-c` の実行（ホストのみ）。
  - 6502/65C02 以外の ELF オブジェクトのリンク・リンカースクリプト適用・`-d` 逆アセンブリ・
    `-Map` 出力（今回の `-c` はオブジェクトを書くところまで）。
  - 68000 オブジェクトを `sgcc_link.c` で読む経路（読み込みはリトルエンディアンのみ）。
  - x86/Z80/68000 系の `-c` で浮動小数点・`long long` を使うと soft runtime の未定義シンボルが残る
    （リンカ未対応のため解決できない）。

## 2026-12-17 実機 RP2350B での `-c` 確認と ELF の整列隙間の修正

- **実機確認**: 新 `sgcc.sgx`（像 **609,520 B**・再配置 **5,902**、ファイル 633,128 B、
  SHA-256 `0181ef197e3bb3305235d51a5cf5c3f67eab0fb2748288688134df1b77b4013f`）を
  `A:/sgcctest_new/` へ ZMODEM で送り、実機のシェル（F6）から `-c` を実行した。
  `objtest.c`（関数・グローバル・static・文字列・データ初期化の再配置・未定義の外部関数）と
  `lib.c`（`main` なし）を、`6502`・`z80`・`68000`・`68000-human`・`68000-cpm`・
  `68000-os9`・`m33-sgx`・`x86` の 8 ターゲットと `m33-sgx` のライブラリオブジェクトの
  計 9 回コンパイルし、すべて `ended (code 0)` だった。出来上がったオブジェクトを
  ZMODEM で取り出し、ホストの **`gcc -m32`** で組んだ sgcc が同じソースから作ったものと
  バイト単位で比較し、**9 / 9 完全一致**した（6502 = `1dbfe1ae…`、68000 4 形式 =
  `15aef9e2…`、M33 = `a07592c5…`、M33 ライブラリ = `67415d9f…`、x86 = `078e4e38…`、
  Z80 = `018a0f29…`）。64 ビットのホスト sgcc は `offsetof(sgx_api_t, …)` が ARM と
  違うので比較には使わず、32 ビットのホスト sgcc を使った。
- **実機比較で見つけた不具合**: 最初は各オブジェクトの `.data` の整列の隙間 1 バイト
  （と x86 の `.text` の整列の隙間 1 バイト）がホストと実機で違った。未初期化のヒープの
  バイトが `sgcc_link.c` の `sgcc_elf_module_reserve` の整列隙間からそのまま
  オブジェクトへ出ていた（ホスト 32 ビットでは `0x56`〜`0x58`、実機では `0x11` などの
  値）。`sgcc_elf_module_reserve` で隙間を `memset(..., 0, ...)` して 0 埋めするよう直し、
  再ビルドした sgcc で実機の 9 個とホスト 32 ビットの 9 個が完全一致した。合わせて
  `scripts/test_sgcc_z80.py` に `.data` の整列隙間が 0 である検査を追加した。
- **後片付け**: `A:/sgcctest_new/` のファイル 21 個とフォルダを遠隔コマンド（`DEL`）で
  削除し、ファイラーを `A:/` ルート（64 項目・view=0・list=1）へ戻した。
  `S:/bin/sgcc.sgx` は書き換えていない。
- **確かめたこと（ホスト再実行）**: `scripts/test_sgcc.py` **217 OK / 0 NG**、
  `scripts/test_sgcc_z80.py` **63 OK / 0 NG**、`scripts/test_sgcc_68000.py` **148 OK / 0 NG**、
  `scripts/test_sgcc_x86.py` **27 OK / 0 NG**、`scripts/test_sgcc_6502.py` **255 OK / 0 NG**、
  `scripts/test_sgcc_link.py` **56 OK / 0 NG**（整列隙間の修正と Z80 の検査追加後）。
  `ninja -C build sgcc` 成功（像 609,520 B・再配置 5,902）。
- **未確認・残り**:
  - `S:/bin/sgcc.sgx` は旧版のまま（実機で使うには差し替えが必要）。
  - 6502/65C02 以外のオブジェクトリンク・`-Map`・`--disasm-out`・`-d`、68000 の
    ビッグエンディアン ELF 読み込み、soft runtime を必要とするリロケータブルな
    オブジェクトのリンクは未実装（前の節の残りと同じ）。

## 2026-12-17 6502 以外のオブジェクトリンク・`-T`・`-Map`・`-d`・`--disasm-out`

2026-12-17、6502/65C02 以外の全ターゲット（`m33-sgx`・`x86`・`z80`・`68000` 4 形式）で
ELF オブジェクトのリンク（複数 `.o`、`.c`+`.o` の混在）、`-T`、`-Map`、`-d`、
`--disasm-out` を使えるようにした。設計は `docs/notes/sgcc_link.md` の 2026-12-17 の節。

- **ELF 読み込みと形式**: `sgcc_elf_parse_memory` が `EI_DATA` を見てビッグエンディアン
  （`ELFDATA2MSB`）も読むようにし、68000 オブジェクトを `sgcc_link.c` で読めるようにした。
  68000 の `e_flags` 下位 2 ビットは形式（0=フラット、1=Human68k、2=CP/M-68K、3=OS-9）。
  モトローラ A6 相対 `d16` 再配置は sgcc 独自の `0x80`（`R_68K_A6D16`。既存の
  `R_68K_32`=1、`R_68K_PC16`=5 と分ける）。
- **オブジェクト出力の調整**:
  - M33: 実行時と組み込み BSS のシンボルを WEAK にし、複数オブジェクトの参照を
    1 実体へ解決できるようにした（`main` のあるオブジェクトだけ `_sgcc_start`）。
  - x86: `main` のあるオブジェクトに `.text.startup`（BSS クリア即値
    `__x86_bss_start`/`__x86_bss_words` と `main` 呼び出しの再配置を含む）を追加。
  - 68000: オブジェクトでも `--target` の形式に応じたコードを生成し（OS-9 は位置独立で
    A6 相対再配置、データは `.data`/`.bss`）、`main` のあるオブジェクトに
    `.text.startup`（`__start` を含む）を追加。形式を `e_flags` 下位 2 ビットに記録。
- **共通リンカー**: `sgcc_link.c` に複数オブジェクト用の共通エンジン（セクション収集・
  `sgcc_link_layout`/既定配置・ローカル/グローバル/WEAK 解決・重複/未定義/`main` なしの
  エラー・`-Map`・`--disasm-out`）と、ターゲット別の出力（Z80 `.COM`、x86 `.COM`、
  M33 `.sgx`、68000 フラット `.bin`／Human68k `.X`／CP/M-68K `.68K`／OS-9 モジュール）を
  実装した。`-T` はフラット形式（M33・x86・Z80・68000 フラット）で使え、非フラット
  68000 では明示エラーにする。`.o` の machine/flags が入力間で違えばエラー。
- **逆アセンブリ**: `src/filer/fdisasm.c` を sgcc に組み込み、`-d` で全 CPU の `.o` と
  リンク済みの各形式を逆アセンブルし、`--disasm-out` でリンク時の全体逆アセンブリを
  出力する（6502 の既存経路はそのまま）。`apps/CMakeLists.txt` と試験スクリプトの
  `SGCC_SRCS`／`-Isrc` に `fdisasm.c` を追加した。
- **soft runtime**: 未定義の `__sgcc_*`・`__sgcc_std_*` があれば、リンク時にターゲットの
  soft runtime オブジェクトを作ってリンクへ加える（x86 の浮動小数点、Z80 の浮動小数点・
  `long long` などがリンクできる）。
- **確かめたこと（2026-12-17、ASan+UBSan 付きホスト sgcc）**:
  - `scripts/test_sgcc.py`: **235 OK / 0 NG**（M33 の複数オブジェクトリンク・混在・
    `-T`・`-Map`・`--disasm-out`・`-d`・重複／未定義／`main` なし、WEAK の確認）。
  - `scripts/test_sgcc_z80.py`: **90 OK / 0 NG**（Z80 リンク実行・`-T`・`-Map`・
    `--disasm-out`・`-d`・混在・エラー）。
  - `scripts/test_sgcc_68000.py`: **206 OK / 0 NG**（4 形式のリンク実行・フラット `-T`・
    非フラットの `-T` 拒否・混在・エラー・形式違い拒否・Map／逆アセンブリ・形式フラグ）。
  - `scripts/test_sgcc_x86.py`: **48 OK / 0 NG**（pcemu/FreeDOS でのリンク済み `.COM`
    実行・`-T`・`-Map`・`--disasm-out`・`-d`・混在・エラー）。
  - `scripts/test_sgcc_6502.py`: **255 OK / 0 NG**、`scripts/test_sgcc_link.py`:
    **56 OK / 0 NG**（回帰）。
  - `ninja -C build sgcc` 成功（`sgcc.sgx` **671,272 B**、再配置 **7,786**）。
  - 手動確認: Z80 のリンク実行（`run_cpm80`）と Z80 の soft runtime を使うオブジェクト
    リンク、x86 の 286/287 オブジェクトリンク（`-T` 含む、pcemu 試験で実行）、
    68000 の OS-9 データ内ポインタ再配置、M33 の SGX 再配置表を確認。
- **未確認・残り**:
  - 実機 RP2350B での新リンク機能（新 `sgcc.sgx` の転送・実機でのリンク生成・実行）は
    未確認。`S:/bin/sgcc.sgx` は旧版のまま。
  - 実機のファイル操作・後片付け（`A:/` に置く場合）は未実施。
  - 静的アーカイブ（`.a`）入力、GNU ld のデータ出力命令・`OVERLAY`・`PHDRS` などは
    未対応のまま。


## 2026-12-17 実機 RP2350B でのオブジェクトリンク・逆アセンブリと共通ベンチマーク

- 新 `sgcc.sgx`（像 **671,272 B**・再配置 **7,786**、ファイル **702,416 B**、SHA-256
  `b18ebb811037298b831a5d5ff95bc2e0226b15327de820281ae9131701be49b5`）を `A:/cbwork/`
  へ送り、実機のシェルから実行して、共通ベンチマーク（`apps/crossbench/crossbench.c` と
  `crossbench_gfx.c`）の全 11 種（テキスト版 7・グラフィック版 4）で、`-c` による
  オブジェクト作成 → オブジェクト単体からのリンク（`--disasm-out` 付き）→ `-d` による
  オブジェクト逆アセンブリの 33 手順を実行し、**すべて終了状態 0** だった。
- 生成物は **`A:/crossbench/` に 44 ファイル**残した（11 種 × `.O` / 実行ファイル /
  `.DIS`（リンク時全体逆アセンブリ）/ `.ODIS`（オブジェクト逆アセンブリ））。
  ファイル名・大きさ・実行結果は `docs/notes/comrun.md` の 2026-12-17 の節に書いた。
- 取り出してホストの同じソースからの生成物と比べ、**実行ファイル 11 本と `.O` 11 本は
  22 / 22 バイト一致**、`.DIS`/`.ODIS` 22 本も実機のパス `A:/crossbench/` の差を除いて
  **22 / 22 一致**した。
- 実機のシェルから `echo | comrun <実行ファイル> > out` で **11 本すべてを実行**し、
  すべて終了状態 0。テキスト版 7 本は出力 **1,962 B** がホストの出力とバイト一致
  （`RESULT PASS`、`count=303 sum=0x00043A3A`、`hash=0x174B4345`、`crc=0xF483035C`）。
  グラフィック版 4 本は `OPEN OK`・`RESULT PASS`、画面チェックサム `AE352705` /
  `1071CC87` 一致。
- 一時フォルダ `A:/cbwork/`（`sgcc.sgx`・ソース・スクリプト・ログ・実行出力）は削除し、
  ファイラーは `A:/` ルート（view=0・list=1・n=65）へ戻した。`S:` には置いていない
  （確認時に `S:/bin/sgcc.sgx` は無かった）。


## 2026-12-17 M33 の `<gfx.h>`（SGX API 直実行）と crossbench の M33・GFXM33

- `apps/sgcc/sgcc_pp.c` の内蔵 `<gfx.h>`: `__arm__ && __thumb2__`（`m33-sgx`）では
  `gfx_open`〜`gfx_checksum` を SGX API（`__sgx_api()` が返す `sgx_api_t`、ABI 5.47）の
  関数ポインタで直接実装するようにした。モード 7（`SGX_MODE_TEXT_BM8 | SGX_MODE_NO_TEXT`）を
  開き、`bm_vram`・`bm_palette`・`rgb`・`bm_flush`・`ms`・`key`・`yield` を使う。関数の位置は
  32 ビットの `sgx_api_t` のオフセット（`ms` 24、`yield` 20、`set_mode` 104、`rgb` 136、
  `bm_vram` 256、`bm_palette` 260、`bm_flush` 984、`key` 328。表は末尾に足すだけなので変わらない）。
  他の CPU 向けは従来どおり comrun のブリッジを呼ぶ宣言のみ。
- `scripts/sgcc_c99_harness/run.c`（QEMU mps2-an505 用ローダー）にモード 7 の偽
  `set_mode` / `bm_vram` / `bm_palette` / `rgb` / `bm_flush` / `key` / `yield` を足し、
  M33 のグラフィック版 crossbench を QEMU でチェックサムまで確認できるようにした。
- `scripts/test_crossbench.py`: ホストの sgcc を 32 ビット（`-m32 -lm`。M33 は `sgx_api_t` の
  オフセットを `offsetof` で埋め込むため）で組み、M33 の `CROSSM33.SGX`（テキスト）と
  `GFXM33.SGX`（グラフィック）を QEMU で実行して x86 と同じ出力・チェックサムを確認
  （**75 OK / 0 NG**）。`scripts/test_all.sh` に含まれる。
- 実機 RP2350B: 新 `sgcc.sgx`（像 675,904 B・再配置 7,786、ファイル 707,048 B・SHA-256
  `0a06794e90149b8b8026fbef084be4a1fa195a6bc2836a94b3ca7d59141737f4`）で
  `A:/crossbench/CROSSM33` と `GFXM33` の `BUILD.CSH` が終了状態 0、`RUN.CSH` が
  `RESULT PASS`（GFXM33 は `sum=0xAE352705`・`0x1071CC87`）を確認した。

## 2026-12-17 標準ヘッダの全関数・マクロ監査

ユーザー指示: `sgcc` の標準ヘッダーについて、すべての関数・マクロの中身が用意されているか精査する。

- 調べ方: `apps/sgcc/sgcc_pp.c` の `lookup_builtin_header()` が返す 24 ヘッダの実体を展開し、
  C99 7.2〜7.25 の必須マクロ・型・関数と突き合わせた。あわせて 2026-12-17 時点のソースから
  32bit ホスト版 `sgcc` を組み、5 ターゲット（`m33-sgx`・`x86`・`6502`・`z80`・`68000`）で
  単独インクルードと主要な未定義参照を確認した。
- 結論: **ヘッダファイルは 24 / 24 存在し、単独でコンパイルも通るが、中身は C99 の全 API には
  ほど遠い**。現状の「24 本すべて内蔵」はヘッダ名の数であって、関数・マクロの網羅ではない。
  以下、必須項目のうちヘッダに名前が無いもの（宣言・マクロ定義の欠落）の数を挙げる。

| ヘッダ | 欠落の目安 | 主な欠落・注意 |
|---|---:|---|
| `assert.h` | 0 | `NDEBUG` 切替の再インクルード不可（インクルードガード）。失敗時に式・ファイル・行の診断を出さず `abort()` だけ |
| `ctype.h` | 0 | 14 関数あり。C ロケール相当の ASCII 判定のみ |
| `errno.h` | 0（マクロ） | `errno` は `extern int`。グローバル定義は M33 と x86 だけで、6502/Z80/68000 では未定義参照になる |
| `fenv.h` | 2 関数 | `fegetexceptflag`・`fesetexceptflag` なし。他は M33 の実 FPSCR を使うが、非 M33 は `__sgcc_get_fpscr` が 0 固定・設定が no-op |
| `float.h` | 15 マクロ | `FLT_*_10_EXP`・`DBL_*_10_EXP`、`LDBL_*` 一式、`FLT_ROUNDS`、`DECIMAL_DIG` なし |
| `limits.h` | 1 マクロ | `MB_LEN_MAX` なし |
| `iso646.h` | 0 | 11 マクロすべてあり |
| `locale.h` | 6 フィールド | C99 で増えた `int_p_cs_precedes` ほか 6 つの `int_*` が `struct lconv` にない。char フィールドに `CHAR_MAX` でなく 127 を使用 |
| `math.h` | 123 項目 | マクロ `FP_*`・`fpclassify`・`isnormal`・比較マクロ・`math_errhandling` など 18、型 `float_t`/`double_t`、関数の `l` 版すべて（57 本）と未宣言の `f` 版を含む 103 関数。`INFINITY`/`NAN` や分類マクロは式で実装、`isnan` などは引数を複数回評価 |
| `setjmp.h` | 宣言は 0 | 実体は M33 のみ。x86/6502/Z80/68000 では `setjmp`/`longjmp` が未定義参照。`setjmp` はマクロではなく関数宣言 |
| `signal.h` | 0 | 名前は揃うが `raise()` は `SIG_DFL` で終了処理をせず何もしない。ハンドラ表が各翻訳単位の `static` 配列でプロセス共有にならない |
| `stdarg.h` | 0 | 5 項目あり。可変長引数そのものの対応はターゲット依存 |
| `stdbool.h` | 0 | 4 マクロすべてあり |
| `stddef.h` | 1 型＋挙動 | `wchar_t` なし。`offsetof` は `&(((type*)0)->member)` で、配列の静的初期化など定数式の場所で `not a constant expression` になる |
| `stdint.h` | 71 項目 | `int_least*`・`int_fast*` 系 16 型、`INTS*_MIN/MAX` などの上限マクロ 55、`INTn_C`/`UINTn_C` 系 10 なし。今ある `INT32_MAX` などは条件付きで一部のみ |
| `stdio.h` | 29 項目 | マクロ `_IOFBF` ほか 8、型 `fpos_t`、関数 20（`tmpfile`・`tmpnam`・`freopen`・`setbuf`/`setvbuf`・`fscanf`/`scanf`/`sscanf` と `v*` 系・`getchar`・`gets`・`ungetc`・`fgetpos`/`fsetpos`・`perror`）なし。`fopen` はヘッダ内 static 実装で 4096 B 固定・モードは 'w' だけ書込。`fprintf` は M33 のみ実装（非 M33 は未定義参照）、`stdin/stdout/stderr` は 6502/Z80/68000 で未定義参照 |
| `stdlib.h` | 24 項目 | `MB_CUR_MAX`、`wchar_t`・`div_t`/`ldiv_t`/`lldiv_t`、`atof`・`atoll`・`strtod`/`strtof`/`strtold`/`strtoll`/`strtoull`、`atexit`/`_Exit`/`system`、`llabs`・`div`/`ldiv`/`lldiv`、`mblen`/`mbtowc`/`wctomb`/`mbstowcs`/`wcstombs` なし。`getenv` は常に NULL、`malloc` 系は非 M33 で 0 を返すスタブ |
| `string.h` | 3 関数 | `strcoll`・`strxfrm`・`strtok` なし。`strerror` は常に `"error"` |
| `tgmath.h` | 79 マクロ | 標準の総称マクロ名（`sqrt` などを上書きする定義）が無く、`tg_fabs`・`tg_sqrt`・`tg_sin`・`tg_cos` の 4 個だけ。複素数・`long double` の型分岐もない |
| `time.h` | 7 項目 | 型 `size_t`、関数 `mktime`・`asctime`・`ctime`・`gmtime`・`localtime`・`strftime` なし。実装は `clock`/`time`/`difftime` のみ。非 M33 は `__sgx_ms` が 0 固定なので `clock`/`time` は常に 0 |
| `wchar.h` | 35 項目 | `WCHAR_MIN`/`WCHAR_MAX`、ワイド入出力 12 本・ワイド数値変換 7 本・ワイド文字列 9 本・`wcsftime`・`mbsinit`/`mbrlen`・`mbsrtowcs`/`wcsrtombs` なし。`btowc`/`wctob` は ASCII のみ、`mbrtowc`/`wcrtomb` は継続バイト検証・状態管理なし。16bit ターゲットでは `wchar_t` が 16bit で 4 バイト UTF-8 を保持できない |
| `wctype.h` | 0（名前） | 名前は揃うが `wctype` が "digit"/"alpha"/"lower"/"upper"/"space" 程度しか認識せず、`iswctype` も 5 種のみ。ASCII 判定のみ |
| `complex.h` | 56 関数 | `creal`/`cimag`/`conj`/`cabs`/`carg` の一部マクロだけ。三角・双曲・指数・対数・累乗・平方根・`cproj` と全 `f`/`l` 版が無い。`conj` は引数を 2 回評価 |
| `inttypes.h` | 138 マクロ＋6 関数＋1 型 | `PRId/i/o/u/x/X` と `SCNd/i/o/u/x` の least/fast/max/ptr 系の大半、`imaxdiv_t`、`imaxabs`/`imaxdiv`/`strtoimax`/`strtoumax`/`wcstoimax`/`wcstoumax` なし。**既存の `PRId32`/`PRIu32`/`PRIx32` は常に `"d"`/`"u"`/`"x"` で、16bit ターゲットでは `int32_t` が `long`、`PRId64` は全ターゲットで `long long` なのに長さ修飾子 `l`/`ll` が無い** |

- ランタイムのクロスターゲット確認（ホスト版 `sgcc` でコンパイル・リンク）:
  - `errno = 0;` は `m33-sgx`・`x86` は成功、`6502`・`z80`・`68000` は `undefined reference to 'errno'`。
  - `stdout` 参照は `m33-sgx`・`x86` は成功、`6502`・`z80`・`68000` は `undefined reference to 'stdout'`。
  - `fprintf(stdout, "x")` は `x86`・`6502`・`z80`・`68000` で未定義参照（M33 は成功）。
  - `setjmp`/`longjmp` は `m33-sgx` は成功、`x86`・`6502`・`z80`・`68000` は未定義参照。
  - `math.h` の宣言済み 34 関数（double）は M33 は DCP 表、非 M33 は soft runtime でリンクできる。`fabsf`/`sqrtf` 以外の `f` 版はマクロで double へ回す。
  - 24 ヘッダそれぞれを単独で `#include` したプログラムは 5 ターゲットすべてでコンパイルできた。
- 直すときの優先度（案）:
  1. `inttypes.h` の長さ修飾子（実害が大きく、printf の出力が壊れる）と `stdint.h` の型・上限マクロ、`stddef.h` の `wchar_t`、`limits.h`/`float.h` のマクロ定数。
  2. `offsetof` の定数式対応、`assert.h` の診断・再インクルード、`locale.h` の `struct lconv` 追加フィールド。
  3. `stdio.h`/`stdlib.h`/`string.h` の宣言・実装の追加（少なくとも `strtok`・`strcoll`/`strxfrm`・`div` 系・`strtod` 系・`tmpfile` 系・`perror` など）。非 M33 の `errno`/`stdin`/`stdout`/`stderr`/`fprintf` は宣言があっても未定義参照になるので、ランタイム側を足すか制限として明記する。
  4. `math.h`/`complex.h`/`tgmath.h`/`wchar.h`/`wctype.h` の残り。ここは実装量が大きい（特に複素関数とワイド入出力）。

## 2026-12-17 C99 標準ヘッダ 24 本の実装完了

- 対象は C99 の標準ヘッダ 24 本。`docs/notes/sgcc_headers_checklist.md` の全項目を `[x]` にし、サマリを全 24 本「完了」にした。
- 今回の追加・修正:
  - `setjmp.h`: 非 M33（`x86`・`6502`・`z80`・`68000`）に `setjmp`・`longjmp` の実体を追加した（`x86_runtime.s` と各ターゲットのランタイム補助）。
  - `tgmath.h`: C99 の総称マクロ 79 本を `_Generic` と補助関数で実装した（`long double` は `double` と同じ扱い）。
  - `stdio.h`: ファイル・標準入出力・書式付き入出力・位置指定・エラー処理の 46 関数を実装した。M33 は `vsnprintf` の実行時関数、非 M33 はヘッダ内 static 実装。`x86` だけは `.COM` のサイズを抑えるため、宣言と実行時組み込み関数を使う `__SGCC_X86__` 分岐にした。
  - `wchar.h`: ワイド文字列・UTF-8 変換・ワイド書式付き入出力・ワイド数値変換・`wcsftime` の 49 関数を実装した。
  - 構造体・共用体の値渡しと戻り値を全ターゲットで扱えるようにした。M33 は呼び出し側の一時領域を隠し戻り先にし、非 M33 は隠し引数を使う。
  - 複素数のキャストと `_Generic` の型適合を修正し、M33 ではヘッダの static 関数がランタイム組み込みより優先されるようにした。
- 試験結果（2026-12-17、ホスト版 `sgcc`）:
  - `python3 scripts/test_sgcc_headers.py --presence --all-targets`: **971 OK / 0 NG**（`m33-sgx`・`x86`・`6502`・`z80`・`68000`）
  - `python3 scripts/test_sgcc_headers.py --behavior`: **28 OK / 0 NG**（M33、QEMU mps2-an505）
  - `python3 scripts/test_sgcc.py`: **235 OK / 0 NG**
  - `python3 scripts/test_sgas.py`: **143 OK / 0 NG**
  - `python3 scripts/test_sgcc_x86.py`: **48 OK / 0 NG**
  - `python3 scripts/test_sgcc_6502.py`: **255 OK / 0 NG**（構造体の値渡しの実行試験を追加）
  - `python3 scripts/test_sgcc_z80.py`: **90 OK / 0 NG**
  - `python3 scripts/test_sgcc_68000.py`: **206 OK / 0 NG**
  - `python3 scripts/test_sgcc_link.py`: **56 OK / 0 NG**（`_sgcc_sig_tbl` 追加に合わせ、M33 の bss_size を 0x5c、x86 の bss クリア語数を 21 に更新。68000 の NOLOAD 試験に `.bss` を追加）
- 手動確認: 非 M33 の `setjmp`/`longjmp` をホストの各 CPU ランナーで実行し、`x86`・`6502`・`z80`・`68000` とも `SJ_OK` を確認した。M33 は `setjmp.basic` が QEMU で成功した。
- 既知の制限:
  - `long double` は `double` と同じ。C99 の `l` 版 API 名は用意した。
  - 非 M33 の `malloc`/`calloc`/`realloc` は 0 を返すスタブ、`free` は何もしないスタブ。M33 は SGX API の `psram_alloc`/`psram_free` で実装し、QEMU ハーネスではホストの `malloc`/`free` に接続している。非 M33 には共通のヒープ API がなく、6502/Z80/x86 は TPA・`.COM` のサイズ制限が厳しいため、今回は制限として残した（固定 `.bss` アリーナなどで実装する余地はある）。
  - 非 M33 のファイル入出力は実行時スタブの制限を受ける（ヘッダ内 `fopen` も `malloc` を使うため、非 M33 では開けない）。M33 の `stdin` は入力が無いと EOF になり、`ungetc` で戻した文字だけ読める。
  - `x86` の `stdio.h` は上記のとおりヘッダ内 static 実装ではなく、宣言と実行時組み込み関数の範囲に限る。
  - 16bit ターゲットの `wchar_t` は 16bit で、4 バイト UTF-8 の符号位置をすべて保持できない。
  - 実機 RP2350B では今回の最終変更を再確認していない（M33 は QEMU、他ターゲットはホストの実行ランナーで確認）。
- 別作業の未追跡ファイル（`scripts/test_sgcc_adversarial.py`・`scripts/sgcc_adv/` など）は確認・変更・コミットに含めていない。

## 2026-12-18 非 M33 の `main(int argc, char **argv)`（引き継いで仕上げ）

- 前任の途中の変更を引き継いで仕上げた。`main` の仮引数が `int` とポインタの 2 つのとき、
  `sgcc_args_prepare`（`sgcc_parse.c`）が C で書いたラッパー `__sgcc_start_main`
  （`apps/sgcc/sgcc_args_rt.inc`）をユニットに足し、起動コードは `main` の代わりにそれを呼ぶ
  （`u->args_wrapper`。到達性の根も `__sgcc_start_main`）。`main(void)` は今までどおり。
- コマンド行の受け取り方（どれも 126 字まで、CR / LF / NUL で切る。空白・タブで最大 15 個に分ける）:
  - x86（DOS `.COM`）・Z80（CP/M-80）: 0x0080 に長さ、0x0081 から本体。
  - 6502（CP/M-65）: `__sgcc_base`（ヘッダの先頭）の位置 2〜3 = 再配置後の pblock の番地。
    pblock+37 に長さ、+38 から本体。`__sgcc_base` は 6502 の ELF リンクで 0 番地として解決する。
  - 68000: 入口の A5 が NUL 終端のコマンド行を指す。OS-9 はローダーが A5 にパラメタを置く
    （CR 終端）。フラット・CP/M-68K（0x481）・Human68k（コマンド行の長さの次）は comrun と
    `run_m68k` が A5 を置く（Human68k・CP/M-68K の実物の OS は A5 で渡さないので comrun 専用）。
- `argv[0]` は空文字列（CP/M・DOS はプログラム名を渡さない）、`argv[argc]` は NULL。
- ホストの道具: `run_cpm80`・`run_cpm65`・`run_m68k` は `file [args...]` を受ける。comrun は
  CP/M-80 のコマンド行（0x0080）とフラット 68000 の A5 を置くようにした。
- 試験（2026-12-18、ホスト）: `test_comrun.py` に 7 形式（6502・x86・Z80・68000 フラット・Human68k・
  CP/M-68K・OS-9）の引数あり / なしの場面を足して **62 OK / 0 NG**。`test_sgcc_68000.py` の
  「argc=0・argv=NULL」の場面を新しい仕様に直して **207 OK / 0 NG**。ほか `test_sgcc` 235・
  `test_sgcc_6502` 255・`test_sgcc_z80` 90・`test_sgcc_x86` 48・`test_sgcc_link` 56・
  `test_crossbench` 75、すべて NG 0。
- 未確認: 実機 RP2350B の sgcc / comrun での引数の受け渡し。

## 2026-12-18 Z80・6502 の malloc とファイル入出力（E-1）

- 仕様は `SPEC_sgcc.md` の 8 章。組み込み `__sgcc_bdos` と C のソースの libc（`sgcc_libc_rt.inc`）を、
  main から使われているときだけ足す。使われているかの判定はバックエンドの「使われない static 関数を
  出さない」と同じ辿り方（`sgcc_libc_prepare`）。static でない関数は辿りの根になるので、libc を
  いつも足すと使わないプログラムまで大きくなる。だから使うときだけにした。
- comrun（Z80）は 0005h に `JP FE00h` を置くようにした（CP/M 2.2 と同じ。0006h を TPA の上端として読む）。
  0000h に JP を置くと、0000h へ戻って終わるプログラムの終わり方が変わったのでやめた。
- 試し: `test_comrun.py` に Z80・6502 で malloc・free・calloc・realloc・fopen・fgets・fputs・fclose・
  rename・remove を確かめるプログラム（80 OK）。`printf` を混ぜると Z80 は 64KB を越えた
  （`vsnprintf` の浮動小数点の部品）。実機は未確認。
- 残り: x86（`<stdio.h>` は宣言だけ）・68000 の libc。

## 2026-12-19 最適化の段（-O0 / -O1 / -Os）と sgcc 自身のメモリ

仕様は `SPEC_sgcc.md` の 9 章。M33・x86・68000 は 0c916225、Z80・6502 / 65C02 とメモリの件はこの日。

**大きさと速さ**（`apps/crossbench/crossbench.c`、ホストのエミュレーター。x86・68000 は命令数、ほかはサイクル。
出力はどれも同じ）

| ターゲット | -O0 大きさ / 速さ | -O1 | -Os |
|---|---|---|---|
| x86 | 7,758 B / 4,803,225 | 3,772 / 1,071,938 | -O1 と同じ |
| 6502 | 22,706 / 25,440,497 | 7,598 / 4,038,251 | 同じ |
| 65C02 | 22,106 / 25,187,745 | 7,507 / 4,020,452 | 同じ |
| Z80 | 29,824 / 89,822,423 | 6,234 / 8,788,825 | 同じ |
| 68000 | 8,490 / 1,195,619 | 3,724 / 269,974 | 3,334 / 249,888 |
| M33 | 12,924 B | 2,932 B | 2,536 B |

M33 の速さは、このベンチでは読み込みと表示の時間に隠れて差が見えない。実機のシェルの `time` で、ふるい・構造体の整列・
行列の積・CRC32・再帰を 40 回くり返すプログラムを測った（2 回の平均、出力は同じ 32a25f94。SGX の実行時の関数を含む）:
**-O0 1.69 秒・-O1 0.64 秒・-Os 0.48 秒**。

**メモリ**（山の高さ、32 ビットのホスト、-Os）

| プログラム | 前 | 後 |
|---|---|---|
| printf だけ（m33） | 2,354,160 B | 410,704 |
| printf("%.3f")（z80 / 6502 / 68000 / x86） | 約 4.7MB | 1,414,192 / 1,636,836 / 1,419,472 / 1,299,424 |

- 字句は 128 個ずつの塊に詰め、組み込みヘッダの static 関数は、残った字句から名前で辿れるものだけを読む。
- M33 以外の実行時は、利用者の関数を先に変換してから、呼んでいる名前だけを読む（`soft_add_runtime`）。
- 基本の型とポインタの型は 1 つを使い回す。プリプロセスの余りと実行時ソースの写しは早く返す。
- 足りないときは `sgcc: out of memory (N bytes)` で終わる（以前は NULL を触って fault）。
- sgcc.sgx は -Os で組む（text 1,086,160 -> 約 865,000 B）。
- 実機（ファーム a9ca9607）: printf だけのプログラムは 5 ターゲットとも組めて動いた（計ったものは 1.9〜2.4 秒）。
  %f は z80・6502・68000・x86 とも組めて `3.500`（3.6〜4.6 秒）。前は PSRAM 不足で落ちていた。

**途中で自分が入れて、試しで見つけて直したもの**
- 捨てた節の名前を読んで落ちた（`all_nodes` を辿っていた）。使っている関数の木だけを辿る。
- 実行時の定義が利用者の宣言（`<math.h>` の `sqrt`）の項目に入り、変換が漏れて 0 を返した。印（`soft_done`）で見分ける。
- 字句解析の `memcmp` が終端を越えて読んでいた（余りを返すようにして ASan に出た）。`strncmp` に。
- 書式が `%s` だけの printf で `undefined reference to '__sgcc_std_printf'`。使う書式の種類の印が 0 なのを「stdio は
  要らない」と読んでいた。要らないときは負にした。`.o` をリンクする道にも同じ穴があった。既存の試験では出ず
  `diff_opt.py` で見つかったので、`test_comrun.py` に両方の道の場面を足した（5 通り）。

**残り**: 実機の Z80・6502 で、`long long` の割り算・`pow`・`sin`・`exp`・複素数を 1 本で全部使うプログラムは、まだ
`out of memory (65536 bytes)`（ホストで約 2.2MB 使う。落ちずに終わる）。x86 の 8087 で、値を使わない式が x87 のスタックに値を残すことがあるかは未確認。

## 2026-12-19: x86・68000 の malloc とファイル、sgas -c

ユーザー指示（積み残しの C）。決まりは `SPEC_sgcc.md` の 8 章、`SPEC_sgas.md` の末尾。

**途中で見つけて直した不具合**
- **`fopen` が 4,095 バイトを越えるファイルの先頭だけを黙って読んでいた**（全ターゲット、M33 も）。`"a"` で開いて
  閉じると、残りを失って書き戻した。受け場が 4,096 バイトの固定だった。伸ばすようにし、伸ばせなければ開くのを失敗させる。
- **comrun の OS-9 で、呼び出しの失敗がプログラムに届いていなかった**。キャリーを今の SR に書いていて、RTE で
  例外の枠の SR に戻されて消えていた。枠の SR に書く。
- x86 のオブジェクトのリンクが、32KB を越えて離れた `call` を範囲外と断っていた。64KB の区画の中では IP が一周する
  ので届く。検査を外した。
- x86 で、プログラムが自分で定義した名前より実行時の同じ名前を先に引いていた（`malloc` が NULL を返す仮の版に
  つながる）。

**試し**（ホスト）: `test_comrun.py` に、6 ターゲット + Z80・6502 の malloc とファイル（9,003 バイト、追記、位置）と、
`sgas -c` + C のリンクを 7 ターゲット分足した。test_comrun 165・test_sgcc 235・x86 48・68000 207・6502 255・z80 90・
link 56・sgas 155・crossbench 75・make 10・ヘッダ 971 + 28、NG は 0。

**残り**: 実機では未確認。main の無いオブジェクト（`-c`）の中から呼ぶ `malloc`・ファイルは、仮の版（NULL・失敗）に
つながる（Z80・6502 も前から同じ）。M33 の `sgas -c` はリンクまでで、走らせるのは実機で見る。

## 2026-12-19: 大きいプログラムを組むときのメモリ（C-1）

`long long` の割り算・`pow`・`sin`・`exp`・複素数を 1 本で全部使うプログラムは、実機の Z80・6502 で
`out of memory` だった。32 ビットのホストで、生きている塊を呼び出し元ごとに数えて調べた。

| 山の高さ（-Os） | 前 | 後 |
|---|---|---|
| 全部入り、z80 | 2,212,176 B | 1,686,200 |
| 全部入り、6502 | 2,668,584 | 1,690,440 |
| 全部入り、68000 / x86 | 2,005,736 / 2,005,592 | 1,698,776 / 1,698,864 |
| printf("%.3f")、z80 / 6502 | 1,495,272 / 1,697,464 | 1,265,104 / 1,269,344 |

- 半分は構文木の節（1 万個余り）。変換で捨てた節も最後まで残していた。どの関数からも辿れない節を返す
  （`sgcc_gc_nodes`）。実行時を読む前・出力の前と、出力中は 16 関数ごと。出力の済んだ関数の本体は要らない。
- 節の並びを詰めた（112 -> 104 バイト）。6502・Z80 の番地の直しの表は、倍に伸ばすのをやめて 256 個の塊で足し、
  記号の名前は同じものを 1 つだけ持つ。
- 出力は前の版と同じ（3 本 x 5 ターゲット x -O0 / -Os で比べた。組めた組は全部一致、組めない組は同じく組めない）。

途中で見つけて直したもの: 到達した関数の一覧が節の名前を指していて、節を返すと `__sgcc_rt_copy8` が未定義に
なった。関数の側の名前を指すようにした。

**残り**: 実機では未確認（実機で通っていた 6502 の `%f` は、同じ測り方で 1,636,836 B だった）。

【追記 2026-12-19 実機】Z80 は 6.8 秒、6502 は 7.5 秒で全部入りのプログラムが組め、正しく動いた。x86・68000（4 形式）の
`malloc` とファイル入出力、`sgas -c` + C（M33・Z80）も実機で確かめた。

**M33 の `fopen` は 4,095 バイトを越えるファイルでまだ壊れていた**（実機だけ）。実機の `read_file` は置き場に入りきらないと
誤り（EIO）を返し、`fopen` はそれを「無い」と見て、`"a"` では空から書き直していた（元の中身が消える）。入りきらないときは
置き場を伸ばし、「無い」以外の誤りでは開くのを断る。ホストの試しの代わりの口（`scripts/sgcc_c99_harness/run.c`）は成功を
返していて見つからなかったので、実機と同じに直し、`test_sgcc_headers.py` に 8,503 バイトの場面を足した（直す前の版で落ちる）。

## 2026-12-19: main の無いオブジェクト（-c）の malloc とファイル

- それまで `malloc`・`fopen` などは、main のある入力のときだけソースを足していた。main の無い `-c` の中から呼ぶと
  NULL・失敗を返す仮の版につながり、自分で書いた `malloc` も、`-c` では仮の版に負けていた。
- `-c` では何も足さず、参照だけを残す。要るもの（`malloc` を自分で呼んでいるなど）は名前のまま、`printf` の中のように
  「あれば使う」ものは末尾に `?` を付ける。リンクのとき、`?` の無い参照が 1 つでもある組（ヒープ・ファイル）を
  1 つのオブジェクトにして足す（`sgcc_libc_build`・`build_libc_object`）。`?` だけなら失敗を返す短い版。
  入力のどれかが自分で定義していれば、その組は足さない。sgas のオブジェクトから `malloc` を呼んでもよい。
- Z80 のヒープの始まりを、main のあるオブジェクトのスタックの終わりから、全部の入力の `.bss` の終わり（`__bss_end`）に
  した。前は、後ろに置かれたオブジェクトの `.bss` とヒープが重なった。
- 試し: `test_comrun.py` に 7 形式（Z80・6502・x86・68000 の 4 つ）x 3 通り（main は使わない・両方使い大きい `.bss`・
  自分の `malloc`）。172 OK。ほかのスイートも全部 OK。
  【実機 2026-12-19】7 形式 x 2 通りを実機の sgcc で組んで走らせ、全部正しい。`%zu`・`%td`・`%jd` も正しい。
- M33 の試しのローダー（`scripts/sgcc_c99_harness/run.c`）の printf が `%zu`・`%td`・`%jd` を知らないのも直し、
  `test_sgcc_headers.py` の `stdio.extra` に足した。実機の printf は前から正しい。
