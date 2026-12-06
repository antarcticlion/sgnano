// gfx の TIFF の読み込み（2026-11-13）。ベースラインの範囲を自前で:
//   圧縮: なし（1）・LZW（5）・Deflate（8 / 32946、miniz の tinfl）・PackBits（32773）
//   並び: ストリップとタイル、PlanarConfiguration = 1（画素ごとに色を並べる形）
//   色: RGB（8 / 16 ビット、α つきも）・グレー（1 / 2 / 4 / 8 / 16 ビット、WhiteIsZero も）・パレット（1 / 2 / 4 / 8 ビット）
//   Predictor 2（横の差分、8 ビット）
// 最初の IFD（1 枚目の絵）だけ。RGBA8888 にして返す（gfx_alloc で取る。呼び手が gfx_free）
#include "gfx/gfx_int.h"

#include <string.h>

#include "miniz_tinfl.h"

typedef struct {
    const uint8_t *d;
    uint32_t n;
    bool be;
} tif_t;
static uint32_t rd16(const tif_t *t, uint32_t o) {
    if (((o + 2u) > t->n))
        return 0;
    return ((t->be ? (uint32_t)((t->d[o] << 8) | t->d[(o + 1)])
                   : (uint32_t)(t->d[o] | (t->d[(o + 1)] << 8))));
}
static uint32_t rd32(const tif_t *t, uint32_t o) {
    if (((o + 4u) > t->n))
        return 0;
    return (
        (t->be
             ? (((((uint32_t)t->d[o] << 24) | ((uint32_t)t->d[(o + 1)] << 16)) |
                 ((uint32_t)t->d[(o + 2)] << 8)) |
                t->d[(o + 3)])
             : ((((uint32_t)t->d[o] | ((uint32_t)t->d[(o + 1)] << 8)) |
                 ((uint32_t)t->d[(o + 2)] << 16)) |
                ((uint32_t)t->d[(o + 3)] << 24))));
}
static unsigned type_size(unsigned type) {
    return (((type == 3)
                 ? 2u
                 : ((type == 4)
                        ? 4u
                        : (((((type == 1) || (type == 2)) || (type == 6)) ||
                            (type == 7))
                               ? 1u
                               : (((type == 5) || (type == 10)) ? 8u : 4u)))));
}
// タグの i 番目の値（SHORT / LONG / BYTE）
static uint32_t tag_val(const tif_t *t, uint32_t ent, uint32_t i) {
    const unsigned type = rd16(t, (ent + 2u));
    const uint32_t count = rd32(t, (ent + 4u)), sz = type_size(type);
    if ((i >= count))
        return 0;
    const uint32_t off =
        ((((count * sz) <= 4u) ? (ent + 8u) : rd32(t, (ent + 8u))));
    const uint32_t o = ((off + (i * sz)));
    if ((type == 3))
        return rd16(t, o);
    if (((type == 1) || (type == 7)))
        return (((o < t->n) ? t->d[o] : 0u));
    return rd32(t, o);
}

