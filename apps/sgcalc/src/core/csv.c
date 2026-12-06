/* SGCALC — CSV import/export. */
#include "csv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool needs_quote(const char *s, char delim) {
    if ((!(*s)))
        return false;
    if ((((*s) == ' ') || ((*s) == '\t')))
        return true;
    for (const char *p = s; (*p); (p++)) {
        if ((((((*p) == delim) || ((*p) == '"')) || ((*p) == '\r')) ||
             ((*p) == '\n')))
            return true;
    }
    const size_t n = strlen(s);
    return ((n && ((s[(n - 1)] == ' ') || (s[(n - 1)] == '\t'))));
}

static bool put_field(Buf *out, const char *s, char delim, bool force_quote) {
    const bool q = ((force_quote || needs_quote(s, delim)));
    if ((!q))
        return buf_puts(out, s);
    if ((!buf_putc(out, '"')))
        return false;
    for (const char *p = s; (*p); (p++)) {
        if (((*p) == '"')) {
            if ((!buf_putc(out, '"')))
                return false;
        }
        if ((!buf_putc(out, (*p))))
            return false;
    }
    return buf_putc(out, '"');
}

int csv_save(ScSheet *s, Buf *out) {
    if (((!s) || (!out)))
        return SC_ERR_RANGE;
    sc_recalc_all(s);
    int r0 = 0, c0 = 0, r1 = -1, c1 = -1;
    if ((!sc_bounds(s, (&r0), (&c0), (&r1), (&c1)))) {
        return SC_OK; /* empty file */
    }
    (void)r0;
    (void)c0;
    /* UTF-8 BOM: LibreOffice's CSV import then selects UTF-8 automatically. */
    if ((!buf_write(out, "\xef\xbb\xbf", 3)))
        return SC_ERR_NOMEM;
    static const char delim = ',';
    for (int r = 0; (r <= r1); (r++)) {
        int last = -1;
        for (int c = 0; (c <= c1); (c++)) {
            const ScCell *cell = sc_get(s, r, c);
            if ((cell && (cell->kind != SC_KIND_EMPTY)))
                last = c;
        }
        for (int c = 0; (c <= last); (c++)) {
            if (c) {
                if ((!buf_putc(out, delim)))
                    return SC_ERR_NOMEM;
            }
            const ScCell *cell = sc_get(s, r, c);
            if (((!cell) || (cell->kind == SC_KIND_EMPTY)))
                continue;
            char tmp[SC_MAX_FORMULA + 8];
            if ((cell->kind == SC_KIND_FORMULA)) {
                tmp[0] = '=';
                snprintf((tmp + 1), (sizeof tmp - 1u), "%s",
                         (cell->text ? cell->text : ""));
                if ((!put_field(out, tmp, delim, true)))
                    return SC_ERR_NOMEM;
            } else if ((cell->kind == SC_KIND_NUMBER)) {
                sc_cell_input(cell, tmp, sizeof tmp);
                if ((!put_field(out, tmp, delim, false)))
                    return SC_ERR_NOMEM;
            } else {
                const char *t = ((cell->text ? cell->text : ""));
                char *esc = NULL;
                if ((t[0] == '=')) {
                    size_t n = strlen(t);
                    esc = (char *)malloc((n + 2u));
                    if ((!esc))
                        return SC_ERR_NOMEM;
                    esc[0] = '\'';
                    memcpy((esc + 1), t, (n + 1u));
                    t = esc;
                }
                const bool ok = put_field(out, t, delim, true);
                free(esc);
                if ((!ok))
                    return SC_ERR_NOMEM;
            }
        }
        if ((!buf_puts(out, "\r\n")))
            return SC_ERR_NOMEM;
    }
    return SC_OK;
}

static char detect_delim(const char *p, size_t n) {
    int comma = 0, semi = 0, tab = 0;
    bool q = false;
    for (size_t i = 0; (i < n); (i++)) {
        const char c = p[i];
        if (q) {
            if ((c == '"')) {
                if ((((i + 1u) < n) && (p[(i + 1u)] == '"')))
                    i++;
                else
                    q = false;
            }
        } else if ((c == '"')) {
            q = true;
        } else if (((c == '\n') || (c == '\r'))) {
            break;
        } else if ((c == ','))
            comma++;
        else if ((c == ';'))
            semi++;
        else if ((c == '\t'))
            tab++;
    }
    if (((tab > comma) && (tab >= semi)))
        return '\t';
    if ((semi > comma))
        return ';';
    return ',';
}

