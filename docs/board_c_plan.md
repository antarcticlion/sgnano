> **【訂正 2026-12-01】** P ボードは解体し、以後は **F ボード**（C ボードから音の出力・音の ADC・MIDI・DDC・VGA 5V を省いたもの）として扱う。現在のピンの予定は [`board_pinmap.md`](board_pinmap.md) を見ること。この文書の P ボードの記述は当時の記録として残す。

# C ボード対応の調査と改修プラン（2026-11-10）

> **実装状況（2026-11-11）**: 第 1 段（基板判別＋衝突回避）と第 2 段（GPIO A0〜A7・MIDI・PIO2）を実装した。
> `src/board/board.c` の `board_detect()` を `boot()` の先頭（PSRAM・VGA・音声・DDC より前）で呼び、P/C を判定する。
> `ddc.c`・`audio.c`・`adcin.c` は C ボードで P 用のピンを触らない。`BOARD` 遠隔コマンドと
> `-DSGNANO_BOARD_FORCE=AUTO|P|C` を追加。P ボード実機で `BOARD` が **P** を返し、VGM（44100Hz・
> 1 voice・underrun 1）とモード 7 からの復帰が従来どおり動くことを確認した（2026-11-10）。
> **GPIO / MIDI / PIO2 / ADC / 温度センサ** は `src/gpio/userio.c`・`src/midi/`・`src/audio/adcin.c` に実装し、
> ABI **5.2**（4.13 = MIDI、5.0 = GPIO/PIO2、5.1 = ADC、5.2 = 温度センサ）と 3 言語（mruby / MicroPython / SG BASIC）の
> `Machine` クラスに公開した。実機の `gpiotest.sgx 34` は **13/13 PASS**、`api.rb` / `api.py` / `api.bas` の
> PIO2 自己テストも一致した（2026-11-11）。
>
> **ボイス数**: C ボードは **4 声で固定**。`audio_init()` が C ボードでは 5/6 声の要求を 4 に丸める
> （2026-11-11 ユーザー決定）。`SGNANO_AUDIO_VOICES` の設定ミスでも GP34〜38（GPIO A0〜A5）を駆動しない。
>
> **ABI 番号の読み替え**: 本文の「ABI 4.9」は初稿時点の番号。**この実装状況の節は 2026-11-11 時点のもの（当時の ABI は 5.2。いまは 5.19）**。
> 4.9 の GPIO/MIDI は **4.13**、PIO2 は **5.0**、ADC は **5.1**、温度センサは **5.2** で実装済み。4.x のプログラムは
> 5.x のファームでも読める（`SGX_ABI_COMPAT_MAJOR = 4`）。PIO2 は 4 声のとき P ボードでも使える
> （5 声以上では音源が使う）。5.2 より後の追加は `docs/sgx_abi.md` の履歴を見る。

## 1. 結論

C ボードは P ボードと **VGA・PSRAM・コンソール UART・音声 4 ボイス** のピン配置がほぼ同じで、
そのまま流用できる。ただし次の 5 点が衝突する。

1. **GP30 / GP31**: P ボードは DDC（I2C1 SDA/SCL）、C ボードは基板判別用の KEY（直結）。
2. **GP32 / GP33**: P ボードは DDC 5V_EN / 音声ボイス 4 の DIN、C ボードは RESERVED。
3. **GP34〜GP41**: P ボードは音声ボイス 4/5（GP33〜38）と ADC（GP40/41）、C ボードは **GPIO A0〜A7**。
4. **ADC**: P ボードは GP40/41（ADC0/1）、C ボードは **GP46/47（ADC6/7）**。
5. **MIDI**: P ボードには無い。C ボードは **UART1 TX=GP42 / RX=GP43**。

C ボードの音声 DAC は **P ボードと同じ PT8211 を 4 つ**。ピン名は I2S1〜4 だが、
DAC は PT8211 なので **形式は P ボードと同じ LSJ のまま**にする（I2S へは変えない）。
C ボードのハードは RP2350B / 16MB フラッシュ / 8MB PSRAM / 5V 外部給電で、P ボードと同じ。
DDC は無い。

## 1.1 C ボードのハード構成（確認済み）

