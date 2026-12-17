# 6502 / 65C02（CP/M-65）プログラミングガイド

対象: sgnano α3 パッチ 2 (`alpha3-2026.12.2`、SGX ABI 5.47) の `comrun` / `sgcc --target=6502` / `sgas --target=6502` / 作成日: 2026-12-16

本書は sgnano の CPU エミュレーション実行環境 **comrun** で MOS 6502 / 65C02 の CP/M-65 プログラムを動かすためのガイドです。共通の使い方は [comrun_guide.md](comrun_guide.md) を参照してください。

---

## 1. 実行環境の概要

- 形式は **CP/M-65 の再配置可能 `.COM`** です。ヘッダ 7 バイトの先頭に、ゼロページ使用バイト数（32）、TPA ページ数、再配置表の位置、`4C 00 00`（BDOS 入口への JMP）を持ちます。
- comrun は `.COM` を 0x0200（ページ 2）に読み、2 本の 4 ビット再配置表を適用し、165 バイトの pblock（FCB 2 つとコマンド行）を再配置表の位置に置きます。header+4 の JMP を 0xFF00 の BDOS 入口へ向け、入口（オフセット 7）から実行します。
- CPU は `cpu6502.c` を **65C02 互換モード**（`is_65c02 = true`）で動かします。公式の NMOS 6502 命令はそのまま、65C02 の追加命令（`STZ`・`BRA`・`PHX/PLX/PHY/PLY`・`INC A/DEC A`・`TSB/TRB`・`BIT #imm/zp,x/abs,x`・`(zp)` モードの ALU/STA/LDA・`JMP (abs,X)`）も実行できます。非公開命令は NMOS のものだけです。
- スタックはハードウェアスタックを 0xFD から下へ、pblock は再配置表の位置に置きます。
- 最大ファイル長は 0xFD00 バイトです。ファイルが大きすぎる・ヘッダが壊れているなどでロードできないときは終了状態 2 です。

---

## 2. C で書く（sgcc）

```text
sgcc --target=6502 --cpu=6502 hello.c -o hello.com
sgcc --target=6502 --cpu=65c02 hello.c -o hello.com
sgcc --target=cpm65 --cpu=65c02 hello.c -o hello.com
```

- `--target=6502` の別名は `cpm65`・`cpm65-6502`・`6502-cpm65`。
- `--cpu` は `6502`（既定）または `65c02`。`65816`/`65c816` は将来対応のエラーです。`--target=65c02` という別名はありません。
- 出力名を省くと `a.com`。出力は CP/M-65 の再配置可能 `.COM` です。
- プリプロセッサ定義: `__SGCC_6502__`・`__6502__`・`__CPM65__`・`__SGCC_CPM65__`・`__SIZEOF_INT__=2`・`__SIZEOF_LONG__=4`・`__SIZEOF_POINTER__=2`・`__CHAR_UNSIGNED__=1`、`--cpu=65c02` では `__SGCC_CPU_65C02__`・`__65C02__`。

### 2.1 データモデルと呼び出し規約

| 項目 | 値 |
|---|---|
| `char` | 8 ビット（符号なし） |
| `int` / ポインタ | 16 ビット |
| `long` | 32 ビット |
| エンディアン | リトル |
| ゼロページ作業場 | 32 バイト（0x00〜0x1F、`--cpu` 等で `.zp` の下駄は 0 が既定） |
| 引数 | 右から左へソフトウェアスタックへ積み、呼ぶ側が片づける |
| 戻り値 | ゼロページの作業場（RES）経由 |
| 局所変数 | ソフトウェアスタック（FP からの相対） |

- 式の結果はゼロページの RES、左辺・比較の左は OP。演算の途中の値はハードウェアスタック（PHA/PLA）に退避します。
- 関数の呼び出しは右から左へソフトウェアスタックへ積み、呼ばれた側が FP（フレームポインタ）を退避して局所領域を確保します。関数の戻り値は RES 経由で呼び手へ渡されます。
- 条件分岐は 6502 の短い分岐の届く範囲に収まるよう「逆の短い分岐 +3; `JMP abs`」を使います。
- 比較・乗除算・シフトはランタイム補助を使い、65C02 ではゼロページの 0 クリアに `STZ` を使います。

