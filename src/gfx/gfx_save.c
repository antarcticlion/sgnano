// gfx の書き出し（2026-12-05）: 面（FB・ビットマップ・画像）を PNG・JPEG・GIF・TIFF・WebP・BMP に。
// PNG と JPEG は stb_image_write（third_party/stb、パブリックドメイン / MIT）、WebP は libwebp（gfx_webp.c）、
// GIF（LZW・メディアンカットの 256 色・透明色）・TIFF（無圧縮の RGB / RGBA）・BMP（24 / 32 ビット）は自前。
// 置き場はどれも gfx の口（PSRAM）。
#include "gfx/gfx_int.h"

#include <string.h>

uint8_t *gfx_webp_encode(const uint8_t *rgba, int32_t w, int32_t h, int quality, uint32_t *len,
                         const char **why); // gfx_webp.c

// ---- stb_image_write（PNG・JPEG だけ） ----
static void *stbiw_realloc_sized(void *p, size_t old, size_t nsz) {
    void *n = gfx_alloc((uint32_t)nsz);
    if (n && p)
        memcpy(n, p, (old < nsz) ? old : nsz);
    gfx_free(p);
    return n;
}
#define STBI_WRITE_NO_STDIO
#define STBIW_ASSERT(x) ((void)0)
#define STBIW_MALLOC(sz) gfx_alloc((uint32_t)(sz))
#define STBIW_FREE(p) gfx_free(p)
#define STBIW_REALLOC_SIZED(p, oldsz, newsz) stbiw_realloc_sized(p, oldsz, newsz)
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wdouble-promotion"
#pragma GCC diagnostic ignored "-Wcast-qual"
#endif
#include "stb/stb_image_write.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

