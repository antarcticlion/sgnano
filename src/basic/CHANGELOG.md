# リビジョン履歴

SG BASIC のリビジョンは `Rxx.yyy` 形式です。

- `xx`: メジャーリビジョン。指示があったときだけ上げます。
- `yyy`: マイナーリビジョン。言語仕様を変更するたびに上げます。
- 現在のリビジョンは [`include/sgbasic/version.h`](include/sgbasic/version.h) で管理し、起動バナーと
  `--version` に表示します。
- リビジョンを変更したら、このファイルに日付と変更内容を追記します。

## R02.004 への追記 - 2026-10-31（sgnano ターゲットの修正。言語仕様は変えないのでリビジョンはそのまま）

- sgnano: `src/target/sgnano/sgx_libc.c` に newlib の再入用の確保の口（`_malloc_r` / `_free_r` / `_realloc_r` / `_calloc_r`）を追加。
  `strdup` などが NULL を返し、実機で `LOAD` と起動時のファイル指定がすべて `?FILE ERROR` / `cannot load` になっていた。
- sgnano 実機で `examples/sgnano/*.bas` を確認（SGX ABI 3.0、sgnano 側の修正: UART から REPL に打てなかった件・止まらないプログラムを 2 秒後に SIGKILL で終わらせる件）。

## R02.004 - 2026-10-31

- ビルトイン `Socket` クラスを追加し、sgnano の TCP / TLS ABI を接続。
  - `Connect` / `ConnectTLS` / `ConnectTLSFile`。
  - 接続済み TCP を TLS へ替える `StartTLS` / `StartTLSFile`。
  - `Write` / `WriteLine` / `Read` / `ReadLine` / `ReadAll`。
  - `Connected` / `Closed` / `Available` / `Status` / `Error` /
    `PeerIP` / `PeerPort` / `TLS` / `Timeout`。
  - 接続ごとに BASIC オブジェクトがネイティブ状態を持ち、複数接続が可能。
  - `Dim S As New Socket` と、そのまま使える `Socket` シングルトン。
- CA 証明書は文字列（最大 255 バイト）のほか、ファイルから読み込む
  `ConnectTLSFile` / `StartTLSFile` に対応。
- POSIX ターゲットでは TCP を実装し、TLS は未対応として理由を返す。
- `Socket` を型 3 として登録。ユーザー定義型は型 4 以降になる。
- サンプル `examples/sgnano/socket.bas` を追加。
- リビジョンを R02.004 に更新。`.sgb` の署名は `SGB02004`。

## R02.003 - 2026-10-31

- ビルトイン `Sound` クラスを追加し、sgnano のサウンド ABI を接続。
  - `Open`、`Channels`、`NoteOn` / `NoteOff`、`Volume` / `Expression`、
    `Adsr`、`Wave`、`Bend`、`Freq`、`AllOff`、`Master`。
  - `Mode` / `SetMode` / `Level` / `Phase`。
  - シーケンサー: `Play`（SMF/SGT）、`Stop`、`Pause` / `Resume`、
    `Playing` / `Paused` / `Position` / `Length`、`Tempo`、
    `Sfx` / `SfxStop` / `SfxPlaying`、`Reserve`。
  - PCM: `PcmOpen` / `PcmClose` / `PcmPlay` / `PcmSetVolume` /
    `PcmStop` / `PcmPlaying`。PCM の標本は再生中 VM が保持する。
  - `LastError` で直近のエラーを取得。
  - `Dim S As New Sound` と、そのまま使える `Sound` シングルトン。
- `SOUND` はプラットフォームトークンのまま、`Sound` クラス名としても
  解析できるようにした。
- 画面と同様、POSIX / minimal にはサウンドのスタブを追加。
- サンプル `examples/sgnano/sound.bas` を追加。
- リビジョンを R02.003 に更新。`.sgb` の署名は `SGB02003`。

## R02.002 - 2026-10-31

- ビルトイン `Machine` クラスを追加。
  - 画面モード、FB ページ、表示ページ、FB／テキスト面の表示切り替え。
  - `PSet` / `PGet` / `Line` / `Rect` / `FillRect` / `Triangle` /
    `FillTriangle` / `Cls` / `WaitFrames` / `RGB` / `Palette`。
  - テキスト面の `TextPut` / `TextGet` / `TextAttrAt` / `TextClear` /
    `Locate`、文字属性。
  - ローレゾ面の `LrPattern` / `LrMap` / `LrPalette` / `LrScroll` /
    `LrShow` / `LrObjShow` / `LrCommit`。
  - USB パッド、マウス、ペンタブレット、キーボードの状態取得。
  - `Dim M As New Machine` と、そのまま使える `Machine` シングルトン。
- sgnano の画面モード 3〜7 に対応。
  - 3: テキスト + ローレゾ + CLUT8 FB
  - 4: テキスト + ローレゾ + CLUT4 FB
  - 5: テキスト + ローレゾ
  - 6: ローレゾのみ
  - 7: テキスト（25 行）+ 320×200×8 ビットマップ
  - `SCREEN モード, フラグ` の第 2 引数で `SGX_MODE_NO_TEXT` を指定可能。
