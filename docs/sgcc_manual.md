# sgcc マニュアル — sgnano 自前 C99 コンパイラ

対象: sgnano α4 開発（`alpha4`、`sgcc 0.1.0`、SGX ABI 5.47） / 更新日: 2026-12-18

本書は、sgnano の自前 C99 コンパイラ **sgcc**（外部ストレージの `bin/sgcc.sgx`、例 `A:/bin/sgcc.sgx`、MIT ライセンス）の使い方をまとめたマニュアルです。要点だけを見たいときは `man sgcc`、CPU ごとの実行環境は [comrun_guide.md](comrun_guide.md) と各 CPU ガイドも参照してください。

---

## 1. 概要

sgcc は、外部のアセンブラ・リンカ・C ライブラリを使わずに、1 つの C ソースファイルから実行ファイルを直接生成するコンパイラです。sgnano 実機の SGX プログラムとしても、ホスト PC 上のコマンドとしても動きます。

- **フロントエンド**（プリプロセッサ・字句解析・型システム・構文解析）はターゲットに依存しません。
- **バックエンド**は差し替え式で、現在は **m33-sgx**（ARM Cortex-M33 Thumb-2 / RP2350 DCP）、**x86**（8086/186/286 + 8087/287）、**6502/65C02**、**Z80**、**68000** の 5 系統があります。
- m33-sgx は C99 の c-testsuite 220 本すべて（220/220）をコンパイル・実行でき、C99 標準ヘッダ 24 本をすべて内蔵しています。
- レトロ CPU 向けは、実行環境（comrun）や OS の形式に合わせた `.COM` / 実行ファイルを直接出力します。

---

## 2. 起動とオプション

### 2.1 書式

```text
sgcc [オプション] <file.c> [file.o ...]
```

単一の C ファイルから実行ファイルを作るほか、`-c` で作った ELF オブジェクト（`.o`）や `.c` と `.o` を混ぜてリンクできます（複数入力は `-c` 以外）。オブジェクトを渡したときは ELF の機械・形式からターゲットを判定します（`.o` がある場合はオブジェクトの判定が優先されます）。

実機では `A:/bin` がシェルの PATH に入っているので、シェルやファイラーから `sgcc` と名前だけで実行できます（`A:/bin/sgcc.sgx`）。ファイルのパスは sgnano のパス（`A:/work/hello.c` など）で指定します。

```text
sgcc --target=x86 hello.c -o A:/hello.com
sgcc --target=6502 --cpu=65c02 hello.c -o A:/hello.com
sgcc hello.c -o A:/hello.sgx
```

### 2.2 オプション一覧

| オプション | 内容 |
|---|---|
| `-o <file>` | 出力ファイル名。省略時はターゲットの既定名（`a.sgx`、`a.com`、`a.bin`、`a.x`、`a.68k`、`a.os9`） |
| `--target=<name>` / `-target <name>` | ターゲットを指定（既定 `m33-sgx`） |
| `-O0` / `-O1` / `-Os` | 最適化の段（既定 `-Os` = 大きさを小さく。`-O0` は愚直、`-O1` は軽微な最適化） |
| `--cpu=<name>` / `--cpu <name>` | ターゲットの CPU を指定（下の表） |
| `--fpu=<name>` / `--fpu <name>` | x86 の FPU（`none`・`8087`・`287`。`on`/`yes`/`1`/`87` は CPU に合わせる） |
| `-T <script>` / `-T<script>` | GNU ld 風のリンカースクリプト（フラット形式専用。オブジェクトリンクでも使用可） |
| `--linker-script=<file>` / `--linker-script <file>` | 同上 |
| `-c` | 1 つのソースから ELF32 オブジェクト（`.o`）を出力（全ターゲット。`-o` 省略時は入力名 `.o`） |
| `-d` / `--disasm` / `--disassemble` | ELF オブジェクトまたはリンク済みの実行ファイルを逆アセンブルして端末へ出力 |
| `-Map <file>` / `--map=<file>` / `-Map<file>` | リンク時にセクション・シンボルのマップを出力 |
| `--disasm-out <file>` | リンク時にシンボル付きの全体逆アセンブリを出力 |
| `--list-targets` | ターゲット一覧を表示 |
| `-I<dir>` / `-I <dir>` | インクルード探索フォルダを追加（最大数まで） |
| `-D<NAME>[=<VAL>]` / `-D <NAME>` | プリプロセッサマクロを定義 |
| `-E` | プリプロセスの結果だけを端末へ出力 |
| `--version` | 版を表示 |
| `-h` / `--help` | 使い方を表示 |

