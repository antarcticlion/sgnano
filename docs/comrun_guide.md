# sgnano CPU エミュレーション実行環境（comrun）プログラミングガイド

対象: sgnano α3 パッチ 2（`alpha3-2026.12.2`、SGX ABI 5.47、`comrun.sgx`） / 作成日: 2026-12-16

本書は、sgnano の CPU エミュレーション実行環境 **comrun** で、ほかの CPU・OS 向けのプログラムを動かすための共通ガイドです。CPU ごとの詳しい書き方・システムコール・制限は、次の個別ガイドを参照してください。

| CPU | 実行できる形式 | 個別ガイド |
|---|---|---|
| x86（Intel） | MS-DOS の `.COM`（8086/186/286 + 8087/287 向けに生成） | [comrun_x86_guide.md](comrun_x86_guide.md) |
| 6502 / 65C02 | CP/M-65 の再配置可能 `.COM` | [comrun_6502_guide.md](comrun_6502_guide.md) |
| Z80 | CP/M-80 の `.COM`（8080 のコードも Z80 の器で動作） | [comrun_z80_guide.md](comrun_z80_guide.md) |
| 68000 | sgcc フラット画像、OS-9/68K モジュール、CP/M-68K `.68K`、Human68k `.X` | [comrun_68000_guide.md](comrun_68000_guide.md) |

C コンパイラ **sgcc** とアセンブラ **sgas** の全機能は [sgcc_manual.md](sgcc_manual.md)・[sgas_manual.md](sgas_manual.md) にまとめています。

---

## 1. comrun の使い方

### 1.1 シェル・ファイラーから実行する

`comrun` は単体の SGX プログラム `S:/bin/comrun.sgx` としても、ファームウェアに埋め込んだ像としても使えます。S: 更新を適用してあれば、普通はシェルから次のように実行します。

```text
comrun hello.com
comrun --cpu=x86 hello.com arg1 arg2
run hello.com
A:/hello.com
A:/prog.68k
A:/prog.x
```

- 拡張子 `.com`・`.68k`・`.x` は、シェルが直接 `comrun` に渡します（`run` でも同じ）。
- ファイラーでは `.COM`・`.68K`・`.X`・`.OS9` を Enter で実行できます（終了後は実行時間を 29 行目に出して何かキーを待ち、戻ったあとも 29 行目に名前と時間を残します）。`.BIN` は CD-ROM イメージ用の拡張子で、68K フラット実行ファイルはファイラーからは起動しません（シェルの `comrun ファイル` か `RUN.CSH` で実行してください）。
- 組み込みの `comrun` は拡張子を問わないので、`.bin` や OS-9 モジュール（拡張子なし）も `comrun ファイル` で実行できます。
- `S:/bin/comrun.sgx` が無くても組み込みの comrun が動きます。単体の comrun は新しい版を試すときに使います。
- 引数はプログラムに渡されます（x86 は PSP のコマンド行と FCB 2 つ、6502 は CP/M-65 の pblock の FCB 2 つとコマンド行、68000 は OS ごとの形式。Z80 CP/M-80 のコマンド行はまだ渡しません）。

### 1.2 CPU の自動判別と指定

`--cpu` を省略すると `auto` になり、SGX ABI の `cpu_guess`（ABI 5.45 以降。5.47 で 68000 を追加）でファイルの中身から CPU を判別します。

```text
cpuguess A:/hello.com          # x86 / 6502 / z80 / 68000 / unknown を表示
comrun --cpu=x86 A:/hello.com  # 判別を上書きする
```

`comrun` の `--cpu=` には `auto`・`x86`（`8086`）・`6502`（`65c02`）・`z80`（`cpm80`）・`68000`（`m68000`/`m68k`/`68k`）を指定できます。判別は手掛かりによる推定なので、曖昧なバイナリや特殊なヘッダの場合は `--cpu=` で明示してください。

### 1.3 入出力・終了状態