### 2.2 組み込みランタイム

`putchar`・`puts`（文字列と CR LF）・`putint`（符号付き 10 進）・`exit`/`abort`・`strlen`・`strcmp`・`strcpy`・`strncpy`・`memcpy`・`memset`・`memcmp` を内蔵します。利用者が同じ名前の関数を定義すれば内蔵は出ません。

**未対応**: `argc`/`argv` の読み取り（pblock は置きますが `main` には 0/NULL が渡る）、`malloc`/`calloc`/`realloc` の実体（0 を返すだけ）、ファイル I/O、65816。`float`/`double`/`long long`/`_Complex` と `printf` はソフトウェア実行時（`__sgcc_*`）をリンク時に加えて扱えますが、コード生成と実行時を含めて 0xFD00 バイト・253 ページに収める必要があります。

### 2.3 例

```c
#include <stdio.h>
#include <string.h>
void putint(int);

int main(void) {
    char buf[16];
    strcpy(buf, "6502 OK");
    puts(buf);
    putint(-1234);
    putchar('\n');
    return 0;
}
```

```text
sgcc --target=6502 --cpu=6502 hello.c -o hello.com
comrun hello.com
```

---

## 3. アセンブリで書く（sgas）

```text
sgas --target=6502 --cpu=6502 hello.s -o hello.com
sgas --target=6502 --cpu=65c02 hello.s -o hello.com
sgas --target=6502 --raw hello.s -o hello.bin
```

- `--target=6502` の別名は `m6502`・`cpm65`・`cpm65-6502`。`--cpu` は `6502`（既定）または `65c02`（別名 `w65c02`・`cmos6502`・`65sc02`）。65816/65C816 はエラーです。
- 出力は既定で CP/M-65 の再配置可能 `.COM`（既定名 `<input>.com`、入口はオフセット 7）。`--raw` はヘッダも再配置表もないフラットな `.bin`（既定名 `<input>.bin`、起点 0）。
- 命令は公式 NMOS 6502 の 151 種すべてと、65C02 の追加 27 種（`TSB`/`TRB`、`STZ`、`INC A`/`DEC A`、`BIT #imm`/`BIT zp,x`/`BIT abs,x`、`PHX`/`PLX`/`PHY`/`PLY`、`BRA`、`JMP (abs,X)`、`(zp)` モードの ALU/`STA`/`LDA`/`CMP`/`SBC`）。`WAI`/`STP` は未対応です。
- ゼロページ/絶対の選択は、定数 0..255 か `.zp` シンボルならゼロページ形（2 バイト）、テキストラベルはオフセットが 256 未満でも絶対形（3 バイト、上位バイト再配置）です。
- 分岐は既定で `.expand 1`。範囲外の `Bcc` は「反対の Bcc +3; JMP abs」の 5 バイト、`BRA` は `JMP abs` の 3 バイトに広がります。`.expand 0` は短い形だけで範囲外はエラーです。
- ディレクティブ: `.zp NAME, size`、`.bss NAME, size`、`.byte`/`.db`、`.word`/`.dw`、`.ascii`/`.asciiz`/`.asciz`/`.string`、`.fill`/`.space`/`.skip`/`.zero`/`.resb`、`.align`/`.balign`/`.p2align`、`.org`、`* = addr`、`.equ`/`=`/`equ`、`.expand 0|1`、`.label expr`。`.text` などのセクション指定は無視されます。`.include`・`.macro`・条件アセンブル・数値ローカルラベルは未対応です。
- `__bdos` は番地 4 のラベルとして定義されます（`jsr __bdos` で BDOS を呼べます）。BDOS は function 番号を `Y`、引数を `A`（下位）/`X`（上位）で渡します。
- `--raw` の `.org` は絶対番地で、先頭の `.org` で起点を変え、途中の `.org` は 0 埋めします。`.bss` はテキスト末尾の後ろに置かれます。