- `PSET` / `CLS` をモード 3・4・7（および FB のあるモード）へ拡張。
- POSIX / minimal ターゲットに仮想画面と HID のスタブを追加。
- リビジョンを R02.002 に更新。`.sgb` の署名は `SGB02002`。

## R02.001 - 2026-10-31

- sgnano SGX ターゲットを追加。
  - `sgbasic.sgx` を生成。sgnano 本体や SDK には変更を加えない。
  - SGX ABI 2.0 の公開 API のみを使用。
  - 画面モード 0（表示なし）、1（テキスト）、2（テキスト + FB）に対応。
  - `SCREEN 0` / `SCREEN 1` / `SCREEN 2` で切り替え。
  - SGX のファイル API を使うメモリバックのシーケンシャル／ランダムファイル。
  - SGX のテキスト端末、キー入力、時計、ディレクトリ一覧、PSRAM ヒープを使用。
- 言語仕様を Visual Basic 方向へ拡張。
  - `Sub` / `Function`（`ByVal` / `ByRef`、再帰、関数名への代入、`Exit`）
  - `Type ... End Type` と `Class ... End Class`
  - `New`、`Set`、`Nothing`、`Me`
  - クラスのフィールド、メソッド、`Class_Initialize`
  - `Dim ... As 型` / `Dim ... As New クラス`
  - 動的配列 `Dim A()` / `ReDim` / `ReDim Preserve` / `LBound` / `UBound`
  - 構造体・クラスの配列、オブジェクトの参照代入
- sgnano の画面モード 2 向けに `PSET` / `RGB` / `ATTR` / `COLOR` を追加。
- sgnano のサンプル `mandel` / `hat` / `m640` を BASIC へ移植
  (`examples/sgnano/`)。
- sgnano ヒープを 256 KiB 単位の伸縮式に変更。
  - 初期 512 KiB、空き 64 KiB 未満で 256 KiB 増加。
  - 空き 512 KiB 以上で完全に空いた 256 KiB チャンクを返却。
  - 512 KiB を下回らない。PSRAM アリーナの空きに応じて必要分だけ確保。
- コンパイラ／プログラム入出力をターゲットのファイル API 経由に変更。
  - POSIX 以外のターゲットでも `LOAD` / `SAVE` / `MERGE` / `.sgb` を扱える。
- リビジョンを R02.001 に更新。`.sgb` の署名は `SGB02001`。

## R01.006 - 2026-10-31

- 内部構造をターゲット依存部・コンパイラ・VM の 3 層に分離。
  - `libsgbasic.a`: レジスタ VM
  - `libsgbasiccompiler.a`: トークナイザ、プログラム管理、バイトコード・コンパイラ
  - `libsgbasictarget_posix.a` / `libsgbasictarget_minimal.a`: ターゲット
- VM をレジスタマシンとして実装。
  - 式・制御構文・関数・ファイル操作をレジスタ・バイトコードへコンパイル。
  - ユーザー定義関数は関数ごとの命令列とレジスタ窓で実行。
- 複数プラットフォーム対応。
  - `SgTarget` 抽象を追加し、POSIX 版と minimal 版を用意。
  - `make TARGET=posix` / `make TARGET=minimal` で選択。
- POSIX 版に `-C` バイトコード出力モードを追加。
  - 出力拡張子は `.sgb`。`-o` で出力先を指定可能。
  - ファイル先頭 32 バイトはヘッダ。最初の 8 バイトは
    `SGBxxyyy`（メジャー・マイナーリビジョン）。
  - `.sgb` を直接実行・`LOAD` できる。
- ドキュメントに [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) を追加。

## R01.005 - 2026-10-31

- プログラム編集コマンド `AUTO` / `RENUM` / `DELETE` / `EDIT` を追加。
- `MERGE` / `CHAIN` / `COMMON` を追加。
- シーケンシャルファイル I/O を追加。
  - `OPEN ... FOR INPUT/OUTPUT/APPEND`、`OPEN "I"/"O"/"A",...`
  - `PRINT#` / `WRITE#` / `INPUT#` / `LINE INPUT#`
  - シーケンシャルファイルの `LOC` / `LOF` / `EOF`
- POSIX 向けプラットフォーム機能を追加。
  - `FILES` / `KILL` / `NAME` / `MKDIR` / `RMDIR` / `CHDIR`
  - `SHELL` / `SYSTEM` / `CLS` / `LOCATE` / `COLOR` / `WIDTH`
  - `BEEP` / `SOUND` / `PLAY` / `OUT` / `SCREEN` / `ENVIRON`
  - `DATE$` / `TIME$` / `TIMER` / `CSRLIN` / `LPOS` / `ENVIRON$`
  - `INP` / `STICK` / `STRIG` / `PEN` / `VARPTR` / `VARPTR$`
