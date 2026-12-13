# textsim の IME を sgnano 本体へ戻す

> **2026-11-03 追記**: 実機の現在の構成（プログラム 8MB / S: 4MB / フォント 4MB）と
> USB 必須の辞書経路は `docs/handoff_sgnano_integration.md` にまとめ直した。
> この文書の「S: 8MB」「`sgime_dict_open_sgnano` を実機で使う」は古い。
> 統合は新しい申し送りを優先すること。

`sgnano_textsim` で動いている `fedit.c` + sgnanoime を、実機の
`sgnano/src/filer/` へ戻すための手順。ホスト固有の部分（Qt・sd/）だけを
差し替える。

## 1. 持っていくもの

| textsim | sgnano 本体 |
|---|---|
| `src/host/fedit.c` の IME 部分 | `src/filer/fedit.c` に同じ差分を入れる |
| `src/host/ime.c` | `src/filer/ime.c`（`SGNANOIME_SGNANO` で組む） |
| `src/host/include/filer/ime.h` | `src/filer/ime.h` |
| `../sgnano_ime` | 同じリポジトリを sgnano の隣に置く |
| `libsgnanoime.a` | sgnano の CMake にリンク |

`src/host/fedit.c` は sgnano の `src/filer/fedit.c` のコピーなので、
差分は次の 5 か所だけ:

1. `put_candidates()`
2. `put_title()` の `漢` 表示
3. `draw_msg()` の文節行
4. `draw_row()` の `ROW_KEYS` 分岐と `plan_rows()` の再描画
5. `fedit_key()` の Ctrl-U

`fedit_host_*` はホスト専用なので持ち込まない。

## 2. IME アダプタ

`src/host/ime.c` を `src/filer/ime.c` に置き、コンパイル定義を変える:

```c
#define SGNANOIME_SGNANO 1
```

`SGNANOIME_SGNANO` の側は:

- `sgime_dict_open_sgnano(SGIME_DICT_DEFAULT_PATH, &alloc)`
  - S: の辞書をフラッシュの像のまま指す（コピーしない）
- `sgime_io_sgnano()`（`rbfs`）
- `app_alloc_psram` / `app_free_psram` のアロケータ
- `sgime_create` に `cfg.alloc` を渡す

ホスト側の `sd/` 解決（`getenv` / `GetModuleFileNameA`）は
`#if !defined(SGNANOIME_SGNANO)` の中だけなので、実機には入らない。

## 3. CMake

sgnano の CMake に:

```cmake
set(SGNANOIME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../sgnano_ime")
set(SGIME_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SGIME_HOST_BUILD OFF CACHE BOOL "" FORCE)
set(SGIME_WITH_SGNANO OFF CACHE BOOL "" FORCE)   # アダプタはこちら側で使う
add_subdirectory("${SGNANOIME_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/sgnanoime")

target_link_libraries(sgnano PRIVATE sgnanoime)
target_include_directories(sgnano PRIVATE "${SGNANOIME_DIR}/include")
target_compile_definitions(sgnano PRIVATE SGNANOIME_SGNANO=1)
```

`SGIME_HOST_BUILD=OFF` で `libsgnanoime.a` を組むと、`io_host.c` は
スタブになる。sgnano 側の `io_sgnano.c` / `dict_sgnano.c` は
`SGIME_WITH_SGNANO=1` の別ライブラリにするか、sgnano のソースに
直接入れる。いちばん簡単なのは、`sgnano_ime` を
`SGIME_WITH_SGNANO=1` で組んだ `dist/libsgnanoime.a` をリンクし、
`sgnano` 側で `rbfs` / `sysdisk_map` / `app_yield` を解決する形。

## 3.5 言語とストレージ

- 日本語エンジンは **Jinenjyo**。`sgime_engine_name(SGIME_LANG_JA)` で名前を
  出せる。
