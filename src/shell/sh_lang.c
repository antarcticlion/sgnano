// シェルの言語コマンド（2026-11-02、PLAN_shell_lang.md 段 4）。
// mruby / mirb / mrbc / micropython / mpy-cross / sgbasic / sgbc。実行は sh_lang_run（sh_child.c）へ。
#include "sh_int.h"
#include "sgx/sgcalc_image.h"
#include "sgx/tracker_image.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LANG_VERSION_RUBY "mruby 4.0.0 (sgnano)"
#define LANG_VERSION_PY "MicroPython 1.29.0 (sgnano, RP2350)"
#define LANG_VERSION_BASIC "SG BASIC Rev03.001"

// コマンドに渡されたファイルを絶対パスにして、あること・フォルダでないこと・1MB 以下であることを確かめる（言語は中身を丸ごと読むため）
static bool resolve_file(io_t *io, const char *cmd, const char *word, char *abs,
                         uint32_t *size) {
    if ((!sh_resolve(word, abs, SH_PATH))) {
        io_eprintf(io, "%s: %s: bad path\n", cmd, word);
        return false;
    }
    sgx_stat_t st;
    if ((!sh_stat(abs, (&st)))) {
        io_eprintf(io, "%s: %s: no such file\n", cmd, word);
        return false;
    }
    if (st.is_dir) {
        io_eprintf(io, "%s: %s: is a directory\n", cmd, word);
        return false;
    }
    if ((st.size > (1024u * 1024u))) {
        io_eprintf(io, "%s: %s: the file is too large (1 MB at most)\n", cmd,
                   word);
        return false;
    }
    if (size)
        *size = st.size;
    return true;
}

static void base_name(const char *path, char *out, unsigned n) {
    sh_basename(path, out, n);
}

// ファイルを指定せず stdin が端末でないとき（パイプ・<）、stdin をプログラムとして読む（POSIX 版と同じ）。読めれば true
static bool read_stdin(io_t *io, sbuf_t *t) {
    if ((!io->in))
        return false;
    io_readall(io, t);
    return ((t->n != 0));
}

// ---- mruby / mirb ----
static void ruby_usage(io_t *io) {
    io_puts(io, "mruby [switches] [programfile] [arguments]\n"
                "  -b           load and execute RiteBinary (mrb) file\n"
                "  -c           check syntax only (Syntax OK)\n"
                "  -d           set debugging flags ($DEBUG = true)\n"
                "  -e 'command' one line of script (may be repeated)\n"
                "  -r library   load the library before executing your script\n"
                "  -v, --verbose  print version, then run in verbose mode\n"
                "  --version / --copyright / -h\n");
}

// mruby のコマンドの行の状態
typedef struct {
    sbuf_t text;
    bool use_text, have_eval, check, debug, verbose;
    const char *pos[24];
    int npos;
} rb_cli_t;

// 字の後ろへ足す（前に字があれば改行をはさむ）
static void text_append(sbuf_t *text, bool *use_text, const char *d,
                        uint32_t n) {
    if ((*use_text))
        sb_addc(text, '\n');
    sb_add(text, d, n);
    *use_text = true;
}

// ファイルを読んで字の後ろへ足す。だめなら知らせて 1
static int text_append_file(io_t *io, const char *cmd, const char *word,
                            sbuf_t *text, bool *use_text) {
    char abs[SH_PATH];
    uint32_t len = 0;
    char *data = NULL;
    if ((!resolve_file(io, cmd, word, abs, NULL)))
        return 1;
    if (sh_read_file(abs, (&data), (&len))) {
        io_eprintf(io, "%s: %s: cannot read\n", cmd, word);
        return 1;
    }
    text_append(text, use_text, data, len);
    sh_free(data);
    return 0;
}

// 版・著作権・使い方の印。出したら 0、当たらなければ -1
static int ruby_info_opt(const char *a, io_t *io) {
    if ((!strcmp(a, "--version"))) {
        io_printf(io, "%s\n", LANG_VERSION_RUBY);
        return 0;
    }
    if ((!strcmp(a, "--copyright"))) {
        io_puts(io, "mruby - Copyright (c) 2000-2026 mruby developers\n");
        return 0;
    }
    if (((!strcmp(a, "-h")) || (!strcmp(a, "--help")))) {
        ruby_usage(io);
        return 0;
    }
    return -1;
}

