// gfx の芯: 確保・DC・画素と横の並びの書き方（切り抜き・ROP・ブラシのハッチ・アンチエイリアスの混ぜ）・色（2026-11-13）
#include "gfx/gfx_int.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static void *(*g_alloc)(uint32_t);
static void (*g_free)(void *);
void gfx_set_alloc(void *(*alloc)(uint32_t bytes), void (*free_fn)(void *p)) {
    g_alloc = alloc;
    g_free = free_fn;
}
void *gfx_alloc(uint32_t bytes) {
    return ((g_alloc ? g_alloc(bytes) : malloc(bytes)));
}
void gfx_free(void *p) {
    if ((!p))
        return;
    if (g_free)
        g_free(p);
    else
        free(p);
}

// ---- DC ----
void gfx_dc_init(gfx_dc_t *dc, const gfx_surface_t *s) {
    memset(dc, 0, sizeof *dc);
    dc->s = (*s);
    dc->clip_x1 = s->w;
    dc->clip_y1 = s->h;
    dc->pen_color = gfx_fmt_mask(s);
    dc->pen_width = 1;
    dc->pen_style = GFX_PS_SOLID;
    dc->pen_cap = GFX_CAP_ROUND;
    dc->pen_join = GFX_JOIN_ROUND;
    dc->brush_color = gfx_fmt_mask(s);
    dc->brush_style = GFX_BS_SOLID;
    dc->bk_mode = GFX_BK_OPAQUE;
    dc->bk_color = 0;
    dc->rop2 = GFX_ROP2_COPY;
    dc->fill_rule = GFX_FILL_NONZERO;
    dc->m[0] = 1.0f;
    dc->m[3] = 1.0f;
    dc->text_color = gfx_fmt_mask(s);
    dc->text_alpha = 255;
    dc->text_aa_alpha = 255;
    dc->text_outline_color = 0;
    dc->text_outline_width = 0;
    dc->text_shadow_color = 0;
    dc->text_shadow_dx = 0;
    dc->text_shadow_dy = 0;
    dc->text_shadow_alpha = 0;
    dc->text_tex = NULL;
    dc->text_tex_scale = 1.0f;
    dc->text_tex_cos = 1.0f;
    dc->text_tex_sin = 0.0f;
    dc->tex_on = false;
    dc->tex_h = 0;
    dc->text_rotate = 0;
    dc->text_rot_cos = 1.0f;
    dc->text_rot_sin = 0.0f;
    dc->fill_alpha = 255;
    dc->fill_aa_alpha = 255;
}
void gfx_dc_set_surface(gfx_dc_t *dc, const gfx_surface_t *s) {
    const bool same = (((dc->s.w == s->w) && (dc->s.h == s->h)));
    dc->s = (*s);
    if ((!same)) {
        dc->clip_x0 = ((dc->clip_y0 = 0));
        dc->clip_x1 = s->w;
        dc->clip_y1 = s->h;
    }
}
void gfx_dc_release(gfx_dc_t *dc) {
    gfx_path_free(dc->path);
    gfx_path_free(dc->tmp);
    gfx_path_free(dc->tmp2);
    dc->path = ((dc->tmp = ((dc->tmp2 = NULL))));
    dc->in_path = false;
}
gfx_path_t *gfx_dc_path(gfx_dc_t *dc) {
    if ((!dc->path))
        dc->path = gfx_path_new();
    return dc->path;
}