// ---- 伸びる置き場 ----
typedef struct {
    uint8_t *p;
    uint32_t n, cap;
    bool bad;
} buf_t;
static void put(buf_t *b, const void *d, uint32_t n) {
    if (b->bad)
        return;
    if (b->n + n > b->cap) {
        uint32_t nc = b->cap ? b->cap * 2u : 65536u;
        while (nc < b->n + n)
            nc *= 2u;
        uint8_t *q = gfx_alloc(nc);
        if (!q) {
            b->bad = true;
            return;
        }
        if (b->p)
            memcpy(q, b->p, b->n);
        gfx_free(b->p);
        b->p = q;
        b->cap = nc;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void put8(buf_t *b, unsigned v) {
    const uint8_t c = (uint8_t)v;
    put(b, &c, 1);
}
static void put16le(buf_t *b, unsigned v) {
    put8(b, v & 0xFFu);
    put8(b, (v >> 8) & 0xFFu);
}
static void put32le(buf_t *b, uint32_t v) {
    put16le(b, v & 0xFFFFu);
    put16le(b, v >> 16);
}
static void stbiw_cb(void *ctx, void *data, int size) {
    put((buf_t *)ctx, data, (uint32_t)size);
}

// ---- 面 -> RGBA ----
uint8_t *gfx_surface_to_rgba(const gfx_surface_t *s, const uint8_t *alpha, int32_t x, int32_t y,
                             int32_t w, int32_t h) {
    if (!s || !s->base || w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > s->w || y + h > s->h)
        return NULL;
    uint8_t *o = gfx_alloc((uint32_t)w * (uint32_t)h * 4u);
    if (!o)
        return NULL;
    uint8_t *q = o;
    for (int32_t j = 0; j < h; j++)
        for (int32_t i = 0; i < w; i++) {
            const uint32_t c = gfx_to_rgb888(s, gfx_raw_get(s, x + i, y + j));
            *q++ = (uint8_t)(c >> 16);
            *q++ = (uint8_t)(c >> 8);
            *q++ = (uint8_t)c;
            *q++ = alpha ? alpha[(size_t)(y + j) * (size_t)s->w + (size_t)(x + i)] : 255u;
        }
    return o;
}

static bool has_alpha(const uint8_t *rgba, int32_t w, int32_t h) {
    for (int32_t i = 0; i < w * h; i++)
        if (rgba[i * 4 + 3] != 255u)
            return true;
    return false;
}

// ---- GIF ----
// メディアンカット: 15 ビットの色の度数から最大 maxc 色を選ぶ
typedef struct {
    uint8_t lo[3], hi[3];
    uint32_t count;
} box_t;
static void box_shrink(box_t *b, const uint32_t *hist) {
    uint8_t lo[3] = {31, 31, 31}, hi[3] = {0, 0, 0};
    uint32_t cnt = 0;
    for (unsigned r = b->lo[0]; r <= b->hi[0]; r++)
        for (unsigned g = b->lo[1]; g <= b->hi[1]; g++)
            for (unsigned bl = b->lo[2]; bl <= b->hi[2]; bl++) {
                const uint32_t c = hist[(r << 10) | (g << 5) | bl];
                if (!c)
                    continue;
                cnt += c;
                const unsigned v[3] = {r, g, bl};
                for (int k = 0; k < 3; k++) {
                    if (v[k] < lo[k])
                        lo[k] = (uint8_t)v[k];
                    if (v[k] > hi[k])
                        hi[k] = (uint8_t)v[k];
                }
            }
    b->count = cnt;
    if (cnt)
        memcpy(b->lo, lo, 3), memcpy(b->hi, hi, 3);
}
static int median_cut(const uint32_t *hist, unsigned maxc, uint32_t *pal) {
    box_t *bx = gfx_alloc(maxc * sizeof *bx);
    if (!bx)
        return 0;
    unsigned nb = 1;
    bx[0] = (box_t){{0, 0, 0}, {31, 31, 31}, 0};
    box_shrink(&bx[0], hist);
    if (!bx[0].count) {
        gfx_free(bx);
        return 0;
    }
    while (nb < maxc) {
        // いちばん長い辺 x 度数の大きい箱を切る
        int best = -1;
        uint32_t bestv = 0;
        int axis = 0;
        for (unsigned i = 0; i < nb; i++) {
            for (int k = 0; k < 3; k++) {
                const uint32_t len = (uint32_t)(bx[i].hi[k] - bx[i].lo[k]);
                const uint32_t v = len * (bx[i].count > 0xFFFFu ? 0xFFFFu : bx[i].count);
                if (len && v > bestv)
                    bestv = v, best = (int)i, axis = k;
            }
        }
        if (best < 0)
            break;
        box_t *b = &bx[best];
        // 度数の中央で切る
        uint32_t half = b->count / 2u, acc = 0;
        unsigned cut = b->lo[axis];
        for (unsigned v = b->lo[axis]; v < b->hi[axis]; v++) {
            for (unsigned p = b->lo[(axis + 1) % 3]; p <= b->hi[(axis + 1) % 3]; p++)
                for (unsigned q = b->lo[(axis + 2) % 3]; q <= b->hi[(axis + 2) % 3]; q++) {
                    unsigned c[3];
                    c[axis] = v, c[(axis + 1) % 3] = p, c[(axis + 2) % 3] = q;
                    acc += hist[(c[0] << 10) | (c[1] << 5) | c[2]];
                }
            cut = v;
            if (acc >= half)
                break;
        }
        box_t nbx = *b;
        b->hi[axis] = (uint8_t)cut;
        nbx.lo[axis] = (uint8_t)(cut + 1u);
        box_shrink(b, hist);
        box_shrink(&nbx, hist);
        if (!nbx.count)
            continue;
        if (!b->count) {
            *b = nbx;
            continue;
        }
        bx[nb++] = nbx;
    }
    // 箱の平均の色
    for (unsigned i = 0; i < nb; i++) {
        uint64_t sr = 0, sg = 0, sb = 0, n = 0;
        for (unsigned r = bx[i].lo[0]; r <= bx[i].hi[0]; r++)
            for (unsigned g = bx[i].lo[1]; g <= bx[i].hi[1]; g++)
                for (unsigned bl = bx[i].lo[2]; bl <= bx[i].hi[2]; bl++) {
                    const uint32_t c = hist[(r << 10) | (g << 5) | bl];
                    sr += (uint64_t)c * r, sg += (uint64_t)c * g, sb += (uint64_t)c * bl, n += c;
                }
        if (!n)
            n = 1;
        const unsigned r8 = (unsigned)((sr * 255u + n * 15u) / (n * 31u));
        const unsigned g8 = (unsigned)((sg * 255u + n * 15u) / (n * 31u));
        const unsigned b8 = (unsigned)((sb * 255u + n * 15u) / (n * 31u));
        pal[i] = (r8 << 16) | (g8 << 8) | b8;
    }
    gfx_free(bx);
    return (int)nb;
}

static unsigned nearest(const uint32_t *pal, unsigned n, unsigned r, unsigned g, unsigned b) {
    unsigned best = 0;
    uint32_t bd = 0xFFFFFFFFu;
    for (unsigned i = 0; i < n; i++) {
        const int dr = (int)((pal[i] >> 16) & 255u) - (int)r;
        const int dg = (int)((pal[i] >> 8) & 255u) - (int)g;
        const int db = (int)(pal[i] & 255u) - (int)b;
        const uint32_t d = (uint32_t)(dr * dr * 3 + dg * dg * 4 + db * db * 2);
        if (d < bd)
            bd = d, best = i;
    }
    return best;
}

// LZW（GIF の可変長の符号）
typedef struct {
    buf_t *b;
    uint8_t blk[256];
    unsigned nblk;
    uint32_t acc;
    unsigned nbits;
} gw_t;
static void gw_byte(gw_t *g, uint8_t c) {
    g->blk[1 + g->nblk++] = c;
    if (g->nblk == 255u) {
        g->blk[0] = 255;
        put(g->b, g->blk, 256);
        g->nblk = 0;
    }
}
static void gw_code(gw_t *g, unsigned code, unsigned bits) {
    g->acc |= (uint32_t)code << g->nbits;
    g->nbits += bits;
    while (g->nbits >= 8u) {
        gw_byte(g, (uint8_t)g->acc);
        g->acc >>= 8;
        g->nbits -= 8u;
    }
}
static bool lzw_encode(buf_t *b, const uint8_t *idx, uint32_t n, unsigned min_bits) {
    // 表: (前の符号 << 8 | 字) のハッシュ -> 符号
    enum { HSIZE = 8192 };
    int32_t *hkey = gfx_alloc(HSIZE * sizeof(int32_t));
    uint16_t *hval = gfx_alloc(HSIZE * sizeof(uint16_t));
    if (!hkey || !hval) {
        gfx_free(hkey);
        gfx_free(hval);
        return false;
    }
    put8(b, min_bits);
    gw_t g = {b, {0}, 0, 0, 0};
    const unsigned clear = 1u << min_bits, eoi = clear + 1u;
    unsigned bits = min_bits + 1u;
    memset(hkey, 0xFF, HSIZE * sizeof(int32_t));
    gw_code(&g, clear, bits);
    if (n) {
        unsigned next = eoi + 1u;
        unsigned cur = idx[0];
        for (uint32_t i = 1; i < n; i++) {
            const unsigned c = idx[i];
            const int32_t key = (int32_t)((cur << 8) | c);
            unsigned h = ((unsigned)key * 2654435761u) >> 19 & (HSIZE - 1u);
            bool found = false;
            while (hkey[h] != -1) {
                if (hkey[h] == key) {
                    found = true;
                    break;
                }
                h = (h + 1u) & (HSIZE - 1u);
            }
            if (found) {
                cur = hval[h];
                continue;
            }
            gw_code(&g, cur, bits);
            if (next < 4096u) {
                hkey[h] = key;
                hval[h] = (uint16_t)next;
                if (next == (1u << bits) && bits < 12u)
                    bits++;
                next++;
            } else { // 表がいっぱい: 消して始め直す
                gw_code(&g, clear, bits);
                memset(hkey, 0xFF, HSIZE * sizeof(int32_t));
                next = eoi + 1u;
                bits = min_bits + 1u;
            }
            cur = c;
        }
        gw_code(&g, cur, bits);
    }
    gw_code(&g, eoi, bits);
    if (g.nbits)
        gw_byte(&g, (uint8_t)g.acc);
    if (g.nblk) {
        g.blk[0] = (uint8_t)g.nblk;
        put(b, g.blk, g.nblk + 1u);
    }
    put8(b, 0); // ブロックの終わり
    gfx_free(hkey);
    gfx_free(hval);
    return !b->bad;
}

static bool encode_gif(buf_t *b, const gfx_surface_t *s, const uint8_t *rgba, int32_t sx,
                       int32_t sy, int32_t w, int32_t h) {
    const uint32_t n = (uint32_t)w * (uint32_t)h;
    uint8_t *idx = gfx_alloc(n);
    uint32_t pal[256];
    unsigned npal = 0;
    int trans = -1;
    if (!idx)
        return false;
    const bool alpha = has_alpha(rgba, w, h);
    if (!alpha && s->fmt != GFX_FMT_RGB555 && s->palette) {
        // CLUT の面はその番号とパレットのまま
        npal = s->palette_n ? s->palette_n : 256u;
        if (npal > 256u)
            npal = 256u;
        for (unsigned i = 0; i < npal; i++)
            pal[i] = gfx_to_rgb888(s, i);
        for (int32_t j = 0; j < h; j++)
            for (int32_t i = 0; i < w; i++)
                idx[(size_t)j * (size_t)w + (size_t)i] = (uint8_t)gfx_raw_get(s, sx + i, sy + j);
    } else {
        uint32_t *hist = gfx_alloc(32768u * 4u);
        uint16_t *map = gfx_alloc(32768u * 2u);
        if (!hist || !map) {
            gfx_free(hist);
            gfx_free(map);
            gfx_free(idx);
            return false;
        }
        memset(hist, 0, 32768u * 4u);
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *p = rgba + i * 4u;
            if (alpha && p[3] < 128u)
                continue;
            hist[((unsigned)(p[0] >> 3) << 10) | ((unsigned)(p[1] >> 3) << 5) | (p[2] >> 3)]++;
        }
        npal = (unsigned)median_cut(hist, alpha ? 255u : 256u, pal);
        if (!npal)
            pal[0] = 0, npal = 1;
        if (alpha)
            trans = (int)npal, pal[npal++] = 0;
        memset(map, 0xFF, 32768u * 2u);
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *p = rgba + i * 4u;
            if (alpha && p[3] < 128u) {
                idx[i] = (uint8_t)trans;
                continue;
            }
            const unsigned k =
                ((unsigned)(p[0] >> 3) << 10) | ((unsigned)(p[1] >> 3) << 5) | (p[2] >> 3);
            if (map[k] == 0xFFFFu)
                map[k] = (uint16_t)nearest(pal, alpha ? npal - 1u : npal, p[0], p[1], p[2]);
            idx[i] = (uint8_t)map[k];
        }
        gfx_free(hist);
        gfx_free(map);
    }
    unsigned bits = 1;
    while ((1u << bits) < npal)
        bits++;
    put(b, "GIF89a", 6);
    put16le(b, (unsigned)w);
    put16le(b, (unsigned)h);
    put8(b, 0x80u | ((bits - 1u) << 4) | (bits - 1u)); // 全体の色表あり
    put8(b, 0);
    put8(b, 0);
    for (unsigned i = 0; i < (1u << bits); i++) {
        const uint32_t c = (i < npal) ? pal[i] : 0;
        put8(b, c >> 16);
        put8(b, c >> 8);
        put8(b, c);
    }
    if (trans >= 0) { // 透明色
        const uint8_t gce[8] = {0x21, 0xF9, 4, 1, 0, 0, (uint8_t)trans, 0};
        put(b, gce, 8);
    }
    put8(b, 0x2C);
    put16le(b, 0);
    put16le(b, 0);
    put16le(b, (unsigned)w);
    put16le(b, (unsigned)h);
    put8(b, 0);
    const bool ok = lzw_encode(b, idx, n, bits < 2u ? 2u : bits);
    put8(b, 0x3B);
    gfx_free(idx);
    return ok && !b->bad;
}

