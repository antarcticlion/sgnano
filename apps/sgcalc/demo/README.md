# SGCALC デモファイル

SGCALC R01.003 の機能を一通り試すためのサンプル集です。
`make demos` で `tools/make_demos.c` から再生成できます（生成器と生成物の
両方をリポジトリに置いています）。

```sh
cd ~/Project/sgcalc
make demos
```

各ファイルは SGCALC の `Ctrl+O`（ファイルを開く）で読み込んでください。
`Ctrl+N` で新しいシートに戻れます。表示が崩れているときは、範囲を選んで
`F7`（自動調整）を押すと幅・高さが内容に合います。

## キーの早見表

| キー | 動作 |
|---|---|
| 矢印 | セル移動 |
| `Shift` + 矢印 | 範囲選択 |
| `Enter` / `F2` | 入力・編集 |
| `F3` / `F4` | コピー / 貼り付け |
| `F6` / `F8` | 文字色 / 背景色 |
| `Delete` | 選択セルの内容を消去（書式は残る） |
| `Ctrl+C` / `Ctrl+V` / `Ctrl+X` | コピー / 貼り付け / 切り取り |
| `F5` / `Ctrl+G` | セル番地へ移動 |
| `F7` | 選択範囲の列幅・行高を内容に合わせて自動調整 |
| `F9` | 再計算 |
| `F10` | グラフメニュー |
| `F11` / `F12` | 保存 / メニュー |
| `/` | メニュー（1 File, 2 Edit, 3 Graph, 4 Sheet, 5 Help） |
| `Ctrl+S` / `Ctrl+O` / `Ctrl+N` | 保存 / 開く / 新規 |
| `PgUp` / `PgDn` | 1 画面上下 |
| `Ctrl+Home` / `Ctrl+End` | A1 / 使用範囲の末尾 |
| `Esc` | 編集キャンセル / メニューを閉じる |

画面下 2 行はファイラーと同じファンクションキー表示です。`Shift` / `Ctrl` /
`Alt` を押すとラベルが切り替わり、2 行目の左に修飾キーが出ます
（USB キーボードのみ）。

## 01_basic — 基本操作

| ファイル | 内容 | 試すこと |
|---|---|---|
| `01_basic/grid_basics.ods` | 入力・数式・書式の基本。商品の数量×単価と合計。 | セルを編集する。`D5` の式を `D6` へコピーする。`A4:D10` を選んで `F7`。`Edit > Text color...` で色を変える。 |
| `01_basic/edit_and_delete.ods` | 行の削除・範囲選択・書式の練習。 | `A5:C9` を選んで `Delete`。名前を書き換える。`A4:C9` で `F7`。`Sheet > Row height...` で高さを変える。 |
| `01_basic/copy_paste.csv` | 相対参照のコピー練習。CSV なので書式は保存されません。 | `C2:D5` をコピーし、`C8` に貼り付ける。式が `A8+B8` のように移動することを確認する。 |

## 02_formulas — 数式

| ファイル | 内容 | 試すこと |
|---|---|---|
| `02_formulas/arithmetic.ods` | `+ - * / ^`、`MOD`、比較演算子、絶対参照 `$B$10`。 | `C4:H7` の結果を確認する。`B11` の式をコピーして `$B$10` が固定されることを見る。 |
| `02_formulas/aggregate.ods` | `SUM` `AVERAGE` `MIN` `MAX` `COUNT` `COUNTA` `PRODUCT`。空白・文字の扱いと `;` 区切り。 | `E12:E19` の結果を見る。`A4:A9` の値を変えて `F9`。`COUNT` と `COUNTA` の違いを確認する。 |
| `02_formulas/logic_text.ods` | `IF` `AND` `OR` `NOT` `IFERROR`、`UPPER` `LEN` `LEFT` `MID` `TRIM` `CONCATENATE` `RIGHT` `LOWER` `&`。 | `B4:B7` の点数を変えて合否が変わるのを見る。`B12:D12` の文字列結果を見る。 |
| `02_formulas/math_functions.ods` | `ABS` `SQRT` `INT` `ROUND` `POWER` `PI` `MOD`、`SUM(;...)`。 | `B` 列に式の文字、`C` 列に計算結果を並べています。`C4:C12` を確認する。 |
| `02_formulas/errors.ods` | `#DIV/0!` `#NUM!` `#NAME?` `#VALUE!` `#CIRC!` と、`SUM` が文字を無視すること。 | 各行の `A` 列と `C` 列の説明を比べる。`A4` の式を直してエラーが消えることを見る。 |

