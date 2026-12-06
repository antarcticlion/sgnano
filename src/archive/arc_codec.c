// 1 つの流しの圧縮・伸張（2026-11-17）。arc.h の決まりどおり、作業場は env->alloc から、静的な変数は持たない。
//   deflate / zlib / gzip = miniz の tdefl・tinfl、bzip2 = libbzip2、LZMA（単独の形）と xz = LZMA SDK
#include <string.h>
#include "arc.h"
#include "arc_int.h"
#include "miniz.h"
#include "bzlib.h"
#include "LzmaDec.h"
#include "LzmaEnc.h"
#include "Xz.h"
#include "XzEnc.h"

const char *arc_strerror(int e) {
    switch (e) {
    case ARC_OK:
        return "ok";
    case ARC_EIO:
        return "I/O error";
    case ARC_ENOMEM:
        return "not enough memory";
    case ARC_EDATA:
        return "data error (corrupt archive)";
    case ARC_EUNSUP:
        return "unsupported format or method";
    case ARC_ECANCEL:
        return "cancelled";
    case ARC_EINVAL:
        return "invalid argument";
    case ARC_ENOENT:
        return "no such entry";
    default:
        return "error";
    }
}

// ---- 作業場と進み具合 ----
void *arc_alloc(const arc_env_t *env, size_t n) {
    return ((n ? env->alloc(env->u, n) : NULL));
}
void arc_free(const arc_env_t *env, void *p) {
    if (p)
        env->free(env->u, p);
}
bool arc_tick(const arc_env_t *env, uint64_t in, uint64_t out) {
    return (((!env->tick) || env->tick(env->tu, in, out)));
}

// 読み手から n バイトちょうど（終わりなら少なく）読む
long arc_read_full(arc_in_t in, void *dst, size_t n) {
    size_t got = 0;
    while ((got < n)) {
        const long r = in.read(in.u, ((uint8_t *)dst + got), (n - got));
        if ((r < 0))
            return r;
        if ((r == 0))
            break;
        got += (size_t)r;
    }
    return (long)got;
}

// LZMA SDK の割り当て口（ISzAlloc の後ろに env を置く）
static void *sz_alloc(ISzAllocPtr p, size_t n) {
    szalloc_t *a = (szalloc_t *)(void *)p;
    if ((a->env->mem_limit && ((a->used + n) > a->env->mem_limit)))
        return NULL;
    size_t *b = (size_t *)arc_alloc(a->env, (n + 8u));
    if ((!b))
        return NULL;
    b[0] = n;
    a->used += n;
    if ((a->used > a->peak))
        a->peak = a->used;
    return (((uint8_t *)b + 8));
}
static void sz_free(ISzAllocPtr p, void *q) {
    if ((!q))
        return;
    szalloc_t *a = (szalloc_t *)(void *)p;
    size_t *b = (size_t *)(void *)((uint8_t *)q - 8);
    a->used -= b[0];
    arc_free(a->env, b);
}
void arc_szalloc_init(szalloc_t *a, const arc_env_t *env) {
    a->vt.Alloc = sz_alloc;
    a->vt.Free = sz_free;
    a->env = env;
    a->used = ((a->peak = 0));
}

#define IOBUF 16384u

// ---- そのまま ----
static int copy_stream(const arc_env_t *env, arc_in_t in, arc_out_t out) {
    uint8_t *b = (uint8_t *)arc_alloc(env, IOBUF);
    if ((!b))
        return ARC_ENOMEM;
    uint64_t done = 0;
    int e = ARC_OK;
    for (;;) {
        const long r = in.read(in.u, b, IOBUF);
        if ((r < 0)) {
            e = ARC_EIO;
            break;
        }
        if ((r == 0))
            break;
        if (out.write(out.u, b, (size_t)r)) {
            e = ARC_EIO;
            break;
        }
        done += (uint64_t)r;
        if ((!arc_tick(env, done, done))) {
            e = ARC_ECANCEL;
            break;
        }
    }
    arc_free(env, b);
    return e;
}

// ---- deflate / zlib / gzip の圧縮 ----
typedef struct {
    arc_out_t out;
    uint64_t n;
    int err;
    uint32_t crc;
} defl_put_t;
static mz_bool defl_put(const void *buf, int len, void *u) {
    defl_put_t *p = (defl_put_t *)u;
    if (p->out.write(p->out.u, buf, (size_t)len)) {
        p->err = ARC_EIO;
        return MZ_FALSE;
    }
    p->n += (uint64_t)len;
    return MZ_TRUE;
}
static int put_le32(arc_out_t out, uint32_t v) {
    const uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16),
                          (uint8_t)(v >> 24)};
    return ((out.write(out.u, b, 4) ? ARC_EIO : ARC_OK));
}
static int deflate_enc(arc_fmt_t fmt, int level, const arc_env_t *env,
                       arc_in_t in, arc_out_t out) {
    if ((env->mem_limit &&
         (env->mem_limit < (sizeof(tdefl_compressor) + IOBUF))))
        return ARC_ENOMEM;
    tdefl_compressor *d =
        (tdefl_compressor *)arc_alloc(env, sizeof(tdefl_compressor));
    uint8_t *b = (uint8_t *)arc_alloc(env, IOBUF);
    if (((!d) || (!b))) {
        arc_free(env, d);
        arc_free(env, b);
        return ARC_ENOMEM;
    }
    if ((fmt ==
         ARC_GZIP)) { // 頭: 名前なし・時刻なし（gzip -n と同じ）、OS = 255（不明）
        static const uint8_t h[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 255};
        if (out.write(out.u, h, sizeof h)) {
            arc_free(env, d);
            arc_free(env, b);
            return ARC_EIO;
        }
    }
    defl_put_t p = {out, 0, ARC_OK, 0};
    const mz_uint flags = tdefl_create_comp_flags_from_zip_params(
        ((level < 1) ? 1 : ((level > 9) ? 9 : level)),
        ((fmt == ARC_ZLIB) ? 15 : -15), MZ_DEFAULT_STRATEGY);
    tdefl_init(d, defl_put, (&p), (int)flags);
    uint64_t done = 0;
    int e = ARC_OK;
    uint32_t crc = 0, isz = 0;
    for (;;) {
        const long r = in.read(in.u, b, IOBUF);
        if ((r < 0)) {
            e = ARC_EIO;
            break;
        }
        if ((r > 0)) {
            crc = arc_crc32(crc, b, (size_t)r);
            isz += (uint32_t)r;
            done += (uint64_t)r;
        }
        const tdefl_status s = tdefl_compress_buffer(
            d, b, (size_t)r, (r ? TDEFL_NO_FLUSH : TDEFL_FINISH));
        if ((s < 0)) {
            e = ((p.err ? p.err : ARC_EIO));
            break;
        }
        if ((r == 0))
            break;
        if ((!arc_tick(env, done, p.n))) {
            e = ARC_ECANCEL;
            break;
        }
    }
    if (((!e) && (fmt == ARC_GZIP))) {
        e = put_le32(out, crc);
        if ((!e))
            e = put_le32(out, isz);
    }
    arc_free(env, d);
    arc_free(env, b);
    return e;
}

