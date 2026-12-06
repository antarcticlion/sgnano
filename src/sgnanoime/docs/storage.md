# 辞書の置き場所と USB ストレージ

## いま

- **実機では USB ストレージを必須**とする。全辞書は USB に置く。
- S: 8 MiB には辞書を置かず、学習・ユーザー辞書・設定だけを置く。
- ホスト: `sgime_dict_open_io()` が `--sd` の辞書を RAM に読む。
- sgnano: `sgime_dict_open_sgnano()` が S: のフラッシュ像を直接指す
  （ホスト/試験用。実機の全辞書は USB から読む）。
- 辞書は約 7.1 MiB。S: 8 MiB にシステムファイルと同居させない。

## ランダム読み出し（実装済み）

公開の口は `sgime_storage_t`:

```c
typedef struct {
    int (*read_at)(void *ctx, uint64_t offset, void *buf, size_t len);
    int (*size)(void *ctx, uint64_t *out);
    void *ctx;
} sgime_storage_t;

sgime_dict_t *sgime_dict_open_storage(const sgime_storage_t *storage,
                                      const sgime_alloc_t *alloc);
```

`sgime_dict_open_storage()` は次のように動く。

- ヘッダ（96 バイト）を読む
- `buckets` / 連接行列 / `class_meta` / クラス名だけを RAM に読む
- `entries` / `reading_idx` / `reading_pool` / `surface_pool` は
  **4 KiB ページ × 16 ページの LRU キャッシュ**（64 KiB）経由で読む
- 辞書全体（約 7.1 MiB）を RAM に載せない
- 読み出し回数・バイト数は試験用の `read_at` で確認できる

`test_storage` では、同じ辞書をメモリから開いた場合と `read_at` から
開いた場合で、項目・読み・連接行列・変換・予測が一致することを確認する。
7.4 MiB の辞書を開いて変換・予測するまでに、79 回・約 345 KiB の
読み出しで済む（辞書全体は読まない）。

### 必要な理由

- IPA / MeCab / Sudachi の辞書は数十 MB になりうる。
- S: のフラッシュには置かず、USB を必須にする。
- USB メモリのファイルを、必要なページだけ読めればよい。

### キャッシュの構成

```
sgime_storage_t
   └─ 4 KiB × 16 ページの LRU キャッシュ（64 KiB）
        ├─ entries (8 bytes × n)
        ├─ reading_idx (8 bytes × n)
        ├─ reading_pool
        └─ surface_pool
```

- `buckets`（257 × 4）、連接行列（142² × 2 = 約 40 KiB）、
  `class_meta`、クラス名は開くときに RAM に読む。
- 読みの二分探索は `reading_idx` のページを読む。
- 候補生成は `entries` と `surface_pool` のページを読む。
- 学習・ユーザー辞書は今まで通り S: の小さいファイルに書く。

### 接続口

- ホスト: `sgime_storage_host_open(path, alloc)` が `FILE *` を
  `read_at` に写す。`--usb-dict` で textsim から試せる。
- sgnano: `sgime_storage_sgnano_open(path, alloc)` が
  `rbfs_ra_open` / `rbfs_ra_read` を `read_at` に写す。
  `alloc` は PSRAM のアロケータを渡す（必須）。
- 試験: `tests/test_storage.c` が `fseeko` + `fread` のアダプタで
  メモリ辞書と比較する。

### sgnano での実装

- USB のブロック読み出し（`usb_read_sector` など）を `read_at` に写す。
- アプリ時間の中で読み、`usb_lock` と `app_yield` を回す。
- 辞書の配置は「ファイル」として扱い、USB 上の辞書を読む。
  S: の連続エクステント要求は使わない。

## 配布物

- 辞書ファイルは `data/` に置くが、巨大な外部辞書は Git に入れない。
- 生成物の SHA-256 とリビジョンを manifest に残す。
- 実機の辞書は `USB:/SgnanoIME/` に置く（USB 必須）。
- ホストでは `--sd` で USB の写しを指定する。

## 辞書が見つからないとき

USB ストレージを接続しない、または辞書が見つからない場合、Jinenjyo は
起動を諦めず **ひらがな/カタカナ入力だけ** に制限する。

- `sgime_create()` は成功する
- `sgime_kana_only()` が true
- `sgime_convert()` は組成をそのまま 1 候補として返す
- 画面は「辞書なし: かな入力のみ」を出す

実機では USB ストレージを必須とし、USB の辞書を `cfg.dict_path` /
`sgime_storage_t` で渡す。USB が無いときは、少なくともかな入力が使える。
