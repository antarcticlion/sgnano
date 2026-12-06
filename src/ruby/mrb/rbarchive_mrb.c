// Ruby の Machine::Archive（2026-11-17、src/archive/arcfw.h。MicroPython の machine.Archive・SG BASIC の Machine.Arc* と同じ口）
//   Machine::Archive.compress(s, fmt = GZIP, level = 6)      -> String
//   Machine::Archive.decompress(s, fmt = nil)                -> String（fmt = nil は頭のバイトから）
//   Machine::Archive.compress_file(in, out, fmt = GZIP, level = 6) / decompress_file(in, out)
//   Machine::Archive.list(path)                              -> [{name:, size:, csize:, mtime:, crc:, dir:}, ...]
//   Machine::Archive.extract(path, dest = ".", only = nil)   -> 書いたファイルの数
//   Machine::Archive.create(path, paths, method = nil, level = 6) -> 入れた項目の数（形は path の名前から: .zip .7z .tar .tar.gz ...）
// 誤りは RuntimeError（理由つき）。ESC で止まる。
#include <string.h>
#include "mruby.h"
#include "mruby/array.h"
#include "mruby/hash.h"
#include "mruby/string.h"
#include "archive/arcfw.h"
#include "ruby/rbfh.h"
#include "ruby/rbrun.h"

