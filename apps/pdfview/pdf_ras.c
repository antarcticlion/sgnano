// PDF のラスタライザ（2026-12-05）: パスを RGB555 の画素へ塗る（4 本の副走査線で AA）。実機と PC で同じ物。
#include "pdf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// ---- ラスタライザ ----

static void add_edge(pdf_ras_t *r, float x0, float y0, float x1, float y1) {
    if (y0 == y1)
        return;
    // 壊れた PDF の行列で座標が NaN・無限になった辺は捨てる（2026-12-05、意地悪テスト。
    // NaN は切り抜きの比べ方をすり抜け、(int) にして配列の外を書いた）
    if (!(isfinite(x0) && isfinite(y0) && isfinite(x1) && isfinite(y1)))
        return;
    if (r->ne == r->cap) {
        r->cap = r->cap ? r->cap * 2 : 1024;
        pdf_edge_t *m = realloc(r->e, (size_t)r->cap * sizeof *r->e);
        if (!m) {
            r->cap /= 2;
            return;
        }
        r->e = m;
    }
    pdf_edge_t *e = &r->e[r->ne++];
    if (y0 < y1)
        *e = (pdf_edge_t){x0, y0, x1, y1, 1};
    else
        *e = (pdf_edge_t){x1, y1, x0, y0, -1};
}
static void r_begin(void *u) {
    pdf_ras_t *r = u;
    r->ne = 0;
}
static void r_move(void *u, float x, float y) {
    pdf_ras_t *r = u;
    if (r->cx != r->sx || r->cy != r->sy)
        add_edge(r, r->cx, r->cy, r->sx, r->sy);
    r->cx = r->sx = x;
    r->cy = r->sy = y;
}
static void r_line(void *u, float x, float y) {
    pdf_ras_t *r = u;
    add_edge(r, r->cx, r->cy, x, y);
    r->cx = x, r->cy = y;
}
static void r_cubic(void *u, float x1, float y1, float x2, float y2, float x, float y) {
    pdf_ras_t *r = u;
    const float x0 = r->cx, y0 = r->cy;
    float d = fabsf(x1 - x0) + fabsf(y1 - y0) + fabsf(x2 - x1) + fabsf(y2 - y1) + fabsf(x - x2) + fabsf(y - y2);
    int n = (int)(sqrtf(d) * 1.5f) + 1;
    if (n > 64)
        n = 64;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / n, mt = 1 - t;
        float px = mt * mt * mt * x0 + 3 * mt * mt * t * x1 + 3 * mt * t * t * x2 + t * t * t * x;
        float py = mt * mt * mt * y0 + 3 * mt * mt * t * y1 + 3 * mt * t * t * y2 + t * t * t * y;
        r_line(u, px, py);
    }
}
static void r_close(void *u) {
    pdf_ras_t *r = u;
    if (r->cx != r->sx || r->cy != r->sy)
        add_edge(r, r->cx, r->cy, r->sx, r->sy);
    r->cx = r->sx, r->cy = r->sy;
}
static uint16_t blend(uint16_t a, uint16_t b, float t) {
    int ar = a & 31, ag = (a >> 5) & 31, ab = (a >> 10) & 31;
    int br = b & 31, bg = (b >> 5) & 31, bb = (b >> 10) & 31;
    return (uint16_t)((int)(ar + (br - ar) * t + .5f) | (int)(ag + (bg - ag) * t + .5f) << 5 | (int)(ab + (bb - ab) * t + .5f) << 10);
}
static void raster(pdf_ras_t *r, bool eo, uint16_t color) {
    r_close(r);
    if (!r->ne)
        return;
    float ymin = 1e9f, ymax = -1e9f;
    for (int i = 0; i < r->ne; i++) {
        if (r->e[i].y0 < ymin) ymin = r->e[i].y0;
        if (r->e[i].y1 > ymax) ymax = r->e[i].y1;
    }
    int y0 = (int)floorf(ymin), y1 = (int)ceilf(ymax);
    if (y0 < r->clip[1]) y0 = r->clip[1];
    if (y1 > r->clip[3]) y1 = r->clip[3];
    float *xs = malloc((size_t)r->ne * 2 * sizeof(float));
    if (!xs) {
        r->ne = 0;
        return;
    }
    const int SS = 4;
    for (int y = y0; y < y1; y++) {
        int xl = r->clip[2], xr = r->clip[0];
        // cov は使った所（xl..xr）だけを下で 0 に戻す（毎行で全部消すと、字の多い頁で何十 MB も消していた）
        for (int s = 0; s < SS; s++) {
            float sy = y + (s + 0.5f) / SS;
            int n = 0;
            for (int i = 0; i < r->ne; i++) {
                const pdf_edge_t *e = &r->e[i];
                if (sy < e->y0 || sy >= e->y1)
                    continue;
                xs[n * 2] = e->x0 + (sy - e->y0) * (e->x1 - e->x0) / (e->y1 - e->y0);
                xs[n * 2 + 1] = (float)e->dir;
                n++;
            }
            if (n < 2)
                continue;
            for (int i = 1; i < n; i++) { // 少ないので挿し込みで並べる
                const float kx = xs[i * 2], kd = xs[i * 2 + 1];
                int j = i - 1;
                while (j >= 0 && xs[j * 2] > kx) {
                    xs[(j + 1) * 2] = xs[j * 2];
                    xs[(j + 1) * 2 + 1] = xs[j * 2 + 1];
                    j--;
                }
                xs[(j + 1) * 2] = kx;
                xs[(j + 1) * 2 + 1] = kd;
            }
            int wind = 0;
            for (int i = 0; i < n - 1; i++) {
                wind += (int)xs[i * 2 + 1];
                bool in = eo ? (wind & 1) : wind != 0;
                if (!in)
                    continue;
                float a = xs[i * 2], b = xs[i * 2 + 2];
                if (a < r->clip[0]) a = (float)r->clip[0];
                if (b > r->clip[2]) b = (float)r->clip[2];
                if (!(b > a)) // NaN もここで落とす
                    continue;
                int ia = (int)a, ib = (int)b;
                if (ia < xl) xl = ia;
                if (ib + 1 > xr) xr = ib + 1;
                if (ia == ib) {
                    r->cov[ia] += (b - a) / SS;
                } else {
                    r->cov[ia] += (ia + 1 - a) / SS;
                    for (int x = ia + 1; x < ib; x++)
                        r->cov[x] += 1.0f / SS;
                    if (ib < r->w)
                        r->cov[ib] += (b - ib) / SS;
                }
            }
        }
        if (xr > r->w) xr = r->w;
        for (int x = xl; x < xr; x++) {
            float c = r->cov[x];
            r->cov[x] = 0;
            if (c <= 0 || x >= r->clip[2])
                continue;
            if (c > 1) c = 1;
            uint16_t *p = &r->px[y * r->stride + x];
            *p = c >= 0.999f ? color : blend(*p, color, c);
        }
    }
    free(xs);
    r->ne = 0;
}
static void r_fill(void *u, bool eo, uint16_t c) {
    raster(u, eo, c);
}
static void r_stroke(void *u, float w, uint16_t c, int cap, int join) {
    (void)cap, (void)join;
    pdf_ras_t *r = u;
    // 辺を太さ w の四角にして塗る
    int ne = r->ne;
    pdf_edge_t *src = malloc((size_t)(ne ? ne : 1) * sizeof *src);
    if (!src) {
        r->ne = 0;
        return;
    }
    memcpy(src, r->e, (size_t)ne * sizeof *src);
    if (w < 1)
        w = 1;
    float h = w / 2;
    for (int i = 0; i < ne; i++) {
        float x0 = src[i].x0, y0 = src[i].y0, x1 = src[i].x1, y1 = src[i].y1;
        float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
        if (l < 1e-6f)
            continue;
        float nx = -dy / l * h, ny = dx / l * h;
        r->ne = 0;
        r->cx = r->sx = x0 + nx, r->cy = r->sy = y0 + ny;
        r_line(r, x1 + nx, y1 + ny);
        r_line(r, x1 - nx, y1 - ny);
        r_line(r, x0 - nx, y0 - ny);
        raster(r, false, c);
    }
    // 水平の辺（add_edge が捨てた）も
    free(src);
    r->ne = 0;
}
static void r_clip(void *u, int l, int t, int rr, int b) {
    pdf_ras_t *r = u;
    if (rr <= l && b <= t && l == 0 && t == 0) {
        l = 0, t = 0, rr = r->w, b = r->h;
    }
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (rr > r->w) rr = r->w;
    if (b > r->h) b = r->h;
    r->clip[0] = l, r->clip[1] = t, r->clip[2] = rr, r->clip[3] = b;
}
static uint16_t r_rgb(void *u, int R, int G, int B) {
    (void)u;
    return (uint16_t)((R >> 3) | (G >> 3) << 5 | (B >> 3) << 10);
}

bool pdf_ras_init(pdf_ras_t *r, pdf_dev_t *dev, uint16_t *px, int w, int h, int stride) {
    memset(r, 0, sizeof *r);
    r->w = w, r->h = h, r->px = px, r->stride = stride;
    r->cov = calloc((size_t)w + 4u, sizeof(float));
    if (!r->cov)
        return false;
    r->clip[2] = w, r->clip[3] = h;
    memset(dev, 0, sizeof *dev);
    dev->u = r, dev->w = w, dev->h = h, dev->px = px, dev->stride = stride;
    dev->path_begin = r_begin, dev->move_to = r_move, dev->line_to = r_line;
    dev->cubic_to = r_cubic, dev->close = r_close, dev->fill = r_fill;
    dev->stroke = r_stroke, dev->clip = r_clip, dev->rgb = r_rgb;
    return true;
}

void pdf_ras_free(pdf_ras_t *r) {
    free(r->cov);
    free(r->e);
    r->cov = NULL, r->e = NULL;
}

