// C64 の環境（SPEC_sidplay.md §5.1）。64KB の RAM と、init / play の呼び出し。
// 2026-11-22: 2SID / 3SID（左右と中央）と、RSID の CIA / VIC の割り込みを足した。
#ifndef SIDPLAY_C64_H
#define SIDPLAY_C64_H

#include <stdbool.h>
#include <stdint.h>

#include "cpu6502.h" // apps/lib/cpu
#include "sid.h"
#include "sidfile.h"

#define C64_MAX_SIDS 3

typedef struct {
    uint16_t ta, tb;    // いまのカウンター
    uint16_t la, lb;    // ラッチ（$DC04/05、$DC06/07）
    uint8_t cra, crb;   // $DC0E / $DC0F
    uint8_t icr, imask; // $DC0D の旗と、割り込みを許すビット
    uint8_t port[4];    // $DC00〜$DC03（音楽では使わないが、読み書きを返す）
} c64_cia_t;

typedef struct {
    int32_t l, r;
} c64_stereo_t;

typedef struct {
    uint8_t *ram; // 65536 バイト（呼び手が取る）
    cpu6502_t cpu;
    sid_t sid[C64_MAX_SIDS];
    unsigned nsid; // 1 / 2 / 3
    uint16_t sid_addr[C64_MAX_SIDS];
    uint16_t init, play;
    bool rsid;
    bool continuous; // RSID / play が 0: 1 標本ごとに CPU を進める
    double clock;
    double frame_hz;
    double rate;
    double samples_per_frame;
    double frame_pos; // 次の play までの残り標本（小数）
    double cycle_acc; // 連続実行の CPU サイクルの目標（小数）
    uint16_t cia_ta;
    c64_cia_t cia[2];  // 0 = CIA1（IRQ）、1 = CIA2（NMI）
    bool cia2_nmi;     // CIA2 の IRQ の前の値（NMI は上がり端）
    uint8_t vic[0x40]; // $D000〜$D03F のうち、下の特別なものを除いたもの
    uint16_t raster;   // いまのラスタ（0..311 / 0..262）
    uint16_t raster_cycle;
    uint16_t cycles_per_line; // PAL 63 / NTSC 65
    uint16_t lines;           // PAL 312 / NTSC 263
    uint8_t vic_irq;          // $D019 の旗（bit0 = ラスタ）
    uint8_t vic_imask;        // $D01A の許すビット
    bool jam;
    char err[96];
    // 記録
    uint32_t play_calls;
    uint32_t play_cycles_max;
    uint32_t play_overruns;
} c64_t;

// subtune は 1 から。model は 1 台目だけ（2 台目以降はファイルの印）。
// clock は 1 = PAL, 2 = NTSC。
bool c64_init(c64_t *c, uint8_t *ram, const sid_file_t *f, double rate,
              int model, int clock_kind, unsigned subtune, char *err,
              unsigned err_n);
// 1 フレーム分 play を呼ぶ（連続実行の曲では何もしない）。
void c64_play(c64_t *c);
// 1 標本作る（左右）。連続実行の曲は、その間に CPU と割り込みを進める。
c64_stereo_t c64_next_sample(c64_t *c);
void c64_set_mute(c64_t *c, int mask);

#endif
