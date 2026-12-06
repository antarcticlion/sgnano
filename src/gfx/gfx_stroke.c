// gfx の線（ペン）: パスの各輪を線で描く（2026-11-13）。
//  - 幅 1 でアンチエイリアスがオフ: 折れ線の頂点を画素に丸め、ブレゼンハムで結ぶ。つなぎ目の画素は 1 回だけ書く（XOR でも抜けない）。
//  - 幅 2 以上かアンチエイリアス: 線分ごとの長方形・端・つなぎ目の多角形を、どれも同じ向きでひとつのパスに入れ、nonzero で塗る
//    （重なっても 1 回だけ塗られる）。
//  - 破線: 幅 1 は画素の数で、幅 2 以上は長さ（幅に比例）で模様を数える。背景が不透明なら、すき間を背景色で描く。
#include "gfx/gfx_int.h"

#include <math.h>
#include <string.h>

#define GFX_PI 3.14159265358979f

// 破線の模様（オン・オフの長さ。幅 1 では画素、幅 2 以上では幅の倍数）
static unsigned dash_pattern(unsigned style, float *seg) {
    switch (style) {
    case GFX_PS_DASH:
        seg[0] = 18;
        seg[1] = 6;
        return 2;
    case GFX_PS_DOT:
        seg[0] = 3;
        seg[1] = 3;
        return 2;
    case GFX_PS_DASHDOT:
        seg[0] = 9;
        seg[1] = 6;
        seg[2] = 3;
        seg[3] = 6;
        return 4;
    case GFX_PS_DASHDOTDOT:
        seg[0] = 9;
        seg[1] = 3;
        seg[2] = 3;
        seg[3] = 3;
        seg[4] = 3;
        seg[5] = 3;
        return 6;
    default:
        return 0;
    }
}

// ---- 幅 1 ----
typedef struct {
    gfx_dc_t *dc;
    float pat[6];
    unsigned npat, idx;
    float left;
    bool opaque;
} dash1_t;
static void put1(dash1_t *d, int32_t x, int32_t y) {
    if ((!d->npat)) {
        gfx_px(d->dc, x, y, d->dc->pen_color);
        return;
    }
    const bool on = (((d->idx & 1u) == 0u));
    if (on)
        gfx_px(d->dc, x, y, d->dc->pen_color);
    else if (d->opaque)
        gfx_px(d->dc, x, y, d->dc->bk_color);
    if (((--d->left) <= 0.0f)) {
        d->idx = (((d->idx + 1u) % d->npat));
        d->left = d->pat[d->idx];
    }
}
// 線分 (x0,y0)-(x1,y1)（連続した座標）を、各画素の列（横長なら）か行（縦長なら）の中心で線の位置を求めて塗る。
// 向きによらず同じ画素になる（ブレゼンハムは進む向きで丸めが変わり、左右対称の図形の輪郭が対称にならなかった）。
// skip_first なら始点の画素を、skip_last なら終点の画素を書かない
static void seg1(dash1_t *d, float x0, float y0, float x1, float y1,
                 bool skip_first, bool skip_last) {
    const int32_t ax = (int32_t)floorf(x0), ay = (int32_t)floorf(y0),
                  bx = (int32_t)floorf(x1), by = (int32_t)floorf(y1);
    const float dx = ((x1 - x0)), dy = ((y1 - y0));
    const bool xmajor = ((fabsf(dx) >= fabsf(dy)));
    const int32_t n = ((xmajor ? ((bx > ax) ? (bx - ax) : (ax - bx))
                               : ((by > ay) ? (by - ay) : (ay - by))));
    if ((n > 200000))
        return; // 面の外へ極端に長い線
    const int32_t step =
        ((xmajor ? ((bx >= ax) ? 1 : -1) : ((by >= ay) ? 1 : -1)));
    for (int32_t k = 0; (k <= n); (k++)) {
        if ((((k == 0) && skip_first) || ((k == n) && skip_last)))
            continue;
        int32_t px, py;
        if ((k == 0)) {
            px = ax;
            py = ay;
        } else if ((k == n)) {
            px = bx;
            py = by;
        } else if (xmajor) {
            px = ((ax + (k * step)));
            const float yc = ((y0 + (((((float)px + 0.5f) - x0) * dy) / dx)));
            py = (int32_t)floorf(yc);
        } else {
            py = ((ay + (k * step)));
            const float xc = ((x0 + (((((float)py + 0.5f) - y0) * dx) / dy)));
            px = (int32_t)floorf(xc);
        }
        put1(d, px, py);
    }
}
static int32_t pix(float v) {
    return (int32_t)floorf(v);
}