- 画面出力は SGX API の `term_write`、エラーは `term_write_err`、入力は `stdin_read` を使います。シェルのパイプ・リダイレクト・バックグラウンドジョブにそのままつながります。
- 例: `echo HELLO | comrun echo.com > A:/out.txt`、`comrun prog.com | cat`
- 端末やファイラーから実行した場合、入力はキー入力になり、Enter・BS・ESC・Tab・Del を ASCII の制御コードへ直して渡します。
- リダイレクト・パイプ入力のときは、ゲストの入力エコーを抑えます。EOF は各環境の慣習に合わせて 0x1A などになります。
- ゲストの終了状態（x86 は `INT 21h AH=4Ch`、CP/M 系は BDOS 0、68000 は各形式の終了呼び出し）は comrun の終了状態としてシェルへ返ります。
- ロードに失敗したとき・未対応のファイルは終了状態 2、ESC などで止めたときは 130 です。
- 入力ファイルの最大は 1MB（0x100000）です。x86・6502・Z80 の `.COM` はそれぞれの番地空間の都合で最大 0xFD00 バイトです。

---

## 2. プログラムの作り方

### 2.1 C で書く（sgcc）

`sgnano` 実機の `A:/bin/sgcc.sgx`（外部ストレージの bin フォルダ。`A:/bin` は PATH に入っているので `sgcc` と名前で実行できます）、またはホストでビルドした sgcc を使います。代表的なコマンドは次のとおりです。

```text
sgcc --target=6502 --cpu=6502 hello.c -o hello.com
sgcc --target=x86 --cpu=8086 --fpu=none hello.c -o hello.com
sgcc --target=x86 --cpu=286 --fpu=287 fpu.c -o fpu.com
sgcc --target=z80 hello.c -o hello.com
sgcc --target=68000 hello.c -o hello.bin
sgcc --target=68000-human hello.c -o hello.x
sgcc --target=68000-cpm hello.c -o hello.68k
sgcc --target=68000-os9 hello.c -o hello.os9
```

出力の拡張子を省くと、ターゲットごとに `a.sgx`・`a.com`・`a.bin`・`a.x`・`a.68k`・`a.os9` になります。C のソースは単一ファイルで、プリプロセッサ（`#include`/`#define`/`#if`、可変引数マクロ、`##` など）と、組み込みの C99 標準ヘッダ 24 本に対応します。

### 2.2 アセンブリで書く（sgas）

```text
sgas --target=x86 --cpu=8086 --fpu=none hello.s -o hello.com
sgas --target=6502 --cpu=65c02 hello.s -o hello.com
sgas --target=z80 hello.s -o hello.com
sgas --target=68000 hello.s -o hello.bin
```

sgas は各 CPU の形式を直接出力します。M33 用（既定の `m33-sgx`）は `.sgx` を作り、`--raw` で生 Thumb-2 も出せます。68000 の sgas はヘッダのないフラットバイナリを作るので、OS 用の `.X`/`.68K`/OS-9 モジュールが必要な場合は sgcc の各ターゲットを使ってください。

### 2.3 make でまとめる

`A:/bin/make.sgx`（外部ストレージの bin フォルダ。`A:/bin` は PATH に入っているので `make` と名前で使え、既定の `CC` は `sgcc` です）は POSIX make 互換のビルドツールです。シェルやファイラーの上で、小さな C プログラムのビルドを自動化できます。

```text
CC = sgcc
CFLAGS = --target=6502 --cpu=6502

hello.com: hello.c
	$(CC) $(CFLAGS) hello.c -o hello.com
```

---

## 3. 共通の約束

### 3.1 テキスト出力

どの CPU の sgcc にも、次のランタイム関数が組み込まれています（利用者が同じ名前の関数を定義すればそちらが優先）。

| 関数 | 内容 |
|---|---|
| `putchar(int c)` | 1 文字を標準出力へ |
| `puts(const char *s)` | 文字列を出力し、改行（CR LF）を付ける |
| `putint(int v)` | 符号付き 10 進数を出力（68000 は 32 ビット、Z80/6502/x86 は 16 ビットの `int`） |
| `strlen` / `strcmp` / `strcpy` / `strncpy` | 文字列操作 |
| `memcpy` / `memset` / `memcmp` | メモリ操作 |
| `exit` / `abort` | 終了 |

