// PDF のファイル・オブジェクト・相互参照・フィルタ・ページの一覧（2026-12-05）。
#include "pdf.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- 区画の置き場 ----
#define BLK_BYTES (64u * 1024u)
struct pdf_blk {
    pdf_blk_t *next;
    uint32_t cap, pos;
    uint8_t data[];
};

void *pdf_alloc(pdf_arena_t *a, uint32_t n) {
    n = (n + 7u) & ~7u;
    pdf_blk_t *b = a->head;
    if (!b || (b->pos + n) > b->cap) {
        const uint32_t cap = (n > BLK_BYTES) ? n : BLK_BYTES;
        pdf_blk_t *nb = malloc(sizeof *nb + cap);
        if (!nb)
            return NULL;
        nb->next = b;
        nb->cap = cap;
        nb->pos = 0;
        a->head = nb;
        b = nb;
    }
    void *p = b->data + b->pos;
    b->pos += n;
    a->used += n;
    return p;
}

void pdf_arena_free(pdf_arena_t *a) {
    pdf_blk_t *b = a->head;
    while (b) {
        pdf_blk_t *n = b->next;
        free(b);
        b = n;
    }
    a->head = NULL;
    a->used = 0;
}

pdf_mark_t pdf_arena_mark(pdf_arena_t *a) {
    pdf_mark_t m = {a->head, a->head ? a->head->pos : 0};
    return m;
}

void pdf_arena_release(pdf_arena_t *a, pdf_mark_t m) {
    while (a->head && a->head != m.blk) {
        pdf_blk_t *n = a->head->next;
        free(a->head);
        a->head = n;
    }
    if (a->head)
        a->head->pos = m.pos;
}

void pdf_set_why(pdf_doc_t *d, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(d->whybuf, sizeof d->whybuf, fmt, ap);
    va_end(ap);
    d->why = d->whybuf;
}

// ---- ファイルの読み（4KB の行を 16 本）----
#define CL 4096u
bool pdf_read_at(pdf_doc_t *d, uint32_t off, void *dst, uint32_t n) {
    if ((uint64_t)off + n > d->io.size)
        return false;
    uint8_t *o = dst;
    while (n) {
        const uint32_t line = off & ~(CL - 1u);
        int hit = -1;
        for (int i = 0; i < 16; i++)
            if (d->cache_off[i] == line + 1u) {
                hit = i;
                break;
            }
        if (hit < 0) {
            // 大きな読みはキャッシュを通さない
            if ((off & (CL - 1u)) == 0 && n >= CL * 2u) {
                const uint32_t k = n & ~(CL - 1u);
                if (!d->io.read(d->io.u, off, o, k))
                    return false;
                off += k;
                o += k;
                n -= k;
                continue;
            }
            uint32_t old = 0;
            for (int i = 1; i < 16; i++)
                if (d->cache_age[i] < d->cache_age[old])
                    old = (uint32_t)i;
            uint32_t len = CL;
            if (line + len > d->io.size)
                len = d->io.size - line;
            if (!d->io.read(d->io.u, line, d->cache + old * CL, len)) {
                d->cache_off[old] = 0;
                return false;
            }
            d->cache_off[old] = line + 1u;
            hit = (int)old;
        }
        d->cache_age[hit] = ++d->cache_tick;
        const uint32_t in = off - line;
        uint32_t k = CL - in;
        if (k > n)
            k = n;
        memcpy(o, d->cache + (uint32_t)hit * CL + in, k);
        off += k;
        o += k;
        n -= k;
    }
    return true;
}

// ---- 字句 ----
static bool is_ws(uint8_t c) {
    return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}
static bool is_delim(uint8_t c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' ||
           c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}
void pdf_skip_ws(pdf_lex_t *L) {
    while (L->p < L->end) {
        if (is_ws(*L->p))
            L->p++;
        else if (*L->p == '%') {
            while (L->p < L->end && *L->p != 10 && *L->p != 13)
                L->p++;
        } else
            break;
    }
}

static pdf_obj_t *mk(pdf_arena_t *a, uint8_t kind) {
    pdf_obj_t *o = pdf_alloc(a, sizeof *o);
    if (o) {
        memset(o, 0, sizeof *o);
        o->kind = kind;
    }
    return o;
}

