// xz の辞書を縮める（2026-11-17）。PC の xz の既定（-6）は辞書 8MB で、PSRAM の作業場（3MB ほど）に入らない。
// ブロックの伸張後の大きさが分かれば、辞書はそれより大きくなくてよい（それより遠くを指す一致は無い）。
// 好きな位置から読める（ファイル）なら、末尾の目次（index）から各ブロックの位置と伸張後の大きさを読み、
// 読みながら各ブロックの頭の LZMA2 の性質のバイトを小さい辞書のものに書き換え、頭の CRC32 を付け直す。中身は変えない。
#include <string.h>
#include "arc_int.h"

#define XZ_PLAN_MAX 256u
typedef struct {
    uint64_t off;
    uint32_t hsize;
    uint32_t prop_at;
    uint8_t prop;
} xz_blk_t; // prop_at = 頭の中の位置
struct arc_xz_plan {
    const arc_env_t *env;
    arc_ra_t ra;
    unsigned n;
    xz_blk_t b[XZ_PLAN_MAX];
    uint64_t pos;
    uint8_t hdr[1024];
};

static int rd(arc_ra_t ra, uint64_t off, void *d, size_t n) {
    return (((((off + n) > ra.size) || ra.pread(ra.u, off, d, n)) ? -1 : 0));
}
static int varint(const uint8_t *p, size_t n, size_t *i, uint64_t *v) {
    *v = 0;
    for (unsigned k = 0; (k < 9); (k++)) {
        if (((*i) >= n))
            return -1;
        const uint8_t c = p[((*i)++)];
        *v |= (((uint64_t)(c & 0x7Fu) << (7 * k)));
        if ((!(c & 0x80u)))
            return 0;
    }
    return -1;
}
static uint8_t prop_for(uint64_t size, uint8_t orig) {
    uint8_t p = 0;
    while (((p < orig) &&
            (((uint64_t)(2u | (p & 1u)) << ((p / 2u) + 11u)) < size)))
        p++;
    return p;
}
// 1 つのストリームの目次を読み、ブロックを plan に足す（後ろから読むので、足したあと並べ直す）。*start にストリームの頭の位置
static int one_stream(struct arc_xz_plan *pl, uint64_t end, uint64_t *start) {
    uint8_t f[12];
    if (((((end < 24) || rd(pl->ra, (end - 12), f, 12)) || (f[10] != 'Y')) ||
         (f[11] != 'Z')))
        return ARC_EDATA;
    const uint64_t isz = ((((uint64_t)(((f[4] | (f[5] << 8)) | (f[6] << 16)) |
                                       ((uint32_t)f[7] << 24)) +
                            1u) *
                           4u));
    if (((isz > (end - 24)) || (isz > (1u << 20))))
        return ARC_EDATA;
    const uint64_t ioff = (((end - 12) - isz));
    uint8_t *ix = (uint8_t *)arc_alloc(pl->env, (size_t)isz);
    if ((!ix))
        return ARC_ENOMEM;
    int e = ((rd(pl->ra, ioff, ix, (size_t)isz) ? ARC_EIO : ARC_OK));
    uint64_t nrec = 0, total = 0;
    size_t i = 1;
    if (((!e) && ((ix[0] != 0) || varint(ix, (size_t)isz, (&i), (&nrec)))))
        e = ARC_EDATA;
    const size_t rec0 = i;
    for (uint64_t r = 0; ((!e) && (r < nrec));
         (r++)) { // 1 回目: ブロックの合計の大きさ（頭の位置を出すため）
        uint64_t un, uc;
        if ((varint(ix, (size_t)isz, (&i), (&un)) ||
             varint(ix, (size_t)isz, (&i), (&uc)))) {
            e = ARC_EDATA;
            break;
        }
        total += (((un + 3u) & (~3ull)));
    }
    if (((!e) && ((total + 12u) > ioff)))
        e = ARC_EDATA;
    if ((!e)) {
        *start = (((ioff - total) - 12u));
        uint64_t pos = (((*start) + 12u));
        i = rec0;
        for (uint64_t r = 0; ((!e) && (r < nrec)); (r++)) {
            uint64_t un, uc;
            varint(ix, (size_t)isz, (&i), (&un));
            varint(ix, (size_t)isz, (&i), (&uc));
            uint8_t h[1024];
            if ((rd(pl->ra, pos, h, 1) || (h[0] == 0))) {
                e = ARC_EDATA;
                break;
            }
            const uint32_t hs = ((((uint32_t)h[0] + 1u) * 4u));
            if (rd(pl->ra, pos, h, hs)) {
                e = ARC_EIO;
                break;
            }
            size_t q = 2;
            uint64_t v;
            const unsigned nf = (((h[1] & 3u) + 1u));
            if ((h[1] & 0x40u))
                varint(h, (hs - 4u), (&q), (&v));
            if ((h[1] & 0x80u))
                varint(h, (hs - 4u), (&q), (&v));
            for (unsigned k = 0; (k < nf); (k++)) {
                uint64_t id, ps;
                if (((varint(h, (hs - 4u), (&q), (&id)) ||
                      varint(h, (hs - 4u), (&q), (&ps))) ||
                     ((q + ps) > (hs - 4u)))) {
                    e = ARC_EDATA;
                    break;
                }
                if (((((id == 0x21) && (ps == 1)) && (k == (nf - 1u))) &&
                     (pl->n < XZ_PLAN_MAX))) {
                    const uint8_t np = prop_for(uc, h[q]);
                    if ((np < h[q])) {
                        xz_blk_t *b = (&pl->b[(pl->n++)]);
                        b->off = pos;
                        b->hsize = hs;
                        b->prop_at = (uint32_t)q;
                        b->prop = np;
                    }
                }
                q += ps;
            }
            pos += (((un + 3u) & (~3ull)));
        }
    }
    arc_free(pl->env, ix);
    return e;
}
struct arc_xz_plan *arc_xz_plan_new(const arc_env_t *env, arc_ra_t ra) {
    struct arc_xz_plan *pl = (struct arc_xz_plan *)arc_alloc(env, sizeof *pl);
    if ((!pl))
        return NULL;
    memset(pl, 0, sizeof *pl);
    pl->env = env;
    pl->ra = ra;
    uint64_t end = ra.size;
    for (unsigned s = 0; ((s < 64) && (end > 0)); (s++)) {
        uint8_t z[4];
        while (((((((end >= 4) && (!rd(ra, (end - 4), z, 4))) && (!z[0])) &&
                  (!z[1])) &&
                 (!z[2])) &&
                (!z[3])))
            end -= 4; // ストリームの間の詰め物
        uint64_t start;
        if (one_stream(pl, end, (&start))) {
            pl->n = 0;
            break;
        } // 読めなければ書き換えない（ふつうに伸張する）
        end = start;
    }
    for (unsigned a = 1; (a < pl->n); (a++)) { // 位置の順に
        xz_blk_t t = pl->b[a];
        unsigned k = a;
        while ((k && (pl->b[(k - 1)].off > t.off))) {
            pl->b[k] = pl->b[(k - 1)];
            k--;
        }
        pl->b[k] = t;
    }
    return pl;
}
void arc_xz_plan_free(struct arc_xz_plan *pl) {
    if (pl)
        arc_free(pl->env, pl);
}
long arc_xz_plan_read(void *u, void *dst,
                      size_t n) { // 頭の書き換えを重ねた、頭からの読み手
    struct arc_xz_plan *pl = (struct arc_xz_plan *)u;
    if (((uint64_t)n > (pl->ra.size - pl->pos)))
        n = (size_t)(pl->ra.size - pl->pos);
    if ((!n))
        return 0;
    if (pl->ra.pread(pl->ra.u, pl->pos, dst, n))
        return -1;
    for (unsigned i = 0; (i < pl->n); (i++)) {
        const xz_blk_t *b = (&pl->b[i]);
        if ((((b->off + b->hsize) <= pl->pos) || (b->off >= (pl->pos + n))))
            continue;
        if (rd(pl->ra, b->off, pl->hdr, b->hsize))
            return -1;
        pl->hdr[b->prop_at] = b->prop;
        const uint32_t c = arc_crc32(0, pl->hdr, (b->hsize - 4u));
        for (int k = 0; (k < 4); (k++))
            pl->hdr[((b->hsize - 4u) + (unsigned)k)] = (uint8_t)(c >> (8 * k));
        for (uint32_t k = 0; (k < b->hsize); (k++)) {
            const uint64_t a = ((b->off + k));
            if (((a >= pl->pos) && (a < (pl->pos + n))))
                ((uint8_t *)dst)[(a - pl->pos)] = pl->hdr[k];
        }
    }
    pl->pos += n;
    return (long)n;
}
