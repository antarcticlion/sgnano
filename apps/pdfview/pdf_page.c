// PDF のページの描画（2026-12-05）: 中身のストリームの演算子を読み、パス・文字・画像を dev へ描く。
#include "pdf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

// ---- 行列（PDF の並び: [a b c d e f]、点は行ベクトル）----
typedef float mat_t[6];
static void mat_mul(mat_t r, const mat_t a, const mat_t b) { // r = a * b
    mat_t t;
    t[0] = a[0] * b[0] + a[1] * b[2];
    t[1] = a[0] * b[1] + a[1] * b[3];
    t[2] = a[2] * b[0] + a[3] * b[2];
    t[3] = a[2] * b[1] + a[3] * b[3];
    t[4] = a[4] * b[0] + a[5] * b[2] + b[4];
    t[5] = a[4] * b[1] + a[5] * b[3] + b[5];
    memcpy(r, t, sizeof t);
}
static void mat_pt(const mat_t m, float x, float y, float *ox, float *oy) {
    *ox = x * m[0] + y * m[2] + m[4];
    *oy = x * m[1] + y * m[3] + m[5];
}
static bool mat_inv(mat_t r, const mat_t m) {
    const float det = m[0] * m[3] - m[1] * m[2];
    if (fabsf(det) < 1e-12f)
        return false;
    const float id = 1.0f / det;
    r[0] = m[3] * id;
    r[1] = -m[1] * id;
    r[2] = -m[2] * id;
    r[3] = m[0] * id;
    r[4] = -(m[4] * r[0] + m[5] * r[2]);
    r[5] = -(m[4] * r[1] + m[5] * r[3]);
    return true;
}

// ---- 色空間 ----
enum { CS_GRAY, CS_RGB, CS_CMYK, CS_INDEXED, CS_SEP, CS_PATTERN, CS_LAB };
typedef struct {
    uint8_t kind, ncomp;
    uint8_t base;      // INDEXED の元（GRAY / RGB / CMYK）
    uint8_t base_n;
    int hival;
    const uint8_t *lut; // INDEXED の表（page_arena）
    float sep_c1[4];    // SEP: 1 のときの色（元の空間）、sep_base
    uint8_t sep_base, sep_bn;
} cspace_t;

typedef struct {
    mat_t ctm;
    cspace_t fcs, scs;
    float fc[4], sc[4]; // 色の値
    uint8_t frgb[3], srgb[3];
    float lw;
    int cap, join;
    int clip[4]; // l t r b（画素）
    // 文字の状態
    pdf_font_t *font;
    float fs, tc, tw, th, tl, ts;
    int tr;
} gstate_t;

#define GS_MAX 32
typedef struct {
    pdf_doc_t *d;
    const pdf_dev_t *dev;
    pdf_arena_t *a;
    gstate_t gs[GS_MAX];
    int gsp;
    mat_t tm, tlm;
    // パス（画素の座標で貯める）
    float *pp; // x, y の対
    uint8_t *pt; // 0 move 1 line 2 cubic（3 点） 3 close
    uint32_t np, npt, cap_p, cap_t;
    bool path_any;
    float pbb[4];
    int pending_clip; // 0 = 無い、1 = nonzero、2 = evenodd
    int depth;
    uint32_t ops;
    bool cancelled;
} R_t;

static gstate_t *G(R_t *r) {
    return &r->gs[r->gsp];
}

static void to_rgb(const cspace_t *cs, const float *c, uint8_t *out);

static void cs_rgb_base(uint8_t base, const float *c, uint8_t *out) {
    float v[4] = {c[0], c[1], c[2], c[3]};
    for (int i = 0; i < 4; i++)
        v[i] = v[i] < 0 ? 0 : v[i] > 1 ? 1 : v[i];
    if (base == CS_GRAY) {
        out[0] = out[1] = out[2] = (uint8_t)(v[0] * 255.0f + 0.5f);
    } else if (base == CS_RGB) {
        for (int i = 0; i < 3; i++)
            out[i] = (uint8_t)(v[i] * 255.0f + 0.5f);
    } else if (base == CS_CMYK) {
        for (int i = 0; i < 3; i++)
            out[i] = (uint8_t)(255.0f * (1.0f - v[i]) * (1.0f - v[3]) + 0.5f);
    } else if (base == CS_LAB) {
        const float L = c[0] / 100.0f;
        out[0] = out[1] = out[2] = (uint8_t)((L < 0 ? 0 : L > 1 ? 1 : L) * 255.0f);
    } else
        out[0] = out[1] = out[2] = 0;
}

static void to_rgb(const cspace_t *cs, const float *c, uint8_t *out) {
    switch (cs->kind) {
    case CS_INDEXED: {
        int i = (int)c[0];
        if (i < 0)
            i = 0;
        if (i > cs->hival)
            i = cs->hival;
        float v[4] = {0, 0, 0, 0};
        if (cs->lut)
            for (int k = 0; k < cs->base_n && k < 4; k++)
                v[k] = cs->lut[i * cs->base_n + k] / 255.0f;
        cs_rgb_base(cs->base, v, out);
        break;
    }
    case CS_SEP: {
        const float t = c[0] < 0 ? 0 : c[0] > 1 ? 1 : c[0];
        float v[4];
        for (int k = 0; k < 4; k++) {
            const float zero = (cs->sep_base == CS_GRAY || cs->sep_base == CS_RGB) ? 1.0f : 0.0f;
            v[k] = zero + (cs->sep_c1[k] - zero) * t;
        }
        cs_rgb_base(cs->sep_base, v, out);
        break;
    }
    case CS_PATTERN:
        out[0] = out[1] = out[2] = 200;
        break;
    default:
        cs_rgb_base(cs->kind, c, out);
        break;
    }
}

// 関数（Type 2 のみ。1 のときの値を c1 へ）
static bool fn_c1(R_t *r, pdf_obj_t *fn, float *c1, int n) {
    fn = pdf_resolve(r->d, fn, r->a);
    if (!fn)
        return false;
    if (fn->kind == PO_ARR) // 成分ごとの関数
        return false;
    const int ft = pdf_int(pdf_get(r->d, fn, "FunctionType", r->a), -1);
    if (ft == 2) {
        pdf_obj_t *C1 = pdf_get(r->d, fn, "C1", r->a);
        for (int k = 0; k < n && k < 4; k++)
            c1[k] = (C1 && C1->kind == PO_ARR && (uint32_t)k < C1->u.arr.n)
                        ? pdf_num(C1->u.arr.v[k], 0)
                        : (k == 0 ? 1.0f : 0.0f);
        return true;
    }
    if (ft == 3) {
        pdf_obj_t *fs = pdf_get(r->d, fn, "Functions", r->a);
        if (fs && fs->kind == PO_ARR && fs->u.arr.n)
            return fn_c1(r, fs->u.arr.v[fs->u.arr.n - 1], c1, n);
    }
    return false;
}

static uint8_t base_of(R_t *r, pdf_obj_t *o, uint8_t *n);

