# sgnano への組み込み（S: 8MB の検討記録）

> **2026-11-03 追記**: 現在の実機は **プログラム 8MB / S: 4MB / フォント 4MB**。
> この文書の S: 8MB・プログラム 4MB の前提は古い。実際の統合手順は
> `docs/handoff_sgnano_integration.md` を見ること。この文書は検討記録として残す。
>
> **現在の方針**: 実機では **USB ストレージを必須**とする。全辞書は USB に置き、
> S: 8MB には置かない。USB が見つからない場合は、かな入力のみで起動する。
> この文書は S: 8MB に辞書を置く案を検討した記録として残す。

`sgnanoime.dic` は約 **7.1MB**。S: 8MB に辞書を置く場合の変更点をまとめる。
実際の変更は sgnano 側で行う。

## 1. フラッシュの割り付け

```
0x000000 - 0x3FFFFF  プログラム（4MB）
0x400000 - 0xBFFFFF  S:（8MB）
0xC00000 - 0xFFFFFF  フォント ROM（4MB）
```

`sgnano/src/storage/sysdisk.h`:

```c
#define SYSDISK_OFFSET   0x00400000u
#define SYSDISK_BYTES    0x00800000u
```

`SYSDISK_SECTORS` は 16,384。BPB の総セクタ（16 ビット）に入る。

## 2. FAT12 の FAT を広げる

8MB / 4KB クラスタ = **2,048 クラスタ**。FAT12 は 1 クラスタ 1.5 バイトなので
約 3,072 バイト = 6 セクタ必要。いまの `FAT_SECS 4` では足りない。

`sgnano/src/storage/sysdisk.c`:

```c
#define FAT_SECS     8u     // 2,048 クラスタ + 余裕
```

`DATA_SEC` は `RSVD_SECS + NFATS * FAT_SECS + ROOT_SECS` で自動的に
8 + 16 + 8 = 32 セクタ（16KB、4KB にそろう）になる。
`ROOT_ENTS 128` のままでよい（辞書・学習・設定には十分）。

FAT12 の上限は 4,084 クラスタなので、2,048 は範囲内。

**注意:** いまの `sysdisk.c` のフォーマッタは `FAT_SECS 4` を前提に、
「ブロック 1 = FAT 2 つ（4KB に収まる）」「ブロック 2 = ルート」
「ブロック 3〜5 = システムのフォルダ」と決め打ちしている。
`FAT_SECS 8` にすると

- FAT 1 つが 8 セクタ（4KB）なので、2 つの FAT は 2 ブロックに分かれる
- ルートはブロック 3、データの先頭はブロック 4（セクタ 32）
- システムのフォルダはブロック 4〜6

になる。`format_block()` の FAT の書き方と、`sysdisk_init()` が書く
ブロック番号を合わせること。`looks_formatted()` と `sysdisk_map()` は
LBA で見ているのでそのままでよい。

## 3. 表示・ログ・検査

- `sysdisk_init()` のログの「2 MB」を `SYSDISK_BYTES / (1024*1024)` にする
- ビルド時の「像が 0xA00000 を越えたら失敗」を **0x400000** に変える
  （`scripts/sram_report.py` など）
- `sysdisk_flash_map()` は `XIP_NOCACHE + SYSDISK_OFFSET` のまま使える
- `sysdisk_map()` の LBA は S: の先頭から。辞書の extents の LBA と一致する

## 4. 辞書の置き方

S: をフォーマットした直後（ほかのファイルを置く前）に辞書を 1 回で置く。
FAT12 は空きが連続していれば 1 つのエクステントになる。

```sh
# PC 側（sgnano のリポジトリで）
scripts/zm.sh put --remote-dir S:/SystemFiles/SgnanoIME data/sgnanoime.dic
```

置いたら、実機で `usbfat_extents` の結果が `n == 1` になることを確かめる。
`n > 1` なら辞書が分断されている。S: をフォーマットし直して、辞書を最初に
置き直す（`sgime_dict_open_sgnano` は 1 エクステントだけを受ける）。

## 5. アプリ側の初期化

```c
#include "sgnanoime.h"
#include "mem/appmem.h"

static void *ime_alloc(void *ctx, size_t n) {
    (void)ctx;
    return app_alloc_psram(n, 8, "sgnanoime");
}
static void ime_free(void *ctx, void *p) {
    (void)ctx;
    app_free_psram(p);
}
static const sgime_alloc_t psram_alloc = { ime_alloc, ime_free, NULL };

sgime_dict_t *dict = sgime_dict_open_sgnano(
    "S:/SystemFiles/SgnanoIME/sgnanoime.dic", &psram_alloc);
if (!dict) { /* 辞書が無い・分断・形が違う */ }

sgime_config_t cfg = {
    .dict = dict,
    .alloc = &psram_alloc,
    .io = sgime_io_sgnano(),
    .learn_path = SGIME_LEARN_DEFAULT_PATH,
    .load_learning = true,
    .autosave_learning = true,
};
sgime_t *ime = sgime_create(&cfg);
```

`sgnano` 向けの `dist/libsgnanoime.a` は `SGIME_WITH_SGNANO=1` で組んである。
`sgime_dict_open_sgnano` と `sgime_io_sgnano` が `rbfs` / `sysdisk_map` を使う。

## 6. メモリの目安

- 辞書：S: のフラッシュ像をそのまま指す（PSRAM にコピーしない）
- 学習：単語 2,048 + 連接 1,024 = 約 36KB（PSRAM）
- Viterbi の作業場：入力 64 かな・132 クラスで約 100KB（PSRAM）
- 候補：最大 32 × 20 語で数十 KB（PSRAM）
- 辞書の読み出しは XIP のキャッシュを通る（S: はフラッシュ）

## 8. 外部辞書と USB

IPA / MeCab / SudachiDict を入れると辞書は 10〜50MB 以上になり、S: 8MB には
収まらない。現在は **USB ストレージを必須**とし、`docs/storage.md` の
`sgime_storage_t` で USB 上の辞書を必要なページだけ読む。S: には学習・
ユーザー辞書・設定だけを置く。

## 9. 全名詞辞書と S: 8MB

NAIST-jdic の全名詞を入れた辞書は約 7.1MB になり、S: 8MB に
システムファイルと同居させるのは難しい。実機では **USB ストレージを必須**
とし、USB の辞書を `sgime_storage_t` で読む。USB が無い場合は、辞書なしの
かな入力フォールバック（`sgime_kana_only()`）を使う。
