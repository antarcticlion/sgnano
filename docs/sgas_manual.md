# sgas マニュアル — sgnano 自前アセンブラ

対象: sgnano α3 パッチ 2（`alpha3-2026.12.2`、`sgas 0.3.0`） / 作成日: 2026-12-16

本書は、sgnano の自前アセンブラ **sgas**（外部ストレージの `bin/sgas.sgx`、例 `A:/bin/sgas.sgx`、MIT ライセンス）の使い方をまとめたマニュアルです。短い一覧は `man sgas`、CPU ごとの実行環境は [comrun_guide.md](comrun_guide.md) と各 CPU ガイドも参照してください。

---

## 1. 概要

sgas は外部のアセンブラやリンカを使わずに、アセンブリ言語のソースから直接実行ファイルを作るアセンブラです。

- 既定のターゲット **m33-sgx** は ARMv8-M Mainline（Cortex-M33 Thumb-2 / FPv5-SP）向けで、再配置可能な `.sgx` 実行ファイルを出力します。RP2350 の倍精度コプロセッサ **DCP（CP4）** を扱う組み込みマクロ 95 種と、ユーザー定義の `.macro`/`.endm` を持ちます。
- **x86**（8086/186/286 + 8087/287、16 ビット Intel 構文）→ MS-DOS `.COM`
- **6502 / 65C02** → CP/M-65 再配置可能 `.COM`
- **Z80** → CP/M-80 `.COM`
- **68000** → フラットなビッグエンディアンバイナリ
- `--raw` で、ヘッダや再配置表を付けない生のバイナリも出せます。

すべてのターゲットが 2 パス（または必要なだけの縮小パス）でラベル・前方参照を解決し、未定義シンボルや範囲外の値をエラーにします。

---

## 2. 起動と共通オプション

```text
sgas [オプション] <input.s> [-o <出力>]
```

| オプション | 内容 |
|---|---|
| `-o <file>` | 出力ファイル名。省略時は入力名に既定拡張子（`.sgx`/`.com`/`.bin`）を付けた名前 |
| `--target=<name>` / `--target <name>` | ターゲット: `m33-sgx`（既定）、`x86`、`6502`、`z80`、`68000` |
| `--cpu=<name>` / `--cpu <name>` | x86: `8086`（既定）・`186`・`286` / 6502: `6502`（既定）・`65c02` / Z80: `z80` / 68000: `68000` |
| `--fpu=<name>` / `--fpu <name>` | x86 のみ: `none`（既定）・`8087`・`287`。`on`/`yes`/`1`/`87` は CPU に合わせる |
| `-c` | ELF の再配置可能オブジェクト（既定名 `.o`）。`sgcc main.c a.o -o ...` でつなぐ。`.global` の名前だけを外へ見せ、定義の無い名前は外の記号になる。`.org`・`--raw` とは併用できない |
| `--raw` | 生バイナリ（m33 はヘッダ・ランタイムなしの Thumb-2、他は起点 0 のフラットバイト列） |
| `-e <symbol>` | m33-sgx の入口シンボル（既定: `_start` があれば `_start`、無ければ `main`） |
| `--list-targets` | ターゲット一覧を表示 |
| `--list-dcp` | 組み込み RP2350 DCP マクロの一覧を表示 |
| `-h` / `--help` | 使い方を表示 |
| `--version` | 版を表示 |

- ニーモニック・レジスタ名の大文字小文字の扱いはターゲットごとに異なります（各節参照）。
- `--target` の別名:
  - m33-sgx: `arm`
  - 6502: `m6502`、`cpm65`、`cpm65-6502`
  - z80: `cpm80`、`cpm-z80`
  - 68000: `m68k`、`mc68000`、`68k`
- `--cpu` の別名: 6502 の `65c02` は `w65c02`・`cmos6502`・`65sc02`。Z80 は `zilog` も可。68000 は `m68000`・`mc68000`・`m68k`・`68k` も可。
- m33 以外で `--fpu` を指定するとエラーです。`--cpu`/`--fpu` は m33-sgx では使えません。

---

## 3. m33-sgx（ARMv8-M Thumb-2 / FPv5-SP / RP2350 DCP）

### 3.1 出力

