// Kernel#print / puts / p / printf（2026-10-16）。mruby を MRB_NO_STDIO で組んだので（printf は mruby-io の側にある）、
// ここで定めて rb_out_write（端末）へ出す。本体とホスト試験で共通
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <mruby.h>
#include <mruby/array.h>
#include <mruby/string.h>
#include <mruby/compile.h>
#include <mruby/irep.h>
#include <mruby/variable.h>
#include "rbfh.h"
#include "rbpath.h"

int rb_out_write(const void *buf, int n);

// ---- Kernel#system / exec（2026-11-03）----
// ファームでは src/shell の 1 行実行（sgsh）へ渡す。ホスト試験のようにシェルが無い所では弱い定義が残り、
// system は nil、exec は RuntimeError になる。exec はプロセスを置き換えられないので、コマンドを走らせて
// その終了番号で mruby を終える（rbrun.c の rb_mrb_exit_with_status）。
__attribute__((weak)) bool rb_shell_system_run(const char *cmd, int *status) {
    (void)cmd;
    (void)status;
    return false;
}
__attribute__((weak)) void rb_mrb_exit_with_status(int status) {
    (void)status;
}

static mrb_value k_system(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *cmd;
    mrb_get_args(mrb, "z", (&cmd));
    int st = 0;
    if ((!rb_shell_system_run(cmd, (&st))))
        return mrb_nil_value();
    return mrb_bool_value((st == 0));
}

static mrb_value k_exec(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *cmd;
    mrb_get_args(mrb, "z", (&cmd));
    int st = 0;
    if ((!rb_shell_system_run(cmd, (&st))))
        mrb_raise(mrb, E_RUNTIME_ERROR, "exec: the shell is not available");
    rb_mrb_exit_with_status(st);
    return mrb_nil_value();
}

static void out(const char *s, mrb_int n) {
    if ((n > 0))
        rb_out_write(s, (int)n);
}
static void out_str(mrb_state *mrb, mrb_value v) {
    mrb_value s = mrb_obj_as_string(mrb, v);
    out(RSTRING_PTR(s), RSTRING_LEN(s));
}

static mrb_value k_print(mrb_state *mrb, mrb_value self) {
    const mrb_int argc =
        mrb_get_argc(mrb); // "*" は引数を配列に写すので使わない
    const mrb_value *argv = mrb_get_argv(mrb);
    for (mrb_int i = 0; (i < argc); (i++))
        out_str(mrb, argv[i]);
    return mrb_nil_value();
}

static void puts1(mrb_state *mrb, mrb_value v, int depth) {
    if ((mrb_array_p(v) &&
         (depth < 16))) { // CRuby と同じく配列は要素ごとに 1 行
        for (mrb_int i = 0; (i < RARRAY_LEN(v)); (i++))
            puts1(mrb, RARRAY_PTR(v)[i], (depth + 1));
        if (((RARRAY_LEN(v) == 0) && (depth == 0)))
            out("\n", 1);
        return;
    }
    mrb_value s =
        ((mrb_nil_p(v) ? mrb_str_new_lit(mrb, "") : mrb_obj_as_string(mrb, v)));
    out(RSTRING_PTR(s), RSTRING_LEN(s));
    if (((RSTRING_LEN(s) == 0) ||
         (RSTRING_PTR(s)[(RSTRING_LEN(s) - 1)] != '\n')))
        out("\n", 1);
}

static mrb_value k_puts(mrb_state *mrb, mrb_value self) {
    const mrb_int argc =
        mrb_get_argc(mrb); // "*" は引数を配列に写すので使わない
    const mrb_value *argv = mrb_get_argv(mrb);
    if ((argc == 0))
        out("\n", 1);
    for (mrb_int i = 0; (i < argc); (i++))
        puts1(mrb, argv[i], 0);
    return mrb_nil_value();
}

