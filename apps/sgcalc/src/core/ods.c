/* SGCALC — LibreOffice Calc import/export.
 *
 * Writing uses the ODF 1.2 spreadsheet vocabulary.  A normal .ods gets a
 * minimal ZIP container (mimetype, manifest, content.xml); flat .fods writes
 * the same document as one XML file.  Reading accepts both containers and
 * LibreOffice's usual deflated ZIP entries.
 *
 * Only the first sheet is imported/exported.
 */
#include "ods.h"
#include "zip.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- XML out */

static bool xml_text(Buf *b, const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; (*p); (p++)) {
        switch ((*p)) {
        case '&':
            if ((!buf_puts(b, "&amp;")))
                return false;
            break;
        case '<':
            if ((!buf_puts(b, "&lt;")))
                return false;
            break;
        case '>':
            if ((!buf_puts(b, "&gt;")))
                return false;
            break;
        case '"':
            if ((!buf_puts(b, "&quot;")))
                return false;
            break;
        case '\'':
            if ((!buf_puts(b, "&apos;")))
                return false;
            break;
        case '\n':
            if ((!buf_puts(b, "<text:line-break/>")))
                return false;
            break;
        case '\r':
            break;
        default:
            if ((((*p) < 0x20u) && ((*p) != '\t'))) {
                if ((!buf_putc(b, ' ')))
                    return false;
            } else if ((!buf_putc(b, (char)(*p))))
                return false;
        }
    }
    return true;
}

/* ---------------------------------------------------------------- formulas */

static bool formula_to_odf(const char *f, Buf *out) {
    if ((!buf_puts(out, "of:=")))
        return false;
    const char *p = f;
    bool in_str = false;
    while ((*p)) {
        if (in_str) {
            if ((!buf_putc(out, (*p))))
                return false;
            if (((*p) == '"')) {
                if ((p[1] == '"')) {
                    if ((!buf_putc(out, (*(++p)))))
                        return false;
                } else
                    in_str = false;
            }
            p++;
            continue;
        }
        if (((*p) == '"')) {
            in_str = true;
            if ((!buf_putc(out, (*(p++)))))
                return false;
            continue;
        }
        if (((((*p) == '$') || (((*p) >= 'A') && ((*p) <= 'Z'))) ||
             (((*p) >= 'a') && ((*p) <= 'z')))) {
            size_t used = 0;
            int row, col;
            if (sc_parse_ref(p, strlen(p), (&row), (&col), (&used))) {
                const char *first = p;
                const char *first_end = ((p + used));
                if ((!buf_puts(out, "[.")))
                    return false;
                if ((!buf_write(out, first, (size_t)(first_end - first))))
                    return false;
                p = first_end;
                if (((*p) == ':')) {
                    size_t used2 = 0;
                    int r2, c2;
                    if (sc_parse_ref((p + 1), strlen((p + 1)), (&r2), (&c2),
                                     (&used2))) {
                        if ((!buf_puts(out, ":.")))
                            return false;
                        if ((!buf_write(out, (p + 1), used2)))
                            return false;
                        p += ((1 + used2));
                    }
                }
                if ((!buf_putc(out, ']')))
                    return false;
                continue;
            }
        }
        if (((*p) == ',')) {
            if ((!buf_putc(out, ';')))
                return false;
            p++;
            continue;
        }
        if ((!buf_putc(out, (*(p++)))))
            return false;
    }
    return true;
}

static void odf_formula_ref(const char *s, size_t n, Buf *out) {
    /* Accept .A1, .$A$1, $Sheet1.A1, 'My sheet'.A1, and ranges split by ':'. */
    size_t start = 0;
    for (size_t i = 0; (i <= n); (i++)) {
        if (((i != n) && (s[i] != ':')))
            continue;
        const char *part = ((s + start));
        const size_t plen = ((i - start));
        const char *dot = NULL;
        for (size_t k = 0; (k < plen); (k++))
            if ((part[k] == '.'))
                dot = ((part + k));
        const char *r = ((dot ? (dot + 1) : part));
        const size_t rlen = ((plen - (size_t)(r - part)));
        if (rlen)
            buf_write(out, r, rlen);
        if ((i != n))
            buf_putc(out, ':');
        start = ((i + 1));
    }
}

static int formula_from_odf(const char *in, char *out, size_t n) {
    if ((((!in) || (!out)) || (!n)))
        return SC_ERR_FORMAT;
    const char *p = in;
    if ((!strncmp(p, "of:=", 4)))
        p += 4;
    else if ((!strncmp(p, "oooc:=", 6)))
        p += 6;
    else {
        const char *eq = strchr(p, '=');
        if ((eq && ((eq - p) < 8)))
            p = ((eq + 1));
    }
    Buf b;
    buf_init((&b));
    bool in_str = false;
    while ((*p)) {
        if (in_str) {
            if ((!buf_putc((&b), (*p)))) {
                buf_free((&b));
                return SC_ERR_NOMEM;
            }
            if (((*p) == '"')) {
                if ((p[1] == '"')) {
                    if ((!buf_putc((&b), (*(++p))))) {
                        buf_free((&b));
                        return SC_ERR_NOMEM;
                    }
                } else
                    in_str = false;
            }
            p++;
            continue;
        }
        if (((*p) == '"')) {
            in_str = true;
            if ((!buf_putc((&b), (*(p++))))) {
                buf_free((&b));
                return SC_ERR_NOMEM;
            }
            continue;
        }
        if (((*p) == '[')) {
            const char *close = strchr((p + 1), ']');
            if (close) {
                odf_formula_ref((p + 1), (size_t)((close - p) - 1), (&b));
                p = ((close + 1));
                continue;
            }
        }
        if (((*p) == ';')) {
            if ((!buf_putc((&b), ','))) {
                buf_free((&b));
                return SC_ERR_NOMEM;
            }
            p++;
            continue;
        }
        if ((!buf_putc((&b), (*(p++))))) {
            buf_free((&b));
            return SC_ERR_NOMEM;
        }
    }
    snprintf(out, n, "%s", (b.p ? b.p : ""));
    buf_free((&b));
    return SC_OK;
}