// 値を取る印（-e -r）。*i を値へ進める。続けるなら -1、終わるならその番号
static int ruby_value_opt(rb_cli_t *c, int argc, char **argv, int *i,
                          io_t *io) {
    const bool eval = ((!strcmp(argv[(*i)], "-e")));
    if (((++(*i)) >= argc)) {
        io_eprintf(io, (eval ? "mruby: -e requires a command\n"
                             : "mruby: -r requires a library\n"));
        return 2;
    }
    if (eval) {
        const char *s = argv[(*i)];
        text_append((&c->text), (&c->use_text), s, (uint32_t)strlen(s));
        c->have_eval = true;
        return -1;
    }
    return ((text_append_file(io, "mruby", argv[(*i)], (&c->text),
                              (&c->use_text))
                 ? 1
                 : -1));
}

// 印を 1 つ読む。続けるなら -1、終わるならその番号
static int ruby_opt(rb_cli_t *c, int argc, char **argv, int *i, io_t *io) {
    const char *a = argv[(*i)];
    if (((!strcmp(a, "-e")) || (!strcmp(a, "-r"))))
        return ruby_value_opt(c, argc, argv, i, io);
    if ((!strcmp(a, "-c")))
        c->check = true;
    else if ((!strcmp(a, "-d")))
        c->debug = true;
    else if (((!strcmp(a, "-v")) || (!strcmp(a, "--verbose")))) {
        io_printf(io, "%s\n", LANG_VERSION_RUBY);
        c->verbose = true;
    } else if ((strcmp(a, "-b") != 0)) { // -b は magic で見分ける
        const int r = ruby_info_opt(a, io);
        if ((r >= 0))
            return r;
        if ((a[0] == '-')) {
            io_eprintf(io, "mruby: unknown option %s\n", a);
            return 2;
        }
        if ((c->npos < (int)(sizeof c->pos / sizeof c->pos[0])))
            c->pos[(c->npos++)] = a;
    }
    return -1;
}

// 字の頭に $DEBUG / $VERBOSE を置く
static void ruby_prefix(rb_cli_t *c) {
    sbuf_t pre = {0};
    if (c->debug)
        sb_adds((&pre), "$DEBUG = true\n");
    if (c->verbose)
        sb_adds((&pre), "$VERBOSE = true\n");
    sb_add((&pre), sb_str((&c->text)), c->text.n);
    sb_free((&c->text));
    c->text = pre;
    c->use_text = true;
}

// ファイル・stdin・前置き（$DEBUG / $VERBOSE）から走らせる字をそろえる。
// 続けるなら -1、終わるならその番号
static int ruby_prepare(rb_cli_t *c, const char **file, io_t *io) {
    // 前置き（$DEBUG / $VERBOSE / -r）があるときはファイルも字にする
    if (((*file) && ((c->debug || c->verbose) || c->use_text))) {
        if (text_append_file(io, "mruby", (*file), (&c->text),
                             (&c->use_text)))
            return 1;
        *file = NULL;
    }
    if (((!(*file)) && (!c->use_text))) {
        sbuf_t in = {0};
        if ((!read_stdin(io, (&in)))) {
            ruby_usage(io);
            return 1;
        }
        sb_add((&c->text), sb_str((&in)), in.n);
        c->use_text = true;
        sb_free((&in));
    }
    if ((c->debug || c->verbose))
        ruby_prefix(c);
    if (((c->check && (!c->use_text)) && (!(*file)))) {
        io_puts(io, "mruby: no program\n");
        return 2;
    }
    return -1;
}

// 読んだ状態から走らせる
static int ruby_launch(rb_cli_t *c, const char *file, int first_arg,
                       io_t *io) {
    char name[64];
    if (file)
        base_name(file, name, sizeof name);
    else
        snprintf(name, sizeof name, "%s", (c->use_text ? "-e" : "-"));
    char abs[SH_PATH];
    uint32_t size = 0;
    if ((file && (!resolve_file(io, "mruby", file, abs, (&size)))))
        return 1;
    const char *args[16];
    int nargs = 0;
    for (int i = first_arg; ((i < c->npos) && (nargs < 16)); (i++))
        args[(nargs++)] = c->pos[i];
    sh_lang_opts_t o = {
        .lang = SH_LANG_RUBY,
        .path = ((file ? abs : NULL)),
        .size = size,
        .text = ((c->use_text ? sb_str((&c->text)) : NULL)),
        .text_len = ((c->use_text ? c->text.n : 0)),
        .name = name,
        .cwd = sh_cwd(),
        .argv = (const char *const *)args,
        .argc = nargs,
        .check_only = c->check,
    };
    return sh_lang_run((&o), io);
}

