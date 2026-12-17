// less.sgx（2026-12-14）: フルスクリーンページャ。S:/bin/less.sgx から PATH で呼ぶ。
//   less [-N] [-S] [-i] [+NUM] [FILE...]
// パイプ入力（ls -la | less 等）・複数ファイル（:n / :p）・非 TTY 素通し対応。
// テキスト面へ直接描画するため高速・チラツキなしで、終了時に元のシェル画面がそのまま戻る。
#include "sgx_api.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define LESS_MAX (4u * 1024u * 1024u)
#define LESS_MAX_VLINES 131072u
#define LESS_PAT_MAX 64u

#define ATTR_NORM (SGX_T_FG(7) | SGX_T_BG_TRANS)
#define ATTR_LINENO (SGX_T_FG(8) | SGX_T_BG_TRANS)
#define ATTR_MATCH (SGX_T_FG(0) | SGX_T_BG(14))
#define ATTR_STATUS (SGX_T_FG(0) | SGX_T_BG(7))
#define ATTR_TILDE (SGX_T_FG(8) | SGX_T_BG_TRANS)

typedef struct {
    uint32_t off;
    uint32_t len;
    uint32_t lno;
    uint8_t cont;
} vline_t;

static void say(const char *s, unsigned n) {
    sgx->term_write(s, n);
}
static void says(const char *s) {
    say(s, (unsigned)strlen(s));
}
static void errs(const char *s) {
    if (sgx->term_write_err)
        sgx->term_write_err(s, (unsigned)strlen(s));
    else
        says(s);
}

static uint32_t utf8_dec(const char *s, uint32_t rem, uint32_t *cp) {
    const uint8_t c0 = (uint8_t)s[0];
    if ((c0 < 0x80u)) {
        *cp = c0;
        return 1u;
    }
    if ((((c0 & 0xE0u) == 0xC0u) && (rem >= 2u))) {
        *cp = ((((uint32_t)(c0 & 0x1Fu) << 6) | ((uint32_t)s[1] & 0x3Fu)));
        return 2u;
    }
    if ((((c0 & 0xF0u) == 0xE0u) && (rem >= 3u))) {
        *cp = (((((uint32_t)(c0 & 0x0Fu) << 12) |
                 (((uint32_t)s[1] & 0x3Fu) << 6)) |
                ((uint32_t)s[2] & 0x3Fu)));
        return 3u;
    }
    if ((((c0 & 0xF8u) == 0xF0u) && (rem >= 4u))) {
        *cp = ((((((uint32_t)(c0 & 0x07u) << 18) |
                  (((uint32_t)s[1] & 0x3Fu) << 12)) |
                 (((uint32_t)s[2] & 0x3Fu) << 6)) |
                ((uint32_t)s[3] & 0x3Fu)));
        return 4u;
    }
    *cp = '?';
    return 1u;
}

static unsigned cp_width(uint32_t cp) {
    if ((cp < 0x80u))
        return 1u;
    if (((cp >= 0xFF61u) && (cp <= 0xFF9Fu)))
        return 1u;
    if (((cp >= 0x1100u) && (cp <= 0x115Fu)))
        return 2u;
    if (((cp >= 0x2E80u) && (cp <= 0x9FFFu)))
        return 2u;
    if (((cp >= 0xAC00u) && (cp <= 0xD7A3u)))
        return 2u;
    if (((cp >= 0xF900u) && (cp <= 0xFAFFu)))
        return 2u;
    if (((cp >= 0xFE10u) && (cp <= 0xFE6Fu)))
        return 2u;
    if (((cp >= 0xFF01u) && (cp <= 0xFF60u)))
        return 2u;
    if (((cp >= 0xFFE0u) && (cp <= 0xFFE6u)))
        return 2u;
    if ((cp >= 0x20000u))
        return 2u;
    return 1u;
}

static uint32_t csi_len(const char *s, uint32_t rem) {
    if (((rem < 2u) || (s[0] != '\x1b')))
        return 0;
    if ((s[1] != '['))
        return 2u;
    uint32_t i = 2u;
    while ((i < rem)) {
        const uint8_t b = (uint8_t)s[i];
        i++;
        if (((b >= 0x40u) && (b <= 0x7Eu)))
            return i;
    }
    return rem;
}