// ---- deflate / zlib / gzip の伸張 ----
// 入力は IOBUF ずつ読み、使い残しは前へ寄せる。gzip は頭を読み解き、終わりの CRC と大きさを確かめ、続くメンバーも伸張する
typedef struct {
    arc_in_t in;
    uint8_t *b;
    size_t pos, len;
    bool eof;
} inbuf_t;
static int ib_fill(
    inbuf_t *ib) { // 少なくとも 1 バイトあるようにする（終わりなら 0 を返す）
    if ((ib->pos < ib->len))
        return 1;
    if (ib->eof)
        return 0;
    const long r = ib->in.read(ib->in.u, ib->b, IOBUF);
    if ((r < 0))
        return ARC_EIO;
    ib->pos = 0;
    ib->len = (size_t)r;
    if ((r == 0)) {
        ib->eof = true;
        return 0;
    }
    return 1;
}
static int ib_byte(inbuf_t *ib) {
    const int f = ib_fill(ib);
    return (((f <= 0) ? ((f < 0) ? f : -100) : ib->b[(ib->pos++)]));
}                                     // -100 = 終わり
static int gzip_header(inbuf_t *ib) { // 1F 8B を読んだあと
    int v[8];
    for (int i = 0; (i < 8); (i++)) {
        v[i] = ib_byte(ib);
        if ((v[i] < 0))
            return ARC_EDATA;
    }
    if ((v[0] != 8))
        return ARC_EUNSUP;
    const int fl = v[1];
    if ((fl & 4)) {
        const int a = ib_byte(ib), c = ib_byte(ib);
        if (((a < 0) || (c < 0)))
            return ARC_EDATA;
        for (int n = (a | (c << 8)); (n > 0); (n--))
            if ((ib_byte(ib) < 0))
                return ARC_EDATA;
    }
    if ((fl & 8)) {
        int c;
        do
            c = ib_byte(ib);
        while ((c > 0));
        if ((c < 0))
            return ARC_EDATA;
    }
    if ((fl & 16)) {
        int c;
        do
            c = ib_byte(ib);
        while ((c > 0));
        if ((c < 0))
            return ARC_EDATA;
    }
    if ((fl & 2)) {
        if (((ib_byte(ib) < 0) || (ib_byte(ib) < 0)))
            return ARC_EDATA;
    }
    return ARC_OK;
}
static int inflate_one(const arc_env_t *env, tinfl_decompressor *d,
                       uint8_t *dict, inbuf_t *ib, arc_out_t out, bool zlib,
                       uint32_t *crc, uint64_t *osz, uint64_t *done_in) {
    tinfl_init(d);
    size_t dpos = 0;
    for (;;) {
        const int f = ib_fill(ib);
        if ((f < 0))
            return f;
        size_t in_n = ((ib->len - ib->pos)),
               out_n = ((TINFL_LZ_DICT_SIZE - dpos));
        const mz_uint32 fl = (((zlib ? TINFL_FLAG_PARSE_ZLIB_HEADER : 0) |
                               (ib->eof ? 0 : TINFL_FLAG_HAS_MORE_INPUT)));
        const tinfl_status s = tinfl_decompress(
            d, (ib->b + ib->pos), (&in_n), dict, (dict + dpos), (&out_n), fl);
        ib->pos += in_n;
        *done_in += in_n;
        if (out_n) {
            if (out.write(out.u, (dict + dpos), out_n))
                return ARC_EIO;
            *crc = arc_crc32((*crc), (dict + dpos), out_n);
            *osz += out_n;
            dpos = (((dpos + out_n) & (TINFL_LZ_DICT_SIZE - 1u)));
            if ((!arc_tick(env, (*done_in), (*osz))))
                return ARC_ECANCEL;
        }
        if ((s == TINFL_STATUS_DONE))
            return ARC_OK;
        if ((s < 0))
            return ARC_EDATA;
        if (((s == TINFL_STATUS_NEEDS_MORE_INPUT) && ib->eof))
            return ARC_EDATA;
    }
}
static int inflate_dec(arc_fmt_t fmt, const arc_env_t *env, arc_in_t in,
                       arc_out_t out) {
    tinfl_decompressor *d =
        (tinfl_decompressor *)arc_alloc(env, sizeof(tinfl_decompressor));
    uint8_t *dict = (uint8_t *)arc_alloc(env, TINFL_LZ_DICT_SIZE),
            *b = (uint8_t *)arc_alloc(env, IOBUF);
    int e = ARC_OK;
    if ((((!d) || (!dict)) || (!b))) {
        e = ARC_ENOMEM;
        goto out;
    }
    inbuf_t ib = {in, b, 0, 0, false};
    uint64_t done_in = 0;
    if ((fmt != ARC_GZIP)) {
        uint32_t crc = 0;
        uint64_t osz = 0;
        e = inflate_one(env, d, dict, (&ib), out, (fmt == ARC_ZLIB), (&crc),
                        (&osz), (&done_in));
        goto out;
    }
    for (unsigned member = 0;; (member++)) {
        const int a = ib_byte((&ib));
        if (((a == -100) && member))
            break; // 続くメンバーは無い
        const int c = ib_byte((&ib));
        if (((a != 0x1F) || (c != 0x8B))) {
            e = ((member ? ARC_OK : ARC_EDATA));
            break;
        } // 後ろの詰め物は gzip と同じく見ない
        if ((e = gzip_header((&ib))))
            break;
        uint32_t crc = 0;
        uint64_t osz = 0;
        if ((e = inflate_one(env, d, dict, (&ib), out, false, (&crc), (&osz),
                             (&done_in))))
            break;
        uint8_t t[8];
        for (int i = 0; (i < 8); (i++)) {
            const int v = ib_byte((&ib));
            if ((v < 0)) {
                e = ARC_EDATA;
                goto out;
            }
            t[i] = (uint8_t)v;
        }
        const uint32_t want = (((((uint32_t)t[0] | ((uint32_t)t[1] << 8)) |
                                 ((uint32_t)t[2] << 16)) |
                                ((uint32_t)t[3] << 24)));
        const uint32_t isz = (((((uint32_t)t[4] | ((uint32_t)t[5] << 8)) |
                                ((uint32_t)t[6] << 16)) |
                               ((uint32_t)t[7] << 24)));
        if (((want != crc) || (isz != (uint32_t)osz))) {
            e = ARC_EDATA;
            break;
        }
    }
out:
    arc_free(env, d);
    arc_free(env, dict);
    arc_free(env, b);
    return e;
}

