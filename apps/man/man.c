// man.sgx（2026-12-14）: 多言語・外部ストレージ対応オンラインマニュアルビューア。
// S:/bin/man.sgx から PATH で呼ぶ。
//   man [-L LANG] [SECTION] TOPIC
//   man [-L LANG] -l              全ページ一覧
//   man [-L LANG] -k KEYWORD      キーワード検索（apropos）
// 接続済みの外部ドライブ（A:..Z:、S: は最後）から <D>:/man/<lang>/ -> <D>:/man/en/ -> <D>:/man/
// の順で平文ファイルまたは man.7z を探索する。既定言語は SystemSettings.cfg の lang=。
#include "sgx_api.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define MAN_MAX_BYTES (256u * 1024u)
#define MAN_MAX_LINES 8192u
#define MAN_MAX_ENTRIES 128u
#define MAN_PAT_MAX 64u

#define ATTR_NORM (SGX_T_FG(7) | SGX_T_BG_TRANS)
#define ATTR_HEAD (SGX_T_FG(14) | SGX_T_BG_TRANS | SGX_T_BOLD)
#define ATTR_MATCH (SGX_T_FG(0) | SGX_T_BG(14))
#define ATTR_STATUS (SGX_T_FG(0) | SGX_T_BG(7))
#define ATTR_TILDE (SGX_T_FG(8) | SGX_T_BG_TRANS)

typedef struct {
    uint32_t off;
    uint32_t len;
    uint8_t is_head;
} mline_t;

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

static char lo_ch(char c) {
    return ((((c >= 'A') && (c <= 'Z')) ? (char)(c + 32) : c));
}

static bool ci_eq(const char *a, const char *b) {
    while (((*a) && (*b))) {
        if ((lo_ch((*a)) != lo_ch((*b))))
            return false;
        a++;
        b++;
    }
    return (((*a) == 0) && ((*b) == 0));
}

