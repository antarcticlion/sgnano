// iconv.sgx — 文字コード変換コマンド（POSIX iconv、FreeBSD iconv 由来）
// 2026-12-18（sgnano SGX シェルコマンド）
// ライセンス: sdk/sgx/ICONV_LICENSES.txt
// 対応: UTF-8 / ASCII / Shift_JIS / ISO-2022-JP / EUC-JP / UTF-16LE / UTF-16BE
#include <errno.h>
#include <iconv.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SGX_HOST_TEST
#include "sgx_api.h"
extern const sgx_api_t *sgx;
#endif

#ifdef SGX_HOST_TEST
static void *ic_alloc(uint32_t n) { return malloc((size_t)(n ? n : 1u)); }
static void ic_free(void *p) { free(p); }
static void ic_out(const char *s, uint32_t n) {
    if (n)
        (void)fwrite(s, 1, n, stdout);
}
static void ic_err(const char *s) {
    if (s)
        (void)fputs(s, stderr);
}
static bool ic_stop(void) { return false; }
#define ICONV_MAX_FILE (16u * 1024u * 1024u)
#else
#define ICONV_MAX_FILE (4u * 1024u * 1024u)
static void *ic_alloc(uint32_t n) { return sgx->psram_alloc((n ? n : 1u), 4u); }
static void ic_free(void *p) {
    if (p)
        sgx->psram_free(p);
}
static void ic_out(const char *s, uint32_t n) {
    if (n)
        sgx->term_write(s, n);
}
static void ic_err(const char *s) {
    if (((!s) || (!s[0])))
        return;
    if (sgx->term_write_err)
        sgx->term_write_err(s, (uint32_t)strlen(s));
    else
        sgx->term_write(s, (uint32_t)strlen(s));
}
static bool ic_stop(void) { return sgx->stop_requested(); }
#endif

static void ic_out_s(const char *s) {
    if (s)
        ic_out(s, (uint32_t)strlen(s));
}
static void ic_err_s(const char *s) {
    if (s)
        ic_err(s);
}

typedef struct {
#ifdef SGX_HOST_TEST
    FILE *fp;
    bool owned;
#else
    bool stdin_mode;
    bool own_mem;
    const uint8_t *mem;
    uint32_t len;
    uint32_t pos;
#endif
} ic_in_t;

static bool ic_open(ic_in_t *in, const char *path) {
    memset(in, 0, sizeof(*in));
#ifdef SGX_HOST_TEST
    if (((!path) || (strcmp(path, "-") == 0))) {
        in->fp = stdin;
        in->owned = false;
        return true;
    }
    in->fp = fopen(path, "rb");
    if ((!in->fp))
        return false;
    in->owned = true;
    return true;
#else
    if (((!path) || (strcmp(path, "-") == 0))) {
        in->stdin_mode = true;
        return true;
    }
    if ((!path[0]))
        return false;
    sgx_stat_t st;
    if ((((sgx->stat(path, (&st)) != 0) || st.is_dir) ||
        (st.size > ICONV_MAX_FILE)))
        return false;
    uint8_t *b = (uint8_t *)ic_alloc((st.size ? st.size : 1u));
    if ((!b))
        return false;
    uint32_t got = 0;
    if ((st.size > 0u)) {
        if ((sgx->read_file(path, b, st.size, (&got)) != 0)) {
            ic_free(b);
            return false;
        }
    }
    in->mem = b;
    in->len = got;
    in->pos = 0;
    in->own_mem = true;
    return true;
#endif
}

static void ic_close(ic_in_t *in) {
#ifdef SGX_HOST_TEST
    if ((in->owned && in->fp))
        (void)fclose(in->fp);
    in->fp = NULL;
#else
    if ((in->own_mem && in->mem))
        ic_free((void *)in->mem);
    in->mem = NULL;
    in->own_mem = false;
#endif
}

static int ic_read(ic_in_t *in, char *buf, uint32_t cap) {
#ifdef SGX_HOST_TEST
    if (((cap == 0u) || (!in->fp)))
        return 0;
    size_t n = fread(buf, 1, cap, in->fp);
    if (((n == 0u) && ferror(in->fp)))
        return -1;
    return (int)n;
#else
    if (in->stdin_mode) {
        if ((ic_stop() || (!sgx->stdin_read)))
            return 0;
        int r = sgx->stdin_read(buf, cap);
        return (((r > 0) ? r : 0));
    }
    if ((in->pos >= in->len))
        return 0;
    uint32_t rem = ((in->len - in->pos));
    uint32_t n = (((rem < cap) ? rem : cap));
    memcpy(buf, (in->mem + in->pos), n);
    in->pos += n;
    return (int)n;
#endif
}

