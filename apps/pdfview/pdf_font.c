// PDF のフォント（2026-12-05）: 埋め込みの TrueType（FontFile2）・CFF（FontFile3 の Type1C /
// CIDFontType0C / OpenType）を stb_truetype で読み、字の輪郭をパスにする。
// 字の符号 -> 字の番号は自前（cmap の読み、CFF の charset・encoding、CIDToGIDMap、CMap）。
#include "pdf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define STBTT_STATIC
#define STBTT_assert(x) ((void)0) // 壊れたフォントで止まらない（2026-12-05）
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#include "pdf_tables.inc"

typedef struct {
    uint32_t lo, hi;
    uint32_t val; // CID の頭 / Unicode の頭
    uint8_t nbytes;
} crange_t;

typedef struct {
    uint32_t lo, hi;
    float w;
} wrange_t;

struct pdf_font {
    pdf_font_t *next;
    uint32_t key; // オブジェクトの番号（0 は直の辞書）
    bool type0, cff, embedded, vertical, symbolic, type3;
    bool retry;          // 埋め込みがあるのに読めなかった（置き場が足りないなど）。次の頁で読み直す
    uint32_t tried_gen;  // 読んだときの d->render_gen
    uint8_t *prog; // 包み直したフォント（malloc）
    uint32_t prog_len;
    stbtt_fontinfo info;
    bool info_ok;
    float gscale; // 字の単位 -> 1000 分の 1 em
    // 単純なフォント
    uint16_t gid[256];
    float widths[256];
    uint16_t uni[256];
    // Type0
    crange_t *cmap; // 符号 -> CID（無ければ 2 バイトのそのまま）
    uint32_t ncmap;
    crange_t *space; // 符号の長さ
    uint32_t nspace;
    uint16_t *cid2gid; // CIDToGIDMap（ストリーム）か CFF の charset から
    uint32_t ncid2gid;
    wrange_t *w; // W
    uint32_t nw;
    float dw;
    crange_t *tou; // ToUnicode（Type0）
    uint32_t ntou;
    // TrueType の cmap（自前で引く）
    uint32_t cmap31, cmap30, cmap10; // 表の位置（prog の中）
};

// ---- 読み ----
static uint16_t be16(const uint8_t *p) {
    return (uint16_t)(p[0] << 8 | p[1]);
}
static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static void put16(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v;
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8),
    p[3] = (uint8_t)v;
}

// ---- sfnt を組み直す ----
typedef struct {
    uint32_t tag;
    const uint8_t *data;
    uint32_t len;
} tbl_t;

static uint8_t *sfnt_build(uint32_t ver, tbl_t *t, int n, uint32_t *outlen) {
    uint32_t size = 12u + 16u * (uint32_t)n;
    for (int i = 0; i < n; i++)
        size += (t[i].len + 3u) & ~3u;
    uint8_t *o = calloc(1, size);
    if (!o)
        return NULL;
    put32(o, ver);
    put16(o + 4, (uint32_t)n);
    uint32_t off = 12u + 16u * (uint32_t)n;
    for (int i = 0; i < n; i++) {
        uint8_t *r = o + 12 + 16 * i;
        put32(r, t[i].tag);
        put32(r + 8, off);
        put32(r + 12, t[i].len);
        if (t[i].len)
            memcpy(o + off, t[i].data, t[i].len);
        off += (t[i].len + 3u) & ~3u;
    }
    *outlen = size;
    return o;
}

// 中身の無い cmap（3,1 の形式 4。0xFFFF の区切りだけ）
static const uint8_t dummy_cmap[] = {
    0, 0, 0, 1, 0, 3, 0, 1, 0, 0, 0, 12,
    0, 4, 0, 24, 0, 0, 0, 2, 0, 2, 0, 0, 0, 0,
    0xFF, 0xFF, 0, 0, 0xFF, 0xFF, 0, 1, 0, 0};

static void mk_head(uint8_t *h, uint32_t upem) {
    memset(h, 0, 54);
    put32(h, 0x00010000);
    put32(h + 12, 0x5F0F3CF5);
    put16(h + 18, upem);
}
static void mk_hhea(uint8_t *h, uint32_t nhm) {
    memset(h, 0, 36);
    put32(h, 0x00010000);
    put16(h + 4, 800);
    put16(h + 6, (uint16_t)-200);
    put16(h + 34, nhm);
}

// TrueType: 足りない表を補う
static uint8_t *wrap_truetype(const uint8_t *f, uint32_t n, uint32_t *outlen) {
    if (n < 12)
        return NULL;
    uint32_t start = 0;
    if (be32(f) == 0x74746366u && n >= 16) // ttcf
        start = be32(f + 12);
    if (start + 12 > n)
        return NULL;
    const int nt = be16(f + start + 4);
    if (nt <= 0 || nt > 64 || start + 12u + 16u * (uint32_t)nt > n)
        return NULL;
    tbl_t t[72];
    int k = 0;
    bool has[6] = {0}; // cmap head hhea hmtx maxp loca
    static const uint32_t need[6] = {0x636D6170, 0x68656164, 0x68686561,
                                     0x686D7478, 0x6D617870, 0x6C6F6361};
    for (int i = 0; i < nt; i++) {
        const uint8_t *r = f + start + 12 + 16 * i;
        const uint32_t tag = be32(r), off = be32(r + 8), len = be32(r + 12);
        if (off > n || len > n - off)
            continue;
        t[k++] = (tbl_t){tag, f + off, len};
        for (int j = 0; j < 6; j++)
            if (tag == need[j])
                has[j] = true;
    }
    if (!has[5])
        return NULL; // loca が無い TrueType は読めない
    if (!has[0])
        t[k++] = (tbl_t){need[0], dummy_cmap, sizeof dummy_cmap};
    if (!has[1]) {
        static uint8_t head[54];
        mk_head(head, 1000);
        t[k++] = (tbl_t){need[1], head, 54};
    }
    if (!has[2]) {
        static uint8_t hhea[36];
        mk_hhea(hhea, 1);
        t[k++] = (tbl_t){need[2], hhea, 36};
    }
    if (!has[3]) {
        static uint8_t hmtx[4];
        memset(hmtx, 0, 4);
        t[k++] = (tbl_t){need[3], hmtx, 4};
    }
    if (!has[4]) {
        static uint8_t maxp[6];
        put32(maxp, 0x00005000);
        put16(maxp + 4, 0xFFFF);
        t[k++] = (tbl_t){need[4], maxp, 6};
    }
    return sfnt_build(0x00010000, t, k, outlen);
}

