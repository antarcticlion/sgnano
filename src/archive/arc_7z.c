// 7z（2026-11-17）。目次は LZMA SDK の SzArEx_Open。展開は、ブロックが 1 つの LZMA / LZMA2 / 無圧縮だけなら自前で流しに伸張し
// （作業場は辞書だけ。辞書はブロックの大きさまで縮める）、BCJ などのフィルタがあれば SzArEx_Extract（ブロック全体を作業場に置く）。
// 作り手は LZMA のソリッド 1 ブロック、目次は圧縮しない頭（kHeader）で書く。
#include <string.h>
#include "arc_int.h"
#include "7z.h"
#include "7zCrc.h"
#include "Lzma2Dec.h"

#define LOOKBUF 16384u

typedef struct {
    ISeekInStream vt;
    arc_ra_t ra;
    uint64_t pos;
} ra_seek_t;
static SRes ra_read(ISeekInStreamPtr p, void *buf, size_t *size) {
    ra_seek_t *s = (ra_seek_t *)(void *)p;
    size_t n = (*size);
    if ((s->pos >= s->ra.size)) {
        *size = 0;
        return SZ_OK;
    }
    if (((uint64_t)n > (s->ra.size - s->pos)))
        n = (size_t)(s->ra.size - s->pos);
    if ((n && s->ra.pread(s->ra.u, s->pos, buf, n))) {
        *size = 0;
        return SZ_ERROR_READ;
    }
    s->pos += n;
    *size = n;
    return SZ_OK;
}
static SRes ra_seek(ISeekInStreamPtr p, Int64 *pos, ESzSeek origin) {
    ra_seek_t *s = (ra_seek_t *)(void *)p;
    int64_t b = (((origin == SZ_SEEK_SET)
                      ? 0
                      : ((origin == SZ_SEEK_CUR) ? (int64_t)s->pos
                                                 : (int64_t)s->ra.size)));
    b += (*pos);
    if ((b < 0))
        return SZ_ERROR_PARAM;
    s->pos = (uint64_t)b;
    *pos = b;
    return SZ_OK;
}

