// gfx の EXIF（2026-12-05）: JPEG の APP1・TIFF の IFD0・WebP の EXIF の塊・PNG の eXIf から、
// 向き（Orientation）・機種・日時・露出・GPS などを読む。読み込みのときの向きの直し（gfx_rgba_orient）もここ。
#include "gfx/gfx_int.h"

#include <string.h>

typedef struct {
    const uint8_t *p; // TIFF の頭（"II" / "MM"）
    uint32_t n;
    bool le;
} tiff_t;

static uint32_t rd16(const tiff_t *t, uint32_t o) {
    if (o + 2u > t->n)
        return 0;
    return t->le ? (uint32_t)(t->p[o] | (t->p[o + 1u] << 8))
                 : (uint32_t)((t->p[o] << 8) | t->p[o + 1u]);
}
static uint32_t rd32(const tiff_t *t, uint32_t o) {
    if (o + 4u > t->n)
        return 0;
    const uint8_t *q = t->p + o;
    return t->le ? ((uint32_t)q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16) |
                    ((uint32_t)q[3] << 24))
                 : (((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 8) |
                    (uint32_t)q[3]);
}

// 項目の値の位置（4 バイトに入るならその場、ほかは位置の先）
static uint32_t val_off(const tiff_t *t, uint32_t ent, uint32_t type, uint32_t count) {
    static const uint8_t sz[13] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};
    const uint32_t unit = (type < 13u) ? sz[type] : 0u;
    if (!unit || count > 0x10000000u)
        return 0;
    return (unit * count <= 4u) ? ent + 8u : rd32(t, ent + 8u);
}

static uint32_t get_uint(const tiff_t *t, uint32_t ent) {
    const uint32_t type = rd16(t, ent + 2u), count = rd32(t, ent + 4u);
    const uint32_t o = val_off(t, ent, type, count);
    if (!o)
        return 0;
    if (type == 3u)
        return rd16(t, o);
    if (type == 4u || type == 9u)
        return rd32(t, o);
    if (type == 1u || type == 7u)
        return (o < t->n) ? t->p[o] : 0u;
    return 0;
}
static void get_rat(const tiff_t *t, uint32_t ent, uint32_t idx, uint32_t *num, uint32_t *den) {
    const uint32_t type = rd16(t, ent + 2u), count = rd32(t, ent + 4u);
    *num = *den = 0;
    if ((type != 5u && type != 10u) || idx >= count)
        return;
    const uint32_t o = val_off(t, ent, type, count);
    if (!o)
        return;
    *num = rd32(t, o + idx * 8u);
    *den = rd32(t, o + idx * 8u + 4u);
}
static void get_str(const tiff_t *t, uint32_t ent, char *dst, uint32_t cap) {
    const uint32_t type = rd16(t, ent + 2u), count = rd32(t, ent + 4u);
    dst[0] = 0;
    if (type != 2u || !count)
        return;
    const uint32_t o = val_off(t, ent, type, count);
    if (!o || o >= t->n)
        return;
    uint32_t k = 0;
    for (uint32_t i = 0; i < count && o + i < t->n && k + 1u < cap; i++) {
        const uint8_t c = t->p[o + i];
        if (!c)
            break;
        dst[k++] = (char)((c >= 0x20 && c < 0x7F) ? c : '?');
    }
    while (k && dst[k - 1u] == ' ') // 後ろの空白は取る（機種の名前など）
        k--;
    dst[k] = 0;
}

// GPS の度・分・秒を 1e-7 度に
static int32_t gps_deg(const tiff_t *t, uint32_t ent) {
    double v = 0, div = 1;
    for (uint32_t i = 0; i < 3u; i++) {
        uint32_t n, d;
        get_rat(t, ent, i, &n, &d);
        if (d)
            v += (double)n / (double)d / div;
        div *= 60.0;
    }
    return (int32_t)(v * 1e7 + 0.5);
}

