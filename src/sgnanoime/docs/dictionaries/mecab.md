# MeCab 系辞書

## 何を入れるか

MeCab で使われる辞書は 1 つではない。代表例:

| 辞書 | ライセンス | 備考 |
|---|---|---|
| `mecab-ipadic` | IPADIC（NAIST + ICOT 条項） | **採用しない**。`docs/dictionaries/ipa.md` |
| `mecab-naist-jdic` | BSD 3-clause | **採用**。IPADIC の後継。ICOT 条項なし |
| `mecab-jumandic` | BSD 3-clause | 京都大学 JUMAN 系 |
| `mecab-unidic` | BSD 3-clause / LGPL 2.1 / GPL 2+ の三重 | 国語研 UniDic |
| `mecab-ipadic-neologd` | Apache-2.0 | IPADIC + NEologd。元辞書の表示も必要 |

ライセンスは 2026-11-02 に Debian copyright / 各プロジェクトの表示で
確認した。ただし、実際に取り込む版の `COPYING` を必ず現物で確認する。

「MeCab の辞書」と言うときは、どれを指すかを決める必要がある。
Jinenjyo では **辞書ごとに別の取り込み記録** を作り、混ぜた場合も
由来を失わないようにする。

## 取り込み形式

MeCab のバイナリ辞書は `sys.dic` + `matrix.bin` + `dicrc`。
UniDic と同じ 102 版のレイアウトなら、既存の
`tools/unidic_reader.py` で読める。CSV 版は `ipadic` と同じ
「表層形, 左文脈ID, 右文脈ID, コスト, 品詞, ... , 読み, 発音」形式。

`tools/import_mecab_dict.py` は次の両方を受ける（予定）:

```sh
# バイナリ辞書
python3 tools/import_mecab_dict.py \
    --format mecab-bin \
    --source data/thirdparty/mecab/sys.dic \
    --matrix data/thirdparty/mecab/matrix.bin \
    --out data/thirdparty/mecab/mecab.tsv \
    --manifest data/thirdparty/manifests/mecab-<name>-<version>.json

# CSV 辞書
python3 tools/import_mecab_dict.py \
    --format mecab-csv \
    --source data/thirdparty/mecab/*.csv \
    --encoding euc-jp \
    --out data/thirdparty/mecab/mecab.tsv \
    --manifest ...
```

## ライセンス記録

- 使った辞書の名前・バージョン・配布 URL・取得日
- `COPYING` / `LICENSE` / `NOTICE` の SHA-256
- MeCab 本体（BSD 3-clause）を使った場合は、その COPYING も
- 元辞書の改変内容（文字コード、フィルタ、POS の寄せ、コスト変換）
- 混ぜた場合は、語ごとの `source` と優先順位

MeCab 本体をリンクしない場合でも、辞書の `COPYING` は必要。
`tools/import_mecab_dict.py` は `--license` で指定されたファイルを
`data/thirdparty/mecab/` にコピーし、ハッシュを manifest に残す。

## 最初の候補

1. **NAIST-jdic**（BSD 3-clause、採用）— IPADIC の後継で、ライセンスが整理されている。
2. **JUMANdic**（BSD 3-clause）— 文節・活用の振る舞いが UniDic と違う。
3. **UniDic**（BSD/LGPL/GPL）— いまの辞書の元。再取り込みの基準。

IPADIC は ICOT 条項があるため採用しない。NAIST-jdic を IPADIC 互換の
標準とする。