// 簡易 SGR パース（\x1b[...m の前景色・太字・リセットを反映）
static uint32_t apply_sgr(const char *s, uint32_t len, uint32_t attr) {
    if (((len < 3u) || (s[(len - 1u)] != 'm')))
        return attr;
    uint32_t i = 2u;
    if ((len == 3u))
        return ATTR_NORM;
    while ((i < (len - 1u))) {
        unsigned v = 0;
        while (((i < (len - 1u)) && (s[i] >= '0') && (s[i] <= '9'))) {
            v = (((v * 10u) + (unsigned)(s[i] - '0')));
            i++;
        }
        if (((i < (len - 1u)) && (s[i] == ';'))) {
            i++;
        } else if ((i < (len - 1u))) {
            // 非数字・非 ';' バイト（':' や '?' 等）は読み飛ばして無限ループを防ぐ
            i++;
            continue;
        }
        if ((v == 0u)) {
            attr = ATTR_NORM;
        } else if ((v == 1u)) {
            attr |= SGX_T_BOLD;
        } else if (((v >= 30u) && (v <= 37u))) {
            attr = ((attr & (~0x0Fu)) | SGX_T_FG((v - 30u)));
        } else if (((v >= 90u) && (v <= 97u))) {
            attr = ((attr & (~0x0Fu)) | SGX_T_FG(((v - 90u) + 8u)));
        } else if ((v == 39u)) {
            attr = ((attr & (~0x0Fu)) | SGX_T_FG(7u));
        }
    }
    return attr;
}

static vline_t *build_vlines(const char *buf, uint32_t len, unsigned cols,
                             bool show_num, bool chop, uint32_t *out_n,
                             uint32_t *out_lcount) {
    const unsigned gutter = (show_num ? 7u : 0u);
    const unsigned maxc = ((cols > (gutter + 4u)) ? (cols - gutter) : 4u);
    uint32_t cap = 512u;
    uint32_t n = 0;
    vline_t *vl = sgx->psram_alloc((cap * (uint32_t)sizeof(vline_t)), 4);
    if ((!vl))
        return NULL;

    uint32_t p = 0;
    uint32_t lno = 1u;
    while ((p < len)) {
        uint32_t e = p;
        while (((e < len) && (buf[e] != '\n')))
            e++;
        uint32_t lend = e;
        if (((lend > p) && (buf[(lend - 1u)] == '\r')))
            lend--;
        if (chop) {
            if ((n >= cap)) {
                if ((cap >= LESS_MAX_VLINES))
                    break;
                const uint32_t ncap =
                    (((cap * 2u) <= LESS_MAX_VLINES) ? (cap * 2u)
                                                     : LESS_MAX_VLINES);
                vline_t *nv =
                    sgx->psram_alloc((ncap * (uint32_t)sizeof(vline_t)), 4);
                if ((!nv))
                    break;
                memcpy(nv, vl, (n * sizeof(vline_t)));
                sgx->psram_free(vl);
                vl = nv;
                cap = ncap;
            }
            vl[n].off = p;
            vl[n].len = ((lend - p));
            vl[n].lno = lno;
            vl[n].cont = 0;
            n++;
        } else {
            uint32_t cur = p;
            uint8_t cont = 0;
            do {
                uint32_t s0 = cur;
                unsigned col = 0;
                while ((cur < lend)) {
                    const uint32_t cl = csi_len((buf + cur), (lend - cur));
                    if (cl) {
                        cur += cl;
                        continue;
                    }
                    if ((buf[cur] == '\t')) {
                        const unsigned step = ((8u - (col & 7u)));
                        if ((((col + step) > maxc) && (cur > s0)))
                            break;
                        col += step;
                        cur++;
                        continue;
                    }
                    uint32_t cp = 0;
                    const uint32_t u =
                        utf8_dec((buf + cur), (lend - cur), (&cp));
                    const unsigned w = cp_width(cp);
                    if ((((col + w) > maxc) && (cur > s0)))
                        break;
                    col += w;
                    cur += u;
                }
                if ((n >= cap)) {
                    if ((cap >= LESS_MAX_VLINES))
                        break;
                    const uint32_t ncap =
                        (((cap * 2u) <= LESS_MAX_VLINES) ? (cap * 2u)
                                                         : LESS_MAX_VLINES);
                    vline_t *nv = sgx->psram_alloc(
                        (ncap * (uint32_t)sizeof(vline_t)), 4);
                    if ((!nv))
                        break;
                    memcpy(nv, vl, (n * sizeof(vline_t)));
                    sgx->psram_free(vl);
                    vl = nv;
                    cap = ncap;
                }
                vl[n].off = s0;
                vl[n].len = ((cur - s0));
                vl[n].lno = lno;
                vl[n].cont = cont;
                n++;
                cont = 1u;
            } while (((cur < lend) && (n < LESS_MAX_VLINES)));
        }
        p = (((e < len) ? (e + 1u) : len));
        lno++;
        if ((n >= LESS_MAX_VLINES))
            break;
    }
    *out_n = n;
    *out_lcount = ((lno > 1u) ? (lno - 1u) : 0u);
    return vl;
}