// CFF（裸）を OpenType で包む
static uint8_t *wrap_cff(const uint8_t *cff, uint32_t n, uint32_t nglyphs,
                         uint32_t *outlen) {
    uint8_t head[54], hhea[36], hmtx[4] = {0}, maxp[6];
    mk_head(head, 1000);
    mk_hhea(hhea, 1);
    put32(maxp, 0x00005000);
    put16(maxp + 4, nglyphs ? nglyphs : 0xFFFF);
    tbl_t t[6] = {{0x43464620, cff, n},
                  {0x636D6170, dummy_cmap, sizeof dummy_cmap},
                  {0x68656164, head, 54},
                  {0x68686561, hhea, 36},
                  {0x686D7478, hmtx, 4},
                  {0x6D617870, maxp, 6}};
    return sfnt_build(0x4F54544F, t, 6, outlen);
}

// ---- CFF の中を少し読む（charset・encoding・字の数・FontMatrix）----
typedef struct {
    const uint8_t *p;
    uint32_t n;
} cbuf_t;

// INDEX: 数と、i 番目の範囲
typedef struct {
    uint32_t count, offsize, base; // base はデータの頭の位置 - 1
    uint32_t start;                // INDEX の頭
    uint32_t end;                  // 次の物の頭
} cidx_t;

static bool cff_index(cbuf_t *b, uint32_t pos, cidx_t *x) {
    if (pos + 2 > b->n)
        return false;
    x->start = pos;
    x->count = be16(b->p + pos);
    if (!x->count) {
        x->end = pos + 2;
        return true;
    }
    if (pos + 3 > b->n)
        return false;
    x->offsize = b->p[pos + 2];
    if (x->offsize < 1 || x->offsize > 4)
        return false;
    const uint32_t offs = pos + 3;
    x->base = offs + (x->count + 1) * x->offsize - 1;
    uint32_t last = 0;
    const uint8_t *q = b->p + offs + x->count * x->offsize;
    if (offs + (x->count + 1) * x->offsize > b->n)
        return false;
    for (uint32_t i = 0; i < x->offsize; i++)
        last = last << 8 | q[i];
    x->end = x->base + last;
    return x->end <= b->n;
}
static bool cff_index_get(const cbuf_t *b, const cidx_t *x, uint32_t i,
                          uint32_t *o, uint32_t *len) {
    if (i >= x->count)
        return false;
    const uint8_t *q = b->p + x->start + 3 + i * x->offsize;
    uint32_t a = 0, c = 0;
    for (uint32_t k = 0; k < x->offsize; k++)
        a = a << 8 | q[k], c = c << 8 | q[k + x->offsize];
    *o = x->base + a;
    *len = c - a;
    return *o + *len <= b->n;
}

typedef struct {
    float charset, encoding, charstrings, fm[6];
    bool has_ros, has_fm;
} ctop_t;

static void cff_top(const uint8_t *p, uint32_t n, ctop_t *t) {
    float st[48];
    int sp = 0;
    uint32_t i = 0;
    while (i < n) {
        const uint8_t b0 = p[i];
        if (b0 <= 21) {
            int op = b0;
            i++;
            if (b0 == 12 && i < n)
                op = 0x100 | p[i++];
            if (op == 15 && sp)
                t->charset = st[0];
            else if (op == 16 && sp)
                t->encoding = st[0];
            else if (op == 17 && sp)
                t->charstrings = st[0];
            else if (op == 0x11E)
                t->has_ros = true;
            else if (op == 0x107 && sp >= 6) {
                for (int k = 0; k < 6; k++)
                    t->fm[k] = st[k];
                t->has_fm = true;
            }
            sp = 0;
        } else {
            float v = 0;
            if (b0 == 28 && i + 2 < n)
                v = (int16_t)be16(p + i + 1), i += 3;
            else if (b0 == 29 && i + 4 < n)
                v = (float)(int32_t)be32(p + i + 1), i += 5;
            else if (b0 == 30) { // 実数
                char s[32];
                int k = 0;
                i++;
                bool done = false;
                while (i < n && !done) {
                    const uint8_t by = p[i++];
                    for (int h = 0; h < 2 && !done; h++) {
                        const int nib = h ? (by & 15) : (by >> 4);
                        if (k > 28)
                            continue;
                        if (nib <= 9)
                            s[k++] = (char)('0' + nib);
                        else if (nib == 10)
                            s[k++] = '.';
                        else if (nib == 11)
                            s[k++] = 'E';
                        else if (nib == 12)
                            s[k++] = 'E', s[k++] = '-';
                        else if (nib == 14)
                            s[k++] = '-';
                        else if (nib == 15)
                            done = true;
                    }
                }
                s[k] = 0;
                v = strtof(s, NULL);
            } else if (b0 >= 32 && b0 <= 246)
                v = (float)b0 - 139, i++;
            else if (b0 >= 247 && b0 <= 250 && i + 1 < n)
                v = (float)((b0 - 247) * 256 + p[i + 1] + 108), i += 2;
            else if (b0 >= 251 && b0 <= 254 && i + 1 < n)
                v = (float)(-(b0 - 251) * 256 - p[i + 1] - 108), i += 2;
            else
                i++;
            if (sp < 48)
                st[sp++] = v;
        }
    }
}

typedef struct {
    cbuf_t b;
    cidx_t names, top, strings, cs;
    ctop_t t;
    uint32_t nglyphs;
} cff_t;

