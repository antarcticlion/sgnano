# x86（MS-DOS .COM）プログラミングガイド

対象: sgnano α3 パッチ 2（`alpha3-2026.12.2`、SGX ABI 5.47）の `comrun` / `sgcc --target=x86` / `sgas --target=x86` / `pcemu` / 作成日: 2026-12-16

本書は sgnano の CPU エミュレーション実行環境 **comrun** で x86 の MS-DOS `.COM` プログラムを動かすためのガイドです。共通の使い方は [comrun_guide.md](comrun_guide.md) を参照してください。

---

## 1. 実行環境の概要

- 形式は **16 ビット MS-DOS の `.COM`** だけです（`.EXE`/MZ、NE、PE には未対応）。
- comrun は `.COM` を 0x100 に読み込み、PSP（先頭の `INT 20h`、FCB 2 つ、0x80 のコマンド行）を作り、16 ビット実アドレスモードで実行します。
- CPU モデルは `cpu386.c` の **486DX**（x87 あり）ですが、**sgcc と sgas が生成するコードは 8086/186/286 + 8087/287 の範囲**です。新しい命令を使いたい場合は手書きアセンブリで comrun の CPU モデルに合わせることもできますが、実物の 8086/286 では動作しません。
- セグメントは CS=DS=ES=SS=0x1000（64KB の `.COM` 空間）で、SP=0xFFFE から始まります。最大ファイル長は 0xFD00 バイトです。
- 画面出力・入力は comrun の標準入出力に接続され、シェルのパイプ・リダイレクトと組み合わせられます。

---

## 2. C で書く（sgcc）

```text
sgcc --target=x86 --cpu=8086 --fpu=none hello.c -o hello.com
sgcc --target=x86 --cpu=186  --fpu=none hello.c -o hello.com
sgcc --target=x86 --cpu=286  --fpu=287  fpu.c   -o fpu.com
```

- `--cpu` は `8086`（既定）、`186`、`286`。`--cpu` を省くと 8086 向けの命令だけを生成します。
- `--fpu` は `none`（既定）、`8087`、`287`。`on`/`yes`/`1`/`87` は CPU に合わせます（286 なら 287、それ以外は 8087）。`--fpu=none` の `float`/`double` はソフトウェア実行時（`__sgcc_*`）で扱います（`--fpu` 指定時は x87 命令）。
- 出力名を省くと `a.com` です。ファイルの先頭が `0x100` に対応します。

### 2.1 データモデルと呼び出し規約

| 項目 | 値 |
|---|---|
| メモリモデル | スモール（1 セグメント、near 16 ビットポインタ） |
| `char` | 8 ビット（符号なし） |
| `short` / `int` | 16 ビット |
| `long` | 32 ビット |
| ポインタ | 16 ビット |
| エンディアン | リトル |
| `main` | `int main(void)`（`argc=0`、`argv=NULL`） |
| 引数 | 右から左へスタックへ積み、呼ばれた側が `BP` の枠へ写す。呼ぶ側が片づける |
| 戻り値 | 16 ビットは `AX`、32 ビットは `DX:AX`、浮動小数点は x87 `ST0` |
| 保存 | `BP`/`SP` 以外のレジスタは呼び出しで壊れてよい |

起動時に `DS=CS`・`ES=CS` にし、`.bss` を `REP STOSW` で 0 にします。終了は `INT 21h AH=4Ch` です。

### 2.2 組み込みランタイムと標準ヘッダ

`<stdio.h>`・`<stdlib.h>`・`<string.h>`・`<stdint.h>`・`<stdbool.h>`・`<stddef.h>`・`<limits.h>`・`<ctype.h>`・`<assert.h>`・`<stdarg.h>`・`<math.h>` などの組み込みヘッダが使えます（C99 標準ヘッダ 24 本すべて。x86 の `<stdio.h>` は `.COM` のサイズを抑えるため宣言と実行時組み込みの範囲です）。

- `putchar`・`puts`・`putint`・`printf`（`%c %s %d %u %x %X %o`、`l` 修飾）
- `strlen`・`strcmp`・`strcpy`・`strncpy`・`memcpy`・`memset`・`memcmp`
- `exit`・`abort`
- `stdin`/`stdout`/`stderr`/`errno` は bss の箱

**未実装・制限**: `malloc`/`calloc`/`realloc` の実体（0 を返すスタブ）、`fopen` などのファイル I/O、`argc`/`argv` の実値、DOS `.EXE`/NE/PE、386 以降の命令。`float`/`double`/`long long`/`_Complex` と `printf` の浮動小数点はソフトウェア実行時（`__sgcc_*`）で扱えますが、プログラムは `.COM` の上限（60KB 弱）に収める必要があります。

### 2.3 例

```c
#include <stdio.h>

int main(void) {
    puts("Hello from x86 DOS .COM");
    printf("sum=%d hex=%04X\n", 1 + 2 + 3, 0xBEEF);
    return 0;
}
```

```text
sgcc --target=x86 --cpu=8086 --fpu=none hello.c -o hello.com
comrun hello.com
```

---

## 3. アセンブリで書く（sgas）

```text
sgas --target=x86 --cpu=8086 --fpu=none hello.s -o hello.com
sgas --target=x86 --cpu=286 --fpu=287 fpu.s -o fpu.com
sgas --target=x86 --raw hello.s -o hello.bin
```