- RP2350B、16MB フラッシュ、8MB PSRAM、5V 外部給電（P ボードと同じ）
- S: は P ボードと同じ扱い（0x10800000 から 4MB の FAT12、0x10C00000 からフォント ROM）
- 音声: PT8211 x4（P ボードと同じ DAC、LSJ）
- GPIO A0〜A7（GP34〜41）: 外部プルアップ/プルダウンなしの生ピン。
  A6/A7 は ADC0/1 も可。PIO2 で I2C/SPI/UART を実装する想定。
- MIDI IN: TLP2361 フォトカプラ、3.3V 駆動。MIDI OUT は UART1 TX。
- DDC なし。

## 2. ピン対応表

| 機能 | P ボード | C ボード | 対応 |
|---|---|---|---|
| PSRAM CS | GP0 | GP0 | そのまま |
| VGA RGB / HSYNC / VSYNC | GP1〜17 | GP1〜17 | そのまま |
| 音声 voice0〜3 (DIN/BCK/WS) | GP18〜29 | I2S1〜4 DO/BCK/LRCK GP18〜29 | PT8211 x4、LSJ のまま |
| 音声 voice4/5 | GP33〜38 | なし（GP34〜41 は GPIO） | C では初期化しない |
| DDC SDA/SCL/5V_EN | GP30/31/32 | なし（GP30/31 は KEY、GP32 は RESERVED） | C では DDC を触らない |
| ADC L/R | GP40/41 (ADC0/1) | GP46/47 (ADC6/7) | ボード別ピン |
| コンソール UART0 TX/RX | GP44/45 | GP44/45 | そのまま |
| MIDI UART1 TX/RX | なし | GP42/43（TLP2361、3.3V） | C のみ新規 |
| GPIO A0〜A7 | なし（音声/ADC） | GP34〜41 | C のみ新規。A6/A7 は ADC0/1 も可 |
| RESERVED | — | GP32/33 | C では入力のまま |

## 3. 基板判別

### アルゴリズム

`boot()` の早い段階（PSRAM・VGA・音声・DDC を触る前）に実行する。

1. GP30 を入力（プルダウン）、GP31 を出力にする。
2. GP31 = 0 → GP30 を読む。GP31 = 1 → GP30 を読む。
3. GP30 と GP31 を入れ替え、同じことを行う。
4. 4 回とも「出力した値が入力で読める」なら **C ボード**。1 つでも違えば **P ボード**。

P ボードでは GP30/31 は DDC の SDA/SCL で直結されていないため、少なくとも一方の向きで
値が一致しない（プルアップで High に引かれる、またはバスが Low に保持される）。
誤判定を避けるため、各読み出しの前に 10µs 待ち、入力側はプルダウンにする。

### 実行場所

- `boot()` の `printf("[boot] start...")` の後、`psram_init()` の前。
- この時点では GP30/31 はまだ DDC にも音声にも使われていない。
- 判定後:
  - C: GP30/31 を入力（プルダウン）、GP32/33 を入力（プルなし）。
  - P: GP30/31 を入力（プルなし）に戻す。GP32 は後で `ddc_park_pins()` が High にする。
- `[boot] board C/P` と 4 回の読み出し結果をログに出す。
- 診断用に `BOARD` リモートコマンド（`@SG OK BOARD C` / `P`）を追加する。
- 診断用に `-DSGNANO_BOARD_FORCE=P/C` を用意し、自動判定を上書きできるようにする。

### 新しいファイル

- `src/board/board.c` / `src/board/board.h`
  - `board_type_t board_type`（`BOARD_P` / `BOARD_C`）
  - `bool board_is_c(void)`, `const char *board_name(void)`
  - `void board_detect(void)`
  - `unsigned board_adc_left_pin(void)`, `unsigned board_adc_right_pin(void)`
  - `int board_audio_format(void)`（P/C とも `PT8211_FORMAT_LSJ`）
  - GPIO A0〜A7 の初期化（C のみ）

## 4. ファイル別の変更

### `src/main.c`

- `boot()` の先頭で `board_detect()` を呼ぶ。
- `ddc_park_pins()` は **P ボードのときだけ**呼ぶ。
  ```c
  if (!board_is_c())
      ddc_park_pins();
  ```
- バナーに Board 行（P/C）を追加する場合は `app/banner.c` も変更。

### `src/video/ddc.c`

