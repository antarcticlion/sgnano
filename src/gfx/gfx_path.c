// gfx のパス: 点の置き場と、曲線（2 次・3 次ベジェ・楕円の弧）を誤差 GFX_TOL 以内の折れ線にする（2026-11-13）
#include "gfx/gfx_int.h"

#include <math.h>
#include <string.h>

#define GFX_PI 3.14159265358979f

gfx_path_t *gfx_path_new(void) {
    gfx_path_t *p = gfx_alloc(sizeof *p);
    if (p)
        memset(p, 0, sizeof *p);
    return p;
}
void gfx_path_free(gfx_path_t *p) {
    if ((!p))
        return;
    gfx_free(p->pt);
    gfx_free(p->start);
    gfx_free(p->closed);
    gfx_free(p);
}
void gfx_path_reset(gfx_path_t *p) {
    if (p) {
        p->n = 0;
        p->nc = 0;
        p->overflow = false;
        p->open_contour = false;
    }
}

static bool grow_pts(gfx_path_t *p, uint32_t need) {
    if ((need <= p->cap))
        return true;
    if ((need > GFX_PATH_MAX)) {
        p->overflow = true;
        return false;
    }
    uint32_t cap = ((p->cap ? (p->cap * 2u) : 256u));
    while ((cap < need))
        cap *= 2u;
    if ((cap > GFX_PATH_MAX))
        cap = GFX_PATH_MAX;
    gfx_pt_t *n = gfx_alloc((cap * (uint32_t)sizeof *n));
    if ((!n)) {
        p->overflow = true;
        return false;
    }
    if (p->n)
        memcpy(n, p->pt, (p->n * sizeof *n));
    gfx_free(p->pt);
    p->pt = n;
    p->cap = cap;
    return true;
}
static bool grow_contours(gfx_path_t *p) {
    if ((p->nc < p->ccap))
        return true;
    const uint32_t cap = ((p->ccap ? (p->ccap * 2u) : 16u));
    uint32_t *s = gfx_alloc((cap * 4u));
    uint8_t *c = gfx_alloc(cap);
    if (((!s) || (!c))) {
        gfx_free(s);
        gfx_free(c);
        p->overflow = true;
        return false;
    }
    if (p->nc) {
        memcpy(s, p->start, (p->nc * 4u));
        memcpy(c, p->closed, p->nc);
    }
    gfx_free(p->start);
    gfx_free(p->closed);
    p->start = s;
    p->closed = c;
    p->ccap = cap;
    return true;
}
void gfx_path_move(gfx_path_t *p, float x, float y) {
    if ((!p))
        return;
    // 点の無い輪を残さない: 前の輪が 1 点だけなら、その点を差し替える
    if (((p->open_contour && p->nc) &&
         ((p->n - p->start[(p->nc - 1)]) == 1u))) {
        p->pt[(p->n - 1)].x = x;
        p->pt[(p->n - 1)].y = y;
        return;
    }
    if (((!grow_contours(p)) || (!grow_pts(p, (p->n + 1u)))))
        return;
    p->start[p->nc] = p->n;
    p->closed[p->nc] = 0;
    p->nc++;
    p->pt[p->n].x = x;
    p->pt[p->n].y = y;
    p->n++;
    p->open_contour = true;
}
void gfx_path_line(gfx_path_t *p, float x, float y) {
    if ((!p))
        return;
    if ((!p->open_contour)) { // 輪が無ければ、前の輪の終わり（無ければその点）から始める
        float lx = x, ly = y;
        (void)gfx_path_last(p, (&lx), (&ly));
        gfx_path_move(p, lx, ly);
    }
    const gfx_pt_t *l = (&p->pt[(p->n - 1)]);
    if (((l->x == x) && (l->y == y)))
        return; // 同じ点は足さない
    if ((!grow_pts(p, (p->n + 1u))))
        return;
    p->pt[p->n].x = x;
    p->pt[p->n].y = y;
    p->n++;
}
bool gfx_path_last(const gfx_path_t *p, float *x, float *y) {
    if (((!p) || (!p->n)))
        return false;
    *x = p->pt[(p->n - 1)].x;
    *y = p->pt[(p->n - 1)].y;
    return true;
}
void gfx_path_close_contour(gfx_path_t *p) {
    if ((((!p) || (!p->nc)) || (!p->open_contour)))
        return;
    p->closed[(p->nc - 1)] = 1;
    // 閉じたあとの線は、この輪の始点から（PostScript の closepath と同じ）
    const gfx_pt_t s = p->pt[p->start[(p->nc - 1)]];
    p->open_contour = false;
    if (((!grow_contours(p)) || (!grow_pts(p, (p->n + 1u)))))
        return;
    p->start[p->nc] = p->n;
    p->closed[p->nc] = 0;
    p->nc++;
    p->pt[p->n] = s;
    p->n++;
    p->open_contour = true;
}