- 構文は **16 ビット Intel 構文**（GNU as の `.intel_syntax noprefix` 風）。ニーモニック・レジスタ・サイズ修飾子は大文字小文字を区別しません。
- 裸のシンボルはメモリ参照です（`mov ax, sym` は `[sym]` から読む）。番地の即値は `offset sym` と書きます。
- ラベルは `name:`、数値ローカルラベルは `1:` と `1f`/`1b`。コメントは `;`・`#`・`//`。
- ディレクティブ: `.org`（先頭なら起点変更、途中なら 0 埋め）、`.equ`/`.set`/`.equiv`、`db`/`dw`/`dd`/`dq`、`.ascii`/`.asciz`、`.space`/`.skip`/`.zero`/`resb`/`resw`/`resd`、`.align`/`.balign`/`.p2align`。
- 命令: 8086 の整数命令。`--cpu=186` で 186 の命令（`push imm`、`imul r,r[,imm]`、`C0/C1` 即値シフト、`pusha/popa`、`enter/leave` など）、`--cpu=286` で 286 の保護モード系命令。32 ビットレジスタと 386 以降の命令はエラーです。
- x87: `--fpu=8087`/`287` のときだけ使用可。`--fpu=none` では FPU 命令はエラー。`fsetpm` は 287 のみ。387 以降の `fsin`/`fcos` などはエラーです。
- 条件分岐は自動で広がります（`jcc` は範囲外で「逆の短い Jcc +3; JMP rel16」の 5 バイト、`jmp` は `E9 rel16`）。`loop`/`jcxz` と `short` 明示は短い形だけです。
- x86 の `.macro`/`.endm` と再配置可能オブジェクト、DOS `.EXE` は未対応です。

```asm
    mov ah, 09h
    mov dx, offset msg
    int 21h
    mov ax, 4C00h
    int 21h
msg:
    db "HELLO X86", 13, 10, '$'
```

```text
sgas --target=x86 --cpu=8086 --fpu=none hello.s -o hello.com
comrun hello.com
```

---

## 4. comrun の x86 実行環境

### 4.1 DOS の呼び出し（INT 21h）

comrun が処理する `INT 21h` の主な機能です。

| AH | 内容 |
|---|---|
| 00h | 終了（終了状態 0） |
| 01h | 文字入力（エコーあり。パイプ/リダイレクト時はエコーなし） |
| 02h | 1 文字出力（DL） |
| 06h | 直接入出力（DL=FFh で入力待ちしない、それ以外は出力） |
| 07h / 08h | 文字入力（エコーなし） |
| 09h | `$` 終端文字列を出力（DS:DX） |
| 0Ah | 行入力（DS:DX のバッファ） |
| 0Bh | 入力の有無（AL=FFh あり / 00h なし） |
| 0Ch | 入力バッファを捨てて AL の機能を実行 |
| 0Eh | 現在のドライブ（AL=1） |
| 19h | 既定ドライブ（AL=0、A:） |
| 1Ah | 転送領域の設定（何もしない） |
| 25h / 35h | 割り込みベクタの設定 / 取得 |
| 2Ah / 2Ch | 日付 / 時刻（2Ah は 2026-12-15 火曜、2Ch は `ms` から計算） |
| 30h | DOS の版（5.0） |
| 3Fh | 読む（BX=0 の標準入力だけ。それ以外はエラー 6） |
| 40h | 書く（BX=1 の標準出力・BX=2 の標準エラーだけ。それ以外はエラー 6） |
| 4Ah | メモリの大きさ変更（成功） |
| 4Ch | 終了（AL が終了状態） |

`INT 20h` も終了（状態 0）です。それ以外の DOS 機能（ファイルのオープン・作成・読み書きなど）は CF=1、AX=1 のエラーを返します。PSP の先頭には `CD 20`、0x5C/0x6C に FCB 2 つ、0x80 にコマンド行の長さ、0x81 からコマンド行があります。

### 4.2 グラフィックブリッジ（`<gfx.h>`）

x86 は `INT 21h` の `AH = 0x60 + op` で comrun のグラフィックブリッジを呼びます（`<gfx.h>` の関数を使えば自動でこの呼び出しになります）。`DS:BX` に 5 つの 16 ビット little-endian 引数を並べます。グラフィックスの詳細は [comrun_guide.md](comrun_guide.md) の 3.2 節を参照してください。

```c
#include <gfx.h>
int main(void) {
    if (gfx_open() != 0) return 1;
    gfx_clear(0);
    gfx_fill_rect(20, 20, 80, 50, 1);
    gfx_present();
    return 0;
}
```

---

## 5. 実機・ほかの実行環境との関係

- sgnano の `S:/bin/pcemu.sgx`（PC/AT 互換エミュレーター、386SX 仮定）でも `.COM` を動かせます。pcemu は FreeDOS などの実 DOS 環境を動かす用途、comrun は sgnano のシェルへ直接つなぐ軽い実行環境、と使い分けます。
- comrun は 486DX モデルの CPU コアを使いますが、sgcc/sgas の x86 出力は 8086/186/286 を対象にしています。実物の 8086/80287 チップでの動作は未確認です（pcemu の DOS 環境で確認）。
- x86 の VGA・キーボード・ファイルシステム・EXE ローダーは comrun にはありません。画面を描きたい場合は `<gfx.h>` のグラフィックブリッジを使ってください。
- x86 の `.EXE`（MZ）・NE・PE と 386 以降の命令は将来の課題です（`TODO.txt`）。

## 6. 関連資料

- `docs/notes/sgcc_x86.md`、`docs/notes/sgas_x86.md`、`docs/notes/comrun.md`
- `docs/sgcc_manual.md`、`docs/sgas_manual.md`、`docs/comrun_guide.md`
- `man comrun`, `man sgcc`, `man sgas`, `man pcemu`
