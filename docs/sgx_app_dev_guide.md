# SGNANO SGX（C / C++）アプリ開発入門ガイド

対象: sgnano α4 開発（`alpha4`、SGX ABI 5.47、`sdk/sgx/` MIT ライセンス） / 更新日: 2026-12-18

本書は、C / C++ で sgnano 用のネイティブ実行ファイル（`.sgx`）を開発・ビルド・実機実行するための入門ガイドです。API の網羅的な定義は [sgx_abi.md](sgx_abi.md)（PDF 版 `sgx_abi.pdf`）を参照してください。

---

## 1. SGX の仕組みと `sdk/sgx/` の構成

SGX（Sgnano Executable）は、RP2350B の PSRAM 上へ動的に読み込み・再配置して実行する位置独立バイナリ形式です。OS の機能は入口引数 `const sgx_api_t *api`（関数ポインタ表）経由で呼び出すため、ファームウェアを更新しても古い ABI で組んだ `.sgx` がそのまま動作します（現在 `SGX_ABI_MAJOR = 5`, `SGX_ABI_MINOR = 47`, 互換 `SGX_ABI_COMPAT_MAJOR = 4`）。

### `sdk/sgx/` の主要ファイル

| ファイル | 役割 |
|---|---|
| `sdk/sgx/sgx.cmake` | CMake ヘルパー（`sgx_add_program`, `sgx_add_overlay_module`, `sgx_add_overlay_pack`, `sgx_link_cxx`） |
| `sdk/sgx/sgx.ld` | リンカスクリプト（`ORIGIN = 0x00000000`, `LENGTH = 4096K`, `ENTRY(sgx_start)`） |
| `sdk/sgx/sgx_link.py` | `-Wl,-q` 付き ELF から `.sgx` 像＋32 bit 再配置表を生成（`MOVW`/`MOVT` 絶対再配置を検出・拒否） |
| `sdk/sgx/sgx_crt0.c` | スタートアップ（`sgx = api`, `sgx_libc_init`, `.init_array` 実行, `sgx_main` 呼出, `sgx_header` 定義） |
| `sdk/sgx/sgx_libc.c` | newlib-nano の `printf`/`malloc`/`fopen`/`exit` 等を `sgx_api_t` へ接続 |
| `sdk/sgx/sgx_dmath.S` | RP2350 DCP 倍精度演算をファームウェア版へ `--wrap` で転送 |
| `sdk/sgx/include/sgx_api.h` | 公開 ABI ヘッダ本体（定数・構造体・関数テーブル） |
| `sdk/sgx/include/sgx_progress.h` | `run_context()` に応じて端末・ログ・`progress_box` を自動切替するヘッダ |
| `sdk/sgx/include/sgx_overlay.h` | 4 MB 以上の大規模アプリ向けオーバーレイ API（ABI 4.1） |
| `sdk/sgx/sgx_iconv.c` | POSIX iconv の C ライブラリ（FreeBSD libc iconv / Citrus Project 由来。UTF-8・ASCII・Shift_JIS・ISO-2022-JP・EUC-JP・UTF-16LE・UTF-16BE） |
| `sdk/sgx/include/iconv.h` | iconv の公開ヘッダ（`iconv_open` / `iconv` / `iconv_close`） |
| `sdk/sgx/iconv_tables.inc` | `scripts/gen_iconv_tables.py` が FreeBSD の JIS 変換表から作る差分圧縮の生成物 |
| `sdk/sgx/ICONV_LICENSES.txt` | iconv 部品の著作権表示・BSD-2/3-Clause の条件・JIS 表の出所 |

---

## 2. 最小アプリの作成とビルド

### 2.1 最小の C ソース（`sgx_main`）

スタートアップ `sgx_crt0.c` が大域変数 `const sgx_api_t *sgx` を設定して `sgx_main(api, argc, argv)` を呼びます。

```c
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    char buf[128];
    snprintf(buf, sizeof buf, "Hello SGNANO! PSRAM free: %lu B\r\n",
             (unsigned long)api->psram_largest());
    api->term_write(buf, (uint32_t)strlen(buf));

    while (!api->stop_requested()) {
        int k = api->key();
        if (k == SGX_KEY_ESC || k == 'q') break;
        api->sleep_us(16000);
    }
    return 0;
}
```

より実践的な最小サンプルは `apps/hello/hello.c`（ファイル I/O・モード 7 描画・発音込み）を参照してください。

### 2.2 本体リポジトリ内でのビルド

`apps/CMakeLists.txt` で `sgx_add_program` を呼び、`ninja` でビルドすると `build/sgx/<name>.sgx` が生成されます。

```cmake
include(${CMAKE_SOURCE_DIR}/sdk/sgx/sgx.cmake)
sgx_add_program(myapp
    NAME "My App"
    FLAGS 1          # SGX_F_ESC_KEY (0x01)
    STACK 16384      # default 16 KB
    SOURCES myapp/main.c
)
```

