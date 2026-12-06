// マウスカーソル（2026-10-10）。mcursor.h を参照。
// 重ねる関数（mcursor_overlay）は描画の熱い経路なので SRAM に置き、カーソルの絵と色も SRAM に持つ（約 0.5KB）。
// 位置・形・色はアプリ時間に書き換える（描画は次のフレームの開始まで読まない）
#include "input/usbtablet.h"
#include "video/mcursor.h"
#include "video/vga.h"
#include "video/timing.h"
#include "input/usbmouse.h"

#include <string.h>

static struct {
    volatile bool on;
    int16_t x0, y0; // 絵の左上（指している点 - ホットスポット）
    int16_t x, y;   // 指している点
    uint8_t hx, hy;
    uint8_t img[MCURSOR_H][MCURSOR_W];
    uint16_t pal[128];
} M;

static int32_t mouse_x, mouse_y; // 前に読んだマウスの累計移動量
static bool mouse_seen;

// 左上向きの細身の矢印（2026-10-10 に立体風に。尻尾は右へ曲がって見えたので、左に寄せて傾きを緩くした）。光は左上から: 左の縁ぞいがハイライト、右下へ向かって暗くなり、
// 右下の縁ぞい（影）はやや赤みがかった色。ホットスポットは先端 (0, 0)
//   . 透過  # 0 番 黒（縁）  W 1 番 白（ハイライト）  L 2 番 明るい灰色  M 3 番 灰色  S 4 番 赤みの影  D 5 番 濃い赤みの影
static const char *const ARROW[MCURSOR_H] = {
    "#...............", "##..............", "#L#.............",
    "#WS#............", "#WLS#...........", "#WLMS#..........",
    "#WLLMS#.........", "#WLLMMS#........", "#WLLMMMS#.......",
    "#WLLMS####......", "#WS#LS#.........", "####LS#.........",
    "....#WS#........", "....#LS#........", "....#SD#........",
    "....####........",
};
static const struct {
    char c;
    uint8_t idx;
} KEY[] = {{'#', 0}, {'W', 1}, {'L', 2}, {'M', 3}, {'S', 4}, {'D', 5}};

void mcursor_init(void) {
    uint8_t img[MCURSOR_W * MCURSOR_H];
    for (unsigned y = 0; (y < MCURSOR_H); (y++))
        for (unsigned x = 0; (x < MCURSOR_W); (x++)) {
            const char c = ARROW[y][x];
            uint8_t v = MCURSOR_TRANSPARENT;
            for (unsigned k = 0; (k < (sizeof KEY / sizeof KEY[0])); (k++))
                if ((KEY[k].c == c))
                    v = KEY[k].idx;
            img[((y * MCURSOR_W) + x)] = v;
        }
    for (unsigned i = 0; (i < 128u); (i++))
        M.pal[i] = RGB(((i * 31u) / 127u), ((i * 31u) / 127u),
                       ((i * 31u) / 127u)); // 既定は灰色の階調
    M.pal[0] = RGB(0, 0, 0);                // 縁
    M.pal[1] = RGB(31, 31, 31);             // ハイライト
    M.pal[2] = RGB(25, 25, 25);             // 明るい灰色
    M.pal[3] = RGB(19, 19, 20);             // 灰色
    M.pal[4] = RGB(17, 11, 11);             // 影（やや赤み）
    M.pal[5] = RGB(12, 6, 7);               // 濃い影（赤み）
    mcursor_set_shape(img, 0, 0);
    mcursor_move((VGA_H_ACTIVE / 2), (VGA_V_ACTIVE / 2));
}

void mcursor_set_visible(bool on) {
    M.on = on;
}
bool mcursor_visible(void) {
    return M.on;
}

static unsigned screen_h(void) {
    const vga_timing_t *t = vga_timing_current();
    return ((t ? vga_timing_v_active(t) : VGA_V_ACTIVE));
}
static bool
wide(void) { // 640 幅で合成している（render.c の rg_text_ok と同じ条件）
    const vga_timing_t *t = vga_timing_current();
    return ((t && ((vga_timing_h_active(t) / t->h_repeat) >= VGA_H_ACTIVE)));
}
bool mcursor_shown(void) {
    return ((M.on && wide()));
}