static void cs_parse(R_t *r, pdf_obj_t *o, cspace_t *cs, pdf_obj_t *res) {
    memset(cs, 0, sizeof *cs);
    cs->kind = CS_GRAY, cs->ncomp = 1;
    o = pdf_resolve(r->d, o, r->a);
    if (o && o->kind == PO_NAME && res) { // 資源の名前
        const char *nm = o->u.str.s;
        if (strcmp(nm, "DeviceGray") && strcmp(nm, "DeviceRGB") && strcmp(nm, "DeviceCMYK") &&
            strcmp(nm, "Pattern") && strcmp(nm, "G") && strcmp(nm, "RGB") && strcmp(nm, "CMYK") &&
            strcmp(nm, "I")) {
            pdf_obj_t *csd = pdf_get(r->d, res, "ColorSpace", r->a);
            pdf_obj_t *v = pdf_get(r->d, csd, nm, r->a);
            if (v)
                o = v;
        }
    }
    if (!o)
        return;
    if (o->kind == PO_NAME) {
        uint8_t n = 1;
        const uint8_t b = base_of(r, o, &n);
        if (pdf_is_name(o, "Pattern"))
            cs->kind = CS_PATTERN, cs->ncomp = 1;
        else
            cs->kind = b, cs->ncomp = n;
        return;
    }
    if (o->kind != PO_ARR || !o->u.arr.n)
        return;
    pdf_obj_t *fam = pdf_resolve(r->d, o->u.arr.v[0], r->a);
    if (pdf_is_name(fam, "Indexed") || pdf_is_name(fam, "I")) {
        if (o->u.arr.n < 4)
            return;
        cs->kind = CS_INDEXED, cs->ncomp = 1;
        cs->base = base_of(r, o->u.arr.v[1], &cs->base_n);
        cs->hival = pdf_int(pdf_resolve(r->d, o->u.arr.v[2], r->a), 0);
        pdf_obj_t *lut = pdf_resolve(r->d, o->u.arr.v[3], r->a);
        const uint32_t need = (uint32_t)(cs->hival + 1) * cs->base_n;
        uint8_t *t = pdf_alloc(r->a, need + 1u);
        if (!t)
            return;
        memset(t, 0, need);
        if (lut && lut->kind == PO_STR)
            memcpy(t, lut->u.str.s, lut->u.str.len < need ? lut->u.str.len : need);
        else if (lut && lut->kind == PO_STREAM) {
            uint32_t n = 0;
            uint8_t *s = pdf_stream_data(r->d, lut, &n, NULL, r->a);
            if (s) {
                memcpy(t, s, n < need ? n : need);
                free(s);
            }
        }
        cs->lut = t;
        return;
    }
    if (pdf_is_name(fam, "Separation") || pdf_is_name(fam, "DeviceN")) {
        const bool devn = pdf_is_name(fam, "DeviceN");
        pdf_obj_t *names = o->u.arr.n > 1 ? pdf_resolve(r->d, o->u.arr.v[1], r->a) : NULL;
        cs->kind = CS_SEP;
        cs->ncomp = (uint8_t)((devn && names && names->kind == PO_ARR) ? names->u.arr.n : 1);
        if (o->u.arr.n < 4)
            return;
        cs->sep_base = base_of(r, o->u.arr.v[2], &cs->sep_bn);
        if (!fn_c1(r, o->u.arr.v[3], cs->sep_c1, cs->sep_bn)) { // 分からなければ黒のインク
            cs->sep_base = CS_GRAY, cs->sep_c1[0] = 0;
        }
        return;
    }
    if (pdf_is_name(fam, "Pattern")) {
        cs->kind = CS_PATTERN;
        return;
    }
    uint8_t n = 1;
    cs->kind = base_of(r, o, &n);
    cs->ncomp = n;
}

// GRAY / RGB / CMYK / LAB とその成分の数（ICCBased・CalRGB なども）
static uint8_t base_of(R_t *r, pdf_obj_t *o, uint8_t *n) {
    o = pdf_resolve(r->d, o, r->a);
    *n = 1;
    if (!o)
        return CS_GRAY;
    if (o->kind == PO_NAME) {
        const char *s = o->u.str.s;
        if (!strcmp(s, "DeviceRGB") || !strcmp(s, "RGB") || !strcmp(s, "CalRGB"))
            return (*n = 3, CS_RGB);
        if (!strcmp(s, "DeviceCMYK") || !strcmp(s, "CMYK"))
            return (*n = 4, CS_CMYK);
        return CS_GRAY;
    }
    if (o->kind == PO_ARR && o->u.arr.n) {
        pdf_obj_t *fam = pdf_resolve(r->d, o->u.arr.v[0], r->a);
        if (pdf_is_name(fam, "ICCBased") && o->u.arr.n > 1) {
            pdf_obj_t *st = pdf_resolve(r->d, o->u.arr.v[1], r->a);
            const int N = pdf_int(pdf_get(r->d, st, "N", r->a), 3);
            if (N == 4)
                return (*n = 4, CS_CMYK);
            if (N == 1)
                return (*n = 1, CS_GRAY);
            return (*n = 3, CS_RGB);
        }
        if (pdf_is_name(fam, "CalRGB"))
            return (*n = 3, CS_RGB);
        if (pdf_is_name(fam, "CalGray"))
            return CS_GRAY;
        if (pdf_is_name(fam, "Lab"))
            return (*n = 3, CS_LAB);
        if (pdf_is_name(fam, "Indexed"))
            return CS_GRAY;
    }
    return CS_GRAY;
}

// ---- 描く先 ----
static uint16_t col(R_t *r, const uint8_t *rgb) {
    return r->dev->rgb(r->dev->u, rgb[0], rgb[1], rgb[2]);
}

static void apply_clip(R_t *r) {
    const int *c = G(r)->clip;
    r->dev->clip(r->dev->u, c[0], c[1], c[2], c[3]);
}

// ---- パス ----
static bool path_room(R_t *r, uint32_t pts, uint32_t types) {
    if (r->np + pts * 2u > r->cap_p) {
        uint32_t nc = r->cap_p ? r->cap_p * 2u : 1024u;
        while (nc < r->np + pts * 2u)
            nc *= 2u;
        float *m = realloc(r->pp, nc * sizeof *m);
        if (!m)
            return false;
        r->pp = m, r->cap_p = nc;
    }
    if (r->npt + types > r->cap_t) {
        uint32_t nc = r->cap_t ? r->cap_t * 2u : 512u;
        while (nc < r->npt + types)
            nc *= 2u;
        uint8_t *m = realloc(r->pt, nc);
        if (!m)
            return false;
        r->pt = m, r->cap_t = nc;
    }
    return true;
}
static float cur_x, cur_y, start_x, start_y; // ユーザー空間の現在の点
static void path_pt(R_t *r, float x, float y) {
    float dx, dy;
    mat_pt(G(r)->ctm, x, y, &dx, &dy);
    r->pp[r->np++] = dx;
    r->pp[r->np++] = dy;
    if (!r->path_any) {
        r->pbb[0] = r->pbb[2] = dx;
        r->pbb[1] = r->pbb[3] = dy;
        r->path_any = true;
    } else {
        if (dx < r->pbb[0]) r->pbb[0] = dx;
        if (dy < r->pbb[1]) r->pbb[1] = dy;
        if (dx > r->pbb[2]) r->pbb[2] = dx;
        if (dy > r->pbb[3]) r->pbb[3] = dy;
    }
}
static void p_move(R_t *r, float x, float y) {
    if (!path_room(r, 1, 1))
        return;
    r->pt[r->npt++] = 0;
    path_pt(r, x, y);
    cur_x = start_x = x, cur_y = start_y = y;
}
static void p_line(R_t *r, float x, float y) {
    if (!path_room(r, 1, 1))
        return;
    r->pt[r->npt++] = 1;
    path_pt(r, x, y);
    cur_x = x, cur_y = y;
}
static void p_cubic(R_t *r, float x1, float y1, float x2, float y2, float x, float y) {
    if (!path_room(r, 3, 1))
        return;
    r->pt[r->npt++] = 2;
    path_pt(r, x1, y1);
    path_pt(r, x2, y2);
    path_pt(r, x, y);
    cur_x = x, cur_y = y;
}
static void p_close(R_t *r) {
    if (!path_room(r, 0, 1))
        return;
    r->pt[r->npt++] = 3;
    cur_x = start_x, cur_y = start_y;
}
static void path_clear(R_t *r) {
    r->np = r->npt = 0;
    r->path_any = false;
}
static void path_emit(R_t *r) {
    const pdf_dev_t *dev = r->dev;
    dev->path_begin(dev->u);
    uint32_t k = 0;
    for (uint32_t i = 0; i < r->npt; i++) {
        switch (r->pt[i]) {
        case 0: dev->move_to(dev->u, r->pp[k], r->pp[k + 1]); k += 2; break;
        case 1: dev->line_to(dev->u, r->pp[k], r->pp[k + 1]); k += 2; break;
        case 2:
            dev->cubic_to(dev->u, r->pp[k], r->pp[k + 1], r->pp[k + 2], r->pp[k + 3],
                          r->pp[k + 4], r->pp[k + 5]);
            k += 6;
            break;
        default: dev->close(dev->u); break;
        }
    }
}
static float dev_scale(const mat_t m) {
    return sqrtf(fabsf(m[0] * m[3] - m[1] * m[2]));
}
static void do_paint(R_t *r, bool fill, bool stroke, bool eo) {
    if (r->npt) {
        if (fill) {
            path_emit(r);
            r->dev->fill(r->dev->u, eo, col(r, G(r)->frgb));
        }
        if (stroke) {
            path_emit(r);
            float w = G(r)->lw * dev_scale(G(r)->ctm);
            r->dev->stroke(r->dev->u, w, col(r, G(r)->srgb), G(r)->cap, G(r)->join);
        }
    }
    if (r->pending_clip && r->path_any) { // W の切り抜き（外接する長方形で）
        int *c = G(r)->clip;
        const int l = (int)floorf(r->pbb[0]), t = (int)floorf(r->pbb[1]);
        const int rr = (int)ceilf(r->pbb[2]) + 1, b = (int)ceilf(r->pbb[3]) + 1;
        if (l > c[0]) c[0] = l;
        if (t > c[1]) c[1] = t;
        if (rr < c[2]) c[2] = rr;
        if (b < c[3]) c[3] = b;
        if (c[2] <= c[0]) c[2] = c[0] + 1; // 空の切り抜き: 1 画素の何も描かない所へ
        if (c[3] <= c[1]) c[3] = c[1] + 1;
        apply_clip(r);
    }
    r->pending_clip = 0;
    path_clear(r);
}