終了状態は成功で 0、コンパイルエラーで 1 です。エラーは端末の標準エラー（`term_write_err`）に出ます。

### 2.3 ターゲットと CPU の一覧

| ターゲット | 別名 | 出力形式 | 既定拡張子 | `--cpu` |
|---|---|---|---|---|
| `m33-sgx` | `arm` | SGX 実行ファイル（`.sgx`、再配置表付き） | `.sgx` | （なし） |
| `x86` | （なし） | 16 ビット MS-DOS `.COM` | `.com` | `8086`（既定）、`186`、`286` |
| `6502` | `cpm65`、`cpm65-6502`、`6502-cpm65` | CP/M-65 再配置可能 `.COM` | `.com` | `6502`（既定）、`65c02` |
| `z80` | `cpm80`、`cpm-z80`、`cpm80-z80` | CP/M-80 `.COM` | `.com` | `z80`（既定） |
| `68000` | `m68k`、`mc68000`、`68k`、`m68000` | 固定ベクタ表付きフラット画像 | `.bin` | `68000` |
| `68000-human` | `human68k`、`human68k-68000`、`68000-human68k`、`x68000`、`68000-x` | Human68k `.X` | `.x` | `68000` |
| `68000-cpm` | `cpm68k`、`cpm-68k`、`68000-cpm68k`、`68000-cpm-68k` | CP/M-68K `.68K` | `.68k` | `68000` |
| `68000-os9` | `os9`、`os9-68000`、`m68k-os9`、`68000-os9k` | OS-9/68K モジュール | `.os9` | `68000` |

`--fpu` は `x86` だけで有効です。`--cpu` の未知の値や未対応 CPU（`65816`、`z180`、`68010` など）はコンパイルエラーになります。

---

## 3. データモデル

| ターゲット | `char` | `short` | `int` | `long` | `long long` | ポインタ | エンディアン | 整列（代表） |
|---|---|---|---|---|---|---|---|---|
| `m33-sgx` | 8（符号なし） | 16 | 32 | 32 | 64 | 32 | リトル | `double`・`long long` 8、その他 4 |
| `x86` | 8（符号なし） | 16 | 16 | 32 | 64（ソフト実行時） | 16 | リトル | 2 |
| `6502` / `z80` | 8（符号なし） | 16 | 16 | 32 | 64（ソフト実行時） | 16 | リトル | 2 |
| `68000` 各形式 | 8（符号なし） | 16 | 32 | 32 | 64（ソフト実行時） | 32 | ビッグ | 2（`char` は 1） |

- M33 の `float` は FPv5-SP の単精度（32 ビット）、`double` は IEEE 754 binary64（8 バイト、RP2350 DCP の `double_funcs` 表を使う）。
- M33 以外（x86・6502・Z80・68000）の `float`/`double`/`long long`/`_Complex` はソフトウェア実行時（`__sgcc_*`）で扱います。6502/Z80/x86 は実行時を含めたコードが各上限（64KB の `.COM` など）に収まる必要があります。
- x86 で `--fpu=8087`/`287` を指定すると、`float`/`double` の四則・比較・変換を x87 命令で生成します。`--fpu=none` でもソフト実行時で扱えます。

---

## 4. 言語仕様と対応機能

### 4.1 プリプロセッサ

- `#include`（`"..."` と `<...>`、組み込みヘッダ、`-I` の探索）、`#define`（オブジェクト形式・関数形式）、`#undef`
- マクロの可変引数（`...`、`__VA_ARGS__`）、文字列化 `#`、トークン連結 `##`、マクロ再スキャン
- `#if` / `#ifdef` / `#ifndef` / `#elif` / `#else` / `#endif`、`defined()`、定数式
- `#line`、`__LINE__`、`__FILE__`、`__DATE__`、`__TIME__`、行継続
- ターゲット固有の定義済みマクロ（各節参照）と、`-D` による追加定義
- C99 UTF-8 Unicode 識別子（日本語の変数・関数・構造体名など。全角空白など識別子に使えない文字は除外）

### 4.2 C99 言語機能

M33 を含む全ターゲットのフロントエンドは、次の C99 機能に対応します。

