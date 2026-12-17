// diff: 2 つのテキストファイルの差分を表示する（Normal / Unified -u / Brief -q）
// 2026-12-14（sgnano SGX シェルコマンド）
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SGX_HOST_TEST
#include "sgx_api.h"
#endif

#define DIFF_MAX_BUF (2u * 1024u * 1024u)
#define DIFF_MAX_D 4096

#ifdef SGX_HOST_TEST
static void *d_alloc(uint32_t n) { return malloc(n ? n : 1u); }
static void d_free(void *p) { free(p); }
static void d_out(const char *s, uint32_t n) { if (n) fwrite(s, 1, n, stdout); }
static void d_err(const char *s) { fputs(s, stderr); }
static bool d_stop(void) { return false; }
static char *d_read_file(const char *path, uint32_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || (uint64_t)sz > DIFF_MAX_BUF) { fclose(fp); return NULL; }
    rewind(fp);
    char *b = (char *)d_alloc((uint32_t)sz + 1u);
    if (!b) { fclose(fp); return NULL; }
    size_t got = sz > 0 ? fread(b, 1, (size_t)sz, fp) : 0;
    fclose(fp);
    b[got] = '\0';
    *out_len = (uint32_t)got;
    return b;
}
static char *d_read_stdin(uint32_t *out_len) {
    uint32_t cap = 16384u, n = 0;
    char *b = (char *)d_alloc(cap + 1u);
    if (!b) return NULL;
    for (;;) {
        if (n >= DIFF_MAX_BUF) break;
        if (cap - n < 4096u && cap < DIFF_MAX_BUF) {
            uint32_t nc = cap * 2u;
            if (nc > DIFF_MAX_BUF) nc = DIFF_MAX_BUF;
            char *nb = (char *)realloc(b, nc + 1u);
            if (!nb) break;
            b = nb;
            cap = nc;
        }
        size_t got = fread(b + n, 1, cap - n, stdin);
        if (got == 0) break;
        n += (uint32_t)got;
    }
    b[n] = '\0';
    *out_len = n;
    return b;
}
#else
extern const sgx_api_t *sgx;
static void *d_alloc(uint32_t n) { return sgx->psram_alloc(n ? n : 1u, 4u); }
static void d_free(void *p) { if (p) sgx->psram_free(p); }
static void d_out(const char *s, uint32_t n) { if (n) sgx->term_write(s, n); }
static void d_err(const char *s) {
    if (sgx->term_write_err) sgx->term_write_err(s, (uint32_t)strlen(s));
    else sgx->term_write(s, (uint32_t)strlen(s));
}
static bool d_stop(void) { return sgx->stop_requested(); }
static char *d_read_file(const char *path, uint32_t *out_len) {
    if (!path || !path[0]) return NULL;
    sgx_stat_t st;
    if (sgx->stat(path, &st) != 0 || st.is_dir || st.size > DIFF_MAX_BUF) return NULL;
    char *b = (char *)d_alloc(st.size + 1u);
    if (!b) return NULL;
    uint32_t got = 0;
    if (st.size > 0u && sgx->read_file(path, b, st.size, &got) != 0) {
        d_free(b);
        return NULL;
    }
    b[got] = '\0';
    *out_len = got;
    return b;
}
static char *d_read_stdin(uint32_t *out_len) {
    uint32_t cap = 16384u, n = 0;
    char *b = (char *)d_alloc(cap + 1u);
    if (!b) return NULL;
    for (;;) {
        if (n >= DIFF_MAX_BUF || d_stop()) break;
        if (cap - n < 4096u && cap < DIFF_MAX_BUF) {
            uint32_t nc = cap * 2u;
            if (nc > DIFF_MAX_BUF) nc = DIFF_MAX_BUF;
            char *nb = (char *)d_alloc(nc + 1u);
            if (!nb) break;
            if (n) memcpy(nb, b, n);
            d_free(b);
            b = nb;
            cap = nc;
        }
        int r = sgx->stdin_read ? sgx->stdin_read(b + n, cap - n) : -1;
        if (r <= 0) break;
        n += (uint32_t)r;
    }
    b[n] = '\0';
    *out_len = n;
    return b;
}
#endif

static void d_puts(const char *s) { d_out(s, (uint32_t)strlen(s)); }

typedef struct {
    bool icase;
    bool ign_space_change; // -b
    bool ign_all_space;    // -w
    bool unified;          // -u
    bool brief;            // -q
    int ctx_lines;         // default 3
} diff_opt_t;

