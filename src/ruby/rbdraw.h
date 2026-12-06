// Ruby の FrameBuffer の描画（2026-10-16、rbmachine.c から切り出し。2026-10-17 から RGB555・CLUT8・CLUT4 の 3 通りで、本体は rbdraw_px.h）。
// mruby/c 版（rbmachine.c）と mruby 版（mrb/rbmachine_mrb.c）で共通。書き込みページ（rbm_fb）へ直接書く。範囲の外は描かない
#ifndef SGNANO_RUBY_RBDRAW_H
#define SGNANO_RUBY_RBDRAW_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "rbmach.h"

static inline int32_t clampc(int32_t a) {
    return (((a < -32768) ? -32768 : ((a > 32767) ? 32767 : a)));
} // 線の長さを抑える（範囲の外の点も数えて回るので）
// a + (b - a) * n / d を四捨五入（d > 0）
static inline int32_t lerp_round(int32_t a, int32_t b, int32_t n, int32_t d) {
    const int64_t t = ((((int64_t)(b - a) * n) * 2));
    return ((a + (int32_t)((t >= 0) ? ((t + d) / (2 * d))
                                    : (-(((-t) + d) / (2 * d))))));
}

// RGB555（1 画素 2 バイト）: put / hline / vline / line / fill / tri / fill_tri / blit / get_block / put_block
#define PIX uint16_t
#define PX(n) n
#define RBDRAW_BYTES 2
#include "rbdraw_px.h"
#undef PIX
#undef PX
#undef RBDRAW_BYTES
// CLUT8（1 画素 1 バイト、2026-10-17、画面モード 3）: put8 / hline8 / ... / put_block8
#define PIX uint8_t
#define PX(n) n##8
#define RBDRAW_BYTES 1
#include "rbdraw_px.h"
#undef PIX
#undef PX
#undef RBDRAW_BYTES

