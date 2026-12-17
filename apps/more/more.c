// more.sgx（2026-11-02、2026-12-14 全面刷新）:
// 画面に 1 ページずつ出すページャ。S:/bin/more.sgx から PATH で呼ぶ。
//   more [-N] [+NUM] [FILE...]
// パイプ入力（ls | more 等）・複数ファイル・非 TTY 素通し・UTF-8 全角幅＆ANSI CSI 考慮折り返し対応。
// Space / f / PgDn = 次頁、Enter / j / ↓ = 1 行、d = 半頁、b / PgUp = 前頁、/pat・n = 検索、= = 行番号、q = 終了。
#include "sgx_api.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define MORE_MAX (4u * 1024u * 1024u)
#define MORE_MAX_VLINES 131072u
#define MORE_PAT_MAX 64u

typedef struct {
    uint32_t off;  // buf 内の開始オフセット
    uint32_t len;  // バイト長（改行除く）
    uint32_t lno;  // 1 始まりの論理行番号
    uint8_t cont;  // 1 = 折り返し継続行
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

// UTF-8 1 文字をデコードし、進めたバイト数を返す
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
        return 1u; // 半角カナ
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

// ANSI CSI エスケープ（\x1b[...<final>）の長さ。CSI でなければ 0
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

// バッファを端末幅 cols に折り返した表示行テーブルへ変換する
static vline_t *build_vlines(const char *buf, uint32_t len, unsigned cols,
                             bool show_num, uint32_t *out_n) {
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
                const uint32_t u = utf8_dec((buf + cur), (lend - cur), (&cp));
                const unsigned w = cp_width(cp);
                if ((((col + w) > maxc) && (cur > s0)))
                    break;
                col += w;
                cur += u;
            }
            if ((n >= cap)) {
                if ((cap >= MORE_MAX_VLINES))
                    break;
                const uint32_t ncap =
                    (((cap * 2u) <= MORE_MAX_VLINES) ? (cap * 2u)
                                                     : MORE_MAX_VLINES);
                vline_t *nv =
                    sgx->psram_alloc((ncap * (uint32_t)sizeof(vline_t)), 4);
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
        } while (((cur < lend) && (n < MORE_MAX_VLINES)));
        p = (((e < len) ? (e + 1u) : len));
        lno++;
        if ((n >= MORE_MAX_VLINES))
            break;
    }
    *out_n = n;
    return vl;
}

static void print_vline(const char *buf, const vline_t *v, bool show_num) {
    if (show_num) {
        char nb[16];
        if (v->cont)
            snprintf(nb, sizeof nb, "       ");
        else
            snprintf(nb, sizeof nb, "%5lu  ", (unsigned long)v->lno);
        says(nb);
    }
    if (v->len)
        say((buf + v->off), v->len);
    says("\n");
}

static bool match_line(const char *buf, const vline_t *v, const char *pat) {
    const size_t pl = strlen(pat);
    if (((!pl) || (v->len < pl)))
        return false;
    const char *s = (buf + v->off);
    for (uint32_t i = 0; ((i + (uint32_t)pl) <= v->len); (i++)) {
        if ((memcmp((s + i), pat, pl) == 0))
            return true;
    }
    return false;
}

// 検索パターン入力（最下行）
static bool read_search(char *pat, unsigned max) {
    says("\r\x1b[K/");
    unsigned n = 0;
    for (;;) {
        const int k = ((sgx->key(true) & (~SGX_KEY_UART)));
        if (((k == SGX_KEY_ESC) || (k == 3))) {
            says("\r\x1b[K");
            return false;
        }
        if (((k == SGX_KEY_ENTER) || (k == '\n'))) {
            pat[n] = 0;
            says("\r\x1b[K");
            return (n > 0);
        }
        if (((k == SGX_KEY_BS) || (k == 127))) {
            if ((n > 0)) {
                n--;
                says("\b \b");
            }
            continue;
        }
        if ((((k >= 0x20) && (k < 0x7F)) && ((n + 1u) < max))) {
            pat[n] = (char)k;
            n++;
            say((&pat[(n - 1u)]), 1u);
        }
    }
}