static bool cff_open(cff_t *c, const uint8_t *p, uint32_t n) {
    memset(c, 0, sizeof *c);
    c->b.p = p, c->b.n = n;
    if (n < 4)
        return false;
    const uint32_t hs = p[2];
    if (!cff_index(&c->b, hs, &c->names) ||
        !cff_index(&c->b, c->names.end, &c->top) ||
        !cff_index(&c->b, c->top.end, &c->strings))
        return false;
    uint32_t o, l;
    if (!cff_index_get(&c->b, &c->top, 0, &o, &l))
        return false;
    cff_top(p + o, l, &c->t);
    if (!c->t.charstrings || !cff_index(&c->b, (uint32_t)c->t.charstrings, &c->cs))
        return false;
    c->nglyphs = c->cs.count;
    return true;
}

// 字の番号 gid の SID（CID のフォントなら CID）
static void cff_charset(cff_t *c, uint16_t *sid) {
    sid[0] = 0;
    const uint32_t cs = (uint32_t)c->t.charset;
    const uint32_t ng = c->nglyphs;
    if (cs <= 2) { // 決まった並び（ISOAdobe など）: gid がそのまま SID と見なす
        for (uint32_t g = 1; g < ng; g++)
            sid[g] = (uint16_t)g;
        return;
    }
    const uint8_t *p = c->b.p;
    const uint32_t n = c->b.n;
    uint32_t i = cs;
    if (i >= n)
        return;
    const int fmt = p[i++];
    uint32_t g = 1;
    if (fmt == 0) {
        for (; g < ng && i + 1 < n; g++, i += 2)
            sid[g] = be16(p + i);
    } else {
        while (g < ng && i + 2 < n) {
            const uint32_t first = be16(p + i);
            uint32_t left = (fmt == 1) ? p[i + 2] : (i + 3 < n ? be16(p + i + 2) : 0);
            i += (fmt == 1) ? 3u : 4u;
            for (uint32_t k = 0; k <= left && g < ng; k++, g++)
                sid[g] = (uint16_t)(first + k);
        }
    }
}

// SID の名前（標準の 391 か String INDEX）を buf へ
static const char *cff_sid_name(cff_t *c, uint32_t sid, char *buf, uint32_t cap) {
    if (sid < 391)
        return cff_std_names[sid];
    uint32_t o, l;
    if (!cff_index_get(&c->b, &c->strings, sid - 391, &o, &l))
        return NULL;
    if (l >= cap)
        l = cap - 1;
    memcpy(buf, c->b.p + o, l);
    buf[l] = 0;
    return buf;
}

// ---- 字名 -> Unicode ----
static int agl_cmp(const void *k, const void *e) {
    return strcmp((const char *)k, ((const agl_ent_t *)e)->name);
}
static uint32_t name_to_uni(const char *nm) {
    if (!nm)
        return 0;
    const agl_ent_t *e = bsearch(nm, agl_table, sizeof agl_table / sizeof agl_table[0],
                                 sizeof agl_table[0], agl_cmp);
    if (e)
        return e->uni;
    if (!strncmp(nm, "uni", 3) && strlen(nm) >= 7)
        return (uint32_t)strtoul(nm + 3, NULL, 16);
    if (nm[0] == 'u' && strlen(nm) >= 5 && strlen(nm) <= 7)
        return (uint32_t)strtoul(nm + 1, NULL, 16);
    return 0;
}

// ---- TrueType の cmap ----
static uint32_t tt_cmap_lookup(const uint8_t *p, uint32_t n, uint32_t sub,
                               uint32_t code) {
    if (!sub || sub + 4 > n)
        return 0;
    const uint32_t fmt = be16(p + sub);
    if (fmt == 0) {
        if (code < 256 && sub + 6 + code < n)
            return p[sub + 6 + code];
    } else if (fmt == 4) {
        if (sub + 14 > n)
            return 0;
        const uint32_t segx2 = be16(p + sub + 6);
        const uint32_t ends = sub + 14, starts = ends + segx2 + 2,
                       deltas = starts + segx2, ranges = deltas + segx2;
        if (ranges + segx2 > n)
            return 0;
        for (uint32_t s = 0; s < segx2; s += 2) {
            const uint32_t end = be16(p + ends + s);
            if (code > end)
                continue;
            const uint32_t start = be16(p + starts + s);
            if (code < start)
                return 0;
            const uint32_t ro = be16(p + ranges + s);
            const uint16_t delta = be16(p + deltas + s);
            if (!ro)
                return (uint16_t)(code + delta);
            const uint32_t gp = ranges + s + ro + (code - start) * 2u;
            if (gp + 2 > n)
                return 0;
            const uint32_t g = be16(p + gp);
            return g ? (uint16_t)(g + delta) : 0;
        }
    } else if (fmt == 6) {
        const uint32_t first = be16(p + sub + 6), cnt = be16(p + sub + 8);
        if (code >= first && code < first + cnt && sub + 10 + (code - first) * 2 + 2 <= n)
            return be16(p + sub + 10 + (code - first) * 2);
    } else if (fmt == 12) {
        const uint32_t ng = be32(p + sub + 12);
        for (uint32_t i = 0; i < ng && sub + 16 + i * 12 + 12 <= n; i++) {
            const uint8_t *g = p + sub + 16 + i * 12;
            if (code >= be32(g) && code <= be32(g + 4))
                return be32(g + 8) + (code - be32(g));
        }
    }
    return 0;
}

static void tt_find_cmaps(pdf_font_t *f) {
    const uint8_t *p = f->prog;
    const uint32_t n = f->prog_len;
    const uint32_t cm = stbtt__find_table(f->prog, 0, "cmap");
    if (!cm || cm + 4 > n)
        return;
    const uint32_t nt = be16(p + cm + 2);
    for (uint32_t i = 0; i < nt && cm + 4 + i * 8 + 8 <= n; i++) {
        const uint8_t *r = p + cm + 4 + i * 8;
        const uint32_t pid = be16(r), eid = be16(r + 2), off = cm + be32(r + 4);
        if (pid == 3 && (eid == 1 || eid == 10))
            f->cmap31 = off;
        else if (pid == 3 && eid == 0)
            f->cmap30 = off;
        else if (pid == 1 && eid == 0)
            f->cmap10 = off;
        else if (pid == 0 && !f->cmap31)
            f->cmap31 = off;
    }
}