static mrb_value k_p(mrb_state *mrb, mrb_value self) {
    const mrb_int argc =
        mrb_get_argc(mrb); // "*" は引数を配列に写すので使わない
    const mrb_value *argv = mrb_get_argv(mrb);
    for (mrb_int i = 0; (i < argc); (i++)) {
        out_str(mrb, mrb_inspect(mrb, argv[i]));
        out("\n", 1);
    }
    if ((argc == 0))
        return mrb_nil_value();
    if ((argc == 1))
        return argv[0];
    return mrb_ary_new_from_values(mrb, argc, argv);
}

static mrb_value
k_printf(mrb_state *mrb,
         mrb_value self) { // 書式は mruby-sprintf の format に任せる
    const mrb_int argc = mrb_get_argc(mrb);
    const mrb_value *argv = mrb_get_argv(mrb);
    if ((argc == 0))
        return mrb_nil_value();
    out_str(mrb, mrb_funcall_argv(mrb, self, mrb_intern_lit(mrb, "format"),
                                  argc, argv));
    return mrb_nil_value();
}

// ---- require / load（2026-11-02）----
// いまのフォルダ・スクリプトのあるフォルダ・$LOAD_PATH（既定は "." と S:/SystemFiles/ruby）・S:/ を探す。
// .rb はコンパイルして同じ VM で走らせ、.mrb はバイトコードとして読む。require は $LOADED_FEATURES で一度だけ。
#include "rbvm_internal.h"
#define REQ_DEPTH RB_REQ_DEPTH
#define req_dir (rb_vm_ctx(mrb)->req_dir)
#define req_depth (rb_vm_ctx(mrb)->req_depth)
#define load_error_class (rb_vm_ctx(mrb)->load_error_class)

static bool name_is_mrb(const char *s) {
    const size_t n = strlen(s);
    if ((n < 4))
        return false;
    const char *e = (((s + n) - 4));
    return (((((e[0] == '.') && ((e[1] == 'm') || (e[1] == 'M'))) &&
              ((e[2] == 'r') || (e[2] == 'R'))) &&
             ((e[3] == 'b') || (e[3] == 'B'))));
}

static bool file_stat(const char *cand, char *abs, uint32_t *size,
                      bool *is_mrb) {
    rbfs_st_t st;
    if ((rbfs_stat_ex(cand, (&st)) || st.is_dir))
        return false;
    snprintf(abs, RBFH_PATH, "%s", cand);
    *size = st.size;
    *is_mrb = name_is_mrb(cand);
    return true;
}

static bool stat_candidate(const char *cand, char *abs, uint32_t *size,
                           bool *is_mrb) {
    if (file_stat(cand, abs, size, is_mrb))
        return true;
    char t[RBFH_PATH];
    if (((snprintf(t, sizeof t, "%s.rb", cand) < (int)sizeof t) &&
         file_stat(t, abs, size, is_mrb)))
        return true;
    if (((snprintf(t, sizeof t, "%s.mrb", cand) < (int)sizeof t) &&
         file_stat(t, abs, size, is_mrb)))
        return true;
    return false;
}

static bool try_base(const char *base, const char *name, char *abs,
                     uint32_t *size, bool *is_mrb) {
    char cand[RBFH_PATH];
    const char *cwd = (((base && (*base)) ? base : rbfh_cwd()));
    if ((!rb_path_resolve(cwd, name, cand, sizeof cand)))
        return false;
    return stat_candidate(cand, abs, size, is_mrb);
}

static bool loaded_p(mrb_state *mrb, const char *what) {
    mrb_value a = mrb_gv_get(mrb, mrb_intern_lit(mrb, "$LOADED_FEATURES"));
    if ((!mrb_array_p(a)))
        return false;
    for (mrb_int i = 0; (i < RARRAY_LEN(a)); (i++)) {
        mrb_value v = RARRAY_PTR(a)[i];
        if ((mrb_string_p(v) && (!strcmp(RSTRING_PTR(v), what))))
            return true;
    }
    return false;
}

