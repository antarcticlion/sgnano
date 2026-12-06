# 外部辞書の取り込み

Jinenjyo の辞書は、次の順で拡張する。

1. UniDic CWJ / CSJ（いまの `sgnanoime.dic`、R01.002）
2. **NAIST-jdic**（IPADIC 互換。BSD 3-clause。採用）
3. その他の MeCab 系辞書（JUMANdic / UniDic など。必要なら）
4. SudachiDict（Apache-2.0）

IPADIC は ICOT 条項があり、Debian でも non-free 扱いなので採用しない。
記録は [`ipa.md`](ipa.md) に残す。

各辞書は **元のライセンスをそのまま保持** し、**改変記録** を残す。
辞書を混ぜた場合は、どの語がどの辞書由来かを追跡できるようにする。

性能評価の方法は [`evaluation.md`](evaluation.md) を参照。

## 共通の流れ

```
元辞書 (CSV / バイナリ / Sudachi binary)
   │  tools/import_*.py
   ▼
中間 TSV (reading, surface, POS, cost, source_id)
   │  tools/build_dict.py
   ▼
sgnanoime.dic + manifest.json + modifications.jsonl
   │
   ├─ data/thirdparty/<source>/LICENSE  （原文をコピー、編集しない）
   └─ THIRD_PARTY_NOTICES.md             （配布物に含める）
```

## 改変記録

- `docs/modification_log.md` の形式に従う。
- 1 回の取り込みごとに `data/thirdparty/manifests/<source>-<version>.json`
  を書く。
- 変換の各段（文字コード、フィルタ、読み正規化、コスト変換、重複排除、
  品詞の寄せ、クラス統合）を step として残す。
- 出力辞書の SHA-256 とリビジョン（`R01.002` など）を必ず記録する。

## 辞書の混ぜ方

- 語は `(reading, surface, POS, source)` で重複を判定する。
- 同じ語が複数辞書にある場合は、コストの小さい方を採用し、採用元を
  manifest に残す。ただし優先順位を明示する（例: SudachiDict > UniDic）。
- 連接行列は辞書ごとにクラス体系が違うため、そのまま足し合わせない。
  共通のクラス体系へ写像し、どの行列をどの重みで混ぜたかを記録する。
- まずは「語彙だけを混ぜ、連接は UniDic のまま」で評価し、文節の自然さを
  見てから行列の混合に進む。

## サイズと置き場所

- いまの辞書は約 7.1 MiB。IPA / MeCab / Sudachi を入れると 10〜50 MiB
  以上になりうる。
- S: のフラッシュに全部載せない。`docs/storage.md` のストレージ口を使い、
  USB メモリのファイルをランダム読み出しする。
- オンメモリの辞書はホスト試験と、小さいコア辞書だけにする。
