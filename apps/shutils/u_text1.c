// テキスト整形・抽出系 SGX コマンド群
// 2026-12-14: head, tail, tee, wc, sort, uniq, cut, paste, fold, tr
#include "shutil.h"

#if defined(CMD_HEAD)
static int run_head(int argc, char **argv) {
    int n = 10;
    int i = 1;
    if (i < argc && strcmp(argv[i], "-n") == 0 && i + 1 < argc) { n = atoi(argv[i + 1]); i += 2; }
    else if (i < argc && argv[i][0] == '-' && isdigit((unsigned char)argv[i][1])) { n = atoi(argv[i] + 1); i++; }
    if (n < 0) n = 0;
    int rc = 0, nf = (i < argc) ? (argc - i) : 1;
    for (int f = 0; f < nf; f++) {
        const char *fn = (i < argc) ? argv[i + f] : "-";
        uint32_t len = 0;
        char *b = su_read_arg(fn, &len);
        if (!b) { su_err("head: cannot open "); su_err(fn); su_err("\n"); rc = 1; continue; }
        int cnt = 0;
        uint32_t p = 0;
        while (p < len && cnt < n) {
            uint32_t s = p;
            while (p < len && b[p] != '\n') p++;
            if (p < len) p++;
            su_out(b + s, p - s);
            cnt++;
        }
        su_free(b);
    }
    return rc;
}
SU_MAIN(run_head)

#elif defined(CMD_TAIL)
static int run_tail(int argc, char **argv) {
    int n = 10;
    int i = 1;
    if (i < argc && strcmp(argv[i], "-n") == 0 && i + 1 < argc) { n = atoi(argv[i + 1]); i += 2; }
    else if (i < argc && argv[i][0] == '-' && isdigit((unsigned char)argv[i][1])) { n = atoi(argv[i] + 1); i++; }
    if (n < 0) n = 0;
    int rc = 0, nf = (i < argc) ? (argc - i) : 1;
    for (int f = 0; f < nf; f++) {
        const char *fn = (i < argc) ? argv[i + f] : "-";
        uint32_t len = 0;
        char *b = su_read_arg(fn, &len);
        if (!b) { su_err("tail: cannot open "); su_err(fn); su_err("\n"); rc = 1; continue; }
        int cnt = 0;
        uint32_t p = len;
        if (p > 0 && b[p - 1] == '\n') p--;
        while (p > 0 && cnt < n) {
            if (b[p - 1] == '\n') { cnt++; if (cnt >= n) break; }
            p--;
        }
        if (n > 0) su_out(b + p, len - p);
        su_free(b);
    }
    return rc;
}
SU_MAIN(run_tail)

#elif defined(CMD_TEE)
static int run_tee(int argc, char **argv) {
    bool app = false;
    int i = 1;
    if (i < argc && strcmp(argv[i], "-a") == 0) { app = true; i++; }
    uint32_t len = 0;
    char *b = su_read_stdin(&len);
    if (!b) return 1;
    su_out(b, len);
    int rc = 0;
    for (; i < argc; i++) {
        if (app) {
            uint32_t ol = 0;
            char *ob = su_read_file(argv[i], &ol);
            char *nb = (char *)su_alloc(ol + len + 1u);
            if (nb) {
                if (ob && ol) memcpy(nb, ob, ol);
                if (len) memcpy(nb + ol, b, len);
                if (!su_write_file(argv[i], nb, ol + len)) rc = 1;
                su_free(nb);
            } else rc = 1;
            su_free(ob);
        } else {
            if (!su_write_file(argv[i], b, len)) rc = 1;
        }
    }
    su_free(b);
    return rc;
}
SU_MAIN(run_tee)

