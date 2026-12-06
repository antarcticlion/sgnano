# SG BASIC アーキテクチャ

- 対象リビジョン: **R02.004**
- 最終更新: 2026-10-31

SG BASIC は、ターゲット依存部・コンパイラ・VM の 3 層に分かれています。
コンパイラと VM は独立した静的ライブラリで、フロントエンド (`src/main.c`)
が両方をリンクします。

```text
+-------------------------------+
| frontend: src/main.c          |
| REPL / -C / startup file      |
+---------------+---------------+
                |
      +---------+----------+
      |                    |
+-----v-------------+  +---v------------------+
| libsgbasiccompiler |  | libsgbasic.a       |
| tokens/program     |  | register VM        |
| compiler/commands  |  | values/vars/builtins|
| .sgb serialize     |  | files/EDIT runtime |
+---------+----------+  +---+------------------+
          |                 |
          +--------+--------+
                   |
          +--------v---------+
          | target library   |
          | posix / minimal  |
          | / sgnano         |
          +------------------+
```

## 1. レイヤとライブラリ

### `libsgbasiccompiler.a`

- `lexer.l`（flex）と `keywords.def`: 字句。予約語は語の単位で切る（R03）
- `parser.y`（bison）: 1 行を構文木（`ast.h`）にする
- `frontend.c`: 構文木の置き場、1 行の構文解析、LIST 用の正規化、RENUM の行番号探し
- `codegen.c`: 構文木からレジスタ・バイトコードを生成（R02 の手書きのコンパイラと同じ命令を出す）
- `program.c`: 行番号・ラベル付きプログラムの保存（正規化したソースの文字列）、LOAD/SAVE/MERGE
- `commands.c`: `AUTO` / `RENUM` / `DELETE` / `EDIT` / `MERGE` / `RUN` など
- `compiler_host.c`: VM からプログラム読み込み・保存・LIST を呼ぶ接続
- `serialize.c`: `.sgb` コンテナの読み書き

コンパイラは VM の公開ヘッダ (`sgbasic/vm.h`) を通じて `Value` や
`Code` を構築しますが、VM の実行器には依存しません。

### `libsgbasic.a`

- `core.c`: VM の初期化・破棄、出力、エラー、シンボル解決
- `exec.c`: バイトコード実行器（レジスタマシン）
- `builtins.c`: 組込み関数
- `print.c`: `PRINT` / `INPUT` / `READ` / `FIELD` の実行時処理
- `fileio.c`: ランダム／シーケンシャルファイル
- `value.c`: MBF 風の数値丸めと FOUT 形式の表示
- `vars.c`: 変数、配列、宣言、COMMON

VM はプログラムのソースやトークン列を実行時に解釈しません。実行するのは
コンパイラが生成した命令列だけです。

### ターゲットライブラリ

ターゲット依存処理は `SgTarget`（`include/sgbasic/target.h`）に集約して
います。コンソール、ファイル、ディレクトリ、環境変数、時計、シェル、
プロセス終了はすべてこの関数表を経由します。

- `libsgbasictarget_posix.a`: POSIX 版。termios の `INKEY$`、`opendir`、
  `system`、`chdir` などを実装。
- `libsgbasictarget_minimal.a`: ISO C 中心の最小版。ファイルと環境変数は
  使えるが、ディレクトリ一覧とシェルは未対応。
- `src/target/sgnano/`: sgnano SGX ターゲット。`make sgnano` で
  `sgbasic.sgx` を作る。SGX ABI 2.0 の公開 API だけを使い、画面モード
  0〜7（表示なし・テキスト・FB・ローレゾ・ビットマップ）を実装する。

ビルド時に選択します。

```sh
make TARGET=posix
make TARGET=minimal
make sgnano
```

## 2. VM はレジスタマシン

VM は値レジスタの配列を持ち、各命令はレジスタ番号と小さな即値・索引を
オペランドに取ります。

