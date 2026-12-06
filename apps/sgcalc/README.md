# SGCALC — sgnano 用表計算アプリ（R02.004）

sgnano のビルトイン表計算です。2026-11-04 にサブプロジェクトから `apps/sgcalc/` へ取り込み、ファームウェアに埋め込んでいます（外部の `.sgx` としても動きます）。Lotus 1-2-3 風の
3 行コントロールパネル + 罫線付きグリッド + ファイラー風のファンクションキー/
ステータス行で、セルの入力・削除、
文字色・背景色、行の高さ・列幅、内容に合わせた自動調整、`SUM` などの組み込み関数、
CSV / LibreOffice（`.ods` / `.fods`）の読み書き、FB（640x480 CLUT8）に描く
棒・折れ線・混合・円グラフを備えています。

- 画面モード: **3**（テキスト + ローレゾ + CLUT8 FB）
- **ローレゾは使いません**。起動時に BG/オブジェクトを明示的にオフにし、
  パターン・マップ・パレットには触りません。
- グリッドは 80x30 のテキスト面、グラフは FB に描きます。グラフの文字は
  テキスト面を背景透過にして重ねています。
- SGX ABI **3.2**。ビルトインの像はファイラーの F12、`.ods` / `.fods` / `.csv` の Enter、シェルの `sgcalc` から起動できます。

## 起動のしかた（ビルトイン）

sgnano のファームウェアは `apps/sgcalc` をビルド時に埋め込みます。`sgcalc.sgx` を
S: や USB メモリに置かなくても使えます。

| どこから | 操作 |
|---|---|
| ファイラー | **F12**（新規の表） |
| ファイラー | `.ods` / `.fods` / `.csv` を選んで **Enter**（そのファイルを開く） |
| シェル sgsh | `sgcalc [file]` |

終了は `Ctrl+Q`（`Alt+F12` でも可）。`ESC` はアプリ内のキャンセルです。
外部の `sgcalc.sgx` をファイラーから起動する道も残しています。

## リビジョン

現在のバージョンは **R02.004** です（R02.004 はグラフ指示セルと描き順の改善。R02.003 はメニューの色とメッセージの国際化。R02.002 は状態の行の訳の直し。R02.001 は 2026-11-16。マクロが動いたので R01.007 から振り直した。以後は sgnano 本体の `apps/sgcalc` で管理する。以前の別のリポジトリは R01.006 で止まっている）。

- 形式: `Rxx.yyy`
- マイナー `yyy`: 機能追加・不具合修正のたびに +1
- メジャー `xx`: 指示があったときだけ上げる
- プログラムを変更しないときはバージョンを変えない
- 定義は `src/version.h`、履歴は `CHANGELOG.md`、git タグは `R01.001` / `R01.002` / `R01.003` / `R01.004` / `R01.005` / `R01.006`

バージョン番号は About（`5 Help` → `About`）にも表示されます。

操作の詳細は **[MANUAL.md](MANUAL.md)** を参照してください。

## ビルド

```sh
make test          # ホストでコア（数式・CSV・ODS）を試験
make test-ui       # ホストで実際の UI を ASan 付きで走らせ、画面を保存
make demos         # demo/ のデモファイルを生成・検証
make analyze       # sgnano と同じ cppcheck / GCC analyzer / lizard

# sgnano 本体のビルド（リポジトリのルートで）
ninja -C build sgcalc
# -> build/sgx/sgcalc.sgx
```

単体で組みたいときは `./build_sgx.sh` も使えます（`SGNANO_DIR` の既定は `../..`）。

使うもの:

- `arm-none-eabi-gcc`（`ARM_CC` で指定可。14.2 を優先）
- sgnano の公開 SDK `sdk/sgx`（ヘッダ・`sgx_crt0.c`・`sgx_libc.c`・
  `sgx_dmath.S`・`sgx.ld`・`sgx_link.py`）
- Python 3（`sgx_link.py` とホスト試験）

SGX ビルドは `-fno-builtin-malloc` を付けます。GCC が SDK の `calloc` の
中にある `malloc` + `memset` を `calloc` の自己呼び出しに畳み、起動直後に
止まるのを避けるためです（`apps/CMakeLists.txt` の `OPTIONS` と `build_sgx.sh`）。

生成物（sgnano のルートから見たパス）:

```text
build/sgx/sgcalc.sgx    # 実機に置く像
build/sgx/sgcalc.elf    # 読み解き用
build/sgx/sgcalc.map
```

`./build_sgx.sh` で単体に組んだ場合は `sgcalc.sgx` / `build/sgcalc.elf` /
`build/sgcalc.map` に出ます。

## ファームウェア（30 行テキスト）