static int ruby_main(rb_cli_t *c, int argc, char **argv, io_t *io) {
    for (int i = 1; (i < argc); (i++)) {
        const int r = ruby_opt(c, argc, argv, (&i), io);
        if ((r >= 0))
            return r;
    }
    const char *file = NULL;
    int first_arg = 0;
    if (((!c->have_eval) && (c->npos > 0))) {
        file = c->pos[0];
        first_arg = 1;
    }
    const int r = ruby_prepare(c, (&file), io);
    if ((r >= 0))
        return r;
    return ruby_launch(c, file, first_arg, io);
}

// mruby [switches] [programfile] [arguments]（mruby 4.0 の POSIX 版に合わせる。
// SPEC_shell_lang.md §2）
int c_mruby(int argc, char **argv, io_t *io) {
    rb_cli_t c;
    memset((&c), 0, sizeof c);
    const int code = ruby_main((&c), argc, argv, io);
    sb_free((&c.text));
    return code;
}

// mirb: Ruby の REPL（ファームの REPL を子として走らせる）
int c_mirb(int argc, char **argv, io_t *io) {
    const char *args[16];
    int nargs = 0;
    for (int i = 1; (i < argc); (i++)) {
        if (((!strcmp(argv[i], "-v")) || (!strcmp(argv[i], "--verbose")))) {
            io_printf(io, "%s\n", LANG_VERSION_RUBY);
            continue;
        }
        if ((!strcmp(argv[i], "--version"))) {
            io_printf(io, "%s\n", LANG_VERSION_RUBY);
            return 0;
        }
        if ((!strcmp(argv[i], "--copyright"))) {
            io_puts(io, "mruby - Copyright (c) 2000-2026 mruby developers\n");
            return 0;
        }
        if (((!strcmp(argv[i], "-h")) || (!strcmp(argv[i], "--help")))) {
            io_puts(io, "mirb [switches]  Ruby REPL\n");
            return 0;
        }
        if (((!strcmp(argv[i], "-d")) || (!strcmp(argv[i], "-r")))) {
            if ((!strcmp(argv[i], "-r")))
                i++;
            continue;
        }
        if ((argv[i][0] == '-')) {
            io_eprintf(io, "mirb: unknown option %s\n", argv[i]);
            return 2;
        }
        if ((nargs < 16))
            args[(nargs++)] = argv[i];
    }
    sh_lang_opts_t o = {.lang = SH_LANG_RUBY,
                        .repl = true,
                        .name = "mirb",
                        .cwd = sh_cwd(),
                        .argv = (const char *const *)args,
                        .argc = nargs};
    return sh_lang_run((&o), io);
}

// mrbc の既定の出力: x.rb -> x.mrb（拡張子が無ければ .mrb を足す）
static void mrb_output_name(const char *abs, char *out, unsigned n) {
    snprintf(out, n, "%s", abs);
    char *dot = strrchr(out, '.');
    const char *slash = strrchr(out, '/');
    if ((dot && ((!slash) || (dot > slash))))
        *dot = 0;
    strncat(out, ".mrb", ((n - strlen(out)) - 1u));
}

// mrbc と sgbc（コンパイルだけのコマンド）の違い
typedef struct {
    const char *cmd, *version, *usage, *copyright, *too_many;
    bool verbose_long;      // --verbose も版を出す
    bool ignore_mrbc_flags; // -g --remove-lv --no-optimize を受けて捨てる
} cc_spec_t;

// 版・使い方・著作権の印。出したら 0、当たらなければ -1
static int cc_info_opt(const cc_spec_t *sp, const char *a, io_t *io) {
    if ((!strcmp(a, "--version"))) {
        io_printf(io, "%s\n", sp->version);
        return 0;
    }
    if ((sp->copyright && (!strcmp(a, "--copyright")))) {
        io_puts(io, sp->copyright);
        return 0;
    }
    if (((!strcmp(a, "-h")) || (!strcmp(a, "--help")))) {
        io_puts(io, sp->usage);
        return 0;
    }
    return -1;
}

