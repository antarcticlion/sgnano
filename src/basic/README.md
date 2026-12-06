# SG BASIC — Microsoft BASIC 6502 v1.1 互換 POSIX C 移植

**SG BASIC** は、マイクロソフトが公開した **Microsoft BASIC for 6502
Microprocessor Version 1.1** を、POSIX コンソールで動く C 言語の
インタプリタに移植するプロジェクトです。

オリジナルの 6502 アセンブラ・ソースは MIT ライセンスで公開されています。

- 公開元: <https://github.com/microsoft/BASIC-M6502>
- 参照用ソース: [`reference/m6502.asm`](reference/m6502.asm)
- ライセンス: [`LICENSE-MICROSOFT`](LICENSE-MICROSOFT)

このプロジェクトは、そのソースを仕様として、観測できる振る舞いをできるだけ
保つように C で実装したものです。アセンブラの行単位の置き換えではありません。
現在の実装は、トークン列をレジスタ・バイトコードへコンパイルする
コンパイラと、そのバイトコードを実行するレジスタ VM に分かれています。

言語仕様の詳細は [`docs/LANGUAGE.md`](docs/LANGUAGE.md) にあります。
GW-BASIC との比較と導入検討は
[`research/GWBASIC-SPEC-COMPARISON.md`](research/GWBASIC-SPEC-COMPARISON.md)
にあります。

## ビルド

```sh
make
```

`sgbasic` と次の静的ライブラリができます。

```text
libsgbasic.a                 レジスタ VM（値、変数、配列、実行器、組込み関数）
libsgbasiccompiler.a         字句解析、プログラム記憶、バイトコード・コンパイラ
libsgbasictarget_posix.a     POSIX ターゲット
```

C11 と POSIX (`getline`, `termios`) を使います。ターゲットは
`TARGET=posix`（既定）または `TARGET=minimal` で選択できます。

```sh
make TARGET=minimal
make targets
```

sgnano の外部実行ファイル `sgbasic.sgx` は別ターゲットで作ります。sgnano
本体や SDK には変更を加えません。

```sh
make sgnano
# sgnano が隣にない場合
SGNANO_DIR=/path/to/sgnano make sgnano
```

sgnano では画面モード 0〜9 に対応し、`SCREEN 0`〜`SCREEN 9` で切り替え
ます。モード 2〜4 は FB、モード 3〜6 はローレゾ面、モード 7 は 320×200×8
のビットマップ、モード 8・9 は BG0 を SNES Mode 7 風のアフィン面にしたローレゾ面を使えます。`PSET` / `RGB` / `ATTR` に加え、ビルトイン
`Machine` クラスから画面・テキスト・USB パッド・マウス・タブレットを
操作できます。`Sound` クラスから 4 ポートの音源、SMF/SGT シーケンサー、
PCM 再生を、`Socket` クラスから TCP / TLS 1.2 通信を操作できます。

sgnano のテスト用サンプルを BASIC へ移植しています。

```text
examples/sgnano/mandel.bas   文字マンデルブロ（モード 1）
examples/sgnano/hat.bas      メキシカンハット（モード 2）
examples/sgnano/m640.bas     640x480 マンデルブロ（モード 2）
examples/sgnano/machine.bas  Machine クラスと HID の確認
examples/sgnano/lowres.bas   ローレゾ面（モード 3）の確認
examples/sgnano/sound.bas    Sound クラス（音源ポート）の確認
examples/sgnano/socket.bas   Socket クラス（TCP）の確認
```

sgnano のストレージへコピーし、REPL から `LOAD "HAT.BAS"` / `RUN` で
実行できます。

```sh
make test     # 回帰テスト
make test-heap # sgnano の 256KiB ヒープ試験（sgnano SDK が必要）
make bench    # マンデルブロ集合のベンチマーク
make clean
```

内部構造の詳細は [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) を参照
してください。

## 起動

```sh
./sgbasic
```

対話モードでは次のように表示されます。

```text
SG BASIC Rev02.004
Copyright (C) antarcticlion. 2026
 Copyright (C) Microsoft 1978, 1983
OK
```