- 型: 基本型、`struct`、`union`、`enum`、`typedef`、配列、関数、ポインタ、`const`/`volatile`/`restrict`、`_Bool`、可変長配列（VLA）、フレキシブル配列メンバ
- 文: `if`/`else`、`for`（宣言つき `for (int i = ...)`）、`while`、`do`、`switch`/`case`/`default`、`break`/`continue`、`goto` とラベル、ブロック内宣言（混合宣言と文）
- 式: 全算術・ビット・比較・論理・条件（`?:`）、代入・複合代入、`++`/`--`、キャスト、`sizeof`、関数呼び出し、関数ポインタ、配列・構造体の初期化子、指定初期化子（`.x = 1`、`[2] = 3`、範囲 `[lo ... hi]`）、複合リテラル `(T){...}`
- 拡張: `__attribute__((...))`（`section("...")` と `packed` など）、GCC の文式 `({ ... })`、`_Generic`、可変長引数関数と `va_list`/`va_start`/`va_arg`
- 文字列リテラル・文字エスケープ（`\n`、`\xHH`、8 進など）、ワイド文字列と `wchar.h` の UTF-8 変換（M33）
- 最適化は行わず、読みやすい素直なコードを出します。

### 4.3 組み込み標準ヘッダ（24 本）と `<gfx.h>`・`<iconv.h>`

C99 標準ヘッダは 24 本すべてを組み込んでいます。

`<assert.h>` `<complex.h>` `<ctype.h>` `<errno.h>` `<fenv.h>` `<float.h>` `<inttypes.h>` `<iso646.h>` `<limits.h>` `<locale.h>` `<math.h>` `<setjmp.h>` `<signal.h>` `<stdarg.h>` `<stdbool.h>` `<stddef.h>` `<stdint.h>` `<stdio.h>` `<stdlib.h>` `<string.h>` `<tgmath.h>` `<time.h>` `<wchar.h>` `<wctype.h>`

このほか、次の 2 本を組み込んでいます。

- **`<gfx.h>`**: グラフィックブリッジ用（comrun の x86/6502/Z80/68000 フラット向けと、m33-sgx の SGX API 直実行。詳細は 8 章）。
- **`<iconv.h>`**: POSIX iconv（FreeBSD libc iconv / Citrus Project 由来、BSD-2-Clause / BSD-3-Clause、`sdk/sgx/ICONV_LICENSES.txt`）。m33-sgx は実装と変換表をヘッダに埋め込み、`iconv_open`・`iconv`・`iconv_close` をそのまま使えます。ほかのターゲット（x86・6502・z80・68000）は宣言だけで、呼ぶとリンク時に未定義参照になります。対応する文字コードは UTF-8・ASCII・Shift_JIS・ISO-2022-JP・EUC-JP・UTF-16LE・UTF-16BE で、sgcc の `<errno.h>` に `E2BIG`・`EBADF` を足しています。

ヘッダはソースに埋め込まれており、実機のフォルダにヘッダファイルを置く必要はありません。

---

## 5. ターゲット別の詳細

### 5.1 `m33-sgx`（ARM Cortex-M33 / SGX）

- 出力は `sgx_header_t`（84 バイト、magic `SGX1`、ABI 5.43 を要求）＋スタートアップ＋組み込みランタイム＋`.text`/`.rodata`/`.data`＋再配置表（絶対 32 ビット番地のオフセット表）です。`.bss` はファイルに含めず、ヘッダの `bss_size` で示します。
- スタートアップ `_sgcc_start` が入口引数の `api` を `__sgx_api` に保存し、`main(argc, argv)` を呼び出します。利用者は `int main(int argc, char **argv)` または `int main(void)` を書きます。
- 標準ライブラリ:
  - `printf`/`fprintf`/`sprintf`/`snprintf`/`puts`/`putchar`/`putint`、`fopen`/`fread`/`fwrite`/`fgetc`/`getc`/`fgets`/`fputc`/`fputs`/`fclose`/`fseek`/`ftell`/`remove`/`rename`、`stdin`/`stdout`/`stderr`
  - `malloc`/`calloc`/`realloc`/`free`（PSRAM のアロケータ）、`qsort`/`bsearch`、`strtol`/`atoi`/`rand`、文字列・メモリ関数
  - `<math.h>` の 33 関数（`sin`/`cos`/`sqrt`/`pow`/`exp`/`log`/`atan2` ほか）は RP2350 DCP の倍精度表へ、`float` 版はマクロまたは FPv5-SP 命令
  - `<fenv.h>` は実 FPSCR（`VMRS`/`VMSR`）へ、`<setjmp.h>` は `setjmp`/`longjmp`、`<time.h>`・`<locale.h>`・`<wchar.h>` など