#elif defined(CMD_WC)
static int run_wc(int argc, char **argv) {
    bool sl = false, sw = false, sc = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'l') sl = true;
            else if (*o == 'w') sw = true;
            else if (*o == 'c' || *o == 'm') sc = true;
        }
        i++;
    }
    if (!sl && !sw && !sc) sl = sw = sc = true;
    int rc = 0, nf = (i < argc) ? (argc - i) : 1;
    uint64_t tl = 0, tw = 0, tc = 0;
    for (int f = 0; f < nf; f++) {
        const char *fn = (i < argc) ? argv[i + f] : "-";
        uint32_t len = 0;
        char *b = su_read_arg(fn, &len);
        if (!b) { su_err("wc: cannot open "); su_err(fn); su_err("\n"); rc = 1; continue; }
        uint64_t nl = 0, nw = 0;
        bool inw = false;
        for (uint32_t k = 0; k < len; k++) {
            unsigned char c = (unsigned char)b[k];
            if (c == '\n') nl++;
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') inw = false;
            else if (!inw) { inw = true; nw++; }
        }
        tl += nl; tw += nw; tc += len;
        char out[128];
        int o = 0;
        if (sl) o += snprintf(out + o, sizeof out - (size_t)o, "%7llu ", (unsigned long long)nl);
        if (sw) o += snprintf(out + o, sizeof out - (size_t)o, "%7llu ", (unsigned long long)nw);
        if (sc) o += snprintf(out + o, sizeof out - (size_t)o, "%7lu ", (unsigned long)len);
        if (i < argc) snprintf(out + o, sizeof out - (size_t)o, "%s\n", fn);
        else snprintf(out + o, sizeof out - (size_t)o, "\n");
        su_puts(out);
        su_free(b);
    }
    if (nf > 1) {
        char out[128];
        int o = 0;
        if (sl) o += snprintf(out + o, sizeof out - (size_t)o, "%7llu ", (unsigned long long)tl);
        if (sw) o += snprintf(out + o, sizeof out - (size_t)o, "%7llu ", (unsigned long long)tw);
        if (sc) o += snprintf(out + o, sizeof out - (size_t)o, "%7llu ", (unsigned long long)tc);
        snprintf(out + o, sizeof out - (size_t)o, "total\n");
        su_puts(out);
    }
    return rc;
}
SU_MAIN(run_wc)

#elif defined(CMD_SORT)
static bool g_num, g_rev, g_fold;
static int s_cmp(const void *a, const void *b) {
    const char *x = *(const char *const *)a;
    const char *y = *(const char *const *)b;
    int r = 0;
    if (g_num) {
        double dx = strtod(x, NULL), dy = strtod(y, NULL);
        r = (dx < dy) ? -1 : ((dx > dy) ? 1 : 0);
    } else if (g_fold) {
        while (*x && *y) {
            char cx = (char)tolower((unsigned char)*x++), cy = (char)tolower((unsigned char)*y++);
            if (cx != cy) { r = (int)(unsigned char)cx - (int)(unsigned char)cy; break; }
        }
        if (r == 0) r = (int)(unsigned char)*x - (int)(unsigned char)*y;
    } else {
        r = strcmp(x, y);
    }
    return g_rev ? -r : r;
}
static int run_sort(int argc, char **argv) {
    bool uniq = false;
    g_num = g_rev = g_fold = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'n') g_num = true;
            else if (*o == 'r') g_rev = true;
            else if (*o == 'f') g_fold = true;
            else if (*o == 'u') uniq = true;
        }
        i++;
    }
    uint32_t len = 0;
    char *b = su_read_arg((i < argc) ? argv[i] : "-", &len);
    if (!b) return 1;
    uint32_t nl = 0;
    for (uint32_t k = 0; k < len; k++) if (b[k] == '\n') nl++;
    if (len > 0 && b[len - 1] != '\n') nl++;
    char **ls = nl ? (char **)su_alloc(nl * (uint32_t)sizeof(char *)) : NULL;
    uint32_t n = 0, p = 0;
    while (p < len && ls && n < nl) {
        ls[n++] = b + p;
        while (p < len && b[p] != '\n') p++;
        if (p > 0 && b[p - 1] == '\r') b[p - 1] = '\0';
        if (p < len) b[p++] = '\0';
    }
    if (n > 1) qsort(ls, n, sizeof(char *), s_cmp);
    for (uint32_t k = 0; k < n; k++) {
        if (uniq && k > 0 && strcmp(ls[k], ls[k - 1]) == 0) continue;
        su_puts(ls[k]); su_puts("\n");
    }
    su_free(ls);
    su_free(b);
    return 0;
}
SU_MAIN(run_sort)