R01.006 は画面下 3 行（F1〜F12 の 2 行 + ステータス）を使うため、SGX の
`SGX_F_FULL_TEXT`（フラグ 0x0008）でテキスト面の 30 行すべてをアプリに渡します。
このフラグは sgnano 本体に取り込み済みです（`sdk/sgx/include/sgx_api.h`、
`src/sgx/sgx.c`、`src/ruby/rbterm.*`）。アプリは `SGX_APP_FLAGS=9`
（`SGX_F_ESC_KEY | SGX_F_FULL_TEXT`）で組みます。

## 静的解析

sgnano の `scripts/make_docs.sh` と同じ道具・設定で検査します。

```sh
make analyze
# 深い cppcheck（約 2〜4 分）
SGCALC_CPPCHECK_EXHAUSTIVE=1 ./scripts/analyze.sh
```

結果（2026-11-01）:

| 道具 | 結果 |
|---|---|
| cppcheck（warning/style/performance/portability） | error 0 / warning 0 |
| cppcheck `--check-level=exhaustive` | error 0 / warning 0 / note 0 |
| GCC 14.2 `-fanalyzer`（SARIF） | 指摘 0 |
| lizard | 関数 280、CCN>15 が 44 関数、最大 `eval_func` 130 |

レポートは `build/reports/` に出ます。詳細と複雑度の上位表は
`docs/static-analysis.md` にあります。

## 実機への置き方（ビルトイン）

ファームウェアを書き込めば、`build/sgx/sgcalc.sgx` を置かなくても使えます
（`scripts/flash_swd.sh` または `scripts/flash_chunks.sh`）。像はファームの
フラッシュに置かれ、起動時に PSRAM へ読み込まれます。

外部の `.sgx` として試すときは:

```sh
cd ~/Project/sgnano
scripts/zm.sh put --remote-dir S:/apps build/sgx/sgcalc.sgx
# または USB メモリの好きなフォルダへコピー
```

ファイラーで `sgcalc.sgx` を選んで Enter。終了は `Ctrl+Q` または
`Shift+ESC`（ファームの停止）。`ESC` はアプリ内のキャンセルに使います
（`SGX_F_ESC_KEY` を立てています）。

## 画面

```text
 1 File   2 Edit   3 Graph   4 Sheet   5 Help          BOOK1.ods *
 A1:          [TEXT]   Sheet1                            READY
> 項目
      A      | B      | C      | D      | E      | F      | G      | H      |
   1 項目     | 数量   | 単価   | 金額   |        |        |        |        |
   2 ノート   |      2|     120|     240|        |        |        |        |
...
1 ヘルプ  2 編集    3 コピー  4 貼付             9 再計算  10 図表   11 保存   12 操作
                      5 移動    6 文字色   7 自動    8 背景色
 Ready                                                              A1:D4 Sum 123 N 3
```

- 1 行目: メニューバー。右側にファイル名（`*` は未保存）。
- 2 行目: セル番地・種類・シート名・READY/EDIT。
- 3 行目: 入力・数式の行（Lotus のコントロールパネル）。
- 4 行目: 列見出し。
- 5〜27 行目: データグリッド（23 行。行の高さで表示行数が変わります）。
- 28〜29 行目: ファンクションキー（ファイラーと同じ配置。修飾キーも表示）。
- 30 行目: ステータス（状態メッセージ・選択範囲・合計・件数）。

## キー

| キー | 動作 |
|---|---|
| 矢印 | カーソル移動 |
| Shift+矢印 | 範囲選択（グラフ・コピー用） |
| Enter | セルを編集。編集中は確定して下へ |
| Tab / Shift+Tab | 右 / 左のセルへ |
| F1 | ヘルプ |
| F2 | 現在のセルを編集 |
| F3 | コピー |
| F4 | 貼り付け |
| F5 | セルへ移動（例 `C12`） |
| F6 | 文字色 |
| F7 | 列幅・行高を内容に合わせて自動調整 |
| F8 | 背景色 |
| F9 | 再計算 |
| F10 | グラフメニュー（Line / Bar / Mixed / Pie / Range... / Draw again） |
| F11 | 保存 |
| F12 | メニュー（File など） |
| Shift+F1 | バージョン情報 |
| Shift+F2 / Shift+F3 | 行の高さ / 列幅 |
| Shift+F4 | 使用範囲を全選択 |
| Shift+F10 / Shift+F11 | グラフ範囲 / 名前を付けて保存 |
| Ctrl+F1〜F4 | 新規 / 開く / 保存 / 名前を付けて保存 |
| Ctrl+F5 / Ctrl+F6 | CSV 書き出し / ODS 書き出し |
| Alt+F12 | 終了 |
| Esc | 編集キャンセル / メニューを閉じる |
| Delete | 選択セルを消去 |
| PgUp / PgDn | 1 画面上下 |
| Home / End | 先頭列 / 最終使用列 |
| Ctrl+Home / Ctrl+End | A1 / 最終使用セル |
| `/` | メニュー（File など） |
| Ctrl+S | 保存（名前が無ければ「名前を付けて保存」） |
| Ctrl+O | 開く |
| Ctrl+N | 新規 |
| Ctrl+G | セルへ移動 |
| Ctrl+C / Ctrl+V / Ctrl+X | コピー / 貼り付け / 切り取り |
| Ctrl+Q | 終了 |