void gfx_set_pen(gfx_dc_t *dc, uint32_t color, unsigned width, unsigned style) {
    dc->pen_color = ((color & gfx_fmt_mask((&dc->s))));
    dc->pen_width =
        (uint16_t)((width < 1u) ? 1u : ((width > 64u) ? 64u : width));
    dc->pen_style = (uint8_t)((style <= GFX_PS_NULL) ? style : GFX_PS_SOLID);
}
void gfx_set_pen_ext(gfx_dc_t *dc, unsigned cap, unsigned join) {
    dc->pen_cap = (uint8_t)((cap <= GFX_CAP_FLAT) ? cap : GFX_CAP_ROUND);
    dc->pen_join = (uint8_t)((join <= GFX_JOIN_MITER) ? join : GFX_JOIN_ROUND);
}
void gfx_set_brush(gfx_dc_t *dc, uint32_t color, unsigned style) {
    dc->brush_color = ((color & gfx_fmt_mask((&dc->s))));
    dc->brush_style =
        (uint8_t)((style <= GFX_BS_DIAGCROSS) ? style : GFX_BS_SOLID);
}
void gfx_set_bk(gfx_dc_t *dc, unsigned mode, uint32_t color) {
    dc->bk_mode = ((mode ? GFX_BK_OPAQUE : GFX_BK_TRANSPARENT));
    dc->bk_color = ((color & gfx_fmt_mask((&dc->s))));
}
void gfx_set_rop2(gfx_dc_t *dc, unsigned rop2) {
    dc->rop2 = (uint8_t)((rop2 <= GFX_ROP2_NOTCOPY) ? rop2 : GFX_ROP2_COPY);
}
void gfx_set_fill_rule(gfx_dc_t *dc, unsigned rule) {
    dc->fill_rule = ((rule ? GFX_FILL_EVENODD : GFX_FILL_NONZERO));
}
void gfx_set_aa(gfx_dc_t *dc, bool on) {
    dc->aa = on;
}
void gfx_set_text_alpha(gfx_dc_t *dc, unsigned body, unsigned aa) {
    dc->text_alpha = (uint8_t)((body > 255u) ? 255u : body);
    dc->text_aa_alpha = (uint8_t)((aa > 255u) ? 255u : aa);
}
void gfx_set_text_outline(gfx_dc_t *dc, uint32_t color, unsigned width) {
    dc->text_outline_color = ((color & gfx_fmt_mask((&dc->s)))); // ほかの色と同じく形式の幅に（監査・低）
    dc->text_outline_width = (uint8_t)((width > 16u) ? 16u : width);
}
void gfx_set_text_texture(gfx_dc_t *dc, const gfx_image_t *im,
                          unsigned scale_pct, int32_t angle_deg) {
    if ((!dc))
        return;
    if (((!im) || (scale_pct == 0u))) {
        dc->text_tex = NULL;
        return;
    }
    if ((scale_pct < 5u))
        scale_pct = 5u;
    if ((scale_pct > 800u))
        scale_pct = 800u;
    dc->text_tex = (&im->s);
    dc->text_tex_scale = ((float)scale_pct / 100.0f);
    const float rad = ((float)(angle_deg % 360) * 0.01745329252f);
    dc->text_tex_cos = cosf(rad);
    dc->text_tex_sin = sinf(rad);
}
void gfx_set_text_rotate(gfx_dc_t *dc, unsigned angle8) {
    angle8 &= 255u;
    if ((angle8 >= 240u))
        angle8 = 0; // 240..255 は 0 と同じ
    dc->text_rotate = (uint8_t)angle8;
    const float rad = ((float)angle8 * 0.02617993878f); // 2π / 240
    dc->text_rot_cos = cosf(rad);
    dc->text_rot_sin = sinf(rad);
}
void gfx_set_text_shadow(gfx_dc_t *dc, uint32_t color, int32_t dx, int32_t dy,
                         unsigned strength) {
    dc->text_shadow_color = ((color & gfx_fmt_mask((&dc->s)))); // 監査・低
    dc->text_shadow_dx = (int16_t)((dx < -64) ? -64 : ((dx > 64) ? 64 : dx));
    dc->text_shadow_dy = (int16_t)((dy < -64) ? -64 : ((dy > 64) ? 64 : dy));
    dc->text_shadow_alpha =
        (uint8_t)((strength > 255u) ? 255u : strength);
}
void gfx_set_clip(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b) {
    if (((r <= l) || (b <= t))) {
        l = 0;
        t = 0;
        r = dc->s.w;
        b = dc->s.h;
    }
    if ((l < 0))
        l = 0;
    if ((t < 0))
        t = 0;
    if ((r > dc->s.w))
        r = dc->s.w;
    if ((b > dc->s.h))
        b = dc->s.h;
    dc->clip_x0 = l;
    dc->clip_y0 = t;
    dc->clip_x1 = r;
    dc->clip_y1 = b;
}
void gfx_set_matrix(gfx_dc_t *dc, int32_t a, int32_t b, int32_t c, int32_t d,
                    int32_t e, int32_t f) {
    dc->m[0] = (((float)a / 65536.0f));
    dc->m[1] = (((float)b / 65536.0f));
    dc->m[2] = (((float)c / 65536.0f));
    dc->m[3] = (((float)d / 65536.0f));
    dc->m[4] = (((float)e / 256.0f));
    dc->m[5] = (((float)f / 256.0f));
}
void gfx_concat_matrix(gfx_dc_t *dc, int32_t a, int32_t b, int32_t c, int32_t d,
                       int32_t e, int32_t f) {
    // 新しい行列 N を今の M の前に掛ける（PostScript の concat: 点は N を通ってから M）
    const float na = (((float)a / 65536.0f)), nb = (((float)b / 65536.0f)),
                nc = (((float)c / 65536.0f)), nd = (((float)d / 65536.0f));
    const float ne = (((float)e / 256.0f)), nf = (((float)f / 256.0f));
    const float *m = dc->m;
    const float r0 = (((na * m[0]) + (nb * m[2]))),
                r1 = (((na * m[1]) + (nb * m[3])));
    const float r2 = (((nc * m[0]) + (nd * m[2]))),
                r3 = (((nc * m[1]) + (nd * m[3])));
    const float r4 = ((((ne * m[0]) + (nf * m[2])) + m[4])),
                r5 = ((((ne * m[1]) + (nf * m[3])) + m[5]));
    dc->m[0] = r0;
    dc->m[1] = r1;
    dc->m[2] = r2;
    dc->m[3] = r3;
    dc->m[4] = r4;
    dc->m[5] = r5;
}
void gfx_get_matrix(const gfx_dc_t *dc, int32_t out[6]) {
    for (unsigned i = 0; (i < 4u); (i++))
        out[i] =
            (int32_t)((dc->m[i] * 65536.0f) + ((dc->m[i] >= 0) ? 0.5f : -0.5f));
    out[4] = (int32_t)((dc->m[4] * 256.0f) + ((dc->m[4] >= 0) ? 0.5f : -0.5f));
    out[5] = (int32_t)((dc->m[5] * 256.0f) + ((dc->m[5] >= 0) ? 0.5f : -0.5f));
}
void gfx_xform(const gfx_dc_t *dc, int32_t x, int32_t y, float *ox, float *oy) {
    const float fx = (((float)x / 256.0f)), fy = (((float)y / 256.0f));
    *ox = ((((dc->m[0] * fx) + (dc->m[2] * fy)) + dc->m[4]));
    *oy = ((((dc->m[1] * fx) + (dc->m[3] * fy)) + dc->m[5]));
}

