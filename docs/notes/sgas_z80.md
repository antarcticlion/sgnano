# sgas の Z80 バックエンド（CP/M-80 .COM / --raw）

2026-12-15。ユーザーの指示（Z80 アセンブラ）による。`apps/sgas/` に
`z80asm.c` / `z80asm.h` を足し、`sgas --target=z80` で組み立てる。

## 使い方

```
sgas --target=z80 [--cpu=z80] input.s -o output.com
sgas --target=z80 --raw input.s -o output.bin
```

- 既定の出力は **CP/M-80 `.COM`**（起点 0x100、ヘッダ無し）。`--raw` は
  起点 0 のフラットなバイナリ（既定の拡張子 `.bin`）。
- `.org` は CP/M-80 モードでは 0x100 以上、`--raw` の先頭 `.org` は
  起点を変える（先頭にパディングを足さない）。途中の `.org` は 0 で埋める。
- 別名: `--target=cpm80` / `--target=cpm-z80`。`--cpu=z80`（別名 `zilog`）を受け付ける。

## 入力と命令

- ラベル `name:`、コメント `;`、現在地 `$`。シンボルは大文字小文字を区別、
  ニーモニック・レジスタ・条件名は区別しない。
- 数値: 10 進、`0x`、`$hex`、`%binary`、`0b`、`0o`、末尾 `h`（`0FFh`・`10h`）、
  文字リテラル `'A'`。式: `+ - * / % & | ^ << >>`、単項 `- ~`、括弧。
  前方参照は絶対 8/16 ビット、相対 8 ビット、添字 (-128..127) の修正として解決する。
  シンボル差 `msgend-msg` にも対応する。
- 命令: 公式 Z80（基本・CB・DD/FD・ED・DDCB/FDCB）と、IXH/IXL/IYH/IYL・SLL、
  `IN r,(C)` / `IN (C)` / `IN F,(C)`、`OUT (C),r` / `OUT (C),0`、条件 JP/CALL/RET/JR、
  RST（0x00〜0x38 の 8 の倍数）、IM 0/1/2、ブロック命令・`EX AF,AF'` など。
- ディレクティブ: `.org`/`org`、`.equ`/`=`/`NAME equ`/`NAME set`、`.byte`/`db`/`.defb`、
  `.word`/`dw`/`.defw`、`.ascii`/`.asciiz`/`.asciz`/`.string`/`.defm`、
  `.fill`/`.space`/`.skip`/`.zero`/`.resb`/`ds`/`.defs`、
  `.align`/`.balign`/`.p2align`、`.text/.data/.rodata/.code/.global/.globl/.section`（無視）、
  `END`。

## 確かめたこと（2026-12-15）

- ホスト `scripts/test_sgas.py`（ASan + UBSan + `-Wall -Wextra -Werror`）:
  **120 OK / 0 NG**。Z80 節で、公式全命令のオペコード表（基本・CB・DD/FD・ED・DDCB/FDCB・
  非公式の IXH/IXL/IYH/IYL・SLL・IN/OUT 特殊形・ブロック命令）、ラベル・前方参照・
  `jr`/`djnz` 相対分岐、式、`.equ`/文字列/`.align`/`.word`/`.ascii`/`.asciz`、
  CP/M-80 `.COM` の起点、`--raw` の先頭 `.org`、エラー検査（未定義・不正オペランド・
  範囲外・重複・未知ディレクティブ・CP/M-80 で `.org < 0x100`）、および組み立てた
  プログラムを `apps/lib/cpu/cpu_z80.c` で実行して port 1 への出力を確認した。
- `cppcheck --check-level=exhaustive --enable=warning,style,performance,portability`
  で `z80asm.c` 指摘 **0 件**。
- 未確認: 実機 RP2350B への書き込みと実機上の `sgas.sgx` での実行、CP/M-80 の実物の
  ソースの組み立て、`--target=z80` の `.sgx` ビルド後の実機確認。