/* ---------------------------------------------------------------- XML read */

typedef struct {
    bool end, self;
    char name[64];
    char aname[16][48];
    char aval[16][1024];
    int nattr;
} XmlTag;

typedef struct {
    const char *text;
    size_t text_len;
    bool has_tag;
    XmlTag tag;
} XmlEvent;

static void utf8_put(Buf *b, uint32_t cp) {
    if ((cp < 0x80u)) {
        buf_putc(b, (char)cp);
        return;
    }
    if ((cp < 0x800u)) {
        buf_putc(b, (char)(0xc0u | (cp >> 6)));
        buf_putc(b, (char)(0x80u | (cp & 0x3fu)));
        return;
    }
    if ((cp < 0x10000u)) {
        buf_putc(b, (char)(0xe0u | (cp >> 12)));
        buf_putc(b, (char)(0x80u | ((cp >> 6) & 0x3fu)));
        buf_putc(b, (char)(0x80u | (cp & 0x3fu)));
        return;
    }
    buf_putc(b, (char)(0xf0u | (cp >> 18)));
    buf_putc(b, (char)(0x80u | ((cp >> 12) & 0x3fu)));
    buf_putc(b, (char)(0x80u | ((cp >> 6) & 0x3fu)));
    buf_putc(b, (char)(0x80u | (cp & 0x3fu)));
}

static void xml_decode(Buf *b, const char *s, size_t n) {
    for (size_t i = 0; (i < n); (i++)) {
        if ((s[i] != '&')) {
            buf_putc(b, s[i]);
            continue;
        }
        const size_t semi =
            (size_t)(memchr((s + i), ';', (n - i))
                         ? ((const char *)memchr((s + i), ';', (n - i)) - s)
                         : 0);
        if (((!semi) || ((semi - i) > 12u))) {
            buf_putc(b, '&');
            continue;
        }
        const char *e = (((s + i) + 1));
        const size_t el = (((semi - i) - 1u));
        if (((el == 3u) && (!memcmp(e, "amp", 3))))
            buf_putc(b, '&');
        else if (((el == 2u) && (!memcmp(e, "lt", 2))))
            buf_putc(b, '<');
        else if (((el == 2u) && (!memcmp(e, "gt", 2))))
            buf_putc(b, '>');
        else if (((el == 4u) && (!memcmp(e, "quot", 4))))
            buf_putc(b, '"');
        else if (((el == 4u) && (!memcmp(e, "apos", 4))))
            buf_putc(b, '\'');
        else if (((el > 1u) && (e[0] == '#'))) {
            uint32_t cp = 0;
            if (((el > 2u) && ((e[1] == 'x') || (e[1] == 'X')))) {
                for (size_t k = 2; (k < el); (k++)) {
                    const char c = e[k];
                    if (((c >= '0') && (c <= '9')))
                        cp = (((cp * 16u) + (uint32_t)(c - '0')));
                    else if (((c >= 'a') && (c <= 'f')))
                        cp = (((cp * 16u) + (uint32_t)((c - 'a') + 10)));
                    else if (((c >= 'A') && (c <= 'F')))
                        cp = (((cp * 16u) + (uint32_t)((c - 'A') + 10)));
                }
            } else {
                for (size_t k = 1; (k < el); (k++))
                    if (((e[k] >= '0') && (e[k] <= '9')))
                        cp = (((cp * 10u) + (uint32_t)(e[k] - '0')));
            }
            if (cp)
                utf8_put(b, cp);
        } else {
            buf_write(b, (s + i), ((semi - i) + 1u));
        }
        i = semi;
    }
}

static const char *tag_attr(const XmlTag *t, const char *name) {
    for (int i = 0; (i < t->nattr); (i++))
        if ((!strcmp(t->aname[i], name)))
            return t->aval[i];
    return NULL;
}

static int tag_int_attr(const XmlTag *t, const char *name, int def) {
    const char *v = tag_attr(t, name);
    if (((!v) || (!(*v))))
        return def;
    return atoi(v);
}

static bool parse_tag(const char *lt, const char *gt, XmlTag *t) {
    memset(t, 0, sizeof *t);
    const char *p = ((lt + 1));
    if ((p >= gt))
        return false;
    if (((*p) == '/')) {
        t->end = true;
        p++;
    }
    while (((p < gt) && isspace((unsigned char)(*p))))
        p++;
    size_t nl = 0;
    while (((((p < gt) && (!isspace((unsigned char)(*p)))) && ((*p) != '/')) &&
            ((nl + 1u) < sizeof t->name)))
        t->name[(nl++)] = (*(p++));
    t->name[nl] = 0;
    const char *last = ((gt - 1));
    while (((last > lt) && isspace((unsigned char)(*last))))
        last--;
    t->self = (((*last) == '/'));
    while ((p < gt)) {
        while (((p < gt) && (isspace((unsigned char)(*p)) || ((*p) == '/'))))
            p++;
        if (((p >= gt) || ((*p) == '>')))
            break;
        if ((t->nattr >= 16))
            break;
        char *an = t->aname[t->nattr];
        size_t al = 0;
        while (
            ((((p < gt) && ((*p) != '=')) && (!isspace((unsigned char)(*p)))) &&
             ((al + 1u) < 48u)))
            an[(al++)] = (*(p++));
        an[al] = 0;
        while (((p < gt) && isspace((unsigned char)(*p))))
            p++;
        if (((p >= gt) || ((*p) != '=')))
            continue;
        p++;
        while (((p < gt) && isspace((unsigned char)(*p))))
            p++;
        if (((p >= gt) || (((*p) != '"') && ((*p) != '\''))))
            continue;
        const char q = (*(p++));
        const char *vs = p;
        while (((p < gt) && ((*p) != q)))
            p++;
        Buf b;
        buf_init((&b));
        xml_decode((&b), vs, (size_t)(p - vs));
        snprintf(t->aval[t->nattr], sizeof t->aval[t->nattr], "%s",
                 (b.p ? b.p : ""));
        buf_free((&b));
        t->nattr++;
        if ((p < gt))
            p++;
    }
    return ((t->name[0] != 0));
}