// ---- 色 ----
uint32_t gfx_fmt_mask(const gfx_surface_t *s) {
    return (((s->fmt == GFX_FMT_RGB555)
                 ? 0x7FFFu
                 : ((s->fmt == GFX_FMT_CLUT8) ? 0xFFu : 0x0Fu)));
}

static uint32_t native_to_rgb888(const gfx_surface_t *s, uint32_t v) {
    const uint32_t r = (((v >> s->r_shift) & 31u)),
                   g = (((v >> s->g_shift) & 31u)),
                   b = (((v >> s->b_shift) & 31u));
    return ((((((r << 3) | (r >> 2)) << 16) | (((g << 3) | (g >> 2)) << 8)) |
             ((b << 3) | (b >> 2))));
}
static uint32_t rgb888_to_native(const gfx_surface_t *s, uint32_t rgb) {
    const uint32_t r = (((rgb >> 19) & 31u)), g = (((rgb >> 11) & 31u)),
                   b = (((rgb >> 3) & 31u));
    return ((((r << s->r_shift) | (g << s->g_shift)) | (b << s->b_shift)));
}
uint32_t gfx_to_rgb888(const gfx_surface_t *s, uint32_t v) {
    if ((s->fmt == GFX_FMT_RGB555))
        return native_to_rgb888(s, v);
    if (((!s->palette) || (v >= s->palette_n))) {
        const uint32_t g = (((v * 255u) / gfx_fmt_mask(s)));
        return ((((g << 16) | (g << 8)) | g));
    }
    return native_to_rgb888(s, s->palette[v]);
}
uint32_t gfx_from_rgb888(const gfx_surface_t *s, uint32_t rgb) {
    if ((s->fmt == GFX_FMT_RGB555))
        return rgb888_to_native(s, rgb);
    const int32_t r = (int32_t)((rgb >> 16) & 255u),
                  g = (int32_t)((rgb >> 8) & 255u), b = (int32_t)(rgb & 255u);
    if ((!s->palette))
        return ((((uint32_t)((((r * 30) + (g * 59)) + (b * 11)) / 100) *
                  gfx_fmt_mask(s)) /
                 255u));
    uint32_t best = 0, bestd = 0xFFFFFFFFu;
    for (uint32_t i = 0; (i < s->palette_n); (i++)) {
        const uint32_t p = native_to_rgb888(s, s->palette[i]);
        const int32_t dr = ((r - (int32_t)((p >> 16) & 255u))),
                      dg = ((g - (int32_t)((p >> 8) & 255u))),
                      db = ((b - (int32_t)(p & 255u)));
        const uint32_t d =
            (uint32_t)((((dr * dr) * 3) + ((dg * dg) * 4)) + ((db * db) * 2));
        if ((d < bestd)) {
            bestd = d;
            best = i;
            if ((!d))
                break;
        }
    }
    return best;
}
uint32_t gfx_rgb(const gfx_surface_t *s, unsigned r, unsigned g, unsigned b) {
    r &= 31u;
    g &= 31u;
    b &= 31u;
    if ((s->fmt == GFX_FMT_RGB555))
        return ((((r << s->r_shift) | (g << s->g_shift)) | (b << s->b_shift)));
    return gfx_from_rgb888(
        s, (((((r << 3) | (r >> 2)) << 16) | (((g << 3) | (g >> 2)) << 8)) |
            ((b << 3) | (b >> 2))));
}

