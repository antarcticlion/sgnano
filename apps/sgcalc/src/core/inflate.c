/* SGCALC — raw DEFLATE decompressor.
 * A compact implementation of RFC 1951 (stored, fixed and dynamic blocks).
 */
#include "inflate.h"

#include <string.h>

#define MAX_BITS 15
#define MAX_SYMS 320

typedef struct {
    const uint8_t *in;
    size_t len, pos;
    uint32_t bitbuf;
    unsigned bitcnt;
} BitIn;

static int bits(BitIn *s, int need) {
    while ((s->bitcnt < (unsigned)need)) {
        if ((s->pos >= s->len))
            return -1;
        s->bitbuf |= (((uint32_t)s->in[(s->pos++)] << s->bitcnt));
        s->bitcnt += 8u;
    }
    const uint32_t v = ((s->bitbuf & ((1u << need) - 1u)));
    s->bitbuf >>= need;
    s->bitcnt -= (unsigned)need;
    return (int)v;
}

typedef struct {
    uint16_t count[MAX_BITS + 1];
    uint16_t symbol[MAX_SYMS];
} Huff;

static int huff_build(Huff *h, const uint8_t *lens, int n) {
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; (i < n); (i++)) {
        if ((lens[i] > MAX_BITS))
            return -1;
        h->count[lens[i]]++;
    }
    if ((h->count[0] == n))
        return 0; /* empty tree */
    int left = 1;
    for (int len = 1; (len <= MAX_BITS); (len++)) {
        left <<= 1;
        left -= h->count[len];
        if ((left < 0))
            return -1; /* over-subscribed */
    }
    uint16_t offs[MAX_BITS + 1];
    offs[0] = ((offs[1] = 0));
    for (int len = 1; (len < MAX_BITS); (len++))
        offs[(len + 1)] = (uint16_t)(offs[len] + h->count[len]);
    for (int i = 0; (i < n); (i++)) {
        if (lens[i])
            h->symbol[(offs[lens[i]]++)] = (uint16_t)i;
    }
    return 1;
}

static int huff_decode(BitIn *s, const Huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; (len <= MAX_BITS); (len++)) {
        const int b = bits(s, 1);
        if ((b < 0))
            return -1;
        code |= b;
        const int count = h->count[len];
        if (((code - first) < count))
            return h->symbol[(index + (code - first))];
        index += count;
        first = (((first + count) << 1));
        code <<= 1;
    }
    return -1;
}

