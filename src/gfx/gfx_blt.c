// gfx のビットマップ: BitBlt・TransparentBlt・StretchBlt・DIB の転送（2026-11-13）。
// 形式の違う面どうしは、元の値を色（RGB888）にしてから先の形式へ直す（CLUT の先は近い色の番号。多い画素は表を作って速く）。
// 元の面に α があれば、先が RGB555 なら混ぜ、CLUT なら半分より上を塗る（ROP が SRCCOPY のとき）。
#include "gfx/gfx_int.h"

#include <string.h>

// RGB888 -> CLUT の近い色の表（RGB555 の 32768 通り、0xFFFF = まだ）。多い画素を直すときだけ作る
typedef struct {
    uint16_t *t;
    const gfx_surface_t *s;
} near_t;
static void near_init(near_t *n, const gfx_surface_t *s, uint32_t pixels) {
    n->s = s;
    n->t = NULL;
    if (((s->fmt == GFX_FMT_RGB555) || (pixels < 4096u)))
        return;
    n->t = gfx_alloc((32768u * 2u));
    if (n->t)
        memset(n->t, 0xFF, (32768u * 2u));
}
static void near_free(near_t *n) {
    gfx_free(n->t);
    n->t = NULL;
}
static uint32_t near_get(near_t *n, uint32_t rgb) {
    if ((n->s->fmt == GFX_FMT_RGB555))
        return gfx_from_rgb888(n->s, rgb);
    if ((!n->t))
        return gfx_from_rgb888(n->s, rgb);
    const uint32_t k = (((((rgb >> 9) & 0x7C00u) | ((rgb >> 6) & 0x03E0u)) |
                         ((rgb >> 3) & 0x001Fu)));
    if ((n->t[k] == 0xFFFFu))
        n->t[k] = (uint16_t)gfx_from_rgb888(
            n->s, (((((k >> 10) & 31u) << 19) | (((k >> 5) & 31u) << 11)) |
                   ((k & 31u) << 3)));
    return n->t[k];
}

static uint32_t rop3(unsigned rop, uint32_t d, uint32_t s, uint32_t mask) {
    switch (rop) {
    case GFX_SRCPAINT:
        return (((d | s) & mask));
    case GFX_SRCAND:
        return (((d & s) & mask));
    case GFX_SRCINVERT:
        return (((d ^ s) & mask));
    case GFX_NOTSRCCOPY:
        return (((~s) & mask));
    case GFX_DSTINVERT:
        return (((~d) & mask));
    case GFX_BLACKNESS:
        return 0;
    case GFX_WHITENESS:
        return mask;
    default:
        return ((s & mask));
    }
}
// 先の画素を書く。rgb >= 0 なら色（RGB888）から直す、そうでなければ v は先の形式の値。a は不透明度（255 = 不透明）
static void put_px(gfx_dc_t *dst, near_t *nr, int32_t x, int32_t y, uint32_t v,
                   unsigned rop, unsigned a) {
    const gfx_surface_t *s = (&dst->s);
    const uint32_t mask = gfx_fmt_mask(s);
    if (((a < 255u) && (rop == GFX_SRCCOPY))) {
        if ((s->fmt != GFX_FMT_RGB555)) {
            if ((a >= 128u))
                gfx_raw_set(s, x, y, (v & mask));
            return;
        }
        if ((!a))
            return;
        const uint32_t d = gfx_raw_get(s, x, y);
        uint32_t out = 0;
        const uint8_t sh[3] = {s->r_shift, s->g_shift, s->b_shift};
        for (unsigned k = 0; (k < 3u); (k++)) {
            const uint32_t dv = (((d >> sh[k]) & 31u)),
                           sv = (((v >> sh[k]) & 31u));
            out |=
                ((((((dv * (255u - a)) + (sv * a)) + 127u) / 255u) << sh[k]));
        }
        gfx_raw_set(s, x, y, out);
        return;
    }
    (void)nr;
    gfx_raw_set(s, x, y,
                ((rop == GFX_SRCCOPY)
                     ? (v & mask)
                     : rop3(rop, gfx_raw_get(s, x, y), v, mask)));
}
// 元の値を先の形式へ
static bool same_kind(const gfx_surface_t *a, const gfx_surface_t *b) {
    if ((a->fmt != b->fmt))
        return false;
    if ((a->fmt == GFX_FMT_RGB555))
        return ((((a->r_shift == b->r_shift) && (a->g_shift == b->g_shift)) &&
                 (a->b_shift == b->b_shift)));
    return ((((a->palette == b->palette) || (!a->palette)) ||
             (!b->palette))); // パレットが分からなければ番号のまま
}

