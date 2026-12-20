// sgas_obj.c — sgas の -c（ELF32 の再配置可能オブジェクト）の書き手（2026-12-19、MIT License）
#include "sgas_obj.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *name;
    uint32_t value;
    int sec;
    bool global, func, used;
    uint32_t index; // 記号の表の番号
    uint32_t stroff;
} so_sym_t;
typedef struct {
    uint32_t off, type;
    int sym;
    int32_t add;
} so_rel_t;

struct sgas_obj {
    uint16_t machine;
    uint32_t flags;
    bool be, oom;
    so_sym_t *syms;
    int nsym, capsym;
    so_rel_t *rels;
    int nrel, caprel;
};

typedef struct {
    uint8_t *d;
    uint32_t len, cap;
    bool be, oom;
} so_buf_t;

static void so_put(so_buf_t *b, const void *p, uint32_t n) {
    if (b->oom || (n == 0u)) return;
    if (n > (b->cap - b->len)) {
        uint32_t nc = (b->cap != 0u) ? b->cap : 1024u;
        while ((nc - b->len) < n) nc *= 2u;
        uint8_t *nd = (uint8_t *)realloc(b->d, nc);
        if (nd == NULL) {
            b->oom = true;
            return;
        }
        b->d = nd;
        b->cap = nc;
    }
    memcpy((b->d + b->len), p, n);
    b->len += n;
}
static void so_16(so_buf_t *b, uint32_t v) {
    const uint8_t le[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
    const uint8_t be[2] = {(uint8_t)(v >> 8), (uint8_t)v};
    so_put(b, (b->be ? be : le), 2u);
}
static void so_32(so_buf_t *b, uint32_t v) {
    if (b->be) {
        so_16(b, (v >> 16));
        so_16(b, v);
    } else {
        so_16(b, v);
        so_16(b, (v >> 16));
    }
}
static void so_align4(so_buf_t *b) {
    static const uint8_t z[4] = {0};
    so_put(b, z, ((4u - (b->len & 3u)) & 3u));
}

sgas_obj_t *sgas_obj_new(uint16_t machine, uint32_t flags, bool big_endian) {
    sgas_obj_t *o = (sgas_obj_t *)calloc(1, sizeof(*o));
    if (o == NULL) return NULL;
    o->machine = machine;
    o->flags = flags;
    o->be = big_endian;
    return o;
}
void sgas_obj_free(sgas_obj_t *o) {
    if (o == NULL) return;
    for (int i = 0; i < o->nsym; i++) free(o->syms[i].name);
    free(o->syms);
    free(o->rels);
    free(o);
}

static int so_sym(sgas_obj_t *o, const char *name, size_t n) {
    for (int i = 0; i < o->nsym; i++) {
        if ((strncmp(o->syms[i].name, name, n) == 0) && (o->syms[i].name[n] == '\0')) return i;
    }
    if (o->nsym == o->capsym) {
        const int nc = ((o->capsym != 0) ? (o->capsym * 2) : 64);
        so_sym_t *ns = (so_sym_t *)realloc(o->syms, ((size_t)nc * sizeof(*ns)));
        if (ns == NULL) {
            o->oom = true;
            return -1;
        }
        o->syms = ns;
        o->capsym = nc;
    }
    char *nm = (char *)malloc(n + 1u);
    if (nm == NULL) {
        o->oom = true;
        return -1;
    }
    memcpy(nm, name, n);
    nm[n] = '\0';
    so_sym_t *s = &o->syms[o->nsym];
    memset(s, 0, sizeof(*s));
    s->name = nm;
    return o->nsym++;
}

void sgas_obj_global(sgas_obj_t *o, const char *names) {
    const char *p = names;
    while (*p != '\0') {
        const size_t sep = strspn(p, " \t\r\n,");
        p += sep;
        const size_t n = strcspn(p, " \t\r\n,");
        if (n == 0u) break;
        const int i = so_sym(o, p, n);
        if (i >= 0) o->syms[i].global = true;
        p += n;
    }
}
void sgas_obj_define(sgas_obj_t *o, const char *name, int sec, uint32_t value, bool func) {
    const int i = so_sym(o, name, strlen(name));
    if (i < 0) return;
    o->syms[i].sec = sec;
    o->syms[i].value = value;
    o->syms[i].func = func;
}
void sgas_obj_reloc(sgas_obj_t *o, uint32_t off, uint32_t type, const char *sym, int32_t add) {
    const int i = so_sym(o, sym, strlen(sym));
    if (i < 0) return;
    if (o->nrel == o->caprel) {
        const int nc = ((o->caprel != 0) ? (o->caprel * 2) : 64);
        so_rel_t *nr = (so_rel_t *)realloc(o->rels, ((size_t)nc * sizeof(*nr)));
        if (nr == NULL) {
            o->oom = true;
            return;
        }
        o->rels = nr;
        o->caprel = nc;
    }
    o->syms[i].used = true;
    so_rel_t *r = &o->rels[o->nrel++];
    r->off = off;
    r->type = type;
    r->sym = i;
    r->add = add;
}

static void so_shdr(so_buf_t *b, uint32_t name, uint32_t type, uint32_t flags, uint32_t off,
                    uint32_t size, uint32_t link, uint32_t info, uint32_t align, uint32_t ent) {
    so_32(b, name);
    so_32(b, type);
    so_32(b, flags);
    so_32(b, 0u);
    so_32(b, off);
    so_32(b, size);
    so_32(b, link);
    so_32(b, info);
    so_32(b, align);
    so_32(b, ent);
}

bool sgas_obj_write(sgas_obj_t *o, const uint8_t *text, uint32_t len, uint32_t align,
                    uint32_t bss_size, const char *path, sgas_obj_error_fn errfn) {
    // 節: 0 空・1 .text・2 .bss・3 .rela.text・4 .symtab・5 .strtab・6 .shstrtab
    static const char k_names[] = "\0.text\0.bss\0.rela.text\0.symtab\0.strtab\0.shstrtab";
    enum { N_TEXT = 1, N_BSS = 7, N_RELA = 12, N_SYM = 23, N_STR = 31, N_SHSTR = 39 };
    so_buf_t f = {.be = o->be};
    so_buf_t st = {.be = o->be};
    static const uint8_t ident[16] = {0x7F, 'E', 'L', 'F', 1, 1, 1};
    so_put(&f, ident, 16u);
    if (o->be && !f.oom) f.d[5] = 2u;
    so_16(&f, 1u); // ET_REL
    so_16(&f, o->machine);
    so_32(&f, 1u);
    so_32(&f, 0u);
    so_32(&f, 0u);
    const uint32_t shoff_at = f.len;
    so_32(&f, 0u); // e_shoff は最後に
    so_32(&f, o->flags);
    so_16(&f, 52u);
    so_16(&f, 0u);
    so_16(&f, 0u);
    so_16(&f, 40u);
    so_16(&f, 7u);
    so_16(&f, 6u);
    while ((f.len & 15u) != 0u) {
        const uint8_t z = 0u;
        so_put(&f, &z, 1u);
        if (f.oom) break;
    }
    const uint32_t text_off = f.len;
    so_put(&f, text, len);
    so_align4(&f);

    // 記号の番号: 局所 -> 大域・未定義の順（ELF の決まり）
    const uint8_t nul = 0u;
    so_put(&st, &nul, 1u);
    uint32_t idx = 1u;
    uint32_t first_global = 1u;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) first_global = idx;
        for (int i = 0; i < o->nsym; i++) {
            so_sym_t *s = &o->syms[i];
            const bool undef = (s->sec == SGAS_SEC_UNDEF);
            if (undef && !s->used) continue;
            const bool glob = (s->global || undef);
            if (glob != (pass == 1)) continue;
            s->index = idx++;
            s->stroff = st.len;
            so_put(&st, s->name, (uint32_t)(strlen(s->name) + 1u));
        }
    }
    const uint32_t rela_off = f.len;
    for (int i = 0; i < o->nrel; i++) {
        const so_rel_t *r = &o->rels[i];
        so_32(&f, r->off);
        so_32(&f, ((o->syms[r->sym].index << 8) | (r->type & 0xFFu)));
        so_32(&f, (uint32_t)r->add);
    }
    const uint32_t sym_off = f.len;
    static const uint8_t zsym[16] = {0};
    so_put(&f, zsym, 16u);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < o->nsym; i++) {
            const so_sym_t *s = &o->syms[i];
            const bool undef = (s->sec == SGAS_SEC_UNDEF);
            const bool glob = (s->global || undef);
            if ((undef && !s->used) || (glob != (pass == 1))) continue;
            so_32(&f, s->stroff);
            so_32(&f, s->value);
            so_32(&f, 0u);
            const uint8_t info[2] = {(uint8_t)((glob ? 0x10u : 0u) | (s->func ? 2u : 0u)), 0u};
            so_put(&f, info, 2u);
            so_16(&f, (uint32_t)s->sec);
        }
    }
    const uint32_t str_off = f.len;
    so_put(&f, st.d, st.len);
    const uint32_t shstr_off = f.len;
    so_put(&f, k_names, (uint32_t)sizeof(k_names));
    so_align4(&f);
    const uint32_t sh_off = f.len;
    so_shdr(&f, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u);
    so_shdr(&f, N_TEXT, 1u, 6u, text_off, len, 0u, 0u, align, 0u); // ALLOC | EXECINSTR
    so_shdr(&f, N_BSS, 8u, 3u, text_off, bss_size, 0u, 0u, align, 0u);
    so_shdr(&f, N_RELA, 4u, 0u, rela_off, (sym_off - rela_off), 4u, 1u, 4u, 12u);
    so_shdr(&f, N_SYM, 2u, 0u, sym_off, (str_off - sym_off), 5u, first_global, 4u, 16u);
    so_shdr(&f, N_STR, 3u, 0u, str_off, st.len, 0u, 0u, 1u, 0u);
    so_shdr(&f, N_SHSTR, 3u, 0u, shstr_off, (uint32_t)sizeof(k_names), 0u, 0u, 1u, 0u);

    bool ok = !(o->oom || f.oom || st.oom);
    char msg[512];
    msg[0] = '\0';
    if (!ok) {
        snprintf(msg, sizeof(msg), "sgas: error: out of memory\n");
    } else {
        so_buf_t so = {.be = o->be};
        so_32(&so, sh_off);
        if (so.oom) ok = false;
        else memcpy((f.d + shoff_at), so.d, 4u);
        free(so.d);
        FILE *fp = (ok ? fopen(path, "wb") : NULL);
        if (fp == NULL) {
            snprintf(msg, sizeof(msg), "sgas: cannot open '%s' for writing\n", path);
            ok = false;
        } else {
            if (fwrite(f.d, 1, f.len, fp) != f.len) ok = false;
            if (fclose(fp) != 0) ok = false;
            if (!ok) snprintf(msg, sizeof(msg), "sgas: cannot write '%s'\n", path);
        }
    }
    if ((msg[0] != '\0') && (errfn != NULL)) errfn(msg);
    free(f.d);
    free(st.d);
    return ok;
}