static unsigned
seg_count(float dd) { // 2 階差分の大きさから分け数（誤差 GFX_TOL）
    const float n = ((sqrtf((dd / (8.0f * GFX_TOL))) * 1.0f));
    unsigned k = (unsigned)ceilf(n);
    return (((k < 1u) ? 1u : ((k > 512u) ? 512u : k)));
}
void gfx_path_quad(gfx_path_t *p, float cx, float cy, float x, float y) {
    float x0 = x, y0 = y;
    if ((!gfx_path_last(p, (&x0), (&y0)))) {
        gfx_path_move(p, x, y);
        return;
    }
    const float ddx = (((x0 - (2.0f * cx)) + x)),
                ddy = (((y0 - (2.0f * cy)) + y));
    const unsigned n = seg_count((2.0f * sqrtf(((ddx * ddx) + (ddy * ddy)))));
    for (unsigned i = 1; (i <= n); (i++)) {
        const float t = (((float)i / (float)n)), u = ((1.0f - t));
        gfx_path_line(
            p, ((((u * u) * x0) + (((2.0f * u) * t) * cx)) + ((t * t) * x)),
            ((((u * u) * y0) + (((2.0f * u) * t) * cy)) + ((t * t) * y)));
    }
}
void gfx_path_cubic(gfx_path_t *p, float c1x, float c1y, float c2x, float c2y,
                    float x, float y) {
    float x0 = x, y0 = y;
    if ((!gfx_path_last(p, (&x0), (&y0)))) {
        gfx_path_move(p, x, y);
        return;
    }
    const float d1x = (((x0 - (2.0f * c1x)) + c2x)),
                d1y = (((y0 - (2.0f * c1y)) + c2y));
    const float d2x = (((c1x - (2.0f * c2x)) + x)),
                d2y = (((c1y - (2.0f * c2y)) + y));
    const float d1 = sqrtf(((d1x * d1x) + (d1y * d1y))),
                d2 = sqrtf(((d2x * d2x) + (d2y * d2y)));
    const unsigned n = seg_count((6.0f * ((d1 > d2) ? d1 : d2)));
    for (unsigned i = 1; (i <= n); (i++)) {
        const float t = (((float)i / (float)n)), u = ((1.0f - t));
        const float a = (((u * u) * u)), b = ((((3.0f * u) * u) * t)),
                    c = ((((3.0f * u) * t) * t)), d = (((t * t) * t));
        gfx_path_line(p, ((((a * x0) + (b * c1x)) + (c * c2x)) + (d * x)),
                      ((((a * y0) + (b * c1y)) + (c * c2y)) + (d * y)));
    }
}
void gfx_path_ellarc(gfx_path_t *p, float cx, float cy, float rx, float ry,
                     float t0, float t1, bool move) {
    if ((!p))
        return;
    const float r = (((rx > ry) ? rx : ry));
    float step = ((2.0f * GFX_PI));
    if ((r > GFX_TOL)) {
        const float c = ((1.0f - (GFX_TOL / r)));
        step = (((c > -1.0f) ? (2.0f * acosf(c)) : GFX_PI));
        if ((step < 0.01f))
            step = 0.01f;
    }
    const float span = ((t1 - t0));
    unsigned n = (unsigned)ceilf((fabsf(span) / step));
    if ((n < 1u))
        n = 1u;
    if ((n > 2048u))
        n = 2048u;
    // 正の向きで 4 分の 1 周の倍数の弧（楕円・角丸の角）は、分け数を 4 分の 1 周ごとにそろえ、1 象限の (cos, sin) の表を
    // 90 度ずつ回して使う。上下左右の対称がちょうど保たれる（cosf / sinf を角度ごとに呼ぶと、丸めで 1 画素ずれることがあった）
    const float q = ((span / (GFX_PI * 0.5f)));
    const unsigned kq = (unsigned)lroundf(q);
    const bool quarter =
        (((((span > 0.0f) && (kq >= 1u)) && (fabsf((q - (float)kq)) < 1e-4f)) &&
          (fabsf(((t0 / (GFX_PI * 0.5f)) - roundf((t0 / (GFX_PI * 0.5f))))) <
           1e-4f)));
    unsigned per = 1u, q0 = 0u;
    if (quarter) {
        per = ((((n + kq) - 1u) / kq));
        if ((per < 2u))
            per = 2u;
        n = ((per * kq));
        q0 = (unsigned)((int32_t)lroundf((t0 / (GFX_PI * 0.5f))) & 3);
    }
    for (unsigned i = 0; (i <= n); (i++)) {
        float c, s;
        if (quarter) {
            const unsigned qi = ((i / per)), j = ((i % per));
            // 45 度の線についても対称に: 後ろ半分は前半分の cos と sin を入れ替えて使う
            const unsigned jj = ((((2u * j) > per) ? (per - j) : j));
            const float tt = ((((float)jj * (GFX_PI * 0.5f)) / (float)per));
            const float c0 = cosf(tt), s0 = sinf(tt);
            const float cc = (((jj == j) ? c0 : s0)),
                        ss = (((jj == j) ? s0 : c0));
            switch (((q0 + qi) & 3u)) {
            case 0:
                c = cc;
                s = ss;
                break;
            case 1:
                c = (-ss);
                s = cc;
                break;
            case 2:
                c = (-cc);
                s = (-ss);
                break;
            default:
                c = ss;
                s = (-cc);
                break;
            }
        } else {
            const float t = ((t0 + ((span * (float)i) / (float)n)));
            c = cosf(t);
            s = sinf(t);
        }
        const float x = ((cx + (rx * c))), y = ((cy - (ry * s)));
        if (((i == 0) && move))
            gfx_path_move(p, x, y);
        else
            gfx_path_line(p, x, y);
    }
}

