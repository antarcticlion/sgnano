# SudachiDict

## ライセンス（確認済み: 2026-11-02）

SudachiDict は **Apache License 2.0**。GitHub の README と
`LICENSE-2.0.txt`、AWS Open Data の表記で確認した。

- 配布元: https://github.com/WorksApplications/SudachiDict
- 著作権: Copyright (c) 2017-2023 Works Applications Co., Ltd.
- リポジトリの `LICENSE-2.0.txt` と `LEGAL` を保持する。
- SudachiDict は UniDic と NEologd の一部を含む。同梱の `LEGAL` に
  それらの表示があるので、**`LEGAL` も配布物に含める**。
- Apache-2.0 は改変したファイルに変更表示を求める。Jinenjyo の
  取り込みでは、`docs/modification_log.md` の形式で全変換を記録する。

## 何を入れるか

SudachiDict は Sudachi 用のバイナリ辞書（`system_core.dic` など）と、
ソースの TSV / CSV を持つ。Jinenjyo では、まず **語彙の中間 TSV** を
作ってから `build_dict.py` に渡す。

- 表記・読み・品詞・コスト・連接（あれば）
- Sudachi の分割単位（A/B/C）は、Jinenjyo の文節の参考にする
- NEologd 由来の新語も含まれるため、固有名詞のコストに注意

## 取り込み手順（予定）

1. `data/thirdparty/sudachi/` に `LICENSE-2.0.txt`、`LEGAL`、辞書を置く。
2. `python3 tools/import_sudachi.py --source ... --out ... --manifest ...`
3. Sudachi のバイナリ形式は独自なので、まず公式の辞書ソース TSV を
   使う。バイナリしか無い場合は、SudachiPy の辞書 API で列挙する
   アダプタを別に作る。
4. 語彙だけを UniDic に混ぜ、連接は UniDic のまま評価する。
5. 文節の自然さが上がるなら、Sudachi の分割単位を文節境界の特徴として
   使う（連接行列をそのまま混ぜるのではなく、境界コストとして使う）。

## 記録すること

- SudachiDict のバージョン、`system_core.dic` の SHA-256
- `LICENSE-2.0.txt` と `LEGAL` の SHA-256
- 元の分割単位 A/B/C をどう扱ったか
- NEologd 由来の語を残したか、落としたか
- 出力辞書のリビジョンと SHA-256

## 注意

SudachiDict の Apache-2.0 と、IPADIC の non-free 条項は別物。
混ぜた辞書の配布物には、**両方のライセンス表示** が必要。
`THIRD_PARTY_NOTICES.md` に辞書ごとの項を分けて書く。
