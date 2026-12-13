# 学習を次の辞書へ引き継ぐ（設計メモ）

**【追記 2026-12-11】この形（v2 のファイル）は作らないことにした。** 記録は読みと表記の
ハッシュで、辞書の番号を含まない。だから辞書の項目数の照合をやめるだけで引き継げる
（R01.038）。文字列が要るのは書き出すときだけで、それは辞書と照らし合わせる道具
`tools/export_learned.c` で足りる。以下は当時の案。

いまの学習ファイル（v1）は `(読み, 表記)` の 64bit ハッシュだけを持つ。
ヘッダの `dict_entries` が辞書と違うと読み捨てるので、辞書を作り直すと
学習が消える。これを次の辞書へ引き継げるようにする。

**この変更は学習ファイルの形式を変えるので、プログラムの major を上げる
（R02.001）。** 実装は初版の後。

## 方針

学習ファイル v2 に **読み・表記の文字列** も保存する。
読み込み時に新しい辞書を引き、存在する語だけ残す。

- 単語: `(読み, 表記)` が新辞書（またはユーザー辞書）にあるか
- 連接: `(直前の表記, 表記)` は、両方の表記が新辞書にあるものだけ残す
  （表記だけの照合でよい。読みは問わない）
- 消えた語の重みは、同じ読みの別表記へ移さない（誤爆を避ける）
- 辞書の版（`R01.xxx`）と項目数をヘッダに持ち、移行した版を記録する

## v2 のファイル

`S:/SystemSettings/SgnanoIME/learn.dat`

```
ヘッダ 48 バイト:
  char magic[8] = "SGNIMEL2"
  u16 version = 2
  u16 header_size = 48
  u32 n_words
  u32 n_bigrams
  u32 dict_entries
  u32 checksum          // FNV-1a 32bit over records
  char dict_revision[16] // "R01.001"
  u32 reserved

単語レコード:
  u16 reading_len
  u16 surface_len
  i16 weight
  u16 age
  u8  reading[reading_len]
  u8  surface[surface_len]

連接レコード:
  u16 prev_len
  u16 surface_len
  i16 weight
  u16 age
  u8  prev[prev_len]
  u8  surface[surface_len]
```

- 文字列は UTF-8。読みはひらがな。
- 上限は単語 2,048、連接 1,024（いまと同じ）。
- 大きさの目安: 単語 1 件 30〜60 バイト、連接 1 件 20〜40 バイト。
  合計 **80〜120KB**。S: 8MB なら十分。
- 文字列を持つ分、RAM は単語表 2,048 × 16 バイト + 連接表 1,024 × 16 バイト
  + 文字列の置き場 40KB 程度（PSRAM）。

## 読み込みの手順

1. ヘッダを読み、magic/version/checksum を確かめる
2. すべてのレコードを読み、文字列と重みを表に入れる
3. `dict_revision` と `dict_entries` が今の辞書と同じなら、そのまま使う
4. 違うなら **移行**:
   - 各単語について、新辞書の読み索引を引き、表記が一致する項目があるか調べる
     - 読みをかなコードに直し、`sgime_dict_find`
     - 返った項目の `surface` を比べる
   - 無い語は捨てる
   - 連接は、両方の表記が新辞書に残っているものだけ残す
   - ユーザー辞書の語も「新辞書にある」とみなす
5. ヘッダの `dict_entries` / `dict_revision` を今の辞書に書き換えて保存する

## 実装の当たり

- `sgime_learn_rec_t` を広げる:
  ```c
  typedef struct {
      uint64_t hash;
      int16_t weight;
      uint16_t age;
      uint32_t reading_off, reading_len;
      uint32_t surface_off, surface_len;
  } sgime_learn_rec_t;
  ```
- `sgime_learn_t` に文字列の置き場（`char *strings; uint32_t strings_len, cap;`）を足す
- `sgime_learn_save_io` は v2 を書く
- `sgime_learn_load_io` は v2 を読み、必要なら移行する
- v1 のファイルは **読まない**（major を上げるので割り切る）。
  必要なら「v1 を読んで、文字列が無いので捨てる」だけにする
- 辞書の照合に `sgime_dict_has_word(dict, reading, surface)` を足す
  （読み索引を引いて表記を比べるだけ）

## 試験

1. v2 の保存→読み込みで、重みと文字列が一致する
2. 辞書を変えたふりをして、存在する語だけ残る
   - テスト用に「この語を辞書から外した」小さな辞書を作るか、
     ユーザー辞書で同じ読み・表記を足して照合を通す
3. `dict_revision` が変わっても、残った語の重みが同じ
4. 消えた語の連接が残らない
5. 空の学習ファイル、壊れた checksum、途中で切れたファイルで落ちない

## 版

- 学習ファイル v2 / プログラム **R02.001**
- 辞書は R01.001 のまま（辞書形式は変えない）
- 学習ファイルのタグは `learn-R02.001` のように分けてもよい
