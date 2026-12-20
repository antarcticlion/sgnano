# sgcore ユーザーマニュアル

**sgcore** は、RP2350A / RP2350B 向けパーソナルコンピュータ **sgnano** のヘッドレス（画面出力・音声出力・MIDI なし）構成ファームウェアです。

VGA や音源を省いた分、**Core 0 / Core 1 両方を SMP（対称型マルチプロセッシング）で M33BEATOS に開放**し、さらに **PIO0〜PIO2 の全 3 ユニット・GPIO GP2〜GP43** をユーザーアプリや 3 言語（mruby / MicroPython / SG BASIC）から自在に使える、シリアルコンソール駆動の小型組み込み UNIX ライク環境・制御ノードとして動作します。

---

## 1. 本流 sgnano と sgcore の違い

| 項目 | 本流 sgnano | ヘッドレス sgcore |
|---|---|---|
| 画面出力 / 音声出力 | VGA アナログ RGB + PT8211 4ch 音源 | なし（シリアル端末 VT220/ANSI 出力） |
| CPU 構成 | Core 0: 描画/音声ベアメタル、Core 1: M33BEATOS | **Core 0 / Core 1 フル SMP（M33BEATOS）** |
| 動作クロック | 252 MHz（VGA タイミング同期） | 既定 **150 MHz**（設定で変更可能） |
| ユーザー開放 PIO | PIO2 のみ（4 SM） | **PIO0 / PIO1 / PIO2 すべて（12 SM）** |
| ユーザー開放 GPIO | ボードごとの空きピン | **RP2350B: GP2〜GP43** / **RP2350A: GP2〜25, 28〜29**（PSRAM CS 除く） |
| 内蔵ドライブ `S:` | 4 MB 固定（0x00800000〜） | **可変ファーム枠（通常 2.5 MB / 言語無し 1 MB）＋残り全部を `S:`** |
| PSRAM なし動作 | PSRAM 8 MB 前提 | **PSRAM なし（SRAM 単体）でも動作可能** |
| 搭載言語・ABI | mruby / MicroPython / SG BASIC、SGX ABI 5.51 | 同一（3 言語 + SGX ABI 5.51 + MCULINK） |

---

## 2. 対応ハードウェアとビルド・書き込み

### 2.1 4 種類のバリエーション（UF2）

PSRAM の CS ピンによってファームウェアを分けず、チップパッケージ（RP2350A / RP2350B）と 3 言語の有無（通常版 / 言語無し軽量版）の **4 種類** に整理されています。PSRAM CS ピンは起動時に `S:/SystemSettings/sgcore.cfg`（またはシェル上の `psram` コマンド）で切り替えます。

| 識別名 | 対象チップ | 搭載言語 | ファーム枠 | コンソール UART | 出力ファイル名 |
|---|---|---|---:|---|---|
| `a` | RP2350A（QFN-60） | 3 言語あり | 2.5 MB | UART1（GP26 TX / GP27 RX） | `sgcore-rp2350a.uf2` |
| `b` | RP2350B（QFN-80：WeAct / Waveshare 等） | 3 言語あり | 2.5 MB | UART0（GP44 TX / GP45 RX） | `sgcore-rp2350b.uf2` |
| `a-nolang` | RP2350A / **RP2354（2 MB 内蔵フラッシュ）** | なし（SGX 専用） | **1.0 MB** | UART1（GP26 TX / GP27 RX） | `sgcore-nolang-rp2350a.uf2` |
| `b-nolang` | RP2350B | なし（SGX 専用） | **1.0 MB** | UART0（GP44 TX / GP45 RX） | `sgcore-nolang-rp2350b.uf2` |

### 2.2 ビルド手順

```bash
# 4 種類すべてをビルド（build_sgcore/*.uf2 へ出力）
scripts/build_sgcore.sh

# 個別にビルド（例: RP2350B 通常版、RP2350A 言語無し版）
scripts/build_sgcore.sh b a-nolang
```

