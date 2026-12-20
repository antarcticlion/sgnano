// テキスト変換・比較・バイナリ・式評価 SGX コマンド群
// 2026-12-14: expand, unexpand, comm, cmp, cksum, od, dd, split, expr
#include "shutil.h"

#if defined(CMD_EXPAND)
static int run_expand(int argc, char **argv) {
    uint32_t tab = 8u;
    int i = 1;
    if (i + 1 < argc && strcmp(argv[i], "-t") == 0) { tab = (uint32_t)atoi(argv[i + 1]); i += 2; }
    if (tab == 0u) tab = 8u;
    uint32_t len = 0;
    char *b = su_read_arg((i < argc) ? argv[i] : "-", &len);
    if (!b) return 1;
    uint32_t col = 0;
    for (uint32_t k = 0; k < len; k++) {
        if (b[k] == '\t') {
            uint32_t sp = tab - (col % tab);
            for (uint32_t j = 0; j < sp; j++) su_out(" ", 1u);
            col += sp;
        } else {
            su_out(&b[k], 1u);
            col = (b[k] == '\n') ? 0u : (col + 1u);
        }
    }
    su_free(b);
    return 0;
}
SU_MAIN(run_expand)

#elif defined(CMD_UNEXPAND)
static int run_unexpand(int argc, char **argv) {
    uint32_t tab = 8u;
    bool all = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "-a") == 0) { all = true; i++; }
        else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) { tab = (uint32_t)atoi(argv[i + 1]); i += 2; }
        else break;
    }
    if (tab == 0u) tab = 8u;
    uint32_t len = 0;
    char *b = su_read_arg((i < argc) ? argv[i] : "-", &len);
    if (!b) return 1;
    uint32_t col = 0, sp = 0;
    bool lead = true;
    for (uint32_t k = 0; k < len; k++) {
        if (b[k] == ' ' && (lead || all)) {
            sp++;
            col++;
            if (col % tab == 0u) { su_out("\t", 1u); sp = 0; }
        } else {
            while (sp > 0) { su_out(" ", 1u); sp--; }
            su_out(&b[k], 1u);
            if (b[k] == '\n') { col = 0; lead = true; }
            else { col++; lead = false; }
        }
    }
    while (sp > 0) { su_out(" ", 1u); sp--; }
    su_free(b);
    return 0;
}
SU_MAIN(run_unexpand)

#elif defined(CMD_COMM)
static int run_comm(int argc, char **argv) {
    bool s1 = false, s2 = false, s3 = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == '1') s1 = true;
            else if (*o == '2') s2 = true;
            else if (*o == '3') s3 = true;
        }
        i++;
    }
    if (argc - i != 2) { su_err("usage: comm [-123] FILE1 FILE2\n"); return 1; }
    uint32_t la = 0, lb = 0;
    char *ba = su_read_arg(argv[i], &la);
    char *bb = su_read_arg(argv[i + 1], &lb);
    if (!ba || !bb) { su_free(ba); su_free(bb); return 1; }
    uint32_t pa = 0, pb = 0;
    while (pa < la || pb < lb) {
        uint32_t sa = pa, ea = pa;
        if (pa < la) { while (ea < la && ba[ea] != '\n') ea++; }
        uint32_t sb = pb, eb = pb;
        if (pb < lb) { while (eb < lb && bb[eb] != '\n') eb++; }
        int cmp;
        if (pa >= la) cmp = 1;
        else if (pb >= lb) cmp = -1;
        else {
            uint32_t na = ea - sa, nb = eb - sb;
            uint32_t mn = na < nb ? na : nb;
            cmp = memcmp(ba + sa, bb + sb, mn);
            if (cmp == 0) cmp = (na < nb) ? -1 : ((na > nb) ? 1 : 0);
        }
        if (cmp < 0) {
            if (!s1) { su_out(ba + sa, ea - sa); su_puts("\n"); }
            pa = (ea < la) ? (ea + 1u) : la;
        } else if (cmp > 0) {
            if (!s2) { if (!s1) su_puts("\t"); su_out(bb + sb, eb - sb); su_puts("\n"); }
            pb = (eb < lb) ? (eb + 1u) : lb;
        } else {
            if (!s3) {
                if (!s1) su_puts("\t");
                if (!s2) su_puts("\t");
                su_out(ba + sa, ea - sa); su_puts("\n");
            }
            pa = (ea < la) ? (ea + 1u) : la;
            pb = (eb < lb) ? (eb + 1u) : lb;
        }
    }
    su_free(ba); su_free(bb);
    return 0;
}
SU_MAIN(run_comm)