static void add_loaded(mrb_state *mrb, const char *what) {
    mrb_value a = mrb_gv_get(mrb, mrb_intern_lit(mrb, "$LOADED_FEATURES"));
    if ((!mrb_array_p(a))) {
        a = mrb_ary_new(mrb);
        mrb_gv_set(mrb, mrb_intern_lit(mrb, "$LOADED_FEATURES"), a);
    }
    mrb_ary_push(mrb, a, mrb_str_new_cstr(mrb, what));
}

static bool builtin_feature(const char *name) {
    static const char *const f[] = {"json",   "set",   "data",    "enumerator",
                                    "fiber",  "math",  "sprintf", "pack",
                                    "struct", "random"};
    for (unsigned i = 0; (i < (sizeof f / sizeof f[0])); (i++))
        if ((!strcmp(name, f[i])))
            return true;
    return false;
}

static void raise_load(mrb_state *mrb, const char *name, const char *why) {
    if (why)
        mrb_raisef(mrb, load_error_class, "cannot load such file -- %s (%s)",
                   name, why);
    else
        mrb_raisef(mrb, load_error_class, "cannot load such file -- %s", name);
}

static bool find_file(mrb_state *mrb, const char *name, bool relative,
                      char *abs, uint32_t *size, bool *is_mrb) {
    if (relative) {
        const char *base =
            ((req_depth ? req_dir[(req_depth - 1u)] : rbfh_cwd()));
        return try_base(base, name, abs, size, is_mrb);
    }
    if ((req_depth &&
         try_base(req_dir[(req_depth - 1u)], name, abs, size, is_mrb)))
        return true;
    mrb_value lp = mrb_gv_get(mrb, mrb_intern_lit(mrb, "$LOAD_PATH"));
    if (mrb_array_p(lp)) {
        for (mrb_int i = 0; (i < RARRAY_LEN(lp)); (i++)) {
            mrb_value v = RARRAY_PTR(lp)[i];
            if ((!mrb_string_p(v)))
                continue;
            const char *e = RSTRING_PTR(v);
            char base[RBFH_PATH];
            if ((!strcmp(e, ".")))
                snprintf(base, sizeof base, "%s", rbfh_cwd());
            else if ((!rb_path_resolve(rbfh_cwd(), e, base, sizeof base)))
                continue;
            if (try_base(base, name, abs, size, is_mrb))
                return true;
        }
    }
    if (try_base("S:/SystemFiles/ruby", name, abs, size, is_mrb))
        return true;
    return try_base("S:/", name, abs, size, is_mrb);
}

static bool load_file(mrb_state *mrb, const char *abs, uint32_t size,
                      bool is_mrb) {
    if ((req_depth >= REQ_DEPTH)) {
        raise_load(mrb, abs, "too deep");
        return false;
    }
    uint8_t *buf = rb_big_alloc((size ? (size + 1u) : 1u));
    if ((!buf)) {
        mrb_raise(mrb, E_RUNTIME_ERROR, "out of memory while loading");
        return false;
    }
    uint32_t got = 0;
    const rbfs_err_t e = ((size ? rbfs_read(abs, buf, size, (&got)) : RBFS_OK));
    if (e) {
        rb_big_free(buf);
        raise_load(mrb, abs, rbfs_strerror(e));
        return false;
    }
    buf[got] = 0;
    if ((((!is_mrb) && (got >= 4)) && (!memcmp(buf, "RITE", 4))))
        is_mrb = true;
    char dir[RBFH_PATH];
    rb_path_parent(abs, dir, sizeof dir);
    snprintf(req_dir[req_depth], sizeof req_dir[0], "%s", dir);
    req_depth++;
    if (is_mrb) {
        mrb_load_irep_buf(mrb, buf, got);
    } else {
        mrb_ccontext *c = mrb_ccontext_new(mrb);
        if (c) {
            c->capture_errors = TRUE;
            mrb_ccontext_filename(mrb, c, abs);
        }
        mrb_load_nstring_cxt(mrb, (const char *)buf, got, c);
        if (c)
            mrb_ccontext_free(mrb, c);
    }
    req_depth--;
    rb_big_free(buf);
    return ((mrb->exc == NULL));
}

