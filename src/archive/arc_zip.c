// ZIP（2026-11-17）。読み: 中央の目次を丸ごと作業場に読み、項目は目次の中の位置で持つ。方式 0（無圧縮）・8（deflate）・
// 12（bzip2）・14（LZMA）、ZIP64、名前は UTF-8（印 11 か Info-ZIP の 0x7075）でなければ arc_zip_legacy_name（既定は CP437）。
// 書き: 無圧縮・deflate・bzip2・LZMA。日時は DOS の日時（env->tz_offset で土地の時刻に）と拡張の日時（0x5455、UTC）。
#include <string.h>
#include "arc_int.h"

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t le32(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}
static uint64_t le64(const uint8_t *p) {
    return (((uint64_t)le32(p) | ((uint64_t)le32((p + 4)) << 32)));
}
static void w16(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void w32(uint8_t *p, uint32_t v) {
    w16(p, v);
    w16((p + 2), (v >> 16));
}
static void w64(uint8_t *p, uint64_t v) {
    w32(p, (uint32_t)v);
    w32((p + 4), (uint32_t)(v >> 32));
}

// CP437 の上半分（0x80〜0xFF）の Unicode
static const uint16_t cp437[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA,
    0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5, 0x00C9, 0x00E6,
    0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC,
    0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192, 0x00E1, 0x00ED, 0x00F3, 0x00FA,
    0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC,
    0x00A1, 0x00AB, 0x00BB, 0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561,
    0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B,
    0x2510, 0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567, 0x2568,
    0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518,
    0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580, 0x03B1, 0x00DF, 0x0393,
    0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4,
    0x221E, 0x03C6, 0x03B5, 0x2229, 0x2261, 0x00B1, 0x2265, 0x2264, 0x2320,
    0x2321, 0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2,
    0x25A0, 0x00A0,
};
static unsigned put_utf8(char *d, uint32_t c) {
    if ((c < 0x80)) {
        d[0] = (char)c;
        return 1;
    }
    if ((c < 0x800)) {
        d[0] = (char)(0xC0 | (c >> 6));
        d[1] = (char)(0x80 | (c & 63));
        return 2;
    }
    d[0] = (char)(0xE0 | (c >> 12));
    d[1] = (char)(0x80 | ((c >> 6) & 63));
    d[2] = (char)(0x80 | (c & 63));
    return 3;
}
// 印 11 の無い名前（Windows の日本語の ZIP は Shift_JIS が多い）。ファームは Shift_JIS を当てる版で置き換える
__attribute__((weak)) unsigned arc_zip_legacy_name(const uint8_t *s, unsigned n,
                                                   char *out, unsigned cap) {
    unsigned o = 0;
    for (unsigned i = 0; ((i < n) && ((o + 4) < cap)); (i++))
        o += put_utf8((out + o), ((s[i] < 0x80) ? s[i] : cp437[(s[i] - 0x80)]));
    out[o] = 0;
    return o;
}
static bool valid_utf8(const uint8_t *s, unsigned n) {
    for (unsigned i = 0; (i < n);) {
        const uint8_t c = s[i];
        const unsigned k =
            (((c < 0x80) ? 0u
                         : (((c & 0xE0) == 0xC0)
                                ? 1u
                                : (((c & 0xF0) == 0xE0)
                                       ? 2u
                                       : (((c & 0xF8) == 0xF0) ? 3u : 9u)))));
        if ((k == 9u))
            return false;
        for (unsigned j = 1; (j <= k); (j++))
            if ((((i + j) >= n) || ((s[(i + j)] & 0xC0) != 0x80)))
                return false;
        i += ((k + 1u));
    }
    return true;
}
static uint32_t dos_to_unix(uint16_t tm, uint16_t dt, int32_t tz) {
    const uint32_t t =
        arc_mktime((1980 + (dt >> 9)), ((dt >> 5) & 15), (dt & 31), (tm >> 11),
                   ((tm >> 5) & 63), ((tm & 31) * 2));
    return (((((int64_t)t - tz) > 0) ? (uint32_t)((int64_t)t - tz) : 0u));
}
static void unix_to_dos(uint32_t t, int32_t tz, uint16_t *tm, uint16_t *dt) {
    int y, mo, d, h, mi, s;
    arc_civil((uint32_t)((int64_t)t + tz), (&y), (&mo), (&d), (&h), (&mi),
              (&s));
    if ((y < 1980)) {
        y = 1980;
        mo = 1;
        d = 1;
        h = ((mi = ((s = 0))));
    }
    *tm = (uint16_t)(((h << 11) | (mi << 5)) | (s / 2));
    *dt = (uint16_t)((((y - 1980) << 9) | (mo << 5)) | d);
}

// ---- 読み ----
struct arc_zip {
    const arc_env_t *env;
    arc_ra_t ra;
    uint8_t *cd;
    uint64_t cd_size;
    uint32_t *off; // 目次の中の各項目の位置
    unsigned n;
};
static int rd(arc_zip_t *z, uint64_t off, void *dst, size_t n) {
    return (((((off + n) > z->ra.size) || z->ra.pread(z->ra.u, off, dst, n))
                 ? ARC_EIO
                 : ARC_OK));
}

int arc_zip_open(arc_zip_t **out, const arc_env_t *env, arc_ra_t ra) {
    *out = NULL;
    if ((ra.size < 22))
        return ARC_EDATA;
    const size_t tail_n = (((ra.size < 65557u) ? (size_t)ra.size : 65557u));
    uint8_t *tail = (uint8_t *)arc_alloc(env, tail_n);
    if ((!tail))
        return ARC_ENOMEM;
    int e =
        ((ra.pread(ra.u, (ra.size - tail_n), tail, tail_n) ? ARC_EIO : ARC_OK));
    long eocd = -1;
    for (long i = ((long)tail_n - 22); ((!e) && (i >= 0)); (i--))
        if ((((((tail[i] == 'P') && (tail[(i + 1)] == 'K')) &&
               (tail[(i + 2)] == 5)) &&
              (tail[(i + 3)] == 6)) &&
             ((((size_t)i + 22u) + le16(((tail + i) + 20))) <= tail_n))) {
            eocd = i;
            break;
        }
    if (((!e) && (eocd < 0)))
        e = ARC_EDATA;
    uint64_t count = 0, cd_size = 0, cd_off = 0;
    if ((!e)) {
        const uint8_t *p = ((tail + eocd));
        count = le16((p + 10));
        cd_size = le32((p + 12));
        cd_off = le32((p + 16));
        if (((eocd >= 20) && (le32(((tail + eocd) - 20)) ==
                              0x07064B50u))) { // ZIP64 の目次の終わりの位置
            const uint64_t z64 = le64((((tail + eocd) - 20) + 8));
            uint8_t b[56];
            if (((((z64 + 56) <= ra.size) && (!ra.pread(ra.u, z64, b, 56))) &&
                 (le32(b) == 0x06064B50u))) {
                count = le64((b + 32));
                cd_size = le64((b + 40));
                cd_off = le64((b + 48));
            }
        }
        if (((((cd_off + cd_size) > ra.size) ||
              (count > ((cd_size / 46u) + 1u))) ||
             (cd_size > (env->mem_limit ? env->mem_limit : (size_t)-1))))
            e = ARC_EDATA;
    }
    arc_free(env, tail);
    if (e)
        return e;
    arc_zip_t *z = (arc_zip_t *)arc_alloc(env, sizeof *z);
    if ((!z))
        return ARC_ENOMEM;
    memset(z, 0, sizeof *z);
    z->env = env;
    z->ra = ra;
    z->cd_size = cd_size;
    z->cd = (uint8_t *)arc_alloc(env, ((size_t)cd_size + 1u));
    z->off =
        (uint32_t *)arc_alloc(env, (((size_t)count + 1u) * sizeof(uint32_t)));
    if (((!z->cd) || (!z->off))) {
        arc_zip_close(z);
        return ARC_ENOMEM;
    }
    if ((cd_size && ra.pread(ra.u, cd_off, z->cd, (size_t)cd_size))) {
        arc_zip_close(z);
        return ARC_EIO;
    }
    uint64_t pos = 0;
    for (uint64_t i = 0; (i < count); (i++)) {
        if ((((pos + 46) > cd_size) || (le32((z->cd + pos)) != 0x02014B50u))) {
            arc_zip_close(z);
            return ARC_EDATA;
        }
        z->off[(z->n++)] = (uint32_t)pos;
        pos += ((
            ((46u + le16(((z->cd + pos) + 28))) + le16(((z->cd + pos) + 30))) +
            le16(((z->cd + pos) + 32))));
        // 名前・拡張・注釈まで目次の中にあること（2026-12-05、意地悪テスト。
        // 頭の 46 バイトだけ確かめていて、壊れた長さで目次の外を読んだ）
        if ((pos > cd_size)) {
            arc_zip_close(z);
            return ARC_EDATA;
        }
    }
    *out = z;
    return ARC_OK;
}
unsigned arc_zip_count(const arc_zip_t *z) {
    return z->n;
}
void arc_zip_close(arc_zip_t *z) {
    if ((!z))
        return;
    arc_free(z->env, z->cd);
    arc_free(z->env, z->off);
    arc_free(z->env, z);
}
typedef struct {
    uint64_t size, csize, lho;
    uint32_t crc;
    uint16_t method, flags;
} zinfo_t;
static void entry_info(const arc_zip_t *z, unsigned i, arc_entry_t *e,
                       zinfo_t *zi) {
    const uint8_t *p = ((z->cd + z->off[i]));
    const unsigned nl = le16((p + 28)), xl = le16((p + 30));
    zi->flags = le16((p + 8));
    zi->method = le16((p + 10));
    zi->crc = le32((p + 16));
    zi->csize = le32((p + 20));
    zi->size = le32((p + 24));
    zi->lho = le32((p + 42));
    const uint8_t *nm = ((p + 46)), *x = ((nm + nl)), *xe = ((x + xl));
    uint32_t mtime =
        dos_to_unix(le16((p + 12)), le16((p + 14)), z->env->tz_offset);
    bool uni = false;
    if (e)
        memset(e, 0, sizeof *e);
    while (((x + 4) <= xe)) { // 拡張の欄
        const unsigned id = le16(x), sz = le16((x + 2));
        const uint8_t *d = ((x + 4));
        if (((d + sz) > xe))
            break;
        if ((id == 0x0001)) { // ZIP64: 0xFFFFFFFF の欄だけが順に入る
            const uint8_t *q = d;
            if (((zi->size == 0xFFFFFFFFu) && ((q + 8) <= (d + sz)))) {
                zi->size = le64(q);
                q += 8;
            }
            if (((zi->csize == 0xFFFFFFFFu) && ((q + 8) <= (d + sz)))) {
                zi->csize = le64(q);
                q += 8;
            }
            if (((zi->lho == 0xFFFFFFFFu) && ((q + 8) <= (d + sz))))
                zi->lho = le64(q);
        } else if ((((id == 0x5455) && (sz >= 5)) && (d[0] & 1)))
            mtime = le32((d + 1));
        else if (((((id == 0x7075) && (sz >= 5)) && e) &&
                  (d[0] == 1))) { // Info-ZIP の UTF-8 の名前
            const unsigned un =
                ((((sz - 5u) < (ARC_NAME_MAX - 1u)) ? (sz - 5u)
                                                    : (ARC_NAME_MAX - 1u)));
            memcpy(e->name, (d + 5), un);
            e->name[un] = 0;
            uni = true;
        }
        x = ((d + sz));
    }
    if ((!e))
        return;
    if ((!uni)) {
        const unsigned n =
            (((nl < (ARC_NAME_MAX - 1u)) ? nl : (ARC_NAME_MAX - 1u)));
        if (((zi->flags & 0x800u) || valid_utf8(nm, n))) {
            memcpy(e->name, nm, n);
            e->name[n] = 0;
        } else
            arc_zip_legacy_name(nm, n, e->name, ARC_NAME_MAX);
    }
    for (char *c = e->name; (*c); (c++))
        if (((*c) == '\\'))
            *c = '/';
    size_t len = strlen(e->name);
    e->is_dir = ((len && (e->name[(len - 1)] == '/')));
    while ((len && (e->name[(len - 1)] == '/')))
        e->name[(--len)] = 0;
    const uint8_t host = p[5];
    e->attr = (((((host == 0) || (host == 11)) || (host == 14))
                    ? (uint8_t)(le32((p + 38)) & 0x37u)
                    : 0));
    if ((le32((p + 38)) & 0x10u))
        e->is_dir = true;
    e->attr &= (uint8_t)(~0x10u);
    e->size = zi->size;
    e->csize = zi->csize;
    e->crc = zi->crc;
    e->mtime = mtime;
    e->method = zi->method;
    e->encrypted = (((zi->flags & 1u) != 0));
}
int arc_zip_entry(const arc_zip_t *z, unsigned i, arc_entry_t *e) {
    if ((i >= z->n))
        return ARC_EINVAL;
    zinfo_t zi;
    entry_info(z, i, e, (&zi));
    return ARC_OK;
}
int arc_zip_find(const arc_zip_t *z, const char *name) {
    arc_entry_t e;
    for (unsigned i = 0; (i < z->n); (i++)) {
        arc_zip_entry(z, i, (&e));
        if ((!strcmp(e.name, name)))
            return (int)i;
    }
    return -1;
}
int arc_zip_extract(arc_zip_t *z, unsigned i, arc_out_t out) {
    if ((i >= z->n))
        return ARC_EINVAL;
    arc_entry_t e;
    zinfo_t zi;
    entry_info(z, i, (&e), (&zi));
    if (e.encrypted)
        return ARC_EUNSUP;
    if (e.is_dir)
        return ARC_OK;
    uint8_t lh[30];
    if ((rd(z, zi.lho, lh, 30) || (le32(lh) != 0x04034B50u)))
        return ARC_EDATA;
    arc_slice_t sl = {z->ra,
                      ((((zi.lho + 30u) + le16((lh + 26))) + le16((lh + 28)))),
                      zi.csize};
    arc_in_t in = {arc_slice_read, (&sl)};
    arc_count_t cnt = {out, 0, 0};
    arc_out_t co = {arc_count_write, (&cnt)};
    int r;
    switch (zi.method) {
    case 0:
        r = arc_decompress(ARC_STORE, z->env, in, co);
        break;
    case 8:
        r = arc_decompress(ARC_DEFLATE, z->env, in, co);
        break;
    case 12:
        r = arc_decompress(ARC_BZIP2, z->env, in, co);
        break;
    case 14: { // 版（2）・性質の長さ（2）・性質（5）・生の LZMA
        uint8_t h[9];
        if (((arc_read_full(in, h, 9) != 9) || (le16((h + 2)) != 5)))
            return ARC_EDATA;
        r = arc_lzma_raw_dec(z->env, (h + 4),
                             ((zi.flags & 2u) ? UINT64_MAX : zi.size), in, co,
                             NULL);
        break;
    }
    default:
        return ARC_EUNSUP;
    }
    if (r)
        return r;
    if (((cnt.n != zi.size) || (cnt.crc != zi.crc)))
        return ARC_EDATA;
    return ARC_OK;
}

// ---- 書き ----
typedef struct {
    uint32_t name_off;
    uint16_t name_len, method, flags, tm, dt;
    uint32_t crc, mtime;
    uint64_t size, csize, lho;
    uint8_t attr;
    bool dir;
} zent_t;
struct arc_zip_writer {
    const arc_env_t *env;
    arc_out_t out;
    arc_patch_fn patch;
    const arc_zip_rec_t *known;
    unsigned known_n;
    uint64_t pos;
    zent_t *ent;
    unsigned n, cap;
    char *names;
    uint32_t names_len, names_cap;
    arc_zip_rec_t *rec; // この回の記録（ent と同じ数）
    int err;
};
static int wout(arc_zip_writer_t *w, const void *p, size_t n) {
    if (w->out.write(w->out.u, p, n))
        return ((w->err = ARC_EIO));
    w->pos += n;
    return ARC_OK;
}
typedef struct {
    arc_zip_writer_t *w;
} wpos_t;
static int wpos_write(void *u, const void *p, size_t n) {
    return wout(((wpos_t *)u)->w, p, n);
}
int arc_zip_writer_new(arc_zip_writer_t **w, const arc_env_t *env,
                       arc_out_t out, arc_patch_fn patch,
                       const arc_zip_rec_t *rec, unsigned rec_n) {
    arc_zip_writer_t *wp = (arc_zip_writer_t *)arc_alloc(env, sizeof *wp);
    *w = wp;
    if ((!wp))
        return ARC_ENOMEM;
    memset(wp, 0, sizeof *wp);
    wp->env = env;
    wp->out = out;
    wp->patch = patch;
    wp->known = rec;
    wp->known_n = rec_n;
    return ARC_OK;
}
void arc_zip_writer_free(arc_zip_writer_t *w) {
    if ((!w))
        return;
    arc_free(w->env, w->ent);
    arc_free(w->env, w->names);
    arc_free(w->env, w->rec);
    arc_free(w->env, w);
}
const arc_zip_rec_t *arc_zip_writer_rec(const arc_zip_writer_t *w,
                                        unsigned *n) {
    *n = w->n;
    return w->rec;
}
static int grow(arc_zip_writer_t *w, size_t name_len) {
    if ((w->n == w->cap)) {
        const unsigned nc = ((w->cap ? (w->cap * 2u) : 64u));
        zent_t *ne = (zent_t *)arc_alloc(w->env, (nc * sizeof *ne));
        arc_zip_rec_t *nr =
            (arc_zip_rec_t *)arc_alloc(w->env, (nc * sizeof *nr));
        if (((!ne) || (!nr))) {
            arc_free(w->env, ne);
            arc_free(w->env, nr);
            return ARC_ENOMEM;
        }
        if (w->n) {
            memcpy(ne, w->ent, (w->n * sizeof *ne));
            memcpy(nr, w->rec, (w->n * sizeof *nr));
        }
        arc_free(w->env, w->ent);
        arc_free(w->env, w->rec);
        w->ent = ne;
        w->rec = nr;
        w->cap = nc;
    }
    if ((((w->names_len + name_len) + 1u) > w->names_cap)) {
        uint32_t nc = ((w->names_cap ? (w->names_cap * 2u) : 4096u));
        while ((nc < ((w->names_len + name_len) + 1u)))
            nc *= 2u;
        char *nn = (char *)arc_alloc(w->env, nc);
        if ((!nn))
            return ARC_ENOMEM;
        if (w->names_len)
            memcpy(nn, w->names, w->names_len);
        arc_free(w->env, w->names);
        w->names = nn;
        w->names_cap = nc;
    }
    return ARC_OK;
}
static int lzma_props_hdr(
    void *u,
    const uint8_t props[5]) { // ZIP の方式 14 の頭: 版 9.20・性質の長さ 5・性質
    uint8_t h[9] = {9, 20, 5, 0};
    memcpy((h + 4), props, 5);
    return wout((arc_zip_writer_t *)u, h, 9);
}
int arc_zip_writer_add(arc_zip_writer_t *w, const arc_entry_t *e, arc_fmt_t fmt,
                       int level, arc_in_t data) {
    if (w->err)
        return w->err;
    if (((((fmt != ARC_STORE) && (fmt != ARC_DEFLATE)) && (fmt != ARC_BZIP2)) &&
         (fmt != ARC_LZMA)))
        return ARC_EINVAL;
    size_t nl = strlen(e->name);
    if (((!nl) || (nl > 0xFFF0u)))
        return ARC_EINVAL;
    int r = grow(w, (nl + 1u));
    if (r)
        return r;
    zent_t *z = (&w->ent[w->n]);
    memset(z, 0, sizeof *z);
    z->name_off = w->names_len;
    memcpy((w->names + w->names_len), e->name, nl);
    for (size_t i = 0; (i < nl); (i++))
        if ((w->names[(w->names_len + i)] == '\\'))
            w->names[(w->names_len + i)] = '/';
    if ((e->is_dir && (w->names[((w->names_len + nl) - 1)] != '/')))
        w->names[(w->names_len + (nl++))] = '/';
    w->names_len += (uint32_t)nl;
    z->name_len = (uint16_t)nl;
    z->dir = e->is_dir;
    z->attr = e->attr;
    z->mtime = e->mtime;
    unix_to_dos(e->mtime, w->env->tz_offset, (&z->tm), (&z->dt));
    z->method =
        (((e->is_dir || (fmt == ARC_STORE))
              ? 0
              : ((fmt == ARC_DEFLATE) ? 8 : ((fmt == ARC_BZIP2) ? 12 : 14))));
    z->flags = ((
        0x800u |
        ((z->method == 14) ? 2u : 0u))); // UTF-8 の名前、LZMA は終わりの印あり
    z->size = ((e->is_dir ? 0 : e->size));
    z->lho = w->pos;
    const bool z64 =
        (((z->size >= 0xFFFFFFFFull) || (z->lho >= 0xFFFFFFFFull)));
    const arc_zip_rec_t *k =
        (((w->known && (w->n < w->known_n)) ? (&w->known[w->n]) : NULL));
    // 頭（大きさと CRC は 2 回目なら記録から、1 回目は 0 で書き、patch できれば後で直す）
    uint8_t h[30 + 20 + 9];
    w32(h, 0x04034B50u);
    w16((h + 4),
        (z64 ? 45 : ((z->method == 14) ? 63 : ((z->method == 12) ? 46 : 20))));
    w16((h + 6), z->flags);
    w16((h + 8), z->method);
    w16((h + 10), z->tm);
    w16((h + 12), z->dt);
    w32((h + 14), (k ? k->crc : 0));
    w32((h + 18), (z64 ? 0xFFFFFFFFu : (uint32_t)(k ? k->csize : 0)));
    w32((h + 22), (z64 ? 0xFFFFFFFFu : (uint32_t)z->size));
    w16((h + 26), (uint32_t)nl);
    unsigned xl = 9; // 拡張の日時
    if (z64)
        xl += 20;
    w16((h + 28), xl);
    if (((r = wout(w, h, 30)) || (r = wout(w, (w->names + z->name_off), nl))))
        return r;
    uint8_t x[29];
    unsigned xo = 0;
    w16(x, 0x5455);
    w16((x + 2), 5);
    x[4] = 1;
    w32((x + 5), e->mtime);
    xo = 9;
    if (z64) {
        w16((x + xo), 0x0001);
        w16(((x + xo) + 2), 16);
        w64(((x + xo) + 4), z->size);
        w64(((x + xo) + 12), (k ? k->csize : 0));
        xo += 20;
    }
    if ((r = wout(w, x, xo)))
        return r;
    const uint64_t data_start = w->pos;
    uint32_t crc = 0;
    if ((!e->is_dir)) {
        arc_incount_t ic = {data, 0, 0};
        const arc_in_t in = {arc_incount_read, (&ic)};
        wpos_t wp = {w};
        const arc_out_t o = {wpos_write, (&wp)};
        if ((z->method == 14))
            r = arc_lzma_raw_enc(w->env, level, in, o, (uint8_t[5]){0}, true,
                                 NULL, lzma_props_hdr, w);
        else
            r = arc_compress(fmt, level, w->env, in, o);
        if (r)
            return ((w->err = r));
        if ((ic.n != z->size))
            return ((
                w->err =
                    ARC_EDATA)); // 言った大きさと違う（読んでいる間に変わった）
        crc = ic.crc;
    }
    z->crc = crc;
    z->csize = ((w->pos - data_start));
    w->rec[w->n].crc = crc;
    w->rec[w->n].csize = z->csize;
    if ((k && ((k->crc != crc) || (k->csize != z->csize))))
        return ((w->err = ARC_EDATA)); // 1 回目と違う（中身が変わった）
    if (((!k) && w->patch)) {
        uint8_t p[12];
        w32(p, crc);
        w32((p + 4), (z64 ? 0xFFFFFFFFu : (uint32_t)z->csize));
        w32((p + 8), (z64 ? 0xFFFFFFFFu : (uint32_t)z->size));
        if (w->patch(w->out.u, (z->lho + 14), p, 12))
            return ((w->err = ARC_EIO));
        if (z64) {
            uint8_t q[8];
            w64(q, z->csize);
            if (w->patch(w->out.u, (((((z->lho + 30) + nl) + 9) + 4) + 8), q,
                         8))
                return ((w->err = ARC_EIO));
        }
    }
    w->n++;
    return ARC_OK;
}
int arc_zip_writer_finish(arc_zip_writer_t *w) {
    if (w->err)
        return w->err;
    const uint64_t cd_off = w->pos;
    int r;
    for (unsigned i = 0; (i < w->n); (i++)) {
        const zent_t *z = (&w->ent[i]);
        const bool z64 =
            ((((z->size >= 0xFFFFFFFFull) || (z->csize >= 0xFFFFFFFFull)) ||
              (z->lho >= 0xFFFFFFFFull)));
        uint8_t h[46];
        w32(h, 0x02014B50u);
        w16((h + 4),
            63); // 作ったのは版 6.3、属性は MS-DOS の形（上のバイト 0）
        w16((h + 6),
            (z64 ? 45
                 : ((z->method == 14) ? 63 : ((z->method == 12) ? 46 : 20))));
        w16((h + 8), z->flags);
        w16((h + 10), z->method);
        w16((h + 12), z->tm);
        w16((h + 14), z->dt);
        w32((h + 16), z->crc);
        w32((h + 20), (z64 ? 0xFFFFFFFFu : (uint32_t)z->csize));
        w32((h + 24), (z64 ? 0xFFFFFFFFu : (uint32_t)z->size));
        w16((h + 28), z->name_len);
        w16((h + 30), (9u + (z64 ? 28u : 0u)));
        w16((h + 32), 0);
        w16((h + 34), 0);
        w16((h + 36), 0);
        w32((h + 38), ((uint32_t)(z->attr & 0x27u) | (z->dir ? 0x10u : 0u)));
        w32((h + 42), (z64 ? 0xFFFFFFFFu : (uint32_t)z->lho));
        if (((r = wout(w, h, 46)) ||
             (r = wout(w, (w->names + z->name_off), z->name_len))))
            return r;
        uint8_t x[37];
        w16(x, 0x5455);
        w16((x + 2), 5);
        x[4] = 1;
        w32((x + 5), z->mtime);
        unsigned xo = 9;
        if (z64) {
            w16((x + 9), 0x0001);
            w16((x + 11), 24);
            w64((x + 13), z->size);
            w64((x + 21), z->csize);
            w64((x + 29), z->lho);
            xo += 28;
        }
        if ((r = wout(w, x, xo)))
            return r;
    }
    const uint64_t cd_size = ((w->pos - cd_off));
    const bool z64 = ((((w->n >= 0xFFFFu) || (cd_off >= 0xFFFFFFFFull)) ||
                       (cd_size >= 0xFFFFFFFFull)));
    if (z64) {
        const uint64_t z64_off = w->pos;
        uint8_t b[56 + 20];
        w32(b, 0x06064B50u);
        w64((b + 4), 44);
        w16((b + 12), 45);
        w16((b + 14), 45);
        w32((b + 16), 0);
        w32((b + 20), 0);
        w64((b + 24), w->n);
        w64((b + 32), w->n);
        w64((b + 40), cd_size);
        w64((b + 48), cd_off);
        w32((b + 56), 0x07064B50u);
        w32((b + 60), 0);
        w64((b + 64), z64_off);
        w32((b + 72), 1);
        if ((r = wout(w, b, sizeof b)))
            return r;
    }
    uint8_t e[22];
    w32(e, 0x06054B50u);
    w16((e + 4), 0);
    w16((e + 6), 0);
    w16((e + 8), (z64 ? 0xFFFFu : w->n));
    w16((e + 10), (z64 ? 0xFFFFu : w->n));
    w32((e + 12), (z64 ? 0xFFFFFFFFu : (uint32_t)cd_size));
    w32((e + 16), (z64 ? 0xFFFFFFFFu : (uint32_t)cd_off));
    w16((e + 20), 0);
    return wout(w, e, 22);
}
int arc_zip_extract_all(arc_zip_t *z, arc_tar_entry_fn on_entry,
                        arc_tar_end_fn on_end, void *u) {
    arc_entry_t e;
    for (unsigned i = 0; (i < z->n); (i++)) {
        arc_zip_entry(z, i, (&e));
        arc_out_t o = {NULL, NULL};
        int r = on_entry(u, (&e), (&o));
        if ((r < 0))
            return r;
        if ((e.is_dir || (!o.write)))
            continue;
        if ((r = arc_zip_extract(z, i, o)))
            return r;
        if ((on_end && ((r = on_end(u, (&e))) < 0)))
            return r;
    }
    return ARC_OK;
}