#elif defined(CMD_UNIQ)
static int run_uniq(int argc, char **argv) {
    bool cnt = false, dup = false, uni = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'c') cnt = true;
            else if (*o == 'd') dup = true;
            else if (*o == 'u') uni = true;
        }
        i++;
    }
    uint32_t len = 0;
    char *b = su_read_arg((i < argc) ? argv[i] : "-", &len);
    if (!b) return 1;
    char *prev = NULL;
    uint32_t pc = 0, p = 0;
    while (p < len) {
        char *s = b + p;
        while (p < len && b[p] != '\n') p++;
        if (p > 0 && b[p - 1] == '\r') b[p - 1] = '\0';
        if (p < len) b[p++] = '\0';
        if (prev && strcmp(prev, s) == 0) {
            pc++;
        } else {
            if (prev) {
                bool show = (!dup && !uni) || (dup && pc > 1) || (uni && pc == 1);
                if (show) {
                    if (cnt) { char cb[24]; snprintf(cb, sizeof cb, "%7lu ", (unsigned long)pc); su_puts(cb); }
                    su_puts(prev); su_puts("\n");
                }
            }
            prev = s;
            pc = 1;
        }
    }
    if (prev) {
        bool show = (!dup && !uni) || (dup && pc > 1) || (uni && pc == 1);
        if (show) {
            if (cnt) { char cb[24]; snprintf(cb, sizeof cb, "%7lu ", (unsigned long)pc); su_puts(cb); }
            su_puts(prev); su_puts("\n");
        }
    }
    su_free(b);
    return 0;
}
SU_MAIN(run_uniq)

#elif defined(CMD_CUT)
static bool in_ranges(const char *spec, uint32_t idx) {
    const char *p = spec;
    while (*p) {
        uint32_t a = 1u, b = 0xFFFFFFFFu;
        if (*p != '-') { a = (uint32_t)strtoul(p, (char **)&p, 10); b = a; }
        if (*p == '-') {
            p++;
            b = (*p && *p != ',') ? (uint32_t)strtoul(p, (char **)&p, 10) : 0xFFFFFFFFu;
        }
        if (idx >= a && idx <= b) return true;
        if (*p == ',') p++;
        else break;
    }
    return false;
}
static int run_cut(int argc, char **argv) {
    char delim = '\t';
    const char *fspec = NULL, *cspec = NULL;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) { delim = argv[i + 1][0]; i += 2; }
        else if (strncmp(argv[i], "-d", 2) == 0) { delim = argv[i][2]; i++; }
        else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) { fspec = argv[i + 1]; i += 2; }
        else if (strncmp(argv[i], "-f", 2) == 0) { fspec = argv[i] + 2; i++; }
        else if ((strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "-b") == 0) && i + 1 < argc) { cspec = argv[i + 1]; i += 2; }
        else if (strncmp(argv[i], "-c", 2) == 0 || strncmp(argv[i], "-b", 2) == 0) { cspec = argv[i] + 2; i++; }
        else break;
    }
    if (!fspec && !cspec) { su_err("usage: cut [-d DELIM] -f LIST | -c LIST [FILE...]\n"); return 1; }
    uint32_t len = 0;
    char *b = su_read_arg((i < argc) ? argv[i] : "-", &len);
    if (!b) return 1;
    uint32_t p = 0;
    while (p < len) {
        uint32_t s = p;
        while (p < len && b[p] != '\n') p++;
        uint32_t e = p;
        if (e > s && b[e - 1] == '\r') e--;
        if (cspec) {
            for (uint32_t k = s; k < e; k++) {
                if (in_ranges(cspec, (k - s) + 1u)) su_out(&b[k], 1u);
            }
        } else {
            uint32_t fi = 1u, fs = s;
            bool first = true;
            for (uint32_t k = s; k <= e; k++) {
                if (k == e || b[k] == delim) {
                    if (in_ranges(fspec, fi)) {
                        if (!first) su_out(&delim, 1u);
                        su_out(b + fs, k - fs);
                        first = false;
                    }
                    fi++;
                    fs = k + 1u;
                }
            }
        }
        su_puts("\n");
        if (p < len) p++;
    }
    su_free(b);
    return 0;
}
SU_MAIN(run_cut)