// ---- CMap（Encoding・ToUnicode）----
static bool crange_push(crange_t **v, uint32_t *n, uint32_t *cap, crange_t r) {
    if (*n >= *cap) {
        const uint32_t nc = *cap ? *cap * 2u : 64u;
        crange_t *m = realloc(*v, nc * sizeof *m);
        if (!m)
            return false;
        *v = m, *cap = nc;
    }
    (*v)[(*n)++] = r;
    return true;
}

static uint32_t str_code(const pdf_obj_t *o, uint8_t *nb) {
    uint32_t v = 0;
    if (!o || o->kind != PO_STR)
        return 0;
    for (uint32_t i = 0; i < o->u.str.len && i < 4; i++)
        v = v << 8 | (uint8_t)o->u.str.s[i];
    if (nb)
        *nb = (uint8_t)(o->u.str.len ? o->u.str.len : 1);
    return v;
}
// UTF-16BE の文字列の頭の 1 字
static uint32_t str_uni(const pdf_obj_t *o) {
    if (!o || o->kind != PO_STR || o->u.str.len < 2)
        return (o && o->kind == PO_STR && o->u.str.len == 1) ? (uint8_t)o->u.str.s[0] : 0;
    const uint8_t *s = (const uint8_t *)o->u.str.s;
    uint32_t u = be16(s);
    if (u >= 0xD800 && u < 0xDC00 && o->u.str.len >= 4)
        u = 0x10000 + ((u - 0xD800) << 10) + (be16(s + 2) - 0xDC00);
    return u;
}

// CMap のストリームを読む。cid: true なら cidrange/cidchar を、false なら bfrange/bfchar を out へ
static void parse_cmap(pdf_doc_t *d, const uint8_t *s, uint32_t n, bool cid,
                       crange_t **out, uint32_t *nout, crange_t **space,
                       uint32_t *nspace) {
    pdf_arena_t a = {0};
    pdf_lex_t L = {s, s + n, s};
    uint32_t cap = 0, scap = 0;
    pdf_obj_t *st[8];
    int sp = 0;
    enum { NONE, SPACE, CRANGE, CCHAR, BRANGE, BCHAR } mode = NONE;
    pdf_obj_t *pend[3];
    int np = 0;
    for (int guard = 0; guard < 2000000; guard++) {
        pdf_obj_t *o = pdf_parse_obj(d, &L, &a, true);
        if (!o)
            break;
        if (o->kind == PO_OP) {
            const char *w = o->u.str.s;
            if (!strcmp(w, "begincodespacerange"))
                mode = SPACE;
            else if (!strcmp(w, "begincidrange"))
                mode = CRANGE;
            else if (!strcmp(w, "begincidchar"))
                mode = CCHAR;
            else if (!strcmp(w, "beginbfrange"))
                mode = BRANGE;
            else if (!strcmp(w, "beginbfchar"))
                mode = BCHAR;
            else if (!strncmp(w, "end", 3))
                mode = NONE;
            np = 0;
            sp = 0;
            continue;
        }
        if (mode == NONE) {
            if (sp < 8)
                st[sp++] = o;
            continue;
        }
        pend[np++] = o;
        const int need = (mode == SPACE || mode == CCHAR || mode == BCHAR) ? 2 : 3;
        if (np < need)
            continue;
        np = 0;
        uint8_t nb = 1;
        if (mode == SPACE && space) {
            crange_t r = {str_code(pend[0], &nb), str_code(pend[1], NULL), 0, 0};
            r.nbytes = nb;
            crange_push(space, nspace, &scap, r);
        } else if (cid && mode == CRANGE) {
            crange_t r = {str_code(pend[0], &nb), str_code(pend[1], NULL),
                          (uint32_t)pdf_int(pend[2], 0), 0};
            r.nbytes = nb;
            crange_push(out, nout, &cap, r);
        } else if (cid && mode == CCHAR) {
            const uint32_t c = str_code(pend[0], &nb);
            crange_t r = {c, c, (uint32_t)pdf_int(pend[1], 0), nb};
            crange_push(out, nout, &cap, r);
        } else if (!cid && mode == BCHAR) {
            const uint32_t c = str_code(pend[0], &nb);
            crange_t r = {c, c, str_uni(pend[1]), nb};
            crange_push(out, nout, &cap, r);
        } else if (!cid && mode == BRANGE) {
            const uint32_t lo = str_code(pend[0], &nb), hi = str_code(pend[1], NULL);
            if (pend[2]->kind == PO_ARR) {
                for (uint32_t i = 0; i < pend[2]->u.arr.n && lo + i <= hi; i++) {
                    crange_t r = {lo + i, lo + i, str_uni(pend[2]->u.arr.v[i]), nb};
                    crange_push(out, nout, &cap, r);
                }
            } else {
                crange_t r = {lo, hi, str_uni(pend[2]), nb};
                crange_push(out, nout, &cap, r);
            }
        }
        (void)st;
    }
    pdf_arena_free(&a);
}

static bool crange_find(const crange_t *v, uint32_t n, uint32_t code, uint8_t nb,
                        uint32_t *val) {
    for (uint32_t i = 0; i < n; i++)
        if (code >= v[i].lo && code <= v[i].hi && (!nb || v[i].nbytes == nb)) {
            *val = v[i].val + (code - v[i].lo);
            return true;
        }
    return false;
}