struct arc_7z {
    const arc_env_t *env;
    arc_ra_t ra;
    szalloc_t al;
    ra_seek_t rs;
    CLookToRead2 look;
    CSzArEx db;
    bool open;
    UInt32 blk;
    Byte *obuf;
    size_t
        obuf_size; // SzArEx_Extract の控え（ソリッドのブロックをくり返し伸張しない）
    UInt16 *name16;
    size_t name16_cap;
};
int arc_7z_open(arc_7z_t **out, const arc_env_t *env, arc_ra_t ra) {
    *out = NULL;
    arc_7z_t *z = (arc_7z_t *)arc_alloc(env, sizeof *z);
    if ((!z))
        return ARC_ENOMEM;
    memset(z, 0, sizeof *z);
    z->env = env;
    z->ra = ra;
    z->blk = 0xFFFFFFFFu;
    arc_szalloc_init((&z->al), env);
    z->rs.vt.Read = ra_read;
    z->rs.vt.Seek = ra_seek;
    z->rs.ra = ra;
    LookToRead2_CreateVTable((&z->look), False);
    z->look.buf = (Byte *)arc_alloc(env, LOOKBUF);
    if ((!z->look.buf)) {
        arc_free(env, z);
        return ARC_ENOMEM;
    }
    z->look.bufSize = LOOKBUF;
    z->look.realStream = (&z->rs.vt);
    LookToRead2_INIT((&z->look));
    SzArEx_Init((&z->db));
    const SRes r =
        SzArEx_Open((&z->db), (&z->look.vt), (&z->al.vt), (&z->al.vt));
    if ((r != SZ_OK)) {
        arc_7z_close(z);
        return (((r == SZ_ERROR_MEM)
                     ? ARC_ENOMEM
                     : ((r == SZ_ERROR_UNSUPPORTED)
                            ? ARC_EUNSUP
                            : ((r == SZ_ERROR_READ) ? ARC_EIO : ARC_EDATA))));
    }
    z->open = true;
    *out = z;
    return ARC_OK;
}
void arc_7z_close(arc_7z_t *z) {
    if ((!z))
        return;
    if (z->open)
        SzArEx_Free((&z->db), (&z->al.vt));
    if (z->obuf)
        ISzAlloc_Free((&z->al.vt), z->obuf);
    arc_free(z->env, z->name16);
    arc_free(z->env, z->look.buf);
    arc_free(z->env, z);
}
unsigned arc_7z_count(const arc_7z_t *z) {
    return z->db.NumFiles;
}
static uint32_t ft_to_unix(const CNtfsFileTime *t) {
    const uint64_t v = ((((uint64_t)t->High << 32) | t->Low));
    return (((v < 116444736000000000ull)
                 ? 0u
                 : (uint32_t)((v - 116444736000000000ull) / 10000000u)));
}
int arc_7z_entry(const arc_7z_t *zc, unsigned i, arc_entry_t *e) {
    arc_7z_t *z = (arc_7z_t *)(uintptr_t)zc;
    if ((i >= z->db.NumFiles))
        return ARC_EINVAL;
    memset(e, 0, sizeof *e);
    const size_t n16 = SzArEx_GetFileNameUtf16((&z->db), i, NULL);
    if ((n16 > z->name16_cap)) {
        arc_free(z->env, z->name16);
        z->name16 = (UInt16 *)arc_alloc(z->env, n16 * 2u);
        z->name16_cap = ((z->name16 ? n16 : 0));
        if ((!z->name16))
            return ARC_ENOMEM;
    }
    SzArEx_GetFileNameUtf16((&z->db), i, z->name16);
    unsigned o = 0;
    for (size_t k = 0; ((k < n16) && z->name16[k]); (k++)) {
        uint32_t c = z->name16[k];
        if ((((((c >= 0xD800) && (c < 0xDC00)) && ((k + 1) < n16)) &&
              (z->name16[(k + 1)] >= 0xDC00)) &&
             (z->name16[(k + 1)] < 0xE000))) {
            c = (((0x10000u + ((c - 0xD800u) << 10)) +
                  (z->name16[(k + 1)] - 0xDC00u)));
            k++;
        }
        if (((o + 5) >= ARC_NAME_MAX))
            break;
        if ((c == '\\'))
            c = '/';
        if ((c < 0x80))
            e->name[(o++)] = (char)c;
        else if ((c < 0x800)) {
            e->name[(o++)] = (char)(0xC0 | (c >> 6));
            e->name[(o++)] = (char)(0x80 | (c & 63));
        } else if ((c < 0x10000)) {
            e->name[(o++)] = (char)(0xE0 | (c >> 12));
            e->name[(o++)] = (char)(0x80 | ((c >> 6) & 63));
            e->name[(o++)] = (char)(0x80 | (c & 63));
        } else {
            e->name[(o++)] = (char)(0xF0 | (c >> 18));
            e->name[(o++)] = (char)(0x80 | ((c >> 12) & 63));
            e->name[(o++)] = (char)(0x80 | ((c >> 6) & 63));
            e->name[(o++)] = (char)(0x80 | (c & 63));
        }
    }
    e->name[o] = 0;
    e->is_dir = SzArEx_IsDir((&z->db), i);
    e->size = ((e->is_dir ? 0 : SzArEx_GetFileSize((&z->db), i)));
    if (SzBitWithVals_Check((&z->db.MTime), i))
        e->mtime = ft_to_unix((&z->db.MTime.Vals[i]));
    if (SzBitWithVals_Check((&z->db.CRCs), i))
        e->crc = z->db.CRCs.Vals[i];
    if (SzBitWithVals_Check((&z->db.Attribs), i))
        e->attr = (uint8_t)(z->db.Attribs.Vals[i] & 0x27u);
    const UInt32 f = z->db.FileToFolder[i];
    if (((f != ((UInt32)-1)) && z->db.db.FoCodersOffsets)) {
        CSzFolder fo;
        CSzData sd = {((z->db.db.CodersData + z->db.db.FoCodersOffsets[f])),
                      ((z->db.db.FoCodersOffsets[(f + 1)] -
                        z->db.db.FoCodersOffsets[f]))};
        if (((SzGetNextFolderItem((&fo), (&sd)) == SZ_OK) && fo.NumCoders))
            e->method = (uint16_t)fo.Coders[(fo.NumCoders - 1)].MethodID;
    }
    return ARC_OK;
}
int arc_7z_find(const arc_7z_t *z, const char *name) {
    arc_entry_t e;
    for (unsigned i = 0; (i < z->db.NumFiles); (i++))
        if (((!arc_7z_entry(z, i, (&e))) && (!strcmp(e.name, name))))
            return (int)i;
    return -1;
}

