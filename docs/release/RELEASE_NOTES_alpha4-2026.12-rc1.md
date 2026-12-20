# Alpha-4 Release Candidate 1 (2026.12)

**リリース ID**: `alpha4-2026.12-rc1`  
**タグ**: `alpha4-2026.12-rc1`  
**ビルド ID**: `alpha4-2026.12-rc1+gd68f7094`  
**作成日**: 2026-12-21  
**状態**: α4 リリース候補 1（pre-release）。本流 `sgnano`（ボード 1）と新設ヘッドレス構成 `sgcore`（ボード 2）の 2 台体制で検証したリリース候補です。

---

## この版について

α4 の最初のリリース候補（`alpha4-2026.12-rc1`）です。`alpha3-2026.12.2` からの最大の追加は、**画面・音・MIDI を省いたヘッドレス・SMP 構成 `sgcore`** です。また、本流 `sgnano` 側でも SGX ABI 5.51（C ランタイム統合・複数 PIO 選択・MCULINK）・`sgcc` 最適化（`-O0`/`-O1`/`-Os`）・`iconv`・シリアル端末/TUI 改善・POSIX IPC マルチインスタンス検証・大量の不具合修正を行いました。

- **ヘッドレス構成 `sgcore` の新設（RP2350A / RP2350B の 2 UF2）**:
  - 映像・音声・MIDI を外した軽量コア（2.5 MB ファーム枠＋残りフラッシュすべて `S:`）。
  - **UF2 は `sgcore-rp2350a.uf2` と `sgcore-rp2350b.uf2` の 2 種類に統合**。PSRAM CS（`gp0` / `gp8` / `gp19` / `gp47` / `none`）やクロック分周は `S:/sgcore.cfg` またはシェルコマンド `psram` で設定し、既定は安全起動の `psram = none`（SRAM 単体）。
  - デュアルコア SMP（Core 0 + Core 1）対応の `sgsh`・ジョブ管理・3 言語（SG BASIC / MicroPython / mruby）並列実行・外部 SGX 実行（ABI 5.51）・書庫 6 形式（tar/zip/7z/gzip/bzip2/xz）・USB MSC 並列 R/W（FAT/exFAT/NTFS）・ZMODEM 転送・`S:/SystemSettings/Startup.cfg` キオスク自動起動・空き GPIO（GP2〜43）と PIO0〜2（12 SM）開放・`MCULink`（RP2 PIO/SPI＋ループバック）に対応。
  - **SRAM 単体モード（PSRAM なし）の制約**: 空きヒープ 278 KB 連続（最大連続 278 KB）。シェル・SG BASIC・MicroPython・外部 SGX が動作。**mruby は事前コンパイル済み `.mrb` バイトコードのみ対応**（`.rb` ソース実行には PSRAM を推奨）。
- **SGX ABI 5.48〜5.51 と SGX バイナリ大幅軽量化**:
  - ABI 5.48（`strtod`/`strtof` をファーム共有）、ABI 5.49（C 標準関数・ヒープをファーム共有、SGX 167 本で大幅削減）、ABI 5.50（複数 PIO 選択 `available_mask`/`select`/`set_gpio_base`）、ABI 5.51（`MCULink`）。
  - 本流 `sgnano`・`sgcore` ともに `MCULink` を実装し、3 言語（MicroPython / mruby / SG BASIC）と SGX から利用可能。
- **`sgcc` / `sgas` / `iconv` / `comrun` の強化**:
  - `sgcc` に最適化オプション `-O0` / `-O1` / `-Os`（既定 `-Os`）を実装（M33 / x86 / 6502 / Z80 / 68000 全ターゲット対応）。
  - `sgcc` の非 M33 ターゲットでも `main(argc, argv)`・`malloc`・ファイル I/O（DOS `INT 21h` / CP/M BDOS）に対応。
  - `sgas` に `.include` / `.macro`・オブジェクト出力（`-c`）を追加。
  - FreeBSD libc ベースの `iconv` を SGX SDK・`sgcc`・シェルコマンド（`iconv.sgx`）へ移植。
- **シェル・TUI・端末エミュレーションの改善**:
  - `sgsh` の VFP 環境向け自前 `sh_setjmp`/`sh_longjmp`（`s16`–`s31` 保存）、大きいパイプの一時ファイルスピル、`dir` エイリアス、ドライブ切替（`A:` / `S:`）、`cd -`、`df` 重複出力修正、コマンド補完改善。
  - `btop`（両コア負荷グラフ・端末サイズ追従）、`less`（端末サイズ追従・終了時 SGR 属性リセット）、`bat`（非ページャ出力・メモリリーク修正）、`cursesdemo`（シリアル端末属性・倍角描画改善）。
  - ファイラー（`Rev01.187`）: 起動後の初期画面（ファイラー / シェル）設定、遠隔 `LRCHECK`（ローレゾ自己検証）・`RSTOP` 改善、モード 8/9 描画と `S:` 書き込みの共存修正。
- **新規ドキュメント（Markdown + PDF）**:
  - `docs/sgcore_manual.md` / `.pdf`: `sgcore` リファレンスマニュアル。
  - `docs/sgnano_architecture_guide.md` / `.pdf`: `sgnano` システム詳細解説。
  - `docs/design/*.md`: RTOS・メモリ・映像・描画・サウンド・Ruby・シェル等の実装仕様書 9 本。
  - `docs/sgx_abi.md` / `.pdf` を ABI 5.51 へ更新、`docs/machine_api.md` に複数 PIO・`MCULink` を追記。

---

## 検証結果（2 台実機体制）

