// gfx の GDI の形の関数: 線・曲線・閉じた図形（2026-11-13）。
// 引数は整数の画素の番号。線は画素の中心（+0.5）を通る。閉じた図形の中は [l, r) x [t, b) の形（右と下を含まない）で塗り、
// 輪郭は端の画素の中心を通る（幅 1 なら l..r-1, t..b-1 の画素）。パスの最中（gfx_path_begin の後）は描かずにパスへ足す。
#include "gfx/gfx_int.h"

#include <math.h>

#define GFX_PI 3.14159265358979f

static gfx_path_t *scratch(gfx_path_t **pp) {
    if ((!(*pp)))
        *pp = gfx_path_new();
    if ((*pp))
        gfx_path_reset((*pp));
    return (*pp);
}
static float cxf(int32_t v) {
    return (((float)v + 0.5f));
}

// パスの最中ならパスへ足し、そうでなければ塗ってから線を描く
static void append(gfx_path_t *to, const gfx_path_t *from) {
    for (uint32_t k = 0; (k < from->nc); (k++)) {
        const uint32_t a = from->start[k],
                       b = ((((k + 1u) < from->nc) ? from->start[(k + 1u)]
                                                   : from->n));
        if (((b - a) < 2u))
            continue;
        gfx_path_move(to, from->pt[a].x, from->pt[a].y);
        for (uint32_t i = (a + 1u); (i < b); (i++))
            gfx_path_line(to, from->pt[i].x, from->pt[i].y);
        if (from->closed[k])
            gfx_path_close_contour(to);
    }
}
static void emit(gfx_dc_t *dc, const gfx_path_t *fill,
                 const gfx_path_t *stroke) {
    if (dc->in_path) {
        if (stroke)
            append(gfx_dc_path(dc), stroke);
        return;
    }
    // ペンがあれば、中は輪郭と同じ形（端の画素の中心まで）で塗る。輪郭の外へはみ出さない（GDI と同じ）。
    // ペンが無ければ端までの形（[l, r) x [t, b) の楕円など）
    if (((fill && stroke) && (dc->pen_style != GFX_PS_NULL)))
        fill = stroke;
    if (fill)
        gfx_fill_path(dc, fill, dc->fill_rule, 0, 0);
    if (stroke)
        gfx_stroke_path(dc, stroke);
}

