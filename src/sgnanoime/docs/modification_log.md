# 外部辞書の改変記録

外部辞書（IPA / MeCab / SudachiDict / UniDic）を取り込んだときは、
「何を、いつ、どの版から、どのツールで、どう変えたか」を残す。
ライセンスによっては、改変したこと自体の表示が必要になる。

## 原則

1. 元ファイルは改変しない。`data/thirdparty/<source>/` に置き、SHA-256 を取る。
2. ライセンスファイル（`COPYING` / `LICENSE` / `LEGAL`）は一字も変えずに
   コピーする。
3. 変換はすべて `tools/import_*.py` を通す。手作業の修正は禁止し、
   どうしても必要な場合は理由と差分を記録する。
4. 生成物（`*.dic`）と中間 TSV は、元ファイルとツールの版から再生成できる
   ようにする。
5. 配布物には `THIRD_PARTY_NOTICES.md` と各ライセンス全文を含める。

## 1 回の取り込みの記録

`data/thirdparty/manifests/<source>-<version>.json` に機械可読で残す。

```json
{
  "schema": 1,
  "date": "2026-11-02",
  "source": {
    "name": "naist-jdic",
    "version": "2.7.0-20070801",
    "url": "https://example.invalid/ipadic",
    "files": [
      {"path": "sys.dic", "bytes": 0, "sha256": "..."},
      {"path": "matrix.bin", "bytes": 0, "sha256": "..."}
    ]
  },
  "license": {
    "name": "NAIST-jdic (BSD 3-clause)",
    "file": "data/thirdparty/naist-jdic/COPYING",
    "sha256": "..."
  },
  "tool": {
    "name": "tools/import_naist_jdic.py",
    "version": "R01.010",
    "git_commit": "..."
  },
  "transformations": [
    {"step": "decode", "from": "euc-jp", "to": "utf-8"},
    {"step": "filter", "rule": "surface_ok", "input": 0, "kept": 0, "dropped": 0},
    {"step": "reading", "rule": "katakana_to_hiragana", "changed": 0},
    {"step": "pos_map", "map": "docs/dictionaries/pos_map_ipadic.tsv"},
    {"step": "cost", "from": "ipadic", "to": "jinenjyo", "scale": 1.0},
    {"step": "dedup", "key": ["reading", "surface", "pos"], "removed": 0}
  ],
  "output": {
    "path": "data/jinenjyo-naist.dic",
    "revision": "R01.002",
    "bytes": 0,
    "sha256": "..."
  },
  "notes": "UniDic とは混ぜず、IPADIC 単独で評価した版"
}
```

`transformations` は省略しない。件数が 0 でも、その段を通したことを書く。

## 人間向けの要約

`docs/modification_log.md` の表に 1 行足す。

| 日付 | 元辞書 | 版 | ツール | 主な変更 | 出力 | リビジョン |
|---|---|---|---|---|---|---|
| 2026-11-02 | NAIST-jdic | 0.6.3b-20111013 | `tools/import_naist_jdic.py` | EUC-JP→UTF-8、読み正規化、POS 写像、固有名詞のみ、コスト補正 | `data/sgnanoime.dic` | R01.003 |
| 2026-11-02 | NAIST-jdic | 0.6.3b-20111013 | `tools/import_naist_jdic.py` | EUC-JP→UTF-8、読み正規化、POS 写像、全名詞、常用語の追加 | `data/sgnanoime.dic` | R01.004 |
| 2026-11-02 | NAIST-jdic + textsim curated 27 | 0.6.3b-20111013 | `tools/merge_training.py` / `tools/build_dict.py` | 全名詞 + 常用語に curated 27 語を追加（コスト上書き） | `data/sgnanoime.dic` | R01.005 |
| 2026-11-15 | UniDic + NAIST-jdic（全名詞）+ curated 27 | 0.6.3b-20111013 | `tools/build_dict.py --kanji-per-reading 16,12,8` | 読みごとの漢字の語を 2・2・1 → 16・12・8 に（「きしゃ」に記者・貴社・帰社が入らなかった）。398,220 語・8.80MiB | `data/sgnanoime.dic` | R01.006 |
| 2026-11-15 | 同上 | 0.6.3b-20111013 | `tools/build_dict.py`（英字の枠を 0 に） | 全角英字の語（「で」-> ｄｅ など）を入れない。395,132 語・8.73MiB | `data/sgnanoime.dic` | R01.007 |

### 採用しなかった試験

| 日付 | 元辞書 | 版 | ツール | 主な変更 | 結果 | 理由 |
|---|---|---|---|---|---|---|
| 2026-11-02 | NAIST-jdic | 0.6.3b-20111013 | `tools/import_naist_jdic.py` | 動詞・形容詞も追加（`--include-verbs --include-adjectives`） | 52/52、未見 57/78、8.40 MiB | R01.004 と同じで、サイズだけ増えるため不採用 |

## 配布時のチェック

- [ ] 元辞書のライセンス全文を `data/thirdparty/<source>/` に置いた
- [ ] `THIRD_PARTY_NOTICES.md` に辞書名・版・著作権・ライセンスを書いた
- [ ] 改変記録（JSON + 人間向け要約）がある
- [ ] 生成物の SHA-256 とリビジョンがある
- [ ] 中間ファイルを配布物に混ぜていない
- [ ] ユーザー辞書・学習ファイルを配布物に混ぜていない