static bool xml_next(const char **pp, const char *end, XmlEvent *ev) {
    memset(ev, 0, sizeof *ev);
    const char *p = (*pp);
    while ((p < end)) {
        const char *lt = (const char *)memchr(p, '<', (size_t)(end - p));
        if ((!lt)) {
            ev->text = p;
            ev->text_len = (size_t)(end - p);
            *pp = end;
            return true;
        }
        if ((((lt + 4) <= end) && (!memcmp(lt, "<!--", 4)))) {
            const char *q = ((lt + 4));
            while ((((q + 3) <= end) && memcmp(q, "-->", 3)))
                q++;
            p = ((((q + 3) <= end) ? (q + 3) : end));
            continue;
        }
        if ((((lt + 9) <= end) && (!memcmp(lt, "<![CDATA[", 9)))) {
            const char *q = ((lt + 9));
            while ((((q + 3) <= end) && memcmp(q, "]]>", 3)))
                q++;
            p = ((((q + 3) <= end) ? (q + 3) : end));
            continue;
        }
        if ((((lt + 2) <= end) && (lt[1] == '?'))) {
            const char *q = ((lt + 2));
            while ((((q + 2) <= end) && memcmp(q, "?>", 2)))
                q++;
            p = ((((q + 2) <= end) ? (q + 2) : end));
            continue;
        }
        if ((((lt + 2) <= end) && (lt[1] == '!'))) {
            const char *q = ((lt + 2));
            while (((q < end) && ((*q) != '>')))
                q++;
            p = (((q < end) ? (q + 1) : end));
            continue;
        }
        const char *gt = ((lt + 1));
        char quote = 0;
        while ((gt < end)) {
            const char c = (*gt);
            if (quote) {
                if ((c == quote))
                    quote = 0;
            } else if (((c == '"') || (c == '\'')))
                quote = c;
            else if ((c == '>'))
                break;
            gt++;
        }
        if ((gt >= end)) {
            *pp = end;
            return false;
        }
        ev->text = p;
        ev->text_len = (size_t)(lt - p);
        ev->has_tag = parse_tag(lt, gt, (&ev->tag));
        *pp = ((gt + 1));
        return ((ev->has_tag || (ev->text_len != 0)));
    }
    *pp = end;
    return false;
}

static const char *attr_name(const XmlTag *t, const char *local) {
    for (int i = 0; (i < t->nattr); (i++)) {
        const char *colon = strrchr(t->aname[i], ':');
        const char *n = ((colon ? (colon + 1) : t->aname[i]));
        if ((!strcmp(n, local)))
            return t->aval[i];
    }
    return NULL;
}

static double inches_from_attr(const char *s) {
    if ((!s))
        return -1;
    char *end = NULL;
    double v = strtod(s, (&end));
    if ((end == s))
        return -1;
    while (((*end) && isspace((unsigned char)(*end))))
        end++;
    if ((!strncmp(end, "cm", 2)))
        v /= 2.54;
    else if ((!strncmp(end, "mm", 2)))
        v /= 25.4;
    else if ((!strncmp(end, "pt", 2)))
        v /= 72.0;
    else if ((!strncmp(end, "pc", 2)))
        v /= 6.0;
    return v;
}

/* PC-98 16-colour palette, the same values as video/text.c. */
static const uint8_t PC98[16][3] = {
    {0, 0, 0},  {0, 0, 7},   {7, 0, 0},   {7, 0, 7},    {0, 7, 0},  {0, 7, 7},
    {7, 7, 0},  {7, 7, 7},   {0, 0, 0},   {0, 0, 15},   {15, 0, 0}, {15, 0, 15},
    {0, 15, 0}, {0, 15, 15}, {15, 15, 0}, {15, 15, 15},
};

typedef struct {
    char name[40];
    int width;
} StyleWidth;

typedef struct {
    char name[40];
    uint8_t fg, bg;
} StyleColour;

typedef struct {
    char name[40];
    int height;
} StyleRow;

static uint8_t colour_index(const char *s) {
    unsigned r = 0, g = 0, b = 0;
    if ((!s))
        return SC_DEFAULT_FG;
    if (((*s) == '#'))
        s++;
    if ((strlen(s) >= 6u)) {
        for (int i = 0; (i < 2); (i++)) {
            const char c = s[i];
            r = (((r * 16u) +
                  (unsigned)(((c >= '0') && (c <= '9'))
                                 ? (c - '0')
                                 : (((c >= 'a') && (c <= 'f'))
                                        ? ((c - 'a') + 10)
                                        : (((c >= 'A') && (c <= 'F'))
                                               ? ((c - 'A') + 10)
                                               : 0)))));
        }
        for (int i = 2; (i < 4); (i++)) {
            const char c = s[i];
            g = (((g * 16u) +
                  (unsigned)(((c >= '0') && (c <= '9'))
                                 ? (c - '0')
                                 : (((c >= 'a') && (c <= 'f'))
                                        ? ((c - 'a') + 10)
                                        : (((c >= 'A') && (c <= 'F'))
                                               ? ((c - 'A') + 10)
                                               : 0)))));
        }
        for (int i = 4; (i < 6); (i++)) {
            const char c = s[i];
            b = (((b * 16u) +
                  (unsigned)(((c >= '0') && (c <= '9'))
                                 ? (c - '0')
                                 : (((c >= 'a') && (c <= 'f'))
                                        ? ((c - 'a') + 10)
                                        : (((c >= 'A') && (c <= 'F'))
                                               ? ((c - 'A') + 10)
                                               : 0)))));
        }
    }
    int best = 0;
    unsigned bestd = 0xFFFFFFFFu;
    for (int i = 0; (i < 16); (i++)) {
        const int pr = ((((int)PC98[i][0] * 255) / 15));
        const int pg = ((((int)PC98[i][1] * 255) / 15));
        const int pb = ((((int)PC98[i][2] * 255) / 15));
        const int dr = (((int)r - pr)), dg = (((int)g - pg)),
                  db = (((int)b - pb));
        const unsigned d = (unsigned)(((dr * dr) + (dg * dg)) + (db * db));
        if ((d < bestd)) {
            bestd = d;
            best = i;
        }
    }
    return (uint8_t)best;
}

