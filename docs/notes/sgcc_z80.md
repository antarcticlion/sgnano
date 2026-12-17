# sgcc の Z80（CP/M-80 .COM）

2026-12-15。ユーザーの指示「Z80 アセンブラの次は sgcc の Z80 対応」による。
`apps/sgcc/target_z80.c` を追加し、`sgcc --target=z80` で CP/M-80 の
`.COM`（0x0100 から始まるフラットなバイナリ）を直接出力する。

## 使い方

```
sgcc --target=z80 [--cpu=z80] input.c -o output.com
```

- 別名: `--target=cpm80`、`--target=cpm-z80`、`--target=cpm80-z80`。
- 拡張子を省いた既定の出力名は `a.com`。
- `--cpu` は `z80`（既定）。`z180` / `hd64180` は
  `Z80: Z180 is not supported yet (future work)` のエラー。未知の CPU もエラー。
- プリプロセッサには `__SGCC_Z80__`・`__Z80__`・`__CPM80__`・
  `__SGCC_CPM80__`・`__SIZEOF_INT__=2`・`__SIZEOF_LONG__=4`・
  `__SIZEOF_POINTER__=2`・`__CHAR_UNSIGNED__=1` を出す。

## データモデルと出力形式

- `char` 8・`int` 16・`long` 32・ポインタ 16 ビット、リトルエンディアン、
  `char` は符号なし。
- 出力は **CP/M-80 の `.COM`**。先頭は 0x0100 からのコードで、ヘッダや
  再配置表は無い。
  - 0x0100: `JP __start`
  - 0x0103〜0x0122: 32 バイトの作業場（固定番地）
  - 0x0123 以降: 起動コード・関数・ランタイム・グローバル変数・文字列
  - 末尾: ソフトウェアスタック 1024 バイトとハードウェアスタック 1024 バイト
- 作業場は 0x0103 からの固定番地。`ZP_SP` 0..1、`ZP_FP` 2..3、
  `ZP_PTR` 4..5、`ZP_RES` 6..9、`ZP_OP` 10..13、`ZP_TMP` 14..17、
  `ZP_TMP2` 18..21、`ZP_SC` 22..25、`ZP_CMP` 26..29 を使う。
- 起動コードは `SP=__hw_stack_top`、`ZP_SP=ZP_FP=__stack_top` にして
  `main` を呼び、戻ったら BDOS 0 番（`LD C,0; CALL 5`）で終了する。

## コード生成

- 式の結果は `ZP_RES`、二項演算の左辺は `ZP_OP`。関数の局所変数と引数は
  ソフトウェアスタック（`ZP_SP` / `ZP_FP`）に置き、式の途中の値は
  ハードウェアスタック（`PUSH AF` / `POP AF`）に短く退避する。
- 引数は右から左へソフトウェアスタックへ積み、呼ぶ側が片づける。
  戻り値は `ZP_RES` に残す（呼び手は `ZP_RES` を読む）。
- 関数は古い FP をソフトウェアスタックへ退避し、局所領域を確保して
  引数を写す。エピローグで FP と SP を戻す。
- 比較は `__z80_cmp`（符号付き/なし、2/4 バイト、EQ/NE/LT/LE）を呼ぶ。
- 掛け算・割り算・余り・シフト（16/32 ビット、符号付き/なし）と
  `memcpy` はランタイムの補助ルーチンを必要に応じて出す。
- 条件分岐は Z80 の `JP cc,nn`（絶対番地）で出す。相対分岐の範囲を
  気にしなくてよい。
- ランタイム（利用者が定義していなければ内蔵）: `putchar`・`puts`
  （文字列と CR LF）・`putint`（符号付き 10 進）・`exit`/`abort`（BDOS 0）・
  `strlen`・`strcmp`・`strcpy`・`strncpy`・`memcpy`・`memset`・`memcmp`。
  `malloc`/`calloc`/`realloc` は 0 を返すだけ、`free` などは何もしない。
  BDOS は `LD E,A; LD C,機能番号; CALL 5` で呼ぶ。

## 確かめたこと

- ホスト: `scripts/test_sgcc_z80.py` **38 OK / 0 NG**。
  - ホストで作った sgcc で `.COM` を作り、
    `scripts/host_cpu/run_cpm80.c`（0x0100 に読み、`CALL 5` を止めて
    BDOS の関数 2/9/0 を模擬する）と `apps/lib/cpu/cpu_z80.c` で実行する。
  - `CORE_OK` の総合 C テスト（型の大きさ・構造体・共用体・enum・配列・
    ポインタ・関数ポインタ・再帰・引数の順番と型・大きな局所枠・
    グローバル初期化子・文字列・短絡評価・三項・文式・
    switch/continue/break/goto/do・long の四則/剰余/シフト・
    符号付き/なしの比較・インクリメント）を通す。
  - `RUNTIME_SRC` の画面出力（`puts` の CR LF、`putchar`、`putint(-32768)`、
    文字列関数の結果）をバイト単位で確認。
  - 16/32 ビットのビット反転、`--cpu=z80`、`--target=cpm80` などの別名、
    マクロ、エラー（Z180/未知 CPU、浮動小数点、`long long`、構造体の
    引数と戻り値、`main` なし、未定義シンボル）を確認。
- 回帰: `scripts/test_sgcc.py` **155 OK / 0 NG**、
  `scripts/test_sgcc_x86.py` **4 OK / 0 NG**、
  `scripts/test_sgcc_6502.py` **88 OK / 0 NG**、
  `scripts/test_make.py` **10 OK / 0 NG**、
  `scripts/test_comrun.py` **14 OK / 0 NG**。
- 静的解析: `target_z80.c`・`run_cpm80.c` の
  `cppcheck --check-level=exhaustive --enable=warning,style,performance,portability`
  は **0 件**。
- ファームの `build/sgx/sgcc.sgx` は **218,824 B**（`ninja -C build sgcc`）。
- 未確認: 実機 RP2350B 上の `sgcc` で Z80 の `.COM` を作る作業、実機の
  CP/M-80 環境（または `comrun` の Z80 モード）での実行。今回はホストの
  模擬 CP/M-80 ランナーだけで実行を確認した。
  **【追記 2026-12-15】ホストの `comrun` でも Z80 を自動判別して `core_z80.com` を
  実行できるようにした（`CORE_OK`、終了コード 0）。実機での確認はまだ。**

## まだできないこと（次の段）

- `argc`/`argv`（いまは 0 と NULL）。
- `printf` などの可変長関数、`malloc` の実体、ファイル I/O、`fopen` 系。
- 構造体・共用体の値渡しと戻り値（代入はバイト写しで対応）。
- 浮動小数点（`float`/`double`）と `long long`。
- Z180/HD64180 の追加命令（`--cpu=z180` は将来対応）。
- CP/M-80 の BDOS の全機能（いまのランナーは 2/9/0 だけ）。
- `.COM` が TPA に収まる範囲の確認は 0xFD00 バイトまで。