## 03_formatting — 罫線・色・幅・高さ

| ファイル | 内容 | 試すこと |
|---|---|---|
| `03_formatting/palette.ods` | PC-98 16 色の文字色と背景色。 | `C4:C19` で文字色、`D4:D19` で背景色を確認する。`Edit > Text color...` / `Background...` で自分のセルにも適用する。 |
| `03_formatting/borders_and_heights.ods` | 下・右の罫線、行ごとの色、高さ 1〜4、折り返し表示。 | 行の高さの違いを見る。`B6:B9` の長い文字列が折り返されることを確認する。`Sheet > Row height...` で変更する。 |
| `03_formatting/row_heights.ods` | 行の高さ 1〜8 をすべて並べたもの。 | 各行の高さを確認する。`Sheet > Row height...` で 1〜8 の範囲を試す。 |
| `03_formatting/column_widths.ods` | 列幅 4・6・8・12・20・30 を並べたもの。 | 各列で `123...` が何文字見えるか確認する。`Sheet > Column width...` で 4〜30 を試す。 |
| `03_formatting/auto_fit.ods` | `F7` の自動調整。長い文字列と明示的な改行。 | `A3:C6` を選んで `F7`。列幅と行高が内容に合うことを確認する。 |
| `03_formatting/formatting.fods` | フラット ODF（`.fods`）で色・行高・列幅を保存したもの。 | 開いて表示を確認し、`Ctrl+S` で保存し直す。LibreOffice でも開ける。 |

## 04_graphs — グラフ

`F10` でグラフメニューを開き、`Line` / `Bar` / `Mixed` / `Pie` を選びます。
`Mixed` は最初の系列を棒、残りの系列を折れ線で描きます。`Range...` で範囲を
直接指定することもできます。グラフ表示中は何かキーを押すと戻ります。

| ファイル | 内容 | 範囲と種類 |
|---|---|---|
| `04_graphs/graph_line.ods` | 売上と費用の折れ線。 | `A3:C9` → `F10` → `Line` |
| `04_graphs/graph_bar.ods` | 地域別・年別の棒グラフ。 | `A3:C7` → `F10` → `Bar` |
| `04_graphs/graph_pie.ods` | 支出の内訳の円グラフ。 | `A3:B9` → `F10` → `Pie` |
| `04_graphs/graph_mixed.ods` | 利益（棒）と目標（折れ線）の混合。正負の値も含む。 | `A3:C10` → `F10` → `Mixed` |

## 05_files — ファイル形式

| ファイル | 内容 | 試すこと |
|---|---|---|
| `05_files/csv_import.csv` | 日本語、引用符、カンマ、セル内改行、`'=` で始まる文字列。 | `Ctrl+O` で開く。長い文字列は `A4:D11` を選んで `F7` すると全体が見える。`D2:D5` の数式を確認する。 |
| `05_files/formulas_export.csv` | CSV に数式を保存した例。 | 開いて `C2:C3` が計算されることを確認する。`Ctrl+S` で CSV に保存し直す。 |
| `05_files/libreoffice_format.ods` | ODS の数式・色・行高・列幅。 | SGCALC で開いて編集し、保存する。LibreOffice Calc でも開いて値を確認する。 |
| `05_files/flat_format.fods` | 同じ内容のフラット XML（`.fods`）。 | ODS との違い（1 ファイルの XML）を確認する。SGCALC / LibreOffice の両方で開ける。 |

## 保存形式の違い

| 形式 | 数式 | 列幅 | 行の高さ | 文字色・背景色 |
|---|---|---|---|---|
| `.ods` | 保存 | 保存 | 保存 | 保存 |
| `.fods` | 保存 | 保存 | 保存 | 保存 |
| `.csv` | 保存 | なし | なし | なし |

CSV は値と数式だけの形式です。色や行高を保ちたいときは `.ods` / `.fods`
を使ってください。CSV を開いた直後に表示が窮屈なときは `F7` を押すと
列幅・行高が内容に合います（ただし保存はされません）。

## 生成について

- 生成器: `tools/make_demos.c`
- 生成先: `demo/01_basic` 〜 `demo/05_files`
- `make demos` は各ファイルを SGCALC のコアで書き出したあと、いったん
  読み戻して検証します。`make test` は `tests/check_demos.py` で
  デモファイルの構造も検査します。
- デモの内容を変えるときは、生成器を直して `make demos` を実行し、
  生成物も一緒にコミットしてください。