void mcursor_move(int x, int y) {
    const int h = (int)screen_h();
    if ((x < 0))
        x = 0;
    if ((x >= (int)VGA_H_ACTIVE))
        x = ((VGA_H_ACTIVE - 1));
    if ((y < 0))
        y = 0;
    if ((y >= h))
        y = ((h - 1));
    M.x = (int16_t)x;
    M.y = (int16_t)y;
    M.x0 = (int16_t)(x - M.hx);
    M.y0 = (int16_t)(y - M.hy);
}
void mcursor_get(int *x, int *y) {
    *x = M.x;
    *y = M.y;
}

// アプリ（SGX）がゲーム内のカーソルを動かしたとき、システムカーソルも同じ所へ。
// 次に USB マウスが動いたときに前の位置からの差分が飛ばないよう、累計の基準も取り直す。
void mcursor_warp(int x, int y) {
    const usbmouse_state_t *ms = usbmouse_state();
    if ((ms && ms->connected)) {
        mouse_x = ms->x;
        mouse_y = ms->y;
        mouse_seen = true;
    }
    M.on = true;
    mcursor_move(x, y);
}

void mcursor_set_shape(const uint8_t img[MCURSOR_W * MCURSOR_H], unsigned hot_x,
                       unsigned hot_y) {
    memcpy(M.img, img, sizeof M.img);
    M.hx = (uint8_t)((hot_x < MCURSOR_W) ? hot_x : 0u);
    M.hy = (uint8_t)((hot_y < MCURSOR_H) ? hot_y : 0u);
    mcursor_move(M.x, M.y);
}

void mcursor_set_color(unsigned idx, uint16_t native) {
    if ((idx < 128u))
        M.pal[idx] = native;
}

void mcursor_follow_mouse(void) {
    // ペンタブレット（2026-10-23）: 道具が板の上にある間は、板の絶対位置を画面（640x480）へ写してカーソルを置く
    const usbtab_state_t *ts = usbtab_state();
    if (((((ts->connected && ts->ready) && ts->proximity) && ts->x_max) &&
         ts->y_max)) {
        M.on = true;
        mcursor_move((int)(((uint32_t)ts->x * VGA_H_ACTIVE) / ts->x_max),
                     (int)(((uint32_t)ts->y * VGA_V_ACTIVE) / ts->y_max));
        return;
    }
    const usbmouse_state_t *ms = usbmouse_state();
    if (((!ms) || (!ms->connected))) {
        mouse_seen = false;
        return;
    }
    if ((!mouse_seen)) { // つながった: 今の累計を基準に、カーソルを出す
        mouse_seen = true;
        mouse_x = ms->x;
        mouse_y = ms->y;
        M.on = true;
        return;
    }
    const int32_t dx = ((ms->x - mouse_x)), dy = ((ms->y - mouse_y));
    mouse_x = ms->x;
    mouse_y = ms->y;
    if ((dx || dy))
        mcursor_move((M.x + (int)dx), (M.y + (int)dy));
}

/** @sram @core1 描画の熱い経路。フラッシュ上の関数・定数を読まない */
void __not_in_flash_func(mcursor_overlay)(uint16_t *dst, unsigned y) {
    if ((!M.on))
        return;
    const unsigned r =
        ((y - (unsigned)M.y0)); // y0 が負でも、符号なしで 16 未満なら絵の中
    if ((r >= MCURSOR_H))
        return;
    const uint8_t *row = M.img[r];
    const int x0 = M.x0;
#pragma GCC unroll 1 // 16 画素だけなので展開しない（展開すると SRAM に 0.6KB）
    for (unsigned i = 0; (i < MCURSOR_W); (i++)) {
        const uint8_t p = row[i];
        if ((p & MCURSOR_TRANSPARENT))
            continue;
        const int x = ((x0 + (int)i));
        if (((unsigned)x < VGA_H_ACTIVE))
            dst[x] = M.pal[p];
    }
}
