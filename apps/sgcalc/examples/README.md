# Examples

- `budget.csv` — 日本語の文字列と数式を含む UTF-8（BOM 付き）CSV。
  SGCALC の File → Open で開けます。`=B2*C2` のような数式は読み込み時に
  数式として扱われます。LibreOffice Calc で開くときは、CSV 取り込みの
  文字コードを UTF-8 にしてください。
- `budget.ods` — LibreOffice Calc 7.3.7 で `budget.csv` を ODS に
  変換したもの。SGCALC の ODS リーダの確認用です。

SGCALC で編集して `.ods` / `.fods` で保存すると、列幅も含めて
LibreOffice と往復できます。