// -o 出力 か -o出力。*i を値へ進める。続けるなら -1、終わるならその番号
static int cc_out_opt(const cc_spec_t *sp, int argc, char **argv, int *i,
                      const char **outopt, io_t *io) {
    const char *a = argv[(*i)];
    if (a[2]) {
        *outopt = ((a + 2));
        return -1;
    }
    if (((++(*i)) >= argc)) {
        io_eprintf(io, "%s: -o requires a path\n", sp->cmd);
        return 2;
    }
    *outopt = argv[(*i)];
    return -1;
}

// 印か名前を 1 つ読む。*i は -o の値へ進める。続けるなら -1、終わるならその番号
static int cc_opt(const cc_spec_t *sp, int argc, char **argv, int *i,
                  const char **file, const char **outopt, bool *check,
                  io_t *io) {
    const char *a = argv[(*i)];
    if ((!strncmp(a, "-o", 2)))
        return cc_out_opt(sp, argc, argv, i, outopt, io);
    if ((!strcmp(a, "-c")))
        *check = true;
    else if ((sp->ignore_mrbc_flags &&
              (((!strcmp(a, "-g")) || (!strcmp(a, "--remove-lv"))) ||
               (!strcmp(a, "--no-optimize"))))) { /* 受け取って捨てる */
    } else if (((!strcmp(a, "-v")) ||
                (sp->verbose_long && (!strcmp(a, "--verbose")))))
        io_printf(io, "%s\n", sp->version);
    else if ((cc_info_opt(sp, a, io) == 0))
        return 0;
    else if ((a[0] == '-')) {
        io_eprintf(io, "%s: unknown option %s\n", sp->cmd, a);
        return 2;
    } else if ((!(*file)))
        *file = a;
    else {
        io_eprintf(io, "%s: %s\n", sp->cmd, sp->too_many);
        return 2;
    }
    return -1;
}

// 引数を読み、ファイルと出力の絶対パスを決める。続けるなら -1、終わるならその番号
static int cc_parse(const cc_spec_t *sp, int argc, char **argv, char *abs,
                    char *out, uint32_t *size, bool *check, io_t *io,
                    void (*def_out)(const char *, char *, unsigned)) {
    const char *file = NULL, *outopt = NULL;
    for (int i = 1; (i < argc); (i++)) {
        const int r = cc_opt(sp, argc, argv, (&i), (&file), (&outopt), check,
                             io);
        if ((r >= 0))
            return r;
    }
    if ((!file)) {
        io_eprintf(io, "%s: no program file\n", sp->cmd);
        return 2;
    }
    if ((!resolve_file(io, sp->cmd, file, abs, size)))
        return 1;
    if ((!outopt)) {
        def_out(abs, out, SH_PATH);
        return -1;
    }
    if ((!sh_resolve(outopt, out, SH_PATH))) {
        io_eprintf(io, "%s: %s: bad output path\n", sp->cmd, outopt);
        return 1;
    }
    return -1;
}

static const cc_spec_t mrbc_spec = {
    "mrbc",
    LANG_VERSION_RUBY,
    "mrbc [-c] [-o outfile] programfile\n",
    "mruby - Copyright (c) 2000-2026 mruby developers\n",
    "too many files (one at a time)",
    true,
    true,
};

// mrbc [-c] [-o outfile] programfile（-c は文法だけ。書き出しはシェルのタスクで
// 行う: run_ruby）
int c_mrbc(int argc, char **argv, io_t *io) {
    char abs[SH_PATH], out[SH_PATH];
    uint32_t size = 0;
    bool check = false;
    const int r = cc_parse((&mrbc_spec), argc, argv, abs, out, (&size),
                           (&check), io, mrb_output_name);
    if ((r >= 0))
        return r;
    sh_lang_opts_t o = {
        .lang = SH_LANG_RUBY,
        .path = abs,
        .size = size,
        .name = "mrbc",
        .cwd = sh_cwd(),
        .out_path = out,
        .check_only = check,
        .compile_only = (!check),
    };
    return sh_lang_run((&o), io);
}