static int row_height_from_attr(const char *s) {
    const double in = inches_from_attr(s);
    if ((in <= 0))
        return 0;
    int h = (int)lround((in * 6.0)); /* 16px text row at 96dpi */
    if ((h < SC_MIN_HEIGHT))
        h = SC_MIN_HEIGHT;
    if ((h > SC_MAX_HEIGHT))
        h = SC_MAX_HEIGHT;
    return h;
}

static bool same_palette_colour(uint8_t a, uint8_t b) {
    return ((((PC98[a][0] == PC98[b][0]) && (PC98[a][1] == PC98[b][1])) &&
             (PC98[a][2] == PC98[b][2])));
}

/* SGCALC writes cell style names as "ce<fg>_<bg>".  The palette has two
 * black entries (0 and 8), so an RGB round-trip alone would fold 8 into 0.
 * Use the style name when it agrees with the colour we resolved. */
static void style_colour_name(const char *name, uint8_t *fg, uint8_t *bg) {
    unsigned nf = 0, nb = 0;
    char tail = 0;
    if (((!name) || (sscanf(name, "ce%u_%u%c", (&nf), (&nb), (&tail)) != 2)))
        return;
    if (((nf > 15) || (nb > 15)))
        return;
    if (((!same_palette_colour((uint8_t)nf, (*fg))) ||
         (!same_palette_colour((uint8_t)nb, (*bg)))))
        return;
    *fg = (uint8_t)nf;
    *bg = (uint8_t)nb;
}

static void style_colour_add(StyleColour *st, int *n, const char *name,
                             uint8_t fg, uint8_t bg) {
    if ((((!name) || (!(*name))) || ((*n) >= 64)))
        return;
    style_colour_name(name, (&fg), (&bg));
    for (int i = 0; (i < (*n)); (i++))
        if ((!strcmp(st[i].name, name))) {
            st[i].fg = fg;
            st[i].bg = bg;
            return;
        }
    snprintf(st[(*n)].name, sizeof st[(*n)].name, "%s", name);
    st[(*n)].fg = fg;
    st[(*n)].bg = bg;
    (*n)++;
}

static const StyleColour *style_colour_find(const StyleColour *st, int n,
                                            const char *name) {
    if ((!name))
        return NULL;
    for (int i = 0; (i < n); (i++))
        if ((!strcmp(st[i].name, name)))
            return (&st[i]);
    return NULL;
}

static void style_row_add(StyleRow *st, int *n, const char *name, int height) {
    if (((((!name) || (!(*name))) || (height <= 0)) || ((*n) >= 16)))
        return;
    for (int i = 0; (i < (*n)); (i++))
        if ((!strcmp(st[i].name, name))) {
            st[i].height = height;
            return;
        }
    snprintf(st[(*n)].name, sizeof st[(*n)].name, "%s", name);
    st[(*n)].height = height;
    (*n)++;
}

static int style_row_find(const StyleRow *st, int n, const char *name) {
    if ((!name))
        return 0;
    for (int i = 0; (i < n); (i++))
        if ((!strcmp(st[i].name, name)))
            return st[i].height;
    return 0;
}

static void style_add(StyleWidth *st, int *n, const char *name, double inches) {
    if ((((!name) || (!(*name))) || ((*n) >= 32)))
        return;
    int w = (int)lround(((inches - 0.2) / 0.09));
    if ((w < SC_MIN_WIDTH))
        w = SC_MIN_WIDTH;
    if ((w > SC_MAX_WIDTH))
        w = SC_MAX_WIDTH;
    for (int i = 0; (i < (*n)); (i++))
        if ((!strcmp(st[i].name, name))) {
            st[i].width = w;
            return;
        }
    snprintf(st[(*n)].name, sizeof st[(*n)].name, "%s", name);
    st[(*n)].width = w;
    (*n)++;
}

static int style_find(const StyleWidth *st, int n, const char *name) {
    if ((!name))
        return 0;
    for (int i = 0; (i < n); (i++))
        if ((!strcmp(st[i].name, name)))
            return st[i].width;
    return 0;
}

/* Read a cell body up to its end tag. */
static int cell_text(const char **pp, const char *end, Buf *out) {
    int para = 0;
    bool have_para = false;
    while (((*pp) < end)) {
        XmlEvent ev;
        if ((!xml_next(pp, end, (&ev))))
            break;
        if ((ev.text_len && (para > 0)))
            xml_decode(out, ev.text, ev.text_len);
        if ((!ev.has_tag))
            continue;
        const XmlTag *t = (&ev.tag);
        if (t->end) {
            if (((!strcmp(t->name, "table:table-cell")) ||
                 (!strcmp(t->name, "table:covered-table-cell"))))
                return 0;
            if ((!strcmp(t->name, "text:p"))) {
                if ((para > 0))
                    para--;
            }
            continue;
        }
        if (t->self) {
            if ((!strcmp(t->name, "text:s"))) {
                if ((para > 0)) {
                    int n = tag_int_attr(t, "text:c", 1);
                    if ((n < 0))
                        n = 0;
                    if ((n > 1024))
                        n = 1024;
                    for (int i = 0; (i < n); (i++))
                        buf_putc(out, ' ');
                }
            } else if ((!strcmp(t->name, "text:tab"))) {
                if ((para > 0))
                    buf_putc(out, '\t');
            } else if ((!strcmp(t->name, "text:line-break"))) {
                if ((para > 0))
                    buf_putc(out, '\n');
            }
            continue;
        }
        if (((!strcmp(t->name, "text:p")) || (!strcmp(t->name, "text:h")))) {
            if ((have_para && out->len))
                buf_putc(out, '\n');
            have_para = true;
            para++;
        }
    }
    return 0;
}

