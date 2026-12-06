// 圧縮の層の小さな部品（2026-11-17）
#include <string.h>
#include "arc_int.h"

long arc_slice_read(void *u, void *dst, size_t n) {
    arc_slice_t *s = (arc_slice_t *)u;
    if (((uint64_t)n > s->left))
        n = (size_t)s->left;
    if ((!n))
        return 0;
    if (s->ra.pread(s->ra.u, s->off, dst, n))
        return -1;
    s->off += n;
    s->left -= n;
    return (long)n;
}
int arc_count_write(void *u, const void *src, size_t n) {
    arc_count_t *c = (arc_count_t *)u;
    c->n += n;
    c->crc = arc_crc32(c->crc, src, n);
    return ((c->out.write ? c->out.write(c->out.u, src, n) : 0));
}
long arc_incount_read(void *u, void *dst, size_t n) {
    arc_incount_t *c = (arc_incount_t *)u;
    const long r = c->in.read(c->in.u, dst, n);
    if ((r > 0)) {
        c->n += (uint64_t)r;
        c->crc = arc_crc32(c->crc, dst, (size_t)r);
    }
    return r;
}

// miniz の tdefl が zlib の頭を書くときに呼ぶ（miniz.c は取り込んでいないので、ここで出す。2026-11-17）
#include "miniz.h"
mz_ulong mz_adler32(mz_ulong adler, const unsigned char *p, size_t n) {
    uint32_t a = (uint32_t)(adler & 0xFFFFu), b = (uint32_t)(adler >> 16);
    if ((!p))
        return 1;
    while (n) {
        size_t k = (((n < 5552u) ? n : 5552u));
        n -= k;
        while ((k--)) {
            a += (*(p++));
            b += a;
        }
        a %= 65521u;
        b %= 65521u;
    }
    return (mz_ulong)(((b << 16) | a));
}
mz_ulong mz_crc32(mz_ulong crc, const unsigned char *p, size_t n) {
    return ((p ? arc_crc32((uint32_t)crc, p, n) : 0));
}

// 日時（グレゴリオ暦、Howard Hinnant の days_from_civil / civil_from_days）
void arc_civil(uint32_t t, int *y, int *mo, int *d, int *h, int *mi, int *s) {
    const int64_t days = (int64_t)(t / 86400u);
    const uint32_t r = ((t % 86400u));
    *h = (int)(r / 3600u);
    *mi = (int)((r / 60u) % 60u);
    *s = (int)(r % 60u);
    const int64_t z = ((days + 719468)), era = ((z / 146097)),
                  doe = ((z - (era * 146097)));
    const int64_t yoe =
        (((((doe - (doe / 1460)) + (doe / 36524)) - (doe / 146096)) / 365));
    const int64_t doy = ((doe - (((365 * yoe) + (yoe / 4)) - (yoe / 100)))),
                  mp = ((((5 * doy) + 2) / 153));
    *d = (int)((doy - (((153 * mp) + 2) / 5)) + 1);
    *mo = (int)((mp < 10) ? (mp + 3) : (mp - 9));
    *y = (int)((yoe + (era * 400)) + ((*mo) <= 2));
}
uint32_t arc_mktime(int y, int mo, int d, int h, int mi, int s) {
    y -= ((mo <= 2));
    const int64_t era = ((((y >= 0) ? y : (y - 399)) / 400)),
                  yoe = ((y - (era * 400)));
    const int64_t doy = ((((((153 * (mo + ((mo > 2) ? -3 : 9))) + 2) / 5) + d) -
                          1)),
                  doe = (((((yoe * 365) + (yoe / 4)) - (yoe / 100)) + doy));
    const int64_t days = ((((era * 146097) + doe) - 719468));
    return (
        ((days < 0)
             ? 0u
             : (uint32_t)((((days * 86400) + (h * 3600)) + (mi * 60)) + s)));
}