- `src/lang.c` の言語ドライバを sgnano 側にもそのまま持っていく。
  `sgime_config_t.language` の既定は `SGIME_LANG_JA`。
- `sgime_config_t.dict_path` で辞書のパスを差し替えられる。実機では
  **USB ストレージを必須**とし、`sgime_storage_sgnano_open()` で
  `rbfs_ra_open` / `rbfs_ra_read` を `sgime_storage_t` に写し、
  `sgime_dict_open_storage()` で開く（`docs/storage.md`）。
  `alloc` には PSRAM のアロケータを渡す。
- 辞書を開けない場合、`sgime_create()` は失敗せず `sgime_kana_only()` が
  true になる。画面に「辞書なし: かな入力のみ」を出し、変換は組成を
  そのまま返す。USB を接続していないときのフォールバック。
- 英語・韓国語・台湾中国語のドライバも `sgime_key` だけで動く。
  sgnano のキー入力から同じ入口に渡せる。
- textsim の LLM 訓練口（`--train-port` / `TrainServer`）は **ホスト専用**。
  `libsgnanoime` には入れない。実機で同じことをするなら、USB / シリアル /
  ファイルのコマンド口を sgnano 側に用意し、`sgime_feed_utf8` →
  `sgime_convert` → `sgime_commit` の通常経路を呼ぶ。

## 4. 起動と終了

- `ime_init()` は **S: が使えるようになってから** 1 回呼ぶ
  （起動時なら `sysdisk_init()` の後。アプリのタスクから）
- `ime_shutdown()` は終了時、またはエディタを閉じて PSRAM を返すとき
- 学習は確定のたびに更新され、`autosave_learning` で 16 回ごとに保存
- エディタを閉じるときは `ime_cancel()`（`fedit_close()` が呼ぶ）

辞書の直接マップは `rbfs_ra_open` と `sysdisk_map` を使うので、
USB とアプリ時間の文脈で呼ぶ。`sgime_dict_open_sgnano()` の中身は
`sgnano_ime/src/dict_sgnano.c`。

## 5. USB と S: の用意

- **USB ストレージを必須**とする（`docs/storage.md`）
- `USB:/SgnanoIME/sgnanoime.dic`（約 7.1MB）を置く
- S: には `SystemSettings/SgnanoIME/learn.log`（学習、160KB 固定）と
  `SystemSettings/SgnanoIME/user.tsv`（ユーザー辞書）を置く
- 配布物に `learn.log` / `learn.dat` / `user.tsv` を入れない
- USB が無い場合は、かな入力のみのフォールバックで起動する

## 6. 実機で確かめること

1. `kanji` + Space + Enter → 漢字
2. `kyouhaiitenkidesune` + Space → 今日は良い天気ですね
3. 候補が 29 行目、文節が 28 行目に出る
4. ←→ で文節、↑↓ / Space で候補
5. Enter で確定し、本文に挿入される
6. 確定後に `learn.log` が更新される
7. Ctrl-U で `user.tsv` に追加される
8. 再起動後も学習・ユーザー辞書が効く
9. 候補が多いとき、選択中の候補が見える（`<` / `>`）
10. メモリ: 辞書は S: の像を指す。学習・ユーザー辞書・Viterbi の
    作業場は PSRAM。

## 7. 注意

- `fedit.c` の `pending_commit` は 1024 バイトに増やしてある
  （長い連文節の確定）
- `put_candidates()` は `text_cell_width()` を候補数だけ呼ぶ。
  アプリ時間の中で済ませる
- `sgime_io_sgnano()` の `rbfs_*` は `usb_lock` を取る。エディタの
  アプリ時間から呼ぶこと
- 辞書が分断されていると `sgime_dict_open_sgnano()` は失敗する。
  S: をフォーマットして辞書を最初に置き直す
- 学習ファイルは辞書の項目数を持つ。辞書を作り直すと今は捨てられる
  （`docs/learning_migration.md` の v2 で引き継ぐ予定）