- `ddc_init()` / `ddc_wiring_test()` は C ボードでは何もせず false を返す。
- `ddc_park_pins()` は C ボードでは何もしない（GP30/31/32 を触らない）。
- P ボードの動作は変えない。

### `src/audio/audio.c`

- `audio_init()` の「使わない PT8211 のピンを Low に固定する」ループを
  **P ボードのときだけ**実行する。C ボードで GP33〜38 を駆動すると GPIO A0〜A5 と衝突する。
- **形式は P ボードと同じ LSJ のまま**。C ボードも PT8211 x4 で、ピン名が I2S1〜4 でも
  DAC は PT8211。`PT8211_FORMAT_DEFAULT` は変更しない。
- C ボードは 4 ボイス固定。`audio_init()` が 5/6 声の要求を 4 に丸め、GP34〜38 を絶対に駆動しない
  （2026-11-11 実装）。`SGNANO_AUDIO_VOICES=4` は現状のままでよい。
- 実機で C ボードの音が歪む場合は、まず配線（DIN/BCK/WS の順）と GND を確認する。
  `audiotest` の `i` キーで LSJ/I2S を切り替えられるが、既定は LSJ のまま。

### `src/audio/adcin.c`

- `PIN_L` / `PIN_R` を `board_adc_left_pin()` / `board_adc_right_pin()` に置き換える。
  - P: 40/41（ADC0/1）
  - C: 46/47（ADC6/7）
- `ADC_BASE_PIN` からのチャンネル番号はそのまま計算できる（C は 6/7）。
- C ボードでは GP40/41 を ADC として初期化しない（GPIO A6/A7 と衝突）。

### `src/board/gpio.c`（新規）

- C ボードの GP34〜41 を GPIO A0〜A7 として初期化する。
- **外部プルアップ/プルダウンは無い**。既定は入力・**内部プルなし**（生のピン）。
  必要なときだけ `board_gpio_set_pull()` で内部プルを付ける。
- A0〜A5（GP34〜39）: デジタル入出力。**PIO2** に割り当てて I2C/SPI/UART を
  ソフトウェアで実装できる。
- A6/A7（GP40/41）: デジタル入出力。**ADC0/1** としても使える。ADC は **ABI 5.1 で公開済み**
  （`adc_read(40/41)`、`adc_start(40, 41)`）。専用の ADC L/R は GP46/47 = ADC6/7 で、こちらが既定。
- API（準備段階の案）:
  ```c
  unsigned board_gpio_count(void);              // C: 8, P: 0
  int board_gpio_set_dir(unsigned i, bool out);
  int board_gpio_put(unsigned i, bool value);
  int board_gpio_get(unsigned i);               // -1 = 無効
  int board_gpio_set_pull(unsigned i, int pull); // -1 down / 0 none / +1 up
  int board_gpio_set_function(unsigned i, int fn); // SIO / PIO2（将来）
  int board_gpio_adc_read(unsigned i);          // A6/A7 のみ 0..4095、他は -1（保留）
  ```
- P ボードではすべて `-1` / 0 を返し、ピンを触らない。
- **PIO2 のプログラム読み込みとピン割り当ては ABI 5.0 で実装した**（2026-11-11）。
  A0〜A7 を PIO2 の `out`/`in`/`sideset` に使える API（`pio2_sm_pins` など）と、
  PIO2 の SM/命令メモリの貸し出し（`pio2_sm_claim` / `pio2_sm_unclaim`、終了時の自動返却）を公開した。
  I2C/SPI/UART はハード peripherals ではなく、PIO2 で実装できる。

### PIO の割り当て（C ボード）

- **PIO0 = VIDEO**（VGA）
- **PIO1 = AUDIO**（PT8211 x4）
- **PIO2 = GPIO / アプリ用**（C ボード。P ボードも 4 声のときだけ）
- PIO2 は **ファーム C API / SGX ABI / Ruby / Python / BASIC** に公開する（ABI 5.0、2026-11-11 に実装）。
  P ボードでも **4 声のときは使える**（5 声以上では音源 voice4/5 が PIO2 を使うので `pio2_available()` が 0）。