プロンプトは `OK` です。行番号付きで入力するとプログラムを記憶し、
行番号なしで入力すると直ちに実行します。`PRINT` は `?` と略記できます。

```basic
OK
10 FOR I=1 TO 3
20 PRINT I;
30 NEXT I
40 PRINT
RUN
 1  2  3 
OK
LIST
10 FOR I=1 TO 3
20 PRINT I;
30 NEXT I
40 PRINT
OK
```

標準入力が端末でない場合は、バナーと `OK` を自動的に抑制します。
プログラムファイルを引数に渡すと、読み込んだ直後に自動実行します。

```sh
./sgbasic examples/fibonacci.bas
```

プログラムが `END` で終了した場合、またはループせず最終行に達した場合は、
実行時間（実時間、秒）を表示します。ファイルを指定した実行では、起動時の
`OK` を表示せず、終了後も REPL に入らずにそのままシェルへ戻ります。

```text
 0  1  1  2  3  5  8  13  21  34  55  89  144  233  377  610  987  1597
 2584  4181
EXECUTION TIME: 0.000 SEC
```

`-r` は互換性のために受け付けますが、ファイルを指定した場合は常に自動実行
されます。

```sh
./sgbasic -q examples/primes.bas
```

### ベンチマーク

`examples/mandel.bas` は 64×22、64 回反復、16 段階の ASCII マンデルブロ
集合を描くベンチマークです。

```sh
make bench
# または
./sgbasic -q examples/mandel.bas
```

実行時間は出力の最後に `EXECUTION TIME: ... SEC` として表示されます。

### オプション

```text
-q, --quiet         バナーと OK を出さない
    --long-errors   NF/SN ではなく長いエラー名を出す
-w, --width N       画面幅（既定 72。オリジナルの LINLEN と同じ）
-r, --run           互換性のため受け付ける（ファイル指定時は常に自動実行）
-C, --compile       プログラムを .sgb バイトコードへコンパイルして終了
-o, --output FILE   -C の出力ファイル名
    --version       バージョン表示
-h, --help          ヘルプ
```

### バイトコード出力

```sh
./sgbasic -C program.bas              # program.sgb を生成
./sgbasic -C -o build/program.sgb program.bas
./sgbasic program.sgb                 # コンパイル済みプログラムを実行
```

`.sgb` ファイルはコンパイル済みのレジスタ・バイトコードです。ASCII
ソースへ逆変換せず、そのまま VM で実行します。ファイル先頭 32 バイトは
ヘッダで、最初の 8 バイトは `SGBxxyyy`（`xx` がメジャー、`yyy` が
マイナーリビジョン）です。残りのヘッダとセクション形式は
[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) に記載しています。

## リビジョン

現在のリビジョンは **R02.004** です。起動時と `--version` で
`Rev02.004` と表示します。

- 形式は `Rxx.yyy`（`xx` がメジャー、`yyy` がマイナー）。
- メジャー番号は、指示があったときだけ上げます。
- マイナー番号は、言語仕様を変更するたびに上げます。
- 現在の値は [`include/sgbasic/version.h`](include/sgbasic/version.h)、
  変更履歴は [`CHANGELOG.md`](CHANGELOG.md) にあります。

## 実装している言語

### 文

```text
END  FOR  NEXT  DATA  INPUT  DIM  READ  LET  GOTO  RUN  IF  RESTORE
GOSUB  RETURN  REM  STOP  ON ... GOTO / GOSUB  NULL  WAIT
LOAD  SAVE  DEF FN  POKE  PRINT  CONT  LIST  CLEAR  GET  NEW  GO TO
ELSE  WHILE  WEND  SWAP  ERASE  OPTION BASE  LINE INPUT  WRITE
RANDOMIZE  TRON  TROFF  OPEN  CLOSE  FIELD  LSET  RSET  PUT
ON ERROR  RESUME  ERROR
AUTO  RENUM  DELETE  EDIT  MERGE  CHAIN  COMMON
```