// ---- bzip2 ----
// 作業場（libbzip2 の目安）: 圧縮 = 400KB + ブロック x 8、伸張 = 100KB + ブロック x 4（small の形なら x 2.5）
static void *bz_alloc(void *u, int n, int m) {
    return arc_alloc((const arc_env_t *)u, ((size_t)n * (size_t)m));
}
static void bz_free(void *u, void *p) {
    arc_free((const arc_env_t *)u, p);
}
static int bz_level(int level, size_t lim) {
    int bs = (((level < 1) ? 1 : ((level > 9) ? 9 : level)));
    while (((lim && (bs > 1)) &&
            ((((size_t)400000 + ((size_t)bs * 800000u)) + (2u * IOBUF)) > lim)))
        bs--;
    return (((lim && ((((size_t)400000 + ((size_t)bs * 800000u)) +
                       (2u * IOBUF)) > lim))
                 ? 0
                 : bs));
}
static int bzip2_enc(int level, const arc_env_t *env, arc_in_t in,
                     arc_out_t out) {
    const int bs = bz_level(level, env->mem_limit);
    if ((!bs))
        return ARC_ENOMEM;
    bz_stream z;
    memset((&z), 0, sizeof z);
    z.bzalloc = bz_alloc;
    z.bzfree = bz_free;
    z.opaque = (void *)env;
    uint8_t *ib = (uint8_t *)arc_alloc(env, IOBUF),
            *ob = (uint8_t *)arc_alloc(env, IOBUF);
    // ブロックの表は大きな連続した塊を 3 つ取る（ブロック 900k で 3.6MB・3.6MB・256KB）。合計が足りていても 1 つが取れないことが
    // あるので、取れなければブロックを小さくしてやり直す（2026-11-17、実機で単独の bzip2 が not enough memory になった）
    int b = bs, ir = BZ_MEM_ERROR;
    while ((((ib && ob) && (b >= 1)) &&
            ((ir = BZ2_bzCompressInit((&z), b, 0, 0)) == BZ_MEM_ERROR))) {
        memset((&z), 0, sizeof z);
        z.bzalloc = bz_alloc;
        z.bzfree = bz_free;
        z.opaque = (void *)env;
        b--;
    }
    if ((((!ib) || (!ob)) || (ir != BZ_OK))) {
        arc_free(env, ib);
        arc_free(env, ob);
        return ARC_ENOMEM;
    }
    int e = ARC_OK;
    bool eof = false;
    uint64_t in_done = 0, out_done = 0;
    for (;;) {
        if (((!z.avail_in) && (!eof))) {
            const long r = in.read(in.u, ib, IOBUF);
            if ((r < 0)) {
                e = ARC_EIO;
                break;
            }
            if ((r == 0))
                eof = true;
            z.next_in = (char *)ib;
            z.avail_in = (unsigned)r;
            in_done += (uint64_t)r;
        }
        z.next_out = (char *)ob;
        z.avail_out = IOBUF;
        const int s = BZ2_bzCompress((&z), (eof ? BZ_FINISH : BZ_RUN));
        if ((s < 0)) {
            e = ARC_EDATA;
            break;
        }
        const size_t n = ((IOBUF - z.avail_out));
        if ((n && out.write(out.u, ob, n))) {
            e = ARC_EIO;
            break;
        }
        out_done += n;
        if ((s == BZ_STREAM_END))
            break;
        if ((!arc_tick(env, in_done, out_done))) {
            e = ARC_ECANCEL;
            break;
        }
    }
    BZ2_bzCompressEnd((&z));
    arc_free(env, ib);
    arc_free(env, ob);
    return e;
}
static int bzip2_dec(const arc_env_t *env, arc_in_t in, arc_out_t out) {
    uint8_t *ib = (uint8_t *)arc_alloc(env, IOBUF),
            *ob = (uint8_t *)arc_alloc(env, IOBUF);
    if (((!ib) || (!ob))) {
        arc_free(env, ib);
        arc_free(env, ob);
        return ARC_ENOMEM;
    }
    long have = arc_read_full(
        in, ib,
        4); // 頭の 'BZh' + ブロックの大きさで small の形にするかを決める
    int e = ARC_OK;
    uint64_t in_done = (uint64_t)((have > 0) ? have : 0), out_done = 0;
    if (((((((have < 4) || (ib[0] != 'B')) || (ib[1] != 'Z')) ||
           (ib[2] != 'h')) ||
          (ib[3] < '1')) ||
         (ib[3] > '9'))) {
        arc_free(env, ib);
        arc_free(env, ob);
        return (((have < 0) ? ARC_EIO : ARC_EDATA));
    }
    bz_stream z;
    bool init = false;
    bool eof = false;
    size_t pend = 4; // ib の頭にまだ渡していないバイト
    for (unsigned member = 0;; (member++)) {
        memset((&z), 0, sizeof z);
        z.bzalloc = bz_alloc;
        z.bzfree = bz_free;
        z.opaque = (void *)env;
        const size_t need_full =
            (((100000u + (400000u * (size_t)(ib[3] - '0'))) + (2u * IOBUF)));
        const int small = ((
            (env->mem_limit && (need_full > (env->mem_limit / 2u)))
                ? 1
                : 0)); // 速い形は大きな塊を取るので、上限の半分を越えれば small
        if ((BZ2_bzDecompressInit((&z), 0, small) != BZ_OK)) {
            e = ARC_ENOMEM;
            break;
        }
        init = true;
        z.next_in = (char *)ib;
        z.avail_in = (unsigned)pend;
        int s = BZ_OK;
        for (;;) {
            if (((!z.avail_in) && (!eof))) {
                const long r = in.read(in.u, ib, IOBUF);
                if ((r < 0)) {
                    e = ARC_EIO;
                    break;
                }
                if ((r == 0))
                    eof = true;
                z.next_in = (char *)ib;
                z.avail_in = (unsigned)r;
                in_done += (uint64_t)r;
            }
            z.next_out = (char *)ob;
            z.avail_out = IOBUF;
            s = BZ2_bzDecompress((&z));
            if (((s != BZ_OK) && (s != BZ_STREAM_END))) {
                e = (((s == BZ_MEM_ERROR) ? ARC_ENOMEM : ARC_EDATA));
                break;
            }
            const size_t n = ((IOBUF - z.avail_out));
            if ((n && out.write(out.u, ob, n))) {
                e = ARC_EIO;
                break;
            }
            out_done += n;
            if ((s == BZ_STREAM_END))
                break;
            if ((((!z.avail_in) && eof) && (!n))) {
                e = ARC_EDATA;
                break;
            } // 途中で切れた
            if ((!arc_tick(env, in_done, out_done))) {
                e = ARC_ECANCEL;
                break;
            }
        }
        // 残りの入力を頭へ寄せ、続くメンバー（bzip2 を cat でつないだもの）があれば伸張する
        const size_t rest = z.avail_in;
        const char *rp = z.next_in;
        BZ2_bzDecompressEnd((&z));
        // cppcheck-suppress redundantAssignment ; break の経路では末尾の後片づけが init を見る
        init = false;
        if ((e || (s != BZ_STREAM_END)))
            break;
        memmove(ib, rp, rest);
        pend = rest;
        while (((pend < 4) && (!eof))) {
            const long r = in.read(in.u, (ib + pend), (4 - pend));
            if ((r < 0)) {
                e = ARC_EIO;
                break;
            }
            if ((r == 0))
                eof = true;
            pend += (size_t)r;
            in_done += (uint64_t)r;
        }
        if (((((((e || (pend < 4)) || (ib[0] != 'B')) || (ib[1] != 'Z')) ||
               (ib[2] != 'h')) ||
              (ib[3] < '1')) ||
             (ib[3] > '9')))
            break; // 後ろの詰め物は見ない
        (void)member;
    }
    if (init)
        BZ2_bzDecompressEnd((&z));
    arc_free(env, ib);
    arc_free(env, ob);
    return e;
}
void bz_internal_error(int code) {
    (void)code;
} // BZ_NO_STDIO の決まり。中は assert の失敗だけ（何もしない）

