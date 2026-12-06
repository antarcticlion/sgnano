// tar（2026-11-17）。ustar を読み書きする。長い名前は、読むとき GNU の ././@LongLink（'L'）と pax（'x' の path=・size=・mtime=）、
// 書くとき 100 バイトに入らなければ（ustar の prefix に分けても入らなければ）pax。ファイルとフォルダのほかの種類（リンクなど）は読み飛ばす。
#include <string.h>
#include "arc_int.h"

#define BLK 512u
#define LONG_MAX_NAME (ARC_NAME_MAX - 1u)

static uint64_t oct(const uint8_t *p, unsigned n) {
    if ((p[0] & 0x80)) { // GNU の 256 進（大きな数）
        uint64_t v = ((p[0] & 0x7Fu));
        for (unsigned i = 1; (i < n); (i++))
            v = (((v << 8) | p[i]));
        return v;
    }
    uint64_t v = 0;
    unsigned i = 0;
    while (((i < n) && ((p[i] == ' ') || (p[i] == 0))))
        i++;
    for (; (((i < n) && (p[i] >= '0')) && (p[i] <= '7')); (i++))
        v = (((v * 8u) + (uint64_t)(p[i] - '0')));
    return v;
}
static void clean_name(char *s) { // 頭の "./" と "/"、終わりの "/" を落とす
    char *p = s;
    for (;;) {
        if (((p[0] == '.') && (p[1] == '/')))
            p += 2;
        else if ((p[0] == '/'))
            p++;
        else
            break;
    }
    if ((p != s))
        memmove(s, p, (strlen(p) + 1));
    size_t n = strlen(s);
    while ((n && (s[(n - 1)] == '/')))
        s[(--n)] = 0;
}

// ---- 読み解き ----
struct arc_tar_reader {
    const arc_env_t *env;
    arc_tar_entry_fn on_entry;
    arc_tar_end_fn on_end;
    void *u;
    uint8_t hdr[BLK];
    unsigned hn;                  // 頭のブロックを集める
    uint64_t data_left, pad_left; // 中身の残り・詰め物の残り
    int mode;  // 0 = 頭、1 = 中身、2 = 長い名前、3 = pax、9 = 終わった
    bool want; // 中身を書き手へ流す
    arc_out_t dout;
    arc_entry_t e;
    char longname[ARC_NAME_MAX];
    unsigned ln;
    bool have_long; // 'L' か pax の path
    uint64_t pax_size;
    bool have_pax_size;
    uint32_t pax_mtime;
    bool have_pax_mtime;
    char pax[2048];
    unsigned pn; // pax の頭（入りきらない分は見ない）
    unsigned zero_blocks;
    int err;
};
arc_tar_reader_t *arc_tar_reader_new(const arc_env_t *env,
                                     arc_tar_entry_fn on_entry,
                                     arc_tar_end_fn on_end, void *u) {
    arc_tar_reader_t *r = (arc_tar_reader_t *)arc_alloc(env, sizeof *r);
    if ((!r))
        return NULL;
    memset(r, 0, sizeof *r);
    r->env = env;
    r->on_entry = on_entry;
    r->on_end = on_end;
    r->u = u;
    return r;
}
void arc_tar_reader_free(arc_tar_reader_t *r) {
    if (r)
        arc_free(r->env, r);
}