- `printf` の `%lld` を含む 64 ビット整数、`%s`、`%c`、`%x` などに対応します。ファームの `vsnprintf` の都合で `%.17g` のような小数表示は有効数字が約 10 桁に制限されます（値そのものは binary64 で正しい）。
- `-T` の制約を含む詳細は 7 章を参照してください。

### 5.2 `x86`（MS-DOS `.COM`）

- 16 ビットのスモールモデル（CS=DS=ES=SS、near 16 ビットポインタ、`int` 16 ビット、`long` 32 ビット）の `.COM` を出力します。先頭が 0x100 です。
- `--cpu` は `8086`（既定）・`186`・`286`。`--fpu` は `none`（既定）・`8087`・`287`。`--fpu` を指定すると x87 の `float`/`double` 四則・比較・変換を生成します。
- 引数は右から左へスタックへ積み、呼ぶ側が片づけます。戻り値は 16 ビットが `AX`、32 ビットが `DX:AX`、浮動小数点が x87 の `ST0`。`BP`/`SP` 以外のレジスタは呼び出しで壊れてよい約束です。
- 組み込みランタイム: `putchar`・`puts`・`putint`・`printf`（`%c %s %d %u %x %X %o`、`l` 修飾）・`exit`/`abort`・`strlen`/`strcmp`/`strcpy`/`strncpy`/`memcpy`/`memset`/`memcmp`。32 ビットの乗除算・シフトはランタイム補助。`float`/`double`/`long long`/`_Complex` を使うと、ソフトウェア実行時（`__sgcc_*`、`printf` の浮動小数点など）がリンク時に加わります。
- **制限**: `malloc`/`calloc`/`realloc` の実体（0 を返すスタブ）、`fopen` などファイル I/O、`argc`/`argv` の実値、DOS `.EXE`/NE/PE、386 以降の命令。入出力は comrun の `INT 21h` 経由です。ソフト実行時を含むプログラムは `.COM` の上限（60KB 弱）に収める必要があります（x86 の詳細は [comrun_x86_guide.md](comrun_x86_guide.md)）。

### 5.3 `6502` / `65C02`（CP/M-65 再配置可能 `.COM`）

- `char` 8（符号なし）・`int` 16・`long` 32・ポインタ 16 ビット、リトルエンディアン。
- 出力は CP/M-65 の再配置可能 `.COM`: 7 バイトの頭（ZP 使用 32 バイト、TPA ページ数、再配置表の位置、`4C 00 00`）＋コード・データ＋ソフトウェアスタック 1024 バイト＋ 2 本の 4 ビット再配置表（ZP 参照用と絶対番地上位バイト用）。起動コードが pblock（165 バイト）の後ろまで TPA ページ数に含めます。
- `--cpu=65c02` ではゼロページの 0 クリアに `STZ` を使うなど 65C02 命令を出します。`--cpu=6502` は NMOS 命令だけです。65816 はエラーになります。
- 引数は右から左へソフトウェアスタックへ積み、呼ぶ側が片づけます。戻り値はゼロページの RES 経由。
- 組み込みランタイム: `putchar`・`puts`（CR LF）・`putint`（符号付き 10 進）・`exit`/`abort`・`strlen`/`strcmp`/`strcpy`/`strncpy`/`memcpy`/`memset`/`memcmp`。`float`/`double`/`long long`/`_Complex` と `printf` はソフトウェア実行時（`__sgcc_*`）をリンク時に加えて扱います。
- **制限**: `argc`/`argv` の読み取り、`malloc` の実体、ファイル I/O、65816。コード生成とソフト実行時は大きくなりやすく、実行時を含めて最大 0xFD00 バイト・253 ページに収める必要があります（詳細は [comrun_6502_guide.md](comrun_6502_guide.md)）。

### 5.4 `z80`（CP/M-80 `.COM`）