// ---- LZMA SDK の流しの口 ----
typedef struct {
    ISeqInStream vt;
    arc_in_t in;
    uint64_t n;
    int err;
} sz_in_t;
static SRes sz_read(ISeqInStreamPtr p, void *buf, size_t *size) {
    sz_in_t *s = (sz_in_t *)(void *)p;
    const long r = arc_read_full(s->in, buf, (*size));
    if ((r < 0)) {
        s->err = ARC_EIO;
        *size = 0;
        return SZ_ERROR_READ;
    }
    *size = (size_t)r;
    s->n += (uint64_t)r;
    return SZ_OK;
}
typedef struct {
    ISeqOutStream vt;
    arc_out_t out;
    uint64_t n;
    int err;
} sz_out_t;
static size_t sz_write(ISeqOutStreamPtr p, const void *buf, size_t size) {
    sz_out_t *s = (sz_out_t *)(void *)p;
    if (s->out.write(s->out.u, buf, size)) {
        s->err = ARC_EIO;
        return 0;
    }
    s->n += size;
    return size;
}
typedef struct {
    ICompressProgress vt;
    const arc_env_t *env;
    bool stopped;
} sz_prog_t;
static SRes sz_progress(ICompressProgressPtr p, UInt64 in, UInt64 out) {
    sz_prog_t *s = (sz_prog_t *)(void *)p;
    if ((!arc_tick(s->env, ((in == ((UInt64)(Int64)-1)) ? 0 : in),
                   ((out == ((UInt64)(Int64)-1)) ? 0 : out)))) {
        s->stopped = true;
        return SZ_ERROR_PROGRESS;
    }
    return SZ_OK;
}
static int sz_err(SRes r, const sz_in_t *i, const sz_out_t *o,
                  const sz_prog_t *g) {
    if ((r == SZ_OK))
        return ARC_OK;
    if ((g && g->stopped))
        return ARC_ECANCEL;
    if (((i && i->err) || (o && o->err)))
        return ARC_EIO;
    if ((r == SZ_ERROR_MEM))
        return ARC_ENOMEM;
    if ((r == SZ_ERROR_UNSUPPORTED))
        return ARC_EUNSUP;
    if (((r == SZ_ERROR_READ) || (r == SZ_ERROR_WRITE)))
        return ARC_EIO;
    return ARC_EDATA;
}