static char lo_ascii(char c) {
    return ((((c >= 'A') && (c <= 'Z')) ? (char)(c + 32) : c));
}

static bool pat_match_at(const char *s, uint32_t rem, const char *pat,
                         uint32_t pl, bool icase) {
    if ((rem < pl))
        return false;
    if ((!icase))
        return (memcmp(s, pat, pl) == 0);
    for (uint32_t i = 0; (i < pl); (i++))
        if ((lo_ascii(s[i]) != lo_ascii(pat[i])))
            return false;
    return true;
}

static bool vline_has_match(const char *buf, const vline_t *v, const char *pat,
                            bool icase) {
    const uint32_t pl = (uint32_t)strlen(pat);
    if (((!pl) || (v->len < pl)))
        return false;
    const char *s = (buf + v->off);
    for (uint32_t i = 0; ((i + pl) <= v->len); (i++)) {
        if (pat_match_at((s + i), (v->len - i), pat, pl, icase))
            return true;
    }
    return false;
}

static void draw_bar(unsigned row, unsigned cols, const char *msg) {
    unsigned c = 0;
    const char *p = msg;
    while (((*p) && (c < cols))) {
        uint32_t cp = 0;
        const uint32_t u = utf8_dec(p, (uint32_t)strlen(p), (&cp));
        const unsigned w = cp_width(cp);
        if (((c + w) > cols))
            break;
        sgx->text_put(c, row, cp, ATTR_STATUS);
        c += w;
        p += u;
    }
    while ((c < cols)) {
        sgx->text_put(c, row, ' ', ATTR_STATUS);
        c++;
    }
}

static void draw_row(unsigned row, unsigned cols, const char *buf,
                     const vline_t *v, bool show_num, unsigned xoff,
                     const char *pat, bool icase) {
    unsigned col = 0;
    if (show_num) {
        char nb[16];
        if (v->cont)
            snprintf(nb, sizeof nb, "       ");
        else
            snprintf(nb, sizeof nb, "%5lu  ", (unsigned long)v->lno);
        for (unsigned i = 0; ((nb[i]) && (col < cols)); (i++)) {
            sgx->text_put(col, row, (uint8_t)nb[i], ATTR_LINENO);
            col++;
        }
    }
    const char *s = (buf + v->off);
    const uint32_t slen = v->len;
    const uint32_t pl = (uint32_t)strlen(pat);
    uint32_t i = 0;
    unsigned vcol = 0;
    uint32_t attr = ATTR_NORM;
    uint32_t hi_end = 0;

    while (((i < slen) && (col < cols))) {
        const uint32_t cl = csi_len((s + i), (slen - i));
        if (cl) {
            attr = apply_sgr((s + i), cl, attr);
            i += cl;
            continue;
        }
        if (((pl > 0u) && (i >= hi_end) &&
             pat_match_at((s + i), (slen - i), pat, pl, icase)))
            hi_end = (i + pl);
        const uint32_t a = ((i < hi_end) ? ATTR_MATCH : attr);

        if ((s[i] == '\t')) {
            const unsigned step = ((8u - (vcol & 7u)));
            for (unsigned t = 0; ((t < step) && (col < cols)); (t++)) {
                if ((vcol >= xoff)) {
                    sgx->text_put(col, row, ' ', a);
                    col++;
                }
                vcol++;
            }
            i++;
            continue;
        }
        uint32_t cp = 0;
        const uint32_t u = utf8_dec((s + i), (slen - i), (&cp));
        const unsigned w = cp_width(cp);
        if ((vcol >= xoff)) {
            if (((col + w) > cols))
                break;
            sgx->text_put(col, row, cp, a);
            col += w;
        }
        vcol += w;
        i += u;
    }
    while ((col < cols)) {
        sgx->text_put(col, row, ' ', ATTR_NORM);
        col++;
    }
}