x86 にはこのほか `printf`（`%c %s %d %u %x %X %o`、`l` 修飾つき）、`strlen` 系、`mem*` があります。M33 以外でも `float`/`double`/`long long`/`_Complex` と `printf` はソフトウェア実行時（`__sgcc_*`）で扱えます（サイズ上限に注意）。M33 の `.sgx` ではさらに `malloc`・ファイル I/O・`sprintf`・`setjmp` などを使えます（sgcc マニュアル参照）。

### 3.2 グラフィックブリッジ（sgnano 専用、`<gfx.h>`）

sgcc の 4 CPU（x86・6502・Z80・68000 フラット）には、sgnano の画面に描くための共通関数 `<gfx.h>` が組み込まれています。comrun が各 CPU の未使用の割り込み/BDOS 番号を受け、SGX API でモード 7（320x200x8、テキストなし）のビットマップへ描きます。m33-sgx（既定ターゲット）では同じ `<gfx.h>` を SGX API の関数ポインタで直接実行し、実機の RP2350 上でネイティブに描きます。

```c
#include <stdio.h>
#include <gfx.h>

int main(void) {
    int i;
    if (gfx_open() != 0) { puts("open failed"); return 1; }
    for (i = 0; i < 64; i++)
        gfx_palette(i, (i & 3) * 85, ((i >> 2) & 3) * 85, ((i >> 4) & 3) * 85);
    gfx_clear(0);
    gfx_fill_rect(100, 50, 120, 100, 1);
    gfx_line(0, 0, 319, 199, 2);
    gfx_pixel(160, 100, 3);
    gfx_present();
    printf("checksum=%08lx\n", gfx_checksum());
    gfx_key();
    return 0;
}
```

| 関数 | 内容 |
|---|---|
| `int gfx_open(void)` | モード 7（320x200x8）を開く。成功で 0、失敗で 0xFFFFFFFF |
| `void gfx_clear(int color)` | 画面全体をパレット番号 `color` で埋める |
| `void gfx_pixel(int x, int y, int color)` | 点を描く（範囲外は無視） |
| `void gfx_line(int x0, int y0, int x1, int y1, int color)` | 線分を描く |
| `void gfx_fill_rect(int x, int y, int w, int h, int color)` | 矩形を塗る |
| `void gfx_palette(int index, int r, int g, int b)` | パレット `index`（0〜255）に RGB（各 0〜255）を設定 |
| `void gfx_present(void)` | ビットマップを表示面へ転送（`bm_flush`） |
| `unsigned long gfx_ms(void)` | 起動からの経過ミリ秒（32 ビット） |
| `int gfx_key(void)` | 1 文字待つ。EOF・停止時は -1 |
| `unsigned long gfx_checksum(void)` | 画面 64,000 バイトの FNV-1a 32 ビット |

- 色は 8 ビットのパレット番号です。`gfx_open` は最初に 256 色の既定パレットを設定します（下位 2 ビットが青、次の 3 ビットが緑、上位 3 ビットが赤になる 8x8x4 の階調）。
- `gfx_ms` と `gfx_checksum` は、16 ビット CPU でも 32 ビット値を得られるよう、内部で下位/上位を続けて呼び出します。利用者は 32 ビットの `unsigned long` としてそのまま扱えます。
- **非フラットの 68000（OS-9・CP/M-68K・Human68k）では `gfx_*` を使えません**（コンパイル時にエラー）。グラフィックブリッジは comrun 上でのみ有効で、実機の同じ CPU やほかのエミュレータでは動きません。
- ホストの `comrun` の試し（`scripts/host_cpu/comrun_host.c`）には疑似ビットマップ・疑似 `ms` があり、画面なしで同じ API を試せます。