- 公開する API は、SM の確保・解放、命令メモリへのプログラムのロード、ピンの割り当て、
  TX/RX FIFO の読み書きを想定する。PIO2 の SM0〜3 と命令メモリ 32 語をアプリに貸す。
  競合を避けるため、確保と解放を明示する。
- ABI 4.9 は基板種別・GPIO・MIDI まで。**PIO2 は ABI 5.0** で実装した（2026-11-11）。

### `src/midi/midi.c`（新規）

- C ボードのみ UART1 GP42(TX)/GP43(RX)、31250 baud、8N1。
- **MIDI IN は TLP2361 フォトカプラ、3.3V 駆動、非反転**。5V 側の回路は無い。
  RX はそのまま（反転しない）。実機のループバックで最終確認する。
- MIDI OUT は UART1 TX（GP42）から 3.3V の MIDI OUT 回路へ。抵抗・コネクタの定数は
  ハード側の設計に合わせる。
- RX は IRQ で 256 バイト程度のリングへ。TX は小さなリング + IRQ か、まずは blocking。
- API:
  ```c
  bool midi_available(void);                    // C のみ true
  unsigned midi_read(uint8_t *buf, unsigned max);
  unsigned midi_write(const uint8_t *buf, unsigned len);
  unsigned midi_available_bytes(void);
  ```
- P ボードでは `midi_available()` が false、読み書きは 0。
- コンソールは UART0 GP44/45 のまま。`SGNANO_CONSOLE` を UART1 42/43 にするビルドは
  C ボードの MIDI と衝突するので、CMake で警告を出す。

### `src/sgx/sgx.c` / `sdk/sgx/include/sgx_api.h`

**実装（2026-11-11、ABI 5.0）**: 初稿の「ABI 4.9」案は使わず、実際は次の形で表の末尾に足した
（`sdk/sgx/include/sgx_api.h` の §5.25〜5.26）。

- **MIDI（ABI 4.13）**: `midi_available` / `midi_read` / `midi_write` / `midi_available_bytes` /
  `midi_usb_available` / `midi_set_route` / `midi_input_route` / `midi_output_route`。
  DIN は UART1 GP42/43、USB MIDI はホスト。P ボードでは `midi_available() = 0`。
- **GPIO（ABI 5.0）**: `gpio_init` / `gpio_set_dir` / `gpio_set_pull` / `gpio_set_function` /
  `gpio_put` / `gpio_get`。ピンは 0〜47、`gpio_get` は bool。基板種別は ABI ではなく
  `BOARD` 遠隔コマンドで返す（`board_type` は入れなかった）。
- **PIO2（ABI 5.0）**: `pio2_load` / `pio2_insn` / `pio2_load_staged` / `pio2_gpio_init` /
  `pio2_sm_claim` / `pio2_sm_unclaim` / `pio2_sm_config` / `pio2_sm_pins` / `pio2_sm_shift` /
  `pio2_sm_clkdiv` / `pio2_sm_enable` / `pio2_sm_restart` / `pio2_sm_clear_fifos` /
  `pio2_sm_exec` / `pio2_sm_put` / `pio2_sm_get` / `pio2_sm_tx_level` / `pio2_sm_rx_level` /
  `pio2_sm_tx_full` / `pio2_sm_rx_empty` / `pio2_sm_set_pins` / `pio2_sm_set_pindirs` /
  `pio2_sm_drain_tx` / `pio2_irq_flags` / `pio2_irq_clear`。SM 0〜3、命令メモリ 32 語、
  ピン割り当て、FIFO、IRQ。1 プログラムが占有し、終了時にファームが片づける。

- アプリ側は `size` を見てから使う（4.13 以前のファームでは GPIO/PIO2 は無い）。
- **ADC（ABI 5.1）**: `adc_read` / `adc_start` / `adc_stop` / `adc_active` / `adc_stats` / `adc_pins` /
  `adc_can_read`。C は GP46/47（専用 L/R）と GP40/41（A6/A7）を選べる。P は GP40/41。

### スクリプト API（実装済み）

- Ruby / Python / BASIC に `GPIO` と `MIDI` の薄いラッパーを追加した（ABI 5.0、2026-11-11）。
  `Machine::GPIO` / `Machine::PIO2` / `Machine::MIDI`、`machine.GPIO` / `machine.PIO2` / `machine.MIDI`、
  BASIC `Machine.Gpio*` / `Machine.Pio2*` / `Machine.Midi*`。
