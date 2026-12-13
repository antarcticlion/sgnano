// gfx の塗り: パスを走査線で塗る（2026-11-13）。nonzero / even-odd。
// 画素 (x, y) は中心 (x + 0.5, y + 0.5) が内側なら塗る。辺の上下は「上を含み下を含まない」、横は [xa, xb) で、
// 隣り合う多角形がすき間も重なりもなく塗り分けられる（左上の規則）。
// アンチエイリアスは 1 画素を縦横 4 x 4 の標本で数え（sx）、覆いの割合で混ぜる（gfx_aa_span）。
#include "gfx/gfx_int.h"

#include <math.h>
#include <string.h>

typedef struct {
    float ytop, ybot;   // ytop <= y < ybot の標本の行で効く
    float x0, y0, dxdy; // x(y) = x0 + (y - y0) * dxdy
    int8_t dir;         // +1 = 下へ、-1 = 上へ
} edge_t;

static void sort_edges(
    edge_t *e,
    uint32_t n) { // シェルソート（ytop の小さい順）。libc の qsort は使わない
    for (uint32_t gap = (n / 2u); (gap > 0u); (gap /= 2u))
        for (uint32_t i = gap; (i < n); (i++)) {
            const edge_t t = e[i];
            uint32_t j = i;
            while (((j >= gap) && (e[(j - gap)].ytop > t.ytop))) {
                e[j] = e[(j - gap)];
                j -= gap;
            }
            e[j] = t;
        }
}

typedef struct {
    float x;
    int8_t dir;
} hit_t;

// 細い線を、アンチエイリアスの配分を保ったまま濃くする（2026-12-02）。
// 「太さ」の向きの並び（横線なら縦、縦線なら横）で、1 画素の芯が無いとき、
// いちばん濃い所が full の 3/4 になるよう倍率をかけ、合計は full の 3/2 まで。
// 0 にはしない（周りの灰色＝AA を残す）。
static uint32_t run_h(const uint8_t *m, uint32_t w, uint32_t x, uint32_t y) {
    uint32_t n = 1;
    for (int32_t i = ((int32_t)x - 1); ((i >= 0) && m[((y * w) + i)]); (i--))
        n++;
    for (uint32_t i = (x + 1); ((i < w) && m[((y * w) + i)]); (i++))
        n++;
    return n;
}
static uint32_t run_v(const uint8_t *m, uint32_t w, uint32_t h, uint32_t x,
                      uint32_t y) {
    uint32_t n = 1;
    for (int32_t i = ((int32_t)y - 1); ((i >= 0) && m[(((uint32_t)i * w) + x)]);
         (i--))
        n++;
    for (uint32_t i = (y + 1); ((i < h) && m[((i * w) + x)]); (i++))
        n++;
    return n;
}
static void min_width_scale(uint8_t *v, uint32_t n, uint32_t across,
                            uint32_t full, uint32_t lift_below) {
    if ((((!n) || (n >= across)) || (!full)))
        return;
    uint32_t peak = 0, sum = 0;
    for (uint32_t i = 0; (i < n); (i++)) {
        if ((v[i] > peak))
            peak = v[i];
        sum += v[i];
    }
    // 芯になる濃い画素があれば触らない（小さい字を太らせない）
    if (((peak >= lift_below) || (!sum)))
        return;
    // 細線は、いちばん濃い画素が full になるまで全体を持ち上げる
    // （1 画素だけにすると斜めの線が点々になる。2026-12-02）
    uint32_t s16 = (((((full * 16u) + peak) - 1u) / peak));
    const uint32_t cap = (((full * 3u) / 2u)); // 合計 1.5 画素まで
    const uint32_t cap16 = (((cap * 16u) / sum));
    if ((s16 > cap16))
        s16 = cap16;
    if ((s16 < 16u))
        s16 = 16u;
    for (uint32_t i = 0; (i < n); (i++)) {
        uint32_t nv = (((((uint32_t)v[i] * s16) + 8u) / 16u));
        if ((nv > full))
            nv = full;
        v[i] = (uint8_t)nv;
    }
}