// ---- 展開 ----
static uint32_t unpackbits(const uint8_t *s, uint32_t n, uint8_t *o,
                           uint32_t cap) {
    uint32_t i = 0, k = 0;
    while (((i < n) && (k < cap))) {
        const int8_t c = (int8_t)s[(i++)];
        if ((c >= 0)) {
            uint32_t m = (((uint32_t)c + 1u));
            while ((((m--) && (i < n)) && (k < cap)))
                o[(k++)] = s[(i++)];
        } else if ((c != -128)) {
            const uint32_t m = (uint32_t)(1 - c);
            if ((i >= n))
                break;
            const uint8_t v = s[(i++)];
            for (uint32_t j = 0; ((j < m) && (k < cap)); (j++))
                o[(k++)] = v;
        }
    }
    return k;
}
// TIFF の LZW（最上位ビットから、早めの幅の切り替え）
static uint32_t unlzw(const uint8_t *s, uint32_t n, uint8_t *o, uint32_t cap) {
    uint16_t *prefix = gfx_alloc((4096u * 2u));
    uint8_t *suffix = gfx_alloc(4096u), *stack = gfx_alloc(4097u);
    uint16_t *lenv = gfx_alloc((4096u * 2u));
    uint32_t k = 0;
    if (((((!prefix) || (!suffix)) || (!stack)) || (!lenv)))
        goto done;
    for (unsigned i = 0; (i < 256u); (i++)) {
        prefix[i] = 0xFFFFu;
        suffix[i] = (uint8_t)i;
        lenv[i] = 1;
    }
    uint32_t bitpos = 0, next = 258, width = 9, old = 0xFFFFFFFFu;
    uint8_t first = 0;
    while ((k < cap)) {
        if (((((bitpos + width) + 7u) / 8u) > n))
            break;
        uint32_t code = 0;
        for (uint32_t b = 0; (b < width); (b++)) {
            const uint32_t bp = ((bitpos + b));
            code = (((code << 1) | ((s[(bp >> 3)] >> (7u - (bp & 7u))) & 1u)));
        }
        bitpos += width;
        if ((code == 257u))
            break; // EOI
        if ((code == 256u)) {
            next = 258;
            width = 9;
            old = 0xFFFFFFFFu;
            continue;
        } // Clear
        uint32_t c = code, sp = 0;
        if ((old == 0xFFFFFFFFu)) {
            if ((code > 255u))
                break;
            o[(k++)] = (uint8_t)code;
            first = (uint8_t)code;
            old = code;
            continue;
        }
        if ((code >= next)) {
            if ((code > next))
                break;
            stack[(sp++)] = first;
            c = old;
        } // KwKwK
        while (((c < 4096u) && (sp < 4096u))) {
            stack[(sp++)] = suffix[c];
            c = (((c < 256u) ? 0xFFFFu : prefix[c]));
        }
        first = stack[(sp - 1u)];
        while ((sp && (k < cap)))
            o[(k++)] = stack[(--sp)];
        if ((next < 4096u)) {
            prefix[next] = (uint16_t)old;
            suffix[next] = first;
            next++;
        }
        if ((((next + 1u) >= (1u << width)) && (width < 12u)))
            width++; // 早めの切り替え（TIFF の LZW）
        old = code;
    }
done:
    gfx_free(prefix);
    gfx_free(suffix);
    gfx_free(stack);
    gfx_free(lenv);
    return k;
}
static uint32_t inflate_z(const uint8_t *s, uint32_t n, uint8_t *o,
                          uint32_t cap) {
    const size_t r =
        tinfl_decompress_mem_to_mem(o, cap, s, n, TINFL_FLAG_PARSE_ZLIB_HEADER);
    return (((r == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED) ? 0u : (uint32_t)r));
}

uint8_t *gfx_tiff_decode(const uint8_t *data, uint32_t size, int32_t *ow,
                         int32_t *oh, const char **why);