- PIO2 はファーム C API / SGX ABI / Ruby / Python / BASIC のすべてに公開し、
  SM/命令メモリの確保・解放も実装した。

### CMake

- `src/board/board.c`, `src/board/gpio.c`, `src/midi/midi.c` を追加。
- `SGNANO_BOARD_FORCE`（AUTO/P/C）を追加。
- `SGNANO_CONSOLE=uart` かつ `SGNANO_UART_INST=1` のとき、C ボードの MIDI と
  衝突する旨を warning にする（ビルド自体は通す）。
- `SGNANO_AUDIO_VOICES=4` は現状のまま。

## 5. 実装順序

1. **基板判別とピン初期化**（`board.c`、`main.c`、`BOARD` コマンド）
   - P ボードで従来どおり起動すること。
   - C ボードで `board C` が出ること。
2. **衝突の回避**（`ddc.c`、`audio.c`、`adcin.c`）
   - C で GP30/31/32/33〜41 を DDC/音声/ADC が触らないこと。
   - P の DDC/音声/ADC が従来どおり動くこと。
3. **C の音声**（PT8211 x4、LSJ、4 ボイス）
   - `audiotest` / `MIXERTEST.SGX` で音を確認。
4. **GPIO A0〜A7**（`src/gpio/userio.c`、SGX ABI 5.0）
   - ループバック（A0→A1 など）で読み書き確認。`gpiotest.sgx 34` は 13/13 PASS（2026-11-11）。
5. **MIDI IN/OUT**（`src/midi/`、SGX ABI 4.13）
   - GP42→GP43 のループバック、31250 baud、外部 MIDI 機器。USB MIDI ホストも実装済み（機器待ち）。
6. **スクリプト API**（Ruby/Python/BASIC。`Machine::GPIO` / `PIO2` / `MIDI` を実装済み）
7. **ゲームでの通し確認**（SGS35、HDD、セーブ、キャンプ、音）

## 6. リスクと確認事項

- **C ボードの音声**: PT8211 x4 で確定。形式は P ボードと同じ **LSJ**。実機では
  DIN/BCK/WS の配線順と GND、4 ボイスのクロックを確認する。
- **GPIO A0〜A7**: 外部プルアップ/プルダウンなしの生ピン。既定は入力・内部プルなし。
  A0〜A7 は **PIO2** で I2C/SPI/UART を実装する想定。PIO0=VIDEO、PIO1=AUDIO、
  PIO2=GPIO で、4 声のときは P ボードでもアプリに貸せる。SM/命令メモリの貸し出しは
  ABI 5.0 で実装済み（2026-11-11）。A6/A7 の ADC は ABI 5.1 で公開済み（`adc_read` / `adc_start`）。
- **MIDI IN**: TLP2361、3.3V 駆動、**非反転**。UART1 RX はそのまま。
  MIDI OUT の抵抗・回路も確認する。
- **MIDI のピン機能**: RP2350 の GP42/43 は **UART_AUX（AF11）**。`GPIO_FUNC_UART`（AF2）では
  UART1 に繋がらない。`midi_init()` は `UART_FUNCSEL_NUM()` で設定する（2026-11-11 修正）。
  ループバック（GP42→GP43）は note on/off・CC・プログラムチェンジ・ピッチベンド・クロック・
  GM リセット（sysex）・48 バイト連送の **8/8 PASS**（2026-11-11）。
- **C ボードの DDC**: 無い前提。`ddc.c` は C では何もしない。
- **ADC L/R**: C ボードは GP46/47（ADC6/7）。**入力回路**: 5V フルスイングのオペアンプ出力を
  1/2 に分圧し、最大 2.5V・センター 1.25V。ADC の基準 3.3V に対して 2.5V = 約 3103/4095（75.7% FS）。
  再ハンダ後、GP46/47 の DAC→ADC ループバックで 1007.8Hz を確認
  （信号 3.8% FS、SNR 15.3dB、THD+N 20.8%。信号が小さくノイズ律速）。
  外部の音楽プレイヤーでも DC 1498（1.207V）、L/R RMS 42.7/42.8、ピーク 390/413 を確認（2026-11-11）。
