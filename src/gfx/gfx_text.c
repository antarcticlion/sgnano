// gfx の文字: TextOut・ExtTextOut・DrawText・大きさを測る（2026-11-13）。
// 字の形は gfx_font_ops_t（種類ごとの口）から 1 ビットで受け、高さに合わせて拡大・縮小（いちばん近い画素）して置く。
// 太字は 1 画素右へずらして重ね、斜体は下ほど左へずらす（約 14 度）。下線・取り消し線。向きは 0 / 90 / 180 / 270 度。
#include "gfx/gfx_int.h"

#include <math.h>
#include <string.h>

void gfx_font_init(gfx_font_t *f, const gfx_font_ops_t *ops, int32_t height,
                   unsigned weight, unsigned flags, unsigned escapement) {
    memset(f, 0, sizeof *f);
    f->ops = ops;
    f->height = (((height > 0) ? height : (int32_t)(ops ? ops->cell_h : 16u)));
    if ((f->height > 512))
        f->height = 512;
    f->weight = (uint16_t)(weight ? weight : GFX_FW_NORMAL);
    f->flags = (uint8_t)flags;
    const unsigned e = ((((((escapement % 3600u) + 450u) / 900u) * 900u) %
                         3600u)); // 一番近い 90 度
    f->escapement = (uint16_t)e;
}
void gfx_set_font(gfx_dc_t *dc, const gfx_font_t *f) {
    dc->font = f;
}
void gfx_set_text(gfx_dc_t *dc, uint32_t color, unsigned align,
                  int32_t char_extra) {
    dc->text_color = ((color & gfx_fmt_mask((&dc->s))));
    dc->text_align = (uint8_t)align;
    dc->char_extra = (int16_t)char_extra;
}

// UTF-8 を 1 字ずつ
static uint32_t utf8_next(const char *s, uint32_t len, uint32_t *i) {
    if (((*i) >= len))
        return 0; // 終わりの先を読まない（監査 H2-14）
    const uint8_t c = (uint8_t)s[(*i)];
    uint32_t cp, n;
    if ((c < 0x80u)) {
        (*i)++;
        return c;
    }
    if (((c & 0xE0u) == 0xC0u)) {
        cp = ((c & 0x1Fu));
        n = 1;
    } else if (((c & 0xF0u) == 0xE0u)) {
        cp = ((c & 0x0Fu));
        n = 2;
    } else if (((c & 0xF8u) == 0xF0u)) {
        cp = ((c & 0x07u));
        n = 3;
    } else {
        (*i)++;
        return 0xFFFDu;
    }
    (*i)++;
    for (uint32_t k = 0; (k < n); (k++)) {
        if ((((*i) >= len) || (((uint8_t)s[(*i)] & 0xC0u) != 0x80u)))
            return 0xFFFDu;
        cp = (((cp << 6) | ((uint8_t)s[(*i)] & 0x3Fu)));
        (*i)++;
    }
    return cp;
}

// 異体字セレクタ（IVS / SVS）。字ではないので、直前の基底字に付ける。
static bool is_vs(uint32_t cp) {
    return ((((cp >= 0xFE00u) && (cp <= 0xFE0Fu))) ||
            (((cp >= 0xE0100u) && (cp <= 0xE01EFu))));
}

// 次の 1 字（基底字）と、その直後の異体字セレクタを読む。孤立したセレクタは飛ばす。
static uint32_t next_glyph(const char *s, uint32_t len, uint32_t *i,
                           uint32_t *vs) {
    uint32_t cp = utf8_next(s, len, i);
    while ((is_vs(cp) && ((*i) < len)))
        cp = utf8_next(s, len, i);
    *vs = 0;
    if ((is_vs(cp)) || (!cp))
        return 0;
    // 【2026-12-04、監査 H2-14】終わりなら続きのセレクタを読まない（s[len] を読んでいた）
    if (((*i) < len)) {
        const uint32_t save = (*i);
        const uint32_t n = utf8_next(s, len, i);
        if ((is_vs(n)))
            *vs = n;
        else
            (*i) = save;
    }
    return cp;
}