```asm
start:
    lda #<msg         ; CP/M-65: function number in Y, argument in A/X
    ldx #>msg
    ldy #$09          ; BDOS 9: print string terminated by '$'
    jsr __bdos
    ldy #$00          ; BDOS 0: exit
    jsr __bdos
msg:
    .ascii "HELLO 6502"
    .byte 13, 10, '$'
```

---

## 4. comrun の CP/M-65 環境

comrun が処理する BDOS 関数は次のとおりです（`Y` に関番号、`A/X` に引数、必要ならゼロページの作業場を使用）。

| 関数 | 内容 |
|---|---|
| 0 | 終了（終了状態 0） |
| 1 | 文字入力（エコーあり。パイプ/リダイレクト時はなし） |
| 2 | 1 文字出力（A） |
| 6 | 直接入出力（X=FFh で入力待ちなし、X=FDh で入力、それ以外は出力） |
| 9 | `$` 終端文字列を出力 |
| 10 | 行入力（バッファの先頭に最大長、2 バイト目に実際の長さ） |
| 11 | 入力の有無（A=FFh あり / 00h なし） |
| 12 | 版の取得（A=0x22、X=0xF0） |
| 13 / 14 / 26 / 32 / 37 | 成功（0）を返す |
| 25 | 現在のドライブ（A=0、A:） |
| 38 | 成功（A=0、X=0） |

- それ以外の BDOS 関数（ファイルのオープン・読み書き・検索など）は未実装で、既定では 0 を返します。ファイル I/O はまだできません。
- pblock は header+4 の再配置表の位置に置かれ、コマンドライン引数が FCB 2 つとコマンド行へ入ります。ただし sgcc の `argc`/`argv` はまだ pblock を読みません。
- 標準入力がリダイレクト・パイプのときは、関数 1・10 の入力エコーを抑えます。EOF は 0x1A を返します。

### 4.1 グラフィックブリッジ（`<gfx.h>`）

6502 は BDOS の `Y = 0x60 + op` でグラフィックブリッジを呼びます（`<gfx.h>` の関数が自動で行います）。`A/X` に 5 つの 16 ビット little-endian 引数を並べます。320x200x8 のモード 7 画面で、関数の一覧と意味は [comrun_guide.md](comrun_guide.md) の 3.2 節を参照してください。68000 を含む 4 CPU で同じ `gfx_*` を使えます（6502 では 16 ビットの `int` で座標・色・結果を扱います）。

```c
#include <stdio.h>
#include <gfx.h>
int main(void) {
    int i;
    if (gfx_open() != 0) return 1;
    gfx_clear(0);
    for (i = 0; i < 20; i++)
        gfx_fill_rect(i * 8, i * 4, 24, 12, i);
    gfx_present();
    printf("%08lx\n", gfx_checksum());
    return 0;
}
```

---

## 5. 制限と注意

- `WAI`/`STP` と 65816/65C816 は未対応です。65C02 の追加命令は実機の CP/M-65 と同じく公式のものだけを使えます。
- コード量が多いプログラムは 0xFD00 バイトや TPA のページ数（最大 253 ページ）に収まらないことがあります。大きな配列は `.bss` に、文字列は `.rodata` に置いてください。
- 実機の 6502/65C02 チップや実物の CP/M-65 環境での実行は未確認です。ホストの模擬 CP/M-65 ローダー（`scripts/host_cpu/run_cpm65.c`）と実機 comrun で確認しています。
- ファイル I/O、`argc`/`argv` の読み取りは将来の課題です。`float`/`double`/`long long`/`_Complex` と `printf` はソフトウェア実行時で扱えますが、サイズ上限に注意してください。

## 6. 関連資料

- `docs/notes/sgcc_6502.md`、`docs/notes/sgas_6502.md`、`docs/notes/comrun.md`、`docs/notes/cpu_emulation_patch2.md`
- `docs/sgcc_manual.md`、`docs/sgas_manual.md`、`docs/comrun_guide.md`
- `man comrun`, `man sgcc`, `man sgas`, `man cpuguess`
