# SGNANO ハードウェア制御ガイド（GPIO / PIO2 / ADC / MIDI）

対象: sgnano α3 ファームウェア（C ボード、SGX ABI 4.13 / 5.0〜5.2、mruby / MicroPython / SG BASIC） / 作成日: 2026-12-05

本書は、sgnano の C ボードでユーザーへ開放されている **GPIO（SIO）、PIO2、ADC・内蔵温度センサ、DIN / USB MIDI** のピン配置・制約・API と実践例をまとめたガイドです。なお、**F ボードおよびバックパック（I2C 拡張）は未提供のため TBD（予定）** としています。

---

## 1. ボード別のピン配置と開放範囲

### 1.1 C ボード（現行ハードウェア）

| ピン範囲 | 役割 | ユーザー操作 |
|---|---|---|
| `GP0` | PSRAM CS | **不可**（ファーム予約） |
| `GP1..15` | VGA RGB555（R/G/B 各 5 bit） | **不可**（ファーム予約） |
| `GP16 / GP17` | VGA HSYNC / VSYNC | **不可**（ファーム予約） |
| `GP18..29` | PT8211 音声 DAC（4 声: DIN / BCK / WS） | **不可**（ファーム予約） |
| `GP30 / GP31` | 基板判別 KEY（起動時判別後は入力プルダウン） | **不可**（ファーム予約） |
| `GP32 / GP33` | バックパック用 I2C0（予定・TBD） | **不可**（ファーム予約） |
| **`GP34..41`** | **ユーザー開放 GPIO（8 本: GPIO A0..A7）** | **可**（`GP40/41` は汎用 ADC0/1 兼用） |
| `GP42 / GP43` | DIN MIDI（UART1 TX / RX、31250 bps） | MIDI API 経由で利用可（直接 GPIO 操作は予約） |
| `GP44 / GP45` | UART0 TX / RX（コンソール・遠隔コマンド） | **不可**（ファーム予約） |
| `GP46 / GP47` | 専用音声 ADC（L / R、ADC6 / ADC7） | ADC API 経由で利用可（直接 GPIO 操作は予約） |

### 1.2 F ボードおよびバックパック I2C（TBD）

- **F ボード（TBD / 未提供）**: 音声 DAC・MIDI を省き、ユーザー GPIO を `GP18..43`（26 本）へ広く開放する派生基板として設計・ファーム判別（`board_detect()` / `-DSGNANO_BOARD_FORCE=F`）の土台のみ先行実装されています。実基板の提供時期・最終仕様は **TBD** です。
- **バックパック I2C（TBD / 未提供）**: デバッグプローブ拡張基板との通信用（C ボード: `i2c0` GP32/33、F ボード予定: `i2c1` GP46/47、100 kHz）としてファーム内部ドライバ（`src/backpack/`）の土台のみ用意されています。SGX / 3 言語への公開 API および実機仕様は **TBD** です。

---

## 2. GPIO（SIO）と PIO2（SGX ABI 5.0）

### 2.1 GPIO の保護規則と API

ファーム予約ピンに対する変更操作（初期化・方向・プル・出力）はすべて `-SGX_EINVAL` で拒否されます（`gpio_get` の読み取りのみ全ピン許可）。

```c
/* SGX ABI 5.0: GPIO (SIO) */
int  (*gpio_init)(unsigned pin);
int  (*gpio_set_dir)(unsigned pin, bool out);
int  (*gpio_set_pull)(unsigned pin, unsigned pull); /* NONE=0, UP=1, DOWN=2 */
int  (*gpio_set_function)(unsigned pin, unsigned fn); /* SIO=5, PIO2=8, NULL=0x1F */
int  (*gpio_put)(unsigned pin, bool val);
bool (*gpio_get)(unsigned pin);
```

### 2.2 PIO2（4 ステートマシン・32 語命令メモリ）

RP2350 の PIO2 ブロックを 1 プログラム占有で開放しています（PIO0/1 は VGA・音声で使用）。

- **利用制約**: ステートマシン `SM 0..3`、命令メモリ 32 語、ピン範囲は `PIO2_GPIO_BASE = 16` のため **GP16..47 のうちユーザー開放ピン**（C ボードでは `GP34..41`）。音源が 5 声以上稼働中の場合は `-SGX_EBUSY`。
- **所有権と自動回収**: 同時に 1 プログラムのみ占有可能です（他者が占有中は `-SGX_EBUSY`）。プログラム終了時に `userio_pio2_release()` が全 SM 停止・FIFO クリア・命令メモリ消去・使用ピンの入力復帰を自動実行します。

| 操作 | SGX ABI（`api->pio2_*`） | Ruby (`Machine::PIO2.`) / Python (`M.PIO2.`) | BASIC (`Machine.Pio2*`) |
|---|---|---|---|
| 可否確認 | `pio2_available()` | `available?` / `available()` | `Pio2Available` |
| プログラム投入 | `pio2_load(insns, n)` / `pio2_insn` + `load_staged` | `load(arr)` / `insn(w)` + `load_staged` | `Pio2Insn w` + `Pio2Load` |
| ピン・SM 確保 | `pio2_gpio_init(pin)`, `pio2_sm_claim(sm)` | `gpio_init(p)`, `sm_claim(sm)` | `Pio2GpioInit`, `Pio2SmClaim` |
| SM 設定・分周 | `pio2_sm_config`, `sm_pins`, `sm_shift`, `sm_clkdiv` | 同名メソッド | `Pio2SmConfig` 等 |
| 実行・FIFO | `pio2_sm_enable`, `sm_put`, `sm_get`, `sm_exec` | 同名メソッド（`put`/`get` は非ブロッキング） | `Pio2SmEnable`, `Pio2SmPut` 等 |
| 状態・IRQ | `pio2_sm_tx_level`, `rx_level`, `irq_flags`, `irq_clear` | 同名メソッド | `Pio2SmTxLevel`, `Pio2IrqFlags` 等 |