ビルドした UF2 は BOOTSEL モードでドラッグ＆ドロップ書き込み、または SWD（`scripts/flash_swd.sh`）で書き込めます。

---

## 3. フラッシュとメモリの構成

### 3.1 フラッシュ配置

- **通常版（3 言語あり）**: `0x00000000` 〜 `0x00280000`（**2.5 MB**、実測約 2.19 MB）がファームウェア、残余すべてが内蔵システムドライブ **`S:`**（FAT12、4 KB クラスタ）。4 MB 基板では `S:` 約 1.5 MB、8 MB 基板では **5.5 MB**、16 MB 基板では **13.5 MB** を自動検出します。
- **言語無し版（`sgcore-nolang`）**: `0x00000000` 〜 `0x00100000`（**1.0 MB**、実測 **564 KB**）がファームウェア、残余すべてが `S:`。内蔵 2 MB フラッシュの **RP2354** でも `S:` 1.0 MB を確保でき、8 MB 基板では **7.0 MB** になります。

### 3.2 SRAM / PSRAM の使用量（実測値）

`sgcore` ではユーザープログラムや並列実行のために常駐メモリを小さく抑えています（RP2350B + 8 MB PSRAM での `mem -v` 実測）。

| メモリ領域 | 合計 | 起動直後空き | `df`（exFAT/NTFS マウント）後空き | 主な常駐内訳 |
|---|---:|---:|---:|---|
| **SRAM** | 360 KB (ヒープ) | **291 KB** | **285 KB** | `shell stack` 64 KB、`sysdisk` 4 KB（静的 `.data`/`.bss` とは別） |
| **PSRAM** | 8,192 KB | **7,678 KB** | **7,084 KB** | `shell` ヒープ **512 KB**、`fs cache` **512 KB** |

`bzip2` テーブル（3 KB）や複素数演算関数（約 7.6 KB）はフラッシュへ退避済みです。

---

## 4. シリアルコンソールと画面切替

- **シリアルコンソール**: **921600 baud, 8N1**, フロー制御なし。
  - `b` / `b-nolang`（RP2350B）: **UART0（GP44 TX / GP45 RX）**（本流 `sgnano` と同じピン配置）
  - `a` / `a-nolang`（RP2350A）: **UART1（GP26 TX / GP27 RX）**（Pico 2 配列では物理 31 / 32 番ピン）
- 推奨クライアントは **`sgnano_remote` v0.2.0 以降** の「シリアルコンソール」タブ（VT220 + EmbFont16 + 実機アトリビュート対応）。TeraTerm / minicom / picocom 等でも利用できます。

### シェル画面とデバッグログ画面の切り替え

| キー | 動作 |
|---|---|
| `Ctrl-[`（または `ESC` 単独） | **デバッグログ画面**（代替画面）へ切替。`Space` で一時停止、`c` でクリア、`q` / `Ctrl-C` で復帰 |
| `Ctrl-]`（`0x1D`） | デバッグログ画面から **シェル画面** へ戻る |
| `Ctrl-C`（`0x03`） | 実行中のフォアグラウンドアプリ・コマンドを停止（バックグラウンドジョブは残る） |
| `Ctrl-Z`（`0x1A`） | 実行中のフォアグラウンドジョブを一時停止（サスペンド） |

`less`・`btop`・`cursesdemo` 等の TUI アプリ起動時には、`sgcore` が端末へ DSR（`\x1b[6n`）を自動送信して最新のウィンドウサイズを取得し、画面全体に合わせて描画します。

---

## 5. シェル `sgsh` と主要コマンド

起動すると `S:/% ` プロンプトが表示されます。既定の `PATH` は **`S:/bin;S:/sbin;A:/bin`** です。

### 5.1 基本操作・補完・ドライブ切替