static int hexv(uint8_t c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static pdf_obj_t *parse_string(pdf_lex_t *L, pdf_arena_t *a) {
    // ( ... ) の中身。入れ子の括弧・\ のエスケープ
    const uint8_t *s = L->p;
    uint32_t cap = 0;
    int depth = 1;
    for (const uint8_t *q = s; q < L->end && depth; q++) {
        if (*q == '\\')
            q++;
        else if (*q == '(')
            depth++;
        else if (*q == ')')
            depth--;
        cap++;
    }
    pdf_obj_t *o = mk(a, PO_STR);
    char *out = pdf_alloc(a, cap + 1u);
    if (!o || !out)
        return NULL;
    uint32_t n = 0;
    depth = 1;
    while (L->p < L->end) {
        uint8_t c = *L->p++;
        if (c == '(') {
            depth++;
        } else if (c == ')') {
            if (--depth == 0)
                break;
        } else if (c == '\\' && L->p < L->end) {
            c = *L->p++;
            switch (c) {
            case 'n': c = 10; break;
            case 'r': c = 13; break;
            case 't': c = 9; break;
            case 'b': c = 8; break;
            case 'f': c = 12; break;
            case 13:
                if (L->p < L->end && *L->p == 10)
                    L->p++;
                continue;
            case 10: continue;
            default:
                if (c >= '0' && c <= '7') {
                    int v = c - '0';
                    for (int k = 0; k < 2 && L->p < L->end && *L->p >= '0' &&
                                    *L->p <= '7';
                         k++)
                        v = v * 8 + (*L->p++ - '0');
                    c = (uint8_t)v;
                }
                break;
            }
        }
        if (n < cap)
            out[n++] = (char)c;
    }
    out[n] = 0;
    o->u.str.s = out;
    o->u.str.len = n;
    return o;
}

static pdf_obj_t *parse_hex(pdf_lex_t *L, pdf_arena_t *a) {
    const uint8_t *q = L->p;
    while (q < L->end && *q != '>')
        q++;
    const uint32_t cap = (uint32_t)(q - L->p) / 2u + 2u;
    pdf_obj_t *o = mk(a, PO_STR);
    char *out = pdf_alloc(a, cap);
    if (!o || !out)
        return NULL;
    uint32_t n = 0;
    int hi = -1;
    while (L->p < L->end && *L->p != '>') {
        const int v = hexv(*L->p++);
        if (v < 0)
            continue;
        if (hi < 0)
            hi = v;
        else {
            out[n++] = (char)(hi * 16 + v);
            hi = -1;
        }
    }
    if (hi >= 0)
        out[n++] = (char)(hi * 16);
    if (L->p < L->end)
        L->p++;
    out[n] = 0;
    o->u.str.s = out;
    o->u.str.len = n;
    return o;
}

static pdf_obj_t *parse_name(pdf_lex_t *L, pdf_arena_t *a, uint8_t kind) {
    const uint8_t *s = L->p;
    while (L->p < L->end && !is_ws(*L->p) && !is_delim(*L->p))
        L->p++;
    const uint32_t len = (uint32_t)(L->p - s);
    pdf_obj_t *o = mk(a, kind);
    char *out = pdf_alloc(a, len + 1u);
    if (!o || !out)
        return NULL;
    uint32_t n = 0;
    for (uint32_t i = 0; i < len; i++) {
        if (kind == PO_NAME && s[i] == '#' && i + 2 < len && hexv(s[i + 1]) >= 0 &&
            hexv(s[i + 2]) >= 0) {
            out[n++] = (char)(hexv(s[i + 1]) * 16 + hexv(s[i + 2]));
            i += 2;
        } else
            out[n++] = (char)s[i];
    }
    out[n] = 0;
    o->u.str.s = out;
    o->u.str.len = n;
    return o;
}

// 数（整数か小数）。読めなければ NULL で位置を戻さない
static pdf_obj_t *parse_number(pdf_lex_t *L, pdf_arena_t *a) {
    const uint8_t *s = L->p;
    bool neg = false, real = false;
    if (*L->p == '+' || *L->p == '-') {
        neg = *L->p == '-';
        L->p++;
    }
    int64_t ip = 0;
    double fp = 0, sc = 0.1;
    bool any = false;
    while (L->p < L->end) {
        const uint8_t c = *L->p;
        if (c >= '0' && c <= '9') {
            any = true;
            if (real) {
                fp += (c - '0') * sc;
                sc *= 0.1;
            } else if (ip < 100000000000LL)
                ip = ip * 10 + (c - '0');
            L->p++;
        } else if (c == '.' && !real) {
            real = true;
            L->p++;
        } else
            break;
    }
    if (!any) {
        L->p = s;
        return NULL;
    }
    if (real || ip > 2147483647LL) {
        pdf_obj_t *o = mk(a, PO_REAL);
        if (o)
            o->u.r = (float)((neg ? -1.0 : 1.0) * ((double)ip + fp));
        return o;
    }
    pdf_obj_t *o = mk(a, PO_INT);
    if (o)
        o->u.i = (int32_t)(neg ? -ip : ip);
    return o;
}

// 配列・辞書を組むための一時の並び
typedef struct {
    pdf_obj_t *v[64];
    pdf_obj_t **more;
    uint32_t n, cap;
} vec_t;
static bool vec_push(vec_t *v, pdf_obj_t *o) {
    if (v->n < 64) {
        v->v[v->n++] = o;
        return true;
    }
    if (v->n - 64u >= v->cap) {
        const uint32_t nc = v->cap ? v->cap * 2u : 256u;
        pdf_obj_t **m = realloc(v->more, nc * sizeof *m);
        if (!m)
            return false;
        v->more = m;
        v->cap = nc;
    }
    v->more[v->n++ - 64u] = o;
    return true;
}
static pdf_obj_t *vec_at(vec_t *v, uint32_t i) {
    return (i < 64) ? v->v[i] : v->more[i - 64u];
}

// 配列・辞書の入れ子の上限（2026-12-05、意地悪テスト）。1 段ごとにスタックに 64 個のポインタを置くので、
// [ を 5 万個並べた PDF でスタックがあふれた。上限を越えたらその並びの残りは読まない
#define PDF_MAX_DEPTH 32u
static pdf_obj_t *parse_obj_body(pdf_doc_t *d, pdf_lex_t *L, pdf_arena_t *a,
                                 bool ops);
pdf_obj_t *pdf_parse_obj(pdf_doc_t *d, pdf_lex_t *L, pdf_arena_t *a, bool ops) {
    if (L->depth >= PDF_MAX_DEPTH) {
        L->p = L->end;
        return NULL;
    }
    L->depth++;
    pdf_obj_t *o = parse_obj_body(d, L, a, ops);
    L->depth--;
    return o;
}
static pdf_obj_t *parse_obj_body(pdf_doc_t *d, pdf_lex_t *L, pdf_arena_t *a,
                                 bool ops) {
    pdf_skip_ws(L);
    if (L->p >= L->end)
        return NULL;
    const uint8_t c = *L->p;
    if (c == '/') {
        L->p++;
        return parse_name(L, a, PO_NAME);
    }
    if (c == '(') {
        L->p++;
        return parse_string(L, a);
    }
    if (c == '<') {
        if (L->p + 1 < L->end && L->p[1] == '<') {
            L->p += 2;
            vec_t v = {0};
            for (;;) {
                pdf_skip_ws(L);
                if (L->p >= L->end)
                    break;
                if (*L->p == '>' && L->p + 1 < L->end && L->p[1] == '>') {
                    L->p += 2;
                    break;
                }
                pdf_obj_t *k = pdf_parse_obj(d, L, a, false);
                if (!k)
                    break;
                if (k->kind != PO_NAME)
                    continue;
                pdf_obj_t *val = pdf_parse_obj(d, L, a, false);
                if (!val)
                    break;
                vec_push(&v, k);
                vec_push(&v, val);
            }
            pdf_obj_t *o = mk(a, PO_DICT);
            const uint32_t n = v.n / 2u;
            if (o) {
                o->u.dict.n = n;
                o->u.dict.k = pdf_alloc(a, (n ? n : 1u) * sizeof(pdf_obj_t *));
                o->u.dict.v = pdf_alloc(a, (n ? n : 1u) * sizeof(pdf_obj_t *));
                if (o->u.dict.k && o->u.dict.v)
                    for (uint32_t i = 0; i < n; i++) {
                        o->u.dict.k[i] = vec_at(&v, i * 2u);
                        o->u.dict.v[i] = vec_at(&v, i * 2u + 1u);
                    }
                else
                    o->u.dict.n = 0;
            }
            free(v.more);
            // ストリーム？
            if (o && !ops) {
                const uint8_t *save = L->p;
                pdf_skip_ws(L);
                if (L->end - L->p >= 6 && !memcmp(L->p, "stream", 6)) {
                    L->p += 6;
                    if (L->p < L->end && *L->p == 13)
                        L->p++;
                    if (L->p < L->end && *L->p == 10)
                        L->p++;
                    pdf_obj_t *s = mk(a, PO_STREAM);
                    if (s) {
                        s->u.stm.dict = o;
                        s->u.stm.off = (uint32_t)(L->p - L->base);
                        const pdf_obj_t *len = pdf_get(d, o, "Length", a);
                        s->u.stm.len = (uint32_t)pdf_int(len, 0);
                    }
                    return s;
                }
                L->p = save;
            }
            return o;
        }
        L->p++;
        return parse_hex(L, a);
    }
    if (c == '[') {
        L->p++;
        vec_t v = {0};
        for (;;) {
            pdf_skip_ws(L);
            if (L->p >= L->end)
                break;
            if (*L->p == ']') {
                L->p++;
                break;
            }
            pdf_obj_t *e = pdf_parse_obj(d, L, a, false);
            if (!e)
                break;
            vec_push(&v, e);
        }
        pdf_obj_t *o = mk(a, PO_ARR);
        if (o) {
            o->u.arr.n = v.n;
            o->u.arr.v = pdf_alloc(a, (v.n ? v.n : 1u) * sizeof(pdf_obj_t *));
            if (o->u.arr.v)
                for (uint32_t i = 0; i < v.n; i++)
                    o->u.arr.v[i] = vec_at(&v, i);
            else
                o->u.arr.n = 0;
        }
        free(v.more);
        return o;
    }
    if ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.') {
        pdf_obj_t *n = parse_number(L, a);
        if (!n) {
            L->p++;
            return mk(a, PO_NULL);
        }
        // n g R
        if (!ops && n->kind == PO_INT && n->u.i >= 0) {
            const uint8_t *save = L->p;
            pdf_skip_ws(L);
            if (L->p < L->end && *L->p >= '0' && *L->p <= '9') {
                pdf_obj_t *g = parse_number(L, a);
                if (g && g->kind == PO_INT) {
                    pdf_skip_ws(L);
                    if (L->p < L->end && *L->p == 'R' &&
                        (L->p + 1 >= L->end || is_ws(L->p[1]) ||
                         is_delim(L->p[1]))) {
                        L->p++;
                        pdf_obj_t *r = mk(a, PO_REF);
                        if (r) {
                            r->u.ref.num = (uint32_t)n->u.i;
                            r->u.ref.gen = (uint32_t)g->u.i;
                        }
                        return r;
                    }
                }
            }
            L->p = save;
        }
        return n;
    }
    if (c == ')' || c == '>' || c == ']' || c == '}' || c == '{') {
        L->p++;
        return ops ? mk(a, PO_NULL) : NULL;
    }
    // キーワード
    pdf_obj_t *w = parse_name(L, a, PO_OP);
    if (!w)
        return NULL;
    if (w->u.str.len == 0) {
        L->p++;
        return mk(a, PO_NULL);
    }
    if (!strcmp(w->u.str.s, "true") || !strcmp(w->u.str.s, "false")) {
        pdf_obj_t *b = mk(a, PO_BOOL);
        if (b)
            b->u.b = w->u.str.s[0] == 't';
        return b;
    }
    if (!strcmp(w->u.str.s, "null"))
        return mk(a, PO_NULL);
    if (!ops)
        return mk(a, PO_NULL); // 辞書の中の知らない語（endobj など）
    return w;
}

