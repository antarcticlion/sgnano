# F ボード / C ボードのピンマップ（2026-12-01 予定）

P ボードの解体に合わせて、F ボードを「C ボードから音の出力・音の ADC・MIDI・DDC・VGA 5V を
省いた基板」として扱う。ここは **2026-12-01 時点の予定**を、後から見やすいように 1 枚にまとめた
もの。実物・ガーバーと突き合わせて違えば、【訂正】を付けて直す。

## 共通（F / C ともファームが使う）

| GPIO | 信号 | ファーム / ユーザー |
|---|---|---|
| GP0 | PSRAM の CS | ファーム（**他用途に使わない**） |
| GP1〜5 | R4〜R0（RGB の赤） | ファーム（VGA） |
| GP6〜10 | G4〜G0（RGB の緑） | ファーム（VGA） |
| GP11〜15 | B4〜B0（RGB の青） | ファーム（VGA） |
| GP16 | HSYNC（負論理。CSYNC のときは複合同期） | ファーム（VGA） |
| GP17 | VSYNC（負論理） | ファーム（VGA） |
| GP44 / GP45 | UART0 TX / RX（コンソール） | ファーム |

## F ボード

| GPIO | 予定 | 区分 | 備考 |
|---|---|---|---|
| GP18〜29 | ユーザーの GPIO | ユーザー | PT8211 を載せないので音源のピンではない |
| GP30 / GP31 | ユーザーの GPIO | ユーザー | 起動時だけ基板判別（C でなければ F）に使い、判定後は入力に戻す |
| GP32 / GP33 | ユーザーの GPIO | ユーザー | DDC も VGA 5V も無い |
| GP34〜39 | ユーザーの GPIO | ユーザー | GPIO A0〜A5 相当（名前は付けない） |
| GP40〜43 | ユーザーの GPIO / 汎用 ADC | ユーザー | `adc_read` の単発読みだけ可（ADC0〜3）。連続取り込みは `SGX_ENODEV` |
| GP44 / GP45 | UART0 コンソール | ファーム | 変更なし |
| GP46 / GP47 | **バックパック I2C1**（SDA / SCL） | ファーム予約 | ユーザーの GPIO には開けない。100 kHz、内部プルアップ。`docs/backpack.md` |

- **音の出力（PT8211）**: 無し。`audio_init()` は呼ばず、`sndmgr` は声 0 で初期化する。
- **音の ADC 入力**: 無し。`adc_read` は GP40〜43 で使えるが、`adc_start` / `adc_capture` は断る。
- **MIDI**: 無し（GP42/43 はユーザー GPIO）。
- **DDC / VGA 5V**: 無し（GP30/31/32 はユーザー GPIO）。
- **ユーザーに開ける範囲**: GP18〜43（26 本）。`src/gpio/userio.c` の `fw_pin` は
  GP0〜17・GP44〜47 を断る。

## C ボード

| GPIO | 予定 | 区分 | 備考 |
|---|---|---|---|
| GP18〜29 | PT8211 ボイス0〜3（DIN=18+3k, BCK=+1, WS=+2） | ファーム | 4 声固定（`audio_init` が 5/6 声を 4 に丸める） |
| GP30 / GP31 | 基板判別の KEY（直結） | ファーム | 判定後は入力・プルダウン。ユーザーには開けない |
| GP32 | **バックパック I2C0 の SDA** | ファーム予約 | 以前は RESERVED。2026-12-01 からバックパック用 |
| GP33 | **バックパック I2C0 の SCL** | ファーム予約 | 以前は RESERVED。2026-12-01 からバックパック用 |
| GP34〜39 | ユーザーの GPIO（A0〜A5） | ユーザー | SIO / PIO2 |
| GP40 / GP41 | ユーザーの GPIO（A6/A7） / 汎用 ADC | ユーザー | 単発 ADC と連続取り込みの両方 |
| GP42 / GP43 | MIDI OUT / IN（UART1 TX/RX、31250 8N1） | ファーム | `midi_available()` が真のとき予約 |
| GP44 / GP45 | UART0 コンソール | ファーム | 変更なし |
| GP46 / GP47 | ADC L/R（ADC6/7、音の入力） | ファーム | 連続取り込み（`adc_start`）に使う |

- **バックパック I2C0**: SDA = GP32、SCL = GP33。100 kHz、内部プルアップ。
  ユーザーの GPIO には開けない（`fw_pin` が GP30〜33 を断る）。
- **ユーザーに開ける範囲**: GP34〜41（8 本）。GP42/43 は MIDI、GP46/47 は ADC。
- **ADC**: GP40/41（A6/A7）と GP46/47（専用 L/R）。単発 `adc_read` と、
  96kHz の連続取り込み `adc_start` / `adc_capture` の両方が使える。

## P ボード（旧・解体）

| GPIO | 旧 P ボード |
|---|---|
| GP18〜29 | PT8211 ボイス0〜3 |
| GP30 / GP31 | VGA の DDC（I2C1、GP30=SDA / GP31=SCL） |
| GP32 | VGA の 5V 給電 |
| GP33〜38 | PT8211 ボイス4〜5 |
| GP40 / GP41 | 音の ADC L/R |
| GP42 / GP43 | 空き |
| GP46 / GP47 | 空き |

P ボード用の DDC のコード（`src/video/ddc.c`）は残すが、`board_has_ddc()` は false なので
F / C では動かない。P ボードの記述は消さず、必要なら【訂正 2026-12-01】を付けて残す。

## 未確定（実物が来たら決める）

- バックパック I2C の **SDA / SCL の向き**（暫定: 低い番号が SDA）。
- バックパックの 7 ビットアドレス、レジスタの並び、速度（100 kHz のままでよいか）。
- バックパックが割り込みを使うか（使うなら GP を 1 本もらう）。
- F ボードのガーバーの置き場（`GERBER/` に置かれたらこの表と突き合わせる）。

## コードの対応

- 基板の判別: `src/board/board.{h,c}`（`board_is_f()` / `board_is_c()` / `board_has_audio()` /
  `board_has_ddc()` / `board_has_midi()`）。
- ユーザー GPIO の範囲: `src/gpio/userio.c` の `fw_pin()`。
- バックパック I2C: `src/backpack/backpack.{h,c}`、`docs/backpack.md`。
- ADC: `src/audio/adcin.c`（F は単発のみ、C は単発と連続）。
- ビルドの上書き: `-DSGNANO_BOARD_FORCE=F` / `=C`（`AUTO` は GP30/31 の判定）。