- 既定では `sgx_header_t`（84 バイト）＋起動スタートアップ＋最小ランタイム＋利用者のコード・データ＋再配置表を `.sgx` として出力します。
- ランタイムには `puts`・`putchar`・`putint`・`printf`・`__sgx_api` があります。`__sgx_api` で SGX の関数表にアクセスできます。
- `-e <symbol>` で入口を指定します。指定しないときは `_start` が定義されていれば `_start`、無ければ `main` が入口です。`_start` は `r0 = api` で呼ばれる約束です。
- `--raw` では SGX ヘッダ・スタートアップ・ランタイムを付けず、コードとデータだけの生 Thumb-2 バイナリを出します（既定名 `.bin`）。
- `ldr Rd, =imm32` / `ldr Rd, =label` は自動リテラルプールに配置され、ラベル参照は再配置表に自動登録されます。`.word label` も再配置対象です。

### 3.2 命令と構文

- ARMv8-M Thumb-2 の基本命令: データ処理（`mov`/`movs`/`movw`/`movt`/`mvn`/`add`/`sub`/`adc`/`sbc`/`rsb`/`mul`/`mla`/`mls`/`umull`/`umlal`/`sdiv`/`udiv`/`and`/`orr`/`eor`/`bic`/`lsl`/`lsr`/`asr`/`ror`/`cmp`/`cmn`/`tst`/`neg`/`sxtb`/`sxth`/`uxtb`/`uxth`/`clz`/`rbit`/`rev`）、メモリ（`ldr`/`ldrb`/`ldrh`/`ldrsb`/`ldrsh`/`str`/`strb`/`strh`/`push`/`pop`/`ldmia`/`stmia`/`adr`）、分岐（`b`/`bl`/`bx`/`blx`/`b<cond>`/`cbz`/`cbnz`）、システム（`nop`/`bkpt`/`wfi`/`wfe`/`sev`/`dmb`/`dsb`/`isb`）など。
- FPv5-SP: `vmov`、`vadd.f32`、`vsub.f32`、`vmul.f32`、`vdiv.f32`、`vneg.f32`、`vabs.f32`、`vsqrt.f32`、`vcmp.f32`、`vcvt.*`、`vmrs`、`vmsr`。
- ARMv8-M コプロセッサ命令: `cdp`/`cdp2`/`mrc`/`mrc2`/`mcr`/`mcr2`/`mcrr`/`mcrr2`/`mrrc`/`mrrc2`。
- ディレクティブ: `.text`・`.data`・`.rodata`・`.bss`・`.global`/`.globl`・`.thumb`・`.thumb_func`・`.syntax`・`.cpu`・`.fpu`・`.align`/`.balign`・`.byte`・`.hword`/`.short`・`.word`/`.long`・`.quad`・`.ascii`・`.asciz`/`.string`・`.space`/`.zero`・`.equ`/`.set`。
- ユーザーマクロ: `.macro name [引数...]` 〜 `.endm`。引数は `\名前` で参照します。

### 3.3 組み込み RP2350 DCP マクロ（95 種）

`--list-dcp` で一覧を表示できます。`dcp_*` と `dcp_*_m` の両方が使えます。

- **低レベル命令マクロ（73 種）**: `INIT`, `ADD0`, `ADD1`, `SUB1`, `SQR0`, `NORM`, `NRDF`, `NRDD`, `NTDC`, `NRDC`, `WXMD`, `WYMD`, `WEFD`, `WXUP`, `WYUP`, `WXYU`, `WXMS`, `WXMO`, `WXDD`, `WXDQ`, `WXUC`, `WXIC`, `WXDC`, `WXFC`, `WXFM`, `WXFD`, `WXFQ`, `RXVD`, `RCMP`, `RDFA`, `RDFS`, `RDFM`, `RDFD`, `RDFQ`, `RDFG`, `RDIC`, `RDUC`, `RXMD`, `RYMD`, `REFD`, `RXMS`, `RYMS`, `RXYH`, `RYMR`, `RXMQ`, `RDDA`, `RDDS`, `RDDM`, `RDDD`, `RDDQ`, `RDDG`、および非破壊版の `P*` 系 24 種。
- **高レベル演算マクロ（22 種）**: `dcp_fadd`, `dcp_fsub`, `dcp_fmul`, `dcp_fxprod`, `dcp_fcmp`, `dcp_fclassify`, `dcp_dadd`, `dcp_dsub`, `dcp_dcmp`, `dcp_dclassify`, `dcp_int2double`, `dcp_uint2double`, `dcp_double2int`, `dcp_double2uint`, `dcp_double2int_r`, `dcp_double2uint_r`, `dcp_int2float`, `dcp_uint2float`, `dcp_float2int`, `dcp_float2uint`, `dcp_float2double`, `dcp_double2float`。