// ---- 線 ----
void gfx_move_to(gfx_dc_t *dc, int32_t x, int32_t y) {
    dc->cur_x = cxf(x);
    dc->cur_y = cxf(y);
    if (dc->in_path)
        gfx_path_move(gfx_dc_path(dc), dc->cur_x, dc->cur_y);
}
void gfx_line_to(gfx_dc_t *dc, int32_t x, int32_t y) {
    const float nx = cxf(x), ny = cxf(y);
    if (dc->in_path) {
        gfx_path_t *p = gfx_dc_path(dc);
        if ((p && (!p->open_contour)))
            gfx_path_move(p, dc->cur_x, dc->cur_y);
        gfx_path_line(p, nx, ny);
    } else {
        gfx_path_t *p = scratch((&dc->tmp));
        if (p) {
            gfx_path_move(p, dc->cur_x, dc->cur_y);
            gfx_path_line(p, nx, ny);
            gfx_stroke_path(dc, p);
        }
    }
    dc->cur_x = nx;
    dc->cur_y = ny;
}
void gfx_line(gfx_dc_t *dc, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    gfx_path_t *p = scratch((&dc->tmp));
    if ((!p))
        return;
    gfx_path_move(p, cxf(x0), cxf(y0));
    gfx_path_line(p, cxf(x1), cxf(y1));
    if ((((x0 == x1) && (y0 == y1)) && (!dc->in_path))) {
        gfx_px(dc, x0, y0, dc->pen_color);
        return;
    }
    emit(dc, NULL, p);
}
void gfx_polyline(gfx_dc_t *dc, const gfx_point_t *pt, unsigned n) {
    if (((!pt) || (n < 2u)))
        return;
    gfx_path_t *p = scratch((&dc->tmp));
    if ((!p))
        return;
    gfx_path_move(p, cxf(pt[0].x), cxf(pt[0].y));
    for (unsigned i = 1; (i < n); (i++))
        gfx_path_line(p, cxf(pt[i].x), cxf(pt[i].y));
    emit(dc, NULL, p);
}
void gfx_polyline_to(gfx_dc_t *dc, const gfx_point_t *pt, unsigned n) {
    if (((!pt) || (!n)))
        return;
    gfx_path_t *p = scratch((&dc->tmp));
    if ((!p))
        return;
    gfx_path_move(p, dc->cur_x, dc->cur_y);
    for (unsigned i = 0; (i < n); (i++))
        gfx_path_line(p, cxf(pt[i].x), cxf(pt[i].y));
    emit(dc, NULL, p);
    dc->cur_x = cxf(pt[(n - 1u)].x);
    dc->cur_y = cxf(pt[(n - 1u)].y);
}
static void beziers(gfx_path_t *p, const gfx_point_t *pt,
                    unsigned n) { // pt は制御点 2 つ + 終点の組を n / 3 回
    for (unsigned i = 0; ((i + 3u) <= n); (i += 3u))
        gfx_path_cubic(p, cxf(pt[i].x), cxf(pt[i].y), cxf(pt[(i + 1u)].x),
                       cxf(pt[(i + 1u)].y), cxf(pt[(i + 2u)].x),
                       cxf(pt[(i + 2u)].y));
}
void gfx_poly_bezier(gfx_dc_t *dc, const gfx_point_t *pt, unsigned n) {
    if (((!pt) || (n < 4u)))
        return;
    gfx_path_t *p = scratch((&dc->tmp));
    if ((!p))
        return;
    gfx_path_move(p, cxf(pt[0].x), cxf(pt[0].y));
    beziers(p, (pt + 1), (n - 1u));
    emit(dc, NULL, p);
}
void gfx_poly_bezier_to(gfx_dc_t *dc, const gfx_point_t *pt, unsigned n) {
    if (((!pt) || (n < 3u)))
        return;
    gfx_path_t *p = scratch((&dc->tmp));
    if ((!p))
        return;
    gfx_path_move(p, dc->cur_x, dc->cur_y);
    beziers(p, pt, n);
    emit(dc, NULL, p);
    const unsigned last = ((((n / 3u) * 3u) - 1u));
    dc->cur_x = cxf(pt[last].x);
    dc->cur_y = cxf(pt[last].y);
}

// ---- 楕円の形 ----
// 外接する長方形 [l, r) x [t, b) の楕円。d = 0 は塗りの形（端まで）、0.5 は輪郭の形（端の画素の中心）
typedef struct {
    float cx, cy, rx, ry;
} ell_t;
static ell_t ell(int32_t l, int32_t t, int32_t r, int32_t b, float d) {
    if ((r < l)) {
        const int32_t s = l;
        l = r;
        r = s;
    }
    if ((b < t)) {
        const int32_t s = t;
        t = b;
        b = s;
    }
    ell_t e;
    e.cx = ((((float)l + (float)r) * 0.5f));
    e.cy = ((((float)t + (float)b) * 0.5f));
    e.rx = (((((float)r - (float)l) * 0.5f) - d));
    e.ry = (((((float)b - (float)t) * 0.5f) - d));
    if ((e.rx < 0.0f))
        e.rx = 0.0f;
    if ((e.ry < 0.0f))
        e.ry = 0.0f;
    return e;
}
// 中心から (x, y) の画素の中心へ向かう線と楕円が交わる所の角度（数学の向き。y は下向きなので符号を返す）
static float ray_angle(const ell_t *e, int32_t x, int32_t y) {
    const float dx = ((cxf(x) - e->cx)), dy = ((cxf(y) - e->cy));
    const float rx = (((e->rx > 0.0f) ? e->rx : 1.0f)),
                ry = (((e->ry > 0.0f) ? e->ry : 1.0f));
    return atan2f(((-dy) / ry), (dx / rx));
}
static void arc_angles(const ell_t *e, int32_t xs, int32_t ys, int32_t xe,
                       int32_t ye, float *t0, float *t1) {
    *t0 = ray_angle(e, xs, ys);
    *t1 = ray_angle(e, xe, ye);
    while (((*t1) <= (*t0)))
        *t1 += ((2.0f * GFX_PI)); // 反時計回り（同じ向きなら一周）
}