// ---- 画素 ----
uint32_t gfx_raw_get(const gfx_surface_t *s, int32_t x, int32_t y) {
    const uint8_t *row = ((s->base + ((size_t)y * (size_t)s->stride)));
    if ((s->fmt == GFX_FMT_RGB555))
        return ((const uint16_t *)(const void *)row)[x];
    if ((s->fmt == GFX_FMT_CLUT8))
        return row[x];
    const uint8_t b = row[(x >> 1)];
    return (((x & 1) ? (b & 15u) : (uint32_t)(b >> 4)));
}
void gfx_raw_set(const gfx_surface_t *s, int32_t x, int32_t y, uint32_t v) {
    uint8_t *row = ((s->base + ((size_t)y * (size_t)s->stride)));
    if ((s->fmt == GFX_FMT_RGB555)) {
        // cppcheck-suppress unreadVariable ; 描画面のメモリへの書き込み（読み手は呼び出し側）
        ((uint16_t *)(void *)row)[x] = (uint16_t)v;
        return;
    }
    if ((s->fmt == GFX_FMT_CLUT8)) {
        row[x] = (uint8_t)v;
        return;
    }
    uint8_t *p = ((row + (x >> 1)));
    *p = (((x & 1) ? (uint8_t)(((*p) & 0xF0u) | (v & 15u))
                   : (uint8_t)(((*p) & 0x0Fu) | (uint8_t)((v & 15u) << 4))));
}
uint32_t gfx_rop2(unsigned rop, uint32_t dst, uint32_t src, uint32_t mask) {
    switch (rop) {
    case GFX_ROP2_XOR:
        return (((dst ^ src) & mask));
    case GFX_ROP2_OR:
        return (((dst | src) & mask));
    case GFX_ROP2_AND:
        return (((dst & src) & mask));
    case GFX_ROP2_NOT:
        return (((~dst) & mask));
    case GFX_ROP2_NOTCOPY:
        return (((~src) & mask));
    default:
        return ((src & mask));
    }
}
void gfx_px(gfx_dc_t *dc, int32_t x, int32_t y, uint32_t c) {
    if (((((x < dc->clip_x0) || (x >= dc->clip_x1)) || (y < dc->clip_y0)) ||
         (y >= dc->clip_y1)))
        return;
    const uint32_t mask = gfx_fmt_mask((&dc->s));
    const uint32_t v =
        (((dc->rop2 == GFX_ROP2_COPY)
              ? (c & mask)
              : gfx_rop2(dc->rop2, gfx_raw_get((&dc->s), x, y), c, mask)));
    gfx_raw_set((&dc->s), x, y, v);
}
void gfx_pset(gfx_dc_t *dc, int32_t x, int32_t y, uint32_t c) {
    gfx_px(dc, x, y, c);
}
int32_t gfx_pget(const gfx_dc_t *dc, int32_t x, int32_t y) {
    if ((((uint32_t)x >= (uint32_t)dc->s.w) ||
         ((uint32_t)y >= (uint32_t)dc->s.h)))
        return -1;
    return (int32_t)gfx_raw_get((&dc->s), x, y);
}