// LZMA の段と辞書を作業場に合わせて選ぶ。段ごとの辞書は 64KB〜8MB（LZMA SDK の既定より小さめ）。
// 作業場の見積もり（ホストで測った値に余裕を足したもの。2026-11-17）:
//   段 0〜4（hash chain）: max(辞書, 128KB) x 8 + 1MB、段 5〜9（bt4）: 辞書 x 12 + 1.2MB。xz は LZMA2 の取り置きの窓で +0.5MB
//   （LZMA2 の塊の上限を 256KB にして組むので。third_party/lzma/UPSTREAM.md）
// 入らなければ段を 1 つずつ下げ、段 0 でも入らなければ辞書を 4KB まで半分にしていく。それでも入らなければ 0
static uint32_t lzma_dict(int level) {
    static const uint8_t lg[10] = {16, 18, 19, 20, 21, 22, 22, 23, 23, 23};
    return ((1u << lg[((level < 0) ? 0 : ((level > 9) ? 9 : level))]));
}
size_t arc_lzma_enc_mem(int level, uint32_t dict, bool xz) {
    size_t m =
        (((level >= 5)
              ? (((size_t)dict * 12u) + (1228800u))
              : (((size_t)((dict > (1u << 17)) ? dict : (1u << 17)) * 8u) +
                 (1u << 20))));
    return (((m + (xz ? 524288u : 0u)) + (2u * IOBUF)));
}
// 一番大きな塊（一致探しの表 = ハッシュ + 鎖）の見積もり: 合計から窓（辞書）と小さな表の分を引いたもの（ホストで測った値: 段 0 で 1.5MB）
static size_t lzma_block(int level, uint32_t dict) {
    const size_t t = arc_lzma_enc_mem(level, dict, false);
    const size_t w = (((size_t)dict + 460000u));
    return (((t > w) ? (t - w) : 0));
}
int arc_lzma_choose2(int level, size_t lim, size_t blk, bool xz,
                     uint32_t *dict) {
    if ((level < 0))
        level = 0;
    if ((level > 9))
        level = 9;
#define LZ_FITS(l, d)                                                          \
    ((!lim || arc_lzma_enc_mem(l, d, xz) <= lim) &&                            \
     (!blk || lzma_block(l, d) <= blk))
    for (int l = level; (l >= 0); (l--)) {
        const uint32_t d = lzma_dict(l);
        if (LZ_FITS(l, d)) {
            *dict = d;
            return l;
        }
    }
    for (uint32_t d = (lzma_dict(0) >> 1); (d >= 4096u); (d >>= 1))
        if (LZ_FITS(0, d)) {
            *dict = d;
            return 0;
        }
#undef LZ_FITS
    return -1;
}
int arc_lzma_choose(int level, size_t lim, bool xz, uint32_t *dict) {
    return arc_lzma_choose2(level, lim, 0, xz, dict);
}
void arc_lzma_props(CLzmaEncProps *pr, int level, uint32_t dict) {
    LzmaEncProps_Init(pr);
    pr->level = (((level < 0) ? 0 : ((level > 9) ? 9 : level)));
    pr->dictSize = dict;
    pr->numThreads = 1;
    LzmaEncProps_Normalize(pr);
}
static int lzma_enc(int level, const arc_env_t *env, arc_in_t in,
                    arc_out_t out) {
    uint32_t dict;
    if (((level = arc_lzma_choose2(level, env->mem_limit, env->max_block, false,
                                   (&dict))) < 0))
        return ARC_ENOMEM;
    szalloc_t al;
    arc_szalloc_init((&al), env);
    CLzmaEncHandle h = LzmaEnc_Create((&al.vt));
    if ((!h))
        return ARC_ENOMEM;
    CLzmaEncProps pr;
    arc_lzma_props((&pr), level, dict);
    pr.writeEndMark =
        1; // 大きさを前もって書かない（流しなので）。頭の大きさは -1
    int e = ARC_OK;
    if ((LzmaEnc_SetProps(h, (&pr)) != SZ_OK))
        e = ARC_EINVAL;
    uint8_t hd[13];
    SizeT hn = LZMA_PROPS_SIZE;
    if (((!e) && (LzmaEnc_WriteProperties(h, hd, (&hn)) != SZ_OK)))
        e = ARC_EINVAL;
    if ((!e)) {
        memset((hd + 5), 0xFF, 8);
        if (out.write(out.u, hd, 13))
            e = ARC_EIO;
    }
    if ((!e)) {
        sz_in_t si = {{sz_read}, in, 0, 0};
        sz_out_t so = {{sz_write}, out, 0, 0};
        sz_prog_t pg = {{sz_progress}, env, false};
        e = sz_err(
            LzmaEnc_Encode(h, (&so.vt), (&si.vt), (&pg.vt), (&al.vt), (&al.vt)),
            (&si), (&so), (&pg));
    }
    LzmaEnc_Destroy(h, (&al.vt), (&al.vt));
    return e;
}
// LZMA の生の流しを圧縮する（ZIP の方式 14・7z）。props に 5 バイトの性質を返す（書くのは呼び手）。eos = 終わりの印を付ける
int arc_lzma_raw_enc(const arc_env_t *env, int level, arc_in_t in,
                     arc_out_t out, uint8_t props[5], bool eos, uint64_t *in_n,
                     int (*props_cb)(void *u, const uint8_t props[5]),
                     void *pu) {
    uint32_t dict;
    if (((level = arc_lzma_choose2(level, env->mem_limit, env->max_block, false,
                                   (&dict))) < 0))
        return ARC_ENOMEM;
    szalloc_t al;
    arc_szalloc_init((&al), env);
    CLzmaEncHandle h = LzmaEnc_Create((&al.vt));
    if ((!h))
        return ARC_ENOMEM;
    CLzmaEncProps pr;
    arc_lzma_props((&pr), level, dict);
    pr.writeEndMark = ((eos ? 1u : 0u));
    int e = (((LzmaEnc_SetProps(h, (&pr)) == SZ_OK) ? ARC_OK : ARC_EINVAL));
    SizeT pn = LZMA_PROPS_SIZE;
    if (((!e) && (LzmaEnc_WriteProperties(h, props, (&pn)) != SZ_OK)))
        e = ARC_EINVAL;
    if (((!e) && props_cb))
        e = props_cb(pu, props);
    if ((!e)) {
        sz_in_t si = {{sz_read}, in, 0, 0};
        sz_out_t so = {{sz_write}, out, 0, 0};
        sz_prog_t pg = {{sz_progress}, env, false};
        e = sz_err(
            LzmaEnc_Encode(h, (&so.vt), (&si.vt), (&pg.vt), (&al.vt), (&al.vt)),
            (&si), (&so), (&pg));
        if (in_n)
            *in_n = si.n;
    }
    LzmaEnc_Destroy(h, (&al.vt), (&al.vt));
    return e;
}
// LZMA の生の流しを伸張する（.lzma・ZIP の方式 14・7z の流しで共通）。total は伸張後の大きさ（分からなければ UINT64_MAX、終わりの印で終わる）
int arc_lzma_raw_dec(const arc_env_t *env, const uint8_t props[5],
                     uint64_t total, arc_in_t in, arc_out_t out,
                     uint32_t *crc_out) {
    szalloc_t al;
    arc_szalloc_init((&al), env);
    CLzmaDec d;
    LzmaDec_CONSTRUCT((&d));
    // 伸張後の大きさが分かっていれば、辞書はそれより大きくなくてよい（それより遠くを指す一致は無い）。
    // PC で作った辞書 16MB の書庫でも、中身が小さければ PSRAM に入る
    uint8_t pr[5];
    memcpy(pr, props, 5);
    {
        uint32_t ds = (((((uint32_t)pr[1] | ((uint32_t)pr[2] << 8)) |
                         ((uint32_t)pr[3] << 16)) |
                        ((uint32_t)pr[4] << 24)));
        if (((total != UINT64_MAX) && ((uint64_t)ds > total))) {
            ds = (((total < 4096u) ? 4096u : (uint32_t)total));
            pr[1] = (uint8_t)ds;
            pr[2] = (uint8_t)(ds >> 8);
            pr[3] = (uint8_t)(ds >> 16);
            pr[4] = (uint8_t)(ds >> 24);
        }
    }
    const SRes ar = LzmaDec_Allocate((&d), pr, LZMA_PROPS_SIZE, (&al.vt));
    if ((ar != SZ_OK))
        return (((ar == SZ_ERROR_MEM) ? ARC_ENOMEM : ARC_EUNSUP));
    uint8_t *ib = (uint8_t *)arc_alloc(env, IOBUF),
            *ob = (uint8_t *)arc_alloc(env, IOBUF);
    int e = ARC_OK;
    if (((!ib) || (!ob))) {
        e = ARC_ENOMEM;
        goto out;
    }
    LzmaDec_Init((&d));
    size_t ipos = 0, ilen = 0;
    bool eof = false;
    uint64_t left = total, in_done = 0, out_done = 0;
    uint32_t crc = 0;
    for (;;) {
        if (((ipos == ilen) && (!eof))) {
            const long r = in.read(in.u, ib, IOBUF);
            if ((r < 0)) {
                e = ARC_EIO;
                break;
            }
            if ((r == 0))
                eof = true;
            ipos = 0;
            ilen = (size_t)r;
            in_done += (uint64_t)r;
        }
        SizeT on = IOBUF, inn = ((ilen - ipos));
        if (((total != UINT64_MAX) && (left < on)))
            on = (SizeT)left;
        ELzmaStatus st;
        const SRes r = LzmaDec_DecodeToBuf(
            (&d), ob, (&on), (ib + ipos), (&inn),
            (((total != UINT64_MAX) && (left == on)) ? LZMA_FINISH_END
                                                     : LZMA_FINISH_ANY),
            (&st));
        ipos += inn;
        if (on) {
            if (out.write(out.u, ob, on)) {
                e = ARC_EIO;
                break;
            }
            if (crc_out)
                crc = arc_crc32(crc, ob, on);
            out_done += on;
            if ((total != UINT64_MAX))
                left -= on;
        }
        if ((r != SZ_OK)) {
            e = ARC_EDATA;
            break;
        }
        if ((st == LZMA_STATUS_FINISHED_WITH_MARK))
            break;
        if (((total != UINT64_MAX) && (left == 0)))
            break;
        if ((((!on) && (!inn)) && eof)) {
            e = ARC_EDATA;
            break;
        } // 途中で切れた
        if ((!arc_tick(env, in_done, out_done))) {
            e = ARC_ECANCEL;
            break;
        }
    }
    if (crc_out)
        *crc_out = crc;
out:
    LzmaDec_Free((&d), (&al.vt));
    arc_free(env, ib);
    arc_free(env, ob);
    return e;
}
static int lzma_dec(const arc_env_t *env, arc_in_t in, arc_out_t out) {
    uint8_t hd[13];
    const long r = arc_read_full(in, hd, 13);
    if ((r < 0))
        return ARC_EIO;
    if ((r < 13))
        return ARC_EDATA;
    uint64_t total = 0;
    for (int i = 0; (i < 8); (i++))
        total |= (((uint64_t)hd[(5 + i)] << (8 * i)));
    return arc_lzma_raw_dec(env, hd, total, in, out, NULL);
}