typedef struct {
    const gfx_font_t *f;
    float sc;          // 拡大の倍率（高さ / 字の高さ）
    int32_t h, ascent; // 画面での高さ・ベースラインまで
    bool bold, italic;
} fm_t;
static bool fm_init(const gfx_dc_t *dc, fm_t *m) {
    m->f = dc->font;
    if (((!m->f) || (!m->f->ops)))
        return false;
    const unsigned ch =
        ((m->f->cell_h ? m->f->cell_h
                       : (m->f->ops->cell_h ? m->f->ops->cell_h : 16u)));
    const unsigned asc = ((m->f->ascent ? m->f->ascent : m->f->ops->ascent));
    m->h = m->f->height;
    m->sc = (((float)m->h / (float)ch));
    m->ascent = (int32_t)(((float)asc * m->sc) + 0.5f);
    m->bold = ((m->f->weight >= 600u));
    m->italic = (((m->f->flags & GFX_FF_ITALIC) != 0));
    return true;
}
static int32_t adv_of(const fm_t *m, uint32_t cp,
                      uint32_t vs) { // 送り（画素、文字間を含まない）
    const unsigned a =
        ((m->f->ops->advance ? m->f->ops->advance(m->f, cp, vs) : 8u));
    return (((int32_t)(((float)a * m->sc) + 0.5f) +
             (m->bold ? (int32_t)(m->sc + 0.5f) : 0)));
}

// 向きを通して 1 画素
typedef struct {
    gfx_dc_t *dc;
    int32_t ox, oy;
    unsigned esc;
} tw_t;
static void tpx(const tw_t *t, int32_t lx, int32_t ly, uint32_t c) {
    int32_t x, y;
    switch (t->esc) {
    case 900:
        x = ((t->ox + ly));
        y = ((t->oy - lx));
        break;
    case 1800:
        x = ((t->ox - lx));
        y = ((t->oy - ly));
        break;
    case 2700:
        x = ((t->ox - ly));
        y = ((t->oy + lx));
        break;
    default:
        x = ((t->ox + lx));
        y = ((t->oy + ly));
        break;
    }
    gfx_px(t->dc, x, y, c);
}
static void tbox(const tw_t *t, int32_t lx, int32_t ly, int32_t w, int32_t h,
                 uint32_t c) {
    if ((!t->esc)) {
        for (int32_t y = 0; (y < h); (y++))
            gfx_span(t->dc, (t->ox + lx), ((t->ox + lx) + w),
                     ((t->oy + ly) + y), c);
        return;
    }
    for (int32_t y = 0; (y < h); (y++))
        for (int32_t x = 0; (x < w); (x++))
            tpx(t, (lx + x), (ly + y), c);
}

static void decorate(const tw_t *t, const fm_t *m, int32_t lx, int32_t ly,
                     int32_t w);

// ベースラインの画面座標（向きを通す）。lx, ly は字の左上（向きの前）
static void baseline_xy(const tw_t *t, int32_t lx, int32_t ly, int32_t ascent,
                        int32_t *bx, int32_t *by) {
    switch (t->esc) {
    case 900:
        *bx = ((t->ox + ly) + ascent);
        *by = ((t->oy - lx));
        break;
    case 1800:
        *bx = ((t->ox - lx));
        *by = ((t->oy - ly) - ascent);
        break;
    case 2700:
        *bx = ((t->ox - ly) - ascent);
        *by = ((t->oy + lx));
        break;
    default:
        *bx = ((t->ox + lx));
        *by = ((t->oy + ly) + ascent);
        break;
    }
}