```c
typedef struct {
    uint16_t op;
    uint16_t line;     /* ERL/BREAK 用の内部行番号 */
    int32_t dst;
    int32_t a, b;
    int32_t imm;
} Instr;
```

コンパイラは式を評価するたびに一時レジスタを割り当て、文の終わりに
一時レジスタを解放します。変数・配列・定数・DATA・LValue は別の索引
テーブルに置かれ、命令からは索引で参照します。

代表的な命令:

```text
LOADK dst, const         定数ロード
LOADVAR dst, sym         変数ロード
STOREVAR sym, reg        変数ストア
ADD/SUB/MUL/DIV ...      レジスタ間演算
ARRAY_GET/ARRAY_SET      添字計算済みレジスタ列を使う配列アクセス
JMP/JZ/JNZ               分岐
CALL dst, builtin, args  組込み関数
CALL_USER dst, fn, arg   ユーザー定義関数
PRINT_BEGIN/ITEM/END     PRINT 系
FOR/NEXT, GOSUB/RETURN   制御構造
OPEN/CLOSE/FIELD/PUT/GET ファイル
```

`FOR` / `GOSUB` の制御フレーム、エラートラップ、`CONT` の再開位置は VM が
管理します。ユーザー定義関数は関数ごとの命令列を持ち、呼び出し時に
レジスタ窓を積み重ねます。

### 2.1 OOP

- `TypeDef` / `FieldDef` / `MethodDef` を `Code` に格納。
- `ProcDef` は `Sub` / `Function` の命令列、引数（`ByVal` / `ByRef`）、
  戻り値型、`Me` シンボルを持つ。
- オブジェクトは VM のハンドル表 (`SgObject`) で管理し、`VT_OBJECT`
  値は 0 を `Nothing` とするハンドルを保持する。
- `NEWOBJ` / `GETFIELD` / `SETFIELD` / `CALL_PROC` / `CALL_METHOD` 命令で
  生成・フィールド・手続き呼び出しを行う。
- `ReDim` / `LBound` / `UBound` は `Array` の動的再構築と境界取得を行う。

### 2.2 ビルトインクラス

`Machine` は型 1、`Sound` は型 2、`Socket` は型 3 として登録する
ビルトインクラスです。ユーザー定義の `Type` / `Class` は型 4 以降に
なります。

- `NEWOBJ` は通常のオブジェクトと同じくハンドルを作るが、フィールドは
  持たない。
- メンバは `GETFIELD` / `SETFIELD` / `CALL_METHOD` の名前で
  `src/vm/machine.c` へ振り分ける。`M.Mode` のようなプロパティと
  `M.PSet(...)` のようなメソッドの両方を扱う。
- `Machine` をそのまま書いた場合は `OP_MACHINE` が VM 内の
  シングルトン（`vm->machine_obj`）を返す。
- 画面・テキスト・HID の実体は `SgTarget` のフック
  (`screen_width`, `pset`, `pad_info`, `mouse_info`, `tablet_info` など)
  にある。ターゲットがフックを持たない場合は安全な既定値を返す。
- ローレゾ面は `lowres_*` フックでパターン・マップ・パレット・
  スクロール・表示を操作する。

### 2.3 `Sound` クラス

`Sound` は `src/vm/sound.c` にあり、sgnano のサウンド ABI を
`SgTarget` の `snd_*` / `seq_*` / `pcm_*` フックへ振り分けます。

- 通常の音源操作は `snd_note_on`、`snd_adsr`、`snd_wave` などを直接呼ぶ。
- `Play` / `Sfx` はターゲットのファイル API でデータを読み込み、
  `seq_play` / `seq_sfx` へ渡す。ファームがデータを写すので、呼び出し後
  すぐバッファを解放する。
- `PcmPlay` の標本はファームが再生中参照するため、VM がチャンネルごとに
  保持し、`PcmStop` / `PcmClose` / 次の再生で解放する。