static void walk_ifd(const tiff_t *t, uint32_t ifd, int kind, gfx_exif_t *e, int depth) {
    // kind: 0 = IFD0、1 = Exif、2 = GPS
    if (!ifd || ifd + 2u > t->n || depth > 4)
        return;
    const uint32_t cnt = rd16(t, ifd);
    if (cnt > 1000u)
        return;
    char lat_ref = 'N', lon_ref = 'E';
    int32_t lat = 0, lon = 0;
    bool have_lat = false, have_lon = false;
    for (uint32_t i = 0; i < cnt; i++) {
        const uint32_t ent = ifd + 2u + i * 12u;
        if (ent + 12u > t->n)
            break;
        const uint32_t tag = rd16(t, ent);
        if (kind == 0) {
            switch (tag) {
            case 0x0112: e->orientation = (uint16_t)get_uint(t, ent); break;
            case 0x010F: get_str(t, ent, e->make, sizeof e->make); break;
            case 0x0110: get_str(t, ent, e->model, sizeof e->model); break;
            case 0x0131: get_str(t, ent, e->software, sizeof e->software); break;
            case 0x0132: get_str(t, ent, e->datetime, sizeof e->datetime); break;
            case 0x8769: walk_ifd(t, get_uint(t, ent), 1, e, depth + 1); break;
            case 0x8825: walk_ifd(t, get_uint(t, ent), 2, e, depth + 1); break;
            default: break;
            }
        } else if (kind == 1) {
            switch (tag) {
            case 0x9003: get_str(t, ent, e->datetime_original, sizeof e->datetime_original); break;
            case 0x829A: get_rat(t, ent, 0, &e->exposure_num, &e->exposure_den); break;
            case 0x829D: get_rat(t, ent, 0, &e->fnumber_num, &e->fnumber_den); break;
            case 0x8827: e->iso = get_uint(t, ent); break;
            case 0x920A: get_rat(t, ent, 0, &e->focal_num, &e->focal_den); break;
            case 0x9209: e->flash = (uint16_t)get_uint(t, ent); break;
            case 0xA002: e->width = (int32_t)get_uint(t, ent); break;
            case 0xA003: e->height = (int32_t)get_uint(t, ent); break;
            default: break;
            }
        } else {
            switch (tag) {
            case 0x0001: {
                char s[4];
                get_str(t, ent, s, sizeof s);
                if (s[0])
                    lat_ref = s[0];
                break;
            }
            case 0x0003: {
                char s[4];
                get_str(t, ent, s, sizeof s);
                if (s[0])
                    lon_ref = s[0];
                break;
            }
            case 0x0002: lat = gps_deg(t, ent), have_lat = true; break;
            case 0x0004: lon = gps_deg(t, ent), have_lon = true; break;
            case 0x0006: {
                uint32_t n, d;
                get_rat(t, ent, 0, &n, &d);
                if (d)
                    e->altitude_cm = (int32_t)((uint64_t)n * 100u / d);
                break;
            }
            default: break;
            }
        }
    }
    if (kind == 2 && have_lat && have_lon) {
        e->has_gps = true;
        e->latitude_e7 = (lat_ref == 'S') ? -lat : lat;
        e->longitude_e7 = (lon_ref == 'W') ? -lon : lon;
    }
}