- `char` 8（符号なし）・`int` 16・`long` 32・ポインタ 16 ビット、リトルエンディアン。
- 出力は 0x0100 の `JP __start`、0x0103〜0x0122 の 32 バイト作業場、0x0123 以降のコード・データ、ソフトウェアスタック 1024 バイトとハードウェアスタック 1024 バイト。ヘッダや再配置表はありません。終端は 0xFE00 以下（最大 0xFD00 バイト）。
- 式の結果はゼロページ RES、左辺は OP、局所変数と引数はソフトウェアスタック、途中の値はハードウェアスタック。条件分岐は `JP cc,nn` で出します。比較は `__z80_cmp`、乗除算・シフトはランタイム補助。
- 組み込みランタイムと制限は 6502 と同様（`putchar`・`puts`・`putint`・`exit`/`abort`・文字列/メモリ関数）。`float`/`double`/`long long`/`_Complex` と `printf` はソフトウェア実行時をリンク時に加えて扱います。`argc`/`argv`、`malloc` の実体、ファイル I/O、Z180 は未対応です。実行時を含めて 0xFD00 バイト以内に収める必要があります（詳細は [comrun_z80_guide.md](comrun_z80_guide.md)）。

### 5.5 `68000` の 4 形式

データモデルは `char` 8（符号なし）・`short` 16・`int`/`long`/ポインタ 32 ビット、ビッグエンディアン、整列 1/2/2 です。フレームポインタは `A5`、引数は右から左へ 4 バイトずつ積んで呼ぶ側が片づけ、戻り値は `D0` です。

| 形式 | 出力の特徴 | 起動・標準入出力・終了 |
|---|---|---|
| `68000` | 固定ベクタ表（0x0000: 初期 SSP 0x000FF000、0x0004: 初期 PC、0x00BC: TRAP #15）＋ 0x0100 以降のコード・データ。`.bss` は起動コードが 0 埋め。`-T` 対応 | `TRAP #15`: D0=0 終了（D1 状態）、D0=1 文字出力、D0=0x6700+op でグラフィックブリッジ |
| `68000-human` | `0x4855` ヘッダ、テキスト、BSS、16 ビット差分語の再配置表 | F-line `$FFxx`（`_PUTCHAR` `$FF02`、`_EXIT2` `$FF4C` ほか） |
| `68000-cpm` | `0x601A` ヘッダ（テキスト・データ・BSS・シンボル・開始番地 0・再配置フラグ）、再配置語の組 | `TRAP #2` BDOS（2 文字出力・0 システムリセットなど）、`TRAP #3` BIOS |
| `68000-os9` | `0x4AFC` モジュールヘッダ（パリティ・CRC・`M$Exec`・`M$IData`・`M$IRef`）、位置独立コード（PC 相対 `d16`、データは `d16(A6)`） | `TRAP #0` の `I$Write`（0x8A）と `F$Exit`（0x06）ほか |

- 組み込みランタイム: `putchar`・`puts`（CR LF）・`putint`（符号付き 32 ビット）・`exit`/`_exit`/`abort`・`strlen`/`strcmp`/`strcpy`/`strncpy`/`memcpy`/`memset`/`memcmp`。`malloc` などは 0 を返すスタブです。`float`/`double`/`long long`/`_Complex` と `printf` はソフトウェア実行時（`__sgcc_*`）をリンク時に加えて扱います。
- **制限**: `argc`/`argv`（0/NULL）、`malloc` の実体・ファイル I/O、68010 以降の命令・FPU・MMU。`-T` はフラット画像（`68000`）専用で、非フラットではエラーです。
- **グラフィックブリッジ**（`<gfx.h>`）はフラット画像（`68000`）だけで使えます。非フラットではコンパイルエラーになります。
- OS-9/68K の位置独立コードでは、関数の大きさを ±32KB の PC 相対分岐に収め、データ合計を 64KB 以内に収める必要があります（詳細は [comrun_68000_guide.md](comrun_68000_guide.md)）。

---

## 6. 組み込みランタイムと標準ヘッダの対応（要約）