void gfx_stretch_blt(gfx_dc_t *dst, int32_t dx, int32_t dy, int32_t dw,
                     int32_t dh, const gfx_surface_t *src, int32_t sx,
                     int32_t sy, int32_t sw, int32_t sh, unsigned rop,
                     int32_t key) {
    if ((((((!dw) || (!dh)) || (!sw)) || (!sh)) || (!src)))
        return;
    // 幅・高さが負なら裏返す（元と先の向きが違えば鏡に）
    bool mx = false, my = false;
    if ((dw < 0)) {
        dx += dw;
        dw = (-dw);
        mx = (!mx);
    }
    if ((dh < 0)) {
        dy += dh;
        dh = (-dh);
        my = (!my);
    }
    if ((sw < 0)) {
        sx += sw;
        sw = (-sw);
        mx = (!mx);
    }
    if ((sh < 0)) {
        sy += sh;
        sh = (-sh);
        my = (!my);
    }
    int32_t x0 = dx, y0 = dy, x1 = ((dx + dw)), y1 = ((dy + dh));
    if ((x0 < dst->clip_x0))
        x0 = dst->clip_x0;
    if ((y0 < dst->clip_y0))
        y0 = dst->clip_y0;
    if ((x1 > dst->clip_x1))
        x1 = dst->clip_x1;
    if ((y1 > dst->clip_y1))
        y1 = dst->clip_y1;
    if (((x0 >= x1) || (y0 >= y1)))
        return;
    const bool same = same_kind(src, (&dst->s));
    near_t nr;
    near_init((&nr), (&dst->s),
              (same ? 0u : (uint32_t)((x1 - x0) * (y1 - y0))));
    const bool overlap = ((
        ((((src->base == dst->s.base) && (dw == sw)) && (dh == sh)) && (!mx)) &&
        (!my)));
    // 同じ面の重なる転送は、書く前に読み終える向きで
    const bool back_y = ((overlap && (dy > sy))),
               back_x = (((overlap && (dy == sy)) && (dx > sx)));
    for (int32_t jj = 0; (jj < (y1 - y0)); (jj++)) {
        const int32_t j = ((back_y ? ((y1 - 1) - jj) : (y0 + jj)));
        int32_t vy = (int32_t)((((int64_t)(j - dy) * sh) + (sh / 2)) /
                               dh); // 先の画素の中心が当たる元の画素
        if (my)
            vy = (((sh - 1) - vy));
        const int32_t syy = ((sy + vy));
        if (((syy < 0) || (syy >= src->h)))
            continue;
        for (int32_t ii = 0; (ii < (x1 - x0)); (ii++)) {
            const int32_t i = ((back_x ? ((x1 - 1) - ii) : (x0 + ii)));
            int32_t vx = (int32_t)((((int64_t)(i - dx) * sw) + (sw / 2)) / dw);
            if (mx)
                vx = (((sw - 1) - vx));
            const int32_t sxx = ((sx + vx));
            if (((sxx < 0) || (sxx >= src->w)))
                continue;
            const uint32_t raw = gfx_raw_get(src, sxx, syy);
            if (((key >= 0) && (raw == (uint32_t)key)))
                continue;
            const unsigned a = ((
                src->alpha
                    ? src->alpha[(((size_t)syy * (size_t)src->w) + (size_t)sxx)]
                    : 255u));
            const uint32_t v =
                ((same ? raw : near_get((&nr), gfx_to_rgb888(src, raw))));
            put_px(dst, (&nr), i, j, v, rop, a);
        }
    }
    near_free((&nr));
}
void gfx_bitblt(gfx_dc_t *dst, int32_t dx, int32_t dy, int32_t w, int32_t h,
                const gfx_surface_t *src, int32_t sx, int32_t sy, unsigned rop,
                int32_t key) {
    if (((w <= 0) || (h <= 0)))
        return;
    if ((((rop == GFX_DSTINVERT) || (rop == GFX_BLACKNESS)) ||
         (rop == GFX_WHITENESS))) { // 元を使わない
        const uint32_t mask = gfx_fmt_mask((&dst->s));
        for (int32_t y = dy; (y < (dy + h)); (y++)) {
            if (((y < dst->clip_y0) || (y >= dst->clip_y1)))
                continue;
            for (int32_t x = dx; (x < (dx + w)); (x++)) {
                if (((x < dst->clip_x0) || (x >= dst->clip_x1)))
                    continue;
                gfx_raw_set((&dst->s), x, y,
                            rop3(rop, gfx_raw_get((&dst->s), x, y), 0, mask));
            }
        }
        return;
    }
    gfx_stretch_blt(dst, dx, dy, w, h, src, sx, sy, w, h, rop, key);
}

