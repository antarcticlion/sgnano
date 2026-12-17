# 68000（フラット・Human68k・CP/M-68K・OS-9/68K）プログラミングガイド

対象: sgnano α3 パッチ 2（`alpha3-2026.12.2`、SGX ABI 5.47）の `comrun` / `sgcc --target=68000(-human/-cpm/-os9)` / `sgas --target=68000` / 作成日: 2026-12-16

本書は sgnano の CPU エミュレーション実行環境 **comrun** で Motorola 68000 向けのプログラムを動かすためのガイドです。共通の使い方は [comrun_guide.md](comrun_guide.md) を参照してください。

---

## 1. 実行できる 4 つの形式

comrun は 1MB（0x000000〜0x0FFFFF）のメモリ模型の上で、同じ `cpu68000.c` コアを使って次の 4 形式を動かします。形式はファイルの中身（先頭のヘッダ）から判別されます。

| 形式 | 主な用途 | 見分け | sgcc ターゲット | 既定拡張子 | 標準出力・終了 |
|---|---|---|---|---|---|
| sgcc フラット画像 | sgcc / sgas の基本出力 | 独自（ベクタ表） | `68000` | `.bin` | `TRAP #15`（D0=0 終了 / D0=1 文字出力） |
| Human68k `.X` | X68000 の実行ファイル | `0x4855` | `68000-human` | `.x` | F-line `$FFxx`（`_PUTCHAR` = `$FF02`、`_EXIT2` = `$FF4C` ほか） |
| CP/M-68K `.68K` | CP/M-68K の実行ファイル | `0x601A` / `0x601B` | `68000-cpm` | `.68k` | `TRAP #2` の BDOS、`TRAP #3` の BIOS |
| OS-9/68K モジュール | OS-9/68K のプログラムモジュール | `0x4AFC` | `68000-os9` | `.os9` | `TRAP #0` のインラインシステムコール |

- **グラフィックブリッジ（`<gfx.h>`）はフラット画像（`--target=68000`）だけ**で使えます。ほかの 3 形式ではコンパイル時にエラーになります。
- 実物の OS-9・CP/M-68K・X68000 環境（エミュレーターを含む）での実行は確認していません。comrun とホストの模擬ランナーで確認しています。

---

## 2. C で書く（sgcc）

```text
sgcc --target=68000       hello.c -o hello.bin    # フラット画像
sgcc --target=68000-human hello.c -o hello.x      # Human68k .X
sgcc --target=68000-cpm   hello.c -o hello.68k    # CP/M-68K .68K
sgcc --target=68000-os9   hello.c -o hello.os9    # OS-9/68K モジュール
```

- ターゲット名の別名:
  - `68000`: `m68k`・`mc68000`・`68k`・`m68000`
  - `68000-human`: `human68k`・`human68k-68000`・`68000-human68k`・`x68000`・`68000-x`
  - `68000-cpm`: `cpm68k`・`cpm-68k`・`68000-cpm68k`・`68000-cpm-68k`
  - `68000-os9`: `os9`・`os9-68000`・`m68k-os9`・`68000-os9k`
- `--cpu` は `68000` だけです（`m68000`・`mc68000`・`m68k`・`68k` も可）。`68008`・`68010`〜`68060`・`cpu32` は将来対応のエラーです。
- プリプロセッサ定義: `__SGCC_68000__`・`__m68k__`・`__M68000__`・`__MC68000__`・`__mc68000__`・`__BIG_ENDIAN__`・`__SIZEOF_SHORT__=2`・`__SIZEOF_INT__=4`・`__SIZEOF_LONG__=4`・`__SIZEOF_POINTER__=4`・`__CHAR_UNSIGNED__=1`。非フラットでは `__SGCC_68000_HUMAN__`・`__SGCC_68000_CPM__`・`__SGCC_68000_OS9__` も定義されます。

### 2.1 データモデルと呼び出し規約（4 形式共通）

| 項目 | 値 |
|---|---|
| `char` | 8 ビット（符号なし） |
| `short` | 16 ビット |
| `int` / `long` / ポインタ | 32 ビット |
| 整列 | `char` 1、`short`/`int`/`long`/ポインタ 2 |
| エンディアン | ビッグ |
| フレームポインタ | `A5`（OS-9 のデータ基準 `A6` を空けるため） |
| 引数 | 右から左へ 4 バイトずつスタックへ積み、呼ぶ側が片づける |
| 戻り値 | `D0`（32 ビット） |
| 式の作業 | `D0`、左辺はスタック、作業に `D1`・`D2`、番地計算に `A0` |