// ---- 読み込み ----
static uint8_t *load_fontfile(pdf_doc_t *d, pdf_obj_t *desc, pdf_arena_t *a,
                              uint32_t *len, int *kind) {
    // kind: 1 = TrueType、2 = CFF（Type1C / CIDFontType0C）、3 = OpenType、0 = 無い・Type1
    *kind = 0;
    if (!desc)
        return NULL;
    pdf_obj_t *ff = pdf_get(d, desc, "FontFile2", a);
    if (ff) {
        *kind = 1;
    } else if ((ff = pdf_get(d, desc, "FontFile3", a))) {
        const pdf_obj_t *st = pdf_get(d, ff, "Subtype", a);
        *kind = pdf_is_name(st, "OpenType") ? 3 : 2;
    } else
        return NULL; // FontFile（Type1）は読まない
    uint8_t *data = pdf_stream_data(d, ff, len, NULL, a);
    if (!data)
        *kind = 0;
    return data;
}

static bool font_init_program(pdf_font_t *f, uint8_t *raw, uint32_t len, int kind,
                              cff_t *cff_out) {
    bool ok = false;
    if (kind == 3) { // OpenType: CFF か TrueType かを中で見る
        if (len >= 4 && be32(raw) == 0x4F54544Fu) {
            // そのまま stb に渡す（cmap などが無ければ下の CFF 取り出しへ）
            stbtt_fontinfo tmp;
            if (stbtt_CheckFont(raw, len, 0, 0) && stbtt_InitFont(&tmp, raw, 0)) { // 範囲の検査（2026-12-05）
                f->prog = raw, f->prog_len = len, f->cff = true;
                f->info = tmp;
                f->info_ok = true;
                const uint32_t cfft = stbtt__find_table(raw, 0, "CFF ");
                if (cfft && cff_out) {
                    const uint32_t clen = be32(raw + 12); // 下で取り直す
                    (void)clen;
                    // 表の長さを目次から
                    const int nt = be16(raw + 4);
                    for (int i = 0; i < nt; i++)
                        if (be32(raw + 12 + 16 * i) == 0x43464620u)
                            cff_open(cff_out, raw + be32(raw + 12 + 16 * i + 8),
                                     be32(raw + 12 + 16 * i + 12));
                }
                f->gscale = 1000.0f / (float)be16(raw + stbtt__find_table(raw, 0, "head") + 18);
                return true;
            }
        }
        kind = 1; // TrueType の外箱として試す
    }
    if (kind == 1) {
        uint32_t ol = 0;
        uint8_t *o = wrap_truetype(raw, len, &ol);
        free(raw);
        if (!o)
            return false;
        f->prog = o, f->prog_len = ol;
        ok = stbtt_CheckFont(o, ol, 0, 0) && stbtt_InitFont(&f->info, o, 0) != 0;
        if (ok) {
            const uint32_t upem = be16(o + f->info.head + 18);
            f->gscale = 1000.0f / (float)(upem ? upem : 1000);
            tt_find_cmaps(f);
        }
    } else if (kind == 2) {
        cff_t c;
        if (!cff_open(&c, raw, len)) {
            free(raw);
            return false;
        }
        uint32_t ol = 0;
        uint8_t *o = wrap_cff(raw, len, c.nglyphs, &ol);
        if (!o) {
            free(raw);
            return false;
        }
        f->prog = o, f->prog_len = ol, f->cff = true;
        ok = stbtt_CheckFont(o, ol, 0, 0) && stbtt_InitFont(&f->info, o, 0) != 0;
        // FontMatrix（既定 0.001）
        const float fm = (c.t.has_fm && c.t.fm[0] != 0) ? c.t.fm[0] : 0.001f;
        f->gscale = fm * 1000.0f;
        if (cff_out) // 包んだ物の中の CFF を指し直す
            cff_open(cff_out, o + stbtt__find_table(o, 0, "CFF "), len);
        free(raw);
    } else {
        free(raw);
    }
    f->info_ok = ok;
    return ok;
}

static const char *const *base_encoding(const pdf_obj_t *e) {
    if (pdf_is_name(e, "WinAnsiEncoding"))
        return enc_winansi;
    if (pdf_is_name(e, "MacRomanEncoding"))
        return enc_macroman;
    if (pdf_is_name(e, "StandardEncoding"))
        return enc_standard;
    return NULL;
}