// ---- TIFF（無圧縮、1 本の帯） ----
static void tiff_ent(buf_t *b, unsigned tag, unsigned type, uint32_t count, uint32_t val) {
    put16le(b, tag);
    put16le(b, type);
    put32le(b, count);
    if (type == 3u && count == 1u) {
        put16le(b, val);
        put16le(b, 0);
    } else
        put32le(b, val);
}
static bool encode_tiff(buf_t *b, const uint8_t *rgba, int32_t w, int32_t h) {
    const bool alpha = has_alpha(rgba, w, h);
    const unsigned spp = alpha ? 4u : 3u;
    const uint32_t data = (uint32_t)w * (uint32_t)h * spp;
    const unsigned nent = alpha ? 12u : 11u;
    const uint32_t ifd = 8u, bps_off = ifd + 2u + nent * 12u + 4u, data_off = bps_off + 8u;
    put(b, "II", 2);
    put16le(b, 42);
    put32le(b, ifd);
    put16le(b, nent);
    tiff_ent(b, 256, 4, 1, (uint32_t)w);       // ImageWidth
    tiff_ent(b, 257, 4, 1, (uint32_t)h);       // ImageLength
    tiff_ent(b, 258, 3, spp, bps_off);         // BitsPerSample（8, 8, 8[, 8]）
    tiff_ent(b, 259, 3, 1, 1);                 // Compression = なし
    tiff_ent(b, 262, 3, 1, 2);                 // RGB
    tiff_ent(b, 273, 4, 1, data_off);          // StripOffsets
    tiff_ent(b, 277, 3, 1, spp);               // SamplesPerPixel
    tiff_ent(b, 278, 4, 1, (uint32_t)h);       // RowsPerStrip
    tiff_ent(b, 279, 4, 1, data);              // StripByteCounts
    tiff_ent(b, 284, 3, 1, 1);                 // PlanarConfiguration = 混ぜる
    tiff_ent(b, 296, 3, 1, 1);                 // ResolutionUnit = なし
    if (alpha)
        tiff_ent(b, 338, 3, 1, 2);             // ExtraSamples = 掛けていない α
    put32le(b, 0);                             // 次の IFD なし
    for (unsigned i = 0; i < 4u; i++)
        put16le(b, 8);
    if (alpha)
        put(b, rgba, data);
    else
        for (int32_t i = 0; i < w * h; i++)
            put(b, rgba + i * 4, 3);
    return !b->bad;
}