- ファイルプログラムで行番号を省略できるようにした。
  - 省略行には内部実行番号 10,20,30,... を割り当てる。
  - ラベル `名前:` と `GOTO` / `GOSUB` / `THEN` / `ELSE` /
    `RESTORE` / `RUN` / `RESUME` / `ON ... GOTO` のラベル指定に対応。
  - REPL からのプログラム入力は従来どおり行番号必須。
- VB の Variant 型を追加。
  - `VT_EMPTY` / `VT_NULL` / Variant コンテナ
  - `DIM ... AS VARIANT`、`DEFVAR`
  - `VarType` / `IsEmpty` / `IsNull` / `TypeName` / `CVar`
  - `Empty` / `Null` 定数と Null の伝播

## R01.004 - 2026-10-31

- `PRINT USING` を追加。
- `ON ERROR GOTO` / `RESUME` / `RESUME NEXT` / `ERROR` /
  `ERR` / `ERL` を追加。
- `GET` を GW-BASIC のランダムファイル読み込みに変更。
  - キー入力は `INKEY$` / `INPUT$` に移行。
- ランダムファイル I/O を追加。
  - `OPEN ... FOR RANDOM AS #n LEN=`
  - `OPEN "R",#n,"file",len`
  - `CLOSE`, `FIELD`, `LSET`, `RSET`, `PUT`, `GET`
  - `LOC`, `LOF`, `EOF`
  - `CVI`, `CVS`, `CVD`, `MKI$`, `MKS$`, `MKD$`
- `INKEY$` / `INPUT$` を追加。

## R01.003 - 2026-10-31

- 行番号の上限を GW-BASIC と同じ 65529 に変更。
- データ型を GW-BASIC に合わせて拡張。
  - SINGLE (`!`)、DOUBLE (`#`) を追加。
  - `DEFINT` / `DEFSNG` / `DEFDBL` / `DEFSTR` を追加。
  - `&H` / `&O` リテラル、`D` 指数、型サフィックスに対応。
- 変数名を最大 40 文字まで有意に変更。
  - 予約語の直後に英数字または `.` が続く場合はトークン化しない
    GW-BASIC の規則に変更。
- 配列の最大次元数を 60 に変更。
- 演算子を GW-BASIC に合わせて拡張。
  - `\`、`MOD`、`XOR`、`EQV`、`IMP` を追加。
  - 関係演算の真を `-1` に変更。
  - 演算子の優先順位を GW-BASIC の `OPTAB` に合わせた。
- `CSNG` / `CDBL` を追加。
- SINGLE は 7 桁、DOUBLE は 16 桁の有効数字で表示。

## R01.002 - 2026-10-31

- GW-BASIC 調査結果から、小規模な互換機能を追加。
  - `ELSE`、`WHILE` / `WEND`
  - `FIX`、`CINT`、`SPACE$`、`STRING$`、`HEX$`、`OCT$`、`INSTR`
  - `SWAP`、`ERASE`、`OPTION BASE`
  - `LINE INPUT`、`WRITE`
  - `RANDOMIZE`、`TRON` / `TROFF`
  - `RETURN 行番号`、`RESTORE 行番号`
  - `RUN "ファイル"`、`CLEAR` の引数
- 配列の下限を `OPTION BASE 0/1` で指定できるようにした。
- エラー `?WH ERROR` / `?WE ERROR` を追加。
- 起動バナーのマイクロソフト行に GW-BASIC の年を追加。
  `Copyright (C) Microsoft 1978, 1983`
- 言語仕様書、README、比較レポートを R01.002 に更新。

## R01.001 - 2026-10-31

- リビジョン管理を開始（初期リビジョン R01.001）。
- プロジェクト名を SG BASIC に変更し、実行ファイル名を `sgbasic` に変更。
- 言語仕様書 [`docs/LANGUAGE.md`](docs/LANGUAGE.md) を追加。
- 起動時にプログラムファイルを指定すると自動実行し、`END` または
  最終行への到達で `EXECUTION TIME: ... SEC` を表示するようにした。
  ファイル指定時は起動時の `OK` を表示せず、実行終了後は REPL に入らず
  シェルへ戻る。
- ベンチマーク用に [`examples/mandel.bas`](examples/mandel.bas) と
  `make bench` を追加。マンデルブロ集合は 16 段階の文字で表示する。
- GW-BASIC の POSIX 研究環境
  [`research/gwbasic-posix/`](research/gwbasic-posix/) と仕様比較
  [`research/GWBASIC-SPEC-COMPARISON.md`](research/GWBASIC-SPEC-COMPARISON.md)
  を追加。言語仕様そのものは変更していない。
- 起動時の先頭に次のバナーを表示するようにした。

  ```text
  SG BASIC Rev01.001
  Copyright (C) antarcticlion. 2026
   Copyright (C) Microsoft 1978
  ```

- Microsoft の年は、`reference/m6502.asm` の起動文字列
  `COPYRIGHT 1978 MICROSOFT` に合わせた。