static const uint16_t LBASE[29] = {3,  4,  5,  6,   7,   8,   9,   10,  11, 13,
                                   15, 17, 19, 23,  27,  31,  35,  43,  51, 59,
                                   67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t LEXT[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t DBASE[30] = {
    1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
    33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
    1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t DEXT[30] = {0, 0, 0,  0,  1,  1,  2,  2,  3,  3,
                                 4, 4, 5,  5,  6,  6,  7,  7,  8,  8,
                                 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int inflate_codes(BitIn *s, uint8_t *dst, size_t dst_cap, size_t *outpos,
                         const Huff *lit, const Huff *dist) {
    size_t o = (*outpos);
    for (;;) {
        const int sym = huff_decode(s, lit);
        if ((sym < 0))
            return -1;
        if ((sym < 256)) {
            if ((o >= dst_cap))
                return -1;
            dst[(o++)] = (uint8_t)sym;
            continue;
        }
        if ((sym == 256))
            break;
        if ((sym > 285))
            return -1;
        const int li = ((sym - 257));
        const int extra = LEXT[li];
        int len = LBASE[li];
        if (extra) {
            const int e = bits(s, extra);
            if ((e < 0))
                return -1;
            len += e;
        }
        const int dsym = huff_decode(s, dist);
        if (((dsym < 0) || (dsym > 29)))
            return -1;
        int d = DBASE[dsym];
        if (DEXT[dsym]) {
            const int e = bits(s, DEXT[dsym]);
            if ((e < 0))
                return -1;
            d += e;
        }
        if (((d <= 0) || ((size_t)d > o)))
            return -1;
        if (((o + (size_t)len) > dst_cap))
            return -1;
        for (int i = 0; (i < len); (i++), (o++))
            dst[o] = dst[(o - (size_t)d)];
    }
    *outpos = o;
    return 0;
}

int inflate_raw(const uint8_t *src, size_t src_len, uint8_t *dst,
                size_t dst_cap, size_t *out_len) {
    if ((((!src) || (!dst)) || (!out_len)))
        return -1;
    BitIn s;
    memset((&s), 0, sizeof s);
    s.in = src;
    s.len = src_len;
    size_t o = 0;
    int final = 0;
    do {
        final = bits((&s), 1);
        if ((final < 0))
            return -1;
        const int type = bits((&s), 2);
        if ((type < 0))
            return -1;
        if ((type == 0)) {
            s.bitbuf = 0;
            s.bitcnt = 0;
            if (((s.pos + 4u) > s.len))
                return -1;
            const unsigned len =
                (((unsigned)s.in[s.pos] | ((unsigned)s.in[(s.pos + 1u)] << 8)));
            const unsigned nlen = (((unsigned)s.in[(s.pos + 2u)] |
                                    ((unsigned)s.in[(s.pos + 3u)] << 8)));
            s.pos += 4u;
            if (((len ^ 0xffffu) != nlen))
                return -1;
            if ((((s.pos + len) > s.len) || ((o + len) > dst_cap)))
                return -1;
            memcpy((dst + o), (s.in + s.pos), len);
            s.pos += len;
            o += len;
        } else if ((type == 1)) {
            uint8_t lens[288 + 32];
            for (int i = 0; (i < 144); (i++))
                lens[i] = 8;
            for (int i = 144; (i < 256); (i++))
                lens[i] = 9;
            for (int i = 256; (i < 280); (i++))
                lens[i] = 7;
            for (int i = 280; (i < 288); (i++))
                lens[i] = 8;
            for (int i = 0; (i < 32); (i++))
                lens[(288 + i)] = 5;
            Huff lit, dist;
            if ((huff_build((&lit), lens, 288) != 1))
                return -1;
            if ((huff_build((&dist), (lens + 288), 32) != 1))
                return -1;
            if (inflate_codes((&s), dst, dst_cap, (&o), (&lit), (&dist)))
                return -1;
        } else if ((type == 2)) {
            const int hlit = bits((&s), 5);
            const int hdist = bits((&s), 5);
            const int hclen = bits((&s), 4);
            if ((((hlit < 0) || (hdist < 0)) || (hclen < 0)))
                return -1;
            const int nlit = ((hlit + 257));
            const int ndist = ((hdist + 1));
            const int nclen = ((hclen + 4));
            if (((nlit > 288) || (ndist > 32)))
                return -1;
            static const uint8_t order[19] = {16, 17, 18, 0,  8, 7,  9,
                                              6,  10, 5,  11, 4, 12, 3,
                                              13, 2,  14, 1,  15};
            uint8_t cl[19];
            memset(cl, 0, sizeof cl);
            for (int i = 0; (i < nclen); (i++)) {
                const int v = bits((&s), 3);
                if ((v < 0))
                    return -1;
                cl[order[i]] = (uint8_t)v;
            }
            Huff clh;
            if ((huff_build((&clh), cl, 19) != 1))
                return -1;
            uint8_t lens[288 + 32];
            memset(lens, 0, sizeof lens);
            int idx = 0;
            const int total = ((nlit + ndist));
            while ((idx < total)) {
                const int sym = huff_decode((&s), (&clh));
                if ((sym < 0))
                    return -1;
                if ((sym <= 15)) {
                    lens[(idx++)] = (uint8_t)sym;
                } else if ((sym == 16)) {
                    if ((idx == 0))
                        return -1;
                    const int r = bits((&s), 2);
                    if ((r < 0))
                        return -1;
                    const int rep = ((3 + r));
                    const uint8_t prev = lens[(idx - 1)];
                    for (int i = 0; ((i < rep) && (idx < total)); (i++))
                        lens[(idx++)] = prev;
                } else if ((sym == 17)) {
                    const int r = bits((&s), 3);
                    if ((r < 0))
                        return -1;
                    const int rep = ((3 + r));
                    for (int i = 0; ((i < rep) && (idx < total)); (i++))
                        lens[(idx++)] = 0;
                } else if ((sym == 18)) {
                    const int r = bits((&s), 7);
                    if ((r < 0))
                        return -1;
                    const int rep = ((11 + r));
                    for (int i = 0; ((i < rep) && (idx < total)); (i++))
                        lens[(idx++)] = 0;
                } else {
                    return -1;
                }
            }
            Huff lit, dist;
            const int lr = huff_build((&lit), lens, nlit);
            const int dr = huff_build((&dist), (lens + nlit), ndist);
            if (((lr < 0) || (dr < 0)))
                return -1;
            if ((lr == 0))
                return -1;
            if ((dr == 0)) {
                /* No distance codes.  Literal-only streams are legal. */
                for (;;) {
                    const int sym = huff_decode((&s), (&lit));
                    if ((sym < 0))
                        return -1;
                    if ((sym == 256))
                        break;
                    if ((sym > 255))
                        return -1;
                    if ((o >= dst_cap))
                        return -1;
                    dst[(o++)] = (uint8_t)sym;
                }
            } else if (inflate_codes((&s), dst, dst_cap, (&o), (&lit),
                                     (&dist))) {
                return -1;
            }
        } else {
            return -1;
        }
    } while ((!final));
    *out_len = o;
    return 0;
}