static void stroke_thin(gfx_dc_t *dc, const gfx_path_t *p) {
    dash1_t d;
    memset((&d), 0, sizeof d);
    d.dc = dc;
    d.npat = dash_pattern(dc->pen_style, d.pat);
    d.left = ((d.npat ? d.pat[0] : 0.0f));
    d.opaque = ((dc->bk_mode == GFX_BK_OPAQUE));
    for (uint32_t k = 0; (k < p->nc); (k++)) {
        const uint32_t a = p->start[k],
                       b = ((((k + 1u) < p->nc) ? p->start[(k + 1u)] : p->n));
        if (((b - a) < 2u))
            continue; // 1 点だけの輪（閉じたあとの始点・move だけ）は描かない
        const int32_t sx = pix(p->pt[a].x), sy = pix(p->pt[a].y);
        float fx = p->pt[a].x, fy = p->pt[a].y;
        int32_t lx = sx, ly = sy;
        bool first = true;
        const uint32_t last =
            ((p->closed[k] ? b : (b - 1u))); // 閉じた輪は最後に始点へ戻る線も
        for (uint32_t i = (a + 1u); (i <= last); (i++)) {
            const gfx_pt_t *q = (&p->pt[((i < b) ? i : a)]);
            const int32_t px1 = pix(q->x), py1 = pix(q->y);
            if (((px1 == lx) && (py1 == ly))) {
                fx = q->x;
                fy = q->y;
                continue;
            }
            // 輪の終わりが始点の画素に戻るなら、その画素は書いてあるので書かない（XOR で消えない）
            const bool back_to_start =
                ((((i == last) && (px1 == sx)) && (py1 == sy)));
            seg1((&d), fx, fy, q->x, q->y, (!first), back_to_start);
            first = false;
            fx = q->x;
            fy = q->y;
            lx = px1;
            ly = py1;
        }
        if (first)
            put1((&d), sx, sy); // 全部が同じ画素
    }
}

