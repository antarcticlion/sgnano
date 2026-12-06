// ADC のステレオ入力を 96kHz で取り込み、ボイス 0 から 96kHz で鳴らす（2026-10-09、ADC の最初の使い道）。
// F ボード: GP40〜43 = ADC0〜3。単発の adcin_read だけで、連続取り込みはしない（音を載せない）。
// C ボード: GP46/47 = ADC6/7（専用 L/R）と、GP40/41 = A6/A7（ADC0/1）を選べる。
// ADC は 2 本を交互に読み、合計 192kS/s。ADC FIFO -> DMA（受け場 2 つを交互に、128 フレームずつ）->
// 割り込み（SRAM）で直流分を引いて 16 ビットに -> 音源のストリーム（ボイス 0）。
// ADC のクロック（USB PLL の 48MHz ÷ 250）と PIO の分周（302.4MHz ÷ (64 x 96kHz) = 49.21875、小数部 8 ビットでちょうど）は
// 同じ水晶から作るので、取り込みと再生の速さはずれない。ファイラーの Shift+F10 で入り、q / ESC で抜ける（src/filer/fadc.c）。
// アプリ向けの口（ABI 5.1）: 単発の adcin_read(pin) と、ピンを選べる adcin_start_pins(l, r)。
#ifndef SGNANO_AUDIO_ADCIN_H
#define SGNANO_AUDIO_ADCIN_H

#include <stdbool.h>
#include <stdint.h>

#define ADCIN_RATE_HZ 96000u

typedef struct {
    uint32_t frames;    // 取り込んだフレーム数
    uint32_t dropped;   // ストリームが満ちていて捨てたフレーム数
    uint32_t underruns; // 再生側の途切れ（audio_stream_underruns）
    uint16_t peak
        [2]; // 前に読んでからの振れ幅の最大（16 ビット、0〜32767）。読むと 0 に戻す
    uint16_t dc[2];     // 直流分（ADC の 12 ビットの値、0〜4095）
    uint32_t fifo_over; // ADC の FIFO があふれた回数（左右がずれるおそれ）
} adcin_stats_t;

const char *adcin_start(
    void); // 基板の既定の L/R で始める。NULL = 始めた。それ以外は断った理由
// ピンを選んで始める。l は低い側（偶数チャンネル）、r = l + 1。C は (40,41) と (46,47)、P は (40,41) だけ。
const char *adcin_start_pins(unsigned pin_l, unsigned pin_r);
void adcin_stop(void);
bool adcin_active(void);
void adcin_stats(adcin_stats_t *out); // 振れ幅は読むと 0 に戻す

// 単発の読み取り（0〜4095）。adcin が動いている間は -2（ADC を DMA が使っている）、
// そのピンが ADC に使えないときは -1。
int adcin_read(unsigned pin);
bool adcin_pin_ok(unsigned pin); // そのピンを単発で読めるか
bool adcin_pair_ok(unsigned pin_l,
                   unsigned pin_r); // その 2 本で連続取り込みできるか
unsigned adcin_pin_list(uint8_t *out,
                        unsigned max); // 使えるピンを並べ、総数を返す
// 生の 1 ブロック取り込み（96kHz、L,R 交互、12 ビットのまま）。out は frames x 2 個。
// 音源には触らない（音質の測定用）。戻り値 0 = できた、-1 = ピンが悪い、-2 = adcin が動いている、
// -3 = DMA が取れない。
int adcin_capture(unsigned pin_l, unsigned pin_r, uint16_t *out,
                  unsigned frames);
// 同じ。cancel（NULL 可）が true を返したら取り下げて -5（2026-11-27）
int adcin_capture_cancelable(unsigned pin_l, unsigned pin_r, uint16_t *out,
                             unsigned frames, bool (*cancel)(void));

// RP2350 内蔵の温度センサ（ADC のチャンネル 8）。摂氏の 1/1000 を out に書く。
// 連続取り込みの間は false（ADC を DMA が使っている）。adc_init からやり直す。
bool adcin_temperature_mc(int32_t *out);

#endif