// ---- BMP（下から上、24 ビット・α があれば 32 ビット） ----
static bool encode_bmp(buf_t *b, const uint8_t *rgba, int32_t w, int32_t h) {
    const bool alpha = has_alpha(rgba, w, h);
    const uint32_t bpp = alpha ? 4u : 3u;
    const uint32_t row = ((uint32_t)w * bpp + 3u) & ~3u;
    const uint32_t hdr = alpha ? 14u + 108u : 14u + 40u;
    put(b, "BM", 2);
    put32le(b, hdr + row * (uint32_t)h);
    put32le(b, 0);
    put32le(b, hdr);
    put32le(b, alpha ? 108u : 40u);
    put32le(b, (uint32_t)w);
    put32le(b, (uint32_t)h);
    put16le(b, 1);
    put16le(b, bpp * 8u);
    put32le(b, alpha ? 3u : 0u); // BI_BITFIELDS か BI_RGB
    put32le(b, row * (uint32_t)h);
    put32le(b, 2835);
    put32le(b, 2835);
    put32le(b, 0);
    put32le(b, 0);
    if (alpha) { // BITMAPV4HEADER の残り: 色の並びと sRGB
        put32le(b, 0x00FF0000u);
        put32le(b, 0x0000FF00u);
        put32le(b, 0x000000FFu);
        put32le(b, 0xFF000000u);
        put32le(b, 0x73524742u); // 'sRGB'
        for (int i = 0; i < 12; i++)
            put32le(b, 0);
    }
    const uint8_t pad[3] = {0, 0, 0};
    for (int32_t y = h - 1; y >= 0; y--) {
        for (int32_t x = 0; x < w; x++) {
            const uint8_t *p = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4u;
            const uint8_t px[4] = {p[2], p[1], p[0], p[3]};
            put(b, px, bpp);
        }
        put(b, pad, row - (uint32_t)w * bpp);
    }
    return !b->bad;
}