// ---- 幅 2 以上（多角形にして塗る） ----
static void add_poly(gfx_path_t *o, const gfx_pt_t *q,
                     unsigned n) { // 向きをそろえて（面積が正）足す
    float area = 0.0f;
    for (unsigned i = 0; (i < n); (i++)) {
        const gfx_pt_t *a = (&q[i]), *b = (&q[((i + 1u) % n)]);
        area += (((a->x * b->y) - (b->x * a->y)));
    }
    if ((area == 0.0f))
        return;
    if ((area > 0.0f)) {
        gfx_path_move(o, q[0].x, q[0].y);
        for (unsigned i = 1; (i < n); (i++))
            gfx_path_line(o, q[i].x, q[i].y);
    } else {
        gfx_path_move(o, q[(n - 1u)].x, q[(n - 1u)].y);
        for (unsigned i = (n - 1u); ((i--) > 0u);)
            gfx_path_line(o, q[i].x, q[i].y);
    }
    gfx_path_close_contour(o);
}
static void add_circle(gfx_path_t *o, float cx, float cy, float r) {
    gfx_pt_t q[256];
    float step =
        (((r > GFX_TOL) ? (2.0f * acosf((1.0f - (GFX_TOL / r)))) : GFX_PI));
    unsigned n = (unsigned)ceilf(((2.0f * GFX_PI) / step));
    if ((n < 8u))
        n = 8u;
    if ((n > 256u))
        n = 256u;
    for (unsigned i = 0; (i < n); (i++)) {
        const float t = ((((2.0f * GFX_PI) * (float)i) / (float)n));
        q[i].x = ((cx + (r * cosf(t))));
        q[i].y = ((cy + (r * sinf(t))));
    }
    add_poly(o, q, n);
}
// 開いた折れ線 / 閉じた折れ線を、幅 w の多角形の集まりにする
static void outline_poly(const gfx_dc_t *dc, gfx_path_t *o, const gfx_pt_t *pt,
                         unsigned n, bool closed, float w) {
    const float hw = ((w * 0.5f));
    if ((n == 1u)) {
        if ((dc->pen_cap != GFX_CAP_FLAT))
            add_circle(o, pt[0].x, pt[0].y, hw);
        return;
    }
    const unsigned nseg = ((closed ? n : (n - 1u)));
    for (unsigned i = 0; (i < nseg); (i++)) {
        gfx_pt_t a = pt[i], b = pt[((i + 1u) % n)];
        float dx = ((b.x - a.x)), dy = ((b.y - a.y));
        const float len = sqrtf(((dx * dx) + (dy * dy)));
        if ((len <= 0.0f))
            continue;
        dx /= len;
        dy /= len;
        if (((!closed) && (dc->pen_cap == GFX_CAP_SQUARE))) {
            if ((i == 0u)) {
                a.x -= ((dx * hw));
                a.y -= ((dy * hw));
            }
            if (((i + 1u) == nseg)) {
                b.x += ((dx * hw));
                b.y += ((dy * hw));
            }
        }
        const float nx = (((-dy) * hw)), ny = ((dx * hw));
        const gfx_pt_t q[4] = {{((a.x + nx)), ((a.y + ny))},
                               {((b.x + nx)), ((b.y + ny))},
                               {((b.x - nx)), ((b.y - ny))},
                               {((a.x - nx)), ((a.y - ny))}};
        add_poly(o, q, 4);
    }
    // 端（丸）
    if (((!closed) && (dc->pen_cap == GFX_CAP_ROUND))) {
        add_circle(o, pt[0].x, pt[0].y, hw);
        add_circle(o, pt[(n - 1u)].x, pt[(n - 1u)].y, hw);
    }
    // つなぎ目
    const unsigned j0 = ((closed ? 0u : 1u)), j1 = ((closed ? n : (n - 1u)));
    for (unsigned j = j0; (j < j1); (j++)) {
        const gfx_pt_t *pv = (&pt[(((j + n) - 1u) % n)]), *c = (&pt[j]),
                       *nx_ = (&pt[((j + 1u) % n)]);
        if ((dc->pen_join == GFX_JOIN_ROUND)) {
            add_circle(o, c->x, c->y, hw);
            continue;
        }
        float ax = ((c->x - pv->x)), ay = ((c->y - pv->y)),
              bx = ((nx_->x - c->x)), by = ((nx_->y - c->y));
        const float la = sqrtf(((ax * ax) + (ay * ay))),
                    lb = sqrtf(((bx * bx) + (by * by)));
        if (((la <= 0.0f) || (lb <= 0.0f)))
            continue;
        ax /= la;
        ay /= la;
        bx /= lb;
        by /= lb;
        const float cross = (((ax * by) - (ay * bx)));
        if ((fabsf(cross) < 1e-4f))
            continue; // まっすぐ
        // 外側: 曲がる向きの反対
        const float s = (((cross > 0.0f) ? -1.0f : 1.0f));
        const gfx_pt_t o1 = {((c->x - ((ay * hw) * s))),
                             ((c->y + ((ax * hw) * s)))},
                       o2 = {((c->x - ((by * hw) * s))),
                             ((c->y + ((bx * hw) * s)))};
        if ((dc->pen_join == GFX_JOIN_MITER)) {
            const float cosang =
                (((ax * bx) + (ay * by))); // 曲がりの角度の余弦
            const float ml = ((1.0f / sqrtf((((1.0f + cosang) * 0.5f) +
                                             1e-9f)))); // 留めの長さ / 半幅
            if ((ml <= 4.0f)) {
                float mx = ((((o1.x + o2.x) * 0.5f) - c->x)),
                      my = ((((o1.y + o2.y) * 0.5f) - c->y));
                const float ll = sqrtf(((mx * mx) + (my * my)));
                if ((ll > 0.0f)) {
                    mx = ((((mx / ll) * hw) * ml));
                    my = ((((my / ll) * hw) * ml));
                    const gfx_pt_t q[4] = {
                        (*c), o1, {((c->x + mx)), ((c->y + my))}, o2};
                    add_poly(o, q, 4);
                    continue;
                }
            }
        }
        const gfx_pt_t q[3] = {(*c), o1, o2};
        add_poly(o, q, 3);
    }
}