// ---- 辞書・値 ----
pdf_obj_t *pdf_get_raw(pdf_obj_t *dict, const char *key) {
    if (!dict)
        return NULL;
    if (dict->kind == PO_STREAM)
        dict = dict->u.stm.dict;
    if (!dict || dict->kind != PO_DICT)
        return NULL;
    for (uint32_t i = 0; i < dict->u.dict.n; i++)
        if (!strcmp(dict->u.dict.k[i]->u.str.s, key))
            return dict->u.dict.v[i];
    return NULL;
}
pdf_obj_t *pdf_get(pdf_doc_t *d, pdf_obj_t *dict, const char *key,
                   pdf_arena_t *a) {
    return pdf_resolve(d, pdf_get_raw(dict, key), a);
}
bool pdf_is_name(const pdf_obj_t *o, const char *s) {
    return o && o->kind == PO_NAME && !strcmp(o->u.str.s, s);
}
float pdf_num(const pdf_obj_t *o, float def) {
    if (!o)
        return def;
    if (o->kind == PO_INT)
        return (float)o->u.i;
    if (o->kind == PO_REAL)
        return o->u.r;
    return def;
}
int32_t pdf_int(const pdf_obj_t *o, int32_t def) {
    if (!o)
        return def;
    if (o->kind == PO_INT)
        return o->u.i;
    if (o->kind == PO_REAL)
        return (int32_t)o->u.r;
    return def;
}

// ---- 間接オブジェクト ----
// 読んだオブジェクトの文字列を解き、ストリームには鍵の番号を付ける
static void decrypt_tree(pdf_doc_t *d, pdf_obj_t *o, uint32_t num, uint32_t gen, int depth) {
    if (!o || depth > 32)
        return;
    switch (o->kind) {
    case PO_STR:
        pdf_crypt_buf(d, num, gen, true, (uint8_t *)o->u.str.s, &o->u.str.len);
        break;
    case PO_ARR:
        for (uint32_t i = 0; i < o->u.arr.n; i++)
            decrypt_tree(d, o->u.arr.v[i], num, gen, depth + 1);
        break;
    case PO_DICT:
        for (uint32_t i = 0; i < o->u.dict.n; i++)
            decrypt_tree(d, o->u.dict.v[i], num, gen, depth + 1);
        break;
    case PO_STREAM: {
        const pdf_obj_t *t = pdf_get_raw(o->u.stm.dict, "Type");
        if (!pdf_is_name(t, "XRef")) {
            o->u.stm.num = num ? num : 0xFFFFFFFFu;
            o->u.stm.gen = gen;
        }
        decrypt_tree(d, o->u.stm.dict, num, gen, depth + 1);
        break;
    }
    default:
        break;
    }
}

