// uudecode: uuencode / begin-base64 のテキストを元のバイナリへ復号する
// 2026-12-14（sgnano SGX シェルコマンド）
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SGX_HOST_TEST
#include "sgx_api.h"
#endif

#ifdef SGX_HOST_TEST
#define UU_MAX_BUF (4u * 1024u * 1024u)
static void *uu_alloc(uint32_t n) { return malloc(n ? n : 1u); }
static void uu_free(void *p) { free(p); }
static void uu_out(const uint8_t *s, uint32_t n) {
    if (n) fwrite(s, 1, n, stdout);
}
static void uu_err(const char *s) { fputs(s, stderr); }
static bool uu_stop(void) { return false; }
static char *uu_read_file(const char *path, uint32_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || (uint64_t)sz > UU_MAX_BUF) { fclose(fp); return NULL; }
    rewind(fp);
    char *b = (char *)uu_alloc((uint32_t)sz + 1u);
    if (!b) { fclose(fp); return NULL; }
    size_t got = sz > 0 ? fread(b, 1, (size_t)sz, fp) : 0;
    fclose(fp);
    b[got] = '\0';
    *out_len = (uint32_t)got;
    return b;
}
static char *uu_read_stdin(uint32_t *out_len) {
    uint32_t cap = 16384u, n = 0;
    char *b = (char *)uu_alloc(cap + 1u);
    if (!b) return NULL;
    for (;;) {
        if (n >= UU_MAX_BUF) break;
        if (cap - n < 4096u && cap < UU_MAX_BUF) {
            uint32_t nc = cap * 2u;
            if (nc > UU_MAX_BUF) nc = UU_MAX_BUF;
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
static bool uu_write_file(const char *path, const uint8_t *data, uint32_t len) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = (len == 0u) || (fwrite(data, 1, len, fp) == len);
    fclose(fp);
    return ok;
}
#else
extern const sgx_api_t *sgx;
#define UU_MAX_BUF (4u * 1024u * 1024u)
static void *uu_alloc(uint32_t n) { return sgx->psram_alloc(n ? n : 1u, 4u); }
static void uu_free(void *p) { if (p) sgx->psram_free(p); }
static void uu_out(const uint8_t *s, uint32_t n) {
    if (n) sgx->term_write((const char *)s, n);
}
static void uu_err(const char *s) {
    if (sgx->term_write_err) sgx->term_write_err(s, (uint32_t)strlen(s));
    else sgx->term_write(s, (uint32_t)strlen(s));
}
static bool uu_stop(void) { return sgx->stop_requested(); }
static char *uu_read_file(const char *path, uint32_t *out_len) {
    if (!path || !path[0]) return NULL;
    sgx_stat_t st;
    if (sgx->stat(path, &st) != 0 || st.is_dir || st.size > UU_MAX_BUF) return NULL;
    char *b = (char *)uu_alloc(st.size + 1u);
    if (!b) return NULL;
    uint32_t got = 0;
    if (st.size > 0u && sgx->read_file(path, b, st.size, &got) != 0) {
        uu_free(b);
        return NULL;
    }
    b[got] = '\0';
    *out_len = got;
    return b;
}
static char *uu_read_stdin(uint32_t *out_len) {
    uint32_t cap = 16384u, n = 0;
    char *b = (char *)uu_alloc(cap + 1u);
    if (!b) return NULL;
    for (;;) {
        if (n >= UU_MAX_BUF || uu_stop()) break;
        if (cap - n < 4096u && cap < UU_MAX_BUF) {
            uint32_t nc = cap * 2u;
            if (nc > UU_MAX_BUF) nc = UU_MAX_BUF;
            char *nb = (char *)uu_alloc(nc + 1u);
            if (!nb) break;
            if (n) memcpy(nb, b, n);
            uu_free(b);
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
static bool uu_write_file(const char *path, const uint8_t *data, uint32_t len) {
    return sgx->write_file(path, data, len) == 0;
}
#endif

static int b64_val(uint8_t c) {
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
    if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static uint8_t uu_dec(char c) {
    return (uint8_t)(((unsigned char)c - 32u) & 0x3Fu);
}

static bool next_line(const char *buf, uint32_t len, uint32_t *pos,
                      const char **ls, uint32_t *llen) {
    if (*pos >= len) return false;
    uint32_t s = *pos;
    uint32_t p = s;
    while (p < len && buf[p] != '\n') p++;
    uint32_t e = p;
    if (e > s && buf[e - 1u] == '\r') e--;
    *pos = (p < len) ? (p + 1u) : len;
    *ls = buf + s;
    *llen = e - s;
    return true;
}

static int decode_buf(const char *buf, uint32_t len,
                      const char *override_out, bool to_stdout) {
    uint32_t pos = 0;
    const char *ls = NULL;
    uint32_t llen = 0;
    bool is_b64 = false;
    char hdr_name[260];
    hdr_name[0] = '\0';
    bool found_hdr = false;

    while (next_line(buf, len, &pos, &ls, &llen)) {
        if (llen > 13u && memcmp(ls, "begin-base64 ", 13u) == 0) {
            is_b64 = true;
            const char *p = ls + 13u;
            const char *end = ls + llen;
            while (p < end && *p == ' ') p++;
            while (p < end && *p != ' ') p++; // skip mode
            while (p < end && *p == ' ') p++;
            uint32_t nl = (uint32_t)(end - p);
            if (nl >= sizeof hdr_name) nl = (uint32_t)(sizeof hdr_name - 1u);
            memcpy(hdr_name, p, nl);
            hdr_name[nl] = '\0';
            found_hdr = true;
            break;
        }
        if (llen > 6u && memcmp(ls, "begin ", 6u) == 0) {
            is_b64 = false;
            const char *p = ls + 6u;
            const char *end = ls + llen;
            while (p < end && *p == ' ') p++;
            while (p < end && *p != ' ') p++; // skip mode
            while (p < end && *p == ' ') p++;
            uint32_t nl = (uint32_t)(end - p);
            if (nl >= sizeof hdr_name) nl = (uint32_t)(sizeof hdr_name - 1u);
            memcpy(hdr_name, p, nl);
            hdr_name[nl] = '\0';
            found_hdr = true;
            break;
        }
    }

    if (!found_hdr || !hdr_name[0]) {
        uu_err("uudecode: invalid or missing 'begin' line\n");
        return 1;
    }

    uint32_t cap = (len > 256u) ? len : 256u;
    uint8_t *out = (uint8_t *)uu_alloc(cap);
    if (!out) {
        uu_err("uudecode: out of memory\n");
        return 1;
    }
    uint32_t out_n = 0;
    bool ended = false;

    if (is_b64) {
        int q[4];
        int qn = 0;
        while (next_line(buf, len, &pos, &ls, &llen) && !uu_stop()) {
            if (llen == 4u && memcmp(ls, "====", 4u) == 0) {
                ended = true;
                break;
            }
            for (uint32_t k = 0; k < llen; k++) {
                uint8_t c = (uint8_t)ls[k];
                if (c == ' ' || c == '\t') continue;
                if (c == '=') {
                    q[qn++] = -2;
                } else {
                    int v = b64_val(c);
                    if (v < 0) continue;
                    q[qn++] = v;
                }
                if (qn == 4) {
                    if (out_n + 3u <= cap) {
                        uint8_t v0 = (q[0] >= 0) ? (uint8_t)q[0] : 0u;
                        uint8_t v1 = (q[1] >= 0) ? (uint8_t)q[1] : 0u;
                        uint8_t v2 = (q[2] >= 0) ? (uint8_t)q[2] : 0u;
                        uint8_t v3 = (q[3] >= 0) ? (uint8_t)q[3] : 0u;
                        out[out_n++] = (uint8_t)((v0 << 2) | (v1 >> 4));
                        if (q[2] != -2) out[out_n++] = (uint8_t)((v1 << 4) | (v2 >> 2));
                        if (q[3] != -2) out[out_n++] = (uint8_t)((v2 << 6) | v3);
                    }
                    qn = 0;
                }
            }
        }
    } else {
        while (next_line(buf, len, &pos, &ls, &llen) && !uu_stop()) {
            if (llen == 3u && memcmp(ls, "end", 3u) == 0) {
                ended = true;
                break;
            }
            if (llen == 0u) continue;
            uint32_t nbytes = uu_dec(ls[0]);
            if (nbytes == 0u) continue;
            uint32_t p = 1u;
            uint32_t rem = nbytes;
            while (rem > 0u) {
                char c0 = (p < llen) ? ls[p++] : ' ';
                char c1 = (p < llen) ? ls[p++] : ' ';
                char c2 = (p < llen) ? ls[p++] : ' ';
                char c3 = (p < llen) ? ls[p++] : ' ';
                uint8_t v0 = uu_dec(c0), v1 = uu_dec(c1);
                uint8_t v2 = uu_dec(c2), v3 = uu_dec(c3);
                if (out_n < cap) out[out_n++] = (uint8_t)((v0 << 2) | (v1 >> 4));
                if (rem > 1u && out_n < cap) out[out_n++] = (uint8_t)((v1 << 4) | (v2 >> 2));
                if (rem > 2u && out_n < cap) out[out_n++] = (uint8_t)((v2 << 6) | v3);
                rem = (rem > 3u) ? (rem - 3u) : 0u;
            }
        }
    }

    if (!ended) {
        uu_err("uudecode: missing end line\n");
        uu_free(out);
        return 1;
    }

    const char *dst = override_out ? override_out : hdr_name;
    int rc = 0;
    if (to_stdout || (override_out && strcmp(override_out, "-") == 0)) {
        uu_out(out, out_n);
    } else {
        if (!dst[0] || !uu_write_file(dst, out, out_n)) {
            uu_err("uudecode: cannot write ");
            uu_err(dst[0] ? dst : "(empty)");
            uu_err("\n");
            rc = 1;
        }
    }
    uu_free(out);
    return rc;
}

static int run_uudecode(int argc, char **argv) {
    const char *override_out = NULL;
    bool to_stdout = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { i++; break; }
        if (strcmp(argv[i], "-p") == 0) {
            to_stdout = true;
            i++;
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            override_out = argv[i + 1];
            i += 2;
        } else {
            uu_err("usage: uudecode [-p] [-o outfile] [file...]\n");
            return 1;
        }
    }

    if (i >= argc) {
        uint32_t len = 0;
        char *buf = uu_read_stdin(&len);
        if (!buf) { uu_err("uudecode: out of memory\n"); return 1; }
        int rc = decode_buf(buf, len, override_out, to_stdout);
        uu_free(buf);
        return rc;
    }

    int rc = 0;
    for (; i < argc; i++) {
        uint32_t len = 0;
        char *buf = (strcmp(argv[i], "-") == 0)
            ? uu_read_stdin(&len)
            : uu_read_file(argv[i], &len);
        if (!buf) {
            uu_err("uudecode: cannot open ");
            uu_err(argv[i]);
            uu_err("\n");
            rc = 1;
            continue;
        }
        if (decode_buf(buf, len, override_out, to_stdout) != 0) rc = 1;
        uu_free(buf);
    }
    return rc;
}

#ifdef SGX_HOST_TEST
int main(int argc, char **argv) { return run_uudecode(argc, argv); }
#else
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return run_uudecode(argc, argv);
}
#endif