### ホスト試験
- **62 言語ロケール検証**: `python3 scripts/make_locale.py --strict` — **62/62 OK（396/396、欠落 0・未定義 0）**
- **ホスト全件テスト**: `scripts/test_all.sh` + 外部リポジトリ参照 4 本単独確認 + `test_btop_bat`（17/17 OK）+ `test_sh`（74 シーン 0 NG） — **実質 89/89 全件 PASS**

### ボード 1（本流 `sgnano`、RP2350B 16MB + PSRAM 8MB）
- **クリーンビルド**: `alpha4-2026.12-rc1+gd68f7094`（`text 5,040,956 B / bss 142,816 B / SRAM_FREE 167,168 B`、`sramfn OK`、音楽オーバーレイ `15,872 B / 0 not allowed`）
- **画面モード 0〜9**: `scripts/test_modes.py` — **ALL PASS**（`underrun=0, recover=0, min_ready=16`）
- **基本動作・遠隔コマンド**: `scripts/test_device.py` — 14 PASS（6 FAIL は `A:/testapp/` へ移行済みの旧 `S:/testapp/` パス参照のみ）
- **POSIX IPC × マルチインスタンス複合試験**: `scripts/test_sgnano_ipc_torture.py` — **7/10 PASS**（T1 7 並列 1300/1300、T2a/T2b 5 段異常終了 + `EPERM`、T3 unlink 世代分離、T5 32 スロット枯渇と再利用 `LEFT=0`、T8a/T8b `SYSFSCK bad=0`。T4 6 本目・T7 4 本目は FB 2.4 MB 常駐時の PSRAM 上限で安全拒否）

### ボード 2（ヘッドレス `sgcore`、RP2350B 16MB、PSRAM CS GP47）
- **クリーンビルド**: `sgcore-rp2350a.uf2` / `sgcore-rp2350b.uf2`（各 `4,379,648 B`、`text 2.19 MB < 2.5 MB`）
- **`sgcore` リリース総合試験**: `scripts/test_sgcore_release.py` — **23/25 PASS** + `Startup.cfg` キオスク自動起動（再起動後 `KIOSK_OK:kiosk,rc1`）PASS、3 言語 SMP 並列 PASS、書庫 6 形式 PASS、USB MSC 3 並列 R/W（`A:`/`B:`/`C:`）PASS、PIO0〜2（`mask=7`）＆ MCULINK ループバック PASS、`fsck 0 problems`
- **POSIX IPC × マルチインスタンス複合試験（PSRAM 有効）**: `scripts/test_sgcore_ipc_torture.py` — **9/11 PASS**（T1 7 並列 1300/1300、T2a/T2b、T3、T5、T7 256 KB SHM 4 並列 SMP 整合、T8 `dSRAM=0 KB / dPSRAM=3 KB` リークなし・`fsck 0 problems`）
- **SRAM 単体モード試験（`psram none`）**: 空き 278 KB / 最大連続 278 KB（284,928 B）、MicroPython・SG BASIC・外部 SGX（`grep.sgx`）動作 OK、`psram none` ⇔ `psram gp47` 双方向切替＋再起動 OK、`fsck 0 problems`

---

## 配布物

| ファイル | 中身 |
|---|---|
| `sgnano-alpha4-2026.12-rc1-firmware.uf2` | 本流 `sgnano` ファームウェア本体（S: とフォント ROM はそのまま残ります） |
| `sgcore-alpha4-2026.12-rc1-rp2350a.uf2` | ヘッドレス構成 `sgcore`（RP2350A 向け、PSRAM CS は `sgcore.cfg` で指定） |
| `sgcore-alpha4-2026.12-rc1-rp2350b.uf2` | ヘッドレス構成 `sgcore`（RP2350B 向け、PSRAM CS は `sgcore.cfg` で指定） |
| `sgnano-alpha4-2026.12-rc1-bin.zip` | 外部コマンド・開発ツール（`bin/`: `sgcc.sgx`・`sgas.sgx`・`make.sgx`・`iconv.sgx`・`bat.sgx`・`btop.sgx`・`cursesdemo.sgx`） |
| `sgnano-alpha4-2026.12-rc1-docs.zip` | 文書一式（`sgcore_manual.pdf`・`sgnano_architecture_guide.pdf`・`sgx_abi.pdf` 5.51・各種ガイド・設計仕様・マニュアルページ・`LICENSE`/`LICENSES/`） |
| `sgnano-alpha4-2026.12-rc1-sdk.zip` | SGX SDK 一式（ABI 5.51、`sgcurses`・`iconv` を含む） |
| `SHA256SUMS` / `manifest.json` | 配布物の SHA-256 ハッシュとメタデータ |

---

## 既知の制約

詳細は `docs/release/KNOWN_LIMITATIONS.md` を参照してください。主な項目:
- **`sgcore` SRAM 単体モードの mruby**: `.rb` ソースのオンボードコンパイルはヒープ上限を超えるため、PSRAM なし環境では事前コンパイル済み `.mrb` バイトコードのみ対応します（`.rb` 実行には PSRAM を有効にしてください）。
- **`sgcore` の PSRAM 設定**: 初回起動時は安全のため `psram = none` で起動します。PSRAM 搭載基板では `psram gp0`（WeAct 等）または `psram gp47`（Waveshare 等）を実行して `reboot` してください。
- **本流 `sgnano` での高負荷 IPC 並列**: フレームバッファ（2.4 MB）常駐時は外部 SGX の同時起動数・大容量 SHM 確保が PSRAM 残量で制限されます（安全にエラーを返して停止し、本体はクラッシュしません）。