```ruby
# Ruby example: blink LED on GP34 (C board user GPIO A0)
Machine::GPIO.init(34)
Machine::GPIO.set_dir(34, true)
5.times do |i|
  Machine::GPIO.put(34, (i & 1) == 1)
  sleep_ms(200)
end
```

---

## 3. ADC と RP2350 内蔵温度センサ（SGX ABI 5.1 / 5.2）

### 3.1 C ボードの ADC ピンと 3 つのモード

C ボードで使用できる ADC ピンは **`GP40, GP41, GP46, GP47`**（4 本）です。

1. **単発読み取り（`adc_read`）**: 指定ピンの 12 bit 値（`0..4095`）を取得。連続／生取り込み中は `-SGX_EBUSY`。
2. **連続取り込み（`adc_start`）**: ペア `(40, 41)` または `(46, 47)`（`0, 0` 指定時は既定 `46, 47`）を 96 kHz ステレオで DMA ダブルバッファ取り込みし、DC 除去のうえ音声ボイス 0 へ流します。
3. **生ブロック取り込み（`adc_capture`、SGX ABI 専用）**: 96 kHz L/R 交互 12 bit 生データをメモリへ直接 DMA 収録（最大 10 秒 = `960,000` フレーム、停止要求で途中キャンセル可 `-SGX_ECANCELED`）。
4. **内蔵温度センサ（`adc_temperature_mc`、ABI 5.2）**: RP2350 の ADC ch 8 を読み、チップ温度を **ミリ℃（1/1000 ℃）整数**で返します（3 言語では ℃ の浮動小数点）。ADC 使用中は `-SGX_EBUSY`（Ruby `nil` / Python `None` / BASIC `-999`）。

| 機能 | SGX ABI（`api->adc_*`） | Ruby (`Machine::ADC.`) / Python (`M.ADC.`) | BASIC (`Machine.Adc*`) |
|---|---|---|---|
| 対応ピン取得 | `adc_pins(out, max)` | `pins` / `pins()` | `AdcPins` / `AdcPin(i)` |
| 単発 12 bit 読取 | `adc_read(pin)` | `read(pin)` | `AdcRead(pin)` |
| 連続取り込み | `adc_start(l, r)` / `adc_stop()` / `adc_active()` | `start(l, r)` / `stop` / `active?` | `AdcStart l, r` / `AdcStop` / `AdcActive` |
| 統計・ピーク | `adc_stats(out)` | `stats` | `AdcStats(key$)` |
| チップ温度 | `adc_temperature_mc()`（ミリ℃） | `temperature`（℃ Float） | `AdcTemperature`（℃） |
| 生 DMA 収録 | `adc_capture(l, r, out, frames)` | （SGX ABI 専用） | （SGX ABI 専用） |

---

## 4. DIN MIDI / USB MIDI ホストとルーティング（SGX ABI 4.13）

C ボードは **DIN MIDI（UART1: GP42 TX / GP43 RX、31,250 bps）** と **USB MIDI ホスト（1 台）** の両方を備え、共通の入出力リングとルーティングマスクで統一的に扱えます。

- **ルーティングマスク**: `DIN = 0x1`（`MIDI_ROUTE_DIN`）、`USB = 0x2`（`MIDI_ROUTE_USB`）。既定は入力・出力ともに `DIN | USB` (`3`) です。
- **非同期送受信**: DIN MIDI は受信 256 B / 送信 512 B のリングバッファ（IRQ 駆動、満杯時最大 500 ms 待機）、USB MIDI は 64 パケットリングで送受信します（α3 の TinyUSB 上流マスター版での実機 MIDI 機器確認は進行中）。

| 機能 | SGX ABI（`api->midi_*`） | Ruby (`Machine::MIDI.`) / Python (`M.MIDI.`) | BASIC (`Machine.Midi*`) |
|---|---|---|---|
| DIN / USB 有効確認 | `midi_available()`, `midi_usb_available()` | `available?`, `usb?`（Py は `?` なし） | `MidiAvailable`, `MidiUSB` |
| 受信バイト数・読取 | `midi_available_bytes()`, `midi_read(buf, n)` | `bytes`, `read(n)` | `MidiBytes`, `MidiRead` |
| 送信 | `midi_write(buf, n)` | `write(bytes)` | `MidiWrite b` |
| ルーティング設定 | `midi_set_route(in, out)`, `input_route`, `output_route` | `set_route(in, out)`, `input_route`, `output_route` | `MidiSetRoute`, `MidiInputRoute`, `MidiOutputRoute` |

```python
# MicroPython example: send Note On (C4, ch1, vel=100) then Note Off
import machine as M
if M.MIDI.available():
    M.MIDI.write(bytes([0x90, 60, 100]))
    M.sleep_ms(300)
    M.MIDI.write(bytes([0x80, 60, 0]))
```