- REPL では行番号付き入力がプログラム、行番号なし入力が直接実行です。
- プログラムファイルでは行番号を省略できます。省略行には内部実行番号
  `10,20,30,...` が割り当てられます。`名前:` 形式のラベルを
  `GOTO` / `GOSUB` / `THEN` / `ELSE` / `RESTORE` / `RUN` / `RESUME` /
  `ON ... GOTO` の行き先に使えます。
- `AUTO` / `RENUM` / `DELETE` / `EDIT` / `MERGE` はダイレクトモード用の
  プログラム編集コマンドです。`CHAIN` / `COMMON` は実行中のプログラムから
  使えます。

- `LET` は省略できます（`A=1`）。
- `IF 条件 THEN 文` / `IF 条件 THEN 行番号` / `IF 条件 GOTO 行番号`。
  `ELSE` に対応し、入れ子の `IF` も扱えます。
- `FOR 変数=開始 TO 終了 [STEP 増分]`、`NEXT [変数[,変数...]]`。
- `WHILE 条件` ... `WEND` の前判定ループ。
- `PRINT` の `,` は 14 桁ごとのカラム、`;` は改行なし、
  `TAB(n)` / `SPC(n)` に対応。`WRITE` は文字列を引用符付きで出力します。
- `INPUT` は `INPUT "PROMPT";A,B$` の形式。複数行にまたがる入力、
  `?REDO FROM START`、`?EXTRA IGNORED` に対応。
  `LINE INPUT` は行全体を 1 つの文字列として読みます。
- `READ` / `DATA` / `RESTORE`。DATA 内の文字列・カンマ・コロンに対応。
  `RESTORE 行番号` で指定行以降から読めます。
- `DIM A(10),B$(5,5)`。既定では添字は 0 から。無宣言の配列は各次元
  10 まで。`OPTION BASE 1` で 1 始まり、`ERASE` で削除、
  `SWAP` で値の交換ができます。
- `DEF FNA(X)=式` と `FNA(値)`。
- `ON 式 GOTO/GOSUB 行,行,...`。
- `GET #n[,record]` はランダムファイルのレコード読み込みです。
- `OPEN ... FOR RANDOM`、`FIELD`、`LSET` / `RSET`、`PUT` / `GET`、
  `CLOSE`、`LOC` / `LOF` / `EOF` に対応。
- シーケンシャルファイル I/O に対応。
  - `OPEN "ファイル" FOR INPUT/OUTPUT/APPEND AS #n`
  - `OPEN "I"/"O"/"A",#n,"ファイル"`
  - `PRINT#` / `WRITE#` / `INPUT#` / `LINE INPUT#`
- POSIX プラットフォーム機能に対応。
  - `FILES` / `KILL` / `NAME` / `MKDIR` / `RMDIR` / `CHDIR`
  - `SHELL` / `SYSTEM` / `CLS` / `LOCATE` / `COLOR` / `WIDTH`
  - `BEEP` / `SOUND` / `PLAY` / `OUT` / `SCREEN` / `ENVIRON`
  - `DATE$` / `TIME$` / `TIMER` / `CSRLIN` / `LPOS` / `ENVIRON$`
  - `INP` / `STICK` / `STRIG` / `PEN` / `VARPTR` / `VARPTR$`
- `INKEY$` / `INPUT$` でキー入力を行います。
- `ON ERROR GOTO` / `RESUME` / `ERROR` / `ERR` / `ERL` に対応。
- `PRINT USING` に対応。
- VB の Variant 型に対応。
  - `DIM V AS VARIANT`、`DIM A(10) AS VARIANT`、`DEFVAR`
  - `VarType` / `IsEmpty` / `IsNull` / `TypeName` / `CVar`
  - `Empty` / `Null` と Null の伝播