// ---- 画像 ----
typedef struct {
    int w, h, comp; // comp: 1 / 3 / 4（CMYK）
    uint8_t *px;    // w * h * comp（8 ビット）
    bool mask;      // ImageMask（1 = 塗る）
    uint8_t *pal;   // Indexed は番号のまま持ち（comp = 1）、色はこの 256 x RGB（無ければ灰色）。
                    // RGB に広げると 3 倍の連続した置き場が要り、実機で取れず雑誌の図が抜けた（2026-12-05）
} img_t;

static void img_draw(R_t *r, const img_t *im, const uint8_t *mask_rgb,
                     const uint8_t *smask, int sw, int sh) {
    const pdf_dev_t *dev = r->dev;
    mat_t inv;
    const float *m = G(r)->ctm;
    if (!mat_inv(inv, m) || !dev->px)
        return;
    // 外接の長方形
    float xs[4], ys[4];
    mat_pt(m, 0, 0, &xs[0], &ys[0]);
    mat_pt(m, 1, 0, &xs[1], &ys[1]);
    mat_pt(m, 0, 1, &xs[2], &ys[2]);
    mat_pt(m, 1, 1, &xs[3], &ys[3]);
    float x0 = xs[0], x1 = xs[0], y0 = ys[0], y1 = ys[0];
    for (int i = 1; i < 4; i++) {
        if (xs[i] < x0) x0 = xs[i];
        if (xs[i] > x1) x1 = xs[i];
        if (ys[i] < y0) y0 = ys[i];
        if (ys[i] > y1) y1 = ys[i];
    }
    const int *c = G(r)->clip;
    int l = (int)floorf(x0), t = (int)floorf(y0), rr = (int)ceilf(x1), b = (int)ceilf(y1);
    if (l < c[0]) l = c[0];
    if (t < c[1]) t = c[1];
    if (rr > c[2]) rr = c[2];
    if (b > c[3]) b = c[3];
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (rr > dev->w) rr = dev->w;
    if (b > dev->h) b = dev->h;
    // 縮めて描くときは、元の画素の箱の平均をとる（小さい文字の画像がつぶれないように）
    const float sx = (x1 - x0) / (float)im->w, sy = (y1 - y0) / (float)im->h;
    const int box = (sx < 0.5f && sy < 0.5f && !im->mask) ? (int)(0.5f / (sx > sy ? sx : sy)) : 1;
    // 速い道: 傾きの無い画像（行と列の対応を先に表にする。1 画素ずつ逆の行列を掛けない）
    if (box == 1 && !smask && fabsf(m[1]) < 1e-6f && fabsf(m[2]) < 1e-6f && rr > l && b > t) {
        int *ixs = malloc((size_t)(rr - l) * sizeof(int));
        if (ixs) {
            for (int x = l; x < rr; x++) {
                const float u = ((float)x + 0.5f - m[4]) / m[0];
                ixs[x - l] = (u < 0 || u >= 1) ? -1 : (int)(u * (float)im->w);
                if (ixs[x - l] >= im->w)
                    ixs[x - l] = -1;
            }
            uint16_t gray[256];
            if (im->comp == 1 && !im->mask)
                for (int i = 0; i < 256; i++)
                    gray[i] = im->pal ? dev->rgb(dev->u, im->pal[i * 3], im->pal[i * 3 + 1], im->pal[i * 3 + 2])
                                      : dev->rgb(dev->u, i, i, i);
            const uint16_t mc = dev->rgb(dev->u, mask_rgb[0], mask_rgb[1], mask_rgb[2]);
            for (int y = t; y < b; y++) {
                const float v = ((float)y + 0.5f - m[5]) / m[3];
                if (v < 0 || v >= 1)
                    continue;
                const int iy = (int)((1.0f - v) * (float)im->h);
                if (iy < 0 || iy >= im->h)
                    continue;
                uint16_t *row = dev->px + (size_t)y * (size_t)dev->stride;
                const uint8_t *src = im->px + (size_t)iy * (size_t)im->w * (size_t)im->comp;
                for (int x = l; x < rr; x++) {
                    const int ix = ixs[x - l];
                    if (ix < 0)
                        continue;
                    const uint8_t *p = src + (size_t)ix * (size_t)im->comp;
                    if (im->mask) {
                        if (p[0])
                            row[x] = mc;
                    } else if (im->comp == 1)
                        row[x] = gray[p[0]];
                    else if (im->comp == 3)
                        row[x] = dev->rgb(dev->u, p[0], p[1], p[2]);
                    else
                        row[x] = dev->rgb(dev->u, (255 - p[0]) * (255 - p[3]) / 255,
                                          (255 - p[1]) * (255 - p[3]) / 255,
                                          (255 - p[2]) * (255 - p[3]) / 255);
                }
            }
            free(ixs);
            return;
        }
    }
    for (int y = t; y < b; y++) {
        uint16_t *row = dev->px + (size_t)y * (size_t)dev->stride;
        for (int x = l; x < rr; x++) {
            float u, v;
            mat_pt(inv, (float)x + 0.5f, (float)y + 0.5f, &u, &v);
            if (u < 0 || u >= 1 || v < 0 || v >= 1)
                continue;
            const int ix = (int)(u * (float)im->w), iy = (int)((1.0f - v) * (float)im->h);
            if (ix < 0 || ix >= im->w || iy < 0 || iy >= im->h)
                continue;
            if (smask) {
                const int mx = ix * sw / im->w, my = iy * sh / im->h;
                if (smask[my * sw + mx] < 128)
                    continue;
            }
            uint8_t rgb[3];
            if (im->mask) {
                if (!im->px[(size_t)iy * (size_t)im->w + (size_t)ix])
                    continue;
                memcpy(rgb, mask_rgb, 3);
            } else if (box > 1) {
                unsigned acc[4] = {0, 0, 0, 0}, cnt = 0;
                for (int yy = iy; yy < iy + box && yy < im->h; yy++)
                    for (int xx = ix; xx < ix + box && xx < im->w; xx++) {
                        const uint8_t *p = im->px + ((size_t)yy * (size_t)im->w + (size_t)xx) * (size_t)im->comp;
                        if (im->pal) { // 番号ではなく色で平均する
                            for (int k = 0; k < 3; k++)
                                acc[k] += im->pal[p[0] * 3 + k];
                        } else
                            for (int k = 0; k < im->comp; k++)
                                acc[k] += p[k];
                        cnt++;
                    }
                uint8_t p2[4];
                for (int k = 0; k < 4; k++)
                    p2[k] = (uint8_t)(acc[k] / cnt);
                if (im->pal)
                    memcpy(rgb, p2, 3);
                else if (im->comp == 1)
                    rgb[0] = rgb[1] = rgb[2] = p2[0];
                else if (im->comp == 3)
                    memcpy(rgb, p2, 3);
                else
                    for (int k = 0; k < 3; k++)
                        rgb[k] = (uint8_t)((255 - p2[k]) * (255 - p2[3]) / 255);
            } else {
                const uint8_t *p = im->px + ((size_t)iy * (size_t)im->w + (size_t)ix) * (size_t)im->comp;
                if (im->pal)
                    memcpy(rgb, im->pal + p[0] * 3, 3);
                else if (im->comp == 1)
                    rgb[0] = rgb[1] = rgb[2] = p[0];
                else if (im->comp == 3)
                    memcpy(rgb, p, 3);
                else
                    for (int k = 0; k < 3; k++)
                        rgb[k] = (uint8_t)((255 - p[k]) * (255 - p[3]) / 255);
            }
            row[x] = dev->rgb(dev->u, rgb[0], rgb[1], rgb[2]);
        }
    }
}