static void setup_simple(pdf_doc_t *d, pdf_font_t *f, pdf_obj_t *fd, pdf_arena_t *a,
                         cff_t *cff) {
    // 幅
    const int first = pdf_int(pdf_get(d, fd, "FirstChar", a), 0);
    pdf_obj_t *ws = pdf_get(d, fd, "Widths", a);
    pdf_obj_t *desc = pdf_get(d, fd, "FontDescriptor", a);
    const float miss = pdf_num(pdf_get(d, desc, "MissingWidth", a), 500);
    for (int c = 0; c < 256; c++) {
        f->widths[c] = miss;
        if (ws && ws->kind == PO_ARR && c >= first && (uint32_t)(c - first) < ws->u.arr.n)
            f->widths[c] = pdf_num(pdf_resolve(d, ws->u.arr.v[c - first], a), miss);
    }
    const int flags = pdf_int(pdf_get(d, desc, "Flags", a), 0);
    f->symbolic = (flags & 4) != 0;
    // 字名の並び
    const char *names[256];
    memset(names, 0, sizeof names);
    pdf_obj_t *enc = pdf_get(d, fd, "Encoding", a);
    const char *const *be = NULL;
    pdf_obj_t *diffs = NULL;
    if (enc && enc->kind == PO_DICT) {
        be = base_encoding(pdf_get(d, enc, "BaseEncoding", a));
        diffs = pdf_get(d, enc, "Differences", a);
    } else
        be = base_encoding(enc);
    const bool has_enc = enc != NULL;
    if (!be && !f->symbolic)
        be = (f->cff || !f->info_ok) ? enc_standard : NULL;
    if (be)
        for (int c = 0; c < 256; c++)
            names[c] = be[c];
    if (diffs && diffs->kind == PO_ARR) {
        int code = 0;
        for (uint32_t i = 0; i < diffs->u.arr.n; i++) {
            pdf_obj_t *v = pdf_resolve(d, diffs->u.arr.v[i], a);
            if (!v)
                continue;
            if (v->kind == PO_INT)
                code = v->u.i;
            else if (v->kind == PO_NAME && code >= 0 && code < 256)
                names[code++] = v->u.str.s; // a の中（文書の置き場）にある
        }
    }
    for (int c = 0; c < 256; c++)
        f->uni[c] = (uint16_t)name_to_uni(names[c]);
    if (!f->info_ok)
        return;
    if (f->cff && cff && cff->nglyphs) {
        // 字名 -> gid（charset）
        uint16_t *sid = calloc(cff->nglyphs, 2);
        if (!sid)
            return;
        cff_charset(cff, sid);
        // 組み込みの encoding（Differences も BaseEncoding も無い字の分）
        uint16_t builtin[256];
        memset(builtin, 0, sizeof builtin);
        const uint32_t eo = (uint32_t)cff->t.encoding;
        if (eo > 1 && eo < cff->b.n) {
            const uint8_t *p = cff->b.p;
            const int fmt = p[eo] & 0x7F;
            if (fmt == 0) {
                const uint32_t nc = p[eo + 1];
                for (uint32_t i = 0; i < nc && eo + 2 + i < cff->b.n; i++)
                    builtin[p[eo + 2 + i]] = (uint16_t)(i + 1);
            } else if (fmt == 1) {
                const uint32_t nr = p[eo + 1];
                uint32_t g = 1;
                for (uint32_t i = 0; i < nr && eo + 2 + i * 2 + 1 < cff->b.n; i++) {
                    const uint32_t c0 = p[eo + 2 + i * 2], left = p[eo + 3 + i * 2];
                    for (uint32_t k = 0; k <= left && c0 + k < 256; k++)
                        builtin[c0 + k] = (uint16_t)g++;
                }
            }
        } else if (eo == 0) { // StandardEncoding で字名から
            for (int c = 0; c < 256; c++)
                if (!names[c] && !has_enc)
                    names[c] = enc_standard[c];
        }
        char buf[64];
        for (int c = 0; c < 256; c++) {
            f->gid[c] = 0;
            if (names[c]) {
                for (uint32_t g = 1; g < cff->nglyphs; g++) {
                    const char *nm = cff_sid_name(cff, sid[g], buf, sizeof buf);
                    if (nm && !strcmp(nm, names[c])) {
                        f->gid[c] = (uint16_t)g;
                        break;
                    }
                }
            }
            if (!f->gid[c] && builtin[c] && (!diffs || !names[c]))
                f->gid[c] = builtin[c];
        }
        free(sid);
        return;
    }
    // TrueType
    for (int c = 0; c < 256; c++) {
        uint32_t g = 0;
        if (!f->symbolic && names[c] && f->cmap31) {
            const uint32_t u = name_to_uni(names[c]);
            if (u)
                g = tt_cmap_lookup(f->prog, f->prog_len, f->cmap31, u);
        }
        if (!g && f->cmap30) {
            g = tt_cmap_lookup(f->prog, f->prog_len, f->cmap30, 0xF000u + (uint32_t)c);
            if (!g)
                g = tt_cmap_lookup(f->prog, f->prog_len, f->cmap30, (uint32_t)c);
        }
        if (!g && f->cmap10)
            g = tt_cmap_lookup(f->prog, f->prog_len, f->cmap10, (uint32_t)c);
        if (!g && f->cmap31)
            g = tt_cmap_lookup(f->prog, f->prog_len, f->cmap31,
                               f->uni[c] ? f->uni[c] : (uint32_t)c);
        f->gid[c] = (uint16_t)g;
    }
}