// ---- MicroPython ----
static void py_usage(io_t *io) {
    io_puts(
        io,
        "micropython [<opts>] [-X <implopt>] [-c <command> | <filename>] [args...]\n"
        "  -h               print this help\n"
        "  -i               enter the REPL after running\n"
        "  -c <command>     execute command\n"
        "  -X compile-only  parse and compile only\n"
        "  -X heapsize=<n>[K|M]  accepted (fixed 512K in this firmware)\n"
        "  -m <module>      not supported yet\n"
        "  -O[N] / -v       accepted\n");
}

// micropython のコマンドの行の状態
typedef struct {
    const char *pos[24];
    int npos;
    const char *cmd;
    bool repl_after, compile_only;
} py_cli_t;

// 値を取る印（-c -X）。*i を値へ進める。続けるなら -1、終わるならその番号
static int py_value_opt(py_cli_t *c, int argc, char **argv, int *i,
                        io_t *io) {
    const bool is_c = ((!strcmp(argv[(*i)], "-c")));
    if (((++(*i)) >= argc)) {
        io_eprintf(io, (is_c ? "micropython: -c requires a command\n"
                             : "micropython: -X requires an option\n"));
        return 2;
    }
    const char *v = argv[(*i)];
    if (is_c)
        c->cmd = v;
    else if ((!strcmp(v, "compile-only")))
        c->compile_only = true;
    else if (strncmp(v, "heapsize=", 9)) {
        io_eprintf(io, "micropython: unknown -X %s\n", v);
        return 2;
    }
    return -1;
}

// 印を 1 つ読む。続けるなら -1、終わるならその番号
static int py_opt(py_cli_t *c, int argc, char **argv, int *i, io_t *io) {
    const char *a = argv[(*i)];
    if (((!strcmp(a, "-c")) || (!strcmp(a, "-X"))))
        return py_value_opt(c, argc, argv, i, io);
    if ((!strcmp(a, "-i")))
        c->repl_after = true;
    else if ((!strcmp(a, "-m"))) {
        io_eprintf(io, "micropython: -m is not supported yet\n");
        return 1;
    } else if ((((!strncmp(a, "-O", 2)) || (!strcmp(a, "-v"))) ||
                (!strcmp(a, "--verbose")))) {
        /* 最適化・冗長は受け取って捨てる */
    } else if (((!strcmp(a, "-h")) || (!strcmp(a, "--help")))) {
        py_usage(io);
        return 0;
    } else if ((!strcmp(a, "--version"))) {
        io_printf(io, "%s\n", LANG_VERSION_PY);
        return 0;
    } else if ((a[0] == '-')) {
        io_eprintf(io, "micropython: unknown option %s\n", a);
        return 2;
    } else if ((c->npos < (int)(sizeof c->pos / sizeof c->pos[0])))
        c->pos[(c->npos++)] = a;
    return -1;
}

// 走らせるもの（-c の字・ファイル・stdin・REPL）を決める
static void py_source(const py_cli_t *c, io_t *io, sbuf_t *text,
                      bool *use_text, bool *repl, const char **file,
                      int *first_arg) {
    if (c->cmd) {
        sb_adds(text, c->cmd);
        *use_text = true;
    } else if ((c->npos > 0)) {
        *file = c->pos[0];
        *first_arg = 1;
    } else {
        sbuf_t in = {0};
        if (read_stdin(io, (&in))) {
            sb_add(text, sb_str((&in)), in.n);
            *use_text = true;
            sb_free((&in));
        } else
            *repl = true;
    }
}