// ファイルの位置 off の "n g obj ..." を読む。中身は大きさを伸ばしながら読む
static pdf_obj_t *load_at(pdf_doc_t *d, uint32_t off, pdf_arena_t *a) {
    uint32_t len = 4096;
    for (int tries = 0; tries < 8; tries++) {
        if (off >= d->io.size)
            return NULL;
        if (off + len > d->io.size)
            len = d->io.size - off;
        if (len + 1u > d->ldcap) {
            uint8_t *nb = realloc(d->ldbuf, len + 1u);
            if (!nb)
                return NULL;
            d->ldbuf = nb, d->ldcap = len + 1u;
        }
        uint8_t *buf = d->ldbuf;
        if (!pdf_read_at(d, off, buf, len))
            return NULL;
        buf[len] = 0;
        pdf_lex_t L = {buf, buf + len, buf};
        // "n g obj"
        pdf_obj_t *num = pdf_parse_obj(d, &L, a, true);
        pdf_obj_t *gen = pdf_parse_obj(d, &L, a, true);
        const pdf_obj_t *kw = pdf_parse_obj(d, &L, a, true);
        (void)num;
        (void)gen;
        if (!kw || kw->kind != PO_OP || strcmp(kw->u.str.s, "obj")) {
            return NULL;
        }
        // 終わりが見えているか（endobj か stream）
        bool complete = false;
        for (const uint8_t *q = L.p; q + 6 <= L.end; q++)
            if ((q[0] == 'e' && !memcmp(q, "endobj", 6)) ||
                (q[0] == 's' && !memcmp(q, "stream", 6))) {
                complete = true;
                break;
            }
        if (!complete && off + len < d->io.size) {
            len *= 4u;
            continue;
        }
        pdf_obj_t *o = pdf_parse_obj(d, &L, a, false);
        if (o && o->kind == PO_STREAM)
            o->u.stm.off += off; // バッファの中の位置 -> ファイルの位置
        if (o && d->crypt.on)
            decrypt_tree(d, o, (uint32_t)pdf_int(num, 0), (uint32_t)pdf_int(gen, 0), 0);
        return o;
    }
    return NULL;
}

static bool ostm_open(pdf_doc_t *d, uint32_t num, int *slot) {
    for (int i = 0; i < 2; i++)
        if (d->ostm[i].data && d->ostm[i].num == num) {
            d->ostm[i].age = ++d->cache_tick;
            *slot = i;
            return true;
        }
    int s = (d->ostm[0].age <= d->ostm[1].age) ? 0 : 1;
    free(d->ostm[s].data);
    free(d->ostm[s].offs);
    memset(&d->ostm[s], 0, sizeof d->ostm[s]);
    pdf_mark_t m = pdf_arena_mark(&d->page_arena);
    pdf_obj_t *st = pdf_load(d, num, &d->page_arena);
    if (!st || st->kind != PO_STREAM) {
        pdf_arena_release(&d->page_arena, m);
        return false;
    }
    const uint32_t n = (uint32_t)pdf_int(pdf_get(d, st, "N", &d->page_arena), 0);
    const uint32_t first =
        (uint32_t)pdf_int(pdf_get(d, st, "First", &d->page_arena), 0);
    uint32_t len = 0;
    uint8_t *data = pdf_stream_data(d, st, &len, NULL, &d->page_arena);
    pdf_arena_release(&d->page_arena, m);
    if (!data || !n || n > 100000u)
        return (free(data), false);
    uint32_t *offs = malloc(n * 2u * sizeof(uint32_t));
    if (!offs)
        return (free(data), false);
    pdf_lex_t L = {data, data + (first < len ? first : len), data};
    pdf_arena_t tmp = {0};
    for (uint32_t i = 0; i < n; i++) {
        const pdf_obj_t *a = pdf_parse_obj(d, &L, &tmp, true);
        const pdf_obj_t *b = pdf_parse_obj(d, &L, &tmp, true);
        offs[i] = (uint32_t)pdf_int(a, 0);
        offs[n + i] = (uint32_t)pdf_int(b, 0) + first;
    }
    pdf_arena_free(&tmp);
    d->ostm[s].num = num;
    d->ostm[s].data = data;
    d->ostm[s].len = len;
    d->ostm[s].first = first;
    d->ostm[s].n = n;
    d->ostm[s].nums = offs;
    d->ostm[s].offs = offs; // offs が先頭（free する方）
    d->ostm[s].age = ++d->cache_tick;
    *slot = s;
    return true;
}

pdf_obj_t *pdf_load(pdf_doc_t *d, uint32_t num, pdf_arena_t *a) {
    if (num >= d->nxref)
        return NULL;
    const pdf_xref_t *x = &d->xref[num];
    if (x->type == 1)
        return load_at(d, x->a, a);
    if (x->type == 2) {
        int s = 0;
        if (x->a == num || !ostm_open(d, x->a, &s))
            return NULL;
        uint32_t idx = x->b;
        const uint32_t n = d->ostm[s].n;
        if (idx >= n || d->ostm[s].nums[idx] != num) { // 番号で探し直す
            idx = n;
            for (uint32_t i = 0; i < n; i++)
                if (d->ostm[s].nums[i] == num) {
                    idx = i;
                    break;
                }
            if (idx == n)
                return NULL;
        }
        const uint32_t off = d->ostm[s].nums[n + idx];
        if (off >= d->ostm[s].len)
            return NULL;
        pdf_lex_t L = {d->ostm[s].data + off, d->ostm[s].data + d->ostm[s].len,
                       d->ostm[s].data};
        return pdf_parse_obj(d, &L, a, false);
    }
    return NULL;
}

pdf_obj_t *pdf_resolve(pdf_doc_t *d, pdf_obj_t *o, pdf_arena_t *a) {
    for (int k = 0; o && o->kind == PO_REF && k < 8; k++)
        o = pdf_load(d, o->u.ref.num, a);
    return o;
}

// ---- フィルタ ----
static uint8_t *unpredict(uint8_t *data, uint32_t *len, int pred, int colors,
                          int bpc, int cols) {
    if (pred < 10)
        return data; // TIFF の 2 は使われることが少ないのでそのまま
    const int bpp = (colors * bpc + 7) / 8;
    const uint32_t row = (uint32_t)((colors * bpc * cols + 7) / 8);
    const uint32_t nrows = *len / (row + 1u);
    uint8_t *out = malloc(nrows * row + 1u);
    if (!out)
        return data;
    uint8_t *prev = NULL;
    for (uint32_t r = 0; r < nrows; r++) {
        const uint8_t *in = data + r * (row + 1u);
        uint8_t *o = out + r * row;
        const int ft = in[0];
        in++;
        for (uint32_t i = 0; i < row; i++) {
            const int a = (i >= (uint32_t)bpp) ? o[i - bpp] : 0;
            const int b = prev ? prev[i] : 0;
            const int c = (prev && i >= (uint32_t)bpp) ? prev[i - bpp] : 0;
            int v = in[i];
            switch (ft) {
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4: {
                const int p = a + b - c;
                const int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
                v += (pa <= pb && pa <= pc) ? a : (pb <= pc) ? b : c;
                break;
            }
            default: break;
            }
            o[i] = (uint8_t)v;
        }
        prev = o;
    }
    free(data);
    *len = nrows * row;
    return out;
}