// ---- DC のパスの口（24.8 の固定小数点、変換行列を通す） ----
void gfx_path_begin(gfx_dc_t *dc) {
    gfx_path_reset(gfx_dc_path(dc));
    dc->in_path = true;
}
void gfx_path_end(gfx_dc_t *dc) {
    dc->in_path = false;
}
void gfx_path_clear(gfx_dc_t *dc) {
    gfx_path_reset(gfx_dc_path(dc));
}
bool gfx_path_ok(const gfx_dc_t *dc) {
    return (((!dc->path) || (!dc->path->overflow)));
}
void gfx_path_move_to(gfx_dc_t *dc, int32_t x, int32_t y) {
    float a, b;
    gfx_xform(dc, x, y, (&a), (&b));
    gfx_path_move(gfx_dc_path(dc), a, b);
}
void gfx_path_line_to(gfx_dc_t *dc, int32_t x, int32_t y) {
    float a, b;
    gfx_xform(dc, x, y, (&a), (&b));
    gfx_path_line(gfx_dc_path(dc), a, b);
}
void gfx_path_quad_to(gfx_dc_t *dc, int32_t cx, int32_t cy, int32_t x,
                      int32_t y) {
    float a, b, c, d;
    gfx_xform(dc, cx, cy, (&a), (&b));
    gfx_xform(dc, x, y, (&c), (&d));
    gfx_path_quad(gfx_dc_path(dc), a, b, c, d);
}
void gfx_path_cubic_to(gfx_dc_t *dc, int32_t c1x, int32_t c1y, int32_t c2x,
                       int32_t c2y, int32_t x, int32_t y) {
    float a, b, c, d, e, f;
    gfx_xform(dc, c1x, c1y, (&a), (&b));
    gfx_xform(dc, c2x, c2y, (&c), (&d));
    gfx_xform(dc, x, y, (&e), (&f));
    gfx_path_cubic(gfx_dc_path(dc), a, b, c, d, e, f);
}
// PostScript の arc: 中心・半径・角度（1/16 度、数学の向き = 反時計回り。パスの座標の y は上向きとは限らないので、
// 変換行列を通した点を折れ線で足す）
void gfx_path_arc(gfx_dc_t *dc, int32_t cx, int32_t cy, int32_t r,
                  int32_t a0_16, int32_t a1_16) {
    gfx_path_t *p = gfx_dc_path(dc);
    if (((!p) || (r <= 0)))
        return;
    float a0 = (((((float)a0_16 / 16.0f) * GFX_PI) / 180.0f)),
          a1 = (((((float)a1_16 / 16.0f) * GFX_PI) / 180.0f));
    while ((a1 < a0))
        a1 += ((2.0f * GFX_PI));
    // 画面での半径の目安（行列の大きさ）で分け数を決める
    const float sx = sqrtf(((dc->m[0] * dc->m[0]) + (dc->m[1] * dc->m[1]))),
                sy = sqrtf(((dc->m[2] * dc->m[2]) + (dc->m[3] * dc->m[3])));
    const float rr = ((((float)r / 256.0f) * ((sx > sy) ? sx : sy)));
    float step =
        (((rr > GFX_TOL) ? (2.0f * acosf((1.0f - (GFX_TOL / rr)))) : GFX_PI));
    if ((step < 0.01f))
        step = 0.01f;
    unsigned n = (unsigned)ceilf(((a1 - a0) / step));
    if ((n < 1u))
        n = 1u;
    if ((n > 2048u))
        n = 2048u;
    for (unsigned i = 0; (i <= n); (i++)) {
        const float t = ((a0 + (((a1 - a0) * (float)i) / (float)n)));
        const float ux = ((((float)cx + ((float)r * cosf(t))) / 256.0f)),
                    uy = ((((float)cy + ((float)r * sinf(t))) / 256.0f));
        const float ox = ((((dc->m[0] * ux) + (dc->m[2] * uy)) + dc->m[4])),
                    oy = ((((dc->m[1] * ux) + (dc->m[3] * uy)) + dc->m[5]));
        if (((i == 0) && (!p->open_contour)))
            gfx_path_move(p, ox, oy);
        else
            gfx_path_line(p, ox, oy);
    }
}
void gfx_path_close(gfx_dc_t *dc) {
    gfx_path_close_contour(gfx_dc_path(dc));
}
void gfx_path_fill(gfx_dc_t *dc) {
    gfx_path_t *p = gfx_dc_path(dc);
    dc->in_path = false;
    if (p) {
        gfx_fill_path(dc, p, dc->fill_rule, 0, 0);
        gfx_path_reset(p);
    }
}
void gfx_path_stroke(gfx_dc_t *dc) {
    gfx_path_t *p = gfx_dc_path(dc);
    dc->in_path = false;
    if (p) {
        gfx_stroke_path(dc, p);
        gfx_path_reset(p);
    }
}
void gfx_path_fill_stroke(gfx_dc_t *dc) {
    gfx_path_t *p = gfx_dc_path(dc);
    dc->in_path = false;
    if (p) {
        gfx_fill_path(dc, p, dc->fill_rule, 0, 0);
        gfx_stroke_path(dc, p);
        gfx_path_reset(p);
    }
}