// 画像の辞書とデータから 8 ビットの画素へ
static bool img_decode(R_t *r, pdf_obj_t *dict, uint8_t *data, uint32_t len, bool dct,
                       pdf_obj_t *res, img_t *out) {
    memset(out, 0, sizeof *out);
    pdf_doc_t *d = r->d;
    const int w = pdf_int(pdf_get(d, dict, "Width", r->a), pdf_int(pdf_get(d, dict, "W", r->a), 0));
    const int h = pdf_int(pdf_get(d, dict, "Height", r->a), pdf_int(pdf_get(d, dict, "H", r->a), 0));
    if (w <= 0 || h <= 0 || (int64_t)w * h > 16000000)
        return false;
    pdf_obj_t *im = pdf_get(d, dict, "ImageMask", r->a);
    if (!im)
        im = pdf_get(d, dict, "IM", r->a);
    const bool mask = im && im->kind == PO_BOOL && im->u.b;
    if (dct) {
        int x, y, n;
        stbi_uc *p = stbi_load_from_memory(data, (int)len, &x, &y, &n, 0);
        if (!p)
            return false;
        out->w = x, out->h = y, out->comp = n == 2 ? 1 : n;
        if (n == 2) { // 灰と α
            for (int i = 0; i < x * y; i++)
                p[i] = p[i * 2];
        }
        if (n == 4) { // Adobe の CMYK の JPEG は反転している
            for (int i = 0; i < x * y * 4; i++)
                p[i] = (uint8_t)(255 - p[i]);
        }
        out->px = p;
        return true;
    }
    int bpc = pdf_int(pdf_get(d, dict, "BitsPerComponent", r->a), pdf_int(pdf_get(d, dict, "BPC", r->a), mask ? 1 : 8));
    if (mask)
        bpc = 1;
    cspace_t cs;
    pdf_obj_t *cso = pdf_get(d, dict, "ColorSpace", r->a);
    if (!cso)
        cso = pdf_get(d, dict, "CS", r->a);
    cs_parse(r, cso, &cs, res);
    const int nc = mask ? 1 : cs.ncomp;
    const uint32_t row = (uint32_t)((w * nc * bpc + 7) / 8);
    if (len < row * (uint32_t)h)
        h > 0 ? (void)0 : (void)0;
    pdf_obj_t *dec = pdf_get(d, dict, "Decode", r->a);
    if (!dec)
        dec = pdf_get(d, dict, "D", r->a);
    bool invert = false;
    if (dec && dec->kind == PO_ARR && dec->u.arr.n >= 2 &&
        pdf_num(dec->u.arr.v[0], 0) > pdf_num(dec->u.arr.v[1], 1))
        invert = true;
    const bool idx = !mask && cs.kind == CS_INDEXED && bpc <= 8 && !invert;
    const int oc = (mask || idx) ? 1 : (cs.kind == CS_GRAY ? 1 : 3);
    uint8_t *px = malloc((size_t)w * (size_t)h * (size_t)oc);
    if (px && idx) { // Indexed: 番号のまま、色の表を添える
        uint8_t *pal = malloc(256u * 3u);
        if (!pal) {
            free(px);
            return false;
        }
        for (int i = 0; i < 256; i++) {
            const float c[4] = {(float)i, 0, 0, 0};
            to_rgb(&cs, c, pal + i * 3);
        }
        const int maxv = (1 << bpc) - 1;
        for (int y = 0; y < h; y++) {
            const uint8_t *src = data + (size_t)y * row;
            uint8_t *o = px + (size_t)y * (size_t)w;
            if ((uint32_t)(y + 1) * row > len) {
                memset(o, 0, (size_t)w);
                continue;
            }
            if (bpc == 8)
                memcpy(o, src, (size_t)w);
            else
                for (int x = 0; x < w; x++) {
                    const int bit = x * bpc;
                    o[x] = (uint8_t)((src[bit >> 3] >> (8 - bpc - (bit & 7))) & maxv);
                }
        }
        out->w = w, out->h = h, out->comp = 1, out->px = px, out->mask = false, out->pal = pal;
        return true;
    }
    if (!px)
        return false;
    // 速い道: 8 ビットの灰色・RGB はそのまま写す
    if (!mask && bpc == 8 && !invert && (cs.kind == CS_GRAY || cs.kind == CS_RGB)) {
        for (int y = 0; y < h; y++) {
            uint8_t *o = px + (size_t)y * (size_t)w * (size_t)oc;
            if ((uint32_t)(y + 1) * row <= len)
                memcpy(o, data + (size_t)y * row, (size_t)w * (size_t)oc);
            else
                memset(o, 0, (size_t)w * (size_t)oc);
        }
        out->w = w, out->h = h, out->comp = oc, out->px = px, out->mask = false;
        return true;
    }
    const int maxv = (1 << bpc) - 1;
    for (int y = 0; y < h; y++) {
        const uint8_t *src = data + (size_t)y * row;
        const bool have = (uint32_t)(y + 1) * row <= len;
        for (int x = 0; x < w; x++) {
            float c[4] = {0, 0, 0, 0};
            for (int k = 0; k < nc && k < 4; k++) {
                int v = 0;
                if (have) {
                    const int bit = (x * nc + k) * bpc;
                    if (bpc == 8)
                        v = src[bit >> 3];
                    else if (bpc == 16)
                        v = src[bit >> 3];
                    else
                        v = (src[bit >> 3] >> (8 - bpc - (bit & 7))) & maxv;
                }
                const int mv = (bpc == 16) ? 255 : maxv;
                float f = (float)v / (float)mv;
                if (invert)
                    f = 1.0f - f;
                c[k] = (cs.kind == CS_INDEXED && !mask) ? (float)v : f;
            }
            uint8_t *o = px + ((size_t)y * (size_t)w + (size_t)x) * (size_t)oc;
            if (mask) {
                o[0] = (c[0] < 0.5f) ? 1 : 0; // 0 のビットが塗る（Decode [1 0] で逆）
            } else if (oc == 1) {
                o[0] = (uint8_t)(c[0] * 255.0f + 0.5f);
            } else {
                to_rgb(&cs, c, o);
            }
        }
    }
    out->w = w, out->h = h, out->comp = oc, out->px = px, out->mask = mask;
    return true;
}

