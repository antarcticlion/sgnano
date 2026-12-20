# Alpha-4 Release Technology Preview 2026.12

**リリース ID**: `alpha4-2026.12`  
**タグ**: `alpha4-2026.12`  
**ビルド ID**: `alpha4-2026.12+g407132fa`  
**公開日**: 2026-12-21  
**状態**: α4 正式版（pre-release）。本流 `sgnano`（ボード 1）・`sgcore` RP2350B + PSRAM + USB MSC（ボード 2）・`sgcore` RP2350A + PSRAM なし（ボード 3）の **3 台実機体制** で検証したリリースです。

---

## この版について

α4（`alpha4-2026.12`）の最大の目玉は、**画面・音・MIDI を省いたヘッドレス・フル SMP 構成 `sgcore`（通常 3 言語版 2 種 ＋ 言語無し軽量 1 MB 枠版 2 種の計 4 UF2）** の正式投入です。あわせて本流 `sgnano` 側でも、SGX ABI 5.51（C ランタイム共有・複数 PIO 選択・MCULINK）、mruby プレリュード事前コンパイル、`sgcc` 最適化（`-O0`/`-O1`/`-Os`）、`iconv`、シリアル端末／TUI 改善、POSIX IPC マルチインスタンス検証を行いました。

### 1. ヘッドレス構成 `sgcore` の新設（4 種 UF2）
- **通常版（3 言語搭載・ファーム枠 2.5 MB）**:
  - `sgcore-alpha4-2026.12-rp2350a.uf2`（RP2350A、UART1 GP26/GP27）
  - `sgcore-alpha4-2026.12-rp2350b.uf2`（RP2350B、UART0 GP44/GP45）
  - 残余フラッシュすべてを自動で内蔵ドライブ `S:`（FAT12）に割り当て（4 MB 基板で約 1.5 MB、8 MB 基板で 5.5 MB、16 MB 基板で 13.5 MB）。
- **言語無し軽量版（SGX 専用・ファーム枠 1.0 MB・RP2354 対応）**:
  - `sgcore-alpha4-2026.12-nolang-rp2350a.uf2`（実測 564 KB、**内蔵 2 MB フラッシュの RP2354 でも `S:` 1.0 MB を確保可能**）
  - `sgcore-alpha4-2026.12-nolang-rp2350b.uf2`（実測 564 KB）
- **PSRAM CS 設定の統合**: ファームを CS ピン別に分けず、`S:/SystemSettings/sgcore.cfg` または `psram` コマンドで `gp0` / `gp8` / `gp19` / `gp47`（RP2350B のみ） / `none` を指定。初回起動は安全のため `psram = none`（SRAM 単体）。未搭載基板で誤設定しても `no PSRAM answered` で安全に SRAM 単体へフォールバック。
- **SRAM 単体モード（PSRAM なし）の実用化**:
  - `partitions` 事前確保で分断ゼロ（通常版: 空き **278 KB 連続**、言語無し版: 空き **297 KB 連続**）。
  - シェル履歴の小ヒープ安全化（`hist_save` / `hist_load` / `hist_add`）、`rbfile_mrb_prelude` の `mrbc -B` 事前コンパイル、`rbfs.c` `list_alloc()` の 96 KB → 24 KB → 12 KB 段階フォールバックにより、**RP2350A（PSRAM なし）でも MicroPython / SG BASIC / 外部 SGX に加え、mruby の `.mrb` バイトコードおよび小〜中規模 `.rb` ソース実行＋`File.write`/`File.read` が動作**。
- **SMP・周辺機能**: Core 0 / Core 1 フル SMP `sgsh`・ジョブ制御・3 言語並列・書庫 6 形式（tar/zip/7z/gzip/bzip2/xz）・USB MSC 複数ドライブ並列 R/W（FAT/exFAT/NTFS）・ZMODEM（`rz`/`sz`）・`S:/SystemSettings/Startup.cfg` キオスク自動起動・空き GPIO（GP2〜43）＆ PIO0〜2（12 SM）開放・`MCULink`（RP2 PIO/SPI + ループバック）。