- **温度センサ**: RP2350 内蔵（ADC チャンネル 8）。ABI 5.2 の `adc_temperature_mc` と
  3 言語の `Machine::ADC` で公開。ADC 連続取り込み中は読めない。
- **USER スイッチ / LED**: WeAct ボードの GP23/GP25 は sgnano では音声ピン（voice1 WS /
  voice2 BCK）と衝突する。**ドライバは作らない**（プルダウン抵抗も除去済み、2026-11-11 ユーザー決定）。
  診断ビルドの LED 点滅だけは音声と同時に使えない。
- **ハード RTC**: RP2350 にはバッテリバックアップ付きの RTC が無い。時刻は NTP + 起動からの経過
  （`src/app/rtc.c`）。`hardware_rtc` は使わない。
- **汎用 I2C / SPI / PWM / UART**: **保留**（2026-11-11 ユーザー決定）。A0〜A7 で必要になったら
  PIO2 にプログラムを載せる。ハード I2C1 は DDC 専用、UART0 はコンソール、UART1 は MIDI。
- **USB device**: **サポートしない**（2026-11-11 ユーザー決定）。USB はホスト専用（`CFG_TUH_*` のみ）。
- **GPIO 割り込み**: **保留**（2026-11-11 ユーザー決定）。いまはポーリングのみ。
- **P ボードの DDC**: ハンダ確認待ちのため**引き続き無効**（2026-11-11 ユーザー決定）。
- **PSRAM / S: / USB**: RP2350B / 16MB フラッシュ / 8MB PSRAM / 5V 外部給電で P と同じ。
  S: も P と同じ 0x10800000 から 4MB の FAT12、0x10C00000 からフォント ROM で確定。
- **PIO2 の競合**: PIO0（VGA）と PIO1（音声）はアプリに触らせない。PIO2 の SM0〜3 と
  命令メモリ 32 語を、ファーム C API・SGX ABI・スクリプトで取り合わないよう、
  確保・解放の API を必須にする。
- **基板判別の誤判定**: P ボードの DDC 線を一時的に駆動するため、判定は短時間で行い、
  終わったら入力に戻す。`SGNANO_BOARD_FORCE` で回避できるようにする。
- **UART1 の衝突**: コンソールを UART1 42/43 にするビルドは C ボードの MIDI と衝突する。
  既定の UART0 44/45 を維持する。
- **GPIO/PIO の安全**: A0〜A7 は生ピンなので、外部回路を接続したまま出力に切り替えると
  衝突するおそれがある。API では「入力→出力」の順序と、未使用時の入力既定を守る。

## 7. 音が出ない件との関係（参考）

闘神都市II の BGM が MIDI/CD-DA の場合、P ボードには MIDI OUT が無いため BGM は鳴らない。
C ボードの **UART1 MIDI OUT（GP42）** を xsystem35 の BGM 経路に接続できれば、
外部 MIDI 音源で BGM を鳴らせる可能性がある。まずゲームの BGM 形式（MIDI / CD-DA / PCM）を
確認し、MIDI なら C ボードの MIDI OUT を BGM の出力先にする案を検討する。
SE は PCM（voice 0）なので、別途ミキサーの確認が必要。

## 8. 次の判断

- **PIO2 の API 形**: SM の確保・解放、命令メモリ 32 語のロード、ピン関数の切り替え、
  TX/RX FIFO の読み書きを、ファーム C API / SGX ABI / Ruby/Python/BASIC の
  どこまで同じ形にするか。**ABI 5.0 で実装済み**（2026-11-11。`pio2_*`、`Machine::PIO2`）。
- **GPIO A6/A7 の ADC**: **ABI 5.1 で公開済み**（単発 `adc_read(40/41)`、連続 `adc_start(40,41)`）。
- まず **基板判別＋衝突回避**だけを実装して C ボードを起動できるようにし、
  音声・GPIO・MIDI・PIO2 を段階的に追加するのが安全。
- 2026-11-10: 第 1 段を実装した（`board/board.c`、`main.c`、`ddc.c`、`audio.c`、`adcin.c`、
  `BOARD` コマンド、`SGNANO_BOARD_FORCE`）。GPIO A0〜A7 と MIDI は ABI 4.13、PIO2 は ABI 5.0 で実装済み（2026-11-11）。