static void do_image(R_t *r, pdf_obj_t *stm, pdf_obj_t *res) {
    uint32_t len = 0;
    bool dct = false;
    uint8_t *data = pdf_stream_data(r->d, stm, &len, &dct, r->a);
    if (!data)
        return;
    img_t im;
    pdf_dev_t *dv = (pdf_dev_t *)r->dev;
    const uint32_t t0 = dv->now_us ? dv->now_us() : 0;
    const bool ok = img_decode(r, stm, data, len, dct, res, &im);
    const uint32_t t1 = dv->now_us ? dv->now_us() : 0;
    dv->t_img_dec += t1 - t0;
    dv->n_img++;
    free(data);
    if (!ok)
        return;
    // SMask（柔らかいマスク。半分より薄い所は描かない）
    uint8_t *sm = NULL;
    int sw = 0, sh = 0;
    pdf_obj_t *smo = pdf_get(r->d, stm, "SMask", r->a);
    if (smo && smo->kind == PO_STREAM) {
        uint32_t sl = 0;
        bool sd = false;
        uint8_t *s = pdf_stream_data(r->d, smo, &sl, &sd, r->a);
        if (s) {
            img_t mi;
            if (img_decode(r, smo, s, sl, sd, res, &mi) && mi.comp == 1)
                sm = mi.px, sw = mi.w, sh = mi.h;
            else if (mi.px)
                free(mi.px);
            free(mi.pal);
            free(s);
        }
    }
    const uint32_t t2 = dv->now_us ? dv->now_us() : 0;
    img_draw(r, &im, G(r)->frgb, sm, sw, sh);
    if (dv->now_us)
        dv->t_img_draw += dv->now_us() - t2;
    free(sm);
    free(im.px);
    free(im.pal);
}

// ---- 文字 ----
static void text_show(R_t *r, const uint8_t *s, uint32_t n) {
    gstate_t *g = G(r);
    pdf_font_t *f = g->font;
    if (!f)
        return;
    const bool vert = pdf_font_vertical(f);
    uint32_t i = 0;
    while (i < n) {
        uint32_t code = 0;
        const uint32_t k = pdf_font_next(f, s + i, n - i, &code);
        if (!k)
            break;
        i += k;
        const float w0 = pdf_font_width(f, code) / 1000.0f;
        // 字の行列 = [fs*th 0 0 fs 0 ts] * Tm * CTM
        mat_t trm = {g->fs * g->th, 0, 0, g->fs, 0, g->ts}, m;
        mat_mul(m, trm, r->tm);
        if (vert) { // 縦: 字の原点を (w/2, 880) ずらす
            mat_t sh = {1, 0, 0, 1, -w0 * 0.5f * g->fs * g->th, -0.88f * g->fs};
            mat_t t2;
            mat_mul(t2, sh, r->tm);
            mat_mul(m, trm, t2);
            memcpy(trm, (mat_t){g->fs * g->th, 0, 0, g->fs, 0, g->ts}, sizeof trm);
            mat_mul(m, trm, t2);
        }
        mat_t dm;
        mat_mul(dm, m, g->ctm);
        const float s1000[6] = {dm[0] / 1000.0f, dm[1] / 1000.0f, dm[2] / 1000.0f,
                                dm[3] / 1000.0f, dm[4], dm[5]};
        if (g->tr != 3 && g->tr != 7) {
            bool drawn = false;
            if (pdf_font_embedded(f)) {
                drawn = pdf_font_glyph(f, code, s1000, r->dev);
                if (drawn) {
                    const uint8_t *c = (g->tr == 1 || g->tr == 5) ? g->srgb : g->frgb;
                    r->dev->fill(r->dev->u, false, col(r, c));
                }
            }
            if (!drawn && r->dev->text) {
                const uint32_t u = pdf_font_unicode(f, code);
                if (u > 32) {
                    char utf[4];
                    uint32_t ul = 0;
                    if (u < 0x80)
                        utf[ul++] = (char)u;
                    else if (u < 0x800)
                        utf[ul++] = (char)(0xC0 | u >> 6), utf[ul++] = (char)(0x80 | (u & 63));
                    else
                        utf[ul++] = (char)(0xE0 | u >> 12),
                        utf[ul++] = (char)(0x80 | ((u >> 6) & 63)),
                        utf[ul++] = (char)(0x80 | (u & 63));
                    const float size = sqrtf(dm[2] * dm[2] + dm[3] * dm[3]);
                    r->dev->text(r->dev->u, dm[4], dm[5], size, utf, ul, col(r, g->frgb));
                }
            }
        }
        // 送り
        if (vert) {
            const float ty = -(1.0f * g->fs + g->tc + ((k == 1 && code == 32) ? g->tw : 0));
            mat_t t = {1, 0, 0, 1, 0, ty};
            mat_mul(r->tm, t, r->tm);
        } else {
            const float tx = (w0 * g->fs + g->tc + ((k == 1 && code == 32) ? g->tw : 0)) * g->th;
            mat_t t = {1, 0, 0, 1, tx, 0};
            mat_mul(r->tm, t, r->tm);
        }
    }
}

// ---- 中身の実行 ----
static void run_content(R_t *r, const uint8_t *s, uint32_t n, pdf_obj_t *res);

static void do_xobject(R_t *r, const char *name, pdf_obj_t *res) {
    pdf_obj_t *xd = pdf_get(r->d, res, "XObject", r->a);
    pdf_obj_t *x = pdf_get(r->d, xd, name, r->a);
    if (!x || x->kind != PO_STREAM)
        return;
    pdf_obj_t *st = pdf_get(r->d, x, "Subtype", r->a);
    if (pdf_is_name(st, "Image")) {
        do_image(r, x, res);
        return;
    }
    if (!pdf_is_name(st, "Form") || r->depth >= 12)
        return;
    uint32_t len = 0;
    uint8_t *data = pdf_stream_data(r->d, x, &len, NULL, r->a);
    if (!data)
        return;
    if (r->gsp + 1 < GS_MAX) {
        r->gs[r->gsp + 1] = r->gs[r->gsp];
        r->gsp++;
        pdf_obj_t *mo = pdf_get(r->d, x, "Matrix", r->a);
        if (mo && mo->kind == PO_ARR && mo->u.arr.n >= 6) {
            mat_t fm;
            for (int i = 0; i < 6; i++)
                fm[i] = pdf_num(pdf_resolve(r->d, mo->u.arr.v[i], r->a), (i == 0 || i == 3) ? 1.0f : 0.0f);
            mat_mul(G(r)->ctm, fm, G(r)->ctm);
        }
        pdf_obj_t *bb = pdf_get(r->d, x, "BBox", r->a);
        if (bb && bb->kind == PO_ARR && bb->u.arr.n >= 4) {
            const float x0 = pdf_num(bb->u.arr.v[0], 0), y0 = pdf_num(bb->u.arr.v[1], 0);
            const float x1 = pdf_num(bb->u.arr.v[2], 0), y1 = pdf_num(bb->u.arr.v[3], 0);
            path_clear(r);
            p_move(r, x0, y0), p_line(r, x1, y0), p_line(r, x1, y1), p_line(r, x0, y1), p_close(r);
            path_clear(r); // 点の外接だけ使う
            r->pending_clip = 1;
            // path_any と pbb は path_clear で消えるので、もう一度
            p_move(r, x0, y0), p_line(r, x1, y0), p_line(r, x1, y1), p_line(r, x0, y1);
            r->npt = r->np = 0; // 描かずに切り抜きだけ
            do_paint(r, false, false, false);
        }
        pdf_obj_t *fres = pdf_get(r->d, x, "Resources", r->a);
        r->depth++;
        run_content(r, data, len, fres ? fres : res);
        r->depth--;
        r->gsp--;
        apply_clip(r);
    }
    free(data);
}