static int parse_ods_xml(ScSheet *s, const char *xml, size_t len,
                         const char *what) {
    (void)what;
    sc_clear(s);
    const char *p = xml;
    const char *end = ((xml + len));
    StyleWidth styles[32];
    int nstyles = 0;
    StyleColour colours[64];
    int ncolours = 0;
    StyleRow rowstyles[16];
    int nrowstyles = 0;
    char cur_style[40] = {0};
    char cur_family[32] = {0};
    uint8_t cur_fg = SC_DEFAULT_FG, cur_bg = SC_DEFAULT_BG;
    bool cur_has_fg = false, cur_has_bg = false;
    int cur_rowh = 0;
    bool table = false;
    int row = 0, col = 0, defcol = 0;
    int row_repeat = 1;
    bool row_open = false;
    int name_set = 0;

    while ((p < end)) {
        XmlEvent ev;
        if ((!xml_next((&p), end, (&ev))))
            break;
        if ((!ev.has_tag))
            continue;
        const XmlTag *t = (&ev.tag);
        if ((!table)) {
            if (((!t->end) && (!strcmp(t->name, "style:style")))) {
                const char *fam = attr_name(t, "family");
                const char *nm = attr_name(t, "name");
                snprintf(cur_style, sizeof cur_style, "%s", (nm ? nm : ""));
                snprintf(cur_family, sizeof cur_family, "%s", (fam ? fam : ""));
                cur_fg = SC_DEFAULT_FG;
                cur_bg = SC_DEFAULT_BG;
                cur_has_fg = ((cur_has_bg = false));
                cur_rowh = 0;
            } else if ((t->end && (!strcmp(t->name, "style:style")))) {
                if (((!strcmp(cur_family, "table-cell")) &&
                     (cur_has_fg || cur_has_bg)))
                    style_colour_add(colours, (&ncolours), cur_style, cur_fg,
                                     cur_bg);
                else if (((!strcmp(cur_family, "table-row")) && cur_rowh))
                    style_row_add(rowstyles, (&nrowstyles), cur_style,
                                  cur_rowh);
                cur_style[0] = 0;
                cur_family[0] = 0;
            } else if ((((!t->end) &&
                         (!strcmp(t->name, "style:table-column-properties"))) &&
                        cur_style[0])) {
                const char *w = attr_name(t, "column-width");
                double in = inches_from_attr(w);
                if (((in > 0) && (!strcmp(cur_family, "table-column"))))
                    style_add(styles, (&nstyles), cur_style, in);
            } else if ((((!t->end) &&
                         (!strcmp(t->name, "style:text-properties"))) &&
                        (!strcmp(cur_family, "table-cell")))) {
                const char *cval = attr_name(t, "color");
                if ((cval && strcmp(cval, "transparent"))) {
                    cur_fg = colour_index(cval);
                    cur_has_fg = true;
                }
            } else if ((((!t->end) &&
                         (!strcmp(t->name, "style:table-cell-properties"))) &&
                        (!strcmp(cur_family, "table-cell")))) {
                const char *cval = attr_name(t, "background-color");
                if ((cval && strcmp(cval, "transparent"))) {
                    cur_bg = colour_index(cval);
                    cur_has_bg = true;
                }
            } else if ((((!t->end) &&
                         (!strcmp(t->name, "style:table-row-properties"))) &&
                        (!strcmp(cur_family, "table-row")))) {
                const int h = row_height_from_attr(attr_name(t, "row-height"));
                if (h)
                    cur_rowh = h;
            } else if (((!t->end) && (!strcmp(t->name, "table:table")))) {
                table = true;
                const char *nm = attr_name(t, "name");
                if ((nm && (!name_set))) {
                    snprintf(s->name, sizeof s->name, "%s", nm);
                    name_set = 1;
                }
                row = 0;
                col = 0;
                defcol = 0;
                if (t->self)
                    break;
            }
            continue;
        }
        if (t->end) {
            if ((!strcmp(t->name, "table:table-row"))) {
                if (row_open) {
                    row += (((row_repeat > 1) ? row_repeat : 1));
                    if ((row > SC_MAX_ROWS))
                        row = SC_MAX_ROWS;
                    row_open = false;
                }
            } else if ((!strcmp(t->name, "table:table"))) {
                break;
            }
            continue;
        }
        if ((!strcmp(t->name, "table:table-column"))) {
            int rep = tag_int_attr(t, "table:number-columns-repeated", 1);
            if ((rep < 1))
                rep = 1;
            const char *sn = attr_name(t, "style-name");
            const int w = style_find(styles, nstyles, sn);
            for (int i = 0; ((i < rep) && (defcol < SC_MAX_COLS));
                 (i++), (defcol++))
                if (w)
                    s->width[defcol] = (uint8_t)w;
            continue;
        }
        if ((!strcmp(t->name, "table:table-row"))) {
            row_repeat = tag_int_attr(t, "table:number-rows-repeated", 1);
            if ((row_repeat < 1))
                row_repeat = 1;
            if ((row_repeat > SC_MAX_ROWS))
                row_repeat = SC_MAX_ROWS;
            const int rh = style_row_find(rowstyles, nrowstyles,
                                          attr_name(t, "style-name"));
            if ((rh && (row < SC_MAX_ROWS))) {
                for (int k = 0; ((k < row_repeat) && ((row + k) < SC_MAX_ROWS));
                     (k++))
                    sc_set_row_height(s, (row + k), rh);
            }
            if (t->self) {
                row += row_repeat;
                if ((row > SC_MAX_ROWS))
                    row = SC_MAX_ROWS;
                continue;
            }
            row_open = true;
            col = 0;
            continue;
        }
        const bool covered = (!strcmp(t->name, "table:covered-table-cell"));
        if (((!strcmp(t->name, "table:table-cell")) || covered)) {
            int rep = tag_int_attr(t, "table:number-columns-repeated", 1);
            if ((rep < 1))
                rep = 1;
            Buf txt;
            buf_init((&txt));
            if ((!t->self))
                cell_text((&p), end, (&txt));
            if ((txt.len && txt.p)) {
                if ((txt.p[(txt.len - 1)] == '\n')) {
                    txt.len--;
                    txt.p[txt.len] = 0;
                }
            }
            const char *formula = attr_name(t, "formula");
            const char *vtype = attr_name(t, "value-type");
            const char *value = attr_name(t, "value");
            const char *bval = attr_name(t, "boolean-value");
            const StyleColour *cs = style_colour_find(
                colours, ncolours, attr_name(t, "style-name"));
            int e = SC_OK;
            if ((row < SC_MAX_ROWS)) {
                for (int k = 0; ((k < rep) && ((col + k) < SC_MAX_COLS));
                     (k++)) {
                    const int cc = ((col + k));
                    if (covered)
                        continue;
                    if ((formula && (*formula))) {
                        char f[SC_MAX_FORMULA + 1];
                        if ((formula_from_odf(formula, f, sizeof f) == SC_OK))
                            e = sc_set_formula(s, row, cc, f);
                    } else if ((vtype && (((!strcmp(vtype, "float")) ||
                                           (!strcmp(vtype, "percentage"))) ||
                                          (!strcmp(vtype, "currency"))))) {
                        e = sc_set_number(s, row, cc,
                                          (value ? strtod(value, NULL) : 0.0));
                    } else if ((vtype && (!strcmp(vtype, "boolean")))) {
                        e = sc_set_number(s, row, cc,
                                          ((bval && ((!strcmp(bval, "true")) ||
                                                     (!strcmp(bval, "1"))))
                                               ? 1.0
                                               : 0.0));
                    } else if ((vtype && (!strcmp(vtype, "string")))) {
                        e = sc_set_text(s, row, cc, (txt.p ? txt.p : ""));
                    } else if (txt.len) {
                        e = sc_set_text(s, row, cc, (txt.p ? txt.p : ""));
                    }
                    if (((!e) && cs))
                        e = sc_set_style_range(s, row, cc, row, cc, cs->fg,
                                               cs->bg, true, true);
                    if (e) {
                        buf_free((&txt));
                        return e;
                    }
                }
            }
            buf_free((&txt));
            col += rep;
            if ((col > SC_MAX_COLS))
                col = SC_MAX_COLS;
            continue;
        }
        if (((((((!strcmp(t->name, "text:p")) ||
                 (!strcmp(t->name, "text:h"))) ||
                (!strcmp(t->name, "text:s"))) ||
               (!strcmp(t->name, "text:span"))) ||
              (!strcmp(t->name, "text:tab"))) ||
             (!strcmp(t->name, "text:line-break")))) {
            /* Stray paragraph outside a cell: ignore. */
            continue;
        }
    }
    if ((!table))
        return SC_ERR_FORMAT;
    sc_recalc(s);
    return SC_OK;
}