### 3.3 共通ベンチマーク（`crossbench`）

4 CPU で同じ処理を動かし、正しさと速度の目安を比べるためのプログラムが `apps/crossbench/` にあります（S: には入っていません。開発用のソース）。

- **テキスト版** `crossbench.c`: エラトステネスの篩（2000 まで、303 個・合計 0x43A3A）、挿入ソート（96 個、hash 0x174B4345）、文字列・メモリの自己検査、CRC32 の計算。45 行・CR LF・80 桁以内・ANSI 制御文字なしで、最後に `RESULT PASS` と CRC32 `0xF483035C` を出します。
- **グラフィック版** `crossbench_gfx.c`: 320x200x8 に 80x50 の整数プラズマ（4000 矩形）を描き、直線 64 本・矩形 20 個・点 128 個を重ねます。画面チェックサムはプラズマ `0xAE352705`、図形後 `0x1071CC87`。最後に `RESULT PASS` を出します（sgnano 専用）。
- 追加で M33（`--target=m33-sgx`）のテキスト版 `CROSSM33.SGX` とグラフィック版 `GFXM33.SGX` も QEMU（mps2-an505）のローダーで確認します（`test_crossbench.py` は 75 OK）。
- ホストでビルドと実行をまとめて試すには `python3 scripts/test_crossbench.py` を実行します。`--out DIR` を付けると、実機へ送る実行ファイル（`CROSS86.COM`・`CROSS65.COM`・`CROSS80.COM`・`CROSS68.BIN`・`CROSS68H.X`・`CROSS68C.68K`・`CROSS68O.OS9`・`CROSSM33.SGX`、グラフィック版の `GFX86.COM` などと `GFXM33.SGX`）を残します。

---

## 4. 制限と注意

- **ファイル I/O はまだほとんどありません**。x86 の DOS ファイル呼び出し（AH=3C/3D など）、CP/M-65 のファイル BDOS、CP/M-80 のファイル BDOS、OS-9 の `I$Open`/`I$Create` は未実装または失敗を返します。ファイルは comrun の外（ホスト側）で用意し、プログラムには標準入出力で渡してください。
- 各 CPU のコマンドライン引数・`argc`/`argv` の扱いは形式ごとに異なります。CP/M-65 と x86 は PSP/pblock へは渡しますが、sgcc の `main(int argc, char **argv)` はまだ `argc=0`/`argv=NULL` です（68000 も同じ）。
- 68000 の CPU コアは割り込み・例外・タイミングを簡略化しています。実物の OS（OS-9、CP/M-68K、X68000 の Human68k）上での実行は確認していません。
- グラフィックブリッジは sgnano 専用です。エミュレーターや他機種では同じ `gfx_*` は動きません（M33 は sgnano の SGX API、x86/6502/Z80/68000 は comrun のブリッジを使います）。
- Z80 の実機（CP/M-80）向け生成物・実行は、ホストの模擬 CP/M-80 ランナーと comrun で確認しています。
- 実行速度は CPU コアの実装によります。68000 はサイクル数が粗いので、`gfx_ms` の値はベンチマークの目安として使ってください。

## 5. 関連資料

- 各 CPU のガイド: [x86](comrun_x86_guide.md) / [6502](comrun_6502_guide.md) / [Z80](comrun_z80_guide.md) / [68000](comrun_68000_guide.md)
- [sgcc_manual.md](sgcc_manual.md) / [sgas_manual.md](sgas_manual.md)
- 実装の記録: `docs/notes/comrun.md`、`docs/notes/cpu_68000.md`、`docs/notes/sgcc_x86.md`、`docs/notes/sgcc_6502.md`、`docs/notes/sgcc_z80.md`、`docs/notes/sgcc_68000.md`、`docs/notes/sgas_x86.md`、`docs/notes/sgas_6502.md`、`docs/notes/sgas_z80.md`、`docs/notes/sgas_68000.md`
- マニュアル: `man comrun`, `man sgcc`, `man sgas`, `man cpuguess`