// ---- xz ----
static int xz_enc(int level, const arc_env_t *env, arc_in_t in, arc_out_t out) {
    uint32_t dict;
    if (((level = arc_lzma_choose2(level, env->mem_limit, env->max_block, true,
                                   (&dict))) < 0))
        return ARC_ENOMEM;
    szalloc_t al;
    arc_szalloc_init((&al), env);
    CXzEncHandle h = XzEnc_Create((&al.vt), (&al.vt));
    if ((!h))
        return ARC_ENOMEM;
    CXzProps xp;
    XzProps_Init((&xp));
    Lzma2EncProps_Init((&xp.lzma2Props));
    arc_lzma_props((&xp.lzma2Props.lzmaProps), level, dict);
    xp.lzma2Props.numTotalThreads = 1;
    xp.lzma2Props.numBlockThreads_Max = 1;
    xp.lzma2Props.numBlockThreads_Reduced = 1;
    xp.lzma2Props.blockSize = LZMA2_ENC_PROPS_BLOCK_SIZE_SOLID;
    xp.numTotalThreads = 1;
    xp.numBlockThreads_Max = 1;
    xp.numBlockThreads_Reduced = 1;
    xp.blockSize =
        XZ_PROPS_BLOCK_SIZE_SOLID; // 1 ブロックを流しで（ブロックごとに入力を貯めない）
    xp.checkId = XZ_CHECK_CRC64;
    int e = (((XzEnc_SetProps(h, (&xp)) == SZ_OK) ? ARC_OK : ARC_EINVAL));
    if ((!e)) {
        sz_in_t si = {{sz_read}, in, 0, 0};
        sz_out_t so = {{sz_write}, out, 0, 0};
        sz_prog_t pg = {{sz_progress}, env, false};
        e = sz_err(XzEnc_Encode(h, (&so.vt), (&si.vt), (&pg.vt)), (&si), (&so),
                   (&pg));
    }
    XzEnc_Destroy(h);
    return e;
}
static int xz_dec(const arc_env_t *env, arc_in_t in, arc_out_t out) {
    szalloc_t al;
    arc_szalloc_init((&al), env);
    CXzUnpacker x;
    XzUnpacker_Construct((&x), (&al.vt));
    uint8_t *ib = (uint8_t *)arc_alloc(env, IOBUF),
            *ob = (uint8_t *)arc_alloc(env, IOBUF);
    int e = ARC_OK;
    if (((!ib) || (!ob))) {
        e = ARC_ENOMEM;
        goto out;
    }
    XzUnpacker_Init((&x));
    size_t ipos = 0, ilen = 0;
    bool eof = false;
    uint64_t in_done = 0, out_done = 0;
    for (;;) {
        if (((ipos == ilen) && (!eof))) {
            const long r = in.read(in.u, ib, IOBUF);
            if ((r < 0)) {
                e = ARC_EIO;
                break;
            }
            if ((r == 0))
                eof = true;
            ipos = 0;
            ilen = (size_t)r;
            in_done += (uint64_t)r;
        }
        SizeT on = IOBUF, inn = ((ilen - ipos));
        ECoderStatus st;
        const SRes r = XzUnpacker_Code((&x), ob, (&on), (ib + ipos), (&inn),
                                       (eof && ((ipos + inn) == ilen)),
                                       CODER_FINISH_ANY, (&st));
        ipos += inn;
        if (on) {
            if (out.write(out.u, ob, on)) {
                e = ARC_EIO;
                break;
            }
            out_done += on;
        }
        if ((r != SZ_OK)) {
            e = ((
                (r == SZ_ERROR_MEM)
                    ? ARC_ENOMEM
                    : ((r == SZ_ERROR_UNSUPPORTED) ? ARC_EUNSUP : ARC_EDATA)));
            break;
        }
        if (((eof && (ipos == ilen)) && (!on))) {
            if ((!XzUnpacker_IsStreamWasFinished((&x))))
                e = ARC_EDATA;
            break;
        }
        if ((!arc_tick(env, in_done, out_done))) {
            e = ARC_ECANCEL;
            break;
        }
    }
out:
    XzUnpacker_Free((&x));
    arc_free(env, ib);
    arc_free(env, ob);
    return e;
}