#elif defined(CMD_CMP)
// 頭から何バイト同じか。4 バイトずつ（置き場は 4 の倍数の番地）
static uint32_t cmp_same(const char *a, const char *b, uint32_t n) {
    uint32_t k = 0;
    while (((k + 4u) <= n) && (*(const uint32_t *)(a + k) == *(const uint32_t *)(b + k))) k += 4u;
    while ((k < n) && (a[k] == b[k])) k++;
    return k;
}

// 大きいファイルを 64KB ずつ比べる（2026-12-19。丸ごと読むと 4MB を越えるものが比べられなかった）。
// 両方を開けなければ false（前からの道で）。*at = 違う位置、*line = その行、*rc = 0 / 1 / 2（読めない）
static bool cmp_big(const char *a, const char *b, uint32_t *at, uint32_t *line, int *rc,
                    uint32_t *la, uint32_t *lb, bool want_line) {
    enum { STEP = 64 * 1024 };
    su_stat_t sa, sb;
    if ((strcmp(a, "-") == 0) || (strcmp(b, "-") == 0)) return false;
    if (!su_stat(a, &sa) || !su_stat(b, &sb) || sa.is_dir || sb.is_dir) return false;
    if ((sa.size < (8u * STEP)) && (sb.size < (8u * STEP))) return false;
    su_ra_t *const fa = su_ra_open(a);
    su_ra_t *const fb = su_ra_open(b);
    // PSRAM のキャッシュは 8KB ごとに同じ場所へ重なるので、2 つの受け場を半分ずらす
    char *const ba = (char *)su_alloc((2u * STEP) + 4096u);
    const bool ok = ((fa != NULL) && (fb != NULL) && (ba != NULL));
    if (ok) {
        char *const bb = (ba + STEP + 4096u);
        const uint32_t mn = ((sa.size < sb.size) ? sa.size : sb.size);
        *la = sa.size;
        *lb = sb.size;
        for (uint32_t off = 0; (off < mn) && (*rc == 0) && !su_stop(); off += STEP) {
            const uint32_t n = (((mn - off) < STEP) ? (mn - off) : STEP);
            if (!su_ra_read(fa, off, ba, n) || !su_ra_read(fb, off, bb, n)) { *rc = 2; break; }
            const uint32_t k = cmp_same(ba, bb, n);
            if (k < n) { *at = (off + k); *rc = 1; }
        }
        // 行の番号は、違いが見つかったときだけ頭から数える
        for (uint32_t off = 0; (*rc == 1) && want_line && (off < *at) && !su_stop(); off += STEP) {
            const uint32_t n = (((*at - off) < STEP) ? (*at - off) : STEP);
            if (!su_ra_read(fa, off, ba, n)) { *rc = 2; break; }
            for (uint32_t k = 0; k < n; k++) if (ba[k] == '\n') (*line)++;
        }
    }
    su_free(ba);
    if (fa) su_ra_close(fa);
    if (fb) su_ra_close(fb);
    return ok;
}
static int run_cmp(int argc, char **argv) {
    bool silent = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "-s") == 0) { silent = true; i++; }
        else break;
    }
    if (argc - i != 2) { su_err("usage: cmp [-s] FILE1 FILE2\n"); return 2; }
    uint32_t la = 0, lb = 0;
    uint32_t line = 1u, at = 0;
    int rc = 0;
    char *ba = NULL, *bb = NULL;
    if (!cmp_big(argv[i], argv[i + 1], &at, &line, &rc, &la, &lb, !silent)) {
        ba = su_read_arg(argv[i], &la);
        bb = su_read_arg(argv[i + 1], &lb);
        if (!ba || !bb) {
            su_err("cmp: cannot read ");
            su_err(ba ? argv[i + 1] : argv[i]);
            su_err("\n");
            su_free(ba); su_free(bb);
            return 2;
        }
        const uint32_t mn = la < lb ? la : lb;
        for (at = 0; at < mn; at++) {
            if (ba[at] != bb[at]) { rc = 1; break; }
            if (ba[at] == '\n') line++;
        }
    }
    if (rc == 2) su_err("cmp: read error\n");
    if ((rc == 1) && !silent) {
        char msg[256];
        snprintf(msg, sizeof msg, "%s %s differ: byte %lu, line %lu\n",
                 argv[i], argv[i + 1], (unsigned long)(at + 1u), (unsigned long)line);
        su_puts(msg);
    }
    if (rc == 0 && la != lb) {
        if (!silent) {
            char msg[256];
            snprintf(msg, sizeof msg, "cmp: EOF on %s\n", (la < lb) ? argv[i] : argv[i + 1]);
            su_err(msg);
        }
        rc = 1;
    }
    su_free(ba); su_free(bb);
    return rc;
}
SU_MAIN(run_cmp)