static void raise_arc(mrb_state *mrb, const char *what, int e) {
    const char *w = arcfw_last_why();
    mrb_raisef(mrb, E_RUNTIME_ERROR, "%s: %s", what, (w ? w : arc_strerror(e)));
}
static bool tick(void *u, uint64_t in, uint64_t out, const char *name) {
    (void)u;
    (void)in;
    (void)out;
    (void)name;
    return (!rb_stop_requested());
}
static void path_arg(mrb_state *mrb, const char *in, char *abs) {
    if ((!rbfh_resolve(in, abs)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "invalid path: %s", in);
}

static mrb_value a_compress(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_value s;
    mrb_int fmt = ARC_GZIP, level = 6;
    mrb_get_args(mrb, "S|ii", (&s), (&fmt), (&level));
    if (((fmt < 0) || (fmt >= ARC_FMT_COUNT)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "unknown format");
    const uint32_t n = (uint32_t)RSTRING_LEN(s);
    uint32_t cap = (((n + (n / 8u)) +
                     1024u)); // 縮まないものでも入る大きさ（頭・終わりの分も）
    mrb_value o = mrb_str_new(mrb, NULL, (mrb_int)cap);
    uint32_t got = 0;
    const int e = arcfw_mem(true, (arc_fmt_t)fmt, (int)level, RSTRING_PTR(s), n,
                            RSTRING_PTR(o), cap, (&got));
    if (e)
        raise_arc(mrb, "Archive.compress", e);
    mrb_str_resize(mrb, o, (mrb_int)got);
    return o;
}
static mrb_value a_decompress(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_value s, f = mrb_nil_value();
    mrb_get_args(mrb, "S|o", (&s), (&f));
    const uint32_t n = (uint32_t)RSTRING_LEN(s);
    int fmt = ((mrb_nil_p(f) ? arc_detect((const uint8_t *)RSTRING_PTR(s), n)
                             : (int)mrb_integer(f)));
    if (((fmt < 0) || (fmt >= ARC_FMT_COUNT)))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "unknown format (give one of Machine::Archive::GZIP etc.)");
    // 伸張後の大きさは分からないので、入らなければ倍にしてやり直す（4MB まで）
    for (uint32_t cap = ((n * 4u) + 4096u);; (cap *= 2u)) {
        if ((cap > ((4u * 1024u) * 1024u)))
            cap = (((4u * 1024u) * 1024u));
        mrb_value o = mrb_str_new(mrb, NULL, (mrb_int)cap);
        uint32_t got = 0;
        const int e = arcfw_mem(false, (arc_fmt_t)fmt, 0, RSTRING_PTR(s), n,
                                RSTRING_PTR(o), cap, (&got));
        if ((!e)) {
            mrb_str_resize(mrb, o, (mrb_int)got);
            return o;
        }
        if (((e != ARC_EINVAL) || (cap >= ((4u * 1024u) * 1024u))))
            raise_arc(mrb, "Archive.decompress",
                      ((e == ARC_EINVAL) ? ARC_ENOMEM : e));
    }
}
static mrb_value a_compress_file(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *in, *out;
    mrb_int fmt = ARC_GZIP, level = 6;
    mrb_get_args(mrb, "zz|ii", (&in), (&out), (&fmt), (&level));
    char ai[RBFH_PATH], ao[RBFH_PATH];
    path_arg(mrb, in, ai);
    path_arg(mrb, out, ao);
    if (((fmt < 0) || (fmt >= ARC_FMT_COUNT)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "unknown format");
    const int e = arcfw_file(true, (int)fmt, (int)level, ai, ao, tick, NULL);
    if (e)
        raise_arc(mrb, "Archive.compress_file", e);
    return mrb_true_value();
}
static mrb_value a_decompress_file(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *in, *out;
    mrb_get_args(mrb, "zz", (&in), (&out));
    char ai[RBFH_PATH], ao[RBFH_PATH];
    path_arg(mrb, in, ai);
    path_arg(mrb, out, ao);
    const int e = arcfw_file(false, -1, 0, ai, ao, tick, NULL);
    if (e)
        raise_arc(mrb, "Archive.decompress_file", e);
    return mrb_true_value();
}
typedef struct {
    mrb_state *mrb;
    mrb_value ary;
} lst_t;
static int list_cb(void *u, const arcfw_entry_t *e) {
    lst_t *l = (lst_t *)u;
    mrb_state *mrb = l->mrb;
    const int ai = mrb_gc_arena_save(mrb);
    mrb_value h = mrb_hash_new(mrb);
    mrb_hash_set(mrb, h, mrb_symbol_value(mrb_intern_lit(mrb, "name")),
                 mrb_str_new_cstr(mrb, e->name));
    mrb_hash_set(mrb, h, mrb_symbol_value(mrb_intern_lit(mrb, "size")),
                 mrb_fixnum_value((mrb_int)e->size));
    mrb_hash_set(mrb, h, mrb_symbol_value(mrb_intern_lit(mrb, "csize")),
                 mrb_fixnum_value((mrb_int)e->csize));
    mrb_hash_set(mrb, h, mrb_symbol_value(mrb_intern_lit(mrb, "mtime")),
                 mrb_fixnum_value((mrb_int)e->mtime));
    mrb_hash_set(mrb, h, mrb_symbol_value(mrb_intern_lit(mrb, "crc")),
                 mrb_fixnum_value((mrb_int)e->crc));
    mrb_hash_set(mrb, h, mrb_symbol_value(mrb_intern_lit(mrb, "dir")),
                 mrb_bool_value(e->is_dir));
    mrb_ary_push(mrb, l->ary, h);
    mrb_gc_arena_restore(mrb, ai);
    return ((rb_stop_requested() ? ARC_ECANCEL : 0));
}
static mrb_value a_list(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *p;
    mrb_get_args(mrb, "z", (&p));
    char abs[RBFH_PATH];
    path_arg(mrb, p, abs);
    lst_t l = {mrb, mrb_ary_new(mrb)};
    const int e = arcfw_list(abs, list_cb, (&l));
    if (e)
        raise_arc(mrb, "Archive.list", e);
    return l.ary;
}
static mrb_value a_extract(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *p, *dest = ".", *only = NULL;
    mrb_get_args(mrb, "z|zz!", (&p), (&dest), (&only));
    char abs[RBFH_PATH], ad[RBFH_PATH];
    path_arg(mrb, p, abs);
    path_arg(mrb, dest, ad);
    unsigned files = 0;
    const int e = arcfw_extract(abs, ad, ((only && (*only)) ? only : NULL), 0,
                                tick, NULL, (&files));
    if (e)
        raise_arc(mrb, "Archive.extract", e);
    return mrb_fixnum_value((mrb_int)files);
}
static mrb_value a_create(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *p;
    mrb_value paths, m = mrb_nil_value();
    mrb_int level = 6;
    mrb_get_args(mrb, "zA|oi", (&p), (&paths), (&m), (&level));
    char abs[RBFH_PATH];
    path_arg(mrb, p, abs);
    int kind;
    arc_fmt_t method;
    if ((!arcfw_kind_of(abs, (&kind), (&method))))
        mrb_raise(
            mrb, E_ARGUMENT_ERROR,
            "the archive name must end with .zip .7z .tar .tar.gz .tar.bz2 .tar.xz or .tar.lzma");
    if ((!mrb_nil_p(m))) {
        const mrb_int v = mrb_integer(m);
        if ((((((kind == ARC_KIND_ZIP) && (v != ARC_STORE)) &&
               (v != ARC_DEFLATE)) &&
              (v != ARC_BZIP2)) &&
             (v != ARC_LZMA)))
            mrb_raise(mrb, E_ARGUMENT_ERROR,
                      "zip: use STORE, DEFLATE, BZIP2 or LZMA");
        if ((kind != ARC_KIND_7Z))
            method = (arc_fmt_t)v;
    }
    const mrb_int n = RARRAY_LEN(paths);
    if (((n < 1) || (n > 256)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "give 1 to 256 paths");
    mrb_value buf = mrb_str_new(
        mrb, NULL,
        (n *
         (mrb_int)(RBFH_PATH +
                   sizeof(char *)))); // パスの置き場（mruby のヒープ = PSRAM）
    char *base = RSTRING_PTR(buf);
    const char **pv = (const char **)(void *)base;
    char *pp = ((base + (n * (mrb_int)sizeof(char *))));
    for (mrb_int i = 0; (i < n); (i++)) {
        mrb_value v = mrb_ary_ref(mrb, paths, i);
        const char *s = mrb_string_value_cstr(mrb, (&v));
        path_arg(mrb, s, (pp + (i * RBFH_PATH)));
        pv[i] = ((pp + (i * RBFH_PATH)));
    }
    unsigned items = 0;
    const int e = arcfw_create(abs, kind, method, (int)level, pv, (unsigned)n,
                               tick, NULL, (&items));
    if (e)
        raise_arc(mrb, "Archive.create", e);
    return mrb_fixnum_value((mrb_int)items);
}

bool rbarchive_mrb_init(mrb_state *mrb) {
    struct RClass *machine = mrb_class_get(mrb, "Machine");
    struct RClass *a =
        mrb_define_class_under(mrb, machine, "Archive", mrb->object_class);
    static const struct {
        const char *n;
        mrb_int v;
    } k[] = {
        {"STORE", ARC_STORE}, {"DEFLATE", ARC_DEFLATE}, {"ZLIB", ARC_ZLIB},
        {"GZIP", ARC_GZIP},   {"BZIP2", ARC_BZIP2},     {"LZMA", ARC_LZMA},
        {"XZ", ARC_XZ},
    };
    for (unsigned i = 0; (i < (sizeof k / sizeof k[0])); (i++))
        mrb_define_const(mrb, a, k[i].n, mrb_fixnum_value(k[i].v));
    mrb_define_class_method(mrb, a, "compress", a_compress, MRB_ARGS_ARG(1, 2));
    mrb_define_class_method(mrb, a, "decompress", a_decompress,
                            MRB_ARGS_ARG(1, 1));
    mrb_define_class_method(mrb, a, "compress_file", a_compress_file,
                            MRB_ARGS_ARG(2, 2));
    mrb_define_class_method(mrb, a, "decompress_file", a_decompress_file,
                            MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, a, "list", a_list, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, a, "extract", a_extract, MRB_ARGS_ARG(1, 2));
    mrb_define_class_method(mrb, a, "create", a_create, MRB_ARGS_ARG(2, 2));
    return true;
}