画面下 2 行のファンクションキーはファイラーと同じ配置で、押している
`Shift` / `Ctrl` / `Alt` に応じてラベルが変わります。2 行目の左に
`[SHIFT]` / `[CTRL]` / `[ALT]` を表示します（USB キーボードのみ）。

メニューは `1`〜`5` でも選べます。File / Edit / Graph / Sheet / Help。

## 数式

セルに `=` で始まる式を入力します。セル参照は `A1`、`$A$1`、範囲は
`A1:B10`。引数の区切りは `,` でも `;` でも構いません。

```text
=SUM(A1:A10)
=AVERAGE(B2:B20)
=IF(C3>=80,"合格","不合格")
=ROUND(D4*1.08,2)
=COUNT(A1:A100)
```

使える関数:

```text
SUM AVERAGE MIN MAX COUNT COUNTA PRODUCT
ABS SQRT INT ROUND MOD POWER CEILING FLOOR
IF AND OR NOT IFERROR
LEN LEFT RIGHT MID UPPER LOWER TRIM CONCATENATE PI
```

演算子: `+ - * / ^ %`、文字列連結 `&`、比較 `= <> < > <= >=`。
括弧、単項 `+/-`。エラーは `#DIV/0!`、`#VALUE!`、`#REF!`、`#NAME?`、
`#NUM!`、`#CIRC!`、`#N/A`。

再計算は編集時に自動で行います。数式セルは必要になった時点で評価し、
同じ世代の結果をキャッシュします。循環参照は `#CIRC!` になります。

## グラフ

範囲を選んで `F10`。範囲が 1 セルだけのときは、シートの使用範囲を
自動で使います。`F10` → `Range...` で `A1:C10` のように範囲を直接
指定することもできます。

- 左上が文字で、先頭行に文字が並ぶときは系列名として使います。
- 左上が文字で、先頭列に文字が並ぶときは分類名として使います。
- セルの書式（色・行高）はグラフのデータ判定には影響しません。
- 棒グラフ・折れ線グラフは最大 8 系列、64 分類（多い場合は間引きます）。
- 混合グラフは最初の系列を棒、残りの系列を折れ線で描きます。
- 円グラフは最初の系列の正の値を使い、最大 11 分類＋`Other` の
  12 スライスにまとめます。
- グラフは FB（モード 3 の CLUT8）に描きます。軸・目盛り・凡例・タイトルは
  テキスト面を透過背景にして重ねます。グラフ表示中もローレゾは使いません。

## セルの書式

- 各セルの下と右に罫線を表示します。
- `Edit` → `Text color...` / `Background...` で 16 色から選択できます。
- 列幅は 4〜30 文字、行の高さは 1〜8 テキスト行です。
- `Sheet` → `Column width...` / `Row height...` で変更できます。
- `F7` で選択範囲の列幅・行の高さを内容に合わせて自動調整します。
  複数行の文字列は列幅で折り返し、行の高さに合わせて表示します。
- ODS/FODS は色・行の高さ・列幅を保存します。CSV は保存しません。

## デモファイル

`demo/` に、基本操作・数式・書式・グラフ・ファイル形式を一通り試す
サンプルを置いています。`make demos` で `tools/make_demos.c` から
再生成できます。各ファイルの説明とキー操作は `demo/README.md` を
参照してください。

- `demo/01_basic/` — 入力・編集・削除・コピー
- `demo/02_formulas/` — 演算子・集計・論理/文字列・数学・エラー
- `demo/03_formatting/` — 罫線・16 色・行高 1〜8・列幅 4〜30・F7
- `demo/04_graphs/` — 折れ線・棒・混合・円・負の値
- `demo/05_files/` — CSV / ODS / FODS の保存と読み込み

## ファイル

### LibreOffice形式（`.ods` / `.fods`）

- `.ods`: ODF 1.2 の ZIP。`mimetype`・`META-INF/manifest.xml`・`content.xml` を
  書きます。ZIP は無圧縮（stored）で作るので、sgcalc 側で圧縮ライブラリは
  不要です。