static uint8_t *lzw_decode(const uint8_t *s, uint32_t n, uint32_t *outn,
                           int early) {
    uint32_t cap = n * 3u + 1024u, o = 0;
    uint8_t *out = malloc(cap);
    uint16_t *pre = malloc(4096 * 2);
    uint8_t *ch = malloc(4096);
    uint16_t *ln = malloc(4096 * 2);
    if (!out || !pre || !ch || !ln) {
        free(out), free(pre), free(ch), free(ln);
        return NULL;
    }
    for (int i = 0; i < 256; i++)
        ch[i] = (uint8_t)i, ln[i] = 1, pre[i] = 0xFFFF;
    int next = 258, bits = 9, old = -1;
    uint32_t buf = 0, nb = 0, ip = 0;
    for (;;) {
        while (nb < (uint32_t)bits && ip < n)
            buf = (buf << 8) | s[ip++], nb += 8;
        if (nb < (uint32_t)bits)
            break;
        const int code = (int)((buf >> (nb - bits)) & ((1u << bits) - 1u));
        nb -= bits;
        if (code == 257)
            break;
        if (code == 256) {
            next = 258, bits = 9, old = -1;
            continue;
        }
        int cur = code;
        if (code >= next) {
            if (old < 0)
                break;
            cur = old;
        }
        // 書き出し
        const int L = ln[cur] + (code >= next ? 1 : 0);
        if (o + (uint32_t)L + 1u > cap) {
            cap = cap * 2u + (uint32_t)L;
            uint8_t *m = realloc(out, cap);
            if (!m)
                break;
            out = m;
        }
        int k = cur;
        for (int i = ln[cur] - 1; i >= 0; i--)
            out[o + (uint32_t)i] = ch[k], k = pre[k];
        const uint8_t first = out[o];
        if (code >= next)
            out[o + ln[cur]] = first;
        o += (uint32_t)L;
        if (old >= 0 && next < 4096) {
            pre[next] = (uint16_t)old;
            ch[next] = first;
            ln[next] = (uint16_t)(ln[old] + 1);
            next++;
        }
        old = code;
        if (next + early >= (1 << bits) && bits < 12)
            bits++;
    }
    free(pre), free(ch), free(ln);
    *outn = o;
    return out;
}

static uint8_t *a85_decode(const uint8_t *s, uint32_t n, uint32_t *outn) {
    uint8_t *out = malloc(n + 8u);
    if (!out)
        return NULL;
    uint32_t o = 0, v = 0;
    int k = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t c = s[i];
        if (c == '~')
            break;
        if (c == 'z' && k == 0) {
            memset(out + o, 0, 4), o += 4;
            continue;
        }
        if (c < '!' || c > 'u')
            continue;
        v = v * 85u + (uint32_t)(c - '!');
        if (++k == 5) {
            out[o++] = (uint8_t)(v >> 24), out[o++] = (uint8_t)(v >> 16);
            out[o++] = (uint8_t)(v >> 8), out[o++] = (uint8_t)v;
            v = 0, k = 0;
        }
    }
    if (k > 1) {
        for (int j = k; j < 5; j++)
            v = v * 85u + 84u;
        for (int j = 0; j < k - 1; j++)
            out[o++] = (uint8_t)(v >> (24 - 8 * j));
    }
    *outn = o;
    return out;
}

static uint8_t *ahx_decode(const uint8_t *s, uint32_t n, uint32_t *outn) {
    uint8_t *out = malloc(n / 2u + 2u);
    if (!out)
        return NULL;
    uint32_t o = 0;
    int hi = -1;
    for (uint32_t i = 0; i < n && s[i] != '>'; i++) {
        const int v = hexv(s[i]);
        if (v < 0)
            continue;
        if (hi < 0)
            hi = v;
        else
            out[o++] = (uint8_t)(hi * 16 + v), hi = -1;
    }
    if (hi >= 0)
        out[o++] = (uint8_t)(hi * 16);
    *outn = o;
    return out;
}

static uint8_t *rl_decode(const uint8_t *s, uint32_t n, uint32_t *outn) {
    uint32_t cap = n * 2u + 256u, o = 0;
    uint8_t *out = malloc(cap);
    if (!out)
        return NULL;
    uint32_t i = 0;
    while (i < n) {
        const int L = s[i++];
        if (L == 128)
            break;
        const uint32_t need = (L < 128) ? (uint32_t)L + 1u : 257u - (uint32_t)L;
        if (o + need > cap) {
            cap = cap * 2u + need;
            uint8_t *m = realloc(out, cap);
            if (!m)
                break;
            out = m;
        }
        if (L < 128) {
            for (uint32_t k = 0; k < need && i < n; k++)
                out[o++] = s[i++];
        } else if (i < n) {
            memset(out + o, s[i++], need);
            o += need;
        }
    }
    *outn = o;
    return out;
}

uint8_t *pdf_stream_data(pdf_doc_t *d, pdf_obj_t *stm, uint32_t *len,
                         bool *is_dct, pdf_arena_t *a) {
    if (is_dct)
        *is_dct = false;
    if (!stm || stm->kind != PO_STREAM)
        return NULL;
    uint32_t n = stm->u.stm.len;
    uint8_t *data = malloc(n + 1u);
    if (!data)
        return NULL;
    if (stm->u.stm.mem)
        memcpy(data, stm->u.stm.mem, n);
    else if (!pdf_read_at(d, stm->u.stm.off, data, n)) {
        free(data);
        return NULL;
    }
    if (stm->u.stm.num && d->crypt.on)
        pdf_crypt_buf(d, stm->u.stm.num == 0xFFFFFFFFu ? 0 : stm->u.stm.num, stm->u.stm.gen,
                      false, data, &n);
    data[n] = 0;
    pdf_obj_t *f = pdf_get(d, stm, "Filter", a);
    if (!f)
        f = pdf_get(d, stm, "F", a); // インラインの画像
    pdf_obj_t *p = pdf_get(d, stm, "DecodeParms", a);
    if (!p)
        p = pdf_get(d, stm, "DP", a);
    const uint32_t nf = !f ? 0 : (f->kind == PO_ARR) ? f->u.arr.n : 1;
    for (uint32_t i = 0; i < nf; i++) {
        pdf_obj_t *fn = (f->kind == PO_ARR) ? pdf_resolve(d, f->u.arr.v[i], a) : f;
        pdf_obj_t *pp = !p ? NULL
                        : (p->kind == PO_ARR)
                            ? (i < p->u.arr.n ? pdf_resolve(d, p->u.arr.v[i], a)
                                              : NULL)
                            : p;
        if (!fn || fn->kind != PO_NAME)
            break;
        const char *nm = fn->u.str.s;
        uint8_t *out = NULL;
        uint32_t on = 0;
        if (!strcmp(nm, "FlateDecode") || !strcmp(nm, "Fl")) {
            // 画像なら展開後の大きさが分かる（入らないと展開をやり直すので、見込みを渡す）
            d->inflate_hint = 0;
            const int32_t iw = pdf_int(pdf_get(d, stm, "Width", a), 0);
            const int32_t ih = pdf_int(pdf_get(d, stm, "Height", a), 0);
            if (iw > 0 && ih > 0 && (int64_t)iw * ih < 64000000) {
                const int32_t bpc = pdf_int(pdf_get(d, stm, "BitsPerComponent", a), 8);
                d->inflate_hint = (uint32_t)(((int64_t)iw * 4 * (bpc > 8 ? 2 : 1) + 1) * ih);
            }
            if (!d->inflate(data, n, &out, &on))
                out = NULL;
        } else if (!strcmp(nm, "LZWDecode") || !strcmp(nm, "LZW")) {
            out = lzw_decode(data, n, &on,
                             pdf_int(pdf_get(d, pp, "EarlyChange", a), 1));
        } else if (!strcmp(nm, "ASCII85Decode") || !strcmp(nm, "A85")) {
            out = a85_decode(data, n, &on);
        } else if (!strcmp(nm, "ASCIIHexDecode") || !strcmp(nm, "AHx")) {
            out = ahx_decode(data, n, &on);
        } else if (!strcmp(nm, "RunLengthDecode") || !strcmp(nm, "RL")) {
            out = rl_decode(data, n, &on);
        } else if (!strcmp(nm, "DCTDecode") || !strcmp(nm, "DCT")) {
            if (is_dct)
                *is_dct = true;
            break; // JPEG はそのまま返す（画像の所で展開）
        } else {
            pdf_set_why(d, "filter %s", nm);
            free(data);
            return NULL;
        }
        free(data);
        if (!out)
            return NULL;
        data = out;
        n = on;
        if (pp && (!strcmp(nm, "FlateDecode") || !strcmp(nm, "Fl") ||
                   !strcmp(nm, "LZWDecode") || !strcmp(nm, "LZW"))) {
            const int pred = pdf_int(pdf_get(d, pp, "Predictor", a), 1);
            if (pred > 1)
                data = unpredict(data, &n, pred,
                                 pdf_int(pdf_get(d, pp, "Colors", a), 1),
                                 pdf_int(pdf_get(d, pp, "BitsPerComponent", a), 8),
                                 pdf_int(pdf_get(d, pp, "Columns", a), 1));
        }
    }
    *len = n;
    return data;
}