static void set_color(R_t *r, bool stroke, pdf_obj_t **st, int n, pdf_obj_t *res) {
    gstate_t *g = G(r);
    cspace_t *cs = stroke ? &g->scs : &g->fcs;
    float *c = stroke ? g->sc : g->fc;
    uint8_t *rgb = stroke ? g->srgb : g->frgb;
    if (cs->kind == CS_PATTERN) {
        // パターン: 影付け（Shading）の 1 の色を近い色として使う
        pdf_obj_t *nm = n ? st[n - 1] : NULL;
        rgb[0] = rgb[1] = rgb[2] = 200;
        if (nm && nm->kind == PO_NAME) {
            pdf_obj_t *pd = pdf_get(r->d, res, "Pattern", r->a);
            pdf_obj_t *pat = pdf_get(r->d, pd, nm->u.str.s, r->a);
            pdf_obj_t *sh = pdf_get(r->d, pat, "Shading", r->a);
            if (sh) {
                cspace_t scs;
                cs_parse(r, pdf_get(r->d, sh, "ColorSpace", r->a), &scs, res);
                float c1[4] = {0.8f, 0.8f, 0.8f, 0};
                if (fn_c1(r, pdf_get_raw(sh, "Function"), c1, scs.ncomp))
                    to_rgb(&scs, c1, rgb);
            } else if (n > 1) { // 色のある模様
                for (int i = 0; i < n - 1 && i < 4; i++)
                    c[i] = pdf_num(st[i], 0);
                rgb[0] = rgb[1] = rgb[2] = (uint8_t)(c[0] * 255);
            }
        }
        return;
    }
    for (int i = 0; i < 4; i++)
        c[i] = (i < n) ? pdf_num(st[i], 0) : 0;
    to_rgb(cs, c, rgb);
}

static void op_shading(R_t *r, const char *name, pdf_obj_t *res) {
    // 影付けは、切り抜きの中を 1 の色で塗る（近い色）
    pdf_obj_t *sd = pdf_get(r->d, res, "Shading", r->a);
    pdf_obj_t *sh = pdf_get(r->d, sd, name, r->a);
    if (!sh)
        return;
    cspace_t scs;
    cs_parse(r, pdf_get(r->d, sh, "ColorSpace", r->a), &scs, res);
    float c1[4] = {0.8f, 0.8f, 0.8f, 0};
    uint8_t rgb[3] = {200, 200, 200};
    if (fn_c1(r, pdf_get_raw(sh, "Function"), c1, scs.ncomp))
        to_rgb(&scs, c1, rgb);
    const int *c = G(r)->clip;
    const pdf_dev_t *dev = r->dev;
    dev->path_begin(dev->u);
    dev->move_to(dev->u, (float)c[0], (float)c[1]);
    dev->line_to(dev->u, (float)c[2], (float)c[1]);
    dev->line_to(dev->u, (float)c[2], (float)c[3]);
    dev->line_to(dev->u, (float)c[0], (float)c[3]);
    dev->close(dev->u);
    dev->fill(dev->u, false, col(r, rgb));
}

static void inline_image(R_t *r, pdf_lex_t *L, pdf_obj_t *res) {
    // BI <辞書の中身> ID <データ> EI
    pdf_obj_t *keys[32], *vals[32];
    int n = 0;
    for (;;) {
        pdf_obj_t *k = pdf_parse_obj(r->d, L, r->a, true);
        if (!k)
            return;
        if (k->kind == PO_OP && !strcmp(k->u.str.s, "ID"))
            break;
        pdf_obj_t *v = pdf_parse_obj(r->d, L, r->a, true);
        if (!v)
            return;
        if (k->kind == PO_NAME && n < 32)
            keys[n] = k, vals[n] = v, n++;
    }
    if (L->p < L->end)
        L->p++; // ID の後ろの空白 1 つ
    const uint8_t *data = L->p;
    // EI を探す（前後が空白）
    const uint8_t *q = data;
    while (q + 2 <= L->end) {
        if (q[0] == 'E' && q[1] == 'I' && (q == data || q[-1] <= 32) &&
            (q + 2 == L->end || q[2] <= 32))
            break;
        q++;
    }
    pdf_obj_t *dict = pdf_alloc(r->a, sizeof *dict);
    pdf_obj_t *stm = pdf_alloc(r->a, sizeof *stm);
    if (!dict || !stm)
        return;
    memset(dict, 0, sizeof *dict);
    memset(stm, 0, sizeof *stm);
    dict->kind = PO_DICT;
    dict->u.dict.k = pdf_alloc(r->a, (n ? n : 1) * sizeof(pdf_obj_t *));
    dict->u.dict.v = pdf_alloc(r->a, (n ? n : 1) * sizeof(pdf_obj_t *));
    if (!dict->u.dict.k || !dict->u.dict.v)
        return;
    for (int i = 0; i < n; i++)
        dict->u.dict.k[i] = keys[i], dict->u.dict.v[i] = vals[i];
    dict->u.dict.n = (uint32_t)n;
    stm->kind = PO_STREAM;
    stm->u.stm.dict = dict;
    stm->u.stm.mem = data;
    uint32_t len = (uint32_t)(q - data);
    while (len && data[len - 1] <= 32)
        len--;
    stm->u.stm.len = len;
    L->p = (q + 2 <= L->end) ? q + 2 : L->end;
    do_image(r, stm, res);
}