typedef struct {
    const char *s;
    uint32_t len;
    uint32_t hash;
} line_t;

typedef struct {
    line_t *v;
    uint32_t n;
} lines_t;

static uint32_t line_hash(const char *s, uint32_t len, const diff_opt_t *opt) {
    uint32_t h = 2166136261u;
    bool prev_sp = false;
    for (uint32_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (opt->ign_all_space && (c == ' ' || c == '\t')) continue;
        if (opt->ign_space_change && (c == ' ' || c == '\t')) {
            if (prev_sp) continue;
            c = ' ';
            prev_sp = true;
        } else {
            prev_sp = false;
        }
        if (opt->icase && c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

static bool line_eq(const line_t *a, const line_t *b, const diff_opt_t *opt) {
    if (a->hash != b->hash) return false;
    if (!opt->icase && !opt->ign_space_change && !opt->ign_all_space) {
        return a->len == b->len && (a->len == 0 || memcmp(a->s, b->s, a->len) == 0);
    }
    uint32_t ia = 0, ib = 0;
    while (ia < a->len || ib < b->len) {
        if (opt->ign_all_space) {
            while (ia < a->len && (a->s[ia] == ' ' || a->s[ia] == '\t')) ia++;
            while (ib < b->len && (b->s[ib] == ' ' || b->s[ib] == '\t')) ib++;
            if (ia >= a->len || ib >= b->len) break;
        } else if (opt->ign_space_change) {
            bool sa = (ia < a->len && (a->s[ia] == ' ' || a->s[ia] == '\t'));
            bool sb = (ib < b->len && (b->s[ib] == ' ' || b->s[ib] == '\t'));
            if (sa || sb) {
                if (sa != sb) return false;
                while (ia < a->len && (a->s[ia] == ' ' || a->s[ia] == '\t')) ia++;
                while (ib < b->len && (b->s[ib] == ' ' || b->s[ib] == '\t')) ib++;
                continue;
            }
        }
        if (ia >= a->len || ib >= b->len) return false;
        unsigned char ca = (unsigned char)a->s[ia++];
        unsigned char cb = (unsigned char)b->s[ib++];
        if (opt->icase) {
            if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32);
            if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32);
        }
        if (ca != cb) return false;
    }
    return ia == a->len && ib == b->len;
}

static bool split_lines(const char *buf, uint32_t len, const diff_opt_t *opt, lines_t *out) {
    uint32_t cnt = 0;
    for (uint32_t i = 0; i < len; i++) {
        if (buf[i] == '\n') cnt++;
    }
    if (len > 0 && buf[len - 1] != '\n') cnt++;
    out->v = cnt ? (line_t *)d_alloc(cnt * (uint32_t)sizeof(line_t)) : NULL;
    out->n = 0;
    if (cnt && !out->v) return false;
    uint32_t p = 0;
    while (p < len) {
        uint32_t s = p;
        while (p < len && buf[p] != '\n') p++;
        uint32_t e = p;
        if (e > s && buf[e - 1] == '\r') e--;
        out->v[out->n].s = buf + s;
        out->v[out->n].len = e - s;
        out->v[out->n].hash = line_hash(buf + s, e - s, opt);
        out->n++;
        if (p < len && buf[p] == '\n') p++;
    }
    return true;
}

// 編集スクリプト: 0 = EQ, 1 = DEL (A), 2 = INS (B)
typedef struct {
    uint8_t op;
    uint32_t idx; // A の index (EQ/DEL) または B の index (INS)
} edit_t;

// Myers O((N+M)D) 差分計算（前後共通部分をトリミングした範囲 [0..N), [0..M)）
static edit_t *compute_diff(const line_t *a, uint32_t N, const line_t *b, uint32_t M,
                            const diff_opt_t *opt, uint32_t *out_n) {
    uint32_t prefix = 0;
    while (prefix < N && prefix < M && line_eq(&a[prefix], &b[prefix], opt)) prefix++;
    uint32_t suffix = 0;
    while (suffix < (N - prefix) && suffix < (M - prefix) &&
           line_eq(&a[N - 1u - suffix], &b[M - 1u - suffix], opt)) suffix++;

    uint32_t n = N - prefix - suffix;
    uint32_t m = M - prefix - suffix;

    // 結果配列（最大 N + M）
    edit_t *res = (edit_t *)d_alloc((N + M + 1u) * (uint32_t)sizeof(edit_t));
    if (!res) return NULL;
    uint32_t rn = 0;

    for (uint32_t i = 0; i < prefix; i++) {
        res[rn].op = 0;
        res[rn].idx = i;
        rn++;
    }

    if (n == 0 && m == 0) {
        // 完全一致
    } else if (n == 0) {
        for (uint32_t j = 0; j < m; j++) {
            res[rn].op = 2; res[rn].idx = prefix + j; rn++;
        }
    } else if (m == 0) {
        for (uint32_t i = 0; i < n; i++) {
            res[rn].op = 1; res[rn].idx = prefix + i; rn++;
        }
    } else {
        int max_d = (int)(n + m);
        if (max_d > DIFF_MAX_D) max_d = DIFF_MAX_D;
        int v_sz = 2 * max_d + 1;
        int *v = (int *)d_alloc((uint32_t)v_sz * (uint32_t)sizeof(int));
        // trace: 各 d ごとに 2*d+1 個の x を保存（三角形配列）
        uint32_t trace_cap = (uint32_t)(max_d + 1) * (uint32_t)(max_d + 1);
        int *trace = (int *)d_alloc(trace_cap * (uint32_t)sizeof(int));
        int found_d = -1;
        if (v && trace) {
            memset(v, 0, (size_t)v_sz * sizeof(int));
            int off = max_d;
            for (int d = 0; d <= max_d && !d_stop(); d++) {
                // 現在 d の前状態を trace に記録
                int *row = trace + (uint32_t)d * (uint32_t)d;
                for (int k = -d; k <= d; k += 2) {
                    int x;
                    if (k == -d || (k != d && v[off + k - 1] < v[off + k + 1])) {
                        x = v[off + k + 1];
                    } else {
                        x = v[off + k - 1] + 1;
                    }
                    int y = x - k;
                    while (x < (int)n && y < (int)m &&
                           line_eq(&a[prefix + (uint32_t)x], &b[prefix + (uint32_t)y], opt)) {
                        x++;
                        y++;
                    }
                    v[off + k] = x;
                    row[(k + d) / 2] = x;
                    if (x >= (int)n && y >= (int)m) {
                        found_d = d;
                        break;
                    }
                }
                if (found_d >= 0) break;
            }
        }

        if (found_d >= 0) {
            // バックトラックで逆順に積んでから反転
            edit_t *mid = (edit_t *)d_alloc((n + m + 1u) * (uint32_t)sizeof(edit_t));
            uint32_t mn = 0;
            if (mid) {
                int x = (int)n, y = (int)m;
                for (int d = found_d; d > 0; d--) {
                    int *prev = trace + (uint32_t)(d - 1) * (uint32_t)(d - 1);
                    int k = x - y;
                    int prev_k;
                    if (k == -d || (k != d && prev[(k - 1 + (d - 1)) / 2] < prev[(k + 1 + (d - 1)) / 2])) {
                        prev_k = k + 1;
                    } else {
                        prev_k = k - 1;
                    }
                    int prev_x = prev[(prev_k + (d - 1)) / 2];
                    int prev_y = prev_x - prev_k;
                    while (x > prev_x && y > prev_y) {
                        x--; y--;
                        mid[mn].op = 0; mid[mn].idx = prefix + (uint32_t)x; mn++;
                    }
                    if (x == prev_x) {
                        y--;
                        mid[mn].op = 2; mid[mn].idx = prefix + (uint32_t)y; mn++;
                    } else {
                        x--;
                        mid[mn].op = 1; mid[mn].idx = prefix + (uint32_t)x; mn++;
                    }
                }
                while (x > 0 && y > 0) {
                    x--; y--;
                    mid[mn].op = 0; mid[mn].idx = prefix + (uint32_t)x; mn++;
                }
                for (uint32_t i = mn; i-- > 0; ) {
                    res[rn++] = mid[i];
                }
                d_free(mid);
            }
        } else {
            // 差分が大きすぎる場合のフォールバック（全削除+全挿入）
            for (uint32_t i = 0; i < n; i++) {
                res[rn].op = 1; res[rn].idx = prefix + i; rn++;
            }
            for (uint32_t j = 0; j < m; j++) {
                res[rn].op = 2; res[rn].idx = prefix + j; rn++;
            }
        }
        d_free(v);
        d_free(trace);
    }

    for (uint32_t i = 0; i < suffix; i++) {
        res[rn].op = 0;
        res[rn].idx = N - suffix + i;
        rn++;
    }
    *out_n = rn;
    return res;
}

static void print_normal(const edit_t *ed, uint32_t en, const lines_t *A, const lines_t *B) {
    uint32_t ai = 0, bi = 0, i = 0;
    char hdr[64];
    while (i < en && !d_stop()) {
        if (ed[i].op == 0) { ai++; bi++; i++; continue; }
        uint32_t a0 = ai, b0 = bi;
        uint32_t del = 0, ins = 0;
        uint32_t start = i;
        while (i < en && ed[i].op != 0) {
            if (ed[i].op == 1) { del++; ai++; }
            else { ins++; bi++; }
            i++;
        }
        if (del > 0 && ins > 0) {
            if (del == 1 && ins == 1) snprintf(hdr, sizeof hdr, "%luc%lu\n", (unsigned long)(a0 + 1), (unsigned long)(b0 + 1));
            else if (del == 1) snprintf(hdr, sizeof hdr, "%luc%lu,%lu\n", (unsigned long)(a0 + 1), (unsigned long)(b0 + 1), (unsigned long)(b0 + ins));
            else if (ins == 1) snprintf(hdr, sizeof hdr, "%lu,%luc%lu\n", (unsigned long)(a0 + 1), (unsigned long)(a0 + del), (unsigned long)(b0 + 1));
            else snprintf(hdr, sizeof hdr, "%lu,%luc%lu,%lu\n", (unsigned long)(a0 + 1), (unsigned long)(a0 + del), (unsigned long)(b0 + 1), (unsigned long)(b0 + ins));
        } else if (del > 0) {
            if (del == 1) snprintf(hdr, sizeof hdr, "%lud%lu\n", (unsigned long)(a0 + 1), (unsigned long)b0);
            else snprintf(hdr, sizeof hdr, "%lu,%lud%lu\n", (unsigned long)(a0 + 1), (unsigned long)(a0 + del), (unsigned long)b0);
        } else {
            if (ins == 1) snprintf(hdr, sizeof hdr, "%lua%lu\n", (unsigned long)a0, (unsigned long)(b0 + 1));
            else snprintf(hdr, sizeof hdr, "%lua%lu,%lu\n", (unsigned long)a0, (unsigned long)(b0 + 1), (unsigned long)(b0 + ins));
        }
        d_puts(hdr);
        for (uint32_t k = start; k < i; k++) {
            if (ed[k].op == 1) {
                d_out("< ", 2u);
                d_out(A->v[ed[k].idx].s, A->v[ed[k].idx].len);
                d_out("\n", 1u);
            }
        }
        if (del > 0 && ins > 0) d_puts("---\n");
        for (uint32_t k = start; k < i; k++) {
            if (ed[k].op == 2) {
                d_out("> ", 2u);
                d_out(B->v[ed[k].idx].s, B->v[ed[k].idx].len);
                d_out("\n", 1u);
            }
        }
    }
}

static void print_unified(const edit_t *ed, uint32_t en, const lines_t *A, const lines_t *B,
                          const char *fa, const char *fb, int ctx) {
    char hdr[320];
    snprintf(hdr, sizeof hdr, "--- %s\n+++ %s\n", fa, fb);
    d_puts(hdr);

    // 各 edit 位置の (a_pos, b_pos) を追跡しながらハンクにまとめる
    uint32_t *apos = (uint32_t *)d_alloc((en + 1u) * (uint32_t)sizeof(uint32_t));
    uint32_t *bpos = (uint32_t *)d_alloc((en + 1u) * (uint32_t)sizeof(uint32_t));
    if (!apos || !bpos) { d_free(apos); d_free(bpos); return; }
    uint32_t ap = 0, bp = 0;
    for (uint32_t i = 0; i < en; i++) {
        apos[i] = ap;
        bpos[i] = bp;
        if (ed[i].op == 0) { ap++; bp++; }
        else if (ed[i].op == 1) ap++;
        else bp++;
    }
    apos[en] = ap;
    bpos[en] = bp;

    uint32_t i = 0;
    while (i < en && !d_stop()) {
        while (i < en && ed[i].op == 0) i++;
        if (i >= en) break;
        uint32_t hs = (i > (uint32_t)ctx) ? (i - (uint32_t)ctx) : 0u;
        uint32_t he = i;
        while (he < en) {
            if (ed[he].op != 0) { he++; continue; }
            uint32_t eq_run = 0;
            while (he + eq_run < en && ed[he + eq_run].op == 0) eq_run++;
            if (he + eq_run >= en) {
                he += (eq_run < (uint32_t)ctx) ? eq_run : (uint32_t)ctx;
                break;
            }
            if (eq_run > (uint32_t)(2 * ctx)) {
                he += (uint32_t)ctx;
                break;
            }
            he += eq_run;
        }
        uint32_t a_cnt = apos[he] - apos[hs];
        uint32_t b_cnt = bpos[he] - bpos[hs];
        uint32_t a_start = (a_cnt > 0) ? (apos[hs] + 1u) : apos[hs];
        uint32_t b_start = (b_cnt > 0) ? (bpos[hs] + 1u) : bpos[hs];
        snprintf(hdr, sizeof hdr, "@@ -%lu,%lu +%lu,%lu @@\n",
                 (unsigned long)a_start, (unsigned long)a_cnt,
                 (unsigned long)b_start, (unsigned long)b_cnt);
        d_puts(hdr);
        for (uint32_t k = hs; k < he; k++) {
            if (ed[k].op == 0) {
                d_out(" ", 1u);
                d_out(A->v[ed[k].idx].s, A->v[ed[k].idx].len);
            } else if (ed[k].op == 1) {
                d_out("-", 1u);
                d_out(A->v[ed[k].idx].s, A->v[ed[k].idx].len);
            } else {
                d_out("+", 1u);
                d_out(B->v[ed[k].idx].s, B->v[ed[k].idx].len);
            }
            d_out("\n", 1u);
        }
        i = he;
    }
    d_free(apos);
    d_free(bpos);
}

static int run_diff(int argc, char **argv) {
    diff_opt_t opt;
    memset(&opt, 0, sizeof opt);
    opt.ctx_lines = 3;

    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { i++; break; }
        if (strcmp(argv[i], "-U") == 0 && i + 1 < argc) {
            opt.unified = true;
            opt.ctx_lines = atoi(argv[i + 1]);
            if (opt.ctx_lines < 0) opt.ctx_lines = 0;
            i += 2;
            continue;
        }
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'u') opt.unified = true;
            else if (*o == 'q') opt.brief = true;
            else if (*o == 'i') opt.icase = true;
            else if (*o == 'b') opt.ign_space_change = true;
            else if (*o == 'w') opt.ign_all_space = true;
            else {
                d_err("usage: diff [-u] [-U N] [-q] [-i] [-b] [-w] FILE1 FILE2\n");
                return 2;
            }
        }
        i++;
    }
    if (argc - i != 2) {
        d_err("usage: diff [-u] [-U N] [-q] [-i] [-b] [-w] FILE1 FILE2\n");
        return 2;
    }
    const char *fa = argv[i];
    const char *fb = argv[i + 1];

    uint32_t la = 0, lb = 0;
    char *ba = (strcmp(fa, "-") == 0) ? d_read_stdin(&la) : d_read_file(fa, &la);
    if (!ba) {
        d_err("diff: cannot open ");
        d_err(fa);
        d_err("\n");
        return 2;
    }
    char *bb = (strcmp(fb, "-") == 0) ? d_read_stdin(&lb) : d_read_file(fb, &lb);
    if (!bb) {
        d_free(ba);
        d_err("diff: cannot open ");
        d_err(fb);
        d_err("\n");
        return 2;
    }

    lines_t A = {0}, B = {0};
    int rc = 0;
    if (!split_lines(ba, la, &opt, &A) || !split_lines(bb, lb, &opt, &B)) {
        d_err("diff: out of memory\n");
        rc = 2;
        goto cleanup;
    }

    uint32_t en = 0;
    edit_t *ed = compute_diff(A.v, A.n, B.v, B.n, &opt, &en);
    if (!ed) {
        d_err("diff: out of memory\n");
        rc = 2;
        goto cleanup;
    }

    bool differs = false;
    for (uint32_t k = 0; k < en; k++) {
        if (ed[k].op != 0) { differs = true; break; }
    }
    if (differs) {
        rc = 1;
        if (opt.brief) {
            char msg[320];
            snprintf(msg, sizeof msg, "Files %s and %s differ\n", fa, fb);
            d_puts(msg);
        } else if (opt.unified) {
            print_unified(ed, en, &A, &B, fa, fb, opt.ctx_lines);
        } else {
            print_normal(ed, en, &A, &B);
        }
    }
    d_free(ed);

cleanup: ;
    d_free(A.v);
    d_free(B.v);
    d_free(ba);
    d_free(bb);
    return rc;
}

#ifdef SGX_HOST_TEST
int main(int argc, char **argv) { return run_diff(argc, argv); }
#else
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return run_diff(argc, argv);
}
#endif
