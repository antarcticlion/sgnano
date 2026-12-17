# sgnano の開発ガイド

これは sgnano の**現在の状態・設計の決まり・用語**を、公開用に整理した文書です。
日付つきの経緯・実測・失敗した案は [`notes/`](notes/) にあります。仕様メモ（`SPEC_*.md`）は内部に置いています。
**開発中の積み残し番号（#NN）は公開しません。** 必要な現象は `notes/` と `KNOWN_LIMITATIONS.md` に文章で書きます。

> α3 からファームウェアのソース（MIT）も公開しています。この文書は、その構成と決まりの入口にもなります。
> ビルドの手順は [`BUILDING.md`](BUILDING.md) を見てください。

---

## 1. ハードウェア

- **CPU**: WeAct Studio RP2350B Core Board（Cortex-M33 x2、302.4MHz、1.30V）
- **SRAM**: 520KB
- **PSRAM**: 8MB（QSPI、CS = GP0、既定 151.2MHz。定格 133MHz 超）。**推奨品は ESP-PSRAM64H**（64Mbit = 8MB）。
- **フラッシュ**: 16MB
  - 前半 8MB: ファームウェア
  - `0x800000` から 4MB: システムのドライブ S:
  - `0xC00000` から 4MB: フォント ROM（EmbFont16）
- **映像**: R・G・B 各 5 ビットの R-2R ラダー DAC、HSYNC / VSYNC
- **音**: PT8211 x4（1 チップ = 1 声）
- **USB**: ホスト（フルスピード）。デバイス機能は無い
- **C ボード**: GP34〜41 が GPIO A0〜A7（**A6/A7 = GP40/41 は ADC としても使える**）、GP42/43 が DIN MIDI、GP46/47 が ADC L/R
- **時計**: ハードの RTC は無い。NTP で合わせる

## 2. 実行の形

### 2.1 2 つのコア

- **core0 = ベアメタル**。表示のライン割り込み、描画のループ、音の DMA を受け持つ。**アプリ時間の外の空きで Core 0 のサブタスクも走らせる**（`src/core0/c0task.c`、SGX ABI 5.19。Core 1 のプログラムが `task_create_core0` で起こす。描画を妨げない）。
- **core1 = M33BEATOS**（自作の RTOS）。アプリ・USB・LAN・言語・SGX・シェルなどのタスクが動く。
- 表示のための資源（パレット・ローレゾのレジスタ・テキスト面）を書き換えてよいのは
  **アプリ時間**（表示のブランキングの窓）だけ。31kHz で 1 フレームに約 1.47ms。
- PSRAM への書き込みも、FB を表示しているときはアプリ時間だけ。書き込み量の目安は 1 フレーム約 60KB。
- **モード 2 の FB は動的に取る**（ABI 5.18）。シェルへ入るときや `fb_release()` で PSRAM のアリーナへ返し、`fb_acquire()` で取り直す。
- **言語は同じものを何本でも同時に走らせられる**（mruby 4・MicroPython 4・SG BASIC 8 の枠）。sgsh は `start` / `detach` / `fg` / `bg` / `suspend` / `ends` のジョブ制御を持つ（2026-11-24）。

### 2.2 表示

- PIO0 の SM0 が HSYNC、SM1 が RGB を出す。ライン割り込みは core0。
- DMA がライン表を読み、PSRAM の FB から SRAM のリングへ写し、SM1 へ流す。
- 画面モードは 0〜7:
  - 0: 表示なし
  - 1: テキスト
  - 2 / 3 / 4: テキスト + RGB555 / + ローレゾ + CLUT8 / + CLUT4
  - 5: テキスト + ローレゾ
  - 6: ローレゾのみ
  - 7: テキスト（25 行）+ 320x200x8 のビットマップ
- タイミングは 31kHz / 24kHz / 15kHz の 12 通り。15kHz ではモード 1〜5・7 を開けない。
- テキスト面は 80x30（24kHz では 80x25）。属性は 32 ビット（色反転・ブリンク・線・ボールド・回転・倍角）。
- ローレゾ面は 320x240、BG 2 面 + オブジェクト 128 個。マップは 16 ビット（タイル 10・反転 2・パレット 4）。

### 2.3 音

- PT8211 を 4 声で使う。1 チップ = 1 声、PIO の 1 SM と DMA 1ch。
- 波形は 32 サンプルのステレオ。音程は PIO の分周、音量・音色は事前計算した表。
- 発音マネージャ（core0 の 2kHz の割り込み）とシーケンサー（core1 のタスク）。
- MP3 / OGG / WAV は音楽の口（1 つのステレオ出力）。**VGM / VGZ は全チップの出力を 1 つのステレオ出力（1 DAC / 1 I2S）に混ぜる**（2026-11-10）。`music_info.voices` は 1、`music_voice_chip(0)` に全チップのビットが入る。外部 `vgmplay.sgx` の `-local` だけはアプリ内で 4 ポートのまま。SMF / SGT のシーケンサーもある。
- 音源の 4 声のうち、音楽の口は 1 つのポート（PT8211 1 チップ）を使う。VGM のチップ数が増えても、出力はその 1 本に混ぜる。

### 2.4 ストレージと USB

- **S:** は内蔵フラッシュの 4MB を使う FAT12（4KB クラスタ）。設定と共通のファイルを置く。
- USB ホストは TinyUSB。キーボード・マウス・パッド・タブレット・USB メモリ・HDD・FDD・CD・LAN・MIDI。
- FAT12/16/32・exFAT・NTFS の読み書き、ISO9660 の読み出し。
- USB のエンドポイントは 15 本（ハード上限）。ハブは 4 台まで。