// ---- 相互参照 ----
static bool xref_grow(pdf_doc_t *d, uint32_t n) {
    if (n <= d->nxref)
        return true;
    if (n > 8000000u)
        return false;
    if (n > d->xcap) {
        // 1 つずつ広げると、番号の順に入れるたびに写し直して遅い（718 頁の文書で 22 秒）
        uint32_t nc = d->xcap ? d->xcap * 2u : 1024u;
        if (nc < n)
            nc = n;
        pdf_xref_t *x = realloc(d->xref, nc * sizeof *x);
        if (!x)
            return false;
        memset(x + d->xcap, 0, (nc - d->xcap) * sizeof *x);
        d->xref = x;
        d->xcap = nc;
    }
    d->nxref = n;
    return true;
}

static void set_x(pdf_doc_t *d, uint32_t num, uint8_t type, uint32_t a,
                  uint32_t b, uint16_t gen) {
    if (!xref_grow(d, num + 1u))
        return;
    pdf_xref_t *x = &d->xref[num];
    if (x->type != 0 || x->gen == 0xFFFF) // 新しい方が先に入る。消した印も残す
        return;
    if (type == 0) {
        x->gen = 0xFFFF;
        return;
    }
    x->type = type, x->a = a, x->b = b, x->gen = gen;
}

static uint64_t rd_be(const uint8_t *p, int w) {
    uint64_t v = 0;
    for (int i = 0; i < w; i++)
        v = (v << 8) | p[i];
    return v;
}

static pdf_obj_t *read_xref_section(pdf_doc_t *d, uint32_t off);

static pdf_obj_t *read_xref_stream(pdf_doc_t *d, uint32_t off) {
    pdf_obj_t *st = load_at(d, off, &d->doc_arena);
    if (!st || st->kind != PO_STREAM)
        return NULL;
    pdf_obj_t *dict = st->u.stm.dict;
    const pdf_obj_t *W = pdf_get(d, dict, "W", &d->doc_arena);
    if (!W || W->kind != PO_ARR || W->u.arr.n < 3)
        return NULL;
    int w[3];
    for (int i = 0; i < 3; i++)
        w[i] = pdf_int(W->u.arr.v[i], 0);
    const int rw = w[0] + w[1] + w[2];
    const uint32_t size = (uint32_t)pdf_int(pdf_get(d, dict, "Size", &d->doc_arena), 0);
    uint32_t len = 0;
    uint8_t *data = pdf_stream_data(d, st, &len, NULL, &d->doc_arena);
    if (!data || rw <= 0)
        return (free(data), NULL);
    pdf_obj_t *idx = pdf_get(d, dict, "Index", &d->doc_arena);
    uint32_t pos = 0;
    const uint32_t ni = (idx && idx->kind == PO_ARR) ? idx->u.arr.n / 2u : 1u;
    for (uint32_t s = 0; s < ni; s++) {
        uint32_t start = 0, cnt = size;
        if (idx && idx->kind == PO_ARR) {
            start = (uint32_t)pdf_int(idx->u.arr.v[s * 2u], 0);
            cnt = (uint32_t)pdf_int(idx->u.arr.v[s * 2u + 1u], 0);
        }
        for (uint32_t i = 0; i < cnt && pos + (uint32_t)rw <= len; i++) {
            const uint8_t *r = data + pos;
            pos += (uint32_t)rw;
            const uint32_t t = w[0] ? (uint32_t)rd_be(r, w[0]) : 1u;
            const uint32_t f2 = (uint32_t)rd_be(r + w[0], w[1]);
            const uint32_t f3 = (uint32_t)rd_be(r + w[0] + w[1], w[2]);
            if (t == 1)
                set_x(d, start + i, 1, f2, 0, (uint16_t)f3);
            else if (t == 2)
                set_x(d, start + i, 2, f2, f3, 0);
            else if (t == 0)
                set_x(d, start + i, 0, 0, 0, 0);
        }
    }
    free(data);
    return dict;
}

