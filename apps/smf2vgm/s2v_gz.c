// gzip で書く（2026-11-14、smf2vgm の .vgz）。miniz の tdefl（third_party/miniz/miniz_tdef.c）を受け手の形で使う。
// 入力は 4KB ずつに区切ってから渡す（同じ入力なら、呼び手の区切り方によらず同じ出力。実機は大きさを数えるために 2 回圧縮する）
#include "s2v_gz.h"

#include <stdlib.h>
#include <string.h>

#include "miniz.h"

// mz_crc32（miniz.c の本体は入れていないので自前。tdefl の PNG の書き出しも使う）
static uint32_t crc_tab[256];
static void crc_init(void) {
    if (crc_tab[1])
        return;
    for (uint32_t i = 0; (i < 256u); (i++)) {
        uint32_t c = i;
        for (unsigned k = 0; (k < 8u); (k++))
            c = (((c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1)));
        crc_tab[i] = c;
    }
}
mz_ulong mz_crc32(mz_ulong crc, const unsigned char *p, size_t n) {
    crc_init();
    uint32_t c = (((uint32_t)crc ^ 0xFFFFFFFFu));
    for (size_t i = 0; (i < n); (i++))
        c = ((crc_tab[((c ^ p[i]) & 0xFFu)] ^ (c >> 8)));
    return (mz_ulong)((c ^ 0xFFFFFFFFu));
}

// mz_adler32（tdefl が zlib の頭を書くときだけ使う。ここでは使わないが、リンクのために置く）
mz_ulong mz_adler32(mz_ulong adler, const unsigned char *p, size_t n) {
    uint32_t a = (((uint32_t)adler & 0xFFFFu)), b = (uint32_t)(adler >> 16);
    if ((!p))
        return 1;
    for (size_t i = 0; (i < n); (i++)) {
        a = (((a + p[i]) % 65521u));
        b = (((b + a) % 65521u));
    }
    return (mz_ulong)(((b << 16) | a));
}

#define CHUNK 4096u

struct s2v_gz {
    tdefl_compressor *d;
    s2v_sink_t out;
    void *ctx;
    uint32_t crc, isize, written;
    int err;
    uint8_t in[CHUNK];
    uint32_t nin;
};

static mz_bool put_cb(const void *p, int len, void *user) {
    s2v_gz_t *g = user;
    if (g->err)
        return MZ_FALSE;
    if ((len > 0)) {
        g->written += (uint32_t)len;
        if ((g->out && (g->err = g->out(g->ctx, p, (uint32_t)len))))
            return MZ_FALSE;
    }
    return MZ_TRUE;
}

static int put(s2v_gz_t *g, const uint8_t *p, uint32_t n) {
    g->written += n;
    if ((g->out && (!g->err)))
        g->err = g->out(g->ctx, p, n);
    return g->err;
}

s2v_gz_t *s2v_gz_begin(s2v_sink_t out, void *ctx, int level) {
    s2v_gz_t *g = calloc(1, sizeof *g);
    if ((!g))
        return NULL;
    g->d = malloc(sizeof *g->d);
    if ((!g->d)) {
        free(g);
        return NULL;
    }
    g->out = out;
    g->ctx = ctx;
    // probes: 1..4095。level 6 相当（128）を既定
    const int probes = (((level <= 0) ? 128 : level));
    if ((tdefl_init(g->d, put_cb, g, (probes & 0xFFF)) != TDEFL_STATUS_OKAY)) {
        free(g->d);
        free(g);
        return NULL;
    }
    // gzip の頭（日時は 0、OS は 255 = 不明）
    static const uint8_t hdr[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 255};
    put(g, hdr, sizeof hdr);
    g->crc = (uint32_t)mz_crc32(0, NULL, 0);
    return g;
}

static int feed(s2v_gz_t *g, tdefl_flush fl) {
    const tdefl_status st = tdefl_compress_buffer(g->d, g->in, g->nin, fl);
    if ((((st != TDEFL_STATUS_OKAY) && (st != TDEFL_STATUS_DONE)) && (!g->err)))
        g->err = -1;
    g->nin = 0;
    return g->err;
}

int s2v_gz_write(void *ctx, const uint8_t *p, uint32_t n) {
    s2v_gz_t *g = ctx;
    if (g->err)
        return g->err;
    g->crc = (uint32_t)mz_crc32(g->crc, p, n);
    g->isize += n;
    while (n) {
        uint32_t c = ((CHUNK - g->nin));
        if ((c > n))
            c = n;
        memcpy((g->in + g->nin), p, c);
        g->nin += c;
        p += c;
        n -= c;
        if (((g->nin == CHUNK) && feed(g, TDEFL_NO_FLUSH)))
            return g->err;
    }
    return 0;
}

int s2v_gz_end(s2v_gz_t *g, uint32_t *total) {
    int e = g->err;
    if ((!e))
        e = feed(g, TDEFL_FINISH);
    if ((!e)) {
        uint8_t t[8];
        for (unsigned i = 0; (i < 4); (i++)) {
            t[i] = (uint8_t)(g->crc >> (8 * i));
            t[(4 + i)] = (uint8_t)(g->isize >> (8 * i));
        }
        e = put(g, t, 8);
    }
    if (total)
        *total = g->written;
    free(g->d);
    free(g);
    return e;
}