static void setup_type0(pdf_doc_t *d, pdf_font_t *f, pdf_obj_t *fd, pdf_arena_t *a) {
    f->type0 = true;
    pdf_obj_t *enc = pdf_get(d, fd, "Encoding", a);
    if (pdf_is_name(enc, "Identity-V"))
        f->vertical = true;
    else if (enc && enc->kind == PO_STREAM) {
        uint32_t n = 0;
        uint8_t *s = pdf_stream_data(d, enc, &n, NULL, a);
        if (s) {
            parse_cmap(d, s, n, true, &f->cmap, &f->ncmap, &f->space, &f->nspace);
            free(s);
        }
        if (pdf_int(pdf_get(d, enc, "WMode", a), 0) == 1)
            f->vertical = true;
    } else if (enc && enc->kind == PO_NAME && enc->u.str.len > 2 &&
               !strcmp(enc->u.str.s + enc->u.str.len - 2, "-V"))
        f->vertical = true;
    pdf_obj_t *tu = pdf_get(d, fd, "ToUnicode", a);
    if (tu && tu->kind == PO_STREAM) {
        uint32_t n = 0;
        uint8_t *s = pdf_stream_data(d, tu, &n, NULL, a);
        if (s) {
            parse_cmap(d, s, n, false, &f->tou, &f->ntou, NULL, NULL);
            free(s);
        }
    }
    pdf_obj_t *df = pdf_get(d, fd, "DescendantFonts", a);
    if (df && df->kind == PO_ARR && df->u.arr.n)
        df = pdf_resolve(d, df->u.arr.v[0], a);
    if (!df || df->kind != PO_DICT)
        return;
    f->dw = pdf_num(pdf_get(d, df, "DW", a), 1000);
    pdf_obj_t *W = pdf_get(d, df, "W", a);
    if (W && W->kind == PO_ARR) {
        uint32_t cap = 0;
        for (uint32_t i = 0; i < W->u.arr.n;) {
            const uint32_t c0 = (uint32_t)pdf_int(pdf_resolve(d, W->u.arr.v[i], a), 0);
            if (i + 1 >= W->u.arr.n)
                break;
            pdf_obj_t *nx = pdf_resolve(d, W->u.arr.v[i + 1], a);
            if (nx && nx->kind == PO_ARR) {
                for (uint32_t k = 0; k < nx->u.arr.n; k++) {
                    if (f->nw >= cap) {
                        cap = cap ? cap * 2 : 256;
                        wrange_t *m = realloc(f->w, cap * sizeof *m);
                        if (!m)
                            return;
                        f->w = m;
                    }
                    f->w[f->nw++] = (wrange_t){c0 + k, c0 + k,
                                               pdf_num(pdf_resolve(d, nx->u.arr.v[k], a), f->dw)};
                }
                i += 2;
            } else {
                if (i + 2 >= W->u.arr.n)
                    break;
                const uint32_t c1 = (uint32_t)pdf_int(nx, 0);
                const float w = pdf_num(pdf_resolve(d, W->u.arr.v[i + 2], a), f->dw);
                if (f->nw >= cap) {
                    cap = cap ? cap * 2 : 256;
                    wrange_t *m = realloc(f->w, cap * sizeof *m);
                    if (!m)
                        return;
                    f->w = m;
                }
                f->w[f->nw++] = (wrange_t){c0, c1, w};
                i += 3;
            }
        }
    }
    pdf_obj_t *desc = pdf_get(d, df, "FontDescriptor", a);
    uint32_t len = 0;
    int kind = 0;
    uint8_t *raw = load_fontfile(d, desc, a, &len, &kind);
    cff_t cff;
    memset(&cff, 0, sizeof cff);
    if (raw)
        f->embedded = font_init_program(f, raw, len, kind, &cff);
    if (!f->info_ok)
        return;
    pdf_obj_t *c2g = pdf_get(d, df, "CIDToGIDMap", a);
    if (c2g && c2g->kind == PO_STREAM) {
        uint32_t n = 0;
        uint8_t *s = pdf_stream_data(d, c2g, &n, NULL, a);
        if (s) {
            f->ncid2gid = n / 2u;
            f->cid2gid = malloc((f->ncid2gid ? f->ncid2gid : 1) * 2u);
            if (f->cid2gid)
                for (uint32_t i = 0; i < f->ncid2gid; i++)
                    f->cid2gid[i] = be16(s + i * 2);
            free(s);
        }
    } else if (f->cff && cff.nglyphs && cff.t.has_ros) {
        // CID のフォント: charset が gid -> CID。逆を作る
        uint16_t *sid = calloc(cff.nglyphs, 2);
        if (sid) {
            cff_charset(&cff, sid);
            uint32_t maxc = 0;
            for (uint32_t g = 0; g < cff.nglyphs; g++)
                if (sid[g] > maxc)
                    maxc = sid[g];
            f->ncid2gid = maxc + 1;
            f->cid2gid = calloc(f->ncid2gid, 2);
            if (f->cid2gid)
                for (uint32_t g = 0; g < cff.nglyphs; g++)
                    f->cid2gid[sid[g]] = (uint16_t)g;
            free(sid);
        }
    }
}

static void font_free1(pdf_font_t *f);
// 記述子に埋め込みのフォント（FontFile2 / FontFile3）があるか
static bool has_fontfile(pdf_doc_t *d, pdf_obj_t *fd, pdf_arena_t *a) {
    pdf_obj_t *desc = NULL;
    if (pdf_is_name(pdf_get(d, fd, "Subtype", a), "Type0")) {
        pdf_obj_t *df = pdf_get(d, fd, "DescendantFonts", a);
        if (df && df->kind == PO_ARR && df->u.arr.n)
            df = pdf_resolve(d, df->u.arr.v[0], a);
        desc = (df && df->kind == PO_DICT) ? pdf_get(d, df, "FontDescriptor", a) : NULL;
    } else
        desc = pdf_get(d, fd, "FontDescriptor", a);
    return desc && (pdf_get_raw(desc, "FontFile2") || pdf_get_raw(desc, "FontFile3"));
}

pdf_font_t *pdf_font_get(pdf_doc_t *d, pdf_obj_t *ref) {
    const uint32_t key = (ref && ref->kind == PO_REF) ? ref->u.ref.num : 0;
    if (key)
        for (pdf_font_t **pp = &d->fonts; *pp; pp = &(*pp)->next) {
            pdf_font_t *f = *pp;
            if (f->key != key)
                continue;
            // 前に読めなかったフォントは、頁ごとに 1 回だけ読み直す（置き場が空いていれば今度は読める）
            if (!f->retry || f->tried_gen == d->render_gen)
                return f;
            *pp = f->next;
            font_free1(f);
            break;
        }
    pdf_arena_t *a = &d->doc_arena; // 字名はこの置き場を指すので文書の間持つ
    pdf_obj_t *fd = pdf_resolve(d, ref, a);
    if (!fd || fd->kind != PO_DICT)
        return NULL;
    pdf_font_t *f = calloc(1, sizeof *f);
    if (!f)
        return NULL;
    f->key = key;
    f->gscale = 1.0f;
    pdf_obj_t *st = pdf_get(d, fd, "Subtype", a);
    if (pdf_is_name(st, "Type0")) {
        setup_type0(d, f, fd, a);
    } else {
        f->type3 = pdf_is_name(st, "Type3");
        pdf_obj_t *desc = pdf_get(d, fd, "FontDescriptor", a);
        uint32_t len = 0;
        int kind = 0;
        uint8_t *raw = load_fontfile(d, desc, a, &len, &kind);
        cff_t cff;
        memset(&cff, 0, sizeof cff);
        if (raw)
            f->embedded = font_init_program(f, raw, len, kind, &cff);
        setup_simple(d, f, fd, a, f->cff ? &cff : NULL);
        if (f->type3) { // Type3 は FontMatrix で幅を直す（多くは 0.001）
            pdf_obj_t *fm = pdf_get(d, fd, "FontMatrix", a);
            const float s = (fm && fm->kind == PO_ARR && fm->u.arr.n)
                                ? pdf_num(fm->u.arr.v[0], 0.001f) * 1000.0f
                                : 1.0f;
            for (int c = 0; c < 256; c++)
                f->widths[c] *= s;
        }
    }
    // ToUnicode（単純なフォントでも、あれば字名より先）
    if (!f->type0) {
        pdf_obj_t *tu = pdf_get(d, fd, "ToUnicode", a);
        if (tu && tu->kind == PO_STREAM) {
            uint32_t n = 0;
            uint8_t *s = pdf_stream_data(d, tu, &n, NULL, a);
            if (s) {
                crange_t *v = NULL;
                uint32_t nv = 0;
                parse_cmap(d, s, n, false, &v, &nv, NULL, NULL);
                for (int c = 0; c < 256; c++) {
                    uint32_t u = 0;
                    if (crange_find(v, nv, (uint32_t)c, 0, &u))
                        f->uni[c] = (uint16_t)u;
                }
                free(v);
                free(s);
            }
        }
    }
    f->tried_gen = d->render_gen;
    if (!f->embedded && has_fontfile(d, fd, a)) {
        f->retry = true;
        d->font_fail++;
    }
    f->next = d->fonts;
    d->fonts = f;
    return f;
}