static int store_field(ScSheet *s, int row, int col, const char *text,
                       bool quoted) {
    if (((row >= SC_MAX_ROWS) || (col >= SC_MAX_COLS)))
        return SC_OK;
    if ((!(*text))) {
        sc_clear_cell(s, row, col);
        return SC_OK;
    }
    if (((text[0] == '\'') && (text[1] == '=')))
        return sc_set_text(s, row, col, (text + 1));
    if ((quoted && (text[0] != '=')))
        return sc_set_text(s, row, col, text);
    if ((text[0] == '\''))
        return sc_set_text(s, row, col, (text + 1));
    if ((text[0] == '='))
        return sc_set_formula(s, row, col, (text + 1));
    return sc_set_input(s, row, col, text);
}

int csv_load(ScSheet *s, const char *data, size_t len) {
    if (((!s) || ((!data) && len)))
        return SC_ERR_RANGE;
    sc_clear(s);
    size_t i = 0;
    if (((((len >= 3u) && ((unsigned char)data[0] == 0xefu)) &&
          ((unsigned char)data[1] == 0xbbu)) &&
         ((unsigned char)data[2] == 0xbfu)))
        i = 3u;
    const char delim = detect_delim((data + i), (len - i));
    int row = 0, col = 0;
    bool quoted = false, field_quoted = false, field_start = true;
    char small[SC_MAX_TEXT + 1];
    Buf big;
    buf_init((&big));
    size_t flen = 0;
    small[0] = 0;

#define FIELD_PUTC(ch)                                                         \
    do {                                                                       \
        char cc_ = (char)(ch);                                                 \
        if (flen < SC_MAX_TEXT) {                                              \
            if (flen < sizeof small - 1u) {                                    \
                small[flen] = cc_;                                             \
            } else {                                                           \
                if (big.len == 0 && !buf_write(&big, small, flen)) {           \
                    buf_free(&big);                                            \
                    return SC_ERR_NOMEM;                                       \
                }                                                              \
                if (!buf_putc(&big, cc_)) {                                    \
                    buf_free(&big);                                            \
                    return SC_ERR_NOMEM;                                       \
                }                                                              \
            }                                                                  \
            flen++;                                                            \
        }                                                                      \
    } while (0)

    while ((i <= len)) {
        const char c = (((i < len) ? data[i] : '\0'));
        if (quoted) {
            if ((i >= len))
                break;
            if ((c == '"')) {
                if ((((i + 1u) < len) && (data[(i + 1u)] == '"'))) {
                    FIELD_PUTC('"');
                    i += 2u;
                    continue;
                }
                quoted = false;
                i++;
                continue;
            }
            FIELD_PUTC(c);
            i++;
            continue;
        }
        if ((field_start && (c == '"'))) {
            quoted = true;
            field_quoted = true;
            field_start = false;
            i++;
            continue;
        }
        const bool at_end = ((i >= len));
        if ((((at_end || (c == delim)) || (c == '\r')) || (c == '\n'))) {
            const char *text;
            if (big.len) {
                if ((!buf_putc((&big), 0))) {
                    buf_free((&big));
                    return SC_ERR_NOMEM;
                }
                text = big.p;
            } else {
                small[flen] = 0;
                text = small;
            }
            const int e = store_field(s, row, col, text, field_quoted);
            if (e) {
                buf_free((&big));
                return e;
            }
            flen = 0;
            big.len = 0;
            if (big.p)
                big.p[0] = 0;
            small[0] = 0;
            field_start = true;
            field_quoted = false;
            if (at_end)
                break;
            if (((c == '\r') || (c == '\n'))) {
                if ((((c == '\r') && ((i + 1u) < len)) &&
                     (data[(i + 1u)] == '\n')))
                    i++;
                row++;
                col = 0;
                if ((row >= SC_MAX_ROWS))
                    break;
            } else {
                col++;
            }
            i++;
            continue;
        }
        FIELD_PUTC(c);
        field_start = false;
        i++;
    }
    buf_free((&big));
    if (quoted) {
        /* Unterminated quote: accept the text collected so far. */
        if (big.len) {
            if ((!buf_putc((&big), 0))) {
                buf_free((&big));
                return SC_ERR_NOMEM;
            }
            store_field(s, row, col, big.p, field_quoted);
        } else {
            small[flen] = 0;
            store_field(s, row, col, small, field_quoted);
        }
    }
    sc_recalc(s);
    return SC_OK;
#undef FIELD_PUTC
}