例: `struct P { int x; char y; long z; };` は 10 バイトになります。文字列リテラルと初期値ありグローバルはビッグエンディアンで書き込まれ、データ内のポインタ再配置も 4 バイトのビッグエンディアンで解決されます。

### 2.2 組み込みランタイム

`putchar`・`puts`（CR LF 付き）・`putint`（符号付き 32 ビット 10 進、`-2147483648` まで）・`strlen`・`strcmp`・`strcpy`・`strncpy`・`memcpy`・`memset`・`memcmp`・`exit`/`_exit`/`abort` を内蔵します。文字出力と終了は形式ごとの呼び出し（上の表）を使います。`malloc` などは 0 を返すスタブです。

**未対応（全形式）**: `argc`/`argv`（`main` には 0/NULL が渡る）、`malloc` の実体・ファイル I/O、68010 以降の命令・FPU・MMU。`float`/`double`/`long long`/`_Complex` と `printf` はソフトウェア実行時（`__sgcc_*`）をリンク時に加えて扱えます。`-T` リンカースクリプトは**フラット画像専用**で、非フラット形式ではエラーになります。

### 2.3 例

```c
#include <stdio.h>
void putint(int);

int main(void) {
    puts("Hello from 68000");
    putint(70000UL);
    putchar('\n');
    return 0;
}
```

```text
sgcc --target=68000 hello.c -o hello.bin
comrun hello.bin
comrun cpuguess-not-needed.68k    # 例: cpuguess で 68000 と表示される
```

---

## 3. アセンブリで書く（sgas）

```text
sgas --target=68000 --cpu=68000 hello.s -o hello.bin
sgas --target=68000 --raw hello.s -o hello.bin
```

- sgas の 68000 出力は**フラットなビッグエンディアン画像**だけです。ヘッダのない生のコードなので、OS-9 モジュール・CP/M-68K `.68K`・Human68k `.X` のヘッダ・再配置表・システムコールは作りません。これらが必要なときは sgcc の各ターゲットを使うか、ヘッダと起動コードを自分で書いてください。
- 入力構文は Motorola 風です。ラベル `name:`、`name = expr` / `name equ expr` / `.equ name,expr`、`name set expr`。コメントは `;` と行頭 `*`。行頭の `* = expr` は `.org` です。現在地は `*` または `$`（`$` の直後が 16 進数字なら `$hex`）。
- 数値は 10 進、`0x`/`$hex`、`%binary`、`0b`、`0o`、`@octal`、末尾 `h`、文字リテラル。式は `+ - * / % & | ^ << >>`、単項 `- ~`、括弧、シンボル差。レジスタは `d0..d7`・`a0..a7`（`sp` は A7）で、`%d0` などの `%` 付きも可。`%sr`・`%ccr`・`%usp`・`%pc` も使えます。
- アドレッシング: `(An)`・`(An)+`・`-(An)`・`(d16,An)` / `4(a0)`・`(d8,An,Xn)` / `4(a0,d1.w)`・`(xxx).W`/`.L`・`(d16,PC)` / `label(pc)`・`(d8,PC,Xn)`・`#expr`・`SR`/`CCR`/`USP`・MOVEM のレジスタ一覧 `d0-d3/a0-a2`。
- 命令は公式 68000 命令（MOVE/MOVEA/MOVEQ/MOVEM/MOVEP/EXG/SWAP/EXT/LEA/PEA/LINK/UNLK、MOVE SR/CCR/USP、ADD/SUB/AND/OR/CMP/EOR 系、NEG/CLR/NOT/TST/TAS/BCD/CHK、MUL/DIV、シフト・回転、ビット命令、BRA/BSR/Bcc/DBcc/Scc、JMP/JSR/RTS/RTR/RTE/TRAP/TRAPV/STOP/RESET/NOP/ILLEGAL）。68010 以降の命令・68020 のビットフィールド・FPU/MMU は未対応（未知の命令はエラー）です。
- ディレクティブ: `.org`、`.equ`/`=`/`equ`/`set`、`.byte`/`db`/`.dc.b`、`.word`/`.short`/`.int`/`dw`/`.dc.w`、`.long`/`dl`/`.dc.l`、`.ascii`/`.asciz`/`.asciiz`/`.string`/`.defm`、`.fill`/`.space`/`.skip`/`.zero`/`.resb`/`ds`/`.ds.b`、`.align`/`.balign`/`.p2align`/`.even`、無視される `.text`/`.data`/`.rodata`/`.bss`/`.global`/`.section` など、`END`。
- `.org` が先頭なら起点を変え（先頭に 0 を詰めない）、途中なら現在地まで 0 で埋めます。出力は 16MB までです。
- `.macro`/`.include`/条件アセンブル・数値ローカルラベル・再配置可能オブジェクトは未対応です。