```asm
    .macro LOAD_PAIR lo, hi, val
    ldr \lo, =\val
    movs \hi, #0
    .endm

    LOAD_PAIR r0, r1, 42
    dcp_int2double r2, r3, r0     ; r2:r3 = (double)42.0
    ; ... dcp_dadd / dcp_double2int などで計算 ...
```

### 3.4 制限

- VFP/DCP の全命令はコプロセッサ生命令と組み込みマクロで使えますが、M33 の未定義命令の網羅的な表は持っていません。
- 再配置可能オブジェクトやリンカ、複数ファイルのリンクには対応しません（1 ファイルから直接 `.sgx` を作ります）。

---

## 4. x86（8086/186/286 + 8087/287、DOS .COM）

```text
sgas --target=x86 --cpu=8086 --fpu=none hello.s -o hello.com
sgas --target=x86 --cpu=286  --fpu=287 fpu.s   -o fpu.com
sgas --target=x86 --raw hello.s -o hello.bin
```

- 構文は **16 ビット Intel 構文**（GNU as の `.intel_syntax noprefix` 風）。ニーモニック・レジスタ・サイズ修飾子（`byte`/`word`/`dword`/`qword`/`tbyte ptr`）は大文字小文字を区別しません。
- ラベルは `name:`、数値ローカルラベルは `1:` と `1f`/`1b`。コメントは `;`・`#`・`//`。
- **裸のシンボルはメモリ参照**です（`mov ax, sym` は `[sym]` から読む）。番地の即値は `offset sym` と書きます。
- 命令: 8086 の整数命令を基本に、`--cpu=186` で 186 の命令（`push imm`、`imul r,r[,imm]`、`C0/C1` の即値シフト、`pusha/popa`、`enter/leave`、`bound`、`ins*/outs*`）、`--cpu=286` で 286 の保護モード系命令（`lgdt`/`lidt`/`sgdt`/`sidt`、`sldt`/`str`、`lldt`/`ltr`、`verr`/`verw`、`lmsw`/`smsw`、`lar`/`lsl`、`arpl`、`clts`）。32 ビットレジスタと 386 以降の命令はエラーです。
- x87 は `--fpu=8087`/`287` のときだけ許可し、`--fpu=none` ではエラーです。`fsetpm` は 287 のみ、`fsin`/`fcos`/`fsincos`/`fprem1`/`fucom*` は 387 以降なのでエラーです。`fstsw ax`/`fnstsw ax` は 8087/287 の両方で使えます。
- 分岐: 短い条件ジャンプが届かないときは、次のパスで `jmp` を `E9 rel16`、`jcc` を「逆の短い Jcc +3; JMP rel16」の 5 バイトに広げます。`short` 明示で範囲外ならエラー、`near` 明示の `jcc` は最初から 5 バイトです。`loop*`/`jcxz` は短い形だけで、範囲外はエラーです。
- ディレクティブ: `.org`（先頭なら起点変更、途中なら 0 埋め）、`.equ`/`.set`/`.equiv`/`NAME equ EXPR`/`NAME = EXPR`、`db`/`dw`/`dd`/`dq`、`.byte`/`.word`/`.long`/`.quad`、`.ascii`/`.asciz`/`.string`、`.space`/`.skip`/`.zero`/`resb`/`resw`/`resd`、`.align`/`.balign`/`.p2align`、`.text`/`.data` などのメタ命令、`.intel_syntax`/`.code16`/`.arch`/`.cpu`/`.fpu`（無視）。
- 出力は既定で DOS `.COM`（起点 `0x100`、ファイル先頭が `0x100`）、`--raw` は起点 0 のフラットバイナリ。`.org 0x7C00` のように先頭で起点を変えられます。
- 文字列は `"..."`/`'...'` と `\n \r \t \0 \\ \" \' \xHH`。
- **未対応**: x86 の `.macro`/`.endm`、再配置可能オブジェクト／リンカ、DOS `.EXE`（MZ）、NE、PE、`incbin`・`times` など拡張ディレクティブ。

```asm
    mov ah, 09h
    mov dx, offset msg
    int 21h
    mov ax, 4C00h
    int 21h
msg:
    db "HELLO X86", 13, 10, '$'
```

---

## 5. 6502 / 65C02（CP/M-65 再配置可能 .COM）