/* ---------------------------------------------------------------- XML write */

static bool cell_style_attr(Buf *b, const ScCell *c) {
    if ((((!c) || (!c->has_style)) ||
         ((c->fg == SC_DEFAULT_FG) && (c->bg == SC_DEFAULT_BG))))
        return true;
    return buf_printf(b, " table:style-name=\"ce%u_%u\"", (unsigned)c->fg,
                      (unsigned)c->bg);
}

static bool row_style_attr(Buf *b, int h) {
    if ((h == SC_DEFAULT_HEIGHT))
        return true;
    return buf_printf(b, " table:style-name=\"ro%d\"", h);
}

static bool ods_body(ScSheet *s, Buf *b) {
    sc_recalc_all(s);
    if ((!buf_puts(b, "<office:automatic-styles>\n")))
        return false;

    for (int w = SC_MIN_WIDTH; (w <= SC_MAX_WIDTH); (w++)) {
        const double in = ((0.2 + (0.09 * (double)w)));
        if (!buf_printf(
                b,
                "<style:style style:name=\"co%d\" style:family=\"table-column\">"
                "<style:table-column-properties style:column-width=\"%.3fin\"/>"
                "</style:style>\n",
                w, in))
            return false;
    }
    for (int h = SC_MIN_HEIGHT; (h <= SC_MAX_HEIGHT); (h++)) {
        const double in = (((double)h / 6.0));
        if (!buf_printf(
                b,
                "<style:style style:name=\"ro%d\" style:family=\"table-row\">"
                "<style:table-row-properties style:row-height=\"%.4fin\" style:use-optimal-row-height=\"false\"/>"
                "</style:style>\n",
                h, in))
            return false;
    }

    bool used_colour[16][16];
    memset(used_colour, 0, sizeof used_colour);
    for (uint32_t i = 0; (i < s->cap); (i++)) {
        const ScSlot *sl = (&s->slots[i]);
        if ((((sl->key == 0) || (sl->key == 0xffffffffu)) || (!sl->cell)))
            continue;
        const ScCell *c = sl->cell;
        if (((!c->has_style) ||
             ((c->fg == SC_DEFAULT_FG) && (c->bg == SC_DEFAULT_BG))))
            continue;
        if (((c->fg < 16) && (c->bg < 16)))
            used_colour[c->fg][c->bg] = true;
    }
    for (int fg = 0; (fg < 16); (fg++)) {
        for (int bg = 0; (bg < 16); (bg++)) {
            if ((!used_colour[fg][bg]))
                continue;
            const unsigned fr = ((((unsigned)PC98[fg][0] * 255u) / 15u));
            const unsigned fgc = ((((unsigned)PC98[fg][1] * 255u) / 15u));
            const unsigned fb = ((((unsigned)PC98[fg][2] * 255u) / 15u));
            const unsigned br = ((((unsigned)PC98[bg][0] * 255u) / 15u));
            const unsigned bgc = ((((unsigned)PC98[bg][1] * 255u) / 15u));
            const unsigned bb = ((((unsigned)PC98[bg][2] * 255u) / 15u));
            if (!buf_printf(
                    b,
                    "<style:style style:name=\"ce%d_%d\" style:family=\"table-cell\">"
                    "<style:text-properties fo:color=\"#%02x%02x%02x\"/>"
                    "<style:table-cell-properties fo:background-color=\"#%02x%02x%02x\"/>"
                    "</style:style>\n",
                    fg, bg, fr, fgc, fb, br, bgc, bb))
                return false;
        }
    }
    if ((!buf_puts(
            b,
            "</office:automatic-styles>\n<office:body><office:spreadsheet>\n")))
        return false;

    if ((!buf_puts(b, "<table:table table:name=\"")))
        return false;
    if ((!xml_text(b, s->name)))
        return false;
    if ((!buf_puts(b, "\">\n")))
        return false;

    int w = -1, run = 0;
    for (int c = 0; (c < SC_MAX_COLS); (c++)) {
        const int cw = ((s->width[c] ? s->width[c] : SC_DEFAULT_WIDTH));
        if ((w < 0)) {
            w = cw;
            run = 1;
        } else if (((cw == w) && (run < 1024)))
            run++;
        else {
            if ((!buf_printf(
                    b,
                    "<table:table-column table:style-name=\"co%d\" table:number-columns-repeated=\"%d\"/>\n",
                    w, run)))
                return false;
            w = cw;
            run = 1;
        }
    }
    if (((w > 0) &&
         (!buf_printf(
             b,
             "<table:table-column table:style-name=\"co%d\" table:number-columns-repeated=\"%d\"/>\n",
             w, run))))
        return false;

    int r0 = 0, c0 = 0, r1 = -1, c1 = -1;
    const bool has = sc_bounds(s, (&r0), (&c0), (&r1), (&c1));
    int rs0 = 0, rs1 = -1;
    const bool has_rows = sc_row_style_bounds(s, (&rs0), (&rs1));
    int maxr = 0, maxc = 0;
    if (has) {
        maxr = r1;
        maxc = c1;
    }
    if ((has_rows && (rs1 > maxr)))
        maxr = rs1;
    if ((has_rows && (!has)))
        maxc = 0;
    int empty_rows = 0;
    for (int r = 0; (r <= maxr); (r++)) {
        const int rh = sc_get_row_height(s, r);
        int last = -1;
        for (int c = 0; (c <= maxc); (c++)) {
            const ScCell *cell = sc_get(s, r, c);
            if ((cell && ((cell->kind != SC_KIND_EMPTY) || cell->has_style)))
                last = c;
        }
        if (((last < 0) && (rh == SC_DEFAULT_HEIGHT))) {
            empty_rows++;
            continue;
        }
        if (empty_rows) {
            if ((!buf_printf(
                    b, "<table:table-row table:number-rows-repeated=\"%d\"/>\n",
                    empty_rows)))
                return false;
            empty_rows = 0;
        }
        if ((last < 0)) {
            Buf er;
            buf_init((&er));
            bool ok = buf_puts((&er), "<table:table-row");
            if (ok)
                ok = row_style_attr((&er), rh);
            if (ok)
                ok = buf_puts((&er), "/>\n");
            if (((!ok) || (!buf_write(b, er.p, er.len)))) {
                buf_free((&er));
                return false;
            }
            buf_free((&er));
            continue;
        }

        Buf row;
        buf_init((&row));
        int col = 0;
        bool ok = buf_puts((&row), "<table:table-row");
        if (ok)
            ok = row_style_attr((&row), rh);
        if (ok)
            ok = buf_puts((&row), ">");
        while ((ok && (col <= last))) {
            const ScCell *cell = sc_get(s, r, col);
            if (((!cell) ||
                 ((cell->kind == SC_KIND_EMPTY) && (!cell->has_style)))) {
                int run2 = 0;
                while ((col <= last)) {
                    const ScCell *q = sc_get(s, r, col);
                    if ((q && ((q->kind != SC_KIND_EMPTY) || q->has_style)))
                        break;
                    run2++;
                    col++;
                }
                ok = buf_printf(
                    (&row),
                    "<table:table-cell table:number-columns-repeated=\"%d\"/>",
                    run2);
                continue;
            }
            if ((cell->kind == SC_KIND_EMPTY)) {
                ok = buf_puts((&row), "<table:table-cell");
                if (ok)
                    ok = cell_style_attr((&row), cell);
                if (ok)
                    ok = buf_puts((&row), "/>");
                col++;
                continue;
            }
            ScValue v = sc_cell_value(s, r, col);
            if ((cell->kind == SC_KIND_FORMULA)) {
                ok = buf_puts((&row), "<table:table-cell table:formula=\"");
                if (ok) {
                    Buf f;
                    buf_init((&f));
                    if ((!formula_to_odf((cell->text ? cell->text : ""),
                                         (&f)))) {
                        buf_free((&f));
                        ok = false;
                    } else if ((!xml_text((&row), (f.p ? f.p : ""))))
                        ok = false;
                    buf_free((&f));
                }
                if (ok)
                    ok = buf_puts((&row), "\"");
                if (ok)
                    ok = cell_style_attr((&row), cell);
                if ((ok && (v.type == SC_V_NUMBER))) {
                    ok = buf_printf(
                        (&row),
                        " office:value-type=\"float\" office:value=\"%.15g\"><text:p>",
                        v.num);
                    if (ok)
                        ok = buf_printf((&row), "%.15g", v.num);
                } else if ((ok && (v.type == SC_V_TEXT))) {
                    ok = buf_puts(
                        (&row),
                        " office:value-type=\"string\"><text:p xml:space=\"preserve\">");
                    if (ok)
                        ok = xml_text((&row), v.text);
                } else {
                    const char *msg =
                        (((v.type == SC_V_ERROR) ? sc_error_text(v.err) : ""));
                    ok = buf_puts(
                        (&row),
                        " office:value-type=\"string\"><text:p xml:space=\"preserve\">");
                    if (ok)
                        ok = xml_text((&row), msg);
                }
                if (ok)
                    ok = buf_puts((&row), "</text:p></table:table-cell>");
            } else if ((cell->kind == SC_KIND_NUMBER)) {
                char num[64];
                snprintf(num, sizeof num, "%.15g", cell->num);
                ok = buf_puts((&row), "<table:table-cell");
                if (ok)
                    ok = cell_style_attr((&row), cell);
                if (ok)
                    ok = buf_printf(
                        (&row),
                        " office:value-type=\"float\" office:value=\"%s\"><text:p>%s</text:p></table:table-cell>",
                        num, num);
            } else {
                ok = buf_puts((&row), "<table:table-cell");
                if (ok)
                    ok = cell_style_attr((&row), cell);
                if (ok)
                    ok = buf_puts(
                        (&row),
                        " office:value-type=\"string\"><text:p xml:space=\"preserve\">");
                if (ok)
                    ok = xml_text((&row), (cell->text ? cell->text : ""));
                if (ok)
                    ok = buf_puts((&row), "</text:p></table:table-cell>");
            }
            col++;
        }
        if (ok)
            ok = buf_puts((&row), "</table:table-row>\n");
        if (((!ok) || (!buf_write(b, row.p, row.len)))) {
            buf_free((&row));
            return false;
        }
        buf_free((&row));
    }
    if (empty_rows) {
        if ((!buf_printf(
                b, "<table:table-row table:number-rows-repeated=\"%d\"/>\n",
                empty_rows)))
            return false;
    }
    if ((!buf_puts(b, "</table:table>\n</office:spreadsheet></office:body>\n")))
        return false;
    return true;
}