static bool span_clip(const gfx_dc_t *dc, int32_t *x0, int32_t *x1, int32_t y) {
    if (((y < dc->clip_y0) || (y >= dc->clip_y1)))
        return false;
    if (((*x0) < dc->clip_x0))
        *x0 = dc->clip_x0;
    if (((*x1) > dc->clip_x1))
        *x1 = dc->clip_x1;
    return (((*x0) < (*x1)));
}
void gfx_span(gfx_dc_t *dc, int32_t x0, int32_t x1, int32_t y, uint32_t c) {
    if ((!span_clip(dc, (&x0), (&x1), y)))
        return;
    const gfx_surface_t *s = (&dc->s);
    const uint32_t mask = gfx_fmt_mask(s);
    c &= mask;
    if ((dc->rop2 == GFX_ROP2_COPY)) {
        uint8_t *row = ((s->base + ((size_t)y * (size_t)s->stride)));
        if ((s->fmt == GFX_FMT_RGB555)) {
            uint16_t *p = (((uint16_t *)(void *)row + x0));
            for (int32_t x = x0; (x < x1); (x++))
                *p++ = (uint16_t)c;
            return;
        }
        if ((s->fmt == GFX_FMT_CLUT8)) {
            memset((row + x0), (int)c, (size_t)(x1 - x0));
            return;
        }
        if ((x0 & 1))
            gfx_raw_set(s, (x0++), y, c);
        if (((x1 & 1) && (x1 > x0)))
            gfx_raw_set(s, (--x1), y, c);
        if ((x1 > x0))
            memset((row + (x0 >> 1)), (int)(c | (c << 4)),
                   (size_t)((x1 - x0) >> 1));
        return;
    }
    for (int32_t x = x0; (x < x1); (x++))
        gfx_raw_set(s, x, y, gfx_rop2(dc->rop2, gfx_raw_get(s, x, y), c, mask));
}

// ハッチ（8x8、面の原点にそろえる）
static bool hatch_on(unsigned style, int32_t x, int32_t y) {
    const int32_t xm = ((x & 7)), ym = ((y & 7));
    switch (style) {
    case GFX_BS_HORIZONTAL:
        return ((ym == 4));
    case GFX_BS_VERTICAL:
        return ((xm == 4));
    case GFX_BS_FDIAGONAL:
        return ((((x - y) & 7) == 0)); // ＼
    case GFX_BS_BDIAGONAL:
        return ((((x + y) & 7) == 0)); // ／
    case GFX_BS_CROSS:
        return (((ym == 4) || (xm == 4)));
    case GFX_BS_DIAGCROSS:
        return (((((x - y) & 7) == 0) || (((x + y) & 7) == 0)));
    default:
        return true;
    }
}
void gfx_brush_span(gfx_dc_t *dc, int32_t x0, int32_t x1, int32_t y) {
    if ((dc->brush_style == GFX_BS_NULL))
        return;
    if ((dc->brush_style == GFX_BS_SOLID)) {
        gfx_span(dc, x0, x1, y, dc->brush_color);
        return;
    }
    if ((!span_clip(dc, (&x0), (&x1), y)))
        return;
    for (int32_t x = x0; (x < x1); (x++)) {
        if (hatch_on(dc->brush_style, x, y))
            gfx_px(dc, x, y, dc->brush_color);
        else if ((dc->bk_mode == GFX_BK_OPAQUE))
            gfx_px(dc, x, y, dc->bk_color);
    }
}