| 機能 | m33-sgx | x86 | 6502 | Z80 | 68000 |
|---|---|---|---|---|---|
| 24 本の標準ヘッダ | すべて | すべて | すべて | すべて | すべて |
| `<gfx.h>` グラフィックブリッジ | ○（SGX API 直） | ○（comrun） | ○（comrun） | ○（comrun） | フラットのみ ○（comrun） |
| `<iconv.h>` 文字コード変換 | ○（実装込み） | 宣言のみ | 宣言のみ | 宣言のみ | 宣言のみ |
| `printf` / `sprintf` / `snprintf` | ○ | ○（ソフト実行時、サイズ制限あり） | ○（ソフト実行時、サイズ制限あり） | ○（ソフト実行時、サイズ制限あり） | ○（ソフト実行時） |
| 可変長引数関数 | ○ | ○ | ○ | ○ | ○ |
| `malloc`/`free` | ○ | スタブ（0） | スタブ（0） | スタブ（0） | スタブ（0） |
| ファイル I/O | ○（SGX API） | × | × | × | × |
| `putint` | ○（32 ビット） | ○（16 ビット） | ○（16 ビット） | ○（16 ビット） | ○（32 ビット） |
| `float`/`double` | ○（FPv5-SP / DCP） | ○（x87 またはソフト実行時） | ○（ソフト実行時、サイズ制限あり） | ○（ソフト実行時、サイズ制限あり） | ○（ソフト実行時） |
| `long long` | ○（64 ビット） | ○（ソフト実行時） | ○（ソフト実行時、サイズ制限あり） | ○（ソフト実行時、サイズ制限あり） | ○（ソフト実行時） |
| 構造体の値渡し・戻り値 | ○ | ○ | ○ | ○ | ○ |

---

## 7. オブジェクトリンク・リンカースクリプト（`-T`）とセクション配置

**オブジェクトリンク**: `-c` は全ターゲットで ELF32 ET_REL（`.o`）を出力します（`-o` 省略時は入力の `.c` を `.o` にした名前）。リンクには複数の `.o`、または `.c` と `.o` を混ぜて渡せます（`-c` 以外）。各ターゲットの実行ファイル形式（`.sgx`、`.COM`、`.bin`、`.x`、`.68k`、`.os9`）へリンクし、`-Map` でマップ、`--disasm-out` で全体逆アセンブリを出力します。`-d` は個別の `.o` とリンク済みの実行ファイルの逆アセンブリに対応します。`.o` の機械・形式（68000 は `e_flags` の形式ビット、x86 は CPU/FPU）からターゲットを判定し、異なる機械・形式のオブジェクトを混ぜるとエラーです。strong シンボルの重複・未定義参照（`main` なしを含む）もエラーです。実行時や組み込み BSS のシンボルは、複数オブジェクトで 1 実体にまとまるよう M33 は WEAK、x86/6502/Z80/68000 はオブジェクトごとの定義をリンク時にまとめます。

`-T` で GNU ld 風サブセットのリンカースクリプトを渡せます。対象は **M33（`.sgx`）・Z80・6502・x86・68000 フラット画像**（単一 C ファイルでもオブジェクトリンクでも）で、非フラットの 68000（`.x`/`.68k`/`.os9`）では使えません。ソース側では `__attribute__((section("name")))`（`__section__("name")` も可）を関数・グローバルに付けられます。

- 既定の入力セクション: 関数とスタートアップ/ランタイムは `.text`、文字列リテラルは `.rodata`、初期値ありグローバルは `.data`、初期値なしグローバル・スタック・作業用 BSS は `.bss`。
- スクリプトで扱えるもの: `ENTRY(symbol)`、`MEMORY { name : ORIGIN = expr, LENGTH = expr }`、`SECTIONS` の出力セクション、`> region`、`AT(expr)` / `AT> region`、`(NOLOAD)`、`= fill`/`FILL()`、入力セクションのワイルドカード、`KEEP(...)`、`/DISCARD/`、代入（`=`/`+=`/`-=`、`.`、`PROVIDE`）。
- 式: 四則・ビット・シフト・比較・論理、`ORIGIN()`/`LENGTH()`/`ALIGN()`/`ADDR()`/`LOADADDR()`/`SIZEOF()`/`DEFINED()`/`ABSOLUTE()`/`MAX()`/`MIN()`。コメントは `/* */`・`//`・`#`。
- 未配置の入力セクション・MEMORY 超過・VMA/LMA の重なり・後ろ向きの `.`・未定義シンボルはエラーになります。

ターゲットごとの約束:

| ターゲット | 固定部分・制約 |
|---|---|
| M33 | SGX ヘッダ 0..83 は固定。入力セクションは 84 以上。読み込みのある断片は VMA==LMA、`.bss` は読み込み像の後ろに 4 バイト整列で置く。`ENTRY` はヘッダの入口へ。`ENTRY(main)` は起動コードを飛ばすので通常は `ENTRY(_sgcc_start)` か指定なし |
| x86 | ファイルは 0x100 から連続。起動コードは必ず 0x100。`.bss` はファイルに出さず起動コードが消す。VMA==LMA、`NOLOAD` 不可 |
| Z80 | 0x0100〜0x0122 の固定部の後ろ（0x0123 以上）に置く。全断片をファイルに出力し、最高番地まで埋め、終端は 0xFE00 以下 |
| 6502/65C02 | 先頭 7 バイト＋起動コードの後ろに置く。番地はロードベースからの相対で、再配置表を新しく作り直す。ファイル 0xFF00 バイト以下、ページ数 255 以下 |
| 68000（フラット） | ベクタ表 0x0000〜0x00FF は固定。入力断片は 0x0100 以上。VMA==LMA、`.bss` はファイルに出さず起動コードが 0 埋め。`ENTRY` はベクタ 4、`__stack_top` はベクタ 0 |