// マスク（1 行 w、覆い 0..full）の細い線を濃くする。
static void min_width_mask(uint8_t *m, uint32_t w, uint32_t h,
                           uint32_t full, uint32_t lift_below) {
    // 縦の並び（横線の太さ）を先に
    for (uint32_t x = 0; (x < w); (x++)) {
        uint32_t y = 0;
        while ((y < h)) {
            if ((!m[((y * w) + x)])) {
                y++;
                continue;
            }
            const uint32_t a = y;
            while (((y < h) && (m[((y * w) + x)])))
                y++;
            const uint32_t n = ((y - a));
            if ((n <= GFX_AA_FULL)) {
                uint8_t tmp[GFX_AA_FULL + 1]; // n は GFX_AA_FULL まで
                const uint32_t across = run_h(m, w, x, ((a + y) / 2u));
                for (uint32_t i = 0; (i < n); (i++))
                    tmp[i] = m[(((a + i) * w) + x)];
                min_width_scale(tmp, n, across, full, lift_below);
                for (uint32_t i = 0; (i < n); (i++))
                    m[(((a + i) * w) + x)] = tmp[i];
            }
        }
    }
    // 横の並び（縦線の太さ）
    for (uint32_t y = 0; (y < h); (y++)) {
        uint8_t *r = ((m + (y * w)));
        uint32_t x = 0;
        while ((x < w)) {
            if ((!r[x])) {
                x++;
                continue;
            }
            const uint32_t a = x;
            while (((x < w) && (r[x])))
                x++;
            const uint32_t n = ((x - a));
            const uint32_t across = run_v(m, w, h, ((a + x) / 2u), y);
            min_width_scale((r + a), n, across, full, lift_below);
        }
    }
}

// 覆いを 3x3 のガウス（[1 2 1]/4 を横・縦）で 1 画素広げる。
// アンチエイリアスの染みを広くする（2026-12-02、ユーザー指示）。
static void blur_mask(uint8_t *m, uint32_t w, uint32_t h) {
    if (((w < 3u) || (h < 3u)))
        return;
    const uint32_t n = ((w * h));
    uint8_t *t = gfx_alloc(n);
    if ((!t))
        return;
    // 横
    for (uint32_t y = 0; (y < h); (y++)) {
        const uint8_t *r = ((m + (y * w)));
        uint8_t *o = ((t + (y * w)));
        for (uint32_t x = 0; (x < w); (x++)) {
            const uint32_t l = (((x > 0u) ? r[(x - 1u)] : 0u));
            const uint32_t c = r[x];
            const uint32_t rr = ((((x + 1u) < w) ? r[(x + 1u)] : 0u));
            o[x] = (uint8_t)((((l + (2u * c)) + rr) + 2u) / 4u);
        }
    }
    // 縦
    for (uint32_t y = 0; (y < h); (y++)) {
        const uint8_t *up = ((((y > 0u)) ? (t + ((y - 1u) * w)) : NULL));
        const uint8_t *cu = ((t + (y * w)));
        const uint8_t *dn = ((((y + 1u) < h) ? (t + ((y + 1u) * w)) : NULL));
        uint8_t *o = ((m + (y * w)));
        for (uint32_t x = 0; (x < w); (x++)) {
            const uint32_t u = ((up ? up[x] : 0u));
            const uint32_t c = cu[x];
            const uint32_t d = ((dn ? dn[x] : 0u));
            o[x] = (uint8_t)((((u + (2u * c)) + d) + 2u) / 4u);
        }
    }
    gfx_free(t);
}

