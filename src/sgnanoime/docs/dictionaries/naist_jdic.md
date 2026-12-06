# NAIST-jdic（採用）

IPADIC の後継。IPADIC の ICOT 条項を外し、BSD 3-clause に整理した辞書。
Jinenjyo では **IPADIC の代わりに NAIST-jdic を使う**。
辞書 R01.005 では、**全名詞** を UniDic に補完し、textsim の curated 27 語も追加している。

## ライセンス（2026-11-02 確認）

- BSD 3-clause
- 著作権: 奈良先端科学技術大学院大学（NAIST）ほか
- IPADIC の ICOT 条項は外れている
- 配布時は `COPYING` をそのまま `data/thirdparty/naist-jdic/COPYING` に置く
- 改変記録は `docs/modification_log.md` の形式で残す

## 取り込み

```sh
python3 tools/import_naist_jdic.py \
    --source data/thirdparty/naist-jdic/src \
    --out data/thirdparty/naist-jdic/naist-jdic.tsv \
    --manifest data/thirdparty/manifests/naist-jdic-<version>-all-nouns.json \
    --version <version> \
    --license data/thirdparty/naist-jdic/COPYING

python3 tools/build_dict.py \
    --cwj /mnt/c/Temp/unidic-cwj-202512 \
    --csj /mnt/c/Temp/unidic-csj-202512 \
    --extra data/ime_extra.tsv \
    --extra-tsv data/thirdparty/naist-jdic/naist-jdic.tsv \
    --out data/sgnanoime.dic
```

`tools/import_naist_jdic.py` は NAIST-jdic の 15 列 CSV を読み、読み列
（11 番目）を使い、POS を Jinenjyo のクラスへ写像する。動詞・形容詞は
UniDic と役割が重なるため、第 1 段階では名詞だけを入れている。

## 性能（2026-11-02 の評価）

- UniDic 単独（R01.002）: 52 文の開発セット 52/52、未見 78 文 45/78
- NAIST-jdic 固有名詞のみ（R01.003）: 52/52、未見 45/78
- NAIST-jdic 全名詞 + 常用語の追加（R01.004）: **52/52、未見 57/78**
  - 表記ゆれ（窓/窗、家/ウち、歌/打た）は常用語リストで抑えた
  - 辞書サイズは約 7.1MB。S: 8MB には収まらないため USB を必須とする
- NAIST-jdic 全名詞 + curated 27（R01.005）: **52/52、未見 57/78**
  - 288,849 語 / 163,058 読み / 142 クラス / 7.07MiB
  - curated 27 語はすべて単独で第 1 候補
  - USB ストレージを必須とし、辞書なしはかな入力フォールバック
- NAIST-jdic の動詞・形容詞も追加（試験、未採用）: 52/52、未見 57/78
  - 失敗した 21 文は R01.004 と同じで、順位の変化なし
  - 語数 347,188 / 8.40 MiB に増えるため、R01.004 を維持
  - manifest: `data/thirdparty/manifests/naist-jdic-0.6.3b-20111013-verbs-trial*.json`

評価方法は [`evaluation.md`](evaluation.md)。

## 辞書 R01.005 の記録

- 取り込み manifest: `data/thirdparty/manifests/naist-jdic-0.6.3b-20111013-all-nouns.json`
- 辞書 manifest: `data/thirdparty/manifests/naist-jdic-0.6.3b-20111013-dictionary-full.json`
- ライセンス: `data/thirdparty/naist-jdic/COPYING`
- curated 27 の manifest: `data/thirdparty/manifests/training-curated-27.json`
- 出力: `data/sgnanoime.dic`（R01.005、SHA-256 は辞書 manifest）
- SHA-256: `f29f5c51ce2b945ef6f719c6a8dacca841e129be3c7659ffe1835ca5d27d1ecc`

## 記録すること

- NAIST-jdic の版、配布元、`COPYING` の SHA-256
- 入力 CSV の SHA-256 / 行数 / 文字コード
- 読みの正規化、品詞の寄せ、コスト変換、重複排除
- 出力辞書のリビジョンと SHA-256