static const char ODS_NS[] =
    "xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
    "xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\" "
    "xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\" "
    "xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\" "
    "xmlns:fo=\"urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0\" "
    "xmlns:of=\"urn:oasis:names:tc:opendocument:xmlns:of:1.2\"";

static bool ods_content_doc(ScSheet *s, Buf *b) {
    if (!buf_puts(b, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                     "<office:document-content "))
        return false;
    if ((!buf_puts(b, ODS_NS)))
        return false;
    if ((!buf_puts(b, " office:version=\"1.2\">\n")))
        return false;
    if ((!ods_body(s, b)))
        return false;
    return buf_puts(b, "</office:document-content>\n");
}

static bool ods_flat(ScSheet *s, Buf *b) {
    if (!buf_puts(b, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                     "<office:document "))
        return false;
    if ((!buf_puts(b, ODS_NS)))
        return false;
    if (!buf_puts(
            b,
            " office:mimetype=\"application/vnd.oasis.opendocument.spreadsheet\""
            " office:version=\"1.2\">\n"))
        return false;
    if ((!ods_body(s, b)))
        return false;
    return buf_puts(b, "</office:document>\n");
}

int ods_save(ScSheet *s, Buf *out, bool flat) {
    if (((!s) || (!out)))
        return SC_ERR_RANGE;
    if (flat)
        return ((ods_flat(s, out) ? SC_OK : SC_ERR_NOMEM));

    ZipWriter z;
    zip_writer_init((&z));
    static const char MIME[] = "application/vnd.oasis.opendocument.spreadsheet";
    static const char MANIFEST[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<manifest:manifest xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\" manifest:version=\"1.2\">\n"
        "<manifest:file-entry manifest:full-path=\"/\" manifest:media-type=\"application/vnd.oasis.opendocument.spreadsheet\"/>\n"
        "<manifest:file-entry manifest:full-path=\"content.xml\" manifest:media-type=\"text/xml\"/>\n"
        "</manifest:manifest>\n";
    if ((!zip_add((&z), "mimetype", MIME, (sizeof MIME - 1u)))) {
        zip_writer_free((&z));
        return SC_ERR_NOMEM;
    }
    if ((!zip_add((&z), "META-INF/manifest.xml", MANIFEST,
                  (sizeof MANIFEST - 1u)))) {
        zip_writer_free((&z));
        return SC_ERR_NOMEM;
    }
    if ((!zip_begin_entry((&z), "content.xml"))) {
        zip_writer_free((&z));
        return SC_ERR_NOMEM;
    }
    if ((!ods_content_doc(s, (&z.out)))) {
        zip_writer_free((&z));
        return SC_ERR_NOMEM;
    }
    if (((!zip_end_entry((&z))) || (!zip_finish((&z))))) {
        zip_writer_free((&z));
        return SC_ERR_ZIP;
    }
    *out = z.out;
    z.out.p = NULL;
    z.out.len = ((z.out.cap = 0));
    zip_writer_free((&z));
    return SC_OK;
}

int ods_load(ScSheet *s, const uint8_t *data, size_t len) {
    if ((((!s) || (!data)) || (len < 4u)))
        return SC_ERR_FORMAT;
    if (((((data[0] == 'P') && (data[1] == 'K')) && (data[2] == 3)) &&
         (data[3] == 4))) {
        ZipInfo zi;
        int e = zip_find(data, len, "content.xml", (&zi));
        if (e)
            return e;
        uint8_t *xml = NULL;
        size_t xml_len = 0;
        e = zip_read(data, len, (&zi), (&xml), (&xml_len));
        if (e)
            return e;
        e = parse_ods_xml(s, (const char *)xml, xml_len, "content.xml");
        free(xml);
        return e;
    }
    return parse_ods_xml(s, (const char *)data, len, "flat XML");
}
