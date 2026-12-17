// uuencode: バイナリをテキストへ符号化する（標準 uuencode / -m Base64）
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
static void uu_out(const char *s, uint32_t n) {
    if (n) fwrite(s, 1, n, stdout);
}
static void uu_err(const char *s) { fputs(s, stderr); }
static bool uu_stop(void) { return false; }
static uint8_t *uu_read_file(const char *path, uint32_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || (uint64_t)sz > UU_MAX_BUF) { fclose(fp); return NULL; }
    rewind(fp);
    uint8_t *b = (uint8_t *)uu_alloc((uint32_t)sz + 1u);
    if (!b) { fclose(fp); return NULL; }
    size_t got = sz > 0 ? fread(b, 1, (size_t)sz, fp) : 0;
    fclose(fp);
    *out_len = (uint32_t)got;
    return b;
}
static uint8_t *uu_read_stdin(uint32_t *out_len) {
    uint32_t cap = 16384u, n = 0;
    uint8_t *b = (uint8_t *)uu_alloc(cap);
    if (!b) return NULL;
    for (;;) {
        if (n >= UU_MAX_BUF) break;
        if (cap - n < 4096u && cap < UU_MAX_BUF) {
            uint32_t nc = cap * 2u;
            if (nc > UU_MAX_BUF) nc = UU_MAX_BUF;
            uint8_t *nb = (uint8_t *)realloc(b, nc);
            if (!nb) break;
            b = nb;
            cap = nc;
        }
        size_t got = fread(b + n, 1, cap - n, stdin);
        if (got == 0) break;
        n += (uint32_t)got;
    }
    *out_len = n;
    return b;
}
#else
extern const sgx_api_t *sgx;
#define UU_MAX_BUF (4u * 1024u * 1024u)
static void *uu_alloc(uint32_t n) { return sgx->psram_alloc(n ? n : 1u, 4u); }
static void uu_free(void *p) { if (p) sgx->psram_free(p); }
static void uu_out(const char *s, uint32_t n) { if (n) sgx->term_write(s, n); }
static void uu_err(const char *s) {
    if (sgx->term_write_err) sgx->term_write_err(s, (uint32_t)strlen(s));
    else sgx->term_write(s, (uint32_t)strlen(s));
}
static bool uu_stop(void) { return sgx->stop_requested(); }
static uint8_t *uu_read_file(const char *path, uint32_t *out_len) {
    if (!path || !path[0]) return NULL;
    sgx_stat_t st;
    if (sgx->stat(path, &st) != 0 || st.is_dir || st.size > UU_MAX_BUF) return NULL;
    uint8_t *b = (uint8_t *)uu_alloc(st.size + 1u);
    if (!b) return NULL;
    uint32_t got = 0;
    if (st.size > 0u && sgx->read_file(path, b, st.size, &got) != 0) {
        uu_free(b);
        return NULL;
    }
    *out_len = got;
    return b;
}
static uint8_t *uu_read_stdin(uint32_t *out_len) {
    uint32_t cap = 16384u, n = 0;
    uint8_t *b = (uint8_t *)uu_alloc(cap);
    if (!b) return NULL;
    for (;;) {
        if (n >= UU_MAX_BUF || uu_stop()) break;
        if (cap - n < 4096u && cap < UU_MAX_BUF) {
            uint32_t nc = cap * 2u;
            if (nc > UU_MAX_BUF) nc = UU_MAX_BUF;
            uint8_t *nb = (uint8_t *)uu_alloc(nc);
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
    *out_len = n;
    return b;
}
#endif

static char uu_enc(uint8_t v) {
    v &= 0x3Fu;
    return v ? (char)(v + 32u) : '`';
}

static void encode_uu(const uint8_t *data, uint32_t len, const char *name) {
    char hdr[320];
    int hn = snprintf(hdr, sizeof hdr, "begin 644 %s\n", name);
    if (hn > 0) uu_out(hdr, (uint32_t)hn);

    char line[80];
    uint32_t pos = 0;
    while (pos < len && !uu_stop()) {
        uint32_t chunk = len - pos;
        if (chunk > 45u) chunk = 45u;
        uint32_t o = 0;
        line[o++] = uu_enc((uint8_t)chunk);
        for (uint32_t i = 0; i < chunk; i += 3u) {
            uint8_t b0 = data[pos + i];
            uint8_t b1 = (i + 1u < chunk) ? data[pos + i + 1u] : 0u;
            uint8_t b2 = (i + 2u < chunk) ? data[pos + i + 2u] : 0u;
            line[o++] = uu_enc(b0 >> 2);
            line[o++] = uu_enc(((b0 & 0x03u) << 4) | (b1 >> 4));
            line[o++] = uu_enc(((b1 & 0x0Fu) << 2) | (b2 >> 6));
            line[o++] = uu_enc(b2 & 0x3Fu);
        }
        line[o++] = '\n';
        uu_out(line, o);
        pos += chunk;
    }
    uu_out("`\nend\n", 6u);
}

static void encode_b64(const uint8_t *data, uint32_t len, const char *name) {
    static const char T[64] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char hdr[320];
    int hn = snprintf(hdr, sizeof hdr, "begin-base64 644 %s\n", name);
    if (hn > 0) uu_out(hdr, (uint32_t)hn);

    char line[80];
    uint32_t pos = 0;
    while (pos < len && !uu_stop()) {
        uint32_t chunk = len - pos;
        if (chunk > 57u) chunk = 57u; // 57 * 4 / 3 = 76 chars
        uint32_t o = 0;
        for (uint32_t i = 0; i < chunk; i += 3u) {
            uint32_t rem = chunk - i;
            uint8_t b0 = data[pos + i];
            uint8_t b1 = (rem > 1u) ? data[pos + i + 1u] : 0u;
            uint8_t b2 = (rem > 2u) ? data[pos + i + 2u] : 0u;
            line[o++] = T[b0 >> 2];
            line[o++] = T[((b0 & 0x03u) << 4) | (b1 >> 4)];
            line[o++] = (rem > 1u) ? T[((b1 & 0x0Fu) << 2) | (b2 >> 6)] : '=';
            line[o++] = (rem > 2u) ? T[b2 & 0x3Fu] : '=';
        }
        line[o++] = '\n';
        uu_out(line, o);
        pos += chunk;
    }
    uu_out("====\n", 5u);
}

static int run_uuencode(int argc, char **argv) {
    bool base64 = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) { i++; break; }
        if (strcmp(argv[i], "-m") == 0) { base64 = true; i++; }
        else {
            uu_err("usage: uuencode [-m] [file] name\n");
            return 1;
        }
    }
    int rem = argc - i;
    if (rem < 1 || rem > 2) {
        uu_err("usage: uuencode [-m] [file] name\n");
        return 1;
    }
    const char *in_file = (rem == 2) ? argv[i] : NULL;
    const char *out_name = (rem == 2) ? argv[i + 1] : argv[i];

    uint32_t len = 0;
    uint8_t *data = NULL;
    if (in_file && strcmp(in_file, "-") != 0) {
        data = uu_read_file(in_file, &len);
        if (!data) {
            uu_err("uuencode: cannot open ");
            uu_err(in_file);
            uu_err("\n");
            return 1;
        }
    } else {
        data = uu_read_stdin(&len);
        if (!data) {
            uu_err("uuencode: out of memory\n");
            return 1;
        }
    }

    if (base64) encode_b64(data, len, out_name);
    else encode_uu(data, len, out_name);

    uu_free(data);
    return 0;
}

#ifdef SGX_HOST_TEST
int main(int argc, char **argv) { return run_uuencode(argc, argv); }
#else
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return run_uuencode(argc, argv);
}
#endif