未対応: `BYTE`/`SHORT`/`LONG`/`QUAD` データ出力命令、`OVERLAY`、`PHDRS`、`EXTERN`、アーカイブ（静的ライブラリ）入力、孤児セクションの自動配置、前方の `SIZEOF()`/`ADDR()`、細かい `SUBALIGN` など。

---

## 8. グラフィックブリッジ（`<gfx.h>`）

comrun 上で x86・6502・Z80・68000 フラットのプログラムから 320x200x8 のモード 7 画面へ描くための関数です。`#include <gfx.h>` を書くと、各 CPU 向けの呼び出しルーチンとプロトタイプが使えます。`m33-sgx` では同じ関数を SGX API の関数ポインタ（`set_mode`・`bm_vram`・`bm_palette`・`rgb`・`bm_flush`・`ms`・`key`）で直接実行し、実機の RP2350 上でネイティブに動きます。

```c
int gfx_open(void);
void gfx_clear(int color);
void gfx_pixel(int x, int y, int color);
void gfx_line(int x0, int y0, int x1, int y1, int color);
void gfx_fill_rect(int x, int y, int w, int h, int color);
void gfx_palette(int index, int r, int g, int b);
void gfx_present(void);
unsigned long gfx_ms(void);
int gfx_key(void);
unsigned long gfx_checksum(void);
```

- `gfx_open` は成功で 0、失敗で `0xFFFFFFFF` を返します（モード 7 を開き、既定の 256 色パレットを設定）。
- 色は 8 ビットのパレット番号、`gfx_palette` の `r`/`g`/`b` は 0〜255 です。
- `gfx_present` で画面を表示面へ転送します。`gfx_ms` は起動からのミリ秒、`gfx_key` は 1 文字待って EOF・停止で -1 を返します。
- `gfx_checksum` は画面 64,000 バイトの FNV-1a 32 ビットです。共通ベンチマークの画面チェックサムはこの値で確認します。
- 非フラットの 68000 では使えません（コンパイルエラー）。M33 は実機の SGX API（モード 7）を直接使い、x86/6502/Z80/68000 は comrun のブリッジを使います。呼び出しの機械的な約束（割り込み番号・引数並び）は [comrun_guide.md](comrun_guide.md) の 3.2 節を参照してください。

---

## 9. 使い方の例

### 9.1 M33（`.sgx`）を実機で作る

実機の `A:/bin/sgcc.sgx` と `A:/bin/make.sgx`（外部ストレージの bin フォルダ。`A:/bin` はシェルの PATH に入っているので `sgcc`・`make` と名前だけで使えます）を使います。

```c
/* A:/work/hello.c */
#include <stdio.h>

int main(void) {
    printf("Hello from sgcc! %d\n", 6 * 7);
    return 0;
}
```

```text
cd A:/work
sgcc hello.c -o hello.sgx
hello.sgx
```

`make.sgx` を使う場合は次の `Makefile` を置きます。

```make
CC = sgcc
hello.sgx: hello.c
	$(CC) -o hello.sgx hello.c
```

```text
make -f Makefile
```

### 9.2 x86 / 6502 / Z80 / 68000 を comrun で動かす

```text
sgcc --target=x86 --cpu=8086 --fpu=none hello.c -o hello.com
sgcc --target=6502 --cpu=65c02 hello.c -o hello.com
sgcc --target=z80 hello.c -o hello.com
sgcc --target=68000 hello.c -o hello.bin
sgcc --target=68000-human hello.c -o hello.x
sgcc --target=68000-cpm hello.c -o hello.68k
sgcc --target=68000-os9 hello.c -o hello.os9

comrun hello.com
comrun hello.bin
comrun hello.x
comrun hello.68k
comrun hello.os9
```

### 9.3 リンカースクリプトを使う（68000 フラットの例）