static bool parse_tiff(const uint8_t *p, uint32_t n, gfx_exif_t *e) {
    if (n < 8u)
        return false;
    tiff_t t = {p, n, false};
    if (p[0] == 'I' && p[1] == 'I')
        t.le = true;
    else if (!(p[0] == 'M' && p[1] == 'M'))
        return false;
    if (rd16(&t, 2) != 42u)
        return false;
    walk_ifd(&t, rd32(&t, 4), 0, e, 0);
    e->present = true;
    return true;
}

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool gfx_exif_parse(const uint8_t *d, uint32_t n, gfx_exif_t *e) {
    memset(e, 0, sizeof *e);
    if (!d || n < 12u)
        return false;
    if (d[0] == 0xFF && d[1] == 0xD8) { // JPEG: APP1 "Exif\0\0"
        uint32_t i = 2;
        while (i + 4u <= n) {
            if (d[i] != 0xFF)
                break;
            const uint8_t m = d[i + 1u];
            if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) {
                i += 2u;
                continue;
            }
            if (m == 0xDA || m == 0xD9) // 絵の流れに入ったら終わり
                break;
            const uint32_t len = ((uint32_t)d[i + 2u] << 8) | d[i + 3u];
            if (len < 2u || i + 2u + len > n)
                break;
            if (m == 0xE1 && len >= 8u && !memcmp(d + i + 4u, "Exif\0\0", 6))
                return parse_tiff(d + i + 10u, len - 8u, e);
            i += 2u + len;
        }
        return false;
    }
    if ((d[0] == 'I' && d[1] == 'I' && d[2] == 42) || (d[0] == 'M' && d[1] == 'M' && d[3] == 42))
        return parse_tiff(d, n, e);
    if (!memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4)) { // WebP: "EXIF" の塊
        uint32_t i = 12;
        while (i + 8u <= n) {
            const uint32_t len = le32(d + i + 4u);
            if (len > n - i - 8u)
                break;
            if (!memcmp(d + i, "EXIF", 4)) {
                const uint8_t *q = d + i + 8u;
                uint32_t l = len;
                if (l >= 6u && !memcmp(q, "Exif\0\0", 6))
                    q += 6, l -= 6u;
                return parse_tiff(q, l, e);
            }
            i += 8u + len + (len & 1u);
        }
        return false;
    }
    if (d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G') { // PNG: eXIf
        uint32_t i = 8;
        while (i + 12u <= n) {
            const uint32_t len = be32(d + i);
            if (len > n - i - 12u)
                break;
            if (!memcmp(d + i + 4u, "eXIf", 4))
                return parse_tiff(d + i + 8u, len, e);
            if (!memcmp(d + i + 4u, "IEND", 4)) // eXIf は IDAT の後ろにも置けるので IEND まで見る
                break;
            i += 12u + len;
        }
        return false;
    }
    return false;
}

// RGBA8888 を EXIF の向き（1〜8）に合わせて直す。新しい置き場を返す（元は返す）。1 や範囲外はそのまま
uint8_t *gfx_rgba_orient(uint8_t *rgba, int32_t *pw, int32_t *ph, unsigned o) {
    if (!rgba || o < 2u || o > 8u)
        return rgba;
    const int32_t w = *pw, h = *ph;
    const bool swap = o >= 5u; // 5〜8 は縦横が入れ替わる
    const int32_t nw = swap ? h : w, nh = swap ? w : h;
    uint32_t *dst = gfx_alloc((uint32_t)w * (uint32_t)h * 4u);
    if (!dst)
        return rgba; // 直せなければそのまま
    const uint32_t *src = (const uint32_t *)(const void *)rgba;
    for (int32_t y = 0; y < h; y++)
        for (int32_t x = 0; x < w; x++) {
            int32_t dx, dy;
            switch (o) {
            case 2: dx = w - 1 - x, dy = y; break;             // 左右反転
            case 3: dx = w - 1 - x, dy = h - 1 - y; break;     // 180 度
            case 4: dx = x, dy = h - 1 - y; break;             // 上下反転
            case 5: dx = y, dy = x; break;                     // 転置
            case 6: dx = h - 1 - y, dy = x; break;             // 時計回りに 90 度
            case 7: dx = h - 1 - y, dy = w - 1 - x; break;     // 反転の転置
            default: dx = y, dy = w - 1 - x; break;            // 8: 反時計回りに 90 度
            }
            dst[(size_t)dy * (size_t)nw + (size_t)dx] = src[(size_t)y * (size_t)w + (size_t)x];
        }
    gfx_free(rgba);
    *pw = nw;
    *ph = nh;
    return (uint8_t *)dst;
}