// ---- ブロックの流しの伸張 ----
#define M_COPY 0x00u
#define M_LZMA2 0x21u
#define M_LZMA 0x030101u
// 1 つの道具だけのブロックか（そうなら方式・性質・パックの位置と大きさを返す）
static bool simple_folder(const arc_7z_t *z, UInt32 f, UInt32 *method,
                          const Byte **props, unsigned *psize,
                          uint64_t *pack_off, uint64_t *pack_size,
                          uint64_t *unpack) {
    CSzFolder fo;
    CSzData sd = {
        ((z->db.db.CodersData + z->db.db.FoCodersOffsets[f])),
        ((z->db.db.FoCodersOffsets[(f + 1)] - z->db.db.FoCodersOffsets[f]))};
    if ((((SzGetNextFolderItem((&fo), (&sd)) != SZ_OK) ||
          (fo.NumCoders != 1)) ||
         (fo.NumPackStreams != 1)))
        return false;
    const UInt32 m = fo.Coders[0].MethodID;
    if ((((m != M_COPY) && (m != M_LZMA)) && (m != M_LZMA2)))
        return false;
    *method = m;
    *props = (((z->db.db.CodersData + z->db.db.FoCodersOffsets[f]) +
               fo.Coders[0].PropsOffset));
    *psize = fo.Coders[0].PropsSize;
    const UInt32 ps = z->db.db.FoStartPackStreamIndex[f];
    *pack_off = ((z->db.dataPos + z->db.db.PackPositions[ps]));
    *pack_size =
        ((z->db.db.PackPositions[(ps + 1)] - z->db.db.PackPositions[ps]));
    *unpack = SzAr_GetFolderUnpackSize((&z->db.db), f);
    return true;
}
static int lzma2_dec(const arc_env_t *env, Byte prop, uint64_t total,
                     arc_in_t in, arc_out_t out) {
    // 辞書はブロックの大きさまで縮める（性質のバイト p の辞書 = (2 | (p & 1)) << (p / 2 + 11)）
    while ((prop > 0)) {
        const Byte q = (Byte)((prop - 1u));
        const uint64_t d = (((uint64_t)(2u | (q & 1u)) << ((q / 2u) + 11u)));
        if ((d < total))
            break;
        prop = q;
    }
    szalloc_t al;
    arc_szalloc_init((&al), env);
    CLzma2Dec d;
    Lzma2Dec_CONSTRUCT((&d));
    const SRes ar = Lzma2Dec_Allocate((&d), prop, (&al.vt));
    if ((ar != SZ_OK))
        return (((ar == SZ_ERROR_MEM) ? ARC_ENOMEM : ARC_EUNSUP));
    uint8_t *ib = (uint8_t *)arc_alloc(env, LOOKBUF),
            *ob = (uint8_t *)arc_alloc(env, LOOKBUF);
    int e = ARC_OK;
    if (((!ib) || (!ob))) {
        e = ARC_ENOMEM;
        goto out;
    }
    Lzma2Dec_Init((&d));
    size_t ipos = 0, ilen = 0;
    bool eof = false;
    uint64_t left = total, done = 0;
    while (left) {
        if (((ipos == ilen) && (!eof))) {
            const long r = in.read(in.u, ib, LOOKBUF);
            if ((r < 0)) {
                e = ARC_EIO;
                break;
            }
            if ((r == 0))
                eof = true;
            ipos = 0;
            ilen = (size_t)r;
        }
        SizeT on = left < LOOKBUF ? (SizeT)left : LOOKBUF,
              inn = ((ilen - ipos));
        ELzmaStatus st;
        const SRes r = Lzma2Dec_DecodeToBuf(
            (&d), ob, (&on), (ib + ipos), (&inn),
            ((left == on) ? LZMA_FINISH_END : LZMA_FINISH_ANY), (&st));
        ipos += inn;
        if (on) {
            if (out.write(out.u, ob, on)) {
                e = ARC_EIO;
                break;
            }
            left -= on;
            done += on;
        }
        if ((r != SZ_OK)) {
            e = ARC_EDATA;
            break;
        }
        if ((((!on) && (!inn)) &&
             (eof || (st == LZMA_STATUS_FINISHED_WITH_MARK)))) {
            e = ARC_EDATA;
            break;
        }
        if ((!arc_tick(env, done, done))) {
            e = ARC_ECANCEL;
            break;
        }
    }
out:
    Lzma2Dec_Free((&d), (&al.vt));
    arc_free(env, ib);
    arc_free(env, ob);
    return e;
}
// ブロックの伸張を項目ごとに振り分ける書き手
typedef struct {
    arc_7z_t *z;
    UInt32 first, last; // ブロックの項目 [first, last)
    UInt32 cur;
    uint64_t left; // いまの項目の残り
    arc_tar_entry_fn on_entry;
    arc_tar_end_fn on_end;
    void *u;
    arc_out_t o;
    arc_entry_t e;
    uint32_t crc;
    int err;
    int want; // -1 = 1 つだけ（want_i）、それ以外は全部
    UInt32 want_i;
    arc_out_t want_out;
    bool want_done;
} split_t;
static int split_next(split_t *s) { // 中身のある次の項目へ
    for (;;) {
        if ((s->cur >= s->last)) {
            s->left = 0;
            return ARC_OK;
        }
        const UInt32 i = s->cur;
        if (SzArEx_IsDir((&s->z->db), i)) {
            if ((s->want >=
                 0)) { // 全部のとき: ブロックの間に挟まったフォルダも知らせる
                arc_out_t o = {NULL, NULL};
                arc_7z_entry(s->z, i, (&s->e));
                const int r = s->on_entry(s->u, (&s->e), (&o));
                if ((r < 0))
                    return r;
            }
            s->cur++;
            continue;
        }
        s->left = SzArEx_GetFileSize((&s->z->db), i);
        s->crc = 0;
        s->o.write = NULL;
        if ((s->want < 0)) {
            if ((i == s->want_i))
                s->o = s->want_out;
        } else {
            arc_7z_entry(s->z, i, (&s->e));
            const int r = s->on_entry(s->u, (&s->e), (&s->o));
            if ((r < 0))
                return r;
        }
        if (s->left)
            return ARC_OK;
        if ((((s->want >= 0) && s->o.write) && s->on_end)) {
            const int r = s->on_end(s->u, (&s->e));
            if ((r < 0))
                return r;
        }
        s->cur++;
    }
}
static int split_write(void *u, const void *src, size_t n) {
    split_t *s = (split_t *)u;
    const uint8_t *p = (const uint8_t *)src;
    while (n) {
        if ((!s->left))
            return ((s->err = ARC_EDATA)); // ブロックが目次より長い
        const size_t k = (((n < s->left) ? n : (size_t)s->left));
        if (s->o.write) {
            if (s->o.write(s->o.u, p, k))
                return ((s->err = ARC_EIO));
            s->crc = arc_crc32(s->crc, p, k);
        }
        s->left -= k;
        p += k;
        n -= k;
        if ((!s->left)) {
            const UInt32 i = s->cur;
            if (((s->o.write && SzBitWithVals_Check((&s->z->db.CRCs), i)) &&
                 (s->z->db.CRCs.Vals[i] != s->crc)))
                return ((s->err = ARC_EDATA));
            if (((s->want < 0) && (i == s->want_i))) {
                s->want_done = true;
                return ((s->err = 1));
            } // 欲しい所まで伸張した（止める）
            if ((((s->want >= 0) && s->o.write) && s->on_end)) {
                const int r = s->on_end(s->u, (&s->e));
                if ((r < 0))
                    return ((s->err = r));
            }
            s->cur++;
            const int r = split_next(s);
            if ((r < 0))
                return ((s->err = r));
        }
    }
    return 0;
}
static int stream_folder(arc_7z_t *z, UInt32 f, split_t *s) {
    UInt32 m;
    const Byte *props;
    unsigned ps;
    uint64_t po, pz, un;
    if ((!simple_folder(z, f, (&m), (&props), (&ps), (&po), (&pz), (&un))))
        return ARC_EUNSUP;
    s->first = ((s->cur = z->db.FolderToFile[f]));
    // FolderToFile はブロックの最初の項目。そのブロックに入る項目はそこから続く、中身のある項目
    UInt32 last = s->first;
    while (((last < z->db.NumFiles) &&
            ((z->db.FileToFolder[last] == f) ||
             (z->db.FileToFolder[last] == ((UInt32)-1)))))
        last++;
    s->last = last;
    int r = split_next(s);
    if ((r < 0))
        return r;
    arc_slice_t sl = {z->ra, po, pz};
    arc_in_t in = {arc_slice_read, (&sl)};
    arc_out_t o = {split_write, s};
    if ((m == M_COPY))
        r = arc_decompress(ARC_STORE, z->env, in, o);
    else if ((m == M_LZMA)) {
        if ((ps != 5))
            return ARC_EUNSUP;
        r = arc_lzma_raw_dec(z->env, props, un, in, o, NULL);
    } else {
        if ((ps != 1))
            return ARC_EUNSUP;
        r = lzma2_dec(z->env, props[0], un, in, o);
    }
    if (((s->err == 1) && s->want_done))
        return ARC_OK;
    if (s->err)
        return s->err;
    if (r)
        return r;
    return ((s->left ? ARC_EDATA : ARC_OK));
}
static int extract_sdk(arc_7z_t *z, unsigned i, arc_out_t out) {
    size_t off = 0, n = 0;
    const SRes r =
        SzArEx_Extract((&z->db), (&z->look.vt), i, (&z->blk), (&z->obuf),
                       (&z->obuf_size), (&off), (&n), (&z->al.vt), (&z->al.vt));
    if ((r != SZ_OK))
        return (((r == SZ_ERROR_MEM)
                     ? ARC_ENOMEM
                     : ((r == SZ_ERROR_UNSUPPORTED)
                            ? ARC_EUNSUP
                            : ((r == SZ_ERROR_READ) ? ARC_EIO : ARC_EDATA))));
    for (size_t p = 0; (p < n);) { // 書き手へは 16KB ずつ（進み具合を出すため）
        const size_t k = ((((n - p) < LOOKBUF) ? (n - p) : LOOKBUF));
        if (out.write(out.u, ((z->obuf + off) + p), k))
            return ARC_EIO;
        p += k;
        if ((!arc_tick(z->env, p, p)))
            return ARC_ECANCEL;
    }
    return ARC_OK;
}
int arc_7z_extract(arc_7z_t *z, unsigned i, arc_out_t out) {
    if ((i >= z->db.NumFiles))
        return ARC_EINVAL;
    if ((SzArEx_IsDir((&z->db), i) || (!SzArEx_GetFileSize((&z->db), i))))
        return ARC_OK;
    const UInt32 f = z->db.FileToFolder[i];
    split_t s;
    memset((&s), 0, sizeof s);
    s.z = z;
    s.want = -1;
    s.want_i = i;
    s.want_out = out;
    const int r = stream_folder(z, f, (&s));
    if ((r != ARC_EUNSUP))
        return r;
    return extract_sdk(z, i, out);
}
int arc_7z_extract_all(arc_7z_t *z, arc_tar_entry_fn on_entry,
                       arc_tar_end_fn on_end, void *u) {
    arc_entry_t e;
    for (UInt32 i = 0; (i < z->db.NumFiles);) {
        const UInt32 f = z->db.FileToFolder[i];
        if (((f == ((UInt32)-1)) ||
             SzArEx_IsDir((&z->db), i))) { // フォルダ・空のファイル
            arc_7z_entry(z, i, (&e));
            arc_out_t o = {NULL, NULL};
            int r = on_entry(u, (&e), (&o));
            if ((r < 0))
                return r;
            if (((((!e.is_dir) && o.write) && on_end) &&
                 ((r = on_end(u, (&e))) < 0)))
                return r;
            i++;
            continue;
        }
        split_t s;
        memset((&s), 0, sizeof s);
        s.z = z;
        s.on_entry = on_entry;
        s.on_end = on_end;
        s.u = u;
        int r = stream_folder(z, f, (&s));
        if ((r ==
             ARC_EUNSUP)) { // フィルタつき: ブロックの項目を 1 つずつ（ブロックは控えから）
            for (; ((i < z->db.NumFiles) && (z->db.FileToFolder[i] == f));
                 (i++)) {
                arc_7z_entry(z, i, (&e));
                arc_out_t o = {NULL, NULL};
                if (((r = on_entry(u, (&e), (&o))) < 0))
                    return r;
                if ((!o.write))
                    continue;
                if ((r = extract_sdk(z, i, o)))
                    return r;
                if ((on_end && ((r = on_end(u, (&e))) < 0)))
                    return r;
            }
            continue;
        }
        if (r)
            return r;
        i = (((s.last > i) ? s.last : (i + 1)));
    }
    return ARC_OK;
}

