# Z80（CP/M-80）プログラミングガイド

対象: sgnano α3 パッチ 2（`alpha3-2026.12.2`、SGX ABI 5.47）の `comrun` / `sgcc --target=z80` / `sgas --target=z80` / 作成日: 2026-12-16

本書は sgnano の CPU エミュレーション実行環境 **comrun** で Zilog Z80 の CP/M-80 プログラムを動かすためのガイドです。共通の使い方は [comrun_guide.md](comrun_guide.md) を参照してください。

---

## 1. 実行環境の概要

- 形式は **CP/M-80 の `.COM`**（ヘッダなし、0x0100 から始まるフラットなバイナリ）です。ファイルは 0x0100 に読み込まれ、SP=0xFD00、PC=0x0100 から実行します。
- 8080 のコードも Z80 の器（`cpu_z80.c`）でそのまま動きます。
- 最大ファイル長は 0xFD00 バイトです。ファイルが短すぎる・大きすぎる場合はロードエラー（終了状態 2）になります。
- 標準入出力は comrun のパイプ・リダイレクトに接続されます。`CALL 5`（0x0005）が BDOS の入口として止められ、comrun が処理して戻り先へ戻します。

---

## 2. C で書く（sgcc）

```text
sgcc --target=z80 --cpu=z80 hello.c -o hello.com
sgcc --target=cpm80 hello.c -o hello.com
```

- `--target=z80` の別名は `cpm80`・`cpm-z80`・`cpm80-z80`。
- `--cpu` は `z80`（既定）。`z180`/`hd64180` は将来対応のエラーです。
- 出力名を省くと `a.com`。出力は CP/M-80 の `.COM`（0x0100 の `JP __start` から始まり、ヘッダや再配置表なし）です。
- プリプロセッサ定義: `__SGCC_Z80__`・`__Z80__`・`__CPM80__`・`__SGCC_CPM80__`・`__SIZEOF_INT__=2`・`__SIZEOF_LONG__=4`・`__SIZEOF_POINTER__=2`・`__CHAR_UNSIGNED__=1`。

### 2.1 データモデルとメモリ配置

| 項目 | 値 |
|---|---|
| `char` | 8 ビット（符号なし） |
| `int` / ポインタ | 16 ビット |
| `long` | 32 ビット |
| エンディアン | リトル |
| 0x0100 | `JP __start` |
| 0x0103〜0x0122 | 32 バイトの固定作業場（ZP_SP/FP/PTR/RES/OP/TMP など） |
| 0x0123 以降 | 起動コード・関数・ランタイム・グローバル変数・文字列 |
| 末尾 | ソフトウェアスタック 1024 バイト + ハードウェアスタック 1024 バイト |

- 式の結果はゼロページの作業場（RES）、二項演算の左辺は OP、局所変数と引数はソフトウェアスタック（FP 相対）に置きます。
- 引数は右から左へソフトウェアスタックへ積み、呼ぶ側が片づけ、戻り値は RES に残します。
- 関数は古い FP をソフトウェアスタックへ退避して局所領域を確保し、エピローグで戻します。
- 条件分岐は `JP cc,nn`（絶対番地）で出し、相対分岐の範囲を気にしなくてよいようにします。比較は `__z80_cmp`、乗除算・シフト・`memcpy` は必要に応じてランタイム補助を出します。
- プログラムの終端は 0xFE00 以下（ファイルは 0xFD00 バイトまで）に収める必要があります。

### 2.2 組み込みランタイム

`putchar`・`puts`（文字列と CR LF）・`putint`（符号付き 10 進）・`exit`/`abort`（BDOS 0）・`strlen`・`strcmp`・`strcpy`・`strncpy`・`memcpy`・`memset`・`memcmp` を内蔵します。利用者が同じ名前の関数を定義すれば内蔵は出ません。BDOS は `LD E,A; LD C,機能番号; CALL 5` で呼びます。

**未対応**: `argc`/`argv`（CP/M-80 のコマンド行 0x0080 はまだ渡しません）、`malloc`/`calloc`/`realloc` の実体（0 を返すだけ）、ファイル I/O、Z180/HD64180。`float`/`double`/`long long`/`_Complex` と `printf` はソフトウェア実行時（`__sgcc_*`）をリンク時に加えて扱えますが、0xFD00 バイト以内に収める必要があります。

### 2.3 例

```c
#include <stdio.h>
void putint(int);

int main(void) {
    int i, s = 0;
    puts("Hello from CP/M-80");
    for (i = 1; i <= 10; i++) s += i;
    putint(s);
    putchar('\n');
    return 0;
}
```

```text
sgcc --target=z80 --cpu=z80 hello.c -o hello.com
comrun hello.com
```

---

## 3. アセンブリで書く（sgas）

```text
sgas --target=z80 --cpu=z80 hello.s -o hello.com
sgas --target=z80 --raw hello.s -o hello.bin
```