#define OPS_MAX 64
static void run_content(R_t *r, const uint8_t *s, uint32_t n, pdf_obj_t *res) {
    pdf_lex_t L = {s, s + n, s};
    pdf_obj_t *st[OPS_MAX];
    int sp = 0;
    pdf_mark_t m = pdf_arena_mark(r->a);
    const int base_gsp = r->gsp;
    while (!r->cancelled) {
        pdf_obj_t *o = pdf_parse_obj(r->d, &L, r->a, true);
        if (!o)
            break;
        if (o->kind != PO_OP) {
            if (sp < OPS_MAX)
                st[sp++] = o;
            continue;
        }
        const char *op = o->u.str.s;
        gstate_t *g = G(r);
        float a[6];
        for (int i = 0; i < 6; i++)
            a[i] = (sp > i) ? pdf_num(st[sp - 1 - i], 0) : 0;
        // a[0] が最後の引数。頭からの値は ARG(i)
#define ARG(i) ((sp >= (i) + 1) ? pdf_num(st[(i)], 0) : 0.0f)
        switch (op[0]) {
        case 'q':
            if (!op[1] && r->gsp + 1 < GS_MAX) {
                r->gs[r->gsp + 1] = r->gs[r->gsp];
                r->gsp++;
            }
            break;
        case 'Q':
            if (!op[1] && r->gsp > base_gsp) {
                r->gsp--;
                apply_clip(r);
            }
            break;
        case 'c':
            if (!strcmp(op, "cm") && sp >= 6) {
                mat_t cm = {ARG(sp - 6), ARG(sp - 5), ARG(sp - 4), ARG(sp - 3), ARG(sp - 2), ARG(sp - 1)};
                mat_mul(g->ctm, cm, g->ctm);
            } else if (!op[1] && sp >= 6)
                p_cubic(r, ARG(0), ARG(1), ARG(2), ARG(3), ARG(4), ARG(5));
            else if (!strcmp(op, "cs") && sp) {
                cs_parse(r, st[sp - 1], &g->fcs, res);
                memset(g->fc, 0, sizeof g->fc);
                if (g->fcs.kind == CS_CMYK) g->fc[3] = 1;
                to_rgb(&g->fcs, g->fc, g->frgb);
            }
            break;
        case 'm':
            if (!op[1] && sp >= 2)
                p_move(r, ARG(sp - 2), ARG(sp - 1));
            break;
        case 'l':
            if (!op[1] && sp >= 2)
                p_line(r, ARG(sp - 2), ARG(sp - 1));
            break;
        case 'v':
            if (!op[1] && sp >= 4)
                p_cubic(r, cur_x, cur_y, ARG(0), ARG(1), ARG(2), ARG(3));
            break;
        case 'y':
            if (!op[1] && sp >= 4)
                p_cubic(r, ARG(0), ARG(1), ARG(2), ARG(3), ARG(2), ARG(3));
            break;
        case 'h':
            if (!op[1])
                p_close(r);
            break;
        case 'r':
            if (!strcmp(op, "re") && sp >= 4) {
                const float x = ARG(sp - 4), y = ARG(sp - 3), w = ARG(sp - 2), hh = ARG(sp - 1);
                p_move(r, x, y), p_line(r, x + w, y), p_line(r, x + w, y + hh), p_line(r, x, y + hh), p_close(r);
            } else if (!strcmp(op, "rg") && sp >= 3) {
                g->fcs.kind = CS_RGB, g->fcs.ncomp = 3;
                set_color(r, false, st + sp - 3, 3, res);
            } else if (!strcmp(op, "re")) {
            }
            break;
        case 'R':
            if (!strcmp(op, "RG") && sp >= 3) {
                g->scs.kind = CS_RGB, g->scs.ncomp = 3;
                set_color(r, true, st + sp - 3, 3, res);
            }
            break;
        case 'g':
            if (!op[1] && sp >= 1) {
                g->fcs.kind = CS_GRAY, g->fcs.ncomp = 1;
                set_color(r, false, st + sp - 1, 1, res);
            } else if (!strcmp(op, "gs") && sp) { // ExtGState（線の太さなど）
                pdf_obj_t *ed = pdf_get(r->d, res, "ExtGState", r->a);
                pdf_obj_t *e = pdf_get(r->d, ed, st[sp - 1]->kind == PO_NAME ? st[sp - 1]->u.str.s : "", r->a);
                if (e) {
                    pdf_obj_t *lw = pdf_get(r->d, e, "LW", r->a);
                    if (lw)
                        g->lw = pdf_num(lw, g->lw);
                    pdf_obj_t *fnt = pdf_get(r->d, e, "Font", r->a);
                    if (fnt && fnt->kind == PO_ARR && fnt->u.arr.n >= 2) {
                        g->font = pdf_font_get(r->d, fnt->u.arr.v[0]);
                        g->fs = pdf_num(pdf_resolve(r->d, fnt->u.arr.v[1], r->a), g->fs);
                    }
                }
            }
            break;
        case 'G':
            if (!op[1] && sp >= 1) {
                g->scs.kind = CS_GRAY, g->scs.ncomp = 1;
                set_color(r, true, st + sp - 1, 1, res);
            }
            break;
        case 'k':
            if (!op[1] && sp >= 4) {
                g->fcs.kind = CS_CMYK, g->fcs.ncomp = 4;
                set_color(r, false, st + sp - 4, 4, res);
            }
            break;
        case 'K':
            if (!op[1] && sp >= 4) {
                g->scs.kind = CS_CMYK, g->scs.ncomp = 4;
                set_color(r, true, st + sp - 4, 4, res);
            }
            break;
        case 's':
            if (!op[1]) {
                p_close(r);
                do_paint(r, false, true, false);
            } else if (!strcmp(op, "sc") || !strcmp(op, "scn"))
                set_color(r, false, st, sp, res);
            else if (!strcmp(op, "sh") && sp && st[sp - 1]->kind == PO_NAME)
                op_shading(r, st[sp - 1]->u.str.s, res);
            break;
        case 'S':
            if (!op[1])
                do_paint(r, false, true, false);
            else if (!strcmp(op, "SC") || !strcmp(op, "SCN"))
                set_color(r, true, st, sp, res);
            break;
        case 'C':
            if (!strcmp(op, "CS") && sp) {
                cs_parse(r, st[sp - 1], &g->scs, res);
                memset(g->sc, 0, sizeof g->sc);
                if (g->scs.kind == CS_CMYK) g->sc[3] = 1;
                to_rgb(&g->scs, g->sc, g->srgb);
            }
            break;
        case 'f':
        case 'F':
            do_paint(r, true, false, op[1] == '*');
            break;
        case 'B':
            if (!strcmp(op, "BT")) {
                memcpy(r->tm, (mat_t){1, 0, 0, 1, 0, 0}, sizeof r->tm);
                memcpy(r->tlm, r->tm, sizeof r->tm);
            } else if (!strcmp(op, "BI")) {
                inline_image(r, &L, res);
            } else if (!op[1] || !strcmp(op, "B*"))
                do_paint(r, true, true, op[1] == '*');
            break;
        case 'b':
            if (!op[1] || !strcmp(op, "b*")) {
                p_close(r);
                do_paint(r, true, true, op[1] == '*');
            }
            break;
        case 'n':
            if (!op[1])
                do_paint(r, false, false, false);
            break;
        case 'W':
            if (!op[1])
                r->pending_clip = 1;
            else if (!strcmp(op, "W*"))
                r->pending_clip = 2;
            break;
        case 'w':
            if (!op[1] && sp)
                g->lw = a[0];
            break;
        case 'J':
            if (!op[1] && sp)
                g->cap = (int)a[0];
            break;
        case 'j':
            if (!op[1] && sp)
                g->join = (int)a[0];
            break;
        case 'T':
            switch (op[1]) {
            case 'f':
                if (sp >= 2 && st[sp - 2]->kind == PO_NAME) {
                    pdf_obj_t *fd = pdf_get(r->d, res, "Font", r->a);
                    pdf_obj_t *ref = pdf_get_raw(fd, st[sp - 2]->u.str.s);
                    if (ref && ref->kind != PO_REF) {
                        // 直に書かれたフォントの辞書は文書の置き場へ写せないので、その場の物を使う
                    }
                    g->font = ref ? pdf_font_get(r->d, ref) : NULL;
                    g->fs = a[0];
                }
                break;
            case 'd':
            case 'D':
                if (sp >= 2) {
                    mat_t t = {1, 0, 0, 1, ARG(sp - 2), ARG(sp - 1)};
                    mat_mul(r->tlm, t, r->tlm);
                    memcpy(r->tm, r->tlm, sizeof r->tm);
                    if (op[1] == 'D')
                        g->tl = -ARG(sp - 1);
                }
                break;
            case 'm':
                if (sp >= 6) {
                    mat_t t = {ARG(sp - 6), ARG(sp - 5), ARG(sp - 4), ARG(sp - 3), ARG(sp - 2), ARG(sp - 1)};
                    memcpy(r->tlm, t, sizeof t);
                    memcpy(r->tm, t, sizeof t);
                }
                break;
            case '*': {
                mat_t t = {1, 0, 0, 1, 0, -g->tl};
                mat_mul(r->tlm, t, r->tlm);
                memcpy(r->tm, r->tlm, sizeof r->tm);
                break;
            }
            case 'c': if (sp) g->tc = a[0]; break;
            case 'w': if (sp) g->tw = a[0]; break;
            case 'z': if (sp) g->th = a[0] / 100.0f; break;
            case 'L': if (sp) g->tl = a[0]; break;
            case 's': if (sp) g->ts = a[0]; break;
            case 'r': if (sp) g->tr = (int)a[0]; break;
            case 'j':
                if (sp && st[sp - 1]->kind == PO_STR)
                    text_show(r, (const uint8_t *)st[sp - 1]->u.str.s, st[sp - 1]->u.str.len);
                break;
            case 'J':
                if (sp && st[sp - 1]->kind == PO_ARR) {
                    pdf_obj_t *arr = st[sp - 1];
                    for (uint32_t i = 0; i < arr->u.arr.n; i++) {
                        pdf_obj_t *e = arr->u.arr.v[i];
                        if (e->kind == PO_STR)
                            text_show(r, (const uint8_t *)e->u.str.s, e->u.str.len);
                        else {
                            const float adj = -pdf_num(e, 0) / 1000.0f * g->fs;
                            mat_t t = {1, 0, 0, 1, 0, 0};
                            if (g->font && pdf_font_vertical(g->font))
                                t[5] = -adj;
                            else
                                t[4] = adj * g->th;
                            mat_mul(r->tm, t, r->tm);
                        }
                    }
                }
                break;
            default:
                break;
            }
            break;
        case '\'':
        case '"':
            if (op[0] == '"' && sp >= 3)
                g->tw = ARG(sp - 3), g->tc = ARG(sp - 2);
            {
                mat_t t = {1, 0, 0, 1, 0, -g->tl};
                mat_mul(r->tlm, t, r->tlm);
                memcpy(r->tm, r->tlm, sizeof r->tm);
            }
            if (sp && st[sp - 1]->kind == PO_STR)
                text_show(r, (const uint8_t *)st[sp - 1]->u.str.s, st[sp - 1]->u.str.len);
            break;
        case 'D':
            if (!strcmp(op, "Do") && sp && st[sp - 1]->kind == PO_NAME) {
                do_xobject(r, st[sp - 1]->u.str.s, res);
                g = G(r);
            }
            break;
        default:
            break;
        }
#undef ARG
        sp = 0;
        pdf_arena_release(r->a, m);
        if ((++r->ops & 255u) == 0 && r->dev->cancel && r->dev->cancel(r->dev->u))
            r->cancelled = true;
    }
    pdf_arena_release(r->a, m);
    while (r->gsp > base_gsp)
        r->gsp--;
}

