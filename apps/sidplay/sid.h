// SID（6581 / 8580）の合成（2026-11-22、SPEC_sidplay.md §5.3）。
// 標本ごとにオシレーターとエンベロープを進める。フィルターだけ単精度。
#ifndef SIDPLAY_SID_H
#define SIDPLAY_SID_H

#include <stdint.h>

#define SID_VOICES 3

typedef struct {
    double clock; // 985248 (PAL) / 1022727 (NTSC)
    double rate;  // 標本の速さ
    int model;    // 1 = 6581, 2 = 8580

    uint8_t reg[0x20];
    struct {
        uint32_t acc;  // Q8。上位 24 ビットがオシレーター
        uint32_t step; // Q8。1 標本あたり
        uint16_t freq;
        uint16_t pw;
        uint8_t ctrl;
        uint8_t ad, sr;
        uint8_t env;
        uint8_t state; // 0 attack, 1 decay, 2 sustain, 3 release
        uint32_t
            env_q8; // エンベロープ（0..255）を 8 ビット上げた値（画面・$D41C）
        uint32_t
            env_cnt; // エンベロープ 15bit レートカウンタ（0..32767、巻き戻りバグ再現用）
        uint32_t env_frac; // 1 標本あたりの端数サイクル（Q16）
        uint8_t exp_cnt;   // 指数減衰の分周カウンタ（1..30）
        uint32_t lfsr;
        uint8_t msb; // いまの bit23（同期・リング用）
        uint8_t
            msb_rose; // この標本で bit23 が 0 -> 1 になった（同期の相手に使う）
        uint8_t noise_prev;
    } v[SID_VOICES];

    uint16_t fc;
    uint8_t res, filt_mode, vol, filt_en;
    float flp, fbp, fcoef;
    float dc_x, dc_y; // 出力の直流を切る（実機のコンデンサ）
    int mute_mask;    // bit0..2 = 鳴らさない声（プレイヤーの 1/2/3）
    uint32_t cps_q16; // 1 標本あたりのサイクル（Q16。エンベロープの数えに）
} sid_t;

void sid_init(sid_t *s, double clock, double rate, int model);
void sid_reset(sid_t *s);
void sid_write(sid_t *s, uint16_t addr, uint8_t v); // addr は 0xD400 からの相対
uint8_t sid_read(sid_t *s, uint16_t addr);          // 0x1B / 0x1C（ほかは 0）
int32_t sid_render(sid_t *s); // 1 標本（-32768..32767 相当）

#endif