static void draw_screen(unsigned rows, unsigned cols, const char *buf,
                        const vline_t *vl, uint32_t nv, uint32_t top,
                        bool show_num, unsigned xoff, const char *pat,
                        bool icase, const char *status) {
    const unsigned body = ((rows > 1u) ? (rows - 1u) : 1u);
    for (unsigned r = 0; (r < body); (r++)) {
        const uint32_t idx = (top + r);
        if ((idx < nv)) {
            draw_row(r, cols, buf, (&vl[idx]), show_num, xoff, pat, icase);
        } else {
            sgx->text_put(0, r, '~', ATTR_TILDE);
            for (unsigned c = 1u; (c < cols); (c++))
                sgx->text_put(c, r, ' ', ATTR_NORM);
        }
    }
    draw_bar(body, cols, status);
}

static void show_help(unsigned rows, unsigned cols) {
    static const char *const H[] = {
        "  less - pager key summary",
        "",
        "  j / Down / Enter / e   Forward one line",
        "  k / Up / y             Backward one line",
        "  Space / f / PgDn       Forward one page",
        "  b / PgUp               Backward one page",
        "  d / u                  Forward / backward half page",
        "  g / < / Home           Go to top (Ng: go to line N)",
        "  G / > / End            Go to end (NG: go to line N)",
        "  Left / Right           Horizontal scroll (with -S)",
        "  /pattern               Search forward",
        "  ?pattern               Search backward",
        "  n / N                  Repeat search forward / backward",
        "  =                      Show file and line position",
        "  :n / :p                Next / previous file",
        "  q / ESC / Ctrl-C       Quit",
    };
    const unsigned body = ((rows > 1u) ? (rows - 1u) : 1u);
    for (unsigned r = 0; (r < body); (r++)) {
        const char *s = ((r < (sizeof H / sizeof H[0])) ? H[r] : "");
        unsigned c = 0;
        while (((c < cols) && (s[c]))) {
            sgx->text_put(c, r, (uint8_t)s[c], ATTR_NORM);
            c++;
        }
        while ((c < cols)) {
            sgx->text_put(c, r, ' ', ATTR_NORM);
            c++;
        }
    }
    draw_bar(body, cols, " HELP -- press any key to return ");
    (void)sgx->key(true);
}

static bool read_prompt_bar(unsigned row, unsigned cols, char prefix,
                            char *out, unsigned max) {
    unsigned n = 0;
    char line[96];
    for (;;) {
        snprintf(line, sizeof line, "%c%.*s_", prefix, (int)n, out);
        draw_bar(row, cols, line);
        const int k = ((sgx->key(true) & (~SGX_KEY_UART)));
        if (((k == SGX_KEY_ESC) || (k == 3)))
            return false;
        if (((k == SGX_KEY_ENTER) || (k == '\n'))) {
            out[n] = 0;
            return (n > 0);
        }
        if (((k == SGX_KEY_BS) || (k == 127))) {
            if ((n > 0))
                n--;
            continue;
        }
        if ((((k >= 0x20) && (k < 0x7F)) && ((n + 1u) < max))) {
            out[n] = (char)k;
            n++;
        }
    }
}