// 1 字を (lx, ly) = 字の左上（向きの前の座標）に描く。戻り値は送り
static int32_t draw_glyph(const tw_t *t, const fm_t *m, uint32_t cp,
                          uint32_t vs, int32_t lx, int32_t ly, int32_t advance,
                          bool opaque) {
    if (m->f->ops
            ->draw) { // 輪郭の字（TrueType など）は、ベースラインを渡して任せる
        const bool rot = (t->dc->text_rotate != 0u);
        if ((opaque) && (!rot))
            tbox(t, lx, ly, advance, m->h, t->dc->bk_color);
        int32_t bx, by;
        baseline_xy(t, lx, ly, m->ascent, (&bx), (&by));
        if ((rot)) { // 並びごと回す（最初の字のベースラインの周り）
            // 回す中心は並びのベースラインの頭（TA_BASELINE / TA_BOTTOM のとき ly だけ上がる分も入れる。
            // 以前は t->oy + ascent 固定で、基準を替えると中心がずれた。監査・低）
            const int32_t cx = t->ox, cy = ((t->oy + ly) + m->ascent);
            const float rx = (float)(bx - cx), ry = (float)(by - cy);
            bx = (cx + (int32_t)lroundf(((rx * t->dc->text_rot_cos) -
                                         (ry * t->dc->text_rot_sin))));
            by = (cy + (int32_t)lroundf(((rx * t->dc->text_rot_sin) +
                                         (ry * t->dc->text_rot_cos))));
        }
        m->f->ops->draw(t->dc, m->f, cp, vs, bx, by, t->esc);
        // 下線・取り消し線は並びの終わりに text_run がまとめて引く（ここでも引いていて 2 度になった。監査 M2-20）
        return advance;
    }
    uint32_t rows[64];
    const unsigned ch =
        (((m->f->ops->cell_h <= 64u) ? m->f->ops->cell_h : 64u));
    memset(rows, 0, sizeof rows);
    const unsigned gw =
        ((m->f->ops->glyph ? m->f->ops->glyph(m->f, cp, vs, rows) : 0u));
    if (opaque)
        tbox(t, lx, ly, advance, m->h, t->dc->bk_color);
    if (m->bold)
        for (unsigned r = 0; (r < ch); (r++))
            rows[r] |= ((rows[r] >> 1));
    const int32_t dw = (int32_t)(((float)(gw + (m->bold ? 1u : 0u)) * m->sc) +
                                 0.5f),
                  dh = m->h;
    const uint32_t col = t->dc->text_color;
    for (int32_t v = 0; (v < dh); (v++)) {
        const unsigned sr = (unsigned)((float)v / m->sc);
        if ((sr >= ch))
            break;
        const uint32_t bits = rows[sr];
        if ((!bits))
            continue;
        const int32_t sh = ((m->italic ? ((m->ascent - v) / 4)
                                       : 0)); // 下ほど左（ベースラインで 0）
        for (int32_t u = 0; (u < dw); (u++)) {
            const unsigned sc = (unsigned)((float)u / m->sc);
            if (((sc < 32u) && ((bits >> (31u - sc)) & 1u)))
                tpx(t, ((lx + u) + sh), (ly + v), col);
        }
    }
    return advance;
}
static void decorate(const tw_t *t, const fm_t *m, int32_t lx, int32_t ly,
                     int32_t w) {
    const int32_t th = (((m->h >= 32) ? (m->h / 16) : 1));
    if ((m->f->flags &
         GFX_FF_UNDERLINE)) { // ベースラインのすぐ下。字の箱の中に収める（8x8 は最下行）
        int32_t uy = ((m->ascent + ((th > 1) ? th : 1)));
        if ((uy > (m->h - th)))
            uy = ((m->h - th));
        tbox(t, lx, (ly + uy), w, th, t->dc->text_color);
    }
    if ((m->f->flags & GFX_FF_STRIKEOUT))
        tbox(t, lx, ((ly + (m->h / 2)) - (th / 2)), w, th, t->dc->text_color);
}

static int32_t run_width(const gfx_dc_t *dc, const fm_t *m, const char *s,
                         uint32_t len, const int32_t *dx) {
    int32_t w = 0;
    uint32_t i = 0, k = 0;
    while ((i < len)) {
        uint32_t vs = 0;
        const uint32_t cp = next_glyph(s, len, (&i), (&vs));
        if ((!cp))
            continue;
        w += ((dx ? dx[k] : (adv_of(m, cp, vs) + dc->char_extra)));
        k++;
    }
    return w;
}
void gfx_text_extent(const gfx_dc_t *dc, const char *s, uint32_t len,
                     int32_t *w, int32_t *h) {
    fm_t m;
    if (((!fm_init(dc, (&m))) || (!s))) {
        if (w)
            *w = 0;
        if (h)
            *h = 0;
        return;
    }
    if (w)
        *w = run_width(dc, (&m), s, len, NULL);
    if (h)
        *h = m.h;
}