static int py_main(const py_cli_t *c, sbuf_t *text, io_t *io) {
    bool use_text = false, repl = false;
    const char *file = NULL;
    int first_arg = 0;
    py_source(c, io, text, (&use_text), (&repl), (&file), (&first_arg));
    if (((c->compile_only && (!use_text)) && (!file))) {
        io_eprintf(io, "micropython: -X compile-only requires a program\n");
        return 2;
    }
    char abs[SH_PATH], name[64];
    uint32_t size = 0;
    const char *argv0 = NULL;
    if (file) {
        if ((!resolve_file(io, "micropython", file, abs, (&size))))
            return 1;
        argv0 = file;
        base_name(file, name, sizeof name);
    } else if (use_text) {
        argv0 = ((c->cmd ? "-c" : "-"));
        snprintf(name, sizeof name, "%s", argv0);
    } else {
        snprintf(name, sizeof name, "MicroPython");
    }
    const char *pav[20];
    int pac = 0;
    if (argv0)
        pav[(pac++)] = argv0;
    for (int i = first_arg; ((i < c->npos) && (pac < 20)); (i++))
        pav[(pac++)] = c->pos[i];
    sh_lang_opts_t o = {
        .lang = SH_LANG_PYTHON,
        .path = ((file ? abs : NULL)),
        .size = size,
        .text = ((use_text ? sb_str(text) : NULL)),
        .text_len = ((use_text ? text->n : 0)),
        .name = name,
        .cwd = sh_cwd(),
        .argv = (const char *const *)pav,
        .argc = pac,
        .repl = repl,
        .compile_only = c->compile_only,
        .repl_after = c->repl_after,
    };
    return sh_lang_run((&o), io);
}

// micropython [-c cmd | -m module | file] [args]（v1.2x の UNIX 版に合わせる。
// SPEC_shell_lang.md §3）
int c_micropython(int argc, char **argv, io_t *io) {
    py_cli_t c;
    memset((&c), 0, sizeof c);
    for (int i = 1; (i < argc); (i++)) {
        const int r = py_opt((&c), argc, argv, (&i), io);
        if ((r >= 0))
            return r;
    }
    sbuf_t text = {0};
    const int code = py_main((&c), (&text), io);
    sb_free((&text));
    return code;
}

// mpy-cross: このファームには入れていない（.mpy の書き出し・読み込みの設定が 0）。仕様の口だけ置き、断る
int c_mpy_cross(int argc, char **argv, io_t *io) {
    (void)argc;
    (void)argv;
    io_eprintf(
        io,
        "mpy-cross: not built in this firmware (MICROPY_PERSISTENT_CODE_SAVE is 0)\n"); // 誤りは stderr へ（SPEC §1）
    return 1;
}

// ---- SG BASIC ----
static void basic_usage(io_t *io) {
    io_puts(
        io,
        "sgbasic [switches] [programfile] [arguments]\n"
        "  -e 'statement'   one-line program (may be repeated; line numbers not needed)\n"
        "  -c               check syntax only (Syntax OK)\n"
        "  -i               enter direct mode after running\n"
        "  -b               load a .sgb program\n"
        "  -q, --quiet      suppress the banner and OK prompts\n"
        "  -w, --width N    terminal width\n"
        "  --long-errors    long error names\n"
        "  -v, --version / -h, --help\n");
}

// sgbasic のコマンドの行の状態
typedef struct {
    const char *bav[32];
    int bn;
    const char *pos[16];
    int npos;
    sbuf_t text;
    bool use_text, check, repl_after;
} bas_cli_t;

// 値を取らない印と、sgbasic_main へ渡す形
static const struct {
    const char *in, *out;
} bas_flags[] = {
    {"-c", "-c"},        {"-i", "-i"},
    {"-b", "-b"},        {"-q", "-q"},
    {"--quiet", "-q"},   {"--long-errors", "--long-errors"},
    {"-v", "-v"},        {"--verbose", "-v"},
    {"--version", "--version"},
};

// 値を取る印（-e -w --width）。*i を値へ進める。続けるなら -1、終わるならその番号
static int bas_value_opt(bas_cli_t *c, int argc, char **argv, int *i,
                         io_t *io) {
    const bool eval = ((!strcmp(argv[(*i)], "-e")));
    if (((++(*i)) >= argc)) {
        io_eprintf(io, (eval ? "sgbasic: -e requires a statement\n"
                             : "sgbasic: -w requires a width\n"));
        return 2;
    }
    if (eval) {
        const char *s = argv[(*i)];
        text_append((&c->text), (&c->use_text), s, (uint32_t)strlen(s));
    } else {
        c->bav[(c->bn++)] = "-w";
        c->bav[(c->bn++)] = argv[(*i)];
    }
    return -1;
}