```text
sgas --target=6502 --cpu=6502 hello.s -o hello.com
sgas --target=6502 --cpu=65c02 hello.s -o hello.com
sgas --target=6502 --raw hello.s -o hello.bin
```

- コメントは `;`、ラベルは `name:`（同じ行に命令を続けられる）、現在地は `*`。シンボルは大文字小文字を区別し、ニーモニック・ディレクティブ・レジスタ名は区別しません。
- 数値: 10 進、`$hex`、`0x`、`0b`、`0o`、`%binary`、文字リテラル `'A'`。式は `+ - * / % & | ^ << >>`、単項 `- ~`、式の先頭の `<`（下位）・`>`（上位）。`#>label`・`#<label` の再配置に対応します。
- 命令: 公式 NMOS 6502 151 種すべて。65C02（`--cpu=65c02`）で追加 27 種: `TSB`/`TRB`（zp/abs）、`STZ`（zp/zp,x/abs/abs,x）、`INC A`/`DEC A`、`BIT #imm`/`BIT zp,x`/`BIT abs,x`、`PHX`/`PLX`/`PHY`/`PLY`、`BRA`、`JMP (abs,X)`、`(zp)` モードの `ORA`/`AND`/`EOR`/`ADC`/`STA`/`LDA`/`CMP`/`SBC`。`WAI`/`STP` は未対応です。65C02 命令は `--cpu=6502` ではエラーです。
- ゼロページ/絶対の選択: 定数 0..255 か `.zp` シンボルなら、その命令にゼロページ形があれば 2 バイトのゼロページ形。テキストラベルはファイル先頭からのオフセットが 256 未満でも絶対形（3 バイト、上位バイトに再配置）です。
- 分岐は既定で `.expand 1`（自動拡張）。範囲外の `Bcc` は「反対の Bcc +3; `JMP abs`」の 5 バイト、`BRA` は `JMP abs` の 3 バイトになります。`.expand 0` は短い形だけで範囲外はエラーです。未定義シンボル・非テキストラベルへの分岐はエラーです。
- ディレクティブ: `.zp NAME, size`（ゼロページを先頭から割り当て、合計 255 バイトまで）、`.bss NAME, size`（テキストと pblock の後ろに置き、2 本目の再配置表で上位バイトを移す）、`.byte`/`.db`、`.word`/`.dw`、`.ascii`/`.asciiz`/`.asciz`/`.string`、`.fill`/`.space`/`.skip`/`.zero`/`.resb count[,fill]`、`.align`/`.balign N`、`.p2align N`、`.org addr`、`* = addr`、`.equ NAME, expr`/`NAME = expr`/`NAME equ expr`、`.expand 0|1`、`.label expr`。`.text`/`.data`/`.rodata`/`.code`/`.global`/`.section` は無視されます。
- 出力（既定）は CP/M-65 の再配置可能 `.COM`: 先頭 7 バイト（0 = ZP 使用量、1 = TPA ページ数（再配置表・165 バイトの pblock・BSS を含む）、2〜3 = 再配置表位置、4〜6 = `4C 00 00`）、コード・データ、2 本の 4 ビット再配置表（ZP 用と TEXT/BSS 用。位置 3 は必ず 2 本目に入る）。`__bdos` は番地 4 のラベルとして定義され、BDOS は function 番号を `Y`、引数を `A`（下位）/`X`（上位）で渡します。
- `--raw` は頭も再配置表も付けないフラットバイナリ（既定名 `.bin`）。`.org` は絶対番地で、先頭なら起点を変え、途中なら 0 埋めします。`.bss` はテキスト末尾の後ろの番地になります。
- 画像が大きすぎる場合（0xFD00 バイト・253 ページ超）はエラーです。
- **未対応**: `.include`・`.macro`・条件アセンブル・数値ローカルラベル・65816/65C816。

```asm
    .zp ptr, 2
start:
    lda #<msg
    ldx #>msg
    ldy #$09
    jsr __bdos
    ldy #$00
    jsr __bdos
msg:
    .ascii "HELLO 6502"
    .byte 13, 10, '$'
```

---

## 6. Z80（CP/M-80 .COM / --raw）

```text
sgas --target=z80 --cpu=z80 hello.s -o hello.com
sgas --target=z80 --raw hello.s -o hello.bin
```