static void pax_parse(arc_tar_reader_t *r) { // "len key=value\n" の並び
    unsigned i = 0;
    while ((i < r->pn)) {
        unsigned len = 0, j = i;
        while ((((j < r->pn) && (r->pax[j] >= '0')) && (r->pax[j] <= '9')))
            len = (((len * 10u) + (unsigned)(r->pax[(j++)] - '0')));
        if (((((!len) || ((i + len) > r->pn)) || (j >= r->pn)) ||
             (r->pax[j] != ' ')))
            break;
        const char *k = (((r->pax + j) + 1)),
                   *end = ((((r->pax + i) + len) - 1)); // end は '\n'
        const char *eq = memchr(k, '=', (size_t)(end - k));
        if (eq) {
            const size_t kl = (size_t)(eq - k), vl = (size_t)((end - eq) - 1);
            if ((((kl == 4) && (!memcmp(k, "path", 4))) &&
                 (vl < sizeof r->longname))) {
                memcpy(r->longname, (eq + 1), vl);
                r->longname[vl] = 0;
                r->have_long = true;
            } else if (((kl == 4) && (!memcmp(k, "size", 4)))) {
                uint64_t v = 0;
                for (size_t q = 0; (q < vl); (q++))
                    v = (((v * 10u) + (uint64_t)(eq[(1 + q)] - '0')));
                r->pax_size = v;
                r->have_pax_size = true;
            } else if (((kl == 5) && (!memcmp(k, "mtime", 5)))) {
                uint64_t v = 0;
                for (size_t q = 0; ((q < vl) && (eq[(1 + q)] != '.')); (q++))
                    v = (((v * 10u) + (uint64_t)(eq[(1 + q)] - '0')));
                r->pax_mtime = (uint32_t)v;
                r->have_pax_mtime = true;
            }
        }
        i += len;
    }
}
static int header_done(arc_tar_reader_t *r) {
    const uint8_t *h = r->hdr;
    bool zero = true;
    for (unsigned i = 0; (i < BLK); (i++))
        if (h[i]) {
            zero = false;
            break;
        }
    if (zero) {
        if (((++r->zero_blocks) >= 2))
            r->mode = 9;
        return ARC_OK;
    }
    r->zero_blocks = 0;
    unsigned sum = 0;
    for (unsigned i = 0; (i < BLK); (i++))
        sum += ((((i >= 148) && (i < 156)) ? ' ' : h[i]));
    if ((sum != (unsigned)oct((h + 148), 8)))
        return ARC_EDATA;
    const char t = (char)h[156];
    const uint64_t size = ((((r->have_pax_size && (t != 'x')) && (t != 'L'))
                                ? r->pax_size
                                : oct((h + 124), 12)));
    r->data_left = size;
    r->pad_left = (((BLK - (unsigned)(size % BLK)) % BLK));
    if ((t == 'L')) {
        r->mode = 2;
        r->ln = 0;
        return ARC_OK;
    }
    if ((t == 'x')) {
        r->mode = 3;
        r->pn = 0;
        return ARC_OK;
    }
    if (((t == 'g') || (t == 'K'))) {
        r->mode = 1;
        r->want = false;
        return ARC_OK;
    } // 全体の pax・長いリンク先は見ない
    arc_entry_t *e = (&r->e);
    memset(e, 0, sizeof *e);
    if (r->have_long) {
        memcpy(e->name, r->longname, sizeof e->name);
        e->name[(sizeof e->name - 1)] = 0;
    } else {
        char nm[101];
        memcpy(nm, h, 100);
        nm[100] = 0;
        if (((!memcmp((h + 257), "ustar", 5)) && h[345])) {
            char pf[156];
            memcpy(pf, (h + 345), 155);
            pf[155] = 0;
            const size_t a = strlen(pf);
            if ((((a + 1) + strlen(nm)) < sizeof e->name)) {
                memcpy(e->name, pf, a);
                e->name[a] = '/';
                strcpy(((e->name + a) + 1), nm);
            }
        } else
            strcpy(e->name, nm);
    }
    clean_name(e->name);
    e->mtime =
        ((r->have_pax_mtime ? r->pax_mtime : (uint32_t)oct((h + 136), 12)));
    const uint64_t mode = oct((h + 100), 8);
    e->attr = (((mode & 0222u) ? 0 : 1)); // 書けない印 = 読み出し専用
    e->is_dir = ((t == '5'));
    e->size = ((e->is_dir ? 0 : size));
    e->csize = e->size;
    e->method = (uint16_t)(uint8_t)t;
    r->have_long = ((r->have_pax_size = ((r->have_pax_mtime = false))));
    r->mode = 1;
    r->want = false;
    if ((((((t == '0') || (t == 0)) || (t == '7')) || (t == '5')) &&
         e->name[0])) {
        r->dout.write = NULL;
        const int a = r->on_entry(r->u, e, (&r->dout));
        if ((a < 0))
            return a;
        r->want = (((!e->is_dir) && (r->dout.write != NULL)));
    }
    if (e->is_dir) {
        r->pad_left += r->data_left;
        r->data_left = 0;
    } // フォルダの中身（ふつうは 0）は読み飛ばす
    if ((((r->data_left == 0) && r->want) && r->on_end)) {
        const int a = r->on_end(r->u, e);
        if ((a < 0))
            return a;
    }
    return ARC_OK;
}
static int tar_feed(void *u, const void *src, size_t n) {
    arc_tar_reader_t *r = (arc_tar_reader_t *)u;
    const uint8_t *p = (const uint8_t *)src;
    if (r->err)
        return r->err;
    while (n) {
        if ((r->mode == 9))
            return ARC_OK; // 終わりの後ろは見ない
        if (((r->data_left == 0) && r->pad_left)) {
            const size_t k = (((n < r->pad_left) ? n : (size_t)r->pad_left));
            r->pad_left -= k;
            p += k;
            n -= k;
            if ((!r->pad_left))
                r->mode = 0;
            continue;
        }
        if ((r->mode == 0)) {
            const size_t k = (((n < (BLK - r->hn)) ? n : (BLK - r->hn)));
            memcpy((r->hdr + r->hn), p, k);
            r->hn += (unsigned)k;
            p += k;
            n -= k;
            if ((r->hn == BLK)) {
                r->hn = 0;
                const int e = header_done(r);
                if (e) {
                    r->err = e;
                    return e;
                }
                if ((((r->mode == 1) && (!r->data_left)) && (!r->pad_left)))
                    r->mode = 0;
            }
            continue;
        }
        const size_t k = (((n < r->data_left) ? n : (size_t)r->data_left));
        if ((r->mode == 2)) {
            for (size_t i = 0; (i < k); (i++))
                if ((r->ln < LONG_MAX_NAME))
                    r->longname[(r->ln++)] = (char)p[i];
        } else if ((r->mode == 3)) {
            for (size_t i = 0; (i < k); (i++))
                if ((r->pn < sizeof r->pax))
                    r->pax[(r->pn++)] = (char)p[i];
        } else if (r->want) {
            if (r->dout.write(r->dout.u, p, k)) {
                r->err = ARC_EIO;
                return ARC_EIO;
            }
        }
        r->data_left -= k;
        p += k;
        n -= k;
        if ((r->data_left == 0)) {
            if ((r->mode == 2)) {
                r->longname[r->ln] = 0;
                r->have_long = true;
            } else if ((r->mode == 3))
                pax_parse(r);
            else if ((r->want && r->on_end)) {
                const int a = r->on_end(r->u, (&r->e));
                if ((a < 0)) {
                    r->err = a;
                    return a;
                }
            }
            r->want = false;
            r->mode = ((r->pad_left ? 1 : 0));
        }
    }
    return ARC_OK;
}
arc_out_t arc_tar_reader_out(arc_tar_reader_t *r) {
    arc_out_t o = {tar_feed, r};
    return o;
}
int arc_tar_reader_finish(arc_tar_reader_t *r) {
    if (r->err)
        return r->err;
    if (((r->mode == 9) ||
         (((r->mode == 0) && (r->hn == 0)) && (r->data_left == 0))))
        return ARC_OK; // 終わりの 2 ブロックが無くても、項目の切れ目なら許す
    return ARC_EDATA;
}