// 値を取らない印。当たれば true
static bool bas_flag(bas_cli_t *c, const char *a) {
    for (unsigned k = 0; (k < (sizeof bas_flags / sizeof bas_flags[0]));
         (k++)) {
        if (strcmp(a, bas_flags[k].in))
            continue;
        if ((!strcmp(a, "-c")))
            c->check = true;
        else if ((!strcmp(a, "-i")))
            c->repl_after = true;
        c->bav[(c->bn++)] = bas_flags[k].out;
        return true;
    }
    return false;
}

// 印か名前を 1 つ読む。続けるなら -1、終わるならその番号
static int bas_opt(bas_cli_t *c, int argc, char **argv, int *i, io_t *io) {
    const char *a = argv[(*i)];
    // 【2026-12-05、監査 M2-5】bav は 32。ループの後で最大 19（ファイル・
    // -e と文・位置の引数 16）足すので、印は 11 個まで（1 回に最大 2 つ足す）
    if ((c->bn > 10)) {
        io_eprintf(io, "sgbasic: too many options\n");
        return 2;
    }
    if ((((!strcmp(a, "-e")) || (!strcmp(a, "-w"))) ||
         (!strcmp(a, "--width"))))
        return bas_value_opt(c, argc, argv, i, io);
    if (bas_flag(c, a))
        return -1;
    if (((!strcmp(a, "-h")) || (!strcmp(a, "--help")))) {
        basic_usage(io);
        return 0;
    }
    if ((a[0] == '-')) {
        io_eprintf(io, "sgbasic: unknown option %s\n", a);
        return 2;
    }
    if ((c->npos >= (int)(sizeof c->pos / sizeof c->pos[0]))) {
        io_eprintf(io, "sgbasic: too many arguments\n");
        return 2;
    }
    c->pos[(c->npos++)] = a;
    return -1;
}

// stdin を読んで字にする。読めれば true
static bool bas_stdin(bas_cli_t *c, io_t *io) {
    sbuf_t in = {0};
    if ((!read_stdin(io, (&in))))
        return false;
    sb_add((&c->text), sb_str((&in)), in.n);
    c->use_text = true;
    sb_free((&in));
    return true;
}

// 名前と sgbasic_main の頭（ファイルか -e と字）を決める。ファイルが
// だめなら知らせて 1
static int bas_target(bas_cli_t *c, const char *file, char *abs, char *name,
                      uint32_t *size, io_t *io) {
    if (file) {
        if ((!resolve_file(io, "sgbasic", file, abs, size)))
            return 1;
        base_name(file, name, 64);
        c->bav[(c->bn++)] = abs;
        return 0;
    }
    snprintf(name, 64, "%s", (c->use_text ? "-e" : "sgbasic"));
    if (c->use_text) {
        c->bav[(c->bn++)] = "-e";
        c->bav[(c->bn++)] = sb_str((&c->text));
    }
    return 0;
}

// 読んだ状態を確かめ、ファイルか -e の字か直接モードかを決めて走らせる
static int bas_main(bas_cli_t *c, io_t *io) {
    const char *file = ((((!c->use_text) && (c->npos > 0)) ? c->pos[0] : NULL));
    const int arg0 = ((file ? 1 : 0));
    if ((file && c->use_text)) {
        io_eprintf(io, "sgbasic: use either -e or a program file\n");
        return 2;
    }
    if (((c->check && (!file)) && (!c->use_text))) {
        io_eprintf(io, "sgbasic: -c requires -e or a program file\n");
        return 2;
    }
    // ファイルも -e も無ければ直接モード。ただし stdin がパイプならそれを走らせる
    const bool repl = ((((!file) && (!c->use_text)) && (!bas_stdin(c, io))));
    char abs[SH_PATH], name[64];
    uint32_t size = 0;
    if (bas_target(c, file, abs, name, (&size), io))
        return 1;
    for (int i = arg0; (i < c->npos); (i++))
        c->bav[(c->bn++)] = c->pos[i]; // COMMAND$ の語
    sh_lang_opts_t o = {
        .lang = SH_LANG_BASIC,
        .path = ((file ? abs : NULL)),
        .size = size,
        .name = name,
        .cwd = sh_cwd(),
        .basic_argv = (const char *const *)c->bav,
        .basic_argc = c->bn,
        .repl = repl,
        .check_only = c->check,
        .repl_after = c->repl_after,
    };
    return sh_lang_run((&o), io);
}