- ラベル `name:`、コメント `;`、現在地 `$`。シンボルは大文字小文字を区別し、ニーモニック・レジスタ・条件名は区別しません。
- 数値: 10 進、`0x`、`$hex`、`%binary`、`0b`、`0o`、末尾 `h`（`0FFh`）、文字リテラル `'A'`。式は `+ - * / % & | ^ << >>`、単項 `- ~`、括弧、シンボル差 `msgend-msg`。前方参照は絶対 8/16 ビット、相対 8 ビット、添字（-128..127）の修正として解決します。
- 命令: 公式 Z80（基本・CB・DD/FD・ED・DDCB/FDCB）と、IXH/IXL/IYH/IYL・SLL、`IN r,(C)`/`IN (C)`/`IN F,(C)`、`OUT (C),r`/`OUT (C),0`、条件 JP/CALL/RET/JR、RST（0x00〜0x38 の 8 の倍数）、IM 0/1/2、ブロック命令、`EX AF,AF'` など。
- ディレクティブ: `.org`/`org`、`.equ`/`=`/`NAME equ`/`NAME set`、`.byte`/`db`/`.defb`、`.word`/`dw`/`.defw`、`.ascii`/`.asciiz`/`.asciz`/`.string`/`.defm`、`.fill`/`.space`/`.skip`/`.zero`/`.resb`/`ds`/`.defs`、`.align`/`.balign`/`.p2align`、`.text`/`.data`/`.rodata`/`.code`/`.global`/`.globl`/`.section`（無視）、`END`。
- 出力は既定で CP/M-80 `.COM`（起点 0x100、ヘッダなし、既定名 `<input>.com`）。`.org` は 0x100 以上でなければエラーです。`--raw` は起点 0 のフラットな `.bin` で、先頭の `.org` が起点を変え（先頭にパディングを足さない）、途中の `.org` は 0 で埋めます。
- **未対応**: Z180/HD64180 などの拡張命令、再配置可能オブジェクト／リンカ。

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

## 7. 68000（フラット・ビッグエンディアン）

```text
sgas --target=68000 --cpu=68000 hello.s -o hello.bin
sgas --target=68000 --raw hello.s -o hello.bin
```

- sgas の 68000 出力は**フラットなビッグエンディアン画像だけ**です。ヘッダも再配置表も付けません。OS-9/68K・CP/M-68K・Human68k の実行ファイルが必要なときは sgcc の各ターゲットを使うか、ヘッダと起動コードを自分で書いてください。
- 構文: ラベル `name:`、`name = expr`/`name equ expr`/`.equ name,expr`/`name set expr`、コメント `;` と行頭 `*`、行頭の `* = expr` は `.org`、現在地 `*`/`$`。数値は 10 進、`0x`/`$hex`、`%binary`、`0b`、`0o`、`@octal`、末尾 `h`、文字リテラル。式は `+ - * / % & | ^ << >>`、単項 `- ~`、括弧、シンボル差。シンボルは大文字小文字を区別、ニーモニック・レジスタ・条件名・ディレクティブは区別しません。
- レジスタ: `d0..d7`・`a0..a7`（`sp` 可）、GNU as 風の `%d0`・`%sr`・`%ccr`・`%usp`・`%pc`。
- アドレッシング: `(An)`・`(An)+`・`-(An)`・`(d16,An)`/`4(a0)`・`(d8,An,Xn)`/`4(a0,d1.w)`・`(xxx).W`/`.L`（裸の式は絶対ロング）・`(d16,PC)`/`label(pc)`・`(d8,PC,Xn)`/`label(pc,d1.w)`・`#expr`・`SR`/`CCR`/`USP`・MOVEM のレジスタ一覧 `d0-d3/a0-a2`。PC 相対の式は、シンボルを含む式なら目標番地から拡張語の番地を引いた変位、数値だけなら変位そのものとして扱います。
- 命令: 公式 68000 命令を実装しています（MOVE/MOVEA/MOVEQ/MOVEM/MOVEP/EXG/SWAP/EXT/LEA/PEA/LINK/UNLK、MOVE SR/CCR/USP、ADD/ADDA/ADDI/ADDQ/ADDX、SUB/SUBA/SUBI/SUBQ/SUBX、AND/ANDI/OR/ORI/EOR/EORI、CMP/CMPA/CMPI/CMPM、NEG/NEGX/CLR/NOT/TST/TAS/NBCD/ABCD/SBCD、MULU/MULS/DIVU/DIVS/CHK、ASL/ASR/LSL/LSR/ROL/ROR/ROXL/ROXR、BTST/BCHG/BCLR/BSET、BRA/BSR/Bcc/DBcc/Scc、JMP/JSR/RTS/RTR/RTE/TRAP #0..15/TRAPV/STOP/RESET/NOP/ILLEGAL）。
- `ADD/SUB/AND/OR/CMP #imm,...` は GNU as と同じく `ADDI/SUBI/ANDI/ORI/CMPI` へ正規化します。`ORI/ANDI/EORI` の CCR 宛ては `.B`/省略、SR 宛ては `.W`/省略を受け付けます。分岐は `.S`/`.B`（8 ビット）と `.W`/省略（16 ビット）で、`.S` の変位 0 はエラーです。68010 以降の命令（`RTD`/`MOVEC`/`MOVES` など）・68020 のビットフィールド・FPU/MMU 命令は未対応です。
- ディレクティブ: `.org`/`org`/`* = addr`、`.equ`/`set`/`NAME = expr`/`NAME equ expr`、`.byte`/`db`/`.dc.b`/`defb`、`.word`/`.short`/`.int`/`dw`/`.dc.w`/`defw`、`.long`/`dl`/`.dc.l`、`.ascii`/`.asciz`/`.asciiz`/`.string`/`.defm`、`.fill`/`.space`/`.skip`/`.zero`/`.resb`/`ds`/`.ds.b`、`.align`/`.balign`/`.p2align`/`.even`、`.text`/`.data`/`.rodata`/`.bss`/`.code`/`.global`/`.globl`/`.section`/`.extern`/`.xref`/`.xdef`/`.list`/`.nolist`（無視）、`END`。
- `.org` が先頭なら起点を変え（先頭に 0 を詰めない）、途中なら現在地まで 0 で埋めます。出力は 16MB までです。
- **未対応**: `.macro`/`.include`/条件アセンブル・数値ローカルラベル・コロンなしラベル・再配置可能オブジェクト／リンカ・エンディアン違いのデータ命令。

