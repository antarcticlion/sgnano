// gfx の変形（2026-12-05）: 回転（90・180・270 度）・反転・切り抜き・拡大縮小・EXIF の向き。
// どれも新しい画像を作る（元はそのまま）。回転・反転・切り抜きは画素の値をそのまま写す（CLUT の番号も・α も）。
// 拡大縮小は RGB555 なら縮小は面積平均・拡大は双線形、CLUT は最近傍。
#include "gfx/gfx_int.h"

#include <string.h>

static gfx_image_t *like_new(const gfx_surface_t *src, int32_t w, int32_t h, bool alpha) {
    const unsigned fmt = (src->fmt <= GFX_FMT_CLUT4) ? src->fmt : GFX_FMT_RGB555;
    gfx_image_t *im = gfx_image_new(w, h, fmt);
    if (!im)
        return NULL;
    im->s.r_shift = src->r_shift;
    im->s.g_shift = src->g_shift;
    im->s.b_shift = src->b_shift;
    if (fmt != GFX_FMT_RGB555 && src->palette) {
        const unsigned n = (src->palette_n && src->palette_n < 256u) ? src->palette_n : 256u;
        memcpy(im->pal, src->palette, n * 2u);
        im->s.palette_n = (uint16_t)n;
    }
    if (alpha) {
        im->alpha = gfx_alloc((uint32_t)w * (uint32_t)h);
        if (!im->alpha) {
            gfx_image_free(im);
            return NULL;
        }
        im->s.alpha = im->alpha;
    }
    return im;
}

// 写し先 (dx, dy) <- 元 (sx, sy) の対応で全部の画素を写す
static gfx_image_t *remap(const gfx_surface_t *src, const uint8_t *alpha, int32_t nw, int32_t nh,
                          int op, int32_t ox, int32_t oy) {
    gfx_image_t *im = like_new(src, nw, nh, alpha != NULL);
    if (!im)
        return NULL;
    const int32_t sw = src->w, sh = src->h;
    for (int32_t y = 0; y < nh; y++)
        for (int32_t x = 0; x < nw; x++) {
            int32_t sx, sy;
            switch (op) {
            case GFX_XF_ROT90: sx = y, sy = sh - 1 - x; break;
            case GFX_XF_ROT180: sx = sw - 1 - x, sy = sh - 1 - y; break;
            case GFX_XF_ROT270: sx = sw - 1 - y, sy = x; break;
            case GFX_XF_FLIP_H: sx = sw - 1 - x, sy = y; break;
            case GFX_XF_FLIP_V: sx = x, sy = sh - 1 - y; break;
            default: sx = ox + x, sy = oy + y; break; // 切り抜き
            }
            gfx_raw_set(&im->s, x, y, gfx_raw_get(src, sx, sy));
            if (alpha)
                im->alpha[(size_t)y * (size_t)nw + (size_t)x] =
                    alpha[(size_t)sy * (size_t)sw + (size_t)sx];
        }
    return im;
}