- `Sound` をそのまま書いた場合は `OP_SOUNDOBJ` が VM 内の
  シングルトン（`vm->sound_obj`）を返す。

### 2.4 `Socket` クラス

`Socket` は `src/vm/socket.c` にあり、TCP / TLS の ABI を
`SgTarget` の `sock_*` フックへ振り分けます。接続ごとに BASIC の
オブジェクトが 1 つ対応し、`SgObject.native` にタイムアウト・状態・
相手アドレス・最後のエラーを保持します。

- `Connect` / `ConnectTLS` はターゲットの `sock_open` /
  `sock_open_tls` を呼ぶ。
- `StartTLS` は `sock_start_tls` を呼ぶ。失敗した接続は ABI の決まりに
  従って閉じる。
- `Read` / `Write` は `sock_read` / `sock_write` を呼び、結果を
  `Status` に残す。
- `Close` と VM の終了時は `sock_close` で接続を閉じる。
- `ConnectTLSFile` / `StartTLSFile` は CA ファイルをターゲットの
  ファイル API で読み込み、PEM として渡す。

### 2.5 sgnano のヒープ

sgnano ターゲットでは SDK の単一固定ヒープを使わず、
`src/target/sgnano/sgx_heap.c` のチャンク式ヒープを使う。

- 初期 512 KiB。
- 空きが 64 KiB 未満なら 256 KiB 追加。
- 空きが 512 KiB 以上なら、完全に空いた 256 KiB チャンクを返却。
- 総量は 512 KiB を下回らない。
- 256 KiB を超える単一確保では、必要サイズを 256 KiB 単位に切り上げた
  専用チャンクを確保する。

## 3. コンパイラ

`compiler_compile(Program *, VM *)` はプログラム全体を 1 つの `Code` に
変換します。

- 各式をレジスタ・バイトコードへ変換
- `IF` / `ELSE`、`WHILE` / `WEND` をジャンプ命令へ変換
- `GOTO` / `GOSUB` / `THEN` / `ELSE` / `ON ... GOTO` の行番号・ラベルを
  実行位置へ解決
- `DATA` をデータ表へ、`READ` を LValue 表へ変換
- `DEF FN` を独立した関数バイトコードへ変換
- `PRINT` / `INPUT` / `PRINT USING` を専用命令列へ変換

行番号とラベルの解決はプログラム全体をコンパイルした後に行います。
未定義の飛び先は、その命令が実行されたときに `?US ERROR` などになる
`ERROR` 命令へ置き換えます。

ダイレクトモードの 1 行も同じコンパイラで `Code` に変換し、VM で実行
します。`AUTO` / `RENUM` / `DELETE` / `EDIT` / `MERGE` / `LOAD` / `SAVE`
などプログラムを操作するコマンドはコンパイラ側の `commands.c` が処理
します。

## 4. `.sgb` バイトコードファイル

`-C` はプログラムを `.sgb` ファイルへ出力します。ファイルはテキストへ
逆変換せず、VM 用の命令列・定数・シンボル・DATA・LValue・行表を
そのまま格納します。

```sh
sgbasic -C program.bas
sgbasic -C -o out/program.sgb program.bas
sgbasic program.sgb
```

### 4.1 ヘッダ（先頭 32 バイト）

すべてリトルエンディアンです。

| オフセット | サイズ | 内容 |
|---|---|---|
| 0 | 8 | ASCII `SGBxxyyy`。`xx` = メジャー、`yyy` = マイナー |
| 8 | 2 | ヘッダサイズ（32） |
| 10 | 2 | バイトコード形式バージョン（現在 1） |
| 12 | 4 | フラグ（現在 0） |
| 16 | 4 | ペイロードサイズ（バイト） |
| 20 | 4 | 命令数 |
| 24 | 4 | 定数数 |
| 28 | 4 | シンボル数 |

