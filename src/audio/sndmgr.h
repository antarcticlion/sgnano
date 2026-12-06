// 発音マネージャ（2026-10-18、SPEC_sound.md）。core0 で動く。I2S のポート（PT8211 のボイス）ごとのモードとエンベロープを受け持つ。
//
// - モード: WT（ウェーブテーブル。いままでの音源そのもの）、PCM（8 ビット符号付きの 32 サンプルをループさせ、
//   Amiga の Paula のように PIO の分周で音程を作る。2026-10-30）、
//   STREAM（CD のように決まったレートで流し続ける。中身は audio_stream_*。マネージャはそのボイスに触らない）、
//   NOISE（RNG から作った白色ノイズの波形を WT と同じ音程・EG で鳴らす。2026-10-29、4ch 目のドラム用）
// - 口（ここの関数）は core1（アプリ・シーケンサーのタスク）から呼ぶ。命令は待ち行列で core0 へ渡り、core0 のタイマーの割り込み
//   （2kHz、優先度 0x80。ライン割り込み 0・取得の DMA 0x40 より低い）が受けて、エンベロープを進め、音量の段（AUDIO_GAIN_STEPS）を切り替える
// - パラメタは MIDI の解像度（0〜127）。エンベロープは SID に合わせる（sndenv.h）
// - 音量は「ベロシティ・ボリューム・エクスプレッション」を GM の推奨（40log10(x/127) dB）で足し、エンベロープのレベル（20log10）と合わせて段に直す
#ifndef SGNANO_AUDIO_SNDMGR_H
#define SGNANO_AUDIO_SNDMGR_H

#include <stdbool.h>
#include <stdint.h>

enum {
    SND_MODE_WT = 0,
    SND_MODE_PCM = 1,
    SND_MODE_STREAM = 2,
    SND_MODE_NOISE = 3
}; // NOISE は 4ch 目のドラム用（2026-10-29）

// core0 で、audio_init のあと・映像を始める前に呼ぶ（タイマーの割り込みを core0 に付ける）
void sndmgr_init(void);
unsigned snd_port_count(
    void); // 使えるポートの数（いまは 4。2026-11-02 ユーザー判断で 4CH のまま）

// Ruby などが使い始める・終える（core1）。始めると消音を解き、全ポートを WT・無音にする。終えると全部止めて消音に戻す
void snd_open(void);
void snd_close(void);
bool snd_is_open(void);

// 以下は ch が範囲外・開いていないときは false。待ち行列が 2ms 埋まったままでも false
bool snd_set_mode(
    unsigned ch,
    unsigned
        mode); // PCM は 8 ビットの 32 サンプルをループ。NOISE は RNG のノイズ
unsigned snd_mode(unsigned ch);
bool snd_pcm(
    unsigned ch, const int8_t *data,
    unsigned n); // PCM の標本（符号付き 8 ビット、1..32。32 未満は 0 で埋める）
bool snd_pan(
    unsigned ch,
    unsigned pan); // CC10（0 = 左、64 = 中央、127 = 右。中央は両方そのまま）
bool snd_note_on(
    unsigned ch, unsigned note,
    unsigned velocity); // note 0..127（69 = A4 = 440Hz）、velocity 1..127
bool snd_note_off(unsigned ch);
bool snd_volume(unsigned ch, unsigned vol);      // CC7（0..127、既定 100）
bool snd_expression(unsigned ch, unsigned expr); // CC11（0..127、既定 127）
bool snd_adsr(unsigned ch, unsigned a, unsigned d, unsigned s,
              unsigned r);                 // 各 0..127
bool snd_wave(unsigned ch, unsigned wave); // AUDIO_WAVE_*
bool snd_bend(unsigned ch, int bend,
              unsigned range); // -8192..8191、range = 半音（既定 2）
bool snd_freq(unsigned ch,
              float hz); // 音程を Hz で（ノートを使わずに鳴らすとき）
float snd_note_hz(
    unsigned
        note); // MIDI ノートの周波数（69 = A4 = 440Hz）。SGT のアルペジオ用
bool snd_all_off(void);        // 全ポートをリリース
bool snd_master(unsigned vol); // 全体の音量（0..127、既定 127）
unsigned
snd_level(unsigned ch); // いまのエンベロープのレベル（0..255。読むだけ）
unsigned snd_phase(unsigned ch); // SND_PH_*（sndenv.h）

extern volatile uint32_t snd_ticks, snd_switches, snd_queue_full; // 切り分け用

#endif