## 3. ソースの地図（ソース公開後）

| ディレクトリ | 役割 |
|---|---|
| `src/app/` | 起動バナー、クラッシュ記録、状態表示、キー |
| `src/video/` | VGA タイミング、2 コア描画、テキスト、ローレゾ、ビットマップ |
| `src/audio/` | PT8211、発音マネージャ、シーケンサー、ADC |
| `src/gpio/` | GPIO と PIO2 のユーザー向けの口 |
| `src/midi/` | DIN MIDI と USB MIDI ホスト |
| `src/filer/` | ファイラー、一覧、ビューア、エディタ、設定、言語、IME、ZMODEM |
| `src/fs/` | exFAT・NTFS の読み書き |
| `src/input/` | USB ホスト、FAT、ISO9660、UART、遠隔コマンド |
| `src/storage/` | システムのドライブ S: |
| `src/mem/` | SRAM / PSRAM のアリーナ、コンパクション |
| `src/rtos/` | M33BEATOS |
| `src/core0/` | Core 0 のサブタスク実行基盤（`c0task`、SGX ABI 5.19） |
| `src/board/` | 基板の判別（P / C）とピンの割り当て |
| `src/psram/` | PSRAM の初期化と読み書き |
| `src/sgnanoime/` | IME（かな漢字変換・予測・韓国語。本体に取り込み） |
| `src/sgnano-audio/` | MP3 / OGG の復号（本体に取り込み） |
| `src/gfx/` | FB のプリミティブ描画（線・パス・画像・文字、SGX ABI 5.3） |
| `src/archive/` | 圧縮と書庫（gzip / bzip2 / xz / 7z / zip / tar、SGX ABI 5.12） |
| `src/ruby/` | mruby の組み込み、ファイル API、Machine、端末 |
| `src/python/` | MicroPython のポート、Machine、socket、FFT |
| `src/basic/` | SG BASIC |
| `src/shell/` | sgsh（csh のサブセット） |
| `src/sgx/` | SGX（外部実行ファイル）の読み込みと API |
| `src/net/` | lwIP・CDC-ECM・TCP/TLS・NTP |
| `src/image/` | PNG の解読と表示 |
| `src/dsp/` | FFT（アセンブラを含む） |

## 4. 決まりごと

- **熱い経路を SRAM に置く。** ライン割り込み・描画・USB の完了の受け口は `__not_in_flash_func`。
  フラッシュ上の関数・定数を呼ばない・読まない。ビルドのたびに `check_sram_funcs.py` が確かめる。
- **PSRAM を USB の受け場にしない。** 呼び手の置き場が PSRAM なら、SRAM の受け場で区切って写す。
- **待ちには必ず上限を付ける。** 表示経路の FIFO 待ちなどで止まったことがある。
- **共有の受け口（usbfat・isofs）は、最初に塞がりを確かめてから受け取ったものを書く。**
- **割り込みの中で長い仕事をしない。** core1 の手伝いが描けなくなり、underrun が出る。
- **PSRAM のスタック・作業場はキャッシュの窓（`0x11...`）を使う。** 取ったら行を捨て、返すときに書き戻す。
- **`printf` の固定の文字列は ASCII のみ。** コメントは日本語でよい。
- **用語**: 割り込みは「発報」、処理の中断は「停止」「計画停止」。「kill」は使わない。

## 5. ビルドと試験（ソース公開後）

```sh
scripts/build.sh                 # build/sgnano.elf / sgnano.uf2
scripts/test_all.sh              # ホスト試験
scripts/flash_swd.sh             # SWD で書き込み
scripts/flash_chunks.sh          # 一括消去が止まるとき
scripts/console.sh               # UART のログとキー
python3 scripts/test_launch.py   # 実機の起動試験
```

- pico-sdk 2.2.0、arm-none-eabi-gcc 10.3.1、CMake + Ninja。
- mruby は `tools/mruby/build.sh` で取得・ビルドする（15〜20 分）。
- 実機の書き込みは BOOTSEL の UF2 か SWD。SWD のときは両コアの C_DEBUGEN を下ろす。
- ホスト試験は `scripts/test_all.sh`（CPU エミュレーション・コンパイラ・シェル・言語・音・グラフィックスを含む全項目）。実機の起動試験は `scripts/test_launch.py`（結果と既知の制限は `KNOWN_LIMITATIONS.md`）。

## 6. 用語

| 言葉 | 意味 |
|---|---|
| アプリ時間 | 表示のブランキングのあいだ、アプリが表示の資源を書き換えてよい窓。31kHz で約 1.47ms |
| 受け場 | DMA や USB の転送の受け取りに使う一時の置き場 |
| 発報 | 割り込みが起きること |
| 停止 | 処理を止めること（計画停止を含む） |
| ローレゾ面 | 320x240 の BG 2 面 + オブジェクト 128 個の面 |
| S: | 内蔵フラッシュの 4MB を使うシステムのドライブ |
| SGX | C で組む外部実行ファイル（`.sgx`）。ファームの ABI から機能を使う |
| M33BEATOS | core1 で動く自作の RTOS |
| Zack | 4 声のウェーブテーブル音源 |

## 7. 公開しないもの

- 開発中の積み残し番号（#NN）と、内部の申し送り・TODO。
- 個人の環境の絶対パス・機器のシリアル・個人情報。
- ファームウェアのソースは α3 から公開しています（MIT）。内部の計画・仕様メモ・申し送りは公開しません。

日付つきの詳しい記録は [`notes/`](notes/) を見てください。