---

## 4. 4 形式それぞれの環境

### 4.1 sgcc フラット画像（`--target=68000`）

- アドレス 0 から読み込む前提のイメージです。`0x0000` に初期 SSP = `0x000FF000`（`-T` の `__stack_top` で変更可）、`0x0004` に初期 PC（`ENTRY` で変更可）、`0x00BC` に `TRAP #15` のベクタ（画像内の `__trap15` で、`RTE` だけの関数）を持ちます。
- `0x0100` 以降に起動コード・関数・ランタイム・`.rodata`・`.data` が続きます。`.bss` はファイルに含めず、起動コードが `__bss_start`〜`__bss_end` を 0 で埋めます。
- モニター呼び出し `TRAP #15`:
  - `D0 = 0`: 終了。`D1` の下位 8 ビットが終了状態（`main` の戻り値）。
  - `D0 = 1`: 1 文字出力。`D1` の下位 8 ビットを画面へ。
  - `D0 = 0x6700 + op`: グラフィックブリッジ（`<gfx.h>` の関数）。`A0` が指す 5 個の 32 ビット big-endian 引数、結果は `D0`。
  - その他の `D0`: 何もしない。
- 画像と `.bss` の末尾は初期スタック `0x000FF000` を超えてはいけません。`-T` で複数領域（例: 低領域 0x0100 と高領域 0x8000）にコード・データを分けられますが、ベクタ表 `0x0000..0x00FF` は固定で、VMA==LMA、`.bss` は読み込み像の後ろに置く制約があります。

### 4.2 Human68k `.X`（`--target=68000-human`）

- 出力は `0x4855` のヘッダ、テキスト（コードと初期化データ）、BSS、16 ビットの差分語による再配置表を持ちます。comrun は 1MB メモリのしかるべき番地へ読み込み、PSP・環境・コマンド行を用意して実行します（コマンド行は `argv` から作られ、PSP の 0x80 などに置かれます）。
- 標準の文字出力・終了は Human68k の F-line 呼び出し `$FFxx` です。`_PUTCHAR`（`$FF02`）と `_EXIT2`（`$FF4C`）を sgcc のランタイムが使います。
- comrun が処理する主な F-line 呼び出し: `_EXIT`（0x00）、`_GETCHAR`（0x01）、`_PUTCHAR`（0x02）、`_INPOUT`（0x06）、`_INKEY`（0x07）、`_GETC`（0x08）、`_PRINT`（0x09）、`_GETS`（0x0A）、`_KEYSNS`（0x0B）、`_KFLUSH`（0x0C）、`_FFLUSH`（0x0D）、`_FGETC`（0x1B）、`_FPUTC`（0x1D）、`_FPUTS`（0x1E）、`_ALLCLOSE`（0x1F）、`_GETTIM2`（0x27）、`_GETDATE`（0x2A）、`_GETTIME`（0x2C）、`_VERNUM`（0x30）、`_INTVCG`（0x35）、`_CLOSE`（0x3E）、`_READ`/`_WRITE`（0x3F/0x40、標準入出力のみ）、`_MALLOC`/`_MFREE`/`_SETBLOCK`、`_EXIT2`（0x4C）、`_GETPDB`（0x51）など。ファイルの作成・オープン（`_CREATE`/`_OPEN`/`_DELETE` など）は失敗（-6 など）を返します。
- `TRAP #15` は Human68k の IOCS 呼び出しの入口です（comrun はベクタ 47 を用意しています）。

### 4.3 CP/M-68K `.68K`（`--target=68000-cpm`）

- 出力は `0x601A` のヘッダ（テキスト長・データ長・BSS 長・シンボル長・開始番地 0・再配置フラグ）、テキスト（コードと初期化データ）、データ、BSS、シンボル、再配置語の組を持ちます。開始番地は 0、comrun はベースページ 0x400、コードを 0x500 以降に読み込みます。
- `TRAP #2` は BDOS です。`D0` に関番号、`D1` に引数（文字・バッファ番地など）、戻り値は `D0`（16 ビット）。
  - 0: 終了、1: 文字入力、2: 文字出力、6: 直接入出力、9: `$` 終端文字列出力、10: 行入力、11: 入力の有無、12: 版の取得（0x2022）、13/14/25/26/32/37/48: 0 を返す。
  - ファイル系（15〜23）は 0x00FF を返し、その他は 0xFFFF を返します。
