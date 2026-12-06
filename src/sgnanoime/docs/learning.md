# 学習（ユーザーに育ててもらう）

この IME は「最初から賢い」ことを目指さない。ユーザーが確定した語と、
確定しなかった既定候補を比較して、少しずつ重みを動かす。

## 重み

`(読み, 表記)` と `(直前の表記, 表記)` に符号付きの重みを持つ。

| 出来事 | 重み |
|---|---:|
| 確定した語 | **+1536** |
| 確定しなかった既定候補（候補 0）の語 | **-768** |
| 確定した連接 | **+512** |
| 確定しなかった既定候補の連接 | **-256** |
| `sgime_reject_candidate` で捨てた候補の語 | **-768** |
| 同上の連接 | **-256** |

Viterbi では `コスト = UniDic のコスト + 連接 - 重み` として使う。
重みは ±2048 で飽和する。`sgime_learn_decay()` を呼ぶと全体を 15/16 にする。

## 学習の単位

- `sgime_commit(ime, index)`:
  - `index` の候補の語と連接を正
  - `index != 0` なら、候補 0 の語と連接のうち、選んだ候補に無いものを負
- `sgime_commit_current(ime)`: いま選んでいる候補で同じ
- `sgime_reject_candidate(ime, index)`: その候補の語と連接を負
- `sgime_learn_feedback(ime, reading, surface, reward)`: アプリから明示的に
  - `reward > 0` で語を正、`reward < 0` で負

文節ごとの修正は、`sgime_convert_bunsetsu` → `sgime_bunsetsu_select` で
選んだ候補を `sgime_commit` すれば、その文節の語が正になる。

## ファイル

`S:/SystemSettings/SgnanoIME/learn.dat`

```
ヘッダ 32 バイト:
  char magic[8] = "SGNIMEL1"
  u16 version = 1
  u16 header_size = 32
  u32 n_words
  u32 n_bigrams
  u32 dict_entries     // 辞書を作り直したら古い学習を捨てる
  u32 checksum         // FNV-1a (32bit) over records
  u32 reserved

単語レコード 12 バイト × n_words:
  u64 hash           // (読み + 0xFF + 表記) の FNV-1a 64bit
  i16 weight
  u16 age

連接レコード 12 バイト × n_bigrams:
  u64 hash           // (直前の表記ハッシュ, 表記ハッシュ) のハッシュ
  i16 weight
  u16 age
```

- 既定の上限: 単語 2,048、連接 1,024
- 大きさ: 32 + (2048 + 1024) × 12 = **36,896 バイト（約36KB）**
- 表が満杯になったら、いちばん |重み| の小さい項目を追い出す
- `dict_entries` が辞書と違うときは、その学習を読まない（辞書を作り直したため）
- 保存は `sgime_learn_save()`、作成時に `load_learning` が true なら自動で読む
- `autosave_learning` が true なら 16 回の確定ごとに保存する

## S: の容量

- 学習: 約36KB
- 予備（設定・将来のユーザー辞書）: 数百KB

全辞書は **USB ストレージに置く**（必須）。S: 8MB には辞書を置かず、
学習・ユーザー辞書・設定だけを置く。学習だけなら S: 8MB で十分すぎる。