uint8_t *gfx_tiff_decode(const uint8_t *data, uint32_t size, int32_t *ow,
                         int32_t *oh, const char **why) {
    tif_t t = {data, size, ((data[0] == 'M'))};
    const uint32_t ifd = rd32((&t), 4);
    const uint32_t nent = rd16((&t), ifd);
    if (((!ifd) || (((ifd + 2u) + (nent * 12u)) > size))) {
        *why = "TIFF: bad directory";
        return NULL;
    }
    uint32_t w = 0, h = 0, comp = 1, photo = 1, spp = 1, rps = 0xFFFFFFFFu,
             planar = 1, pred = 1, extra = 0;
    uint32_t bps = 1, tw = 0, th = 0;
    uint32_t e_off = 0, e_cnt = 0, e_map = 0, e_toff = 0, e_tcnt = 0;
    for (uint32_t i = 0; (i < nent); (i++)) {
        const uint32_t ent = (((ifd + 2u) + (i * 12u))), tag = rd16((&t), ent);
        switch (tag) {
        case 256:
            w = tag_val((&t), ent, 0);
            break;
        case 257:
            h = tag_val((&t), ent, 0);
            break;
        case 258:
            bps = tag_val((&t), ent, 0);
            break;
        case 259:
            comp = tag_val((&t), ent, 0);
            break;
        case 262:
            photo = tag_val((&t), ent, 0);
            break;
        case 273:
            e_off = ent;
            break;
        case 277:
            spp = tag_val((&t), ent, 0);
            break;
        case 278:
            rps = tag_val((&t), ent, 0);
            break;
        case 279:
            e_cnt = ent;
            break;
        case 284:
            planar = tag_val((&t), ent, 0);
            break;
        case 317:
            pred = tag_val((&t), ent, 0);
            break;
        case 320:
            e_map = ent;
            break;
        case 322:
            tw = tag_val((&t), ent, 0);
            break;
        case 323:
            th = tag_val((&t), ent, 0);
            break;
        case 324:
            e_toff = ent;
            break;
        case 325:
            e_tcnt = ent;
            break;
        case 338:
            extra = tag_val((&t), ent, 0);
            break;
        default:
            break;
        }
    }
    (void)extra;
    if (((((!w) || (!h)) || (w > 8192u)) || (h > 8192u))) {
        *why = "TIFF: bad size";
        return NULL;
    }
    // 壊れたファイルの守り（2026-12-05 の意地悪テスト）: RowsPerStrip が 0 だと
    // ストリップの高さが 0 になり、数を数える割り算が 0 で割っていた。0 は
    // 「全体で 1 本」と読む。サンプル数・タイルの大きさも、掛け算が
    // 溢れない範囲に絞る。
    if ((!rps)) {
        rps = 0xFFFFFFFFu;
    }
    if (((((!spp) || (spp > 8u)) || (tw > 8192u)) || (th > 8192u))) {
        *why = "TIFF: bad samples or tile size";
        return NULL;
    }
    if ((planar != 1u)) {
        *why = "TIFF: planar configuration 2 is not supported";
        return NULL;
    }
    if ((((((comp != 1u) && (comp != 5u)) && (comp != 8u)) &&
          (comp != 32946u)) &&
         (comp != 32773u))) {
        *why = "TIFF: unsupported compression";
        return NULL;
    }
    if ((!(((((bps == 1u) || (bps == 2u)) || (bps == 4u)) || (bps == 8u)) ||
           (bps == 16u)))) {
        *why = "TIFF: unsupported bits per sample";
        return NULL;
    }
    if ((photo > 3u)) {
        *why = "TIFF: unsupported colour (only grey, RGB and palette)";
        return NULL;
    }
    if (((photo == 2u) && ((spp < 3u) || (bps < 8u)))) {
        *why = "TIFF: RGB needs 8 or 16 bits and 3 samples";
        return NULL;
    }
    if (((photo == 3u) && ((!e_map) || (bps > 8u)))) {
        *why = "TIFF: palette without a colour map";
        return NULL;
    }
    const bool tiled = (((tw && th) && e_toff));
    if (((!tiled) && ((!e_off) || (!e_cnt)))) {
        *why = "TIFF: no strips";
        return NULL;
    }
    const uint32_t bw = ((tiled ? tw : w)),
                   bh = ((tiled ? th
                                : ((rps < h) ? rps
                                             : h))); // 1 つのかたまりの大きさ
    const uint32_t row_bytes = (((((bw * spp) * bps) + 7u) / 8u)),
                   blk_bytes = ((row_bytes * bh));
    const uint32_t nblk =
        ((tiled ? ((((w + tw) - 1u) / tw) * (((h + th) - 1u) / th))
                : (((h + bh) - 1u) / bh)));
    uint8_t *rgba = gfx_alloc(((w * h) * 4u)), *blk = gfx_alloc(blk_bytes);
    if (((!rgba) || (!blk))) {
        gfx_free(rgba);
        gfx_free(blk);
        *why = "TIFF: not enough memory";
        return NULL;
    }
    memset(rgba, 0, ((w * h) * 4u));
    const uint32_t across = ((tiled ? (((w + tw) - 1u) / tw) : 1u));
    const uint32_t maxv = (((1u << ((bps > 8u) ? 8u : bps)) - 1u));
    for (uint32_t b = 0; (b < nblk); (b++)) {
        const uint32_t off = tag_val((&t), (tiled ? e_toff : e_off), b);
        uint32_t cnt = tag_val((&t), (tiled ? e_tcnt : e_cnt), b);
        if ((off >= size))
            continue;
        if (((!cnt) || ((off + cnt) > size)))
            cnt = ((size - off));
        uint32_t got;
        memset(blk, 0, blk_bytes);
        if ((comp == 1u)) {
            got = (((cnt < blk_bytes) ? cnt : blk_bytes));
            memcpy(blk, (data + off), got);
        } else if ((comp == 32773u))
            got = unpackbits((data + off), cnt, blk, blk_bytes);
        else if ((comp == 5u))
            got = unlzw((data + off), cnt, blk, blk_bytes);
        else
            got = inflate_z((data + off), cnt, blk, blk_bytes);
        (void)got;
        if (((pred == 2u) && (bps == 8u))) // 横の差分を戻す
            for (uint32_t y = 0; (y < bh); (y++)) {
                uint8_t *r = ((blk + (y * row_bytes)));
                for (uint32_t x = spp; (x < (bw * spp)); (x++))
                    r[x] = (uint8_t)(r[x] + r[(x - spp)]);
            }
        const uint32_t bx0 = ((tiled ? ((b % across) * tw) : 0u)),
                       by0 = ((tiled ? ((b / across) * th) : (b * bh)));
        for (uint32_t y = 0; ((y < bh) && ((by0 + y) < h)); (y++)) {
            const uint8_t *r = ((blk + (y * row_bytes)));
            for (uint32_t x = 0; ((x < bw) && ((bx0 + x) < w)); (x++)) {
                uint8_t *o = ((rgba + (((((by0 + y) * w) + bx0) + x) * 4u)));
                uint32_t s[4] = {0, 0, 0, 255};
                for (uint32_t c = 0; ((c < spp) && (c < 4u)); (c++)) {
                    const uint32_t si = (((x * spp) + c));
                    uint32_t v;
                    if ((bps == 16u))
                        v = ((t.be ? r[(si * 2u)]
                                   : r[((si * 2u) + 1u)])); // 上位 8 ビット
                    else if ((bps == 8u))
                        v = r[si];
                    else {
                        const uint32_t bit = ((si * bps));
                        v = (((r[(bit >> 3)] >> ((8u - bps) - (bit & 7u))) &
                              maxv));
                    }
                    s[c] = v;
                }
                if ((photo == 2u)) {
                    o[0] = (uint8_t)s[0];
                    o[1] = (uint8_t)s[1];
                    o[2] = (uint8_t)s[2];
                    o[3] = (((spp >= 4u) ? (uint8_t)s[3] : 255u));
                } else if ((photo == 3u)) {
                    const uint32_t n = ((1u << bps)), i = s[0];
                    o[0] = (uint8_t)(tag_val((&t), e_map, i) >> 8);
                    o[1] = (uint8_t)(tag_val((&t), e_map, (n + i)) >> 8);
                    o[2] = (uint8_t)(tag_val((&t), e_map, ((2u * n) + i)) >> 8);
                    o[3] = 255u;
                } else {
                    uint32_t g =
                        (((bps >= 8u) ? s[0] : ((s[0] * 255u) / maxv)));
                    if ((photo == 0u))
                        g = ((255u - g));
                    o[0] = ((o[1] = ((o[2] = (uint8_t)g))));
                    o[3] = (((spp >= 2u) ? (uint8_t)s[1] : 255u));
                }
            }
        }
    }
    gfx_free(blk);
    *ow = (int32_t)w;
    *oh = (int32_t)h;
    return rgba;
}