- `TRAP #3` は BIOS です。`D0` の下位 8 ビットが番号で、0/1 は終了、2 は入力あり、3 は入力、4 は `D1` の文字を出力します。
- 終了状態は 0 です（CP/M-68K の BDOS 0 / BIOS 0・1）。

### 4.4 OS-9/68K モジュール（`--target=68000-os9`）

- 出力は `0x4AFC` のモジュールヘッダ（ヘッダパリティ、24 ビット CRC、`M$Exec`、データ領域、スタック、`M$IData`、`M$IRef`、名前など）を持ちます。コードは位置独立で、関数呼び出し・分岐は PC 相対 `d16(PC)`（±32KB）、データ参照は `d16(A6)`（`A6 = data_base + 0x8000`、データ合計 64KB まで）。コード・データの関数ポインタは `M$IRef` の 2 つの表（コード用・データ用）で再配置されます。
- `TRAP #0` の直後に置いたサービスコードでシステムコールを呼びます（`D0` に関番号）。comrun が処理するもの:
  - `F$Exit`（0x06、終了状態は `D1`）、`F$Mem`（0x07）、`F$Sleep`（0x0A）、`F$Id`（0x0C）、`F$Perr`（0x0F）、`F$Time`（0x15）
  - `I$Dup`（0x82）、`I$Read`/`I$ReadLn`（0x89/0x8B、標準入力 0）、`I$Write`/`I$WriteLn`（0x8A/0x8C、標準出力 1・標準エラー 2）、`I$GetStt`（0x8D、`SS_EOF`・`SS_Ready`・`SS_DevNm`）、`I$Close`（0x8F、パス 3 以上）
  - `I$Open`/`I$Create` は `E$PNNF`（216）、その他は `E$UNKSVC`（208）などを返します。
- 引数（コマンド行）は `argv` から空白区切りで作られ、データ領域の末尾に置かれ、`A5`・`D5`・`U`（USP）など OS-9 の約束に従って渡されます。
- 位置独立コードのため、データ合計は 64KB まで、関数の大きさは ±32KB の分岐範囲に収める必要があります。

---

## 5. 例と実行

```text
sgcc --target=68000       hello.c -o hello.bin
sgcc --target=68000-human hello.c -o hello.x
sgcc --target=68000-cpm   hello.c -o hello.68k
sgcc --target=68000-os9   hello.c -o hello.os9
comrun hello.bin
comrun hello.x
comrun hello.68k
comrun hello.os9
comrun --cpu=68000 hello.bin    # 判別を上書き
```

`comrun` はファイルの先頭バイトで形式を判別して `cpu_guess` が 68000 を返すと、同じ `cpu68000.c` の上で適切なローダーを選びます。標準入出力はシェルのパイプ・リダイレクトへつながり、終了状態はゲストの終了状態になります。

グラフィックブリッジの例（フラット画像のみ）:

```c
#include <stdio.h>
#include <gfx.h>
int main(void) {
    int i;
    if (gfx_open() != 0) return 1;
    gfx_clear(0);
    for (i = 0; i < 64; i++)
        gfx_palette(i, (i & 3) * 85, ((i >> 2) & 3) * 85, ((i >> 4) & 3) * 85);
    gfx_fill_rect(80, 60, 160, 80, 1);
    gfx_present();
    printf("%08lx\n", gfx_checksum());
    gfx_key();
    return 0;
}
```

---

## 6. 制限と注意

- 68000 コアのサイクル数は粗く（1 命令 4 サイクル + 割り込み 44 など）、実際の 68000 のバスサイクルや割り込み遅延は再現していません。外部バスエラー（BERR）・二重例外は未実装です。
- 4 形式とも、実物の OS・実チップ（X68000、CP/M-68K、OS-9/68K）での実行は未確認です。ファイル I/O・マルチプロセス・OS の画面機能は限定的です。
- 非フラット形式では `<gfx.h>` のグラフィックブリッジを使えません。`-T` もフラット画像専用です。
- `argc`/`argv` は sgcc の `main` には渡されません（0/NULL）。OS-9・Human68k の起動時の引数は OS のメモリには置かれますが、C のランタイムはまだ読みません。
- 68010 以降の命令、68020 のビットフィールド、FPU/MMU は未対応です。`float`/`double`/`long long`/`_Complex` と `printf` はソフトウェア実行時で扱えます。

## 7. 関連資料

- `docs/notes/cpu_68000.md`、`docs/notes/comrun.md`、`docs/notes/sgcc_68000.md`、`docs/notes/sgas_68000.md`
- `docs/sgcc_manual.md`、`docs/sgas_manual.md`、`docs/comrun_guide.md`
- `man comrun`, `man sgcc`, `man sgas`, `man cpuguess`