- `.fods`: 同じ内容のフラット XML。
- 数式は ODF の `of:=` 形式で保存します（例 `of:=SUM([.D2:.D3])`）。
  セル参照・範囲・`$` 絶対参照・`;` 区切りを変換します。
- 列幅（文字数）・行の高さ（テキスト行数）・文字色・背景色も保存・復元します。
  色は PC-98 の 16 色パレットに対応する RGB で保存します。
- 読み込みは LibreOffice が保存した通常の **deflate 圧縮 ZIP** にも対応
  （RFC 1951 の DEFLATE を内蔵）。
- 最初のシートだけを読み書きします。複数シートのファイルは先頭シートだけ
  読み込み、保存時は 1 シートになります。

LibreOffice Calc 7.3.7 で、`.ods` / `.fods` の読み込み、数式の再計算、
CSV への変換、LibreOffice が保存した `.ods` の再読み込みを確認しています。

### CSV

- UTF-8（書き出しは BOM 付き）。RFC 4180 風の引用符・改行・カンマに対応。
- 区切りは読み込み時にカンマ / セミコロン / タブを自動判定します。
- 書き出しはカンマ区切り・CRLF。BOM は読み込み時に無視します。
- LibreOffice の CSV 取り込みで日本語が文字化けするときは、取り込み
  ダイアログの文字コードで **UTF-8** を選んでください（環境によっては
  BOM だけでは自動判定されません）。
- 数式セルは `=SUM(...)` として引用符付きで書きます（LibreOffice の
  「セル内容を保存」に相当）。読み込み時、引用符付きでも `=` で始まる
  フィールドは数式として扱います。
- 文字列は常に引用符で囲みます。`=` で始まる文字列は先頭に `'` を付けて
  書き、読み込み時に戻します。これで「数式」と「= で始まる文字列」を
  区別できます。
- CSV は数式・列幅・行高・色の完全な保存には向きません。数式や書式を保ちたい
  ときは `.ods` / `.fods` を使ってください（CSV でも数式自体は保存されます）。

### 読み込みの上限

- シート: 8192 行 × 256 列（A〜IV）
- 1 セルの文字列: 1024 文字
- 数式: 1024 文字
- 読み込むファイル: 8 MB

## 構成

```text
src/core/    sheet.c       セル・数式エンジン
             csv.c         CSV
             ods.c         ODS / FODS
             zip.c         ZIP（書きは stored、読みは store/deflate）
             inflate.c     DEFLATE 展開
             filefmt.c     拡張子で形式を選ぶ
src/version.h                リビジョン定義（R02.004）
src/app/     app.c         メイン UI・メニュー・編集・ダイアログ
             screen.c      80x30 テキスト面の差分描画
             graph.c       FB グラフ（折れ線・棒・混合・円）
             files.c       ファイルブラウザ・保存/読み込み
tests/       test_core.c   コア試験
             check_version.py  VERSION / version.h / CHANGELOG の整合
             check_ods.py  ODS の構造検査
             make_ext_ods.py  deflate 圧縮 ODS の生成
             host_ui.c     SGX API のモックで UI をホスト実行
             check_ui.py   画面スナップショット検査
             check_graph_ui.py  3種類のグラフ画面の検査
             check_format_ui.py 罫線・色・自動調整の検査
             check_mods_ui.py ファンクションキー・修飾キー表示の検査
             check_demos.py  デモファイルの構造検査
             format_sample.csv  書式テスト用データ
tools/       make_demos.c  デモ生成器（make demos）
demo/        01_basic .. 05_files  デモファイルと説明（demo/README.md）
scripts/     analyze.sh    sgnano と同じ静的解析（cppcheck/GCC/lizard）
docs/        static-analysis.md  解析結果と複雑度
MANUAL.md                    操作マニュアル
VERSION                      現在のリビジョン
CHANGELOG.md                 リビジョン履歴
```

## 制限・今後の余地

- 1 シートのみ。行・列の挿入削除、セル結合、書式（日付・通貨・桁数）、
  オートフィル、ソート、検索は未実装です。
- 編集入力は USB キーボードの ASCII が中心です。読み込んだ UTF-8 の
  文字列は表示できますが、日本語入力そのものはファームの IME に依存します。
- グラフは選択範囲の先頭行・先頭列を見出しとみなす簡易な判定です。
- 画面モード 3 のタイミングが 80x30 のテキスト面を出せることを前提に
  しています（sgnano の既定 640x480 / 31 kHz）。

## ライセンス

MIT。`sgnano` の SGX SDK は MIT で、ファームのシンボルには結ばず、
入口で渡される `sgx_api_t` だけを使います。