- **Tab 補完**: 組み込みコマンド・エイリアス・`PATH` 配下の `.sgx` コマンド名・ファイル／フォルダ名を補完（2 回押しで候補一覧）。
- **ドライブ切替**: `A:`、`B:`、`S:` のように `<ドライブ文字>:` だけを入力するとルートへ移動します（`cd -` で直前のフォルダへ復帰）。
- **エイリアス**: `dir`（`ls !*`）、`ruby`（`mruby !*`）、`python` / `python3`（`micropython !*`）、`basic`（`sgbasic !*`）。`alias` / `unalias` で追加・削除できます。
- **ジョブ制御**: 末尾に `&` を付けてバックグラウンド実行（例：`mruby worker.rb &`）。`jobs` / `fg` / `bg` / `kill` / `wait` で管理でき、Core 0 / Core 1 にまたがって並列動作します。

### 5.2 主な内蔵・外部コマンド（`S:/bin`, `S:/sbin`）

| 分類 | コマンド例 | 説明 |
|---|---|---|
| システム監視 | `mem` (`mem -v`), `ps`, `btop`, `df`, `uname`, `date`, `setdate` | メモリブロック詳細、SMP タスク一覧、両コア負荷グラフ付きモニタ、ドライブ容量、時刻設定 |
| ファイル操作 | `ls` (`dir`), `cd`, `pwd`, `cp`, `mv`, `rm`, `mkdir`, `rmdir`, `find`, `du`, `touch`, `defrag` | ファイル一覧・移動・検索・`S:` 最適化 |
| 閲覧・テキスト処理 | `cat`, `bat`, `less`, `more`, `head`, `tail`, `grep`, `sed`, `awk`, `diff`, `vdiff`, `sort`, `uniq`, `wc`, `cut`, `tr`, `od`, `dd` | ハイライト出力（`bat` は既定垂れ流し、`bat f \| less` でページ閲覧）、ページャ、フィルタ群 |
| 書庫操作 | `tar`, `zip`, `unzip`, `7z`, `gzip`, `gunzip`, `bzip2`, `bunzip2`, `xz`, `unxz` | tar / zip / 7z / gz / bz2 / xz の作成・一覧・展開 |
| 転送・診断 | `rz`, `sz`, `fsck`, `reboot`, `cursesdemo` | ZMODEM 送受信、`S:` ファイルシステム検査、再起動、TUI 属性デモ |

---

## 6. 3 言語環境と SMP 並列実行

`sgcore` には **mruby 4.0**・**MicroPython**・**SG BASIC** の 3 言語がすべて組み込まれており、シェルから直接実行できます。

```sh
# 1 行実行・対話・スクリプト実行
mruby -e 'p 1 + 2'
python -c 'import machine; print(machine.core_id())'
basic sample.bas

# SMP 並列実行（Core 0 / Core 1 へ自動分散）
python job1.py &
mruby job2.rb &
jobs
```

PSRAM 搭載時は PSRAM キャッシュ窓から大容量ヒープを確保し、PSRAM 非搭載ボード（または `psram = none` 指定時）では自動的に SRAM 単体モード（通常版: 空き **278 KB 連続**、言語無し版: 空き **297 KB 連続**、シェルヒープ 44 KB）へフォールバックします。
- **SRAM 単体モードでの 3 言語動作**: MicroPython・SG BASIC・外部 SGX に加え、`rbfile_mrb_prelude` の事前コンパイル（`mrbc -B`）および `rbfs` の段階バッファ縮小により、**mruby も事前コンパイル済み `.mrb` バイトコードおよび小〜中規模の `.rb` ソース実行＋`File.write`/`File.read` が RP2350A（PSRAM なし）で動作します**（大規模な `.rb` ソースや書庫圧縮には `.mrb` 事前コンパイルまたは PSRAM 構成を推奨します）。
- **外部開発ツール（`sgcc` / `sgas` / `make` / `iconv` / `comrun`）**: USB ドライブの `bin/` に `sgcc.sgx`・`sgas.sgx`・`make.sgx`・`iconv.sgx` を置くことで、`sgcore` 上でもネイティブ Cortex-M33 のセルフコンパイルや x86 / 6502 / Z80 / 68000 の 4 CPU クロスコンパイルが動作します。クロスバイナリ実行には `S:/bin/comrun.sgx <file>` を指定してください（`sgcore` には埋め込み `comrun` 像が含まれないため）。