// ---- 入口 ----
int arc_compress(arc_fmt_t fmt, int level, const arc_env_t *env, arc_in_t in,
                 arc_out_t out) {
    switch (fmt) {
    case ARC_STORE:
        return copy_stream(env, in, out);
    case ARC_DEFLATE:
    case ARC_ZLIB:
    case ARC_GZIP:
        return deflate_enc(fmt, level, env, in, out);
    case ARC_BZIP2:
        return bzip2_enc(level, env, in, out);
    case ARC_LZMA:
        return lzma_enc(level, env, in, out);
    case ARC_XZ:
        return xz_enc(level, env, in, out);
    default:
        return ARC_EINVAL;
    }
}
int arc_decompress(arc_fmt_t fmt, const arc_env_t *env, arc_in_t in,
                   arc_out_t out) {
    switch (fmt) {
    case ARC_STORE:
        return copy_stream(env, in, out);
    case ARC_DEFLATE:
    case ARC_ZLIB:
    case ARC_GZIP:
        return inflate_dec(fmt, env, in, out);
    case ARC_BZIP2:
        return bzip2_dec(env, in, out);
    case ARC_LZMA:
        return lzma_dec(env, in, out);
    case ARC_XZ:
        return xz_dec(env, in, out);
    default:
        return ARC_EINVAL;
    }
}
size_t arc_mem_compress(arc_fmt_t fmt, int level, size_t lim) {
    switch (fmt) {
    case ARC_STORE:
        return IOBUF;
    case ARC_DEFLATE:
    case ARC_ZLIB:
    case ARC_GZIP:
        return ((sizeof(tdefl_compressor) + IOBUF));
    case ARC_BZIP2: {
        const int bs = bz_level(level, lim);
        return ((bs ? (((size_t)400000 + ((size_t)bs * 800000u)) + (2u * IOBUF))
                    : 0));
    }
    case ARC_LZMA:
    case ARC_XZ: {
        uint32_t d;
        const int l = arc_lzma_choose(level, lim, (fmt == ARC_XZ), (&d));
        return (((l < 0) ? 0 : arc_lzma_enc_mem(l, d, (fmt == ARC_XZ))));
    } // 見積もり（max_block は呼び手が別に）
    default:
        return 0;
    }
}

