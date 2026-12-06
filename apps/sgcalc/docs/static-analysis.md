# SGCALC 静的解析レポート（R01.006）

- 日付: 2026-11-01
- 対象: `src/core/*.c`, `src/app/*.c`（SDK・テストは対象外）
- 道具: sgnano と同じ設定
  - cppcheck 2.18.0
  - Arm GNU Toolchain 14.2.Rel1 の `-fanalyzer` + `-fdiagnostics-format=sarif-file`
  - lizard 1.24.0（`sgnano/scripts/lizard_report.py`）

再実行:

```sh
cd ~/Project/sgcalc
make analyze
# もっと深く見る場合（約 2〜4 分）
SGCALC_CPPCHECK_EXHAUSTIVE=1 ./scripts/analyze.sh
```

レポートは `build/reports/` に出ます（git 管理外）。

## 結果

| 道具 | 結果 |
|---|---|
| cppcheck（warning/style/performance/portability） | **error 0 / warning 0**（note 10 = 分岐解析の打ち切り） |
| cppcheck（`--check-level=exhaustive`） | **error 0 / warning 0 / note 0** |
| GCC analyzer | **指摘 0** |
| lizard | 関数 280、CCN>15 が **44 個**、最大 CCN **130**、最長 200 行 |

R01.003 で追加したセル罫線・文字色/背景色・行の高さ・折り返し・F7 自動調整、
R01.004 の ODS パレット 8 番（明側の黒）の往復修正、R01.005 の行番号罫線とファンクションキーバー、R01.006 の混合グラフを
含めて再実行した結果。cppcheck の通常設定・網羅設定とも
0 件、GCC analyzer も 0 件を維持している。

R01.001 の初回実行では 23 警告が出た。内容は次のとおりで、すべて修正した
（正当な指摘のみ。誤検知の抑止は使っていない）。

- 読まない代入（CSV リーダの `end`）
- 常に偽/真になる冗長な条件（inflate、ODS の XML 走査、グラフの円）
- 三項演算子の両側が同じ式（ファイルブラウザ）
- NULL ポインタになり得る場所でのポインタ演算（ZIP の CRC 計算）
- 読み取り専用の局所ポインタ・引数への `const` 付け忘れ
- 配列の `const` 付け忘れ
- 不要な変数スコープ（グラフのラベル）

## 複雑度（lizard）

`sgnano` の基準（CCN 15 超を表示）では 44 関数が該当する。
上位は次のとおり。大半は「数式の関数ディスパッチ」「ODS/CSV の
パーサ」「ファイルダイアログのキー処理」で、入れ子の分岐が本質的に多い。

| 関数 | CCN | 行数 | ファイル |
|---|---:|---:|---|
| `eval_func` | 130 | 200 | `src/core/sheet.c` |
| `p_primary` | 123 | 127 | `src/core/sheet.c` |
| `parse_ods_xml` | 100 | 162 | `src/core/ods.c` |
| `ods_body` | 95 | 172 | `src/core/ods.c` |
| `app_save_dialog` | 57 | 133 | `src/app/files.c` |
| `inflate_raw` | 56 | 112 | `src/core/inflate.c` |
| `app_open_dialog` | 49 | 100 | `src/app/files.c` |
| `app_handle_key` | 43 | 57 | `src/app/app.c` |
| `sc_formula_shift` | 41 | 71 | `src/core/sheet.c` |
| `collect` | 41 | 68 | `src/app/graph.c` |
| `sc_parse_ref` | 41 | 29 | `src/core/sheet.c` |
| `p_cellref` | 37 | 37 | `src/core/sheet.c` |
| `csv_load` | 35 | 97 | `src/core/csv.c` |
| `parse_tag` | 35 | 38 | `src/core/ods.c` |
| `draw_grid` | 34 | 64 | `src/app/app.c` |
| `app_do_action` | 33 | 48 | `src/app/app.c` |
| `colour_index` | 27 | 30 | `src/core/ods.c` |
| `do_autofit` | 22 | 51 | `src/app/app.c` |

### 判断

- cppcheck / GCC analyzer の**正しさに関する指摘は 0**。リリースを妨げる
  問題は見つかっていない。
- R01.003 で ODS の色・行高対応を入れたため `parse_ods_xml` / `ods_body` の
  複雑度が上がった（100 / 95）。色・行高・セル・行の各処理を小さなヘルパへ
  分けるのが次の候補。
- CCN 130 の `eval_func` と 123 の `p_primary` は、関数名→実装の
  `if` 連鎖と再帰下降パーサの分岐がそのまま複雑度になっている。
  動作試験（数式・CSV/ODS・UI）は通っているため今回は変更しない。
  次に大きく触るなら、関数テーブル＋小さなヘルパへの分割が候補。
- ファイルダイアログの `app_save_dialog` / `app_open_dialog` は
  Save/Open でキー処理が重複している。挙動を変えずに共通化できるが、
  今回は「検査」の範囲に留めた。

## 関連する実行結果

- `make test`: 数式・CSV・ODS/FODS のホスト試験 OK
- `make test-ui`: SGX API モック + ASan/UBSan で UI シナリオ OK。
  折れ線・棒・円の 3 グラフ画面、`Graph > Range...`、罫線・色・折り返し・
  F7 自動調整もスナップショットと属性で確認
- LibreOffice Calc 7.3.7 との `.ods` / `.fods` / `.csv` 相互運用を確認済み。
  ODS のセル色・行高も LibreOffice 経由の往復で保持されることを確認