#elif defined(CMD_CKSUM)
// POSIX CRC-32 (polynomial 0x04C11DB7, MSB-first, length appended)
static uint32_t posix_crc(const uint8_t *d, uint32_t len) {
    uint32_t crc = 0;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= ((uint32_t)d[i] << 24);
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x80000000u) ? ((crc << 1) ^ 0x04C11DB7u) : (crc << 1);
    }
    for (uint32_t n = len; n > 0; n >>= 8) {
        crc ^= ((n & 0xFFu) << 24);
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x80000000u) ? ((crc << 1) ^ 0x04C11DB7u) : (crc << 1);
    }
    return ~crc;
}
static int run_cksum(int argc, char **argv) {
    int rc = 0, nf = (argc > 1) ? (argc - 1) : 1;
    for (int f = 0; f < nf; f++) {
        const char *fn = (argc > 1) ? argv[1 + f] : "-";
        uint32_t len = 0;
        char *b = su_read_arg(fn, &len);
        if (!b) { su_err("cksum: cannot open "); su_err(fn); su_err("\n"); rc = 1; continue; }
        uint32_t c = posix_crc((const uint8_t *)b, len);
        char out[128];
        if (argc > 1) snprintf(out, sizeof out, "%lu %lu %s\n", (unsigned long)c, (unsigned long)len, fn);
        else snprintf(out, sizeof out, "%lu %lu\n", (unsigned long)c, (unsigned long)len);
        su_puts(out);
        su_free(b);
    }
    return rc;
}
SU_MAIN(run_cksum)

#elif defined(CMD_OD)
static int run_od(int argc, char **argv) {
    char fmt = 'x'; // x=hex1, o=oct1, c=char
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) { fmt = argv[i + 1][0]; i += 2; }
        else if (strcmp(argv[i], "-x") == 0) { fmt = 'x'; i++; }
        else if (strcmp(argv[i], "-c") == 0) { fmt = 'c'; i++; }
        else if (strcmp(argv[i], "-o") == 0) { fmt = 'o'; i++; }
        else break;
    }
    uint32_t len = 0;
    char *b = su_read_arg((i < argc) ? argv[i] : "-", &len);
    if (!b) return 1;
    for (uint32_t off = 0; off < len && !su_stop(); off += 16u) {
        char line[128];
        int o = snprintf(line, sizeof line, "%07lo", (unsigned long)off);
        for (uint32_t k = 0; k < 16u && off + k < len; k++) {
            uint8_t c = (uint8_t)b[off + k];
            if (fmt == 'o') o += snprintf(line + o, sizeof line - (size_t)o, " %03o", c);
            else if (fmt == 'c') {
                if (c == '\n') o += snprintf(line + o, sizeof line - (size_t)o, "  \\n");
                else if (c == '\t') o += snprintf(line + o, sizeof line - (size_t)o, "  \\t");
                else if (c >= 0x20 && c < 0x7F) o += snprintf(line + o, sizeof line - (size_t)o, "   %c", c);
                else o += snprintf(line + o, sizeof line - (size_t)o, " %03o", c);
            } else {
                o += snprintf(line + o, sizeof line - (size_t)o, " %02x", c);
            }
        }
        snprintf(line + o, sizeof line - (size_t)o, "\n");
        su_puts(line);
    }
    char end[32];
    snprintf(end, sizeof end, "%07lo\n", (unsigned long)len);
    su_puts(end);
    su_free(b);
    return 0;
}
SU_MAIN(run_od)