// 破線に分けて pieces を呼ぶ（幅 2 以上）。on = 描く所、off = すき間
typedef void (*piece_fn)(const gfx_dc_t *dc, gfx_path_t *o, const gfx_pt_t *pt,
                         unsigned n, bool on, float w);
static void piece_cb(const gfx_dc_t *dc, gfx_path_t *o, const gfx_pt_t *pt,
                     unsigned n, bool on, float w) {
    (void)on;
    outline_poly(dc, o, pt, n, false, w);
}
static void dash_split(const gfx_dc_t *dc, gfx_path_t *o, const gfx_pt_t *pt,
                       unsigned n, bool closed, float w, bool want_on) {
    float pat[6];
    const unsigned np = dash_pattern(dc->pen_style, pat);
    for (unsigned i = 0; (i < np); (i++))
        pat[i] = ((
            (pat[i] * w) /
            3.0f)); // 幅 1 の画素の模様を、幅に比例して伸ばす（3 = 点線の 1 単位）
    gfx_pt_t buf[512];
    unsigned nb = 0, idx = 0;
    float left = pat[0];
    bool on = true;
    buf[(nb++)] = pt[0];
    const unsigned nseg = ((closed ? n : (n - 1u)));
    for (unsigned i = 0; (i < nseg); (i++)) {
        gfx_pt_t a = pt[i];
        const gfx_pt_t b = pt[((i + 1u) % n)];
        float dx = ((b.x - a.x)), dy = ((b.y - a.y)),
              len = sqrtf(((dx * dx) + (dy * dy)));
        while ((len > 0.0f)) {
            if ((len < left)) {
                left -= len;
                if ((nb < 512u))
                    buf[(nb++)] = b;
                break;
            }
            const float t = ((left / len));
            const gfx_pt_t m = {((a.x + (dx * t))), ((a.y + (dy * t)))};
            if ((nb < 512u))
                buf[(nb++)] = m;
            if (((on == want_on) && (nb >= 2u)))
                piece_cb(dc, o, buf, nb, on, w);
            on = (!on);
            idx = (((idx + 1u) % np));
            left = pat[idx];
            nb = 0;
            buf[(nb++)] = m;
            a = m;
            dx = ((b.x - a.x));
            dy = ((b.y - a.y));
            len = sqrtf(((dx * dx) + (dy * dy)));
        }
    }
    if (((on == want_on) && (nb >= 2u)))
        piece_cb(dc, o, buf, nb, on, w);
}

static void stroke_wide(gfx_dc_t *dc, const gfx_path_t *p, float w,
                        uint32_t color, bool want_on, bool solid) {
    gfx_path_t *o = gfx_path_new();
    if ((!o))
        return;
    for (uint32_t k = 0; (k < p->nc); (k++)) {
        const uint32_t a = p->start[k],
                       b = ((((k + 1u) < p->nc) ? p->start[(k + 1u)] : p->n));
        if ((b <= a))
            continue;
        if (((b - a) < 2u))
            continue; // 1 点だけの輪（閉じたあとの始点・move だけ）は描かない
        if (solid)
            outline_poly(dc, o, (&p->pt[a]), (b - a), (p->closed[k] != 0), w);
        else
            dash_split(dc, o, (&p->pt[a]), (b - a), (p->closed[k] != 0), w,
                       want_on);
    }
    gfx_fill_path(dc, o, GFX_FILL_NONZERO, 1, color);
    gfx_path_free(o);
}

void gfx_stroke_path(gfx_dc_t *dc, const gfx_path_t *p) {
    if ((((!p) || (!p->n)) || (dc->pen_style == GFX_PS_NULL)))
        return;
    if (((dc->pen_width <= 1u) && (!dc->aa))) {
        stroke_thin(dc, p);
        return;
    }
    const float w = (float)dc->pen_width;
    if ((dc->pen_style == GFX_PS_SOLID)) {
        stroke_wide(dc, p, w, dc->pen_color, true, true);
        return;
    }
    if ((dc->bk_mode == GFX_BK_OPAQUE))
        stroke_wide(dc, p, w, dc->bk_color, false, false); // すき間を背景色で
    stroke_wide(dc, p, w, dc->pen_color, true, false);
}