static pdf_obj_t *read_xref_table(pdf_doc_t *d, uint32_t off) {
    // "xref" の後ろ: 区切りごとに "start count" の行と、20 バイトの行が count 本
    uint32_t p = off + 4;
    char line[64];
    for (int guard = 0; guard < 100000; guard++) {
        const uint32_t n = (p + 63u <= d->io.size) ? 63u : d->io.size - p;
        if (!n || !pdf_read_at(d, p, line, n))
            return NULL;
        line[n] = 0;
        uint32_t i = 0;
        while (i < n && is_ws((uint8_t)line[i]))
            i++;
        if (!strncmp(line + i, "trailer", 7)) {
            p += i + 7u;
            uint32_t len = 4096;
            if (p + len > d->io.size)
                len = d->io.size - p;
            uint8_t *buf = malloc(len + 1u);
            if (!buf || !pdf_read_at(d, p, buf, len))
                return (free(buf), NULL);
            buf[len] = 0;
            pdf_lex_t L = {buf, buf + len, buf};
            pdf_obj_t *t = pdf_parse_obj(d, &L, &d->doc_arena, true);
            free(buf);
            return (t && t->kind == PO_DICT) ? t : NULL;
        }
        uint32_t v[2] = {0, 0};
        for (int k = 0; k < 2; k++) {
            while (i < n && (line[i] == ' ' || line[i] == '\t'))
                i++;
            if (i >= n || line[i] < '0' || line[i] > '9')
                return NULL;
            while (i < n && line[i] >= '0' && line[i] <= '9')
                v[k] = v[k] * 10u + (uint32_t)(line[i++] - '0');
        }
        while (i < n && is_ws((uint8_t)line[i]))
            i++;
        p += i;
        const uint32_t start = v[0], cnt = v[1];
        if (cnt > 8000000u)
            return NULL;
        uint8_t *rows = malloc(cnt * 20u + 1u);
        if (!rows || (cnt && !pdf_read_at(d, p, rows, cnt * 20u)))
            return (free(rows), NULL);
        for (uint32_t k = 0; k < cnt; k++) {
            const char *r = (const char *)rows + k * 20u;
            char tmp[21];
            memcpy(tmp, r, 20);
            tmp[20] = 0;
            const uint32_t o = (uint32_t)strtoul(tmp, NULL, 10);
            const uint32_t g = (uint32_t)strtoul(tmp + 11, NULL, 10);
            if (tmp[17] == 'n' && o)
                set_x(d, start + k, 1, o, 0, (uint16_t)g);
            else
                set_x(d, start + k, 0, 0, 0, 0);
        }
        free(rows);
        p += cnt * 20u;
    }
    return NULL;
}

static pdf_obj_t *read_xref_section(pdf_doc_t *d, uint32_t off) {
    char hd[8] = {0};
    if (!pdf_read_at(d, off, hd, (off + 4 <= d->io.size) ? 4 : 0))
        return NULL;
    if (!memcmp(hd, "xref", 4)) {
        pdf_obj_t *t = read_xref_table(d, off);
        if (t) { // 混ぜた形（XRefStm）
            const pdf_obj_t *xs = pdf_get_raw(t, "XRefStm");
            if (xs && xs->kind == PO_INT)
                read_xref_stream(d, (uint32_t)xs->u.i);
        }
        return t;
    }
    return read_xref_stream(d, off);
}

// 壊れた相互参照: ファイルを頭から読んで "n g obj" を拾う
static bool rebuild_xref(pdf_doc_t *d) {
    const uint32_t chunk = 65536;
    uint8_t *buf = malloc(chunk + 32u);
    if (!buf)
        return false;
    for (uint32_t off = 0; off < d->io.size; off += chunk) {
        uint32_t n = chunk + 32u;
        if (off + n > d->io.size)
            n = d->io.size - off;
        if (!pdf_read_at(d, off, buf, n))
            break;
        for (uint32_t i = 0; i + 4 < n && i < chunk; i++) {
            if (buf[i] == 'o' && buf[i + 1] == 'b' && buf[i + 2] == 'j' &&
                i >= 4) {
                // 前へ戻って "n g "
                int j = (int)i - 1;
                while (j >= 0 && is_ws(buf[j]))
                    j--;
                int ge = j;
                while (j >= 0 && buf[j] >= '0' && buf[j] <= '9')
                    j--;
                if (j == ge)
                    continue;
                while (j >= 0 && is_ws(buf[j]))
                    j--;
                int ne = j;
                while (j >= 0 && buf[j] >= '0' && buf[j] <= '9')
                    j--;
                if (j == ne)
                    continue;
                uint32_t num = 0;
                for (int k = j + 1; k <= ne; k++)
                    num = num * 10u + (buf[k] - '0');
                if (num < 8000000u && xref_grow(d, num + 1u)) {
                    d->xref[num].type = 1;
                    d->xref[num].a = off + (uint32_t)(j + 1);
                }
            }
            if (buf[i] == 't' && !memcmp(buf + i, "trailer", 7) && !d->trailer) {
                pdf_lex_t L = {buf + i + 7, buf + n, buf};
                d->trailer = pdf_parse_obj(d, &L, &d->doc_arena, true);
            }
        }
    }
    free(buf);
    if (!d->trailer) { // /Root を持つ辞書を探す（相互参照のストリームの辞書など）
        for (uint32_t i = 1; i < d->nxref; i++) {
            if (d->xref[i].type != 1)
                continue;
            pdf_obj_t *o = load_at(d, d->xref[i].a, &d->doc_arena);
            if (o && pdf_get_raw(o, "Root")) {
                d->trailer = (o->kind == PO_STREAM) ? o->u.stm.dict : o;
                break;
            }
        }
    }
    return d->trailer != NULL;
}

// ---- ページの一覧 ----
// 引き継ぐ値（Resources・MediaBox・CropBox・Rotate）を親から子へ写す
static void inherit(pdf_doc_t *d, pdf_obj_t *node, pdf_obj_t *k) {
    static const char *const inh[4] = {"Resources", "MediaBox", "CropBox", "Rotate"};
    for (int j = 0; j < 4; j++) {
        if (pdf_get_raw(k, inh[j]))
            continue;
        pdf_obj_t *v = pdf_get_raw(node, inh[j]);
        if (!v)
            continue;
        const uint32_t n = k->u.dict.n;
        pdf_obj_t **nk = pdf_alloc(&d->doc_arena, (n + 1u) * sizeof *nk);
        pdf_obj_t **nv = pdf_alloc(&d->doc_arena, (n + 1u) * sizeof *nv);
        pdf_obj_t *kn = mk(&d->doc_arena, PO_NAME);
        if (!nk || !nv || !kn)
            continue;
        memcpy(nk, k->u.dict.k, n * sizeof *nk);
        memcpy(nv, k->u.dict.v, n * sizeof *nv);
        kn->u.str.s = (char *)inh[j];
        kn->u.str.len = (uint32_t)strlen(inh[j]);
        nk[n] = kn, nv[n] = v;
        k->u.dict.k = nk, k->u.dict.v = nv, k->u.dict.n = n + 1u;
    }
}