// ---- DIB ----
static uint32_t dib_get(const uint8_t *bits, unsigned fmt, int32_t stride,
                        int32_t x, int32_t y, const uint32_t *pal,
                        unsigned npal, unsigned *alpha, bool *is_index,
                        uint32_t *index) {
    const uint8_t *row = ((bits + ((size_t)y * (size_t)stride)));
    *alpha = 255u;
    *is_index = false;
    switch (fmt) {
    case GFX_DIB_RGB888: {
        const uint8_t *p = ((row + (x * 3)));
        return (((((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8)) | p[2]));
    }
    case GFX_DIB_RGBA8888: {
        const uint8_t *p = ((row + (x * 4)));
        *alpha = p[3];
        return (((((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8)) | p[2]));
    }
    case GFX_DIB_RGB565: {
        const uint16_t v = (uint16_t)(row[(x * 2)] | (row[((x * 2) + 1)] << 8));
        const uint32_t r = ((v >> 11)), g = (((v >> 5) & 63u)), b = ((v & 31u));
        return (
            (((((r << 3) | (r >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8)) |
             ((b << 3) | (b >> 2))));
    }
    case GFX_DIB_RGB555: {
        const uint16_t v = (uint16_t)(row[(x * 2)] | (row[((x * 2) + 1)] << 8));
        const uint32_t r = (((v >> 10) & 31u)), g = (((v >> 5) & 31u)),
                       b = ((v & 31u));
        return (
            (((((r << 3) | (r >> 2)) << 16) | (((g << 3) | (g >> 2)) << 8)) |
             ((b << 3) | (b >> 2))));
    }
    case GFX_DIB_GRAY8:
        return (((uint32_t)row[x] * 0x010101u));
    case GFX_DIB_INDEX8:
    case GFX_DIB_INDEX4:
    case GFX_DIB_INDEX1: {
        uint32_t i =
            (((fmt == GFX_DIB_INDEX8)
                  ? row[x]
                  : ((fmt == GFX_DIB_INDEX4)
                         ? ((x & 1) ? (row[(x >> 1)] & 15u)
                                    : (uint32_t)(row[(x >> 1)] >> 4))
                         : (uint32_t)((row[(x >> 3)] >> (7 - (x & 7))) & 1u))));
        *index = i;
        if ((!pal)) {
            *is_index = true;
            return 0;
        }
        return (((i < npal) ? (pal[i] & 0xFFFFFFu) : 0u));
    }
    default:
        return 0;
    }
}
void gfx_draw_dib(gfx_dc_t *dst, int32_t dx, int32_t dy, int32_t dw, int32_t dh,
                  const void *bits, unsigned fmt, int32_t w, int32_t h,
                  int32_t stride, const uint32_t *palette, unsigned npal,
                  int32_t sx, int32_t sy, int32_t sw, int32_t sh,
                  unsigned rop) {
    if ((((!bits) || (w <= 0)) || (h <= 0)))
        return;
    if ((fmt == GFX_DIB_NATIVE)) { // 先の形式と同じ画素: 面として渡す
        gfx_surface_t s = dst->s;
        s.base = (uint8_t *)(uintptr_t)bits;
        s.w = w;
        s.h = h;
        s.stride = stride;
        s.alpha = NULL;
        gfx_stretch_blt(dst, dx, dy, dw, dh, (&s), sx, sy, sw, sh, rop, -1);
        return;
    }
    if (((((!dw) || (!dh)) || (!sw)) || (!sh)))
        return;
    bool mx = false, my = false;
    if ((dw < 0)) {
        dx += dw;
        dw = (-dw);
        mx = (!mx);
    }
    if ((dh < 0)) {
        dy += dh;
        dh = (-dh);
        my = (!my);
    }
    if ((sw < 0)) {
        sx += sw;
        sw = (-sw);
        mx = (!mx);
    }
    if ((sh < 0)) {
        sy += sh;
        sh = (-sh);
        my = (!my);
    }
    int32_t x0 = dx, y0 = dy, x1 = ((dx + dw)), y1 = ((dy + dh));
    if ((x0 < dst->clip_x0))
        x0 = dst->clip_x0;
    if ((y0 < dst->clip_y0))
        y0 = dst->clip_y0;
    if ((x1 > dst->clip_x1))
        x1 = dst->clip_x1;
    if ((y1 > dst->clip_y1))
        y1 = dst->clip_y1;
    if (((x0 >= x1) || (y0 >= y1)))
        return;
    near_t nr;
    near_init((&nr), (&dst->s), (uint32_t)((x1 - x0) * (y1 - y0)));
    const uint32_t mask = gfx_fmt_mask((&dst->s));
    for (int32_t j = y0; (j < y1); (j++)) {
        int32_t vy = (int32_t)((((int64_t)(j - dy) * sh) + (sh / 2)) / dh);
        if (my)
            vy = (((sh - 1) - vy));
        const int32_t syy = ((sy + vy));
        if (((syy < 0) || (syy >= h)))
            continue;
        for (int32_t i = x0; (i < x1); (i++)) {
            int32_t vx = (int32_t)((((int64_t)(i - dx) * sw) + (sw / 2)) / dw);
            if (mx)
                vx = (((sw - 1) - vx));
            const int32_t sxx = ((sx + vx));
            if (((sxx < 0) || (sxx >= w)))
                continue;
            unsigned a;
            bool is_index;
            uint32_t index = 0;
            const uint32_t rgb =
                dib_get((const uint8_t *)bits, fmt, stride, sxx, syy, palette,
                        npal, (&a), (&is_index), (&index));
            // パレットの無い番号: CLUT の先なら番号のまま、RGB555 の先なら先の面のパレットか灰色で
            uint32_t v;
            if (is_index)
                v = (((dst->s.fmt == GFX_FMT_RGB555)
                          ? gfx_from_rgb888((&dst->s),
                                            ((index & 255u) * 0x010101u))
                          : (index & mask)));
            else
                v = near_get((&nr), rgb);
            put_px(dst, (&nr), i, j, v, rop, a);
        }
    }
    near_free((&nr));
}