### 2. SGX ABI 5.48〜5.51・mruby 事前コンパイル・開発ツール強化
- **SGX ABI 5.48〜5.51**: `strtod`/`strtof` 共有（5.48）、C 標準関数・ヒープのファーム統合（5.49、SGX バイナリ大幅軽量化）、複数 PIO 選択（5.50）、`MCULink` リンク層（5.51、本流 `sgnano`・`sgcore` 両対応、3 言語＋SGX 結合）。
- **mruby プレリュード事前コンパイル**: `rbfile_prelude.rb`（8,667 B IREP）および `rbsocket_prelude.rb`（355 B IREP）を `mrbc -B` で事前コンパイルし `mrb_load_irep()` 読み込みへ移行（起動高速化＋ヒープ節約）。
- **`sgcc` / `sgas` / `make` / `iconv` / `comrun`**:
  - `sgcc` に最適化オプション `-O0` / `-O1` / `-Os`（既定 `-Os`）を実装（全 5 CPU 対応）、非 M33 ターゲットでも `main(argc, argv)`・`malloc`・ファイル I/O に対応。
  - `sgas` に `.include` / `.macro`・`-c` オブジェクト出力を追加。
  - FreeBSD libc 由来 `iconv` を SGX SDK・`sgcc`・`iconv.sgx` へ移植。
  - `sgcore` 上でも `sgcc` による **全 5 CPU（M33 / x86 / 6502 / Z80 / 68000）のコンパイル＋`S:/bin/comrun.sgx` 実行**、`sgas`、`make`、`iconv` の全件動作を実機確認。
- **シェル・TUI・ファイラー（`Rev01.187`）**:
  - `sgsh` の VFP 対応自前 `sh_setjmp`/`sh_longjmp`、大きいパイプの一時ファイルスピル、`dir` エイリアス、ドライブ切替、`cd -`、`df` 重複修正、コマンド補完改善。
  - `btop`（両コア負荷グラフ・端末サイズ追従）、`less`（端末サイズ追従・終了時 SGR リセット）、`bat`（非ページャ出力・メモリリーク修正）、`cursesdemo`（シリアル端末属性改善）。
  - ファイラー: 起動後初期画面（ファイラー / シェル）設定、`LRCHECK` 遠隔自己検証、モード 8/9 描画と `S:` 書込み共存修正。

### 3. 新規・更新ドキュメント（Markdown + PDF）
- `docs/sgcore_manual.md` / `.pdf`: `sgcore` リファレンスマニュアル（4 種 UF2・RP2354・SRAM 単体・5 CPU 開発ツール反映）。
- `docs/sgnano_architecture_guide.md` / `.pdf`: `sgnano` システム詳細解説。
- `docs/sgx_abi.md` / `.pdf`: ABI 5.51（§5.58 複数 PIO、§5.59 MCULINK）へ更新。
- `docs/machine_api.md`: 複数 PIO・`MCULink`（3 言語）を追記。
- `docs/design/*.md`: RTOS・メモリ・映像・描画・サウンド・Ruby・シェル等の実装仕様書 9 本。

---

## 3 台実機・ホスト検証結果

- **ホスト試験**: 62 言語ロケール `make_locale.py --strict` **62/62 OK（396/396）**、`test_sh.py` **74 scenes 0 NG**、`test_mruby.py` **23/23 OK**（`fs_compat.rb` 74/74 行 CRuby 一致）、`test_btop_bat.py` **17/17 OK**、ホスト全件実質 **89/89 PASS**。
- **ボード 1（本流 `sgnano`）**: `stress_sgx.sh` **PASS**（60.7s / 59.1 fps / max_clean 103 / 54 rounds / 6,912 KB R/W / errors 0）、`test_device.py` **20/20 PASS**、`test_launch.py` **134/134 START（実リーク 0）**、`test_modes.py` **ALL PASS**、`test_sgnano_ipc_torture.py` 7/10 PASS（T1 7 並列 1300/1300・`SYSFSCK bad=0`）。
- **ボード 2（`sgcore` RP2350B + PSRAM 8 MB + USB MSC）**: `test_sgcore_release.py` 23/25 PASS + `Startup.cfg` PASS、3 言語 SMP・書庫 6 形式・USB MSC 3 並列 R/W・PIO0〜2・MCULINK、`test_sgcore_ipc_torture.py` 9/11 PASS（`dSRAM=0 KB / dPSRAM=3 KB`）、**全 5 CPU（M33 / x86 / 6502 / Z80 / 68000）`sgcc` + `cpuguess` + `S:/bin/comrun.sgx` + `sgas` + `make` + `iconv` 全件 PASS**、`fsck 0 problems`。
- **ボード 3（`sgcore` RP2350A + 8 MB フラッシュ・PSRAM なし）**:
  - 通常版（5.5 MB `S:`・SRAM 278 KB 連続）: mruby `.rb` ソース＋`File.write`/`File.read`・`-e`・SG BASIC・MicroPython・`Startup.cfg` キオスク自動起動・`psram gp0` 安全フォールバック・`fsck 0 problems` すべて PASS。
  - 言語無し版（1 MB FW / 7.0 MB `S:`・SRAM 297 KB 連続）: ZMODEM SGX 8 本転送（8/8）・`hello`/`df`/`cat|grep|sort|wc`/`awk`/`bat`/`& + wait`・`Startup.cfg` SGX 自動起動・`dSRAM=0 KB`・`fsck 0 problems` すべて PASS。