// 芯はそのまま残し、外側だけをぼかして薄く広げる（離れるほど自然に薄くなる）。
// 芯の画素は削らない（2026-12-02、ユーザー指示: 芯はシャープ、周辺はもやっと）。
static void halo_mask(uint8_t *m, uint32_t w, uint32_t h, uint32_t full,
                      unsigned passes) {
    const uint32_t n = ((w * h));
    uint8_t *t = gfx_alloc(n);
    if ((!t))
        return;
    memcpy(t, m, (size_t)n);
    for (unsigned i = 0; (i < passes); (i++))
        blur_mask(t, w, h);
    const uint32_t cap = (((full > 1u) ? ((full / 2u) - 1u) : 0u));
    for (uint32_t i = 0; (i < n); (i++)) {
        uint32_t v = t[i];
        if ((v > cap))
            v = cap; // 芯の外は半分未満（薄墨）
        if ((v > m[i]))
            m[i] = (uint8_t)v;
    }
    gfx_free(t);
}

// 中間調を自然に濃くする（ガンマ 0.8）。小さい字の薄さ・まだらを減らす。
static void gamma_mask(uint8_t *m, uint32_t n, uint32_t full) {
    if (((!full) || (full > 64u)))
        return;
    uint8_t lut[65];
    const uint32_t lim = full;
    for (uint32_t i = 0; (i <= lim); (i++))
        lut[i] = (uint8_t)((powf(((float)i / (float)full), 0.8f) *
                            (float)full) +
                           0.5f);
    const uint32_t snap = (((full * 3u) / 4u)); // 濃い芯は full にしてシャープに
    for (uint32_t i = 0; (i < n); (i++)) {
        uint32_t v = lut[m[i]];
        if ((v >= snap))
            v = full;
        m[i] = (uint8_t)v;
    }
}

// 覆いの仕上げ: 細線を芯にし、AA は外側を薄く広げて濃く、AA 無しは 2 値にする。
static void mask_finish(uint8_t *m, uint32_t w, uint32_t h, uint32_t full,
                        bool aa) {
    // 細線（半分に届かない線）は、いちばん濃い画素を芯にする
    min_width_mask(m, w, h, full, ((full * 9u) / 16u));
    if ((aa)) {
        halo_mask(m, w, h, full, ((h < 24u) ? 1u : 2u));
        gamma_mask(m, (w * h), full);
        return;
    }
    // AA 無し: 半分以上の画素だけを芯にする（灰色は作らない）
    const uint32_t n = ((w * h));
    for (uint32_t i = 0; (i < n); (i++))
        m[i] = (((((uint32_t)m[i] * 2u) >= full) ? (uint8_t)full : 0u));
}

// 塗りの途中の状態（fill_path_impl の中だけで使う）
typedef struct {
    gfx_dc_t *dc;
    unsigned rule, color_mode;
    uint32_t c;
    bool aa, ss;      // ss = 標本を取る（AA か細線）
    unsigned sx, sy;  // 1 画素の横・縦の標本の数
    uint32_t full;    // 1 画素の標本の数（sx * sy）
    int32_t bx0, bx1; // この範囲の外には何も無い
    int32_t cx0, cx1; // この行で覆いのある範囲
    const edge_t *e;
    uint32_t ne, nact, next;
    uint32_t *act;
    hit_t *hit;
    uint8_t *cov;
} fill_t;

typedef struct {
    float minx, maxx, miny, maxy;
} fill_box_t;

