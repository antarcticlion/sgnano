/* SGCALC — 80x30 text-plane composer.  Only changed cells are sent to the
 * firmware text plane, which keeps cursor movement cheap. */
#include "screen.h"

#include <string.h>

typedef struct {
    uint32_t cp;
    uint32_t attr;
    uint8_t cont; /* second half of a wide glyph */
} Cell;

static Cell cur[SCR_H][SCR_W];
static Cell prev[SCR_H][SCR_W];
static bool have_prev;
static const sgx_api_t *sgx;
static int prio_x = -1, prio_y = -1;

void scr_set_priority(int x, int y) {
    prio_x = ((((x >= 0) && (x < SCR_W)) ? x : -1));
    prio_y = ((((y >= 0) && (y < SCR_H)) ? y : -1));
}

void scr_init(const sgx_api_t *api) {
    sgx = api;
    have_prev = false;
    memset(prev, 0xff, sizeof prev);
}

void scr_begin(uint32_t attr) {
    for (int y = 0; (y < SCR_H); (y++))
        for (int x = 0; (x < SCR_W); (x++)) {
            cur[y][x].cp = ' ';
            cur[y][x].attr = attr;
            cur[y][x].cont = 0;
        }
}

void scr_clear(uint32_t attr) {
    scr_begin(attr);
}

void scr_put(int x, int y, uint32_t cp, uint32_t attr) {
    if (((((x < 0) || (x >= SCR_W)) || (y < 0)) || (y >= SCR_H)))
        return;
    cur[y][x].cp = ((cp ? cp : ' '));
    cur[y][x].attr = attr;
    cur[y][x].cont = 0;
}

void scr_fill(int x, int y, int w, uint32_t cp, uint32_t attr) {
    for (int i = 0; (i < w); (i++))
        scr_put((x + i), y, cp, attr);
}

static int utf8_next(const char **sp, uint32_t *cp) {
    const unsigned char *s = (const unsigned char *)(*sp);
    if ((!(*s)))
        return 0;
    uint32_t c;
    int n;
    if ((s[0] < 0x80u)) {
        c = s[0];
        n = 1;
    } else if ((((s[0] & 0xe0u) == 0xc0u) && s[1])) {
        c = ((((uint32_t)(s[0] & 0x1fu) << 6) | (s[1] & 0x3fu)));
        n = 2;
    } else if (((((s[0] & 0xf0u) == 0xe0u) && s[1]) && s[2])) {
        c = (((((uint32_t)(s[0] & 0x0fu) << 12) |
               ((uint32_t)(s[1] & 0x3fu) << 6)) |
              (s[2] & 0x3fu)));
        n = 3;
    } else if ((((((s[0] & 0xf8u) == 0xf0u) && s[1]) && s[2]) && s[3])) {
        c = ((((((uint32_t)(s[0] & 0x07u) << 18) |
                ((uint32_t)(s[1] & 0x3fu) << 12)) |
               ((uint32_t)(s[2] & 0x3fu) << 6)) |
              (s[3] & 0x3fu)));
        n = 4;
    } else {
        c = '?';
        n = 1;
    }
    *sp += n;
    *cp = c;
    return n;
}

static bool glyph_half(uint32_t cp) {
    uint16_t rows[16];
    bool half = true;
    if (((sgx && sgx->font_glyph) && sgx->font_glyph(cp, rows, (&half))))
        return half;
    return ((cp < 0x1100u));
}

int scr_utf8_next(const char **sp, uint32_t *cp) {
    return utf8_next(sp, cp);
}

int scr_char_width(uint32_t cp) {
    return ((glyph_half(cp) ? 1 : 2));
}

static int puts_limited(int x, int y, const char *s, int max_w, uint32_t attr,
                        bool translate) {
    int used = 0;
    const char *tr =
        ((((translate && sgx) && sgx->translate) ? sgx->translate(s) : s));
    const char *p = tr;
    while (((p && (*p)) && (used < max_w))) {
        uint32_t cp = 0;
        utf8_next((&p), (&cp));
        if (((cp < 0x20u) || (cp == 0x7fu)))
            cp = ' ';
        const int w = ((glyph_half(cp) ? 1 : 2));
        if (((used + w) > max_w))
            break;
        scr_put((x + used), y, cp, attr);
        if ((w == 2)) {
            if ((((x + used) + 1) < SCR_W)) {
                cur[y][((x + used) + 1)].cp = ' ';
                cur[y][((x + used) + 1)].attr = attr;
                cur[y][((x + used) + 1)].cont = 1;
            }
        }
        used += w;
    }
    return used;
}

int scr_puts_limited(int x, int y, const char *s, int max_w, uint32_t attr) {
    return puts_limited(x, y, s, max_w, attr, true);
}

/* Draw text that is already translated (or data such as a cell value or file name). */
int scr_puts_raw_limited(int x, int y, const char *s, int max_w,
                         uint32_t attr) {
    return puts_limited(x, y, s, max_w, attr, false);
}

int scr_puts(int x, int y, const char *s, uint32_t attr) {
    return scr_puts_limited(x, y, s, (SCR_W - x), attr);
}

int scr_puts_raw(int x, int y, const char *s, uint32_t attr) {
    return scr_puts_raw_limited(x, y, s, (SCR_W - x), attr);
}

void scr_flush(void) {
    if ((!sgx))
        return;
    /* The cursor (or the active menu item) goes first: the old cell is
     * cleared after the new one is visible, so a moved cursor does not
     * disappear for a frame (2026-12-01). */
    if (((prio_x >= 0) && (prio_y >= 0))) {
        const Cell *c = (&cur[prio_y][prio_x]);
        const Cell *o = (&prev[prio_y][prio_x]);
        if (((!c->cont) &&
             ((((!have_prev) || (c->cp != o->cp)) || (c->attr != o->attr)) ||
              o->cont)))
            sgx->text_put((unsigned)prio_x, (unsigned)prio_y, c->cp, c->attr);
    }
    for (int y = 0; (y < SCR_H); (y++)) {
        for (int x = 0; (x < SCR_W); (x++)) {
            const Cell *c = (&cur[y][x]);
            const Cell *o = (&prev[y][x]);
            if (c->cont)
                continue;
            if ((((have_prev && (c->cp == o->cp)) && (c->attr == o->attr)) &&
                 (!o->cont)))
                continue;
            sgx->text_put((unsigned)x, (unsigned)y, c->cp, c->attr);
        }
    }
    memcpy(prev, cur, sizeof cur);
    have_prev = true;
}

void scr_invalidate(void) {
    have_prev = false;
    memset(prev, 0xff, sizeof prev);
}
