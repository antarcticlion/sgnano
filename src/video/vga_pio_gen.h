// HSYNC 用 PIO プログラムをタイミング記述子から組み立てる（T6・2026-09-27）
//
// 【なぜ要るか】`vga.pio` の HSYNC は 1ライン 9612 sysclk（31kHz）に合わせた
// ループ回数の直書きだった。24kHz は 12,180、15kHz は 19,200 サイクルなので、
// **周波数ごとに別のプログラムが要る**。PIO0 の命令メモリは 32 語しかなく
// 全部を常駐させる余裕はないので、**モードを切り替えるたびに組み立てて載せ直す**。
// （表示経路はどのみち作り直すので、そこに載せられる。）
//
// 出来上がりは `vga.pio` の `vga_hsync` と**同じ波形**になる:
//   t=0                       HSYNC を Low にし、CPU 向け IRQ フラグ0 を発報
//   t=h_sync*cpd              HSYNC を High に戻す
//   t=(h_sync+h_bp)*cpd - 2   RGB 用 SM へ IRQ フラグ4 を発報
//                             （待機中の wait は +1、次の out が +2 で最初の画素に合う）
//   t=1ライン                 先頭へ戻る
#ifndef SGNANO_VIDEO_VGA_PIO_GEN_H
#define SGNANO_VIDEO_VGA_PIO_GEN_H

#include <stdbool.h>
#include <stdint.h>
#include "video/timing.h"

// 組み立ての結果。`n` が 0 なら失敗（理由は `err`）
typedef struct {
    uint16_t instr[32]; // PIO の命令メモリは 32 語
    unsigned n;         // 使った語数
    const char *err;
    // 検算用（ホスト試験が突き合わせる）
    uint32_t cycles_total; // 1ラインの合計サイクル
    uint32_t cycles_sync;  // 同期期間（side 0）
    uint32_t irq4_at;      // IRQ フラグ4 を発報するサイクル
} vga_pio_hsync_t;

// `max_instr` 語に収まるように組み立てる（RGB 用 SM のぶんを残すため）
void vga_pio_build_hsync(const vga_timing_t *t, unsigned max_instr,
                         vga_pio_hsync_t *out);

// RGB 用 SM。1画素を `h_repeat * clks_per_dot` サイクル保持して `h_active/h_repeat` 個出す。
// **横2倍は「1画素を2ドット分の時間だけ保持する」ことで作る**（ラインバッファは元の幅のまま）。
typedef struct {
    uint16_t instr[32];
    unsigned n;
    const char *err;
    uint32_t loop_at;       // ループの先頭（`jmp x--` の飛び先。0起点）
    uint32_t pixels;        // 1ラインに出す画素数（= h_active / h_repeat）
    uint32_t cycles_per_px; // 1画素の保持サイクル（= h_repeat * clks_per_dot）
    uint32_t y_init;        // CPU が y に入れる値（ループの回数 - 1）
    uint32_t px_per_loop;   // 1周で出す画素数（2 か 1）
} vga_pio_rgb_t;

void vga_pio_build_rgb(const vga_timing_t *t, unsigned max_instr,
                       vga_pio_rgb_t *out);

#endif