// 辺を作る（各輪を閉じる。水平な辺は捨てる）。辺の数を返し、範囲を *bb に
static uint32_t fill_edges(const gfx_path_t *p, edge_t *e, fill_box_t *bb) {
    uint32_t ne = 0;
    for (uint32_t k = 0; (k < p->nc); (k++)) {
        const uint32_t a = p->start[k],
                       b = ((((k + 1u) < p->nc) ? p->start[(k + 1u)] : p->n));
        if (((b - a) < 2u))
            continue;
        for (uint32_t i = a; (i < b); (i++)) {
            const gfx_pt_t *p0 = (&p->pt[i]),
                           *p1 = (&p->pt[(((i + 1u) < b) ? (i + 1u) : a)]);
            if ((p0->y == p1->y))
                continue;
            edge_t *ed = (&e[(ne++)]);
            const bool down = ((p1->y > p0->y));
            const gfx_pt_t *t = ((down ? p0 : p1)), *u = ((down ? p1 : p0));
            ed->ytop = t->y;
            ed->ybot = u->y;
            ed->x0 = t->x;
            ed->y0 = t->y;
            ed->dxdy = (((u->x - t->x) / (u->y - t->y)));
            ed->dir = ((down ? 1 : -1));
            if ((t->y < bb->miny))
                bb->miny = t->y;
            if ((u->y > bb->maxy))
                bb->maxy = u->y;
            const float lx = (((t->x < u->x) ? t->x : u->x)),
                        hx = (((t->x < u->x) ? u->x : t->x));
            if ((lx < bb->minx))
                bb->minx = lx;
            if ((hx > bb->maxx))
                bb->maxx = hx;
        }
    }
    return ne;
}

// 標本の行 ys で、走っている辺と交わる x を x の順に f->hit へ。数を返す
static uint32_t fill_hits(fill_t *f, float ys) {
    while (((f->next < f->ne) && (f->e[f->next].ytop <= ys)))
        f->act[(f->nact++)] = (f->next++);
    // 終わった辺を外し、交わる x を求める
    uint32_t nh = 0;
    for (uint32_t i = 0; (i < f->nact);) {
        const edge_t *ed = (&f->e[f->act[i]]);
        if ((ed->ybot <= ys)) {
            f->act[i] = f->act[(--f->nact)];
            continue;
        }
        if ((ed->ytop <= ys)) {
            f->hit[nh].x = ((ed->x0 + ((ys - ed->y0) * ed->dxdy)));
            f->hit[nh].dir = ed->dir;
            nh++;
        }
        i++;
    }
    // x の順に（挿入ソート。ほぼ並んでいる）
    for (uint32_t i = 1; (i < nh); (i++)) {
        const hit_t t = f->hit[i];
        uint32_t j = i;
        while (((j > 0u) && (f->hit[(j - 1u)].x > t.x))) {
            f->hit[j] = f->hit[(j - 1u)];
            j--;
        }
        f->hit[j] = t;
    }
    return nh;
}

// 標本を取らないとき: [xa, xb) の画素の中心が入る所をそのまま塗る
static void fill_span_solid(fill_t *f, float xa, float xb, int32_t y) {
    int32_t a = (int32_t)ceilf((xa - 0.5f)), b = (int32_t)ceilf((xb - 0.5f));
    if ((a < f->bx0))
        a = f->bx0;
    if ((b > f->bx1))
        b = f->bx1;
    if ((a >= b))
        return;
    gfx_dc_t *dc = f->dc;
    if ((f->color_mode == 0))
        gfx_brush_span(dc, a, b, y);
    else if ((f->color_mode == 1))
        gfx_span(dc, a, b, y, f->c);
    else {
        const uint8_t r = dc->rop2;
        dc->rop2 = GFX_ROP2_COPY;
        gfx_span(dc, a, b, y, f->c);
        dc->rop2 = r;
    }
}

