# Unihan（Cangjie の表）

`src/cangjie.inc` は Unicode の Unihan データベースから `kCangjie` を
取り出して生成している。Unihan の元ファイルはリポジトリに入れない。

- 取得元: https://www.unicode.org/Public/UCD/latest/ucd/Unihan.zip
- 版: 2026-07-31（Unicode 18.0.0）
- ライセンス: `license/UNICODE-LICENSE.txt`
- 生成: `python3 tools/gen_cangjie.py --unihan /path/to/Unihan.zip`

`Unihan_DictionaryLikeData.txt` の `kCangjie` を使う。CJK 統合漢字
（U+4E00〜U+9FFF）だけを対象にしている。