- OOP BASIC 拡張。
  - `Sub` / `Function`、`ByVal` / `ByRef`、再帰、`Exit`
  - `Type ... End Type`、`Class ... End Class`
  - `New` / `Set` / `Nothing` / `Me`、クラスのメソッドと `Class_Initialize`
  - 動的配列 `Dim A()`、`ReDim`、`ReDim Preserve`、`LBound`、`UBound`
  - ビルトイン `Machine` クラス（画面・テキスト・HID）
  - ビルトイン `Sound` クラス（音源・シーケンサー・PCM）
  - ビルトイン `Socket` クラス（TCP / TLS 1.2）
- sgnano では PSRAM ヒープを 256 KiB 単位で伸縮。
  - 初期 512 KiB、空き 64 KiB 未満で増加、空き 512 KiB 以上で返却。
- `RUN "file"`、`CHAIN "file"`、`COMMON`、`MERGE` に対応。
- `RANDOMIZE` は乱数系列を初期化します。`TRON` / `TROFF` は行トレースを
  切り替えます。
- `LOAD "file"` / `SAVE "file"` は POSIX 向けの追加で、ASCII 形式で
  行番号付きプログラムを読み書きします。

### 関数

```text
SGN INT ABS USR FRE POS SQR RND LOG EXP COS SIN TAN ATN
PEEK LEN STR$ VAL ASC CHR$ LEFT$ RIGHT$ MID$
FIX CINT CSNG CDBL SPACE$ STRING$ HEX$ OCT$ INSTR
INKEY$ INPUT$ EOF LOC LOF CVI CVS CVD MKI$ MKS$ MKD$
ERR ERL DATE$ TIME$ TIMER CSRLIN LPOS ENVIRON$
INP STICK STRIG PEN VARPTR VARPTR$
VarType IsEmpty IsNull TypeName CVar
```

`PRINT` の中では `TAB(` と `SPC(` も使えます。
`MID$` は参照のみで、`MID$(A$,1,1)="X"` のような代入文は
この 6502 版のソースにはないため実装していません。

### 演算子

優先順位は GW-BASIC の `OPTAB` に合わせています。

```text
IMP (40) < EQV (50) < XOR (60) < OR (70) < AND (80) < NOT (90) < 関係 (100)
        < + - (121) < MOD (122) < \ (123) < * / (124)
        < 単項マイナス (125) < ^ (127)
```

関係演算子は `> >= = <= < <>`。結果は真が `-1`、偽が `0` です。
文字列の比較と `+` による連結にも対応します。
`AND` / `OR` / `XOR` / `EQV` / `IMP` / `NOT` は 16 ビット整数として
計算されます。

### 数値

- SINGLE は有効数字 7 桁、DOUBLE は 16 桁で表示します。
- 正の数の先頭には空白が付きます（`PRINT 1` → ` 1 `）。
- `0.5` は `.5`、`0.001` は `1E-03`、`1000000000` は `1E+09`。
- `STR$(42)` も正の符号位置に空白を含む `" 42"` になります。
- 文字列は最大 255 バイトです。
- 変数名は最大 40 文字まで有効です。
- `A` / `A!` は SINGLE、`A#` は DOUBLE、`A%` は 16 ビット整数、
  `A$` は文字列です。
- `DEFINT` / `DEFSNG` / `DEFDBL` / `DEFSTR` で接尾辞なし変数の
  既定型を指定できます。`DEFVAR` は Variant を既定型にします。
- Variant は `Empty` / `Null` / 整数 / SINGLE / DOUBLE / 文字列を
  保持できます。宣言は `DIM V AS VARIANT` または `DEFVAR V` です。
- 行番号は 0〜65529 です。

### プログラムの保存形式

R03 から、入力行はソースの文字列のまま記憶します（文字列・REM・DATA・
`'` のコメント以外を大文字にそろえる。`?` は `PRINT` と表示）。字句は
flex、構文は bison で書いてあり（`src/compiler/lexer.l`・`parser.y`）、
**予約語は語の単位でだけ予約語になります**。`TOTAL`・`PRINTX`・`SCORE`
は変数名で、`FORI=1TO10` のように詰めて書いた形は通りません
（`FOR I=1 TO 10` と書く）。R02 までは 6502 版と同じく予約語を 1 バイトの
トークンに置き換えて記憶し、名前の途中の予約語も切り出していました。