**主な `FLAGS`（`SGX_F_*`, `sgx_api.h`）**:
- `SGX_F_ESC_KEY` (`0x01`): ESC キーを停止要求ではなくアプリ入力として受け取る（Shift+ESC で強制停止）
- `SGX_F_SRAM_STACK` (`0x02`): 入口スタックを高速 SRAM へ配置（不足時は PSRAM へ自動フォールバック）
- `SGX_F_WAIT_KEY` (`0x04`): ファイラー起動時、終了後に何かキーを押すまで画面を保持
- `SGX_F_FULL_TEXT` (`0x08`): テキスト 30 行すべてを使う
- `SGX_F_LOCALIZE` (`0x10`): ファイラーの言語設定を参照

### 2.3 外部リポジトリ型（GPL / LGPL 分離・独立開発）

ファームウェア本体へコピーレフト部品を入れないため、Doom（`sgnano_doomgeneric`）や MP3 エンコーダ（`sgnano_wav2mp3`）は独立リポジトリとして管理しています。外部リポジトリでは `sdk/sgx/` の写しを同梱し、独自の `arm-none-eabi` toolchain ファイルから `sgx.cmake` を読み込んで単体ビルドします。本体側 `apps/CMakeLists.txt` からは `ExternalProject_Add` で連携できます。

---

## 3. メモリ配置・ヒープ・動的ロードとの関係

### 3.1 バイナリ上限と実行時配置

- **像サイズ上限**: `image_size + bss_size <= 4 MB`（`SGX_LOAD_MAX`）。PSRAM の高位側（`VMEM_HEAP_HIGH`）に 32 B 整列で配置され、キャッシュ窓（`0x11...`）経由で実行されます。高位寄せにより、モード 2 FB を解放（`fb_release()`）したときに大きな連続空きが残ります。
- **スタック**: 入口タスク既定 16 KB（最小 1 KB）。全タスクのスタック下限は Cortex-M33 の `PSPLIM` レジスタでハードウェア監視されます。
- **C 標準ヒープ（`malloc` / `free`）**: `sdk/sgx/sgx_libc.c` が 64 KB チャンク単位（最大 48 チャンク、上限 **4 MB**）で自動拡張します。`sgx_heap_reserve(bytes)` で事前確保、`sgx_heap_add_region(p, bytes)` で `fb_lend_spare()` 等で借りた領域を固定チャンクとして編入できます。
- **`psram_alloc` と `sram_alloc` の使い分け**:
  - `api->psram_alloc(n)`: 画像バッファや 4 MB を超える大データ向け（キャッシュ窓、32 B 整列）。
  - `api->sram_alloc(n)`: DMA や熱いループ用テーブルなど、数十 KB 以下の高速領域に限定して使用。256 B 以下は上端から確保して断片化を防ぎます。
  - 未解放ブロック（1 プログラム最大 48 枠）は終了時にファームが自動回収します。
- **常駐モジュールの動的退避（`dynload`）**: SGX 起動時、ファームは USB パッド・マウス・光学ドライブ・ファイラー等の常駐 SRAM モジュールをフラッシュへ退避して SRAM 空きを最大化します（終了時に自動復元）。

---

## 4. 行儀のよい SGX アプリの作法

### 4.1 ABI バージョンの実行時チェック

`sgx_api_t` は常に末尾追記で拡張されるため、新しい ABI の関数を使う前に必ず `api->size` を確認します。

```c
bool has_save = (api->size >= offsetof(sgx_api_t, gfx_image_save)
                            + sizeof(api->gfx_image_save))
                && (api->gfx_image_save != NULL);
```

### 4.2 協調停止と障害隔離

- **停止応答**: 長い計算ループ内では定期的に `api->stop_requested()` を確認するか、`sleep_us()` / `yield()` を呼んでください。停止要求から 2 秒間応答しないと `MB_SIGKILL`（終了コード **137**）で強制停止され、未書戻しのブロックストア等が破棄されます。
- **スタック溢れ隔離**: スタックが `PSPLIM` を割ると UsageFault (`STKOF`) が発報し、ファームが当該 SGX プログラムのみを終了コード **139** で隔離終了させます（VGA 描画やシステム本体は停止しません）。

### 4.3 実行コンテキスト（`run_context()`、ABI 5.11）への対応

同じ `.sgx` でも、ファイラー・シェル・パイプ・ファイラー `!` ポップアップのどこから呼ばれたかで出力方法を変える必要があります。