// 1 行（改行を含まない）を描く。(x, y) は揃えの基準
static void text_run(gfx_dc_t *dc, int32_t x, int32_t y, const char *s,
                     uint32_t len, const int32_t *dx, bool opaque) {
    fm_t m;
    if ((((!fm_init(dc, (&m))) || (!s)) || (!len)))
        return;
    const int32_t total = run_width(dc, (&m), s, len, dx);
    int32_t lx = 0, ly = 0;
    const unsigned ha = ((dc->text_align & 3u));
    if ((ha == GFX_TA_CENTER))
        lx = (((-total) / 2));
    else if ((ha == GFX_TA_RIGHT))
        lx = (-total);
    if ((dc->text_align & GFX_TA_BASELINE))
        ly = (-m.ascent);
    else if ((dc->text_align & GFX_TA_BOTTOM))
        ly = (-m.h);
    const tw_t t = {dc, x, y, m.f->escapement};
    const int32_t start = lx;
    uint32_t i = 0, k = 0;
    while ((i < len)) {
        uint32_t vs = 0;
        const uint32_t cp = next_glyph(s, len, (&i), (&vs));
        if ((!cp))
            continue;
        const int32_t a =
            ((dx ? dx[k] : (adv_of((&m), cp, vs) + dc->char_extra)));
        draw_glyph((&t), (&m), cp, vs, lx, ly, a, opaque);
        lx += a;
        k++;
    }
    // 回した輪郭の字には水平の線を引かない（監査 M2-20）
    if ((!(m.f->ops->draw && dc->text_rotate)))
        decorate((&t), (&m), start, ly, (lx - start));
}
void gfx_text_out(gfx_dc_t *dc, int32_t x, int32_t y, const char *s,
                  uint32_t len) {
    text_run(dc, x, y, s, len, NULL, (dc->bk_mode == GFX_BK_OPAQUE));
}
void gfx_ext_text_out(gfx_dc_t *dc, int32_t x, int32_t y, unsigned opt,
                      const int32_t *rect, const char *s, uint32_t len,
                      const int32_t *dx) {
    const int32_t c0 = dc->clip_x0, c1 = dc->clip_y0, c2 = dc->clip_x1,
                  c3 = dc->clip_y1;
    if ((rect && (opt & GFX_ETO_OPAQUE)))
        gfx_fill_rect(dc, rect[0], rect[1], rect[2], rect[3], dc->bk_color);
    if ((rect && (opt & GFX_ETO_CLIPPED))) {
        if ((rect[0] > dc->clip_x0))
            dc->clip_x0 = rect[0];
        if ((rect[1] > dc->clip_y0))
            dc->clip_y0 = rect[1];
        if ((rect[2] < dc->clip_x1))
            dc->clip_x1 = rect[2];
        if ((rect[3] < dc->clip_y1))
            dc->clip_y1 = rect[3];
    }
    // 長方形を塗ったなら字の背景は塗らない（GDI の ExtTextOut は ETO_OPAQUE のときだけ背景を塗る）
    if (((dc->clip_x0 < dc->clip_x1) && (dc->clip_y0 < dc->clip_y1)))
        text_run(dc, x, y, s, len, dx, false);
    dc->clip_x0 = c0;
    dc->clip_y0 = c1;
    dc->clip_x1 = c2;
    dc->clip_y1 = c3;
}

// ---- DrawText ----
static bool is_wide(uint32_t cp) {
    return ((cp >= 0x2E80u));
} // 漢字・かななどは字の境で折り返してよい
// s[a, b) を行に分けて、行ごとに fn を呼ぶ。行の数を返す
typedef void (*line_fn)(void *u, const char *s, uint32_t a, uint32_t b,
                        int32_t width, unsigned line);