## エラー

既定ではオリジナルの 2 文字コードを表示します。

```text
?NF ERROR     NEXT WITHOUT FOR
?SN ERROR     SYNTAX
?RG ERROR     RETURN WITHOUT GOSUB
?OD ERROR     OUT OF DATA
?FC ERROR     ILLEGAL QUANTITY
?OV ERROR     OVERFLOW
?OM ERROR     OUT OF MEMORY
?US ERROR     UNDEF'D STATEMENT
?BS ERROR     BAD SUBSCRIPT
?DD ERROR     REDIM'D ARRAY
?/0 ERROR     DIVISION BY ZERO
?ID ERROR     ILLEGAL DIRECT
?TM ERROR     TYPE MISMATCH
?LS ERROR     STRING TOO LONG
?ST ERROR     FORMULA TOO COMPLEX
?CN ERROR     CAN'T CONTINUE
?UF ERROR     UNDEF'D FUNCTION
?WH ERROR     WHILE WITHOUT WEND
?WE ERROR     WEND WITHOUT WHILE
?UL ERROR     UNDEFINED LINE
?NR ERROR     NO RESUME
?RW ERROR     RESUME WITHOUT ERROR
```

プログラム実行中のエラーは `?SN ERROR IN 20` のように行番号を付けます。
`--long-errors` を指定すると `?SYNTAX ERROR IN 20` の形式になります。

## オリジナルとの違い・制限

現時点は「動く移植の土台」であり、6502 版とビット単位で同一ではありません。

1. **浮動小数点演算**
   SINGLE は内部の `double` を 32 ビット仮数相当に丸めて扱い、7 桁で
   表示します。DOUBLE は `double` の精度を保ち、16 桁で表示します。
   MBF (Microsoft Binary Format) のルーチンをそのまま移植したものでは
   ないため、最下位桁で差が出ることがあります。
   `SIN` / `LOG` / `EXP` / `ATN` などは libm を使っています。

2. **RND**
   初期値 `RND(0)` は ROM の初期値に合わせていますが、その後の乱数列は
   独自の LCG です。6502 版と同じ系列ではありません。

3. **PEEK / POKE / WAIT / USR**
   64 KiB のエミュレート・メモリに対する読み書きです。実機の I/O や
   プログラム本体のメモリには対応しません。`USR(x)` は常に 0 を返します。

4. **LOAD / SAVE / MERGE**
   オリジナルの Apple 版ではホスト依存でした。この移植では POSIX の
   ファイルに ASCII 形式（`10 PRINT "..."`）で保存・読み込みします。
   GW-BASIC のトークン化バイナリ形式には対応しません。`MERGE` も ASCII
   形式のファイルを現在のプログラムへ追加します。

5. **端末とプラットフォーム機能**
   行編集は端末のカノニカルモードに任せています。オリジナルの `_`
   （1 文字削除）や `@`（行削除）はありません。`INKEY$` は termios を
   非ブロッキングに読みます。`FILES` / `KILL` / `NAME` / `MKDIR` /
   `RMDIR` / `CHDIR` / `SHELL` / `SYSTEM` / `CLS` / `LOCATE` / `COLOR` /
   `WIDTH` は POSIX コンソール向けに実装しています。`SOUND` / `PLAY` は
   端末ベルを鳴らし、`OUT` / `INP` / `SCREEN` / `STICK` / `STRIG` / `PEN`
   は互換性のためのスタブです。

6. **入力**
   `INPUT` / `LINE INPUT` / `DEF FN` は直接実行モードでは
   `?ID ERROR` になります。プログラム中で使ってください。
   非対話モードでは `INPUT` の入力行をエコーします。

7. **その他**
   `TIME` / `TI$` / `STATUS`、`CMD` / `SYS` / `VERIFY`、グラフィックス
   は実装していません。`NULL` は構文を受け付けますが、改行後の NUL 出力は
   行いません。`EDIT` は GW-BASIC のカーソル編集ではなく、対象行を表示して
   置換行を読み込む簡易版です。

## 構成