static char *read_stdin_all(uint32_t *out_len) {
    uint32_t cap = 16384u;
    uint32_t n = 0;
    char *p = sgx->psram_alloc((cap + 1u), 4);
    if ((!p))
        return NULL;
    for (;;) {
        if ((n >= LESS_MAX))
            break;
        if (((cap < LESS_MAX) && ((cap - n) < 4096u))) {
            uint32_t ncap = (cap * 2u);
            if ((ncap > LESS_MAX))
                ncap = LESS_MAX;
            char *np = sgx->psram_alloc((ncap + 1u), 4);
            if ((!np))
                break;
            memcpy(np, p, n);
            sgx->psram_free(p);
            p = np;
            cap = ncap;
        }
        uint32_t ask = (cap - n);
        if ((ask > 4096u))
            ask = 4096u;
        const int got = sgx->stdin_read((p + n), ask);
        if ((got <= 0))
            break;
        n += (uint32_t)got;
    }
    p[n] = 0;
    *out_len = n;
    return p;
}

// 戻り値: 0=終了, 1=次のファイルへ(:n), -1=前のファイルへ(:p)
static int run_less_buf(const char *buf, uint32_t len, const char *label,
                        int fidx, int ftotal, bool show_num, bool chop,
                        bool icase, uint32_t start_line) {
    if ((!sgx->stdout_is_tty())) {
        if (len)
            say(buf, len);
        return 0;
    }

    unsigned cols = sgx->text_cols();
    unsigned rows = sgx->text_rows();
    if ((cols < 20u))
        cols = 80u;
    if ((rows < 5u))
        rows = 29u;
    const unsigned body = (rows - 1u);

    uint32_t nv = 0, lcount = 0;
    vline_t *vl =
        build_vlines(buf, len, cols, show_num, chop, (&nv), (&lcount));
    if ((!vl)) {
        errs("less: out of memory\n");
        return 0;
    }

    const uint32_t max_top = ((nv > body) ? (nv - body) : 0u);
    uint32_t top = 0;
    if ((start_line > 1u)) {
        while (((top < max_top) && (vl[top].lno < start_line)))
            top++;
    }
    unsigned xoff = 0;
    char pat[LESS_PAT_MAX];
    pat[0] = 0;
    int search_dir = 1;
    uint32_t num_acc = 0;
    char custom_msg[128];
    custom_msg[0] = 0;

    int action = 0;
    for (;;) {
        char bar[128];
        if (custom_msg[0]) {
            snprintf(bar, sizeof bar, "%s", custom_msg);
            custom_msg[0] = 0;
        } else {
            const uint32_t bot = (((top + body) < nv) ? (top + body) : nv);
            const unsigned pct =
                ((nv > 0u) ? (unsigned)((((uint64_t)bot * 100u) + (nv / 2u)) /
                                        nv)
                           : 100u);
            const uint32_t top_lno = ((top < nv) ? vl[top].lno : 0u);
            if ((bot >= nv)) {
                if ((ftotal > 1))
                    snprintf(bar, sizeof bar,
                             " %s (%d/%d) lines %lu/%lu (END) ", label,
                             (fidx + 1), ftotal, (unsigned long)top_lno,
                             (unsigned long)lcount);
                else
                    snprintf(bar, sizeof bar, " %s lines %lu/%lu (END) ",
                             label, (unsigned long)top_lno,
                             (unsigned long)lcount);
            } else {
                if ((ftotal > 1))
                    snprintf(bar, sizeof bar, " %s (%d/%d) line %lu/%lu (%u%%) ",
                             label, (fidx + 1), ftotal, (unsigned long)top_lno,
                             (unsigned long)lcount, pct);
                else
                    snprintf(bar, sizeof bar, " %s line %lu/%lu (%u%%) ", label,
                             (unsigned long)top_lno, (unsigned long)lcount,
                             pct);
            }
        }
        draw_screen(rows, cols, buf, vl, nv, top, show_num, xoff, pat, icase,
                    bar);

        const int k = ((sgx->key(true) & (~SGX_KEY_UART)));
        if (((k >= '0') && (k <= '9'))) {
            if ((num_acc < 1000000u))
                num_acc = (((num_acc * 10u) + (uint32_t)(k - '0')));
            continue;
        }
        const uint32_t cnt = num_acc;
        num_acc = 0;

        if ((((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC)) || (k == 3)) {
            action = 0;
            break;
        }
        if (((((k == 'j') || (k == 'e')) || (k == SGX_KEY_DOWN)) ||
             (k == SGX_KEY_ENTER)) ||
            ((k == '\n') || (k == 14))) {
            const uint32_t step = (cnt ? cnt : 1u);
            top = (((top + step) < max_top) ? (top + step) : max_top);
        } else if ((((k == 'k') || (k == 'y')) || (k == SGX_KEY_UP)) ||
                   (k == 16)) {
            const uint32_t step = (cnt ? cnt : 1u);
            top = ((top > step) ? (top - step) : 0u);
        } else if ((((k == ' ') || (k == 'f')) || (k == SGX_KEY_PGDN)) ||
                   (k == 6)) {
            const uint32_t step = (cnt ? (cnt * body) : body);
            top = (((top + step) < max_top) ? (top + step) : max_top);
        } else if ((((k == 'b') || (k == 'w')) || (k == SGX_KEY_PGUP)) ||
                   (k == 2)) {
            const uint32_t step = (cnt ? (cnt * body) : body);
            top = ((top > step) ? (top - step) : 0u);
        } else if (((k == 'd') || (k == 4))) {
            const uint32_t half = ((body > 2u) ? (body / 2u) : 1u);
            const uint32_t step = (cnt ? cnt : half);
            top = (((top + step) < max_top) ? (top + step) : max_top);
        } else if (((k == 'u') || (k == 21))) {
            const uint32_t half = ((body > 2u) ? (body / 2u) : 1u);
            const uint32_t step = (cnt ? cnt : half);
            top = ((top > step) ? (top - step) : 0u);
        } else if ((((k == 'g') || (k == '<')) || (k == SGX_KEY_HOME))) {
            if ((cnt > 0u)) {
                uint32_t t = 0;
                while (((t < max_top) && (vl[t].lno < cnt)))
                    t++;
                top = t;
            } else {
                top = 0u;
            }
        } else if ((((k == 'G') || (k == '>')) || (k == SGX_KEY_END))) {
            if ((cnt > 0u)) {
                uint32_t t = 0;
                while (((t < max_top) && (vl[t].lno < cnt)))
                    t++;
                top = t;
            } else {
                top = max_top;
            }
        } else if ((k == SGX_KEY_RIGHT)) {
            if (chop)
                xoff += 8u;
        } else if ((k == SGX_KEY_LEFT)) {
            if (chop)
                xoff = ((xoff >= 8u) ? (xoff - 8u) : 0u);
        } else if (((k == 'h') || (k == 'H'))) {
            show_help(rows, cols);
        } else if ((k == '=')) {
            const uint32_t cur_lno = ((top < nv) ? vl[top].lno : 0u);
            const uint32_t cur_off = ((top < nv) ? vl[top].off : len);
            snprintf(custom_msg, sizeof custom_msg,
                     " %s  line %lu/%lu  byte %lu/%lu ", label,
                     (unsigned long)cur_lno, (unsigned long)lcount,
                     (unsigned long)cur_off, (unsigned long)len);
        } else if ((k == ':')) {
            char cmd[16];
            cmd[0] = 0;
            if (read_prompt_bar(body, cols, ':', cmd, sizeof cmd)) {
                if ((cmd[0] == 'q')) {
                    action = 0;
                    break;
                }
                if ((cmd[0] == 'n')) {
                    if (((fidx + 1) < ftotal)) {
                        action = 1;
                        break;
                    }
                    snprintf(custom_msg, sizeof custom_msg,
                             " No next file ");
                } else if ((cmd[0] == 'p')) {
                    if ((fidx > 0)) {
                        action = -1;
                        break;
                    }
                    snprintf(custom_msg, sizeof custom_msg,
                             " No previous file ");
                }
            }
        } else if (((((k == '/') || (k == '?')) || (k == 'n')) ||
                    (k == 'N'))) {
            int dir = search_dir;
            if (((k == '/') || (k == '?'))) {
                char np[LESS_PAT_MAX];
                np[0] = 0;
                if ((!read_prompt_bar(body, cols, (char)k, np, sizeof np)))
                    continue;
                snprintf(pat, sizeof pat, "%s", np);
                search_dir = ((k == '/') ? 1 : -1);
                dir = search_dir;
            } else if ((k == 'N')) {
                dir = (-search_dir);
            }
            if ((!pat[0]))
                continue;
            bool found = false;
            if ((dir > 0)) {
                for (uint32_t f = (top + 1u); (f < nv); (f++)) {
                    if (vline_has_match(buf, (&vl[f]), pat, icase)) {
                        top = ((f < max_top) ? f : max_top);
                        found = true;
                        break;
                    }
                }
            } else {
                uint32_t f = top;
                while ((f > 0u)) {
                    f--;
                    if (vline_has_match(buf, (&vl[f]), pat, icase)) {
                        top = ((f < max_top) ? f : max_top);
                        found = true;
                        break;
                    }
                }
            }
            if ((!found))
                snprintf(custom_msg, sizeof custom_msg,
                         " Pattern not found: %s ", pat);
        }
    }

    sgx->psram_free(vl);
    return action;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    int first = 0;
    if ((((argc > 0) && argv[0]) &&
         (strcmp(argv[0], api->program_path()) == 0)))
        first = 1;

    bool show_num = false;
    bool chop = false;
    bool icase = false;
    uint32_t start_line = 1u;
    int fstart = first;
    while ((fstart < argc)) {
        const char *a = argv[fstart];
        if ((strcmp(a, "--") == 0)) {
            fstart++;
            break;
        }
        if ((strcmp(a, "-N") == 0)) {
            show_num = true;
            fstart++;
        } else if ((strcmp(a, "-S") == 0)) {
            chop = true;
            fstart++;
        } else if ((strcmp(a, "-i") == 0)) {
            icase = true;
            fstart++;
        } else if (((a[0] == '+') && (a[1] >= '0') && (a[1] <= '9'))) {
            start_line = (uint32_t)strtoul((a + 1), NULL, 10);
            fstart++;
        } else if ((strcmp(a, "-h") == 0)) {
            says("usage: less [-N] [-S] [-i] [+NUM] [FILE...]\n");
            return 0;
        } else {
            break;
        }
    }

    const int nfiles = (argc - fstart);
    if ((nfiles <= 0)) {
        uint8_t probe = 0;
        const int pr = api->stdin_read((&probe), 0u);
        if ((pr < 0)) {
            errs("usage: less [-N] [-S] [-i] [+NUM] [FILE...]\n");
            return 1;
        }
        uint32_t len = 0;
        char *buf = read_stdin_all((&len));
        if ((!buf)) {
            errs("less: out of memory\n");
            return 1;
        }
        (void)run_less_buf(buf, len, "(stdin)", 0, 1, show_num, chop, icase,
                           start_line);
        api->psram_free(buf);
        return 0;
    }

    int idx = 0;
    int rc = 0;
    while (((idx >= 0) && (idx < nfiles))) {
        const char *path = argv[(fstart + idx)];
        sgx_stat_t st;
        int e = api->stat(path, (&st));
        if (e) {
            char b[300];
            snprintf(b, sizeof b, "less: %s: %s\n", path, api->strerror(e));
            errs(b);
            rc = 1;
            idx++;
            continue;
        }
        if (st.is_dir) {
            char b[300];
            snprintf(b, sizeof b, "less: %s: is a directory\n", path);
            errs(b);
            rc = 1;
            idx++;
            continue;
        }
        if ((st.size > LESS_MAX)) {
            char b[300];
            snprintf(b, sizeof b,
                     "less: %s: too large (%lu bytes, %lu at most)\n", path,
                     (unsigned long)st.size, (unsigned long)LESS_MAX);
            errs(b);
            rc = 1;
            idx++;
            continue;
        }
        char *p = api->psram_alloc((st.size + 1u), 4);
        if ((!p)) {
            errs("less: out of memory\n");
            return 1;
        }
        uint32_t got = 0;
        e = api->read_file(path, p, st.size, (&got));
        if (e) {
            char b[300];
            snprintf(b, sizeof b, "less: %s: %s\n", path, api->strerror(e));
            errs(b);
            api->psram_free(p);
            rc = 1;
            idx++;
            continue;
        }
        p[got] = 0;
        const int act =
            run_less_buf(p, got, path, idx, nfiles, show_num, chop, icase,
                         ((idx == 0) ? start_line : 1u));
        api->psram_free(p);
        if ((act == 0))
            break;
        idx += act;
    }
    return rc;
}