| `api->run_context()` | 状況 | 推奨する出力方法 |
|---|---|---|
| `SGX_RUN_FILER` (0) | ファイラーから直接実行 | 自由に画面モード変更・端末出力可 |
| `SGX_RUN_SHELL` (1) / `CHILD` (3) | シェル `sgsh` から実行 | `term_write` / 画面モード変更可（終了時は元へ戻る） |
| `SGX_RUN_PIPE` (2) | シェルのパイプライン中 | 画面を触らず stdout（`term_write`）へデータ出力 |
| `SGX_RUN_POPUP` (4) | ファイラー `!` メニュー | ファイラー画面を壊さず `progress_box()` と `log()` を使用 |

ヘッダオンリーの `sdk/sgx/include/sgx_progress.h` を使うと、上記 5 コンテキストの進捗表示を 1 本のコードで自動切替できます。

### 4.4 Core 0 サブタスク（`task_create_core0`、ABI 5.19）の安全な使い方

Core 1 から最大 4 本まで Core 0 上の計算専用サブタスクを起動できます（描画・音声の空き時間で並列動作）。

- **Core 0 から安全に呼べる API**: `core_id`, `task_alive`, `task_exit`, `task_self`, `stop_requested`, `yield`, `sleep_us`, `us`, `ms`, `utc_us`, `clock_set`, `random_seed`, `program_id`, `program_dir`, `program_path`, `vsnprintf`, `sem_give`（doorbell 経由で Core 1 を起床）, `double_funcs`。
- **Core 0 から呼んではいけない API（Core 1 専用）**: ファイル I/O、端末出力、画面モード変更、`psram_alloc` / `sram_alloc`、`mutex_*` / `queue_*` / `sem_take`、`task_create` / `spawn`、ネットワーク。
- **PSRAM 上の不可分命令に注意**: RP2350 の PSRAM 上では `LDREX`/`STREX` が成立しないため、`std::atomic` の CAS ループは使えません。計算バッファの確保・I/O は Core 1 で行い、Core 0 からの完了通知には `api->sem_give()` または Core 1 側の `api->task_join()` を使ってください。

### 4.5 文字コード変換（iconv、`sdk/sgx/sgx_iconv.c`）

`sdk/sgx/` には POSIX iconv の C ライブラリが入っています（2026-12-18）。FreeBSD libc iconv（Citrus Project 由来）の移植で、BSD-2-Clause / BSD-3-Clause です。著作権表示と条件、変換表の出所は `sdk/sgx/ICONV_LICENSES.txt` にあります。

使うには `sgx_add_program` の `SOURCES` に `sdk/sgx/sgx_iconv.c` を足し、`sdk/sgx/include` をインクルードパスに含めて `<iconv.h>` を読込みます。

```c
#include <iconv.h>
#include <string.h>

iconv_t cd = iconv_open("Shift_JIS", "UTF-8");
if (cd != (iconv_t)-1) {
    char in[] = {0xE6, 0x97, 0xA5}; /* 日 */
    char out[16];
    char *ip = in;
    size_t il = sizeof in;
    char *op = out;
    size_t ol = sizeof out;
    if (iconv(cd, &ip, &il, &op, &ol) != (size_t)-1) {
        size_t n = (size_t)(op - out);
        /* out[0..n-1] を書き出す */
    }
    iconv_close(cd);
}
```

- **対応する文字コード**: `UTF-8`・`ASCII`・`Shift_JIS`・`ISO-2022-JP`・`EUC-JP`・`UTF-16LE`・`UTF-16BE`。名前の大文字・小文字と `-` `_` の違いは無視します。
- **戻り値と `errno`**: `iconv_open` は失敗で `(iconv_t)-1` を返します。`iconv()` は変換できない・不正な入力列で `EILSEQ`、入力が途中で終わった（不完全）状態で `EINVAL`、出力の置き場が足りない状態で `E2BIG` を入れ、`(size_t)-1` を返します。失敗後も未変換の入力と出力済みの位置は引数に反映されます。
- **状態の操作**: `iconv(cd, NULL, NULL, &op, &ol)` でシフト状態を吐き出し（ISO-2022-JP の終わりの `ESC ( B` など）、`iconv(cd, NULL, NULL, NULL, NULL)` で初期状態へ戻します。
- **UTF-16**: 復号のとき先頭に BOM があれば読み飛ばし、符号化のとき BOM は付けません。
- **JIS の表**: FreeBSD の JIS 変換表を元にし、JIS X 0208:1978 / 1990 と JIS X 0212、半角カナ、ISO-2022-JP の ASCII / ローマ字切替を扱います。JIS X 0208:1990 の 0x213D は U+2014 に復号し、U+2015 は 0x213D に符号化します。Shift_JIS と EUC-JP の 0x5C・0x7E は U+00A5・U+203E に対応します。

sgcc で M33 の `.sgx` を作るときは、sgcc の内蔵 `<iconv.h>` に同じ実装と表が埋め込まれるため、`sdk/sgx/include/iconv.h` と `sgx_iconv.c` を別に足す必要はありません（M33 以外のターゲットでは宣言だけで、実装はリンクされません）。