void gfx_arc(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
             int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    gfx_path_t *p = scratch((&dc->tmp));
    if ((!p))
        return;
    const ell_t e = ell(l, t, r, b, 0.5f);
    float t0, t1;
    arc_angles((&e), xs, ys, xe, ye, (&t0), (&t1));
    gfx_path_ellarc(p, e.cx, e.cy, e.rx, e.ry, t0, t1, true);
    emit(dc, NULL, p);
}
void gfx_arc_to(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
                int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    gfx_path_t *p = scratch((&dc->tmp));
    if ((!p))
        return;
    const ell_t e = ell(l, t, r, b, 0.5f);
    float t0, t1;
    arc_angles((&e), xs, ys, xe, ye, (&t0), (&t1));
    gfx_path_move(p, dc->cur_x, dc->cur_y);
    gfx_path_ellarc(p, e.cx, e.cy, e.rx, e.ry, t0, t1, false);
    emit(dc, NULL, p);
    (void)gfx_path_last(p, (&dc->cur_x), (&dc->cur_y));
}
void gfx_angle_arc(gfx_dc_t *dc, int32_t x, int32_t y, uint32_t r,
                   int32_t start16, int32_t sweep16) {
    gfx_path_t *p = scratch((&dc->tmp));
    if ((!p))
        return;
    const float t0 = (((((float)start16 / 16.0f) * GFX_PI) / 180.0f)),
                t1 = ((t0 + ((((float)sweep16 / 16.0f) * GFX_PI) / 180.0f)));
    gfx_path_move(p, dc->cur_x, dc->cur_y);
    gfx_path_ellarc(p, cxf(x), cxf(y), (float)r, (float)r, t0, t1, false);
    emit(dc, NULL, p);
    (void)gfx_path_last(p, (&dc->cur_x), (&dc->cur_y));
}