```text
include/sgbasic/vm.h         Value、命令セット、Code、VM、ターゲット API
include/sgbasic/compiler.h   Program、コンパイラ API
include/sgbasic/target.h     プラットフォーム抽象
include/sgbasic/version.h    プロジェクト名・リビジョン

src/compiler/lexer.l         字句（flex）。予約語の表は keywords.def
src/compiler/parser.y        構文（bison）。1 行 → 構文木（ast.h）
src/compiler/frontend.c      構文木の置き場・LIST の正規化・RENUM
src/compiler/codegen.c       構文木 → レジスタ・バイトコード
src/compiler/program.c       行番号・ラベル付きプログラムの保存、LOAD/SAVE
src/compiler/commands.c      AUTO/RENUM/DELETE/EDIT/MERGE/RUN など
src/compiler/compiler_host.c VM からコンパイラを呼ぶホスト接続
src/compiler/serialize.c     .sgb コンテナと生バイトコード入出力

src/vm/value.c               MBF 風の丸めと FOUT 形式の数値表示
src/vm/vars.c                変数・配列・宣言・COMMON
src/vm/core.c                VM ライフサイクル、出力、エラー、シンボル解決
src/vm/exec.c                レジスタ・バイトコード実行器
src/vm/builtins.c            組込み関数
src/vm/print.c               PRINT/INPUT/READ/FIELD の実行時処理
src/vm/fileio.c              ランダム／シーケンシャルファイル

src/target/posix/            POSIX コンソール・ファイル・シェル
src/target/minimal/          移植性重視の最小 C ターゲット
src/target/sgnano/           sgnano SGX ターゲット（画面モード 0・1・2）
targets/sgnano/build.sh      sgbasic.sgx のビルド
src/main.c                   REPL、-C、コマンドライン

libsgbasic.a                 VM
libsgbasiccompiler.a         コンパイラ
libsgbasictarget_posix.a     POSIX ターゲット
libsgbasictarget_minimal.a   minimal ターゲット
tests/                       回帰テスト
examples/                    サンプルプログラム
docs/                        言語仕様・アーキテクチャ
research/                    GW-BASIC 研究環境と仕様比較
reference/                   公開された 6502 アセンブラ・ソース（MIT）
CHANGELOG.md                 リビジョン履歴
```

## テスト

```sh
make test
```

`tests/run_tests.py` が、数値表示、文字列関数、FOR/NEXT、GOSUB、
配列、DATA/READ、INPUT、ELSE、WHILE/WEND、SWAP/ERASE、OPTION BASE、
GW-BASIC 互換関数、PRINT USING、ON ERROR / RESUME、INKEY$ / INPUT$、
ランダムファイル I/O、シーケンシャルファイル I/O、AUTO / RENUM /
DELETE / EDIT / MERGE、CHAIN / COMMON、ラベル付き行番号なしプログラム、
Variant、プラットフォーム機能、`.sgb` バイトコードの生成と実行、エラー、
LIST、SAVE/LOAD、RUN "file"、ファイル指定時の自動実行と実行時間表示、
Mandelbrot ベンチマークなどを実行して標準出力を厳密に比較します。

## 今後の作業

- 6502 の MBF 演算ルーチン（FADD/FMULT/FDIV/FIN/FOUT など）を
  正確に移植し、最下位桁まで一致させる。
- 6502 版の SIN/COS/LOG/EXP/ATN の多項式と RND 系列を移植する。
- 64 KiB メモリ・モデル、文字列ガベージコレクション、`FRE` の
  値をオリジナルに近づける。
- `USR` やメモリマップド I/O のフックを追加する。
- 6502 版の他の構成（Commodore PET など）との差分オプション。

## ライセンス

SG BASIC の C コードは MIT License（[`LICENSE`](LICENSE)）です。
オリジナルの 6502 ソースは Microsoft Corporation の MIT License
（[`LICENSE-MICROSOFT`](LICENSE-MICROSOFT)）で、`reference/` に
そのまま収録しています。詳細は [`NOTICE.md`](NOTICE.md) を参照してください。