static bool is_page_node(pdf_doc_t *d, pdf_obj_t *node) {
    const pdf_obj_t *kids = pdf_get(d, node, "Kids", &d->doc_arena);
    return !(kids && kids->kind == PO_ARR &&
             !pdf_is_name(pdf_get(d, node, "Type", &d->doc_arena), "Page"));
}

// 頁 i を、頁の木の Count をたどって見つける（開くときに全部の頁を読まない。718 頁で 4.5 秒かかっていた）。
// たどる途中で読んだ同じ親の頁は表に入れておく
pdf_obj_t *pdf_page_obj(pdf_doc_t *d, uint32_t i) {
    if (i >= d->npages)
        return NULL;
    if (d->pages[i])
        return d->pages[i];
    pdf_obj_t *node = d->pages_root;
    uint32_t base = 0; // node の最初の頁の番号
    for (int depth = 0; node && depth < 32; depth++) {
        pdf_obj_t *kids = pdf_get(d, node, "Kids", &d->doc_arena);
        if (!kids || kids->kind != PO_ARR)
            return NULL;
        pdf_obj_t *next = NULL;
        uint32_t at = base;
        for (uint32_t j = 0; j < kids->u.arr.n; j++) {
            pdf_obj_t *k = pdf_resolve(d, kids->u.arr.v[j], &d->doc_arena);
            if (!k || k->kind != PO_DICT)
                continue;
            if (is_page_node(d, k)) {
                if (at < d->npages && !d->pages[at]) {
                    inherit(d, node, k);
                    d->pages[at] = k;
                }
                if (at == i)
                    return k;
                at++;
                continue;
            }
            const int32_t c = pdf_int(pdf_get(d, k, "Count", &d->doc_arena), -1);
            if (c < 0)
                return NULL;
            if (i < at + (uint32_t)c) {
                inherit(d, node, k);
                next = k;
                base = at;
                break;
            }
            at += (uint32_t)c;
        }
        node = next;
    }
    return NULL;
}

static void add_pages(pdf_doc_t *d, pdf_obj_t *node, int depth, uint32_t *cap) {
    if (!node || depth > 32)
        return;
    pdf_obj_t *kids = pdf_get(d, node, "Kids", &d->doc_arena);
    if (!is_page_node(d, node)) {
        for (uint32_t i = 0; i < kids->u.arr.n; i++) {
            pdf_obj_t *k = pdf_resolve(d, kids->u.arr.v[i], &d->doc_arena);
            if (k && k->kind == PO_DICT) {
                inherit(d, node, k);
                add_pages(d, k, depth + 1, cap);
            }
        }
        return;
    }
    if (d->npages >= *cap) {
        const uint32_t nc = *cap ? *cap * 2u : 64u;
        pdf_obj_t **m = realloc(d->pages, nc * sizeof *m);
        if (!m)
            return;
        d->pages = m;
        *cap = nc;
    }
    d->pages[d->npages++] = node;
}

bool pdf_open(pdf_doc_t *d, const pdf_io_t *io, pdf_inflate_fn inflate) {
    uint32_t (*now)(void) = d->now_ms;
    memset(d, 0, sizeof *d);
    d->now_ms = now;
    const uint32_t t0 = now ? now() : 0;
    d->io = *io;
    d->inflate = inflate;
    d->cache = malloc(CL * 16u);
    if (!d->cache) {
        d->why = "no memory";
        return false;
    }
    // startxref
    uint32_t tail = (d->io.size < 2048u) ? d->io.size : 2048u;
    char *buf = malloc(tail + 1u);
    if (!buf || !pdf_read_at(d, d->io.size - tail, buf, tail)) {
        free(buf);
        d->why = "cannot read the file";
        return false;
    }
    buf[tail] = 0;
    uint32_t sx = 0;
    for (int i = (int)tail - 9; i >= 0; i--)
        if (!memcmp(buf + i, "startxref", 9)) {
            sx = (uint32_t)strtoul(buf + i + 9, NULL, 10);
            break;
        }
    free(buf);
    uint32_t off = sx;
    for (int guard = 0; off && guard < 64; guard++) {
        pdf_obj_t *t = read_xref_section(d, off);
        if (!t)
            break;
        if (!d->trailer)
            d->trailer = t;
        const pdf_obj_t *prev = pdf_get_raw(t, "Prev");
        const uint32_t np = (uint32_t)pdf_int(prev, 0);
        if (!prev || np == off)
            break;
        off = np;
    }
    const uint32_t t1 = now ? now() : 0;
    d->t_xref = t1 - t0;
    pdf_obj_t *root = d->trailer ? pdf_get(d, d->trailer, "Root", &d->doc_arena) : NULL;
    if (!root) {
        free(d->xref);
        d->xref = NULL;
        d->nxref = 0;
        d->xcap = 0;
        d->trailer = NULL;
        if (!rebuild_xref(d)) {
            d->why = "not a PDF (no trailer)";
            return false;
        }
        root = pdf_get(d, d->trailer, "Root", &d->doc_arena);
    }
    pdf_obj_t *enc = pdf_get_raw(d->trailer, "Encrypt");
    if (enc && !pdf_crypt_init(d, enc))
        return false;
    if (enc) // Root は暗号を入れる前に読んだので読み直す
        root = pdf_get(d, d->trailer, "Root", &d->doc_arena);
    pdf_obj_t *pages = pdf_get(d, root, "Pages", &d->doc_arena);
    const uint32_t t2 = now ? now() : 0;
    d->t_root = t2 - t1;
    // Count があれば頁は使うときに読む。無い・おかしいときは木を全部たどる
    const int32_t cnt = pdf_int(pdf_get(d, pages, "Count", &d->doc_arena), -1);
    if (pages && pages->kind == PO_DICT && cnt > 0 && cnt < 1000000) {
        d->pages = calloc((size_t)cnt, sizeof *d->pages);
        if (d->pages) {
            d->npages = (uint32_t)cnt;
            d->pages_root = pages;
            if (!pdf_page_obj(d, 0)) { // 頁 1 が見つからなければ全部たどる
                free(d->pages);
                d->pages = NULL;
                d->npages = 0;
                d->pages_root = NULL;
            }
        }
    }
    uint32_t cap = 0;
    if (!d->npages)
        add_pages(d, pages, 0, &cap);
    d->t_pages = (now ? now() : 0) - t2;
    if (!d->npages) {
        d->why = "no pages";
        return false;
    }
    return true;
}

void pdf_close(pdf_doc_t *d) {
    pdf_font_free_all(d);
    for (int i = 0; i < 2; i++) {
        free(d->ostm[i].data);
        free(d->ostm[i].offs);
    }
    free(d->pages);
    free(d->ldbuf);
    free(d->xref);
    free(d->cache);
    pdf_arena_free(&d->page_arena);
    pdf_arena_free(&d->doc_arena);
    memset(d, 0, sizeof *d);
}