// ---- 作り手 ----
typedef struct {
    uint32_t name_off, name_len;
    uint64_t size;
    uint32_t crc, mtime;
    uint8_t attr;
    bool dir;
} went_t;
typedef struct {
    const arc_env_t *env;
    arc_tar_next_fn next;
    void *u;
    went_t *ent;
    unsigned n, cap;
    char *names;
    uint32_t names_len, names_cap;
    arc_in_t cur;
    bool have_cur, done;
    uint64_t cur_left;
    uint32_t cur_crc;
    int err;
} w7_t;
static int w7_grow(w7_t *w, size_t nl) {
    if ((w->n == w->cap)) {
        const unsigned nc = ((w->cap ? (w->cap * 2u) : 64u));
        went_t *ne = (went_t *)arc_alloc(w->env, (nc * sizeof *ne));
        if ((!ne))
            return ARC_ENOMEM;
        if (w->n)
            memcpy(ne, w->ent, (w->n * sizeof *ne));
        arc_free(w->env, w->ent);
        w->ent = ne;
        w->cap = nc;
    }
    if ((((w->names_len + nl) + 1u) > w->names_cap)) {
        uint32_t nc = ((w->names_cap ? (w->names_cap * 2u) : 4096u));
        while ((nc < ((w->names_len + nl) + 1u)))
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
static int w7_take(w7_t *w) { // 次の項目を受け取る（中身のある項目なら cur に）
    arc_entry_t e;
    memset((&e), 0, sizeof e);
    arc_in_t d = {NULL, NULL};
    const int r = w->next(w->u, (&e), (&d));
    if ((r < 0))
        return r;
    if ((r == 0)) {
        w->done = true;
        return ARC_OK;
    }
    const size_t nl = strlen(e.name);
    if ((!nl))
        return ARC_EINVAL;
    int g = w7_grow(w, nl);
    if (g)
        return g;
    went_t *x = (&w->ent[(w->n++)]);
    memset(x, 0, sizeof *x);
    x->name_off = w->names_len;
    x->name_len = (uint32_t)nl;
    memcpy((w->names + w->names_len), e.name, nl);
    w->names_len += (uint32_t)nl;
    x->dir = e.is_dir;
    x->size = ((e.is_dir ? 0 : e.size));
    x->mtime = e.mtime;
    x->attr = e.attr;
    if (x->size) {
        w->cur = d;
        w->have_cur = true;
        w->cur_left = x->size;
        w->cur_crc = 0;
    }
    return ARC_OK;
}
static long w7_read(void *u, void *dst, size_t n) { // 全部の中身をつないだ流し
    w7_t *w = (w7_t *)u;
    size_t got = 0;
    while ((got < n)) {
        if ((!w->have_cur)) {
            if (w->done)
                break;
            const int r = w7_take(w);
            if (r) {
                w->err = r;
                return -1;
            }
            continue;
        }
        const size_t want =
            ((((n - got) < w->cur_left) ? (n - got) : (size_t)w->cur_left));
        const long r = w->cur.read(w->cur.u, ((uint8_t *)dst + got), want);
        if ((r < 0)) {
            w->err = ARC_EIO;
            return -1;
        }
        if ((r == 0)) {
            w->err = ARC_EDATA;
            return -1;
        }
        w->cur_crc = arc_crc32(w->cur_crc, ((uint8_t *)dst + got), (size_t)r);
        got += (size_t)r;
        w->cur_left -= (uint64_t)r;
        if ((!w->cur_left)) {
            w->ent[(w->n - 1)].crc = w->cur_crc;
            w->have_cur = false;
        }
    }
    return (long)got;
}
typedef struct {
    uint8_t *p;
    size_t n, cap;
    bool over;
} hb_t;
static void hb_byte(hb_t *b, uint8_t v) {
    if ((b->n < b->cap))
        b->p[b->n] = v;
    else
        b->over = true;
    b->n++;
}
static void hb_num(hb_t *b, uint64_t v) { // 7z の可変長の数
    uint8_t first = 0, mask = 0x80;
    int i;
    for ((i = 0); (i < 8); (i++)) {
        if ((v < (1ull << (7 * (i + 1))))) {
            first |= (uint8_t)(v >> (8 * i));
            break;
        }
        first |= mask;
        mask >>= 1;
    }
    hb_byte(b, first);
    for (int k = 0; (k < i); (k++))
        hb_byte(b, (uint8_t)(v >> (8 * k)));
}
static void hb_u32(hb_t *b, uint32_t v) {
    for (int i = 0; (i < 4); (i++))
        hb_byte(b, (uint8_t)(v >> (8 * i)));
}
static void hb_u64(hb_t *b, uint64_t v) {
    for (int i = 0; (i < 8); (i++))
        hb_byte(b, (uint8_t)(v >> (8 * i)));
}
static void hb_bits(hb_t *b, const w7_t *w,
                    int kind) { // kind 0 = 空の流し、1 = 空のうちファイル
    uint8_t acc = 0;
    unsigned k = 0;
    for (unsigned i = 0; (i < w->n); (i++)) {
        const went_t *x = (&w->ent[i]);
        if (((kind == 1) && x->size))
            continue;
        const bool bit = (((kind == 0) ? (x->size == 0) : (!x->dir)));
        acc = (uint8_t)(acc | (bit ? (0x80u >> k) : 0));
        if (((++k) == 8)) {
            hb_byte(b, acc);
            acc = 0;
            k = 0;
        }
    }
    if (k)
        hb_byte(b, acc);
}
static unsigned utf16_put(uint16_t *o, const char *s,
                          unsigned n) { // 書かずに数えるときは o = NULL
    unsigned k = 0;
    for (unsigned i = 0; (i < n);) {
        uint32_t c = (uint8_t)s[i];
        unsigned m = ((
            (c < 0x80)
                ? 0
                : (((c & 0xE0) == 0xC0) ? 1 : (((c & 0xF0) == 0xE0) ? 2 : 3))));
        c &= (((m == 0) ? 0x7Fu
                        : ((m == 1) ? 0x1Fu : ((m == 2) ? 0x0Fu : 0x07u))));
        for (unsigned j = 1; ((j <= m) && ((i + j) < n)); (j++))
            c = (((c << 6) | ((uint8_t)s[(i + j)] & 0x3Fu)));
        i += ((m + 1));
        if ((c >= 0x10000)) {
            if (o) {
                o[k] = (uint16_t)(0xD800 + ((c - 0x10000) >> 10));
                o[(k + 1)] = (uint16_t)(0xDC00 + ((c - 0x10000) & 0x3FF));
            }
            k += 2;
        } else {
            if (o)
                o[k] = (uint16_t)c;
            k++;
        }
    }
    return k;
}
static void build_header(hb_t *b, const w7_t *w, uint64_t pack_size,
                         uint64_t unpack, const uint8_t props[5]) {
    unsigned streams = 0, empties = 0, last = 0;
    for (unsigned i = 0; (i < w->n); (i++)) {
        if (w->ent[i].size) {
            streams++;
            last = i;
        } else
            empties++;
    }
    hb_byte(b, 0x01); // kHeader
    if (streams) {
        hb_byte(b, 0x04); // kMainStreamsInfo
        hb_byte(b, 0x06);
        hb_num(b, 0);
        hb_num(b, 1);
        hb_byte(b, 0x09);
        hb_num(b, pack_size);
        hb_byte(b, 0x00); // kPackInfo
        hb_byte(b, 0x07);
        hb_byte(b, 0x0B);
        hb_num(b, 1);
        hb_byte(b, 0); // kUnPackInfo・kFolder・1 つ・外に置かない
        hb_num(b, 1);
        hb_byte(b, 0x23);
        hb_byte(b, 3);
        hb_byte(b, 1);
        hb_byte(b, 1);
        hb_num(b, 5); // 道具 1 つ: LZMA、性質 5 バイト
        for (int i = 0; (i < 5); (i++))
            hb_byte(b, props[i]);
        hb_byte(b, 0x0C);
        hb_num(b, unpack);
        hb_byte(b, 0x00); // kCodersUnPackSize・kEnd
        hb_byte(b, 0x08); // kSubStreamsInfo
        if ((streams != 1)) {
            hb_byte(b, 0x0D);
            hb_num(b, streams);
        }
        if ((streams > 1)) {
            hb_byte(b, 0x09);
            for (unsigned i = 0; (i < w->n); (i++))
                if ((w->ent[i].size && (i != last)))
                    hb_num(b, w->ent[i].size);
        }
        hb_byte(b, 0x0A);
        hb_byte(b, 1); // kCRC・全部ある
        for (unsigned i = 0; (i < w->n); (i++))
            if (w->ent[i].size)
                hb_u32(b, w->ent[i].crc);
        hb_byte(b, 0x00);
        hb_byte(b, 0x00); // kEnd（SubStreams）・kEnd（MainStreams）
    }
    hb_byte(b, 0x05);
    hb_num(b, w->n); // kFilesInfo
    if (empties) {
        hb_byte(b, 0x0E);
        hb_num(b, ((w->n + 7u) / 8u));
        hb_bits(b, w, 0);
        hb_byte(b, 0x0F);
        hb_num(b, ((empties + 7u) / 8u));
        hb_bits(b, w, 1);
    }
    unsigned nb = 1;
    for (unsigned i = 0; (i < w->n); (i++))
        nb += ((2u * (utf16_put(NULL, (w->names + w->ent[i].name_off),
                                w->ent[i].name_len) +
                      1u)));
    hb_byte(b, 0x11);
    hb_num(b, nb);
    hb_byte(b, 0); // kName・外に置かない
    for (unsigned i = 0; (i < w->n); (i++)) {
        uint16_t tmp[ARC_NAME_MAX];
        const unsigned k = utf16_put(tmp, (w->names + w->ent[i].name_off),
                                     ((w->ent[i].name_len < (ARC_NAME_MAX / 2))
                                          ? w->ent[i].name_len
                                          : (ARC_NAME_MAX / 2)));
        for (unsigned j = 0; (j < k); (j++)) {
            hb_byte(b, (uint8_t)tmp[j]);
            hb_byte(b, (uint8_t)(tmp[j] >> 8));
        }
        hb_byte(b, 0);
        hb_byte(b, 0);
    }
    hb_byte(b, 0x14);
    hb_num(b, (2u + (8u * w->n)));
    hb_byte(b, 1);
    hb_byte(b, 0); // kMTime・全部ある・外に置かない
    for (unsigned i = 0; (i < w->n); (i++))
        hb_u64(b, (((uint64_t)w->ent[i].mtime * 10000000u) +
                   116444736000000000ull));
    hb_byte(b, 0x15);
    hb_num(b, (2u + (4u * w->n)));
    hb_byte(b, 1);
    hb_byte(b, 0); // kWinAttributes
    for (unsigned i = 0; (i < w->n); (i++))
        hb_u32(b, ((uint32_t)(w->ent[i].attr & 0x27u) |
                   (w->ent[i].dir ? 0x10u : (0x20u * (w->ent[i].attr == 0)))));
    hb_byte(b, 0x00);
    hb_byte(b, 0x00); // kEnd（FilesInfo）・kEnd（Header）
}
typedef struct {
    arc_out_t out;
    uint64_t n;
} cnt_out_t;
static int cnt_write(void *u, const void *p, size_t n) {
    cnt_out_t *c = (cnt_out_t *)u;
    if (c->out.write(c->out.u, p, n))
        return -1;
    c->n += n;
    return 0;
}
int arc_7z_write(const arc_env_t *env, arc_out_t out, arc_patch_fn patch,
                 int level, arc_tar_next_fn next, void *u,
                 const uint8_t *start_in, uint8_t *start_out) {
    w7_t w;
    memset((&w), 0, sizeof w);
    w.env = env;
    w.next = next;
    w.u = u;
    uint8_t start[32];
    if (start_in)
        memcpy(start, start_in, 32);
    else
        memset(start, 0, 32);
    if (out.write(out.u, start, 32))
        return ARC_EIO;
    cnt_out_t co = {out, 0};
    uint8_t props[5] = {0};
    uint64_t unpack = 0;
    int e = ARC_OK;
    // 中身の無い項目だけが続くあいだは圧縮を始めない（中身が 1 つも無ければ流しを作らない）
    while ((((!e) && (!w.have_cur)) && (!w.done)))
        e = w7_take((&w));
    if (((!e) && w.have_cur)) {
        const arc_in_t in = {w7_read, (&w)};
        const arc_out_t o = {cnt_write, (&co)};
        e = arc_lzma_raw_enc(env, level, in, o, props, false, (&unpack), NULL,
                             NULL);
        if (w.err)
            e = w.err;
    }
    hb_t hb = {NULL, 0, 0, false};
    if ((!e)) {
        build_header((&hb), (&w), co.n, unpack,
                     props); // 1 回目は大きさを数える
        hb.cap = hb.n;
        hb.n = 0;
        hb.p = (uint8_t *)arc_alloc(env, (hb.cap ? hb.cap : 1u));
        if ((!hb.p))
            e = ARC_ENOMEM;
    }
    if ((!e)) {
        build_header((&hb), (&w), co.n, unpack, props);
        if (out.write(out.u, hb.p, hb.n))
            e = ARC_EIO;
    }
    if ((!e)) {
        memcpy(start, "7z\xBC\xAF\x27\x1C\x00\x04", 8);
        uint8_t *q = ((start + 12));
        const uint64_t off = co.n, sz = hb.n;
        const uint32_t hc = arc_crc32(0, hb.p, hb.n);
        for (int i = 0; (i < 8); (i++)) {
            q[i] = (uint8_t)(off >> (8 * i));
            q[(8 + i)] = (uint8_t)(sz >> (8 * i));
        }
        for (int i = 0; (i < 4); (i++))
            q[(16 + i)] = (uint8_t)(hc >> (8 * i));
        const uint32_t sc = arc_crc32(0, (start + 12), 20);
        for (int i = 0; (i < 4); (i++))
            start[(8 + i)] = (uint8_t)(sc >> (8 * i));
        if (start_out)
            memcpy(start_out, start, 32);
        if ((start_in && memcmp(start_in, start, 32)))
            e = ARC_EDATA; // 1 回目と違う（中身が変わった）
        else if ((((!start_in) && patch) && patch(out.u, 0, start, 32)))
            e = ARC_EIO;
    }
    arc_free(env, hb.p);
    arc_free(env, w.ent);
    arc_free(env, w.names);
    return e;
}