int arc_detect(const uint8_t *h, size_t n) {
    if ((((n >= 2) && (h[0] == 0x1F)) && (h[1] == 0x8B)))
        return ARC_GZIP;
    if (((((((n >= 4) && (h[0] == 'B')) && (h[1] == 'Z')) && (h[2] == 'h')) &&
          (h[3] >= '1')) &&
         (h[3] <= '9')))
        return ARC_BZIP2;
    if (n >= 6 && !memcmp(h,
                          "\xFD"
                          "7zXZ\0",
                          6))
        return ARC_XZ;
    if (((n >= 6) && (!memcmp(h, "7z\xBC\xAF\x27\x1C", 6))))
        return ARC_KIND_7Z;
    if (((((n >= 4) && (h[0] == 'P')) && (h[1] == 'K')) &&
         (((h[2] == 3) && (h[3] == 4)) || ((h[2] == 5) && (h[3] == 6)))))
        return ARC_KIND_ZIP;
    if (((n >= 263) && (!memcmp((h + 257), "ustar", 5))))
        return ARC_KIND_TAR;
    if ((((n >= 2) && (h[0] == 0x78)) &&
         ((((h[1] == 0x01) || (h[1] == 0x5E)) || (h[1] == 0x9C)) ||
          (h[1] == 0xDA))))
        return ARC_ZLIB;
    if (((((n >= 13) && (h[0] < 225)) && (h[1] == 0)) &&
         ((h[4] & 0x80) ==
          0))) { // LZMA の単独の形: 性質のバイトと辞書の大きさの見当
        const uint32_t d = (((((uint32_t)h[2] << 8) | ((uint32_t)h[3] << 16)) |
                             ((uint32_t)h[4] << 24)));
        if (((d >= (1u << 12)) && ((d & (d - 1u)) == 0)))
            return ARC_LZMA;
    }
    return -1;
}
static bool ends_with(const char *s, const char *t) {
    const size_t a = strlen(s), b = strlen(t);
    if ((b > a))
        return false;
    for (size_t i = 0; (i < b); (i++)) {
        char c = s[((a - b) + i)];
        if (((c >= 'A') && (c <= 'Z')))
            c = (char)(c + 32);
        if ((c != t[i]))
            return false;
    }
    return true;
}
int arc_detect_name(const char *name, bool *tar) {
    static const struct {
        const char *ext;
        int kind;
        bool tar;
    } T[] = {
        {".tar.gz", ARC_GZIP, true},   {".tgz", ARC_GZIP, true},
        {".tar.bz2", ARC_BZIP2, true}, {".tbz", ARC_BZIP2, true},
        {".tbz2", ARC_BZIP2, true},    {".tar.xz", ARC_XZ, true},
        {".txz", ARC_XZ, true},        {".tar.lzma", ARC_LZMA, true},
        {".tlz", ARC_LZMA, true},      {".gz", ARC_GZIP, false},
        {".bz2", ARC_BZIP2, false},    {".xz", ARC_XZ, false},
        {".lzma", ARC_LZMA, false},    {".zip", ARC_KIND_ZIP, false},
        {".7z", ARC_KIND_7Z, false},   {".tar", ARC_KIND_TAR, false},
    };
    for (unsigned i = 0; (i < (sizeof T / sizeof T[0])); (i++))
        if (ends_with(name, T[i].ext)) {
            if (tar)
                *tar = T[i].tar;
            return T[i].kind;
        }
    if (tar)
        *tar = false;
    return -1;
}

// ---- メモリどうし ----
typedef struct {
    const uint8_t *p;
    size_t n, pos;
} mem_in_t;
static long mem_read(void *u, void *dst, size_t n) {
    mem_in_t *m = (mem_in_t *)u;
    if ((n > (m->n - m->pos)))
        n = ((m->n - m->pos));
    memcpy(dst, (m->p + m->pos), n);
    m->pos += n;
    return (long)n;
}
typedef struct {
    uint8_t *p;
    size_t cap, n;
} mem_out_t;
static int mem_write(void *u, const void *src, size_t n) {
    mem_out_t *m = (mem_out_t *)u;
    if ((n > (m->cap - m->n)))
        return -1;
    memcpy((m->p + m->n), src, n);
    m->n += n;
    return 0;
}
static int mem_run(bool comp, arc_fmt_t fmt, int level, const arc_env_t *env,
                   const void *src, size_t n, void *dst, size_t cap,
                   size_t *dst_len) {
    mem_in_t mi = {(const uint8_t *)src, n, 0};
    mem_out_t mo = {(uint8_t *)dst, cap, 0};
    const arc_in_t in = {mem_read, (&mi)};
    const arc_out_t out = {mem_write, (&mo)};
    int e = ((comp ? arc_compress(fmt, level, env, in, out)
                   : arc_decompress(fmt, env, in, out)));
    if ((e == ARC_EIO))
        e = ARC_EINVAL; // 入らなかった
    if (dst_len)
        *dst_len = mo.n;
    return e;
}
int arc_compress_mem(arc_fmt_t fmt, int level, const arc_env_t *env,
                     const void *src, size_t n, void *dst, size_t cap,
                     size_t *dst_len) {
    return mem_run(true, fmt, level, env, src, n, dst, cap, dst_len);
}
int arc_decompress_mem(arc_fmt_t fmt, const arc_env_t *env, const void *src,
                       size_t n, void *dst, size_t cap, size_t *dst_len) {
    return mem_run(false, fmt, 0, env, src, n, dst, cap, dst_len);
}