int gfx_save_kind_of(const char *path) {
    if (!path)
        return -1;
    const char *dot = strrchr(path, '.');
    if (!dot)
        return -1;
    char e[6];
    unsigned i = 0;
    for (const char *p = dot + 1; *p && i < 5u; p++)
        e[i++] = (char)((*p >= 'A' && *p <= 'Z') ? *p + 32 : *p);
    e[i] = 0;
    if (!strcmp(e, "png"))
        return GFX_SAVE_PNG;
    if (!strcmp(e, "jpg") || !strcmp(e, "jpeg") || !strcmp(e, "jpe"))
        return GFX_SAVE_JPEG;
    if (!strcmp(e, "gif"))
        return GFX_SAVE_GIF;
    if (!strcmp(e, "tif") || !strcmp(e, "tiff"))
        return GFX_SAVE_TIFF;
    if (!strcmp(e, "webp"))
        return GFX_SAVE_WEBP;
    if (!strcmp(e, "bmp"))
        return GFX_SAVE_BMP;
    return -1;
}

uint8_t *gfx_surface_encode(const gfx_surface_t *s, const uint8_t *alpha, int32_t x, int32_t y,
                            int32_t w, int32_t h, unsigned kind, int quality, uint32_t *len,
                            const char **why) {
    if (why)
        *why = NULL;
    if (!s || !len) {
        if (why)
            *why = "nothing to save";
        return NULL;
    }
    if (w <= 0 || h <= 0)
        x = 0, y = 0, w = s->w, h = s->h;
    if (x < 0 || y < 0 || x + w > s->w || y + h > s->h || w > 8192 || h > 8192) {
        if (why)
            *why = "the area is outside the image";
        return NULL;
    }
    if (kind > GFX_SAVE_BMP) {
        if (why)
            *why = "unknown image format";
        return NULL;
    }
    uint8_t *rgba = gfx_surface_to_rgba(s, alpha, x, y, w, h);
    if (!rgba) {
        if (why)
            *why = "not enough memory for the image";
        return NULL;
    }
    if (quality <= 0)
        quality = 90;
    buf_t b = {0};
    bool ok = false;
    switch (kind) {
    case GFX_SAVE_PNG: {
        const int comp = has_alpha(rgba, w, h) ? 4 : 3;
        if (comp == 3) // RGB に詰める（同じ置き場の中で前へ）
            for (int32_t i = 0; i < w * h; i++)
                memmove(rgba + i * 3, rgba + i * 4, 3);
        ok = stbi_write_png_to_func(stbiw_cb, &b, w, h, comp, rgba, w * comp) && !b.bad;
        break;
    }
    case GFX_SAVE_JPEG:
        ok = stbi_write_jpg_to_func(stbiw_cb, &b, w, h, 4, rgba, quality > 100 ? 100 : quality) &&
             !b.bad;
        break;
    case GFX_SAVE_GIF:
        ok = encode_gif(&b, s, rgba, x, y, w, h);
        break;
    case GFX_SAVE_TIFF:
        ok = encode_tiff(&b, rgba, w, h);
        break;
    case GFX_SAVE_BMP:
        ok = encode_bmp(&b, rgba, w, h);
        break;
    default: { // WebP
        uint32_t n = 0;
        uint8_t *o = gfx_webp_encode(rgba, w, h, quality, &n, why);
        gfx_free(rgba);
        if (!o)
            return NULL;
        *len = n;
        return o;
    }
    }
    gfx_free(rgba);
    if (!ok) {
        gfx_free(b.p);
        if (why && !*why)
            *why = b.bad ? "not enough memory to encode the image" : "cannot encode the image";
        return NULL;
    }
    *len = b.n;
    return b.p;
}