// ---- ページ ----
static bool page_box(pdf_doc_t *d, pdf_obj_t *pg, float box[4], int *rot) {
    pdf_obj_t *b = pdf_get(d, pg, "CropBox", &d->page_arena);
    if (!b || b->kind != PO_ARR || b->u.arr.n < 4)
        b = pdf_get(d, pg, "MediaBox", &d->page_arena);
    if (!b || b->kind != PO_ARR || b->u.arr.n < 4) {
        box[0] = 0, box[1] = 0, box[2] = 612, box[3] = 792;
    } else {
        for (int i = 0; i < 4; i++)
            box[i] = pdf_num(pdf_resolve(d, b->u.arr.v[i], &d->page_arena), 0);
        if (box[0] > box[2]) { float t = box[0]; box[0] = box[2]; box[2] = t; }
        if (box[1] > box[3]) { float t = box[1]; box[1] = box[3]; box[3] = t; }
    }
    int r = pdf_int(pdf_get(d, pg, "Rotate", &d->page_arena), 0) % 360;
    if (r < 0)
        r += 360;
    *rot = r;
    return true;
}

bool pdf_page_size(pdf_doc_t *d, uint32_t page, float *w, float *h) {
    if (page >= d->npages)
        return false;
    float box[4];
    int rot;
    pdf_mark_t m = pdf_arena_mark(&d->page_arena);
    pdf_obj_t *po = pdf_page_obj(d, page);
    if (!po)
        return false;
    page_box(d, po, box, &rot);
    pdf_arena_release(&d->page_arena, m);
    const float bw = box[2] - box[0], bh = box[3] - box[1];
    if (rot == 90 || rot == 270)
        *w = bh, *h = bw;
    else
        *w = bw, *h = bh;
    return true;
}

bool pdf_render(pdf_doc_t *d, uint32_t page, const pdf_dev_t *dev, float scale,
                float ox, float oy) {
    d->render_gen++;
    d->font_fail = 0;
    if (page >= d->npages)
        return false;
    R_t *r = calloc(1, sizeof *r);
    if (!r)
        return false;
    r->d = d, r->dev = dev, r->a = &d->page_arena;
    pdf_obj_t *pg = pdf_page_obj(d, page);
    if (!pg)
        return false;
    float box[4];
    int rot;
    page_box(d, pg, box, &rot);
    const float s = scale;
    mat_t pm;
    switch (rot) {
    case 90: memcpy(pm, (mat_t){0, s, s, 0, -box[1] * s + ox, -box[0] * s + oy}, sizeof pm); break;
    case 180: memcpy(pm, (mat_t){-s, 0, 0, s, box[2] * s + ox, -box[1] * s + oy}, sizeof pm); break;
    case 270: memcpy(pm, (mat_t){0, -s, -s, 0, box[3] * s + ox, box[2] * s + oy}, sizeof pm); break;
    default: memcpy(pm, (mat_t){s, 0, 0, -s, -box[0] * s + ox, box[3] * s + oy}, sizeof pm); break;
    }
    gstate_t *g = &r->gs[0];
    memcpy(g->ctm, pm, sizeof pm);
    g->fcs.kind = g->scs.kind = CS_GRAY;
    g->fcs.ncomp = g->scs.ncomp = 1;
    g->lw = 1, g->th = 1;
    g->clip[0] = 0, g->clip[1] = 0, g->clip[2] = dev->w, g->clip[3] = dev->h;
    apply_clip(r);
    // 中身（1 つか配列）をつなぐ
    pdf_obj_t *res = pdf_get(d, pg, "Resources", &d->page_arena);
    pdf_obj_t *c = pdf_get(d, pg, "Contents", &d->page_arena);
    uint8_t *all = NULL;
    uint32_t total = 0;
    const uint32_t nc = !c ? 0 : (c->kind == PO_ARR) ? c->u.arr.n : 1;
    for (uint32_t i = 0; i < nc; i++) {
        pdf_obj_t *cs = (c->kind == PO_ARR) ? pdf_resolve(d, c->u.arr.v[i], &d->page_arena) : c;
        uint32_t len = 0;
        uint8_t *data = pdf_stream_data(d, cs, &len, NULL, &d->page_arena);
        if (!data)
            continue;
        uint8_t *m = realloc(all, total + len + 2u);
        if (!m) {
            free(data);
            break;
        }
        all = m;
        memcpy(all + total, data, len);
        total += len;
        all[total++] = '\n';
        free(data);
    }
    if (all)
        run_content(r, all, total, res);
    free(all);
    free(r->pp);
    free(r->pt);
    const bool ok = !r->cancelled;
    free(r);
    pdf_arena_free(&d->page_arena);
    dev->clip(dev->u, 0, 0, 0, 0);
    return ok;
}