// sgbasic [switches] [programfile] [arguments]（SPEC_shell_lang.md §4）。
// 引数なしなら直接モード
int c_sgbasic(int argc, char **argv, io_t *io) {
    bas_cli_t c;
    memset((&c), 0, sizeof c);
    int code = -1;
    for (int i = 1; ((i < argc) && (code < 0)); (i++))
        code = bas_opt((&c), argc, argv, (&i), io);
    if ((code < 0))
        code = bas_main((&c), io);
    sb_free((&c.text));
    return code;
}

// sgbc の既定の出力: x.bas -> x.sgb
static void basic_output_name(const char *abs, char *out, unsigned n) {
    snprintf(out, n, "%s", abs);
    char *dot = strrchr(out, '.');
    const char *slash = strrchr(out, '/');
    if ((dot && ((!slash) || (dot > slash))))
        *dot = 0;
    strncat(out, ".sgb", ((n - strlen(out)) - 1u));
}

// SGCALC（ファームに埋め込んだ像。2026-11-04）
int c_sgcalc(int argc, char **argv, io_t *io) {
    if ((argc > 2)) {
        io_eprintf(io, "sgcalc [file]\n");
        return 2;
    }
    char abs[SH_PATH];
    const char *av[1];
    int ac = 0;
    if ((argc == 2)) {
        if ((!resolve_file(io, "sgcalc", argv[1], abs, NULL)))
            return 1;
        av[(ac++)] = abs;
    }
    const sh_lang_opts_t o = {
        .lang = SH_LANG_SGX,
        .path = ((ac ? abs : NULL)),
        .name = "sgcalc",
        .cwd = sh_cwd(),
        .argv = av,
        .argc = ac,
        .image = sgcalc_image,
        .image_n = sgcalc_image_size,
    };
    return sh_lang_run((&o), io);
}

// SGNO TRACKER（ファームに埋め込んだ像。2026-11-04）
int c_tracker(int argc, char **argv, io_t *io) {
    if ((argc > 2)) {
        io_eprintf(io, "tracker [file]\n");
        return 2;
    }
    char abs[SH_PATH];
    const char *av[1];
    int ac = 0;
    if ((argc == 2)) {
        if ((!resolve_file(io, "tracker", argv[1], abs, NULL)))
            return 1;
        av[(ac++)] = abs;
    }
    (void)av;
    if ((!SA->request_tracker)) {
        io_eprintf(
            io,
            "tracker: this firmware cannot open the tracker from the shell\n");
        return 1;
    }
    const int e = SA->request_tracker((ac ? abs : NULL));
    if (e) {
        io_eprintf(io, "tracker: could not pass the request (%d)\n", e);
        return 1;
    }
    io_puts(io, "opening tracker...\n");
    SA->exit(
        0); // シェルは終わり、ファイラーが tracker を開く（2026-11-04、ABI 3.4）
    return 0;
}

// sgbc [-c] [-o outfile] programfile（mrbc に合わせた SG BASIC のコンパイラ）
static const cc_spec_t sgbc_spec = {
    "sgbc",
    LANG_VERSION_BASIC,
    "sgbc [-c] [-o outfile] programfile\n",
    NULL,
    "too many files",
    false,
    false,
};

int c_sgbc(int argc, char **argv, io_t *io) {
    char abs[SH_PATH], out[SH_PATH];
    uint32_t size = 0;
    bool check = false;
    const int r = cc_parse((&sgbc_spec), argc, argv, abs, out, (&size),
                           (&check), io, basic_output_name);
    if ((r >= 0))
        return r;
    const char *bav[8];
    int bn = 0;
    if (check) {
        bav[(bn++)] = "-c";
        bav[(bn++)] = abs;
    } else {
        bav[(bn++)] = "-C";
        bav[(bn++)] = abs;
        bav[(bn++)] = "-o";
        bav[(bn++)] = out;
    }
    sh_lang_opts_t o = {
        .lang = SH_LANG_BASIC,
        .path = abs,
        .size = size,
        .name = "sgbc",
        .cwd = sh_cwd(),
        .basic_argv = (const char *const *)bav,
        .basic_argc = bn,
        .compile_only = (!check),
        .out_path = out,
    };
    return sh_lang_run((&o), io);
}