```asm
    .org 0x0100
start:
    move.l #42, d0
    bra.s start
```

---

## 8. 使い方の例と制限

### 8.1 実機での実行例

```text
sgas --target=6502 --cpu=65c02 A:/work/hello.s -o A:/work/hello.com
comrun A:/work/hello.com

sgas --target=z80 A:/work/hello.s -o A:/work/hello.com
comrun A:/work/hello.com

sgas --target=x86 --cpu=8086 --fpu=none A:/work/hello.s -o A:/work/hello.com
comrun A:/work/hello.com

sgas --target=68000 A:/work/hello.s -o A:/work/hello.bin
comrun A:/work/hello.bin
```

M33 の例:

```text
sgas --list-dcp
sgas --target=m33-sgx A:/work/dcp_demo.s -o A:/work/dcp_demo.sgx
A:/work/dcp_demo.sgx
```

### 8.2 制限・未確認

- 68000 の sgas はフラットバイナリ専用です。OS 用の形式（`.X`/`.68K`/OS-9 モジュール）は sgcc を使ってください。
- x86 は 8086/186/286 の範囲で、386 以降の命令は未対応です。実物の 8086/80287 実チップでの実行は未確認です（pcemu の DOS 環境で確認）。
- 6502/65C02・Z80・68000 の実機チップや実物の OS 環境での実行は未確認です。ホストの模擬ランナーと実機の comrun で確認しています。
- `.include`・条件アセンブル・再配置可能オブジェクト／リンカはどのターゲットにもありません（m33-sgx の `.macro`/`.endm` と DCP 組み込みマクロだけが対象外の例外です）。
- 68000 の未定義命令の完全な表は持たず、未知のニーモニックはすべてエラーにします。

## 9. ソース・試験・ライセンス

- ソース: `apps/sgas/`（`sgas.c`、`x86asm.c`、`m6502asm.c`、`z80asm.c`、`m68kasm.c` と各ヘッダ）。ライセンスは MIT。
- 主な試験: `scripts/test_sgas.py`（ARM/x86/6502/Z80/68000 の命令表、GNU as との照合、`.sgx` 出力・再配置、ホスト実行）。
- 設計と記録: `SPEC_sgas.md`、`docs/notes/sgas_x86.md`、`docs/notes/sgas_6502.md`、`docs/notes/sgas_z80.md`、`docs/notes/sgas_68000.md`、`docs/notes/system.md` の 2026-12-14 の節。