```ld
ENTRY(__start)
MEMORY {
  low  : ORIGIN = 0x00000100, LENGTH = 0x00007F00
  high : ORIGIN = 0x00008000, LENGTH = 0x00010000
}
SECTIONS {
  .text   : { *(.text .text.*) } > low
  .rodata : { *(.rodata .rodata.*) } > low
  .data   : { *(.data .data.*) } > high AT> high
  .bss (NOLOAD) : { *(.bss .bss.*) } > high
  __stack_top = 0x000FF000;
}
```

```text
sgcc --target=68000 -T layout.ld hello.c -o hello.bin
```

---

## 10. 制限・未確認・将来の課題

- **x86**: `.COM` のみ（EXE/NE/PE なし）、8086/186/286 まで。386 以降と実物の 8086/80287 実チップは未確認（pcemu の DOS 環境で確認）。ソフト実行時を含むプログラムは 60KB 弱の上限に収める必要があります。
- **6502/Z80/68000**: 標準ヘッダ 24 本の全項目を用意し、浮動小数点・`long long`・複素数・可変長引数・`printf`・構造体の値渡しはソフト実行時／各ターゲットの実装で扱えます（6502/Z80 はサイズ上限に注意）。`argc`/`argv`、`malloc` の実体、ファイル I/O は未実装（スタブまたは制限）です。実物の CP/M-65、CP/M-80、OS-9/68K、CP/M-68K、X68000（Human68k）での実行は未確認で、ホストのランナーと comrun で確認しています。
- **M33**: 通常の C プログラムは動きますが、`va_arg(ap, 構造体)` は未対応、`a += b` は左辺を 2 回評価するため副作用のある左辺では結果が異なることがあります。Firmware の `vsnprintf` は小数の表示桁が約 10 桁に制限されます。ホスト版 sgcc を実機用の `.sgx` 生成に使うときは、`sgx_api_t` のオフセット計算のため 32 ビット版で組んでください（実機の `A:/bin/sgcc.sgx` は正しく動作します）。`<iconv.h>` の実装は M33 だけで使え、対応する文字コードは UTF-8・ASCII・Shift_JIS・ISO-2022-JP・EUC-JP・UTF-16LE・UTF-16BE に限ります。
- **共通**: 標準ヘッダ 24 本は C99 の必須項目を全ターゲットで用意しています（非 M33 の `malloc`/`calloc`/`realloc` は 0 を返すスタブ、`free` は何もしないスタブ、ファイル I/O は実行時スタブの制限、16 ビット CPU の `wchar_t` は 16 ビット、`long double` は `double` と同じ）。リンカースクリプトは上記のサブセットだけで、GNU ld の全機能はありません。アーカイブ（静的ライブラリ）には未対応です。複数オブジェクトのリンクは全ターゲットで使えます。リンカは未定義の `__sgcc_*`・`__sgcc_std_*` シンボルを見つけると、必要なソフト実行時を自動で作ってリンクに加えます（x86 の浮動小数点や Z80 の浮動小数点・`long long` など）。

## 11. ソース・試験・ライセンス

- ソース: `apps/sgcc/`（`sgcc_main.c`、`sgcc_pp.c`、`sgcc_lex.c`、`sgcc_type.c`、`sgcc_parse.c`、`sgcc_link.c`、`sgcc_target.c`、`target_m33.c`、`target_x86.c`、`target_6502.c`、`target_z80.c`、`target_68000.c`）。ライセンスは MIT。内蔵 `<iconv.h>` は `apps/sgcc/sgcc_iconv.inc`（`scripts/gen_sgcc_iconv.py` が `sdk/sgx/sgx_iconv.c` と `sdk/sgx/iconv_tables.inc` から作る生成物）で、iconv 部分の出所と条件は `sdk/sgx/ICONV_LICENSES.txt` にあります。
- 主な試験: `scripts/test_sgcc.py`、`scripts/test_sgcc_x86.py`、`scripts/test_sgcc_6502.py`、`scripts/test_sgcc_z80.py`、`scripts/test_sgcc_68000.py`、`scripts/test_sgcc_link.py`、`scripts/test_make.py`、`scripts/test_crossbench.py`、`scripts/test_iconv.py`。
- 設計と記録: `SPEC_sgcc.md`、`docs/notes/sgcc_x86.md`、`docs/notes/sgcc_6502.md`、`docs/notes/sgcc_z80.md`、`docs/notes/sgcc_68000.md`、`docs/notes/sgcc_link.md`、`docs/notes/sgcc_double.md`。