R02.004 の先頭 8 バイトは `SGB02004` です。ロード時はこの署名と形式
バージョンを検査し、一致しないファイルは拒否します。

### 4.2 ペイロード

ヘッダの後ろに、次のセクションを順に格納します。

1. 命令列
2. 定数プール
3. シンボル表
4. ユーザー関数表（関数ごとの命令列を含む）
5. 最大レジスタ数
6. 行番号・ラベル対応表
7. DATA 表
8. LValue 表
9. INPUT 指定表
10. `ON ... GOTO/GOSUB` の飛び先表
11. エントリ位置
12. タイトル

整数はリトルエンディアン、`Value` は型・倍精度ビット列・長さ・文字列
領域を固定長で格納します。ポインタは保存せず、すべて索引へ変換します。

## 5. エラーと実行状態

コンパイル時の構文エラーと実行時エラーは同じ `ErrCode` とエラー表示
ルーチンを使います。実行時エラーは `ON ERROR GOTO` のトラップ先へ
longjmp し、`RESUME` / `RESUME NEXT` で再開します。`STOP` / `END` は
`CONT` 用の命令位置を保存します。

## 6. sgnano ターゲット

`src/target/sgnano/` は sgnano の外部実行ファイル（SGX、ABI 2.0）向けの
ターゲットです。`make sgnano` が `sgbasic.sgx` を生成します。sgnano の
リポジトリや SDK は変更せず、`sdk/sgx/` の公開ヘッダ・crt0・libc の口・
リンカ台本だけを使用します。

- 画面モード: sgnano の `SGX_MODE_OFF` / `SGX_MODE_TEXT` /
  `SGX_MODE_TEXT_FB` / `SGX_MODE_TEXT_LR_C8` / `SGX_MODE_TEXT_LR_C4` /
  `SGX_MODE_TEXT_LR` / `SGX_MODE_LR` / `SGX_MODE_TEXT_BM8` を
  BASIC の `SCREEN 0`〜`7` に対応。モード 3〜6 はローレゾ面、
  モード 7 は 320×200×8 のビットマップを使う。
- `Machine` クラスは FB・テキスト面・ローレゾ面・ビットマップ・
  USB パッド・マウス・タブレット・キーボードのフックを呼ぶ。
- `Sound` クラスは `snd_*`（4 ポート）、`seq_*`（SMF/SGT）、
  `pcm_*`（PCM ミキサー）のフックを呼ぶ。
- `Socket` クラスは `sock_*`（TCP / TLS 1.2）のフックを呼ぶ。
- 出力: SGX の `term_write`（テキスト端末）。
- 入力: `term_getline`、`key(false)`、`key(true)`、`key_down`、
  `pad`、`mouse`、`tablet`。
- ファイル: SGX の `read_file` / `write_file` を使うメモリバックの
  `SgFile`。ランダムファイルとシーケンシャルファイルを同じ API で扱う。
- ファイル一覧: `api->list`。`CHDIR` はターゲット側のカレントパスを
  切り替える。
- ヒープ: `src/target/sgnano/sgx_heap.c` の 256 KiB チャンク式。
  初期 512 KiB、空き 64 KiB 未満で増加、空き 512 KiB 以上で返却。
  スタックは SGX ヘッダで 256 KiB を要求する。
- 起動時は画面モード 1。`SGX_F_WAIT_KEY` を設定しているため、プログラム
  終了後に出力を確認できる。

## 7. 拡張方法

- 新しい文・関数: `vm.h` の命令または `BuiltinId` を追加し、コンパイラの
  `compile_statement` / `expr_compile` と VM の実行器へ実装を追加。
- 新しいプラットフォーム: `SgTarget` を実装した `src/target/<name>/` を
  追加し、`make TARGET=<name>` でビルド。
- 新しいバイトコード形式: `BASIC_BC_VERSION` と `serialize.c` を更新。
  ヘッダ先頭の `SGBxxyyy` は言語リビジョンと連動します。