// 標本を取るとき: [xa, xb) に入る標本の列を数えて覆いに足す
static void fill_span_cover(fill_t *f, float xa, float xb) {
    const int32_t sx = (int32_t)f->sx;
    const int32_t bx0 = f->bx0;
    uint8_t *cov = f->cov;
    // 標本の列: x = (j + 0.5) / SUB。[xa, xb) に入る j を数える
    int32_t ja = (int32_t)ceilf(((xa * (float)f->sx) - 0.5f)),
            jb = (int32_t)ceilf(((xb * (float)f->sx) - 0.5f));
    if ((ja < (bx0 * sx)))
        ja = ((bx0 * sx));
    if ((jb > (f->bx1 * sx)))
        jb = ((f->bx1 * sx));
    if ((ja >= jb))
        return;
    const int32_t pa = ((ja / sx)), pb = (((jb - 1) / sx));
    if ((pa < f->cx0))
        f->cx0 = pa;
    if (((pb + 1) > f->cx1))
        f->cx1 = ((pb + 1));
    if ((pa == pb)) {
        cov[(pa - bx0)] = (uint8_t)(cov[(pa - bx0)] + (jb - ja));
        return;
    }
    cov[(pa - bx0)] = (uint8_t)(cov[(pa - bx0)] + (((pa + 1) * sx) - ja));
    for (int32_t px = (pa + 1); (px < pb); (px++))
        cov[(px - bx0)] = (uint8_t)(cov[(px - bx0)] + f->sx);
    cov[(pb - bx0)] = (uint8_t)(cov[(pb - bx0)] + (jb - (pb * sx)));
}

// 1 本の標本の行 ys を塗る（標本を取るときは覆いに足す）
static void fill_sample_row(fill_t *f, int32_t y, float ys) {
    const uint32_t nh = fill_hits(f, ys);
    int32_t wind = 0;
    for (uint32_t i = 0; ((i + 1u) < nh); (i++)) {
        wind += f->hit[i].dir;
        const bool in = (((f->rule == GFX_FILL_EVENODD) ? ((wind & 1) != 0)
                                                        : (wind != 0)));
        if ((!in))
            continue;
        if ((!f->ss))
            fill_span_solid(f, f->hit[i].x, f->hit[(i + 1u)].x, y);
        else
            fill_span_cover(f, f->hit[i].x, f->hit[(i + 1u)].x);
    }
}

// 1 行の覆いを出す: マスクがあればそこへ写し、無ければすぐ描く
static void fill_row_out(fill_t *f, int32_t y, int32_t y0, uint8_t *mask,
                         uint32_t mw) {
    const int32_t cx0 = f->cx0, cx1 = f->cx1, bx0 = f->bx0;
    uint8_t *cov = f->cov;
    if ((mask)) {
        memcpy(((mask + (((uint32_t)(y - y0)) * mw)) + (uint32_t)(cx0 - bx0)),
               (cov + (cx0 - bx0)), (size_t)(cx1 - cx0));
        return;
    }
    if ((!f->aa)) { // マスクを取れなかったときも、灰色は作らない
        for (int32_t x = cx0; (x < cx1); (x++))
            cov[(x - bx0)] =
                (((((uint32_t)cov[(x - bx0)] * 2u) >= f->full) ? (uint8_t)f->full
                                                              : 0u));
    }
    gfx_aa_span(f->dc, cx0, cx1, y, (cov + (cx0 - bx0)), f->full,
                f->color_mode, f->c);
}

// 細線のマスクを仕上げて描く
static void fill_mask_out(const fill_t *f, uint8_t *mask, uint32_t mw,
                          uint32_t mh, int32_t y0) {
    mask_finish(mask, mw, mh, f->full, f->aa);
    for (uint32_t r = 0; (r < mh); (r++)) {
        const uint8_t *m = ((mask + (r * mw)));
        uint32_t a = 0, b = mw;
        while (((a < b) && (!m[a])))
            a++;
        while (((b > a) && (!m[(b - 1u)])))
            b--;
        if ((a < b))
            gfx_aa_span(f->dc, (f->bx0 + (int32_t)a), (f->bx0 + (int32_t)b),
                        (y0 + (int32_t)r), (m + a), f->full, f->color_mode,
                        f->c);
    }
}