static gfx_image_t *resize(const gfx_surface_t *src, const uint8_t *alpha, int32_t nw,
                           int32_t nh) {
    gfx_image_t *im = like_new(src, nw, nh, alpha != NULL);
    if (!im)
        return NULL;
    const int32_t sw = src->w, sh = src->h;
    if (src->fmt != GFX_FMT_RGB555) { // CLUT: 最近傍
        for (int32_t y = 0; y < nh; y++) {
            const int32_t sy = (int32_t)(((int64_t)y * 2 + 1) * sh / (nh * 2));
            for (int32_t x = 0; x < nw; x++) {
                const int32_t sx = (int32_t)(((int64_t)x * 2 + 1) * sw / (nw * 2));
                gfx_raw_set(&im->s, x, y, gfx_raw_get(src, sx, sy));
                if (alpha)
                    im->alpha[(size_t)y * (size_t)nw + (size_t)x] =
                        alpha[(size_t)sy * (size_t)sw + (size_t)sx];
            }
        }
        return im;
    }
    for (int32_t y = 0; y < nh; y++)
        for (int32_t x = 0; x < nw; x++) {
            // r, g, b は α の重みを掛けた和、a は α の重みの和（色 = r / a）、op は α の平均
            uint64_t r = 0, g = 0, b = 0, a = 0;
            uint32_t op = 255u;
            if (nw < sw || nh < sh) { // 縮小: 元の画素の面積で平均（1/4 画素の格子）
                const int32_t x0 = (int32_t)((int64_t)x * sw * 4 / nw);
                int32_t x1 = (int32_t)((int64_t)(x + 1) * sw * 4 / nw);
                const int32_t y0 = (int32_t)((int64_t)y * sh * 4 / nh);
                int32_t y1 = (int32_t)((int64_t)(y + 1) * sh * 4 / nh);
                if (x1 <= x0)
                    x1 = x0 + 1;
                if (y1 <= y0)
                    y1 = y0 + 1;
                uint32_t n = 0, asum = 0;
                for (int32_t yy = y0; yy < y1; yy++)
                    for (int32_t xx = x0; xx < x1; xx++) {
                        const int32_t sx = xx / 4 < sw ? xx / 4 : sw - 1;
                        const int32_t sy = yy / 4 < sh ? yy / 4 : sh - 1;
                        const uint32_t c = gfx_to_rgb888(src, gfx_raw_get(src, sx, sy));
                        const uint32_t al =
                            alpha ? alpha[(size_t)sy * (size_t)sw + (size_t)sx] : 255u;
                        r += ((c >> 16) & 255u) * al;
                        g += ((c >> 8) & 255u) * al;
                        b += (c & 255u) * al;
                        a += al;
                        asum += al;
                        n++;
                    }
                op = asum / n;
            } else { // 拡大: 双線形（8 ビットの重み、4 つの重みの和は 65536）
                const int32_t fx = (int32_t)(((int64_t)x * 2 + 1) * sw * 128 / nw) - 128;
                const int32_t fy = (int32_t)(((int64_t)y * 2 + 1) * sh * 128 / nh) - 128;
                const int32_t ix = fx < 0 ? 0 : fx >> 8, iy = fy < 0 ? 0 : fy >> 8;
                const uint32_t wx = fx < 0 ? 0u : (uint32_t)(fx & 255);
                const uint32_t wy = fy < 0 ? 0u : (uint32_t)(fy & 255);
                for (int k = 0; k < 4; k++) {
                    int32_t sx = ix + (k & 1), sy = iy + (k >> 1);
                    if (sx >= sw)
                        sx = sw - 1;
                    if (sy >= sh)
                        sy = sh - 1;
                    const uint32_t wgt = ((k & 1) ? wx : 256u - wx) * ((k >> 1) ? wy : 256u - wy);
                    const uint32_t c = gfx_to_rgb888(src, gfx_raw_get(src, sx, sy));
                    const uint32_t al = alpha ? alpha[(size_t)sy * (size_t)sw + (size_t)sx] : 255u;
                    const uint64_t wa = (uint64_t)wgt * al;
                    r += ((c >> 16) & 255u) * wa;
                    g += ((c >> 8) & 255u) * wa;
                    b += (c & 255u) * wa;
                    a += wa;
                }
                op = (uint32_t)((a + 32768u) >> 16);
            }
            uint32_t rr = 0, gg = 0, bb = 0;
            if (a) {
                rr = (uint32_t)((r + a / 2u) / a);
                gg = (uint32_t)((g + a / 2u) / a);
                bb = (uint32_t)((b + a / 2u) / a);
            }
            gfx_raw_set(&im->s, x, y, gfx_from_rgb888(&im->s, (rr << 16) | (gg << 8) | bb));
            if (alpha)
                im->alpha[(size_t)y * (size_t)nw + (size_t)x] = (uint8_t)(op > 255u ? 255u : op);
        }
    return im;
}

gfx_image_t *gfx_image_xform(const gfx_surface_t *src, const uint8_t *alpha, unsigned op,
                             int32_t a, int32_t b, int32_t c, int32_t d) {
    if (!src || !src->base || src->w <= 0 || src->h <= 0)
        return NULL;
    const int32_t w = src->w, h = src->h;
    switch (op) {
    case GFX_XF_ROT90:
    case GFX_XF_ROT270:
        return remap(src, alpha, h, w, (int)op, 0, 0);
    case GFX_XF_ROT180:
    case GFX_XF_FLIP_H:
    case GFX_XF_FLIP_V:
        return remap(src, alpha, w, h, (int)op, 0, 0);
    case GFX_XF_CROP:
        if (a < 0 || b < 0 || c <= 0 || d <= 0 || a + c > w || b + d > h)
            return NULL;
        return remap(src, alpha, c, d, (int)op, a, b);
    case GFX_XF_RESIZE:
        if (a <= 0 || b <= 0 || a > 4096 || b > 4096)
            return NULL;
        return resize(src, alpha, a, b);
    case GFX_XF_ORIENT: {
        // 1 = そのまま（写すだけ）、2 = 左右、3 = 180 度、4 = 上下、5 = 転置、6 = 90 度、7 = 反転の転置、8 = 270 度
        if (a == 2)
            return remap(src, alpha, w, h, GFX_XF_FLIP_H, 0, 0);
        if (a == 3)
            return remap(src, alpha, w, h, GFX_XF_ROT180, 0, 0);
        if (a == 4)
            return remap(src, alpha, w, h, GFX_XF_FLIP_V, 0, 0);
        if (a == 6)
            return remap(src, alpha, h, w, GFX_XF_ROT90, 0, 0);
        if (a == 8)
            return remap(src, alpha, h, w, GFX_XF_ROT270, 0, 0);
        if (a == 5 || a == 7) { // 回してから反転
            gfx_image_t *t = remap(src, alpha, h, w, a == 5 ? GFX_XF_ROT90 : GFX_XF_ROT270, 0, 0);
            if (!t)
                return NULL;
            gfx_image_t *r = remap(&t->s, t->alpha, h, w, GFX_XF_FLIP_H, 0, 0);
            gfx_image_free(t);
            return r;
        }
        return remap(src, alpha, w, h, GFX_XF_CROP, 0, 0);
    }
    default:
        return NULL;
    }
}