// ---- 閉じた図形 ----
static void rect_path(gfx_path_t *p, float l, float t, float r, float b) {
    gfx_path_move(p, l, t);
    gfx_path_line(p, r, t);
    gfx_path_line(p, r, b);
    gfx_path_line(p, l, b);
    gfx_path_close_contour(p);
}
void gfx_rectangle(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b) {
    if ((r < l)) {
        const int32_t s = l;
        l = r;
        r = s;
    }
    if ((b < t)) {
        const int32_t s = t;
        t = b;
        b = s;
    }
    if (((r == l) || (b == t)))
        return;
    gfx_path_t *f = scratch((&dc->tmp)), *s = scratch((&dc->tmp2));
    if (((!f) || (!s)))
        return;
    rect_path(f, (float)l, (float)t, (float)r, (float)b);
    rect_path(s, ((float)l + 0.5f), ((float)t + 0.5f), ((float)r - 0.5f),
              ((float)b - 0.5f));
    emit(dc, f, s);
}
static void round_path(gfx_path_t *p, float l, float t, float r, float b,
                       float rx, float ry) {
    if ((rx > ((r - l) * 0.5f)))
        rx = (((r - l) * 0.5f));
    if ((ry > ((b - t) * 0.5f)))
        ry = (((b - t) * 0.5f));
    if (((rx <= 0.0f) || (ry <= 0.0f))) {
        rect_path(p, l, t, r, b);
        return;
    }
    gfx_path_ellarc(p, (r - rx), (t + ry), rx, ry, 0.0f, (GFX_PI * 0.5f), true);
    gfx_path_ellarc(p, (l + rx), (t + ry), rx, ry, (GFX_PI * 0.5f), GFX_PI,
                    false);
    gfx_path_ellarc(p, (l + rx), (b - ry), rx, ry, GFX_PI, (GFX_PI * 1.5f),
                    false);
    gfx_path_ellarc(p, (r - rx), (b - ry), rx, ry, (GFX_PI * 1.5f),
                    (GFX_PI * 2.0f), false);
    gfx_path_close_contour(p);
}
void gfx_round_rect(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
                    int32_t ew, int32_t eh) {
    if ((r < l)) {
        const int32_t s = l;
        l = r;
        r = s;
    }
    if ((b < t)) {
        const int32_t s = t;
        t = b;
        b = s;
    }
    if (((r == l) || (b == t)))
        return;
    gfx_path_t *f = scratch((&dc->tmp)), *s = scratch((&dc->tmp2));
    if (((!f) || (!s)))
        return;
    const float rx = (((float)((ew < 0) ? (-ew) : ew) * 0.5f)),
                ry = (((float)((eh < 0) ? (-eh) : eh) * 0.5f));
    round_path(f, (float)l, (float)t, (float)r, (float)b, rx, ry);
    round_path(s, ((float)l + 0.5f), ((float)t + 0.5f), ((float)r - 0.5f),
               ((float)b - 0.5f), (rx - 0.5f), (ry - 0.5f));
    emit(dc, f, s);
}
void gfx_ellipse(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b) {
    gfx_path_t *f = scratch((&dc->tmp)), *s = scratch((&dc->tmp2));
    if (((!f) || (!s)))
        return;
    const ell_t ef = ell(l, t, r, b, 0.0f), es = ell(l, t, r, b, 0.5f);
    if (((ef.rx <= 0.0f) || (ef.ry <= 0.0f)))
        return;
    gfx_path_ellarc(f, ef.cx, ef.cy, ef.rx, ef.ry, 0.0f, (2.0f * GFX_PI), true);
    gfx_path_close_contour(f);
    gfx_path_ellarc(s, es.cx, es.cy, es.rx, es.ry, 0.0f, (2.0f * GFX_PI), true);
    gfx_path_close_contour(s);
    emit(dc, f, s);
}
static void poly_path(gfx_path_t *p, const gfx_point_t *pt, unsigned n) {
    gfx_path_move(p, cxf(pt[0].x), cxf(pt[0].y));
    for (unsigned i = 1; (i < n); (i++))
        gfx_path_line(p, cxf(pt[i].x), cxf(pt[i].y));
    gfx_path_close_contour(p);
}
void gfx_polygon(gfx_dc_t *dc, const gfx_point_t *pt, unsigned n) {
    if (((!pt) || (n < 2u)))
        return;
    gfx_path_t *p = scratch((&dc->tmp));
    if ((!p))
        return;
    poly_path(p, pt, n);
    emit(dc, ((n >= 3u) ? p : NULL), p);
}
void gfx_poly_polygon(gfx_dc_t *dc, const gfx_point_t *pt,
                      const uint32_t *counts, unsigned nc) {
    if ((((!pt) || (!counts)) || (!nc)))
        return;
    gfx_path_t *p = scratch((&dc->tmp));
    if ((!p))
        return;
    unsigned off = 0;
    for (unsigned k = 0; (k < nc); (k++)) {
        if ((counts[k] >= 2u))
            poly_path(p, (pt + off), counts[k]);
        off += counts[k];
    }
    emit(dc, p, p);
}
// 扇形（pie = true）・弓形（false）
static void pie_chord(gfx_dc_t *dc, bool pie, int32_t l, int32_t t, int32_t r,
                      int32_t b, int32_t xs, int32_t ys, int32_t xe,
                      int32_t ye) {
    gfx_path_t *f = scratch((&dc->tmp)), *s = scratch((&dc->tmp2));
    if (((!f) || (!s)))
        return;
    for (unsigned k = 0; (k < 2u); (k++)) {
        gfx_path_t *p = ((k ? s : f));
        const ell_t e = ell(l, t, r, b, (k ? 0.5f : 0.0f));
        float t0, t1;
        arc_angles((&e), xs, ys, xe, ye, (&t0), (&t1));
        if (pie) {
            gfx_path_move(p, e.cx, e.cy);
            gfx_path_ellarc(p, e.cx, e.cy, e.rx, e.ry, t0, t1, false);
        } else
            gfx_path_ellarc(p, e.cx, e.cy, e.rx, e.ry, t0, t1, true);
        gfx_path_close_contour(p);
    }
    emit(dc, f, s);
}
void gfx_pie(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
             int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    pie_chord(dc, true, l, t, r, b, xs, ys, xe, ye);
}
void gfx_chord(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
               int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    pie_chord(dc, false, l, t, r, b, xs, ys, xe, ye);
}

void gfx_fill_rect(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
                   uint32_t color) {
    if ((r < l)) {
        const int32_t s = l;
        l = r;
        r = s;
    }
    if ((b < t)) {
        const int32_t s = t;
        t = b;
        b = s;
    }
    if ((t < dc->clip_y0))
        t = dc->clip_y0;
    if ((b > dc->clip_y1))
        b = dc->clip_y1;
    for (int32_t y = t; (y < b); (y++))
        gfx_span(dc, l, r, y, color);
}