// ---- CLUT4（1 画素 4 ビット、2026-10-17、画面モード 4）----
// 1 行 320 バイト、1 バイトに 2 画素で上位ニブルが左（render.c の expand_clut4 と同じ）。色は 0〜15。
// 点・横線・縦線・転送はここで書き、線・三角形・塗りは rbdraw_px.h の雛形を使う
#define RBM_STRIDE4 (RBM_W / 2)
static inline uint8_t get4(const uint8_t *fb, int32_t x, int32_t y) {
    const uint8_t b = fb[((y * RBM_STRIDE4) + (x >> 1))];
    return (((x & 1) ? (uint8_t)(b & 15u) : (uint8_t)(b >> 4)));
}
static inline void set4(uint8_t *fb, int32_t x, int32_t y,
                        uint8_t c) { // 範囲は呼び手が確かめる
    uint8_t *p = (((fb + (y * RBM_STRIDE4)) + (x >> 1)));
    *p = (((x & 1) ? (uint8_t)(((*p) & 0xF0u) | (c & 15u))
                   : (uint8_t)(((*p) & 0x0Fu) | (uint8_t)(c << 4))));
}
static inline void put4(uint8_t *fb, int32_t x, int32_t y, uint8_t c) {
    if ((((uint32_t)x < (uint32_t)RBM_W) && ((uint32_t)y < (uint32_t)RBM_H)))
        set4(fb, x, y, c);
}
static inline void hline4(uint8_t *fb, int32_t x0, int32_t x1, int32_t y,
                          uint8_t c) {
    if (((uint32_t)y >= (uint32_t)RBM_H))
        return;
    if ((x0 > x1)) {
        const int32_t t = x0;
        x0 = x1;
        x1 = t;
    }
    if ((x0 < 0))
        x0 = 0;
    if ((x1 >= RBM_W))
        x1 = ((RBM_W - 1));
    if ((x1 < x0))
        return;
    c &= 15u;
    if ((x0 & 1))
        set4(fb, (x0++), y, c); // 左の端数（右のニブル）
    if (((!(x1 & 1)) && (x1 >= x0)))
        set4(fb, (x1--), y, c); // 右の端数（左のニブル）
    if ((x1 > x0))
        memset(((fb + (y * RBM_STRIDE4)) + (x0 >> 1)), (c | (c << 4)),
               (size_t)(((x1 - x0) + 1) >> 1)); // 間は 1 バイト = 2 画素ずつ
}
static inline void vline4(uint8_t *fb, int32_t x, int32_t y0, int32_t y1,
                          uint8_t c) {
    if (((uint32_t)x >= (uint32_t)RBM_W))
        return;
    if ((y0 > y1)) {
        const int32_t t = y0;
        y0 = y1;
        y1 = t;
    }
    if ((y0 < 0))
        y0 = 0;
    if ((y1 >= RBM_H))
        y1 = ((RBM_H - 1));
    for (int32_t y = y0; (y <= y1); (y++))
        set4(fb, x, y, c);
}
// 転送: 元・先の左端の偶奇がそろい透明色が無ければ行ごとに memmove、ほかは 1 画素ずつ（重なりは 8・16 ビットと同じく向きを選ぶ）
static inline void blit4(uint8_t *dst, const uint8_t *src, int32_t sx,
                         int32_t sy, int32_t w, int32_t h, int32_t dx,
                         int32_t dy, int32_t key) {
    if ((sx < 0)) {
        w += sx;
        dx -= sx;
        sx = 0;
    }
    if ((sy < 0)) {
        h += sy;
        dy -= sy;
        sy = 0;
    }
    if ((dx < 0)) {
        w += dx;
        sx -= dx;
        dx = 0;
    }
    if ((dy < 0)) {
        h += dy;
        sy -= dy;
        dy = 0;
    }
    if (((sx + w) > RBM_W))
        w = ((RBM_W - sx));
    if (((sy + h) > RBM_H))
        h = ((RBM_H - sy));
    if (((dx + w) > RBM_W))
        w = ((RBM_W - dx));
    if (((dy + h) > RBM_H))
        h = ((RBM_H - dy));
    if (((w <= 0) || (h <= 0)))
        return;
    const bool same = ((dst == src));
    const bool up = ((same && (dy > sy))),
               right = (((same && (dy == sy)) && (dx > sx)));
    for (int32_t i = 0; (i < h); (i++)) {
        const int32_t r = ((up ? ((h - 1) - i) : i));
        rbm_poll();
        if (((((key < 0) && (!((sx ^ dx) & 1))) && (!(sx & 1))) &&
             (!(w & 1)))) { // 偶数の位置から偶数の幅: バイトのまま
            memmove(((dst + ((dy + r) * RBM_STRIDE4)) + (dx >> 1)),
                    ((src + ((sy + r) * RBM_STRIDE4)) + (sx >> 1)),
                    (size_t)(w >> 1));
            continue;
        }
        for (int32_t k0 = 0; (k0 < w); (k0++)) {
            const int32_t k = ((right ? ((w - 1) - k0) : k0));
            const uint8_t v = get4(src, (sx + k), (sy + r));
            if (((key < 0) || (v != (uint8_t)key)))
                set4(dst, (dx + k), (dy + r), v);
        }
    }
}
// get_block / put_block は 1 画素 1 バイト（値 0〜15）。範囲の外は 0・書かない
static inline void get_block4(const uint8_t *fb, int32_t x, int32_t y,
                              int32_t w, int32_t h, uint8_t *out) {
    for (int32_t r = 0; (r < h); (r++), rbm_poll())
        for (int32_t k = 0; (k < w); (k++)) {
            const int32_t xx = ((x + k)), yy = ((y + r));
            out[(((size_t)r * (size_t)w) + (size_t)k)] =
                (((((uint32_t)xx < (uint32_t)RBM_W) &&
                   ((uint32_t)yy < (uint32_t)RBM_H))
                      ? get4(fb, xx, yy)
                      : 0u));
        }
}
static inline void put_block4(uint8_t *fb, int32_t x, int32_t y, int32_t w,
                              int32_t h, const uint8_t *in, int32_t key) {
    for (int32_t r = 0; (r < h); (r++)) {
        const int32_t yy = ((y + r));
        rbm_poll();
        if (((uint32_t)yy >= (uint32_t)RBM_H))
            continue;
        for (int32_t k = 0; (k < w); (k++)) {
            const int32_t xx = ((x + k));
            const uint8_t v =
                (uint8_t)(in[(((size_t)r * (size_t)w) + (size_t)k)] & 15u);
            if ((((uint32_t)xx < (uint32_t)RBM_W) &&
                 ((key < 0) || (v != (uint8_t)key))))
                set4(fb, xx, yy, v);
        }
    }
}
#define PIX uint8_t
#define PX(n) n##4
#define RBDRAW_BYTES 1
#define RBDRAW_OWN_MEM
#include "rbdraw_px.h"
#undef PIX
#undef PX
#undef RBDRAW_BYTES
#undef RBDRAW_OWN_MEM

#endif