static bool ci_contains(const char *hay, uint32_t hlen, const char *needle) {
    const uint32_t nl = (uint32_t)strlen(needle);
    if (((!nl) || (hlen < nl)))
        return false;
    for (uint32_t i = 0; ((i + nl) <= hlen); (i++)) {
        bool ok = true;
        for (uint32_t j = 0; (j < nl); (j++)) {
            if ((lo_ch(hay[(i + j)]) != lo_ch(needle[j]))) {
                ok = false;
                break;
            }
        }
        if (ok)
            return true;
    }
    return false;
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

// 見出し行か（インデント無しで、英大文字見出しまたは非 ASCII 先頭の見出し）
static bool is_heading(const char *s, uint32_t len) {
    if ((len < 2u))
        return false;
    const uint8_t c0 = (uint8_t)s[0];
    if (((c0 == ' ') || (c0 == '\t')))
        return false;
    if ((c0 >= 0x80u))
        return true; // 日本語等の左端見出し（名前・書式・説明 等）
    if (((c0 < 'A') || (c0 > 'Z')))
        return false;
    bool has_upper = false;
    for (uint32_t i = 0; (i < len); (i++)) {
        const char c = s[i];
        if (((c >= 'a') && (c <= 'z')))
            return false;
        if (((c >= 'A') && (c <= 'Z')))
            has_upper = true;
    }
    return has_upper;
}

static mline_t *build_lines(const char *buf, uint32_t len, unsigned cols,
                            uint32_t *out_n) {
    mline_t *ml =
        sgx->psram_alloc((MAN_MAX_LINES * (uint32_t)sizeof(mline_t)), 4);
    if ((!ml))
        return NULL;
    uint32_t n = 0;
    uint32_t p = 0;
    while (((p < len) && (n < MAN_MAX_LINES))) {
        uint32_t e = p;
        while (((e < len) && (buf[e] != '\n')))
            e++;
        uint32_t lend = e;
        if (((lend > p) && (buf[(lend - 1u)] == '\r')))
            lend--;
        const uint8_t hd =
            (uint8_t)(is_heading((buf + p), (lend - p)) ? 1u : 0u);
        uint32_t cur = p;
        do {
            uint32_t s0 = cur;
            unsigned col = 0;
            while ((cur < lend)) {
                if ((buf[cur] == '\t')) {
                    const unsigned step = ((8u - (col & 7u)));
                    if ((((col + step) > cols) && (cur > s0)))
                        break;
                    col += step;
                    cur++;
                    continue;
                }
                uint32_t cp = 0;
                const uint32_t u = utf8_dec((buf + cur), (lend - cur), (&cp));
                const unsigned w = cp_width(cp);
                if ((((col + w) > cols) && (cur > s0)))
                    break;
                col += w;
                cur += u;
            }
            ml[n].off = s0;
            ml[n].len = ((cur - s0));
            ml[n].is_head = ((s0 == p) ? hd : 0u);
            n++;
        } while (((cur < lend) && (n < MAN_MAX_LINES)));
        p = (((e < len) ? (e + 1u) : len));
    }
    *out_n = n;
    return ml;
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

static void draw_man_row(unsigned row, unsigned cols, const char *buf,
                         const mline_t *m, const char *pat) {
    const uint32_t base_a = (m->is_head ? ATTR_HEAD : ATTR_NORM);
    const char *s = (buf + m->off);
    const uint32_t slen = m->len;
    const uint32_t pl = (uint32_t)strlen(pat);
    unsigned col = 0;
    uint32_t i = 0;
    uint32_t hi_end = 0;

    while (((i < slen) && (col < cols))) {
        if (((pl > 0u) && (i >= hi_end) && ((i + pl) <= slen))) {
            bool ok = true;
            for (uint32_t j = 0; (j < pl); (j++)) {
                if ((lo_ch(s[(i + j)]) != lo_ch(pat[j]))) {
                    ok = false;
                    break;
                }
            }
            if (ok)
                hi_end = (i + pl);
        }
        const uint32_t a = ((i < hi_end) ? ATTR_MATCH : base_a);
        if ((s[i] == '\t')) {
            const unsigned step = ((8u - (col & 7u)));
            for (unsigned t = 0; ((t < step) && (col < cols)); (t++)) {
                sgx->text_put(col, row, ' ', a);
                col++;
            }
            i++;
            continue;
        }
        uint32_t cp = 0;
        const uint32_t u = utf8_dec((s + i), (slen - i), (&cp));
        const unsigned w = cp_width(cp);
        if (((col + w) > cols))
            break;
        sgx->text_put(col, row, cp, a);
        col += w;
        i += u;
    }
    while ((col < cols)) {
        sgx->text_put(col, row, ' ', ATTR_NORM);
        col++;
    }
}

static bool read_search_bar(unsigned row, unsigned cols, char *out,
                            unsigned max) {
    unsigned n = 0;
    char line[96];
    for (;;) {
        snprintf(line, sizeof line, "/%.*s_", (int)n, out);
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

static void view_man_pager(const char *title, const char *buf, uint32_t len) {
    if ((!sgx->stdout_is_tty())) {
        if (len)
            say(buf, len);
        return;
    }
    unsigned cols = sgx->text_cols();
    unsigned rows = sgx->text_rows();
    if ((cols < 20u))
        cols = 80u;
    if ((rows < 5u))
        rows = 29u;
    const unsigned body = (rows - 1u);

    uint32_t n = 0;
    mline_t *ml = build_lines(buf, len, cols, (&n));
    if ((!ml)) {
        if (len)
            say(buf, len);
        return;
    }
    const uint32_t max_top = ((n > body) ? (n - body) : 0u);
    uint32_t top = 0;
    char pat[MAN_PAT_MAX];
    pat[0] = 0;
    char msg[96];
    msg[0] = 0;

    for (;;) {
        for (unsigned r = 0; (r < body); (r++)) {
            const uint32_t idx = (top + r);
            if ((idx < n)) {
                draw_man_row(r, cols, buf, (&ml[idx]), pat);
            } else {
                sgx->text_put(0, r, '~', ATTR_TILDE);
                for (unsigned c = 1u; (c < cols); (c++))
                    sgx->text_put(c, r, ' ', ATTR_NORM);
            }
        }
        char bar[128];
        if (msg[0]) {
            snprintf(bar, sizeof bar, "%s", msg);
            msg[0] = 0;
        } else {
            const uint32_t bot = (((top + body) < n) ? (top + body) : n);
            const unsigned pct =
                ((n > 0u) ? (unsigned)((((uint64_t)bot * 100u) + (n / 2u)) / n)
                          : 100u);
            snprintf(bar, sizeof bar,
                     " Manual %s  line %lu/%lu (%u%%)  [Space/b/j/k/g/G /search q:quit] ",
                     title, (unsigned long)(top + 1u), (unsigned long)n, pct);
        }
        draw_bar(body, cols, bar);

        const int k = ((sgx->key(true) & (~SGX_KEY_UART)));
        if ((((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC)) || (k == 3))
            break;
        if ((((k == 'j') || (k == SGX_KEY_DOWN)) || (k == SGX_KEY_ENTER)) ||
            (k == '\n')) {
            if ((top < max_top))
                top++;
        } else if (((k == 'k') || (k == SGX_KEY_UP))) {
            if ((top > 0u))
                top--;
        } else if ((((k == ' ') || (k == 'f')) || (k == SGX_KEY_PGDN))) {
            top = (((top + body) < max_top) ? (top + body) : max_top);
        } else if ((((k == 'b') || (k == 'w')) || (k == SGX_KEY_PGUP))) {
            top = ((top > body) ? (top - body) : 0u);
        } else if ((k == 'd')) {
            const uint32_t h = ((body > 2u) ? (body / 2u) : 1u);
            top = (((top + h) < max_top) ? (top + h) : max_top);
        } else if ((k == 'u')) {
            const uint32_t h = ((body > 2u) ? (body / 2u) : 1u);
            top = ((top > h) ? (top - h) : 0u);
        } else if ((((k == 'g') || (k == '<')) || (k == SGX_KEY_HOME))) {
            top = 0u;
        } else if ((((k == 'G') || (k == '>')) || (k == SGX_KEY_END))) {
            top = max_top;
        } else if (((k == '/') || (k == 'n'))) {
            if ((k == '/')) {
                char np[MAN_PAT_MAX];
                np[0] = 0;
                if ((!read_search_bar(body, cols, np, sizeof np)))
                    continue;
                snprintf(pat, sizeof pat, "%s", np);
            }
            if ((!pat[0]))
                continue;
            bool found = false;
            for (uint32_t f = (top + 1u); (f < n); (f++)) {
                if (ci_contains((buf + ml[f].off), ml[f].len, pat)) {
                    top = ((f < max_top) ? f : max_top);
                    found = true;
                    break;
                }
            }
            if ((!found))
                snprintf(msg, sizeof msg, " Pattern not found: %s ", pat);
        }
    }
    sgx->psram_free(ml);
}

// ファイラーの設定（S:/SystemSettings/SystemSettings.cfg）から lang= を読む
static void read_default_lang(char *out, size_t max) {
    snprintf(out, max, "en");
    char cfg[512];
    uint32_t got = 0;
    if ((sgx->read_file("S:/SystemSettings/SystemSettings.cfg", cfg,
                        (sizeof cfg - 1u), (&got)) != 0))
        return;
    cfg[got] = 0;
    const char *p = cfg;
    while ((*p)) {
        const char *e = p;
        while (((*e) && (*e != '\n') && (*e != '\r')))
            e++;
        if (((((size_t)(e - p)) > 5u) && (memcmp(p, "lang=", 5u) == 0))) {
            size_t n = ((size_t)(e - p) - 5u);
            if ((n >= max))
                n = (max - 1u);
            memcpy(out, (p + 5u), n);
            out[n] = 0;
            return;
        }
        p = e;
        while (((*p == '\n') || (*p == '\r')))
            p++;
    }
}

// 探索対象ドライブ一覧を作る（外部ドライブ A..Z 優先、S: は最後）
static unsigned collect_drives(char out[26]) {
    sgx_drive_t drv[26];
    const unsigned nd = sgx->drives(drv, 26u);
    unsigned n = 0;
    bool has_s = false;
    for (unsigned i = 0; (i < nd); (i++)) {
        if ((!drv[i].ready))
            continue;
        if (((drv[i].letter == 'S') || (drv[i].letter == 's'))) {
            has_s = true;
            continue;
        }
        out[n++] = drv[i].letter;
    }
    if (has_s)
        out[n++] = 'S';
    return n;
}

static char *load_plain_file(const char *path, uint32_t *out_len) {
    sgx_stat_t st;
    if ((sgx->stat(path, (&st)) != 0))
        return NULL;
    if ((st.is_dir || (st.size > MAN_MAX_BYTES)))
        return NULL;
    char *p = sgx->psram_alloc((st.size + 1u), 4);
    if ((!p))
        return NULL;
    uint32_t got = 0;
    if ((sgx->read_file(path, p, st.size, (&got)) != 0)) {
        sgx->psram_free(p);
        return NULL;
    }
    p[got] = 0;
    *out_len = got;
    return p;
}

static unsigned load_arc_names(const char *arc_path, sgx_arc_entry_t *ents,
                               unsigned max) {
    sgx_stat_t st;
    if ((sgx->stat(arc_path, (&st)) != 0))
        return 0;
    unsigned total = 0;
    if ((sgx->arc_list(arc_path, ents, max, (&total)) != 0))
        return 0;
    return ((total <= max) ? total : max);
}

static bool match_topic_name(const char *fname, const char *topic,
                             const char *sec) {
    const char *dot = strrchr(fname, '.');
    if ((!dot))
        return ((!sec) && ci_eq(fname, topic));
    char base[48];
    const size_t bl = (size_t)(dot - fname);
    if ((bl >= sizeof base))
        return false;
    memcpy(base, fname, bl);
    base[bl] = 0;
    if ((!ci_eq(base, topic)))
        return false;
    if (sec)
        return ci_eq((dot + 1), sec);
    return true;
}

// 同じドライブの <D>:/man/_tmp へ 1 ファイル展開して読み、すぐ削除する
static char *load_from_arc(char drive, const char *arc_path, const char *member,
                           uint32_t *out_len) {
    char tmpd[32];
    snprintf(tmpd, sizeof tmpd, "%c:/man/_tmp", drive);
    (void)sgx->mkdir(tmpd);
    const int r = sgx->arc_extract(arc_path, tmpd, member, 0u, NULL, NULL);
    char full[128];
    snprintf(full, sizeof full, "%s/%s", tmpd, member);
    char *buf = NULL;
    if ((r == 0))
        buf = load_plain_file(full, out_len);
    (void)sgx->remove(full);
    (void)sgx->remove(tmpd);
    return buf;
}

// 候補アーカイブパスを探索（<D>:/man/<lang>/man.7z -> <D>:/man/en/man.7z -> <D>:/man/man.7z）
static bool find_arc_for_lang(const char *lang, char *arc_out, size_t arc_max,
                              char *drv_out, char *used_lang, size_t ul_max) {
    char drvs[26];
    const unsigned nd = collect_drives(drvs);
    const char *langs[3];
    unsigned nl = 0;
    langs[nl++] = lang;
    if ((!ci_eq(lang, "en")))
        langs[nl++] = "en";
    langs[nl++] = NULL; // 直下フォールバック

    for (unsigned li = 0; (li < nl); (li++)) {
        for (unsigned di = 0; (di < nd); (di++)) {
            if (langs[li])
                snprintf(arc_out, arc_max, "%c:/man/%s/man.7z", drvs[di],
                         langs[li]);
            else
                snprintf(arc_out, arc_max, "%c:/man/man.7z", drvs[di]);
            sgx_stat_t st;
            if ((sgx->stat(arc_out, (&st)) == 0)) {
                *drv_out = drvs[di];
                snprintf(used_lang, ul_max, "%s",
                         (langs[li] ? langs[li] : "default"));
                return true;
            }
        }
    }
    return false;
}

static void print_list_or_apropos(const char *lang, const char *kw) {
    char arc_path[96];
    char drv = 'A';
    char ulang[16];
    if ((!find_arc_for_lang(lang, arc_path, sizeof arc_path, (&drv), ulang,
                            sizeof ulang))) {
        errs("man: no manual archive found (<drive>:/man/<lang>/man.7z)\n");
        return;
    }
    sgx_arc_entry_t *ents = sgx->psram_alloc(
        (MAN_MAX_ENTRIES * (uint32_t)sizeof(sgx_arc_entry_t)), 4);
    if ((!ents)) {
        errs("man: out of memory\n");
        return;
    }
    const unsigned count = load_arc_names(arc_path, ents, MAN_MAX_ENTRIES);
    if ((!count)) {
        sgx->psram_free(ents);
        errs("man: archive is empty\n");
        return;
    }
    if ((!kw)) {
        char hdr[128];
        snprintf(hdr, sizeof hdr, "Manual pages (%u, lang=%s, %s):\n", count,
                 ulang, arc_path);
        says(hdr);
        for (unsigned i = 0; (i < count); (i++)) {
            if (ents[i].is_dir)
                continue;
            char line[80];
            snprintf(line, sizeof line, "  %s\n", ents[i].name);
            says(line);
        }
        says("\nRun 'man <name>' or 'man -L en <name>' to read.\n");
    } else {
        unsigned hit = 0;
        for (unsigned i = 0; (i < count); (i++)) {
            if (ents[i].is_dir)
                continue;
            if (ci_contains(ents[i].name, (uint32_t)strlen(ents[i].name), kw)) {
                char line[80];
                snprintf(line, sizeof line, "  %s (%s)\n", ents[i].name, ulang);
                says(line);
                hit++;
            }
        }
        if ((!hit)) {
            char msg[96];
            snprintf(msg, sizeof msg, "man: nothing appropriate for '%s'\n", kw);
            says(msg);
        }
    }
    sgx->psram_free(ents);
}

// 1 言語ぶんを平文・アーカイブの順で探す
static char *try_load_topic(const char *lang, const char *topic,
                            const char *sec, uint32_t *out_len, char *title,
                            size_t title_max) {
    char drvs[26];
    const unsigned nd = collect_drives(drvs);
    static const char *const SECS[] = {"1", "8", "3", "5", "7"};

    // 1. 平文 <D>:/man/<lang>/<topic>.<sec>（まずフォルダ存在を 1 回だけ確認）
    for (unsigned di = 0; (di < nd); (di++)) {
        char dpath[64];
        if (lang)
            snprintf(dpath, sizeof dpath, "%c:/man/%s", drvs[di], lang);
        else
            snprintf(dpath, sizeof dpath, "%c:/man", drvs[di]);
        sgx_stat_t dst;
        if (((sgx->stat(dpath, (&dst)) != 0) || (!dst.is_dir)))
            continue;
        for (unsigned si = 0; (si < (sizeof SECS / sizeof SECS[0])); (si++)) {
            if ((sec && (!ci_eq(sec, SECS[si]))))
                continue;
            char p[128];
            snprintf(p, sizeof p, "%s/%s.%s", dpath, topic, SECS[si]);
            char *buf = load_plain_file(p, out_len);
            if (buf) {
                snprintf(title, title_max, "%s(%s)%s%s", topic, SECS[si],
                         (lang ? " [" : ""), (lang ? lang : ""));
                if (lang) {
                    const size_t tl = strlen(title);
                    if (((tl + 1u) < title_max)) {
                        title[tl] = ']';
                        title[(tl + 1u)] = 0;
                    }
                }
                return buf;
            }
        }
    }

    // 2. アーカイブ <D>:/man/<lang>/man.7z
    sgx_arc_entry_t *ents = sgx->psram_alloc(
        (MAN_MAX_ENTRIES * (uint32_t)sizeof(sgx_arc_entry_t)), 4);
    if ((!ents))
        return NULL;
    char *found_buf = NULL;
    for (unsigned di = 0; ((di < nd) && (!found_buf)); (di++)) {
        char arc_path[96];
        if (lang)
            snprintf(arc_path, sizeof arc_path, "%c:/man/%s/man.7z", drvs[di],
                     lang);
        else
            snprintf(arc_path, sizeof arc_path, "%c:/man/man.7z", drvs[di]);
        const unsigned count = load_arc_names(arc_path, ents, MAN_MAX_ENTRIES);
        for (unsigned i = 0; (i < count); (i++)) {
            if (ents[i].is_dir)
                continue;
            if (match_topic_name(ents[i].name, topic, sec)) {
                found_buf = load_from_arc(drvs[di], arc_path, ents[i].name,
                                          out_len);
                if (found_buf) {
                    if (lang)
                        snprintf(title, title_max, "%s [%s]", ents[i].name,
                                 lang);
                    else
                        snprintf(title, title_max, "%s", ents[i].name);
                    break;
                }
            }
        }
    }
    sgx->psram_free(ents);
    return found_buf;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    int first = 0;
    if ((((argc > 0) && argv[0]) &&
         (strcmp(argv[0], api->program_path()) == 0)))
        first = 1;

    char lang[16];
    read_default_lang(lang, sizeof lang);

    int pos = first;
    while ((pos < argc)) {
        if (((strcmp(argv[pos], "-L") == 0) && ((pos + 1) < argc))) {
            snprintf(lang, sizeof lang, "%s", argv[(pos + 1)]);
            pos += 2;
        } else {
            break;
        }
    }

    if ((pos >= argc)) {
        says("usage: man [-L LANG] [SECTION] TOPIC\n"
             "       man [-L LANG] -l           list all manual pages\n"
             "       man [-L LANG] -k KEYWORD   search manual page names\n");
        return 1;
    }
    const char *a0 = argv[pos];
    if (((strcmp(a0, "-h") == 0) || (strcmp(a0, "--help") == 0))) {
        says("usage: man [-L LANG] [SECTION] TOPIC | -l | -k KEYWORD\n");
        return 0;
    }
    if (((strcmp(a0, "-l") == 0) || (strcmp(a0, "--list") == 0))) {
        print_list_or_apropos(lang, NULL);
        return 0;
    }
    if ((strcmp(a0, "-k") == 0)) {
        if (((pos + 1) >= argc)) {
            errs("usage: man [-L LANG] -k KEYWORD\n");
            return 1;
        }
        print_list_or_apropos(lang, argv[(pos + 1)]);
        return 0;
    }

    const char *sec = NULL;
    const char *topic = a0;
    if ((((pos + 1) < argc) && (a0[0] >= '1') && (a0[0] <= '9') &&
         (a0[1] == 0))) {
        sec = a0;
        topic = argv[(pos + 1)];
    }

    uint32_t len = 0;
    char title[80];
    title[0] = 0;
    char *buf = try_load_topic(lang, topic, sec, (&len), title, sizeof title);
    if (((!buf) && (!ci_eq(lang, "en"))))
        buf = try_load_topic("en", topic, sec, (&len), title, sizeof title);
    if ((!buf))
        buf = try_load_topic(NULL, topic, sec, (&len), title, sizeof title);

    if ((!buf)) {
        char m[160];
        if (sec)
            snprintf(m, sizeof m, "No manual entry for %s in section %s\n",
                     topic, sec);
        else
            snprintf(m, sizeof m,
                     "No manual entry for %s (put man/<lang>/man.7z on an external drive; try 'man -l')\n",
                     topic);
        errs(m);
        return 1;
    }

    view_man_pager(title, buf, len);
    api->psram_free(buf);
    return 0;
}