void pdf_font_free_all(pdf_doc_t *d) {
    pdf_font_t *f = d->fonts;
    while (f) {
        pdf_font_t *n = f->next;
        font_free1(f);
        f = n;
    }
    d->fonts = NULL;
}
static void font_free1(pdf_font_t *f) {
    free(f->prog);
    free(f->cmap);
    free(f->space);
    free(f->cid2gid);
    free(f->w);
    free(f->tou);
    free(f);
}

uint32_t pdf_font_next(const pdf_font_t *f, const uint8_t *s, uint32_t n, uint32_t *code) {
    if (!n)
        return 0;
    if (!f->type0) {
        *code = s[0];
        return 1;
    }
    if (f->nspace) { // 符号の長さを codespace で
        for (uint8_t nb = 1; nb <= 4 && nb <= n; nb++) {
            uint32_t v = 0;
            for (uint8_t i = 0; i < nb; i++)
                v = v << 8 | s[i];
            for (uint32_t i = 0; i < f->nspace; i++)
                if (f->space[i].nbytes == nb && v >= f->space[i].lo && v <= f->space[i].hi) {
                    *code = v;
                    return nb;
                }
        }
    }
    if (n < 2) {
        *code = s[0];
        return 1;
    }
    *code = (uint32_t)s[0] << 8 | s[1];
    return 2;
}

static uint32_t to_cid(const pdf_font_t *f, uint32_t code) {
    if (f->ncmap) {
        uint32_t c = 0;
        if (crange_find(f->cmap, f->ncmap, code, 0, &c))
            return c;
        return 0;
    }
    return code;
}

float pdf_font_width(pdf_font_t *f, uint32_t code) {
    if (!f->type0)
        return f->widths[code & 255];
    const uint32_t cid = to_cid(f, code);
    for (uint32_t i = 0; i < f->nw; i++)
        if (cid >= f->w[i].lo && cid <= f->w[i].hi)
            return f->w[i].w;
    return f->dw;
}

static uint32_t glyph_of(pdf_font_t *f, uint32_t code) {
    if (!f->type0)
        return f->gid[code & 255];
    const uint32_t cid = to_cid(f, code);
    if (f->cid2gid)
        return (cid < f->ncid2gid) ? f->cid2gid[cid] : 0;
    return cid;
}

bool pdf_font_glyph(pdf_font_t *f, uint32_t code, const float m[6],
                    const pdf_dev_t *dev) {
    if (!f->info_ok)
        return false;
    const uint32_t g = glyph_of(f, code);
    if (!g && !f->type0)
        return false;
    stbtt_vertex *v = NULL;
    const int n = stbtt_GetGlyphShape(&f->info, (int)g, &v);
    if (n <= 0) {
        if (v)
            stbtt_FreeShape(&f->info, v);
        return true; // 空白の字
    }
    const float s = f->gscale;
    float cx = 0, cy = 0;
#define TX(x, y) (m[0] * (x) * s + m[2] * (y) * s + m[4])
#define TY(x, y) (m[1] * (x) * s + m[3] * (y) * s + m[5])
    dev->path_begin(dev->u);
    bool open = false;
    for (int i = 0; i < n; i++) {
        const float x = v[i].x, y = v[i].y;
        switch (v[i].type) {
        case STBTT_vmove:
            if (open)
                dev->close(dev->u);
            dev->move_to(dev->u, TX(x, y), TY(x, y));
            open = true;
            break;
        case STBTT_vline:
            dev->line_to(dev->u, TX(x, y), TY(x, y));
            break;
        case STBTT_vcurve: { // 2 次 -> 3 次
            const float qx = v[i].cx, qy = v[i].cy;
            const float c1x = cx + (qx - cx) * 2.0f / 3.0f, c1y = cy + (qy - cy) * 2.0f / 3.0f;
            const float c2x = x + (qx - x) * 2.0f / 3.0f, c2y = y + (qy - y) * 2.0f / 3.0f;
            dev->cubic_to(dev->u, TX(c1x, c1y), TY(c1x, c1y), TX(c2x, c2y), TY(c2x, c2y),
                          TX(x, y), TY(x, y));
            break;
        }
        case STBTT_vcubic:
            dev->cubic_to(dev->u, TX(v[i].cx, v[i].cy), TY(v[i].cx, v[i].cy),
                          TX(v[i].cx1, v[i].cy1), TY(v[i].cx1, v[i].cy1), TX(x, y),
                          TY(x, y));
            break;
        default:
            break;
        }
        cx = x, cy = y;
    }
#undef TX
#undef TY
    if (open)
        dev->close(dev->u);
    stbtt_FreeShape(&f->info, v);
    return true;
}

bool pdf_font_embedded(const pdf_font_t *f) {
    return f->info_ok;
}
bool pdf_font_vertical(const pdf_font_t *f) {
    return f->vertical;
}

uint32_t pdf_font_unicode(pdf_font_t *f, uint32_t code) {
    if (!f->type0)
        return f->uni[code & 255] ? f->uni[code & 255] : ((code >= 32 && code < 127) ? code : 0);
    uint32_t u = 0;
    if (f->ntou && crange_find(f->tou, f->ntou, code, 0, &u))
        return u;
    return 0;
}