---

## 配布物

| ファイル | 中身 |
|---|---|
| `sgnano-alpha4-2026.12-full.uf2` | **本流 `sgnano` 全体 UF2**（ファーム＋最新 `S:` システムドライブ＋EmbFont16 v2.0 フォント ROM のフルセット。初回導入向け・S: は初期化されます） |
| `sgnano-alpha4-2026.12-firmware.uf2` | 本流 `sgnano` ファームウェア本体（S: とフォント ROM は残ります） |
| `sgnano-alpha4-2026.12-system-font.uf2` | 本流 `sgnano` 後半 8 MB（`S:` 4 MB ＋ EmbFont16 v2.0 フォント ROM 4 MB） |
| `sgcore-alpha4-2026.12-rp2350a.uf2` | ヘッドレス `sgcore` 通常版（RP2350A、3 言語あり、2.5 MB 枠） |
| `sgcore-alpha4-2026.12-rp2350b.uf2` | ヘッドレス `sgcore` 通常版（RP2350B、3 言語あり、2.5 MB 枠） |
| `sgcore-alpha4-2026.12-nolang-rp2350a.uf2` | ヘッドレス `sgcore` 言語無し軽量版（RP2350A / RP2354、SGX 専用、1.0 MB 枠） |
| `sgcore-alpha4-2026.12-nolang-rp2350b.uf2` | ヘッドレス `sgcore` 言語無し軽量版（RP2350B、SGX 専用、1.0 MB 枠） |
| `sgnano-alpha4-2026.12-bin.zip` | 外部開発ツール・TUI（`bin/`: `sgcc.sgx`・`sgas.sgx`・`make.sgx`・`iconv.sgx`・`bat.sgx`・`btop.sgx`・`cursesdemo.sgx`） |
| `sgnano-alpha4-2026.12-samples.zip` | 3 言語（mruby / MicroPython / SG BASIC）見本プログラム一式 |
| `sgnano-alpha4-2026.12-testapp.zip` | テストアプリ一式（外部ドライブの `A:/testapp/` 展開用、SGX 48 本を α4 ビルドへ更新済み） |
| `sgnano-alpha4-2026.12-docs.zip` | 文書一式（`sgcore_manual.pdf`・`sgnano_architecture_guide.pdf`・`sgx_abi.pdf` 5.51・各種ガイド・設計仕様・マニュアルページ・`LICENSE`/`LICENSES/`） |
| `sgnano-alpha4-2026.12-sdk.zip` | SGX SDK 一式（ABI 5.51、`sgcurses`・`iconv` を含む） |
| `SHA256SUMS` / `manifest.json` | 配布物の SHA-256 ハッシュとメタデータ |

---

## 既知の制約

詳細は `docs/release/KNOWN_LIMITATIONS.md` を参照してください。主な項目:
- **`sgcore` の PSRAM 設定**: 初回起動は安全のため `psram = none` で起動します。PSRAM 搭載基板では `psram gp0`（WeAct 等）または `psram gp47`（Waveshare 等）を実行して `reboot` してください。
- **`sgcore` SRAM 単体モード**: MicroPython・SG BASIC・外部 SGX・mruby（`.mrb` および小〜中規模 `.rb` + File I/O）が動作します。大規模 `.rb` のオンボードコンパイルや書庫圧縮（`zip`/`7z`/`gzip`/`bzip2`/`xz`）は PSRAM 構成を推奨します。
- **`sgcore` での `comrun`**: 埋め込み像を持たないため、`S:/bin/comrun.sgx <file>` のように外部バイナリを直接指定して実行してください。