// 標準入力を PSRAM バッファへ全量読み込む
static char *read_stdin_all(uint32_t *out_len) {
    uint32_t cap = 16384u;
    uint32_t n = 0;
    char *p = sgx->psram_alloc((cap + 1u), 4);
    if ((!p))
        return NULL;
    for (;;) {
        if ((n >= MORE_MAX))
            break;
        if (((cap < MORE_MAX) && ((cap - n) < 4096u))) {
            uint32_t ncap = (cap * 2u);
            if ((ncap > MORE_MAX))
                ncap = MORE_MAX;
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

static int run_more_buf(const char *buf, uint32_t len, const char *label,
                        int fidx, int ftotal, bool show_num,
                        uint32_t start_line) {
    if ((!sgx->stdout_is_tty())) {
        if (len)
            say(buf, len);
        return 0;
    }
    if ((!len))
        return 0;

    unsigned cols = sgx->text_cols();
    if ((cols < 20u))
        cols = 80u;
    int rows = (((int)sgx->text_rows() - 2));
    if ((rows < 5))
        rows = 5;

    uint32_t nv = 0;
    vline_t *vl = build_vlines(buf, len, cols, show_num, (&nv));
    if ((!vl)) {
        errs("more: out of memory\n");
        return 1;
    }
    if ((!nv)) {
        sgx->psram_free(vl);
        return 0;
    }

    uint32_t pos = 0;
    if ((start_line > 1u)) {
        while (((pos < nv) && (vl[pos].lno < start_line)))
            pos++;
    }
    char pat[MORE_PAT_MAX];
    pat[0] = 0;

    int want = rows;
    int ret = 0;
    for (;;) {
        for (int i = 0; ((i < want) && (pos < nv)); (i++)) {
            print_vline(buf, (&vl[pos]), show_num);
            pos++;
        }
        if ((pos >= nv))
            break;

        const unsigned pct =
            (unsigned)((((uint64_t)pos * 100u) + (nv / 2u)) / nv);
        char prompt[128];
        if (((ftotal > 1) && label)) {
            snprintf(prompt, sizeof prompt,
                     "\r\x1b[K\x1b[7m--More--(%u%%) [%s %d/%d]\x1b[m", pct,
                     label, (fidx + 1), ftotal);
        } else {
            snprintf(prompt, sizeof prompt, "\r\x1b[K\x1b[7m--More--(%u%%)\x1b[m",
                     pct);
        }
        says(prompt);

        bool decided = false;
        while ((!decided)) {
            const int k = ((sgx->key(true) & (~SGX_KEY_UART)));
            if ((((k == 'q') || (k == 'Q')) || (k == 3))) {
                says("\r\x1b[K");
                ret = 2; // 全体終了
                break;
            }
            if ((((k == ' ') || (k == 'f')) || (k == SGX_KEY_PGDN))) {
                says("\r\x1b[K");
                want = rows;
                decided = true;
            } else if ((((k == SGX_KEY_ENTER) || (k == '\n')) || (k == 'j')) ||
                       (k == SGX_KEY_DOWN)) {
                says("\r\x1b[K");
                want = 1;
                decided = true;
            } else if ((k == 'd')) {
                says("\r\x1b[K");
                want = ((rows > 2) ? (rows / 2) : 1);
                decided = true;
            } else if ((((k == 'b') || (k == 'B')) || (k == SGX_KEY_PGUP)) ||
                       (k == SGX_KEY_UP)) {
                says("\r\x1b[K\x1b[2J\x1b[H");
                const uint32_t back = (uint32_t)(rows * 2);
                pos = ((pos > back) ? (pos - back) : 0u);
                want = rows;
                decided = true;
            } else if ((k == '=')) {
                char info[96];
                const uint32_t cur_lno =
                    ((pos > 0u) ? vl[(pos - 1u)].lno : 1u);
                snprintf(info, sizeof info,
                         "\r\x1b[K\x1b[7m line %lu (%u%%) \x1b[m",
                         (unsigned long)cur_lno, pct);
                says(info);
            } else if (((k == '/') || (k == 'n'))) {
                if ((k == '/')) {
                    if ((!read_search(pat, MORE_PAT_MAX))) {
                        says(prompt);
                        continue;
                    }
                }
                if ((!pat[0])) {
                    says(prompt);
                    continue;
                }
                uint32_t f = pos;
                bool found = false;
                while ((f < nv)) {
                    if (match_line(buf, (&vl[f]), pat)) {
                        found = true;
                        break;
                    }
                    f++;
                }
                if (found) {
                    says("\r\x1b[K...skipping\n");
                    pos = ((f > 2u) ? (f - 2u) : 0u);
                    want = rows;
                    decided = true;
                } else {
                    says("\r\x1b[K\x1b[7mPattern not found\x1b[m");
                }
            }
        }
        if ((ret == 2))
            break;
    }
    sgx->psram_free(vl);
    return ret;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    int first = 0;
    if ((((argc > 0) && argv[0]) &&
         (strcmp(argv[0], api->program_path()) == 0)))
        first = 1;

    bool show_num = false;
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
        } else if (((a[0] == '+') && (a[1] >= '0') && (a[1] <= '9'))) {
            start_line = (uint32_t)strtoul((a + 1), NULL, 10);
            fstart++;
        } else if ((strcmp(a, "-h") == 0)) {
            says("usage: more [-N] [+NUM] [FILE...]\n");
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
            errs("usage: more [-N] [+NUM] [FILE...]\n");
            return 1;
        }
        uint32_t len = 0;
        char *buf = read_stdin_all((&len));
        if ((!buf)) {
            errs("more: out of memory\n");
            return 1;
        }
        const int r = run_more_buf(buf, len, "(stdin)", 0, 1, show_num,
                                   start_line);
        api->psram_free(buf);
        return ((r == 1) ? 1 : 0);
    }

    int rc = 0;
    for (int i = 0; (i < nfiles); (i++)) {
        const char *path = argv[(fstart + i)];
        sgx_stat_t st;
        int e = api->stat(path, (&st));
        if (e) {
            char b[300];
            snprintf(b, sizeof b, "more: %s: %s\n", path, api->strerror(e));
            errs(b);
            rc = 1;
            continue;
        }
        if (st.is_dir) {
            char b[300];
            snprintf(b, sizeof b, "more: %s: is a directory\n", path);
            errs(b);
            rc = 1;
            continue;
        }
        if ((st.size > MORE_MAX)) {
            char b[300];
            snprintf(b, sizeof b,
                     "more: %s: too large (%lu bytes, %lu at most)\n", path,
                     (unsigned long)st.size, (unsigned long)MORE_MAX);
            errs(b);
            rc = 1;
            continue;
        }
        char *p = api->psram_alloc((st.size + 1u), 4);
        if ((!p)) {
            errs("more: out of memory\n");
            return 1;
        }
        uint32_t got = 0;
        e = api->read_file(path, p, st.size, (&got));
        if (e) {
            char b[300];
            snprintf(b, sizeof b, "more: %s: %s\n", path, api->strerror(e));
            errs(b);
            api->psram_free(p);
            rc = 1;
            continue;
        }
        p[got] = 0;
        if (((nfiles > 1) && api->stdout_is_tty())) {
            char hdr[320];
            snprintf(hdr, sizeof hdr, "::::::::::::::\n%s\n::::::::::::::\n",
                     path);
            says(hdr);
        }
        const int r =
            run_more_buf(p, got, path, i, nfiles, show_num,
                         ((i == 0) ? start_line : 1u));
        api->psram_free(p);
        if ((r == 2))
            break;
        if ((r == 1))
            rc = 1;
    }
    return rc;
}