static int ic_flush(iconv_t cd, char *outbuf, uint32_t out_cap, bool silent) {
    for (;;) {
        char *op = outbuf;
        size_t oleft = (size_t)out_cap;
        size_t ret = iconv(cd, NULL, NULL, (&op), (&oleft));
        if ((op > outbuf))
            ic_out(outbuf, (uint32_t)(op - outbuf));
        if ((ret != (size_t)-1))
            return 0;
        if (((errno == E2BIG) && (op > outbuf)))
            continue;
        if ((!silent))
            ic_err_s("iconv: failed to flush the shift state\n");
        return 1;
    }
}

static int ic_convert_file(iconv_t cd, ic_in_t *in, bool discard,
                           bool silent) {
    const uint32_t in_cap = 4096u;
    const uint32_t out_cap = 16384u;
    char *inbuf = (char *)ic_alloc(in_cap);
    char *outbuf = (char *)ic_alloc(out_cap);
    if (((!inbuf) || (!outbuf))) {
        ic_free(inbuf);
        ic_free(outbuf);
        ic_err_s("iconv: out of memory\n");
        return 1;
    }
    int rc = 0;
    uint32_t used = 0;
    for (;;) {
        if (ic_stop()) {
            rc = 1;
            break;
        }
        int got = ic_read(in, (inbuf + used), (in_cap - used));
        if ((got < 0)) {
            ic_err_s("iconv: read error\n");
            rc = 1;
            break;
        }
        bool eof = ((got == 0));
        if ((!eof))
            used += (uint32_t)got;
        if ((used == 0u)) {
            if (eof)
                break;
            continue;
        }
        char *ip = inbuf;
        size_t left = (size_t)used;
        bool hard_err = false;
        bool need_more = false;
        while ((left > 0u)) {
            char *op = outbuf;
            size_t oleft = (size_t)out_cap;
            size_t ret = iconv(cd, (&ip), (&left), (&op), (&oleft));
            if ((op > outbuf))
                ic_out(outbuf, (uint32_t)(op - outbuf));
            if ((ret != (size_t)-1)) {
                if ((left == 0u))
                    break;
                continue;
            }
            int e = errno;
            if ((e == E2BIG)) {
                if ((op == outbuf)) {
                    ic_err_s("iconv: output buffer too small\n");
                    hard_err = true;
                    break;
                }
                continue;
            }
            if ((e == EILSEQ)) {
                if ((discard && (left > 0u))) {
                    ip++;
                    left--;
                    continue;
                }
                if ((!silent))
                    ic_err_s("iconv: invalid or unconvertible input "
                             "sequence\n");
                hard_err = true;
                break;
            }
            if ((e == EINVAL)) {
                need_more = true;
                break;
            }
            if ((!silent))
                ic_err_s("iconv: conversion error\n");
            hard_err = true;
            break;
        }
        if (hard_err) {
            rc = 1;
            break;
        }
        if (need_more) {
            if ((left > (size_t)in_cap)) {
                if ((!silent))
                    ic_err_s("iconv: incomplete sequence is too long\n");
                rc = 1;
                break;
            }
            if ((left > 0u))
                memmove(inbuf, ip, left);
            used = (uint32_t)left;
            if (eof) {
                if ((!silent))
                    ic_err_s("iconv: incomplete sequence at end of input\n");
                rc = 1;
                break;
            }
            if ((used >= in_cap)) {
                if ((!silent))
                    ic_err_s("iconv: incomplete sequence is too long\n");
                rc = 1;
                break;
            }
            continue;
        }
        used = 0;
        if (eof)
            break;
    }
    if (((rc == 0) && (ic_flush(cd, outbuf, out_cap, silent) != 0)))
        rc = 1;
    ic_free(inbuf);
    ic_free(outbuf);
    return rc;
}

static void ic_usage(void) {
    ic_err_s("usage: iconv [-cs] [-f fromcode] [-t tocode] [file ...]\n"
             "       iconv -l\n"
             "convert text between UTF-8, ASCII, Shift_JIS, ISO-2022-JP,\n"
             "EUC-JP, UTF-16LE and UTF-16BE (default: UTF-8 to UTF-8).\n");
}

static bool ic_streq(const char *a, const char *b) {
    return ((strcmp(a, b) == 0));
}

static bool ic_startswith(const char *s, const char *pref, const char **rest) {
    size_t n = strlen(pref);
    if ((strncmp(s, pref, n) != 0))
        return false;
    if (rest)
        *rest = ((s + n));
    return true;
}