#elif defined(CMD_DD)
static uint32_t parse_sz(const char *s) {
    char *e = NULL;
    unsigned long v = strtoul(s, &e, 10);
    if (e && (*e == 'k' || *e == 'K')) v *= 1024ul;
    else if (e && (*e == 'm' || *e == 'M')) v *= 1048576ul;
    return (uint32_t)v;
}
static int run_dd(int argc, char **argv) {
    const char *inf = NULL, *outf = NULL;
    uint32_t bs = 512u, count = 0xFFFFFFFFu, skip = 0u;
    bool ucase = false, lcase = false;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "if=", 3) == 0) inf = argv[i] + 3;
        else if (strncmp(argv[i], "of=", 3) == 0) outf = argv[i] + 3;
        else if (strncmp(argv[i], "bs=", 3) == 0) bs = parse_sz(argv[i] + 3);
        else if (strncmp(argv[i], "count=", 6) == 0) count = parse_sz(argv[i] + 6);
        else if (strncmp(argv[i], "skip=", 5) == 0) skip = parse_sz(argv[i] + 5);
        else if (strcmp(argv[i], "conv=ucase") == 0) ucase = true;
        else if (strcmp(argv[i], "conv=lcase") == 0) lcase = true;
    }
    if (bs == 0u) bs = 512u;
    uint32_t len = 0;
    char *b = su_read_arg(inf ? inf : "-", &len);
    if (!b) { su_err("dd: cannot read input\n"); return 1; }
    uint32_t off = (uint64_t)skip * bs < len ? (skip * bs) : len;
    uint32_t max_take = (count == 0xFFFFFFFFu) ? (len - off)
        : (((uint64_t)count * bs < (len - off)) ? (count * bs) : (len - off));
    for (uint32_t k = 0; k < max_take; k++) {
        if (ucase) b[off + k] = (char)toupper((unsigned char)b[off + k]);
        else if (lcase) b[off + k] = (char)tolower((unsigned char)b[off + k]);
    }
    bool ok = true;
    if (outf) ok = su_write_file(outf, b + off, max_take);
    else su_out(b + off, max_take);
    char msg[96];
    snprintf(msg, sizeof msg, "%lu bytes copied\n", (unsigned long)max_take);
    su_err(msg);
    su_free(b);
    return ok ? 0 : 1;
}
SU_MAIN(run_dd)

#elif defined(CMD_SPLIT)
static int run_split(int argc, char **argv) {
    uint32_t lines_per = 1000u, bytes_per = 0u;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
            int v = atoi(argv[i + 1]);
            if (v <= 0) { su_err("split: invalid line count\n"); return 1; }
            lines_per = (uint32_t)v;
            i += 2;
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            int v = atoi(argv[i + 1]);
            if (v <= 0) { su_err("split: invalid byte count\n"); return 1; }
            bytes_per = (uint32_t)v;
            i += 2;
        } else break;
    }
    const char *inf = (i < argc) ? argv[i++] : "-";
    const char *pfx = (i < argc) ? argv[i++] : "x";
    uint32_t len = 0;
    char *b = su_read_arg(inf, &len);
    if (!b) return 1;
    uint32_t p = 0, idx = 0;
    while (p < len && idx < 676u) {
        uint32_t s = p;
        if (bytes_per > 0u) {
            p = (s + bytes_per < len) ? (s + bytes_per) : len;
        } else {
            uint32_t lc = 0;
            while (p < len && lc < lines_per) { if (b[p++] == '\n') lc++; }
        }
        char fn[320];
        snprintf(fn, sizeof fn, "%s%c%c", pfx, (char)('a' + (idx / 26u)), (char)('a' + (idx % 26u)));
        if (!su_write_file(fn, b + s, p - s)) { su_free(b); return 1; }
        idx++;
    }
    su_free(b);
    return 0;
}
SU_MAIN(run_split)