static unsigned split_lines(const gfx_dc_t *dc, const fm_t *m, const char *s,
                            uint32_t len, int32_t maxw, unsigned flags,
                            line_fn fn, void *u) {
    unsigned n = 0;
    uint32_t i = 0;
    while ((i <= len)) {
        // 1 行の終わりを探す
        uint32_t a = i, j = i, last_break = 0xFFFFFFFFu, end = len;
        int32_t w = 0;
        bool hard = false;
        while ((j < len)) {
            uint32_t q = j, vs = 0;
            const uint32_t cp = next_glyph(s, len, (&q), (&vs));
            if ((!cp)) { // 孤立したセレクタ・NUL は飛ばす（j は進める）
                j = q;
                continue;
            }
            if (((!(flags & GFX_DT_SINGLELINE)) &&
                 ((cp == '\n') || (cp == '\r')))) {
                end = j;
                hard = true;
                break;
            }
            const int32_t aw = ((adv_of(m, cp, vs) + dc->char_extra));
            if (((((flags & GFX_DT_WORDBREAK) && (maxw > 0)) &&
                  ((w + aw) > maxw)) &&
                 (j > a))) {
                if ((cp == ' ')) {
                    end = j;
                    break;
                } // 空白で折る（空白は捨てる）
                if ((last_break != 0xFFFFFFFFu)) {
                    end = last_break;
                    break;
                }
                end = j;
                break; // 折れる所が無い: 字の境で
            }
            if ((cp == ' '))
                last_break = j;
            else if ((is_wide(cp) && (j > a)))
                last_break = j; // 行の頭では折らない（幅が 1 字より狭いと進まず止まらなかった。監査 H2-13）
            w += aw;
            j = q;
        }
        if (((j >= len) && (!hard)))
            end = len;
        // 行の幅を数え直す（末尾の空白は数えない）
        uint32_t e2 = end;
        while (((e2 > a) && (s[(e2 - 1u)] == ' ')))
            e2--;
        if (fn)
            fn(u, s, a, e2, run_width(dc, m, (s + a), (e2 - a), NULL), n);
        n++;
        if ((end >= len))
            break;
        // 次の行の頭: 改行・折った空白を飛ばす
        i = end;
        if (hard) { // 改行（\r\n・\r・\n）を 1 つ飛ばす
            if ((s[i] == '\r'))
                i++;
            if ((((i < len) && (s[i] == '\n')) &&
                 ((i == end) || (s[(i - 1u)] == '\r'))))
                i++;
            if ((i == len)) {
                if (fn)
                    fn(u, s, i, i, 0, n);
                n++;
                break;
            } // 最後が改行なら空の行が 1 つ
        } else
            while (((i < len) && (s[i] == ' ')))
                i++; // 折った所の空白を飛ばす
    }
    return n;
}
static void widest_cb(void *u, const char *s, uint32_t a, uint32_t b,
                      int32_t width, unsigned line) {
    (void)s;
    (void)a;
    (void)b;
    (void)line;
    int32_t *w = u;
    if ((width > (*w)))
        *w = width;
}
typedef struct {
    gfx_dc_t *dc;
    const int32_t *r;
    unsigned flags;
    int32_t y0, h;
} dtx_t;
static void draw_line_cb(void *u, const char *s, uint32_t a, uint32_t b,
                         int32_t width, unsigned line) {
    dtx_t *d = u;
    int32_t x = d->r[0];
    const unsigned ha = ((d->flags & 3u));
    if ((ha == GFX_DT_CENTER))
        x = ((d->r[0] + (((d->r[2] - d->r[0]) - width) / 2)));
    else if ((ha == GFX_DT_RIGHT))
        x = ((d->r[2] - width));
    const uint8_t al = d->dc->text_align;
    d->dc->text_align = GFX_TA_LEFT;
    text_run(d->dc, x, (d->y0 + ((int32_t)line * d->h)), (s + a), (b - a), NULL,
             (d->dc->bk_mode == GFX_BK_OPAQUE));
    d->dc->text_align = al;
}
int32_t gfx_draw_text(gfx_dc_t *dc, const char *s, uint32_t len,
                      int32_t rect[4], unsigned flags) {
    fm_t m;
    if ((((!fm_init(dc, (&m))) || (!s)) || (!rect)))
        return 0;
    const int32_t maxw = ((rect[2] - rect[0]));
    const unsigned lines =
        split_lines(dc, (&m), s, len, maxw, flags, NULL, NULL);
    const int32_t total = (((int32_t)lines * m.h));
    if ((flags &
         GFX_DT_CALCRECT)) { // 大きさだけ: rect の右と下を直す（描く時と同じ行の分け方の、一番長い行）
        int32_t widest = 0;
        (void)split_lines(dc, (&m), s, len, maxw, flags, widest_cb, (&widest));
        rect[2] = ((rect[0] + widest));
        rect[3] = ((rect[1] + total));
        return total;
    }
    int32_t y0 = rect[1];
    const unsigned va = ((flags & (GFX_DT_VCENTER | GFX_DT_BOTTOM)));
    if ((va == GFX_DT_VCENTER))
        y0 = ((rect[1] + (((rect[3] - rect[1]) - total) / 2)));
    else if ((va == GFX_DT_BOTTOM))
        y0 = ((rect[3] - total));
    const int32_t c0 = dc->clip_x0, c1 = dc->clip_y0, c2 = dc->clip_x1,
                  c3 = dc->clip_y1;
    if ((!(flags & GFX_DT_NOCLIP))) {
        if ((rect[0] > dc->clip_x0))
            dc->clip_x0 = rect[0];
        if ((rect[1] > dc->clip_y0))
            dc->clip_y0 = rect[1];
        if ((rect[2] < dc->clip_x1))
            dc->clip_x1 = rect[2];
        if ((rect[3] < dc->clip_y1))
            dc->clip_y1 = rect[3];
    }
    if (((dc->clip_x0 < dc->clip_x1) && (dc->clip_y0 < dc->clip_y1))) {
        dtx_t d = {dc, rect, flags, y0, m.h};
        (void)split_lines(dc, (&m), s, len, maxw, flags, draw_line_cb, (&d));
    }
    dc->clip_x0 = c0;
    dc->clip_y0 = c1;
    dc->clip_x1 = c2;
    dc->clip_y1 = c3;
    return total;
}
