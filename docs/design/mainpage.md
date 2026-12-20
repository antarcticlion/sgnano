@mainpage sgnano ファームウェア 詳細設計

この文書は sgnano のファームウェア（`src/`）と、外部実行ファイル（SGX）を作るための SDK の公開 API
（`sdk/sgx/include/`）のソースコードから Doxygen で作った詳細設計です。関数・構造体・ファイルごとの説明と、
呼び出しの関係の図（呼ぶ側・呼ばれる側）を含みます。説明はソースのコメント（日本語）から取っています。

対象の版は α3（Alpha-3 Release Technology Preview 2026.12）です。

@section design_overview 全体の作り

sgnano は WeAct Studio RP2350B Core Board（Cortex-M33 x 2、302.4MHz）の上で、アナログ RGB の映像出力・
PT8211 の音源・USB ホスト（キーボード・マウス・パッド・ストレージ・LAN など）を持つビデオコンソールです。
開発環境は pico-sdk 2.2.0（`rp2350-arm-s`）、C と PIO、CMake + Ninja です。

- **core0 はベアメタル**: 映像のライン割り込み・描画のループ・PSRAM のフレームバッファからの取得・音の DMA。
- **core1 は自作の RTOS「M33BEATOS」**（`src/rtos/`）: アプリの監督・ファイラー・USB・LAN・言語の実行系
  （mruby・MicroPython・SG BASIC）・外部実行ファイル（SGX）・シェルなどをタスクとして走らせます。
  優先度は数が小さいほど高く、描画の手伝い（0）から始まり、アプリ（16）・音楽（17）・言語や SGX（20〜）と続きます。
- **アプリ時間**: 表示資源（テキスト面・ローレゾ面・パレットなど）を書き換えてよいのは、1 フレームの描画が終わってから
  次のフレームの開始を出すまでの短い窓（31kHz で約 1.5ms）だけです。`video_wait_render_done()` → アプリ時間 →
  `video_start_frame()` の順に回ります。
- **メモリ**: SRAM（512KB）の空きと PSRAM（8MB）は、それぞれ 1 つのアリーナ（`src/mem/vmem.c`）から配ります。
  割り込みと描画の熱い経路のコードは SRAM に置き（`__not_in_flash_func`）、フラッシュ上のコードや定数を呼ばない・読まない
  決まりがあります。

@section design_modules フォルダと役目

| フォルダ | 役目 |
|---|---|
| `src/main.c` | 起動の順序と、アプリのループの段取り（`loop_once` が 1 周） |
| `src/app/` | 起動バナー・時刻（NTP と S: への保存）・止まった場所の記録・ウォッチドッグまわり |
| `src/board/` | 基板の見分け（F / C ボード）とピンの割り当て |
| `src/core0/` | core1 のプログラムが core0 に起こすサブタスク（描画の空きで走る） |
| `src/rtos/` | M33BEATOS: タスク・ミューテックス・セマフォ・待ち行列・シグナル・QMI の関所・プロファイル |
| `src/mem/` | SRAM / PSRAM のアリーナと、アプリの作業領域 |
| `src/psram/` | PSRAM（QMI M1、QPI）の初期化 |
| `src/video/` | VGA のタイミングと PIO・DMA、2 コアの描画、テキスト面、ローレゾ面（BG とオブジェクト、Mode 7 風のアフィン面）、ビットマップ、マウスカーソル、ラスタの表 |
| `src/gfx/` | フレームバッファへのプリミティブ描画（線・曲線・塗り・パス・画像・文字、TrueType / OpenType） |
| `src/image/` | PNG の解読と表示 |
| `src/audio/` | PT8211 の音源・発音マネージャ・シーケンサー（SMF / SGT）・音楽の口（MP3・OGG・WAV・VGM）・ADC の取り込み |
| `src/sgnano-audio/` | MP3 / OGG / WAV の読み手（本体に取り込んだサブプロジェクト） |
| `src/mod/` | 常駐コードの動的ロード（使うときだけ SRAM へ）と、音のドライバーのモジュール |
| `src/midi/` | MIDI（DIN の UART と USB MIDI ホスト） |
| `src/dsp/` | FFT などの信号処理（熱い部分はアセンブラ） |
| `src/input/` | USB ホスト（TinyUSB の上）: キーボード・マウス・パッド・タブレット・大容量記憶・FDD・光学ドライブ・ハブの見張り、UART のコンソールと遠隔コマンド |
| `src/storage/` | システムのドライブ S:（内蔵フラッシュの FAT12） |
| `src/fs/` | exFAT・NTFS の読み書き |
| `src/net/` | USB の LAN アダプタ（CDC-ECM・ASIX）と lwIP、TCP / TLS |
| `src/gpio/` | ユーザーに開ける GPIO と PIO2 |
| `src/backpack/` | バックパック（デバッグプローブ）の I2C の周辺 |
| `src/archive/` | 圧縮と書庫（gzip・bzip2・xz・7z・zip・tar） |
| `src/filer/` | ファイラー（アプリ本体）: 一覧・ビュアー・エディタ・IME・コピーと移動・ZMODEM・設定・言語 |
| `src/sgnanoime/` | かな漢字変換などの IME（本体に取り込んだサブプロジェクト） |
| `src/shell/` | シェル sgsh（csh のサブセット）と端末（VT220 の上位互換） |
| `src/ruby/` | mruby の実行系と `Machine`・`File` などのクラス |
| `src/python/` | MicroPython の実行系と `machine` などのモジュール |
| `src/basic/` | SG BASIC（本体に取り込んだ BASIC の処理系） |
| `src/sgx/` | 外部実行ファイル（SGX）の読み込み・タスク・関数の表（ABI） |
| `sdk/sgx/include/` | SGX を作る人向けの公開 API（`sgx_api.h` ほか） |

@section design_specs 分野ごとの仕様書

作りの考え方と決まりは、`docs/design/` の仕様書にまとめてあります（α4 の開発版が対象です）。

| 文書 | 中身 |
|---|---|
| `rtos.md` | M33BEATOS: 優先度・同期・シグナル・QMI の関所・core0 のサブタスク |
| `memory.md` | SRAM と PSRAM のアリーナ |
| `video.md` | 2 コアの描画・フレームの進め方・ローレゾ面・アフィン面 |
| `gfx.md` | 線・図形・パス・画像・文字 |
| `sound.md` | 音源・発音マネージャ・シーケンサー |
| `ruby.md`・`ruby_file.md`・`ruby_machine.md` | mruby の組み込み・ファイル操作・Machine クラス |
| `shell.md` | シェル sgsh と言語のコマンド |

@section design_rules 熱い経路の決まり

- 割り込みハンドラと描画の関数は `__not_in_flash_func` で SRAM に置きます。ビルドのたびに、これらがフラッシュ上の関数・定数を
  呼ばない・読まないことを確かめています。下の「SRAM配置」「割り込み文脈」「core1」の一覧は、この台帳です。
- 待ちにはすべて上限を付けます。割り込みを止めたまま待ちません。
- フレームバッファを表示している間に PSRAM へ書くのはアプリ時間だけです。

@section design_license ライセンス

ファームウェアのソースのライセンスは、リポジトリの `LICENSE` と `LICENSES/` を見てください。
本体に取り込んだ部品（`src/basic/`・`src/sgnano-audio/`・`src/sgnanoime/` など）の出所は、各フォルダの `UPSTREAM.md` にあります。