// ---- 作り手（読み手として tar の流しを出す） ----
struct arc_tar_writer {
    const arc_env_t *env;
    arc_tar_next_fn next;
    void *u;
    uint8_t buf
        [3u * BLK +
         1024u]; // pax の頭 + その中身 + ustar の頭（名前 ARC_NAME_MAX まで）
    unsigned bpos, blen;
    arc_in_t data;
    uint64_t data_left;
    unsigned pad;
    bool done, ended;
    int err;
};
arc_tar_writer_t *arc_tar_writer_new(const arc_env_t *env, arc_tar_next_fn next,
                                     void *u) {
    arc_tar_writer_t *w = (arc_tar_writer_t *)arc_alloc(env, sizeof *w);
    if ((!w))
        return NULL;
    memset(w, 0, sizeof *w);
    w->env = env;
    w->next = next;
    w->u = u;
    return w;
}
void arc_tar_writer_free(arc_tar_writer_t *w) {
    if (w)
        arc_free(w->env, w);
}
int arc_tar_writer_error(const arc_tar_writer_t *w) {
    return w->err;
}

static void put_oct(uint8_t *p, unsigned n, uint64_t v) { // n-1 桁の 8 進と NUL
    p[(n - 1)] = 0;
    for (int i = ((int)n - 2); (i >= 0); (i--)) {
        p[i] = (uint8_t)('0' + (v & 7u));
        v >>= 3;
    }
}
static void make_hdr(uint8_t *h, const char *name, size_t nlen,
                     const char *prefix, size_t plen, char type, uint64_t size,
                     uint32_t mtime, unsigned mode) {
    memset(h, 0, BLK);
    memcpy(h, name, nlen);
    put_oct((h + 100), 8, mode);
    put_oct((h + 108), 8, 0);
    put_oct((h + 116), 8, 0);
    if ((size < (1ull << 33)))
        put_oct((h + 124), 12, size);
    else {
        h[124] = 0x80;
        for (int i = 0; (i < 8); (i++))
            h[(135 - i)] = (uint8_t)(size >> (8 * i));
    }
    put_oct((h + 136), 12, mtime);
    h[156] = (uint8_t)type;
    memcpy((h + 257), "ustar", 6);
    h[263] = '0';
    h[264] = '0';
    if (plen)
        memcpy((h + 345), prefix, plen);
    memset((h + 148), ' ', 8);
    unsigned sum = 0;
    for (unsigned i = 0; (i < BLK); (i++))
        sum += h[i];
    put_oct((h + 148), 7, sum);
    h[155] = ' ';
}
static unsigned
pax_rec(char *dst, const char *key,
        const char *val) { // "len key=value\n"（len は自分の桁を含む）
    const size_t base = (((((1 + strlen(key)) + 1) + strlen(val)) + 1));
    size_t len = ((base + 1));
    for (;;) {
        size_t d = 0, t = len;
        do {
            d++;
            t /= 10;
        } while (t);
        if (((base + d) == len))
            break;
        len = ((base + d));
    }
    char num[12];
    unsigned k = 0;
    size_t t = len;
    do {
        num[(k++)] = (char)('0' + (t % 10));
        t /= 10;
    } while (t);
    unsigned o = 0;
    while (k)
        dst[(o++)] = num[(--k)];
    dst[(o++)] = ' ';
    for (const char *s = key; (*s); (s++))
        dst[(o++)] = (*s);
    dst[(o++)] = '=';
    for (const char *s = val; (*s); (s++))
        dst[(o++)] = (*s);
    dst[(o++)] = '\n';
    return o;
}
static int start_entry(arc_tar_writer_t *w) {
    arc_entry_t e;
    memset((&e), 0, sizeof e);
    arc_in_t data = {NULL, NULL};
    const int r = w->next(w->u, (&e), (&data));
    if ((r < 0))
        return r;
    if ((r == 0)) { // 終わりの 2 ブロック
        memset(w->buf, 0, (2u * BLK));
        w->bpos = 0;
        w->blen = ((2u * BLK));
        w->done = true;
        return ARC_OK;
    }
    char name[ARC_NAME_MAX + 2];
    size_t n = strlen(e.name);
    if ((n > (ARC_NAME_MAX - 1u)))
        return ARC_EINVAL;
    memcpy(name, e.name, n);
    if (e.is_dir)
        name[(n++)] = '/';
    name[n] = 0;
    const char *nm = name, *pf = "";
    size_t nl = n, pl = 0;
    bool pax = false;
    if ((n > 100)) { // prefix（155）+ '/' + name（100）に分けられるか
        size_t cut = (((n > 156) ? (n - 101) : 0));
        const char *slash = NULL;
        for (size_t i = cut; ((i < n) && (i <= 155)); (i++))
            if ((((name[i] == '/') && (((n - i) - 1) <= 100)) &&
                 (((n - i) - 1) > 0))) {
                slash = ((name + i));
                break;
            }
        if (slash) {
            pf = name;
            pl = (size_t)(slash - name);
            nm = ((slash + 1));
            nl = (((n - pl) - 1));
        } else {
            pax = true;
            nl = 100;
        } // ustar の欄には頭 100 バイトだけ（読み手は pax を見る）
    }
    const unsigned mode =
        ((e.is_dir ? 0755u : ((e.attr & 1u) ? 0444u : 0644u)));
    unsigned o = 0;
    if (pax) {
        char *rec = (((char *)w->buf + BLK));
        const unsigned rl = pax_rec(rec, "path", name);
        char pxname[100] = "PaxHeaders/";
        size_t pn = strlen(pxname);
        for (size_t i = 0; ((i < n) && (pn < 99)); (i++))
            pxname[(pn++)] = (((name[i] == '/') ? '_' : name[i]));
        make_hdr(w->buf, pxname, pn, "", 0, 'x', rl, e.mtime, 0644u);
        memset((rec + rl), 0, ((BLK - (rl % BLK)) % BLK));
        o = ((BLK + ((unsigned)(((rl + BLK) - 1) / BLK) * BLK)));
    }
    make_hdr((w->buf + o), nm, nl, pf, pl, (e.is_dir ? '5' : '0'),
             (e.is_dir ? 0 : e.size), e.mtime, mode);
    w->bpos = 0;
    w->blen = ((o + BLK));
    w->data = data;
    w->data_left = ((e.is_dir ? 0 : e.size));
    w->pad = (unsigned)((BLK - (unsigned)(w->data_left % BLK)) % BLK);
    return ARC_OK;
}
static long tar_gen(void *u, void *dst, size_t n) {
    arc_tar_writer_t *w = (arc_tar_writer_t *)u;
    uint8_t *d = (uint8_t *)dst;
    size_t got = 0;
    if (w->err)
        return w->err;
    while ((got < n)) {
        if ((w->bpos < w->blen)) {
            const size_t k =
                ((((n - got) < (w->blen - w->bpos)) ? (n - got)
                                                    : (w->blen - w->bpos)));
            memcpy((d + got), (w->buf + w->bpos), k);
            w->bpos += (unsigned)k;
            got += k;
            continue;
        }
        if (w->data_left) {
            const size_t want = ((
                ((n - got) < w->data_left) ? (n - got) : (size_t)w->data_left));
            const long r = w->data.read(w->data.u, (d + got), want);
            if ((r < 0)) {
                w->err = ARC_EIO;
                return ARC_EIO;
            }
            if ((r == 0)) {
                w->err = ARC_EDATA;
                return ARC_EDATA;
            } // 言った大きさより短い
            got += (size_t)r;
            w->data_left -= (uint64_t)r;
            continue;
        }
        if (w->pad) {
            const size_t k = ((((n - got) < w->pad) ? (n - got) : w->pad));
            memset((d + got), 0, k);
            w->pad -= (unsigned)k;
            got += k;
            continue;
        }
        if (w->done)
            break;
        const int e = start_entry(w);
        if (e) {
            w->err = e;
            return e;
        }
    }
    return (long)got;
}
arc_in_t arc_tar_writer_in(arc_tar_writer_t *w) {
    arc_in_t i = {tar_gen, w};
    return i;
}