// テクスチャの画素をバイリニアで引く（RGB555。周りは繰り返す）。
// alpha を渡すと、同じ位置の不透明度（0..255。無ければ 255）も返す。
static uint32_t tex_sample(const gfx_surface_t *s, float fx, float fy,
                           uint32_t *alpha) {
    const int32_t x0 = (int32_t)floorf(fx), y0 = (int32_t)floorf(fy);
    const uint32_t wx = (uint32_t)((fx - (float)x0) * 256.0f),
                   wy = (uint32_t)((fy - (float)y0) * 256.0f);
    int32_t xa = (x0 % s->w), xb = ((x0 + 1) % s->w);
    int32_t ya = (y0 % s->h), yb = ((y0 + 1) % s->h);
    if ((xa < 0))
        xa += s->w;
    if ((xb < 0))
        xb += s->w;
    if ((ya < 0))
        ya += s->h;
    if ((yb < 0))
        yb += s->h;
    const uint32_t c00 = gfx_raw_get(s, xa, ya),
                   c10 = gfx_raw_get(s, xb, ya),
                   c01 = gfx_raw_get(s, xa, yb),
                   c11 = gfx_raw_get(s, xb, yb);
    const uint32_t w00 = ((256u - wx) * (256u - wy)),
                   w10 = (wx * (256u - wy)), w01 = ((256u - wx) * wy),
                   w11 = (wx * wy);
    uint32_t a00 = 255u, a10 = 255u, a01 = 255u, a11 = 255u;
    if (s->alpha) {
        a00 = s->alpha[((size_t)ya * (size_t)s->w) + xa];
        a10 = s->alpha[((size_t)ya * (size_t)s->w) + xb];
        a01 = s->alpha[((size_t)yb * (size_t)s->w) + xa];
        a11 = s->alpha[((size_t)yb * (size_t)s->w) + xb];
    }
    const uint32_t asum =
        (((a00 * w00) + (a10 * w10)) + ((a01 * w01) + (a11 * w11)));
    if (alpha)
        *alpha = ((asum + 32768u) / 65536u);
    const uint8_t sh[3] = {s->r_shift, s->g_shift, s->b_shift};
    uint32_t out = 0;
    for (unsigned k = 0; (k < 3u); k++) {
        uint32_t v = 0;
        if (asum) {
            // 透明画素の RGB（黒）を色に混ぜない。α の重みで平均する。
            const uint64_t csum =
                (((uint64_t)((c00 >> sh[k]) & 31u) * a00 * w00) +
                 ((uint64_t)((c10 >> sh[k]) & 31u) * a10 * w10) +
                 ((uint64_t)((c01 >> sh[k]) & 31u) * a01 * w01) +
                 ((uint64_t)((c11 >> sh[k]) & 31u) * a11 * w11));
            v = (uint32_t)((csum + (asum / 2u)) / asum);
        }
        out |= (v << sh[k]);
    }
    return out;
}

