# IPA 辞書（IPADIC）— 採用しない

> **2026-11-02 決定**: IPADIC の代わりに **NAIST-jdic** を使う。
> NAIST-jdic は IPADIC の後継で BSD 3-clause。以下は IPADIC を検討した
> ときの記録として残す。実際の取り込みは
> [`naist_jdic.md`](naist_jdic.md) を参照。

## 何を入れるか

IPA（情報処理振興事業協会）由来の日本語辞書。MeCab では
`mecab-ipadic`、単に `ipadic` と呼ばれる。配布物は
`mecab-ipadic-2.7.0-20070801` が有名。

- 元データ: `*.csv`（EUC-JP のことが多い）
- MeCab 用: `sys.dic` / `matrix.bin` / `dicrc`
- 語数: 約 39 万（バージョンによる）

## ライセンス（重要、2026-11-02 確認）

IPADIC は BSD 3-clause ではない。MeCab の `mecab-ipadic/COPYING` と
Debian の copyright で確認した。

`COPYING` の要点:

- Copyright 2000–2003 Nara Institute of Science and Technology
- 原本でも改変物でも、著作権表示と免責・ICOT 条項を含めること
- 大部分の項目は ICOT Free Software 由来で、ICOT の条件がかかる
- Debian は「改変に関する曖昧な制限」があるとして **non-free** に分類している

したがって、IPADIC を取り込むときは:

1. `COPYING` を **一字も変えず** `data/thirdparty/ipa/LICENSE` に置く。
2. 配布物の `THIRD_PARTY_NOTICES.md` に IPADIC の項を入れる。
3. 改変したファイル・変換した内容を `data/thirdparty/manifests/` と
   `docs/modification_log.md` に残す。
4. 可能なら **NAIST-jdic**（IPADIC の後継、BSD 3-clause）も評価する。
   NAIST-jdic は ICOT 条項を外した BSD 版で、MeCab の辞書として差し替え
   しやすい。IPADIC のライセンスが問題になる配布形態では NAIST-jdic を
   選ぶ。

> この文書は法的助言ではない。配布前に `COPYING` 原文と配布形態を確認する。

## 取り込み手順（予定）

1. `data/thirdparty/ipa/` に元ファイルを置く（Git には入れない）。
2. `python3 tools/import_ipadic.py --source data/thirdparty/ipa \
      --out data/thirdparty/ipa/ipadic.tsv \
      --manifest data/thirdparty/manifests/ipadic-2.7.0.json`
3. 中間 TSV を確認する。読み・品詞・コスト・連接 ID を保持していること。
4. `tools/build_dict.py --extra-tsv data/thirdparty/ipa/ipadic.tsv` で
   `jinenjyo-ipadic.dic` を作る。
5. まず **UniDic と混ぜず** に IPADIC 単独で変換精度と文節を評価する。
6. 語彙だけを混ぜる版、連接行列も混ぜる版を比較する。

## 変換時に記録すること

- 入力ファイルごとの SHA-256 / バイト数 / 行数
- 文字コード（EUC-JP → UTF-8）と変換方法
- 読みの正規化（カタカナ → ひらがな、長音、拗音）
- 表記フィルタで落とした行数と理由
- 品詞 → クラスの対応表
- コストの変換（IPADIC のコスト尺度 → Jinenjyo の尺度）
- 連接行列の集約方法と、混合した重み
- 出力辞書の SHA-256 / リビジョン

`tools/import_ipadic.py` はこの記録を JSON で出す。実際の取り込み時に
`docs/modification_log.md` へ人間向けの要約も追記する。

## 期待すること

IPADIC は UniDic より古いが、文節の区切りや助詞・助動詞の連接は
MeCab 用に調整されている。Jinenjyo の文節が UniDic だけより自然になる
かを、同じ評価文で比べる。

## ファイル

```
data/thirdparty/ipa/
  README.md            この文書へのリンク
  LICENSE              COPYING 原文（取り込み時にコピー）
  ipadic.tsv           中間 TSV（Git 管理外）
  manifest.json        取り込み記録
```