---

## 7. ストレージ・時刻保存

- **内蔵 `S:` ドライブ**: FAT12（4 KB クラスタ）。`SystemSettings`・`SystemFiles`・`SystemLogs`・`bin`・`sbin` はシステム保護ディレクトリです。
- **USB ホスト MSC ストレージ**: USB ハブ経由で複数台の USB メモリ・USB-HDD を同時接続でき、**FAT12/16/32・exFAT・NTFS** の読み書きに対応しています。ドライブ文字は `A:` から順に自動割り当てされます（`S:` をスキップ）。2 並列・3 並列での同時読み書きも排他保護されています。
- **RTC 時刻の `S:` 永続化**: `setdate YYYY-MM-DD HH:MM:SS` で設定した時刻を `S:/SystemSettings/TIME*.DAT` へフラッシュ寿命に配慮した追記方式で定期保存し、再起動時に自動復元します。

---

## 8. ハードウェア I/O（GPIO・PIO0〜2・MCULINK）

SGX アプリ（ABI 5.51）および 3 言語すべてから、以下のハードウェアを直接制御できます。

- **GPIO**: RP2350B は **GP2〜GP43**、RP2350A は **GP2〜GP25・GP28〜GP29** を開放（GP0/1・コンソール UART ピン・PSRAM CS ピンおよび RP2350B の GP44〜47 は保護）。入出力方向・プルアップ/ダウン・機能選択・読み書きが可能。
- **PIO0 / PIO1 / PIO2（全 12 ステートマシン）**: `pio_available_mask()` で利用可能な PIO を確認し、`pio_select(0..2)` で選択、SM の確保・命令ロード・クロック分周・FIFO 送受信・IRQ 操作が可能。
- **MCULINK（ABI 5.51）**: RP2350 同士（例：本流 `sgnano` と `sgcore`）を PIO/SPI 経由で直結してフレーム通信する基板間リンク。`mculink_open` / `send` / `recv` / `poll` / `stats` が C / mruby / MicroPython / SG BASIC から共通 API で使えます（`loopback` モードでの単体テストにも対応）。

---

## 9. ファイル転送と設定ファイル

### ZMODEM と `sgnano_remote`
- PC 側から `sgnano_remote` の **ファイラー** タブで接続すると、ドラッグ＆ドロップや ZMODEM で `S:` や USB ドライブとファイルをやり取りできます。
- シェル上から直接 `rz`（受信）/ `sz <file>`（送信）を実行することも可能です。

### 設定ファイル `S:/SystemSettings/sgcore.cfg`
起動時の動作クロックや PSRAM CS ピン・分周比をテキストで指定できます（変更後 `reboot` で反映）。初回起動時の既定は `psram = none`（SRAM 単体で安全起動）です。お使いの基板に合わせて `psram = gp0`（WeAct 等）や `psram = gp47`（Waveshare 等）、`gp8`、`gp19` を指定してください（シェルから `psram gp47` としても書き換えられます）。

```ini
# 例: S:/SystemSettings/sgcore.cfg
clock = 150
voltage = 1.10
psram = gp47
psram_div = auto
```

PSRAM の試行設定が失敗して起動不能になった場合は、5 秒ウォッチドッグにより次回起動時に自動的に PSRAM 無効へフォールバックする安全機構を備えています。

### 自動起動（キオスク対応）`S:/SystemSettings/Startup.cfg`
本流 `sgnano` と同じ書式で、起動直後に指定の `.sgx` / `.rb` / `.py` / `.bas` / `.csh` を 1 回自動実行できます（ウォッチドッグ異常再起動後は無限ループ防止のため自動スキップ）。

```ini
# 例: S:/SystemSettings/Startup.cfg
path = S:/bin/myapp.sgx
args = -kiosk
enabled = 1
```