- 既定の出力は CP/M-80 `.COM`（起点 0x100、ヘッダなし、既定名 `<input>.com`）。`--raw` は起点 0 のフラットな `.bin`（既定名 `<input>.bin`）。
- コメントは `;`、ラベルは `name:`、現在地は `$`。シンボルは大文字小文字を区別し、ニーモニック・レジスタ・条件名は区別しません。
- 数値は 10 進、`0x`、`$hex`、`%binary`、`0b`、`0o`、末尾 `h`（`0FFh`）、文字リテラル `'A'`。式は `+ - * / % & | ^ << >>`、単項 `- ~`、括弧、シンボル差 `msgend-msg`。
- 命令は公式 Z80（基本・CB・DD/FD・ED・DDCB/FDCB）と、IXH/IXL/IYH/IYL・SLL、`IN r,(C)`/`IN (C)`/`IN F,(C)`、`OUT (C),r`/`OUT (C),0`、条件 JP/CALL/RET/JR、RST、IM 0/1/2、ブロック命令、`EX AF,AF'` など。非公式を含む幅広い Z80 命令を組み立てられます。
- ディレクティブ: `.org`/`org`、`.equ`/`=`/`NAME equ`/`NAME set`、`.byte`/`db`/`.defb`、`.word`/`dw`/`.defw`、`.ascii`/`.asciiz`/`.asciz`/`.string`/`.defm`、`.fill`/`.space`/`.skip`/`.zero`/`.resb`/`ds`/`.defs`、`.align`/`.balign`/`.p2align`、`.text` などのセクション指定（無視）、`END`。
- CP/M-80 モードの `.org` は 0x100 以上でなければエラーです。`--raw` の先頭 `.org` は起点を変え、途中の `.org` は 0 で埋めます。

```asm
    org 0x0100
start:
    ld c, 9
    ld de, msg
    call 5
    ld c, 0
    call 5
msg:
    db "HELLO CP/M-80", 13, 10, '$'
```

---

## 4. comrun の CP/M-80 環境

comrun が処理する BDOS は次のとおりです（`C` に関番号、`DE` に引数、結果は `A`。グラフィックブリッジだけ `HL`）。

| 関数 | 内容 |
|---|---|
| 0 | 終了（終了状態 0） |
| 1 | 文字入力（エコーあり。パイプ/リダイレクト時はなし） |
| 2 | 1 文字出力（E） |
| 6 | 直接入出力（E=FFh で入力待ちなし、E=FEh で入力、それ以外は出力） |
| 9 | `$` 終端文字列を出力（DE） |
| 10 | 行入力（DE のバッファ） |
| 11 | 入力の有無（A=FFh あり / 00h なし） |
| 12 | 版の取得（A=0x22、B=0） |
| 13 / 14 / 26 / 32 / 37 | 成功（0）を返す |
| 25 | 現在のドライブ（A=0、A:） |

- それ以外の BDOS（ファイルのオープン・読み書き・削除など）は未実装で、既定では 0 を返します。
- コマンドライン（0x0080 の TAIL）と `argc`/`argv` はまだ渡していません。標準入力のパイプ/リダイレクトでは、関数 1 の入力エコーを抑えます（EOF は 0x1A）。
- Z80 のエミュレーションは 64KB のページ表付きメモリで、停止番地 0x0005 を BDOS の入口に使います。

### 4.1 グラフィックブリッジ（`<gfx.h>`）

Z80 は `CALL 5` の `C = 0x60 + op` でグラフィックブリッジを呼びます（`<gfx.h>` が自動で行います）。`DE` に 5 つの 16 ビット little-endian 引数を並べ、結果は `HL` です。画面は 320x200x8 のモード 7 で、関数と引数の意味は [comrun_guide.md](comrun_guide.md) の 3.2 節を参照してください。

```c
#include <stdio.h>
#include <gfx.h>
int main(void) {
    int i;
    if (gfx_open() != 0) return 1;
    gfx_clear(0);
    for (i = 0; i < 32; i++)
        gfx_line(i * 10, 0, 319 - i * 10, 199, i);
    gfx_present();
    printf("%08lx\n", gfx_checksum());
    return 0;
}
```

---

## 5. 制限と注意

- 実機の CP/M-80 環境や実物の Z80 チップでの実行は未確認です。ホストの模擬 CP/M-80 ランナー（`scripts/host_cpu/run_cpm80.c`）と comrun で確認しています。
- Z180/HD64180 の追加命令、CP/M 3 の拡張、ファイル I/O、コマンドライン引数は将来の課題です。`float`/`double`/`long long`/`_Complex` と `printf` はソフトウェア実行時で扱えますが、サイズ上限に注意してください。
- 出力は最大 0xFD00 バイト（0x0100〜0xFE00 の範囲）です。大きな配列を持つプログラムは TPA に収まるか確認してください。

## 6. 関連資料

- `docs/notes/sgcc_z80.md`、`docs/notes/sgas_z80.md`、`docs/notes/comrun.md`、`docs/notes/cpu_z80.md`、`docs/notes/z80_variants.md`
- `docs/sgcc_manual.md`、`docs/sgas_manual.md`、`docs/comrun_guide.md`
- `man comrun`, `man sgcc`, `man sgas`, `man cpuguess`