// アンチエイリアス: RGB555 は色を覆いの割合で混ぜる（ROP が上書きのときだけ。ほかは半分より上を塗る）。CLUT は半分より上を塗る
void gfx_aa_span(gfx_dc_t *dc, int32_t x0, int32_t x1, int32_t y,
                 const uint8_t *cov, uint32_t full, unsigned color_mode,
                 uint32_t c) {
    if (((y < dc->clip_y0) || (y >= dc->clip_y1)))
        return;
    if ((!full))
        full = GFX_AA_FULL;
    const gfx_surface_t *s = (&dc->s);
    const bool blend =
        (((s->fmt == GFX_FMT_RGB555) && (dc->rop2 == GFX_ROP2_COPY)));
    const uint32_t body = dc->fill_alpha;
    const uint32_t edge = dc->fill_aa_alpha;
    for (int32_t x = x0; (x < x1); (x++)) {
        uint32_t a = cov[(x - x0)];
        // 縁の強さは部分的な覆いだけに掛ける（芯は 100% のまま）
        if (((a < full) && (edge < 255u)))
            a = (((a * edge) + 127u) / 255u);
        if ((body < 255u)) // 本体の不透明度は全体に掛ける
            a = (((a * body) + 127u) / 255u);
        if ((((!a) || (x < dc->clip_x0)) || (x >= dc->clip_x1)))
            continue;
        uint32_t col = c;
        if (((dc->tex_on) && (dc->text_tex)) &&
            ((dc->text_tex->fmt == GFX_FMT_RGB555) && (s->fmt == GFX_FMT_RGB555))) {
            const gfx_surface_t *tx = dc->text_tex;
            const float h = (float)((dc->tex_h) ? dc->tex_h : 16);
            const float cx = ((float)x + 0.5f) -
                             ((float)dc->tex_x0 + (h * 0.5f));
            const float cy = ((float)y + 0.5f) -
                             ((float)dc->tex_y0 + (h * 0.5f));
            const float u0 = (cx / h), v0 = (cy / h);
            // 文字の回転をテクスチャにも掛ける（字の向きと一緒に回る）
            const float u = ((u0 * dc->text_rot_cos) +
                             (v0 * dc->text_rot_sin));
            const float v = ((-u0 * dc->text_rot_sin) +
                             (v0 * dc->text_rot_cos));
            const float ru =
                (((u * dc->text_tex_cos) - (v * dc->text_tex_sin)) /
                 dc->text_tex_scale);
            const float rv =
                (((u * dc->text_tex_sin) + (v * dc->text_tex_cos)) /
                 dc->text_tex_scale);
            const float fx = (((ru + 0.5f) * (float)tx->w) - 0.5f);
            const float fy = (((rv + 0.5f) * (float)tx->h) - 0.5f);
            uint32_t ta = 255u;
            col = tex_sample(tx, fx, fy, (&ta));
            if ((ta < 255u)) { // 画像の α を本体の覆いに掛ける（0 = 背景）
                a = (((a * ta) + 127u) / 255u);
                if ((!a))
                    continue;
            }
        }
        if ((color_mode == 0)) { // ブラシ
            if ((dc->brush_style == GFX_BS_NULL))
                return;
            if (((dc->brush_style != GFX_BS_SOLID) &&
                 (!hatch_on(dc->brush_style, x, y)))) {
                if ((dc->bk_mode != GFX_BK_OPAQUE))
                    continue;
                col = dc->bk_color;
            } else
                col = dc->brush_color;
        }
        if (((!blend) ||
             (a >=
              full))) { // 混ぜない: 半分より上（混ぜるときは全部覆ったとき）を塗る
            if ((blend || ((a * 2u) > full))) {
                if ((color_mode == 2))
                    gfx_raw_set(s, x, y, col);
                else
                    gfx_px(dc, x, y, col);
            }
            continue;
        }
        const uint32_t d = gfx_raw_get(s, x, y);
        uint32_t out = 0;
        const uint8_t sh[3] = {s->r_shift, s->g_shift, s->b_shift};
        for (unsigned k = 0; (k < 3u); (k++)) {
            const uint32_t dv = (((d >> sh[k]) & 31u)),
                           sv = (((col >> sh[k]) & 31u));
            const uint32_t v =
                (((((dv * (full - a)) + (sv * a)) + (full / 2u)) / full));
            out |= ((v << sh[k]));
        }
        gfx_raw_set(s, x, y, out);
    }
}