static mrb_value k_require(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *name;
    mrb_get_args(mrb, "z", (&name));
    if (builtin_feature(name)) {
        if (loaded_p(mrb, name))
            return mrb_false_value();
        add_loaded(mrb, name);
        return mrb_true_value();
    }
    char abs[RBFH_PATH];
    uint32_t size = 0;
    bool is_mrb = false;
    if ((!find_file(mrb, name, false, abs, (&size), (&is_mrb)))) {
        raise_load(mrb, name, NULL);
        return mrb_nil_value();
    }
    if (loaded_p(mrb, abs))
        return mrb_false_value();
    if ((!load_file(mrb, abs, size, is_mrb)))
        return mrb_nil_value();
    add_loaded(mrb, abs);
    return mrb_true_value();
}

static mrb_value k_require_relative(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *name;
    mrb_get_args(mrb, "z", (&name));
    char abs[RBFH_PATH];
    uint32_t size = 0;
    bool is_mrb = false;
    if ((!find_file(mrb, name, true, abs, (&size), (&is_mrb)))) {
        raise_load(mrb, name, NULL);
        return mrb_nil_value();
    }
    if (loaded_p(mrb, abs))
        return mrb_false_value();
    if ((!load_file(mrb, abs, size, is_mrb)))
        return mrb_nil_value();
    add_loaded(mrb, abs);
    return mrb_true_value();
}

static mrb_value k_load(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *name;
    mrb_bool wrap = FALSE;
    mrb_get_args(mrb, "z|b", (&name), (&wrap));
    (void)wrap;
    char abs[RBFH_PATH];
    uint32_t size = 0;
    bool is_mrb = false;
    if ((!find_file(mrb, name, false, abs, (&size), (&is_mrb)))) {
        raise_load(mrb, name, NULL);
        return mrb_nil_value();
    }
    if ((!load_file(mrb, abs, size, is_mrb)))
        return mrb_nil_value();
    return mrb_true_value();
}

bool rbkernel_mrb_init(mrb_state *mrb) {
    struct RClass *k = mrb->kernel_module;
    mrb_define_module_function(mrb, k, "print", k_print, MRB_ARGS_ANY());
    mrb_define_module_function(mrb, k, "puts", k_puts, MRB_ARGS_ANY());
    mrb_define_module_function(mrb, k, "p", k_p, MRB_ARGS_ANY());
    mrb_define_module_function(mrb, k, "printf", k_printf, MRB_ARGS_ANY());
    load_error_class =
        mrb_define_class(mrb, "LoadError", mrb->eStandardError_class);
    mrb_define_module_function(mrb, k, "system", k_system, MRB_ARGS_REQ(1));
    mrb_define_module_function(mrb, k, "exec", k_exec, MRB_ARGS_REQ(1));
    mrb_define_module_function(mrb, k, "require", k_require, MRB_ARGS_REQ(1));
    mrb_define_module_function(mrb, k, "require_relative", k_require_relative,
                               MRB_ARGS_REQ(1));
    mrb_define_module_function(mrb, k, "load", k_load, MRB_ARGS_ARG(1, 1));
    mrb_gv_set(mrb, mrb_intern_lit(mrb, "$LOADED_FEATURES"), mrb_ary_new(mrb));
    mrb_value lp = mrb_ary_new(mrb);
    mrb_ary_push(mrb, lp, mrb_str_new_lit(mrb, "."));
    mrb_ary_push(mrb, lp, mrb_str_new_lit(mrb, "S:/SystemFiles/ruby"));
    mrb_gv_set(mrb, mrb_intern_lit(mrb, "$LOAD_PATH"), lp);
    return true;
}