#elif defined(CMD_PASTE)
static int run_paste(int argc, char **argv) {
    char delim = '\t';
    int i = 1;
    if (i + 1 < argc && strcmp(argv[i], "-d") == 0) { delim = argv[i + 1][0]; i += 2; }
    int nf = argc - i;
    if (nf <= 0 || nf > 16) { su_err("usage: paste [-d DELIM] FILE...\n"); return 1; }
    char *bs[16] = {0};
    uint32_t ls[16] = {0}, ps[16] = {0};
    for (int f = 0; f < nf; f++) {
        bs[f] = su_read_arg(argv[i + f], &ls[f]);
        if (!bs[f]) { for (int k = 0; k < f; k++) su_free(bs[k]); return 1; }
    }
    for (;;) {
        bool any = false;
        for (int f = 0; f < nf; f++) if (ps[f] < ls[f]) any = true;
        if (!any) break;
        for (int f = 0; f < nf; f++) {
            if (f > 0) su_out(&delim, 1u);
            uint32_t s = ps[f], p = s;
            while (p < ls[f] && bs[f][p] != '\n') p++;
            uint32_t e = p;
            if (e > s && bs[f][e - 1] == '\r') e--;
            su_out(bs[f] + s, e - s);
            ps[f] = (p < ls[f]) ? (p + 1u) : ls[f];
        }
        su_puts("\n");
    }
    for (int f = 0; f < nf; f++) su_free(bs[f]);
    return 0;
}
SU_MAIN(run_paste)

#elif defined(CMD_FOLD)
static int run_fold(int argc, char **argv) {
    uint32_t w = 80u;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "-w") == 0 && i + 1 < argc) { w = (uint32_t)atoi(argv[i + 1]); i += 2; }
        else if (strncmp(argv[i], "-w", 2) == 0) { w = (uint32_t)atoi(argv[i] + 2); i++; }
        else if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "-b") == 0) i++;
        else break;
    }
    if (w == 0u) w = 80u;
    uint32_t len = 0;
    char *b = su_read_arg((i < argc) ? argv[i] : "-", &len);
    if (!b) return 1;
    uint32_t col = 0;
    for (uint32_t k = 0; k < len; k++) {
        if (b[k] == '\n') { su_puts("\n"); col = 0; continue; }
        if (col >= w) { su_puts("\n"); col = 0; }
        su_out(&b[k], 1u);
        col++;
    }
    su_free(b);
    return 0;
}
SU_MAIN(run_fold)

#elif defined(CMD_TR)
static uint32_t expand_set(const char *s, uint8_t out[256]) {
    uint32_t n = 0;
    for (const char *p = s; *p && n < 256u; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            uint8_t c = (uint8_t)*p;
            if (*p == 'n') c = '\n';
            else if (*p == 't') c = '\t';
            else if (*p == 'r') c = '\r';
            out[n++] = c;
        } else if (p[1] == '-' && p[2]) {
            uint8_t c1 = (uint8_t)p[0], c2 = (uint8_t)p[2];
            for (unsigned c = c1; c <= c2 && n < 256u; c++) out[n++] = (uint8_t)c;
            p += 2;
        } else {
            out[n++] = (uint8_t)*p;
        }
    }
    return n;
}
static int run_tr(int argc, char **argv) {
    bool del = false, sqz = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'd') del = true;
            else if (*o == 's') sqz = true;
        }
        i++;
    }
    if (i >= argc || (!del && i + 1 >= argc)) { su_err("usage: tr [-ds] SET1 [SET2]\n"); return 1; }
    uint8_t s1[256], s2[256];
    uint32_t n1 = expand_set(argv[i], s1);
    uint32_t n2 = (i + 1 < argc) ? expand_set(argv[i + 1], s2) : 0u;
    uint32_t len = 0;
    char *b = su_read_stdin(&len);
    if (!b) return 1;
    int prev = -1;
    for (uint32_t k = 0; k < len; k++) {
        uint8_t c = (uint8_t)b[k];
        int idx = -1;
        for (uint32_t j = 0; j < n1; j++) if (s1[j] == c) { idx = (int)j; break; }
        if (del) {
            if (idx >= 0) continue;
        } else if (idx >= 0 && n2 > 0) {
            c = s2[(uint32_t)idx < n2 ? (uint32_t)idx : (n2 - 1u)];
        }
        if (sqz && (int)c == prev) {
            bool in_sq = false;
            const uint8_t *ss = (n2 > 0) ? s2 : s1;
            uint32_t sn = (n2 > 0) ? n2 : n1;
            for (uint32_t j = 0; j < sn; j++) if (ss[j] == c) { in_sq = true; break; }
            if (in_sq) continue;
        }
        char oc = (char)c;
        su_out(&oc, 1u);
        prev = (int)c;
    }
    su_free(b);
    return 0;
}
SU_MAIN(run_tr)

#else
#error "Select one CMD_* macro for u_text1.c"
#endif