static void fill_path_impl(gfx_dc_t *dc, const gfx_path_t *p, unsigned rule,
                           unsigned color_mode, uint32_t c, bool minwidth) {
    if ((((!p) || (p->n < 3u)) || (!p->nc)))
        return;
    if (((color_mode == 0) && (dc->brush_style == GFX_BS_NULL)))
        return;
    edge_t *e = gfx_alloc((p->n * (uint32_t)sizeof *e));
    if ((!e))
        return;
    fill_box_t bb = {1e30f, -1e30f, 1e30f, -1e30f};
    const uint32_t ne = fill_edges(p, e, (&bb));
    if ((!ne)) {
        gfx_free(e);
        return;
    }
    sort_edges(e, ne);
    fill_t f;
    memset((&f), 0, sizeof f);
    f.dc = dc;
    f.rule = rule;
    f.color_mode = color_mode;
    f.c = c;
    f.e = e;
    f.ne = ne;
    f.aa = dc->aa;
    f.ss = (((f.aa) || (minwidth))); // AA でなくても細線を拾う
    f.sx = (((f.ss) ? GFX_AA_SUB : 1u));
    f.sy = (((minwidth) ? 16u : (f.aa ? GFX_AA_SUB : 1u)));
    f.full = (((uint32_t)f.sx * f.sy));
    int32_t y0 = (int32_t)floorf(bb.miny), y1 = (int32_t)ceilf(bb.maxy);
    if ((y0 < dc->clip_y0))
        y0 = dc->clip_y0;
    if ((y1 > dc->clip_y1))
        y1 = dc->clip_y1;
    f.bx0 = (((int32_t)floorf(bb.minx) - 1));
    f.bx1 = (((int32_t)ceilf(bb.maxx) + 1));
    if ((f.bx0 < dc->clip_x0))
        f.bx0 = dc->clip_x0;
    if ((f.bx1 > dc->clip_x1))
        f.bx1 = dc->clip_x1;
    if ((((y0 >= y1) || (f.bx0 >= f.bx1)) ||
         ((f.bx1 - f.bx0) > GFX_SPAN_MAX))) {
        gfx_free(e);
        return;
    }
    f.act = gfx_alloc((ne * 4u));
    f.hit = gfx_alloc((ne * (uint32_t)sizeof *f.hit));
    if (((!f.act) || (!f.hit))) {
        gfx_free(f.act);
        gfx_free(f.hit);
        gfx_free(e);
        return;
    }
    uint8_t cov[GFX_SPAN_MAX];
    f.cov = cov;
    const uint32_t mw = (uint32_t)(f.bx1 - f.bx0), mh = (uint32_t)(y1 - y0);
    uint8_t *mask = NULL;
    // ここへ来るのは y0 < y1 かつ bx0 < bx1 のとき（mw, mh は 1 以上）
    if (((minwidth) && (((uint64_t)mw * mh) <= (256u * 1024u)))) {
        mask = gfx_alloc((mw * mh));
        if (mask)
            memset(mask, 0, (size_t)(mw * mh));
    }
    for (int32_t y = y0; (y < y1); (y++)) {
        if (f.ss)
            memset(cov, 0, (size_t)(f.bx1 - f.bx0));
        f.cx0 = f.bx1;
        f.cx1 = f.bx0;
        for (unsigned s = 0; (s < f.sy); (s++))
            fill_sample_row((&f), y,
                            ((float)y + (((float)s + 0.5f) / (float)f.sy)));
        if ((f.ss && (f.cx0 < f.cx1)))
            fill_row_out((&f), y, y0, mask, mw);
    }
    if (mask) {
        fill_mask_out((&f), mask, mw, mh, y0);
        gfx_free(mask);
    }
    gfx_free(f.hit);
    gfx_free(f.act);
    gfx_free(e);
}

void gfx_fill_path(gfx_dc_t *dc, const gfx_path_t *p, unsigned rule,
                   unsigned color_mode, uint32_t c) {
    fill_path_impl(dc, p, rule, color_mode, c, false);
}

// 細い線を 1 画素に持ち上げて塗る（TrueType の字。AA はそのまま）
void gfx_fill_path_minwidth(gfx_dc_t *dc, const gfx_path_t *p, unsigned rule,
                            unsigned color_mode, uint32_t c) {
    fill_path_impl(dc, p, rule, color_mode, c, true);
}