static int run_iconv(int argc, char **argv) {
    const char *from = "UTF-8";
    const char *to = "UTF-8";
    bool from_set = false;
    bool to_set = false;
    bool discard = false;
    bool silent = false;
    bool list = false;
    int i = 1;
    while ((((i < argc) && (argv[i][0] == '-')) && (argv[i][1] != '\0'))) {
        const char *a = argv[i];
        if (ic_streq(a, "--")) {
            i++;
            break;
        }
        if (((a[0] == '-') && (a[1] == '-'))) {
            const char *rest = NULL;
            if (ic_streq(a, "--list")) {
                list = true;
                i++;
                continue;
            }
            if (ic_streq(a, "--silent")) {
                silent = true;
                i++;
                continue;
            }
            if (ic_streq(a, "--from-code")) {
                if (((i + 1) >= argc)) {
                    ic_usage();
                    return 1;
                }
                from = argv[(++i)];
                from_set = true;
                i++;
                continue;
            }
            if (ic_startswith(a, "--from-code=", (&rest))) {
                from = rest;
                from_set = true;
                i++;
                continue;
            }
            if (ic_streq(a, "--to-code")) {
                if (((i + 1) >= argc)) {
                    ic_usage();
                    return 1;
                }
                to = argv[(++i)];
                to_set = true;
                i++;
                continue;
            }
            if (ic_startswith(a, "--to-code=", (&rest))) {
                to = rest;
                to_set = true;
                i++;
                continue;
            }
            if ((ic_streq(a, "--help") || ic_streq(a, "-h"))) {
                ic_out_s("usage: iconv [-cs] [-f fromcode] [-t tocode] "
                         "[file ...]\n       iconv -l\n");
                return 0;
            }
            ic_usage();
            return 1;
        }
        for (size_t k = 1; a[k]; (k++)) {
            char c = a[k];
            if ((c == 'c')) {
                discard = true;
            } else if ((c == 's')) {
                silent = true;
            } else if ((c == 'l')) {
                list = true;
            } else if (((c == 'f') || (c == 't'))) {
                const char *v = NULL;
                if ((a[(k + 1)] != '\0')) {
                    v = (((a + k) + 1));
                } else if (((i + 1) < argc)) {
                    i++;
                    v = argv[i];
                } else {
                    ic_usage();
                    return 1;
                }
                if ((c == 'f')) {
                    from = v;
                    from_set = true;
                } else {
                    to = v;
                    to_set = true;
                }
                break;
            } else if ((c == 'h')) {
                ic_out_s("usage: iconv [-cs] [-f fromcode] [-t tocode] "
                         "[file ...]\n       iconv -l\n");
                return 0;
            } else {
                ic_usage();
                return 1;
            }
        }
        i++;
    }
    if (list) {
        if ((((((i < argc) || from_set) || to_set) || discard) || silent)) {
            ic_usage();
            return 1;
        }
        ic_out_s("UTF-8 ASCII Shift_JIS ISO-2022-JP EUC-JP UTF-16LE "
                 "UTF-16BE\n");
        return 0;
    }
    iconv_t cd = iconv_open(to, from);
    if ((cd == (iconv_t)-1)) {
        ic_err_s("iconv: unsupported encoding\n");
        return 1;
    }
    int rc = 0;
    if ((i >= argc)) {
        ic_in_t in;
        if ((!ic_open((&in), NULL))) {
            ic_err_s("iconv: cannot open standard input\n");
            (void)iconv_close(cd);
            return 1;
        }
        if ((ic_convert_file(cd, (&in), discard, silent) != 0))
            rc = 1;
        ic_close((&in));
        (void)iconv(cd, NULL, NULL, NULL, NULL);
    } else {
        for (; (i < argc); (i++)) {
            ic_in_t in;
            if ((!ic_open((&in), argv[i]))) {
                ic_err_s("iconv: cannot open ");
                ic_err_s(argv[i]);
                ic_err_s("\n");
                rc = 1;
                continue;
            }
            if ((ic_convert_file(cd, (&in), discard, silent) != 0))
                rc = 1;
            ic_close((&in));
            (void)iconv(cd, NULL, NULL, NULL, NULL);
        }
    }
    if ((iconv_close(cd) != 0))
        rc = 1;
    return rc;
}

#ifdef SGX_HOST_TEST
int main(int argc, char **argv) { return run_iconv(argc, argv); }
#else
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return run_iconv(argc, argv);
}
#endif