#elif defined(CMD_EXPR)
static int run_expr(int argc, char **argv) {
    if (argc < 2) { su_err("usage: expr ARG1 [OP ARG2]\n"); return 2; }
    if (argc == 2) {
        su_puts(argv[1]); su_puts("\n");
        return (argv[1][0] == '\0' || strcmp(argv[1], "0") == 0) ? 1 : 0;
    }
    if (strcmp(argv[1], "length") == 0 && argc == 3) {
        char b[32];
        snprintf(b, sizeof b, "%lu\n", (unsigned long)strlen(argv[2]));
        su_puts(b);
        return strlen(argv[2]) == 0 ? 1 : 0;
    }
    if (strcmp(argv[1], "substr") == 0 && argc == 5) {
        const char *s = argv[2];
        int pos = atoi(argv[3]) - 1, l = atoi(argv[4]);
        int sl = (int)strlen(s);
        if (pos < 0 || pos >= sl || l <= 0) { su_puts("\n"); return 1; }
        if (pos + l > sl) l = sl - pos;
        su_out(s + pos, (uint32_t)l); su_puts("\n");
        return 0;
    }
    if (argc != 4) { su_err("expr: syntax error\n"); return 2; }
    const char *a = argv[1], *op = argv[2], *b = argv[3];
    long long na = strtoll(a, NULL, 10), nb = strtoll(b, NULL, 10);
    long long res = 0;
    if (strcmp(op, "+") == 0) {
        if (__builtin_add_overflow(na, nb, &res)) { su_err("expr: arithmetic overflow\n"); return 2; }
    } else if (strcmp(op, "-") == 0) {
        if (__builtin_sub_overflow(na, nb, &res)) { su_err("expr: arithmetic overflow\n"); return 2; }
    } else if (strcmp(op, "*") == 0) {
        if (__builtin_mul_overflow(na, nb, &res)) { su_err("expr: arithmetic overflow\n"); return 2; }
    } else if (strcmp(op, "/") == 0) {
        if (nb == 0) { su_err("expr: division by zero\n"); return 2; }
        if (na == (-9223372036854775807LL - 1LL) && nb == -1) { su_err("expr: arithmetic overflow\n"); return 2; }
        res = na / nb;
    } else if (strcmp(op, "%") == 0) {
        if (nb == 0) { su_err("expr: division by zero\n"); return 2; }
        if (na == (-9223372036854775807LL - 1LL) && nb == -1) res = 0;
        else res = na % nb;
    } else if (strcmp(op, "=") == 0) res = (strcmp(a, b) == 0);
    else if (strcmp(op, "!=") == 0) res = (strcmp(a, b) != 0);
    else if (strcmp(op, "<") == 0) res = (na < nb);
    else if (strcmp(op, "<=") == 0) res = (na <= nb);
    else if (strcmp(op, ">") == 0) res = (na > nb);
    else if (strcmp(op, ">=") == 0) res = (na >= nb);
    else { su_err("expr: unknown operator\n"); return 2; }
    char out[48];
    snprintf(out, sizeof out, "%lld\n", res);
    su_puts(out);
    return (res == 0) ? 1 : 0;
}
SU_MAIN(run_expr)

#else
#error "Select one CMD_* macro for u_text2.c"
#endif
