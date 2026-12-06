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

// mruby [switches] [programfile] [arguments]（mruby 4.0 の POSIX 版に合わせる。SPEC_shell_lang.md §2）
int c_mruby(int argc, char **argv, io_t *io) {
    sbuf_t text = {0};
    bool use_text = false, have_eval = false, check = false, debug = false,
         verbose = false;
    const char *pos[24];
    int npos = 0;
    for (int i = 1; (i < argc); (i++)) {
        const char *a = argv[i];
        if ((!strcmp(a, "-e"))) {
            if (((++i) >= argc)) {
                io_eprintf(io, "mruby: -e requires a command\n");
                sb_free((&text));
                return 2;
            }
            if (use_text)
                sb_addc((&text), '\n');
            sb_adds((&text), argv[i]);
            use_text = true;
            have_eval = true;
        } else if ((!strcmp(a, "-c"))) {
            check = true;
        } else if ((!strcmp(a, "-b"))) {
            /* magic で見分ける */
        } else if ((!strcmp(a, "-d"))) {
            debug = true;
        } else if ((!strcmp(a, "-r"))) {
            if (((++i) >= argc)) {
                io_eprintf(io, "mruby: -r requires a library\n");
                sb_free((&text));
                return 2;
            }
            char abs[SH_PATH];
            uint32_t len = 0;
            char *data = NULL;
            if ((!resolve_file(io, "mruby", argv[i], abs, NULL))) {
                sb_free((&text));
                return 1;
            }
            if (sh_read_file(abs, (&data), (&len))) {
                io_eprintf(io, "mruby: %s: cannot read\n", argv[i]);
                sb_free((&text));
                return 1;
            }
            if (use_text)
                sb_addc((&text), '\n');
            sb_add((&text), data, len);
            sh_free(data);
            use_text = true;
        } else if (((!strcmp(a, "-v")) || (!strcmp(a, "--verbose")))) {
            io_printf(io, "%s\n", LANG_VERSION_RUBY);
            verbose = true;
        } else if ((!strcmp(a, "--version"))) {
            io_printf(io, "%s\n", LANG_VERSION_RUBY);
            sb_free((&text));
            return 0;
        } else if ((!strcmp(a, "--copyright"))) {
            io_puts(io, "mruby - Copyright (c) 2000-2026 mruby developers\n");
            sb_free((&text));
            return 0;
        } else if (((!strcmp(a, "-h")) || (!strcmp(a, "--help")))) {
            ruby_usage(io);
            sb_free((&text));
            return 0;
        } else if ((a[0] == '-')) {
            io_eprintf(io, "mruby: unknown option %s\n", a);
            sb_free((&text));
            return 2;
        } else if ((npos < (int)(sizeof pos / sizeof pos[0]))) {
            pos[(npos++)] = a;
        }
    }
    const char *file = NULL;
    int first_arg = 0;
    if (((!have_eval) && (npos > 0))) {
        file = pos[0];
        first_arg = 1;
    }
    if ((file &&
         ((debug || verbose) ||
          use_text))) { // 前置き（$DEBUG / $VERBOSE / -r）があるときはファイルも字にする
        char abs[SH_PATH], *data = NULL;
        uint32_t len = 0;
        if ((!resolve_file(io, "mruby", file, abs, NULL))) {
            sb_free((&text));
            return 1;
        }
        if (sh_read_file(abs, (&data), (&len))) {
            io_eprintf(io, "mruby: %s: cannot read\n", file);
            sb_free((&text));
            return 1;
        }
        if (use_text)
            sb_addc((&text), '\n');
        sb_add((&text), data, len);
        sh_free(data);
        use_text = true;
        file = NULL;
    }
    if (((!file) && (!use_text))) {
        sbuf_t in = {0};
        if (read_stdin(io, (&in))) {
            sb_add((&text), sb_str((&in)), in.n);
            use_text = true;
            sb_free((&in));
        } else {
            ruby_usage(io);
            sb_free((&text));
            return 1;
        }
    }
    if ((debug || verbose)) {
        sbuf_t pre = {0};
        if (debug)
            sb_adds((&pre), "$DEBUG = true\n");
        if (verbose)
            sb_adds((&pre), "$VERBOSE = true\n");
        sb_add((&pre), sb_str((&text)), text.n);
        sb_free((&text));
        text = pre;
        use_text = true;
    }
    if (((check && (!use_text)) && (!file))) {
        io_puts(io, "mruby: no program\n");
        sb_free((&text));
        return 2;
    }

    char name[64];
    if (file)
        base_name(file, name, sizeof name);
    else
        snprintf(name, sizeof name, "%s", (use_text ? "-e" : "-"));
    char abs[SH_PATH];
    uint32_t size = 0;
    if ((file && (!resolve_file(io, "mruby", file, abs, (&size))))) {
        sb_free((&text));
        return 1;
    }
    const char *args[16];
    int nargs = 0;
    for (int i = first_arg; ((i < npos) && (nargs < 16)); (i++))
        args[(nargs++)] = pos[i];
    sh_lang_opts_t o = {
        .lang = SH_LANG_RUBY,
        .path = ((file ? abs : NULL)),
        .size = size,
        .text = ((use_text ? sb_str((&text)) : NULL)),
        .text_len = ((use_text ? text.n : 0)),
        .name = name,
        .cwd = sh_cwd(),
        .argv = (const char *const *)args,
        .argc = nargs,
        .check_only = check,
    };
    const int code = sh_lang_run((&o), io);
    sb_free((&text));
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

// mrbc [-c] [-o outfile] programfile（-c は文法だけ。書き出しはシェルのタスクで行う: run_ruby）
int c_mrbc(int argc, char **argv, io_t *io) {
    const char *file = NULL, *outopt = NULL;
    bool check = false;
    for (int i = 1; (i < argc); (i++)) {
        const char *a = argv[i];
        if ((!strcmp(a, "-c")))
            check = true;
        else if ((!strcmp(a, "-o"))) {
            if (((++i) >= argc)) {
                io_eprintf(io, "mrbc: -o requires a path\n");
                return 2;
            }
            outopt = argv[i];
        } else if (((!strncmp(a, "-o", 2)) && a[2]))
            outopt = ((a + 2));
        else if ((((!strcmp(a, "-g")) || (!strcmp(a, "--remove-lv"))) ||
                  (!strcmp(a, "--no-optimize")))) { /* 受け取って捨てる */
        } else if (((!strcmp(a, "-v")) || (!strcmp(a, "--verbose"))))
            io_printf(io, "%s\n", LANG_VERSION_RUBY);
        else if ((!strcmp(a, "--version"))) {
            io_printf(io, "%s\n", LANG_VERSION_RUBY);
            return 0;
        } else if ((!strcmp(a, "--copyright"))) {
            io_puts(io, "mruby - Copyright (c) 2000-2026 mruby developers\n");
            return 0;
        } else if (((!strcmp(a, "-h")) || (!strcmp(a, "--help")))) {
            io_puts(io, "mrbc [-c] [-o outfile] programfile\n");
            return 0;
        } else if ((a[0] == '-')) {
            io_eprintf(io, "mrbc: unknown option %s\n", a);
            return 2;
        } else if ((!file))
            file = a;
        else {
            io_eprintf(io, "mrbc: too many files (one at a time)\n");
            return 2;
        }
    }
    if ((!file)) {
        io_eprintf(io, "mrbc: no program file\n");
        return 2;
    }
    char abs[SH_PATH], out[SH_PATH];
    uint32_t size = 0;
    if ((!resolve_file(io, "mrbc", file, abs, (&size))))
        return 1;
    if (outopt) {
        if ((!sh_resolve(outopt, out, sizeof out))) {
            io_eprintf(io, "mrbc: %s: bad output path\n", outopt);
            return 1;
        }
    } else
        mrb_output_name(abs, out, sizeof out);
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

// micropython [-c cmd | -m module | file] [args]（v1.2x の UNIX 版に合わせる。SPEC_shell_lang.md §3）
int c_micropython(int argc, char **argv, io_t *io) {
    const char *pos[24];
    int npos = 0;
    const char *cmd = NULL;
    bool repl_after = false, compile_only = false;
    for (int i = 1; (i < argc); (i++)) {
        const char *a = argv[i];
        if ((!strcmp(a, "-c"))) {
            if (((++i) >= argc)) {
                io_eprintf(io, "micropython: -c requires a command\n");
                return 2;
            }
            cmd = argv[i];
        } else if ((!strcmp(a, "-i")))
            repl_after = true;
        else if ((!strcmp(a, "-X"))) {
            if (((++i) >= argc)) {
                io_eprintf(io, "micropython: -X requires an option\n");
                return 2;
            }
            if ((!strcmp(argv[i], "compile-only")))
                compile_only = true;
            else if (strncmp(argv[i], "heapsize=", 9)) {
                io_eprintf(io, "micropython: unknown -X %s\n", argv[i]);
                return 2;
            }
        } else if ((!strcmp(a, "-m"))) {
            io_eprintf(io, "micropython: -m is not supported yet\n");
            return 1;
        } else if (((((!strcmp(a, "-O")) || (!strncmp(a, "-O", 2))) ||
                     (!strcmp(a, "-v"))) ||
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
        } else if ((npos < (int)(sizeof pos / sizeof pos[0])))
            pos[(npos++)] = a;
    }
    sbuf_t text = {0};
    bool use_text = false, repl = false;
    const char *file = NULL;
    int first_arg = 0;
    if (cmd) {
        sb_adds((&text), cmd);
        use_text = true;
    } else if ((npos > 0)) {
        file = pos[0];
        first_arg = 1;
    } else {
        sbuf_t in = {0};
        if (read_stdin(io, (&in))) {
            sb_add((&text), sb_str((&in)), in.n);
            use_text = true;
            sb_free((&in));
        } else
            repl = true;
    }
    if (((compile_only && (!use_text)) && (!file))) {
        io_eprintf(io, "micropython: -X compile-only requires a program\n");
        sb_free((&text));
        return 2;
    }
    char abs[SH_PATH], name[64];
    uint32_t size = 0;
    const char *argv0 = NULL;
    if (file) {
        if ((!resolve_file(io, "micropython", file, abs, (&size)))) {
            sb_free((&text));
            return 1;
        }
        argv0 = file;
        base_name(file, name, sizeof name);
    } else if (use_text) {
        argv0 = ((cmd ? "-c" : "-"));
        snprintf(name, sizeof name, "%s", argv0);
    } else {
        snprintf(name, sizeof name, "MicroPython");
    }
    const char *pav[20];
    int pac = 0;
    if (argv0)
        pav[(pac++)] = argv0;
    for (int i = first_arg; ((i < npos) && (pac < 20)); (i++))
        pav[(pac++)] = pos[i];
    sh_lang_opts_t o = {
        .lang = SH_LANG_PYTHON,
        .path = ((file ? abs : NULL)),
        .size = size,
        .text = ((use_text ? sb_str((&text)) : NULL)),
        .text_len = ((use_text ? text.n : 0)),
        .name = name,
        .cwd = sh_cwd(),
        .argv = (const char *const *)pav,
        .argc = pac,
        .repl = repl,
        .compile_only = compile_only,
        .repl_after = repl_after,
    };
    const int code = sh_lang_run((&o), io);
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

// sgbasic [switches] [programfile] [arguments]（SPEC_shell_lang.md §4）。引数なしなら直接モード
int c_sgbasic(int argc, char **argv, io_t *io) {
    const char *bav[32];
    int bn = 0;
    const char *pos[16];
    int npos = 0;
    sbuf_t text = {0};
    bool use_text = false, check = false, repl_after = false;
    for (int i = 1; (i < argc); (i++)) {
        const char *a = argv[i];
        // 【2026-12-05、監査 M2-5】bav は 32。ループの後で最大 19（ファイル・-e と文・位置の引数 16）
        // 足すので、印は 11 個まで（1 回に最大 2 つ足す）
        if ((bn > 10)) {
            io_eprintf(io, "sgbasic: too many options\n");
            sb_free((&text));
            return 2;
        }
        if ((!strcmp(a, "-e"))) {
            if (((++i) >= argc)) {
                io_eprintf(io, "sgbasic: -e requires a statement\n");
                sb_free((&text));
                return 2;
            }
            if (use_text)
                sb_addc((&text), '\n');
            sb_adds((&text), argv[i]);
            use_text = true;
        } else if ((!strcmp(a, "-c"))) {
            check = true;
            bav[(bn++)] = "-c";
        } else if ((!strcmp(a, "-i"))) {
            repl_after = true;
            bav[(bn++)] = "-i";
        } else if ((!strcmp(a, "-b")))
            bav[(bn++)] = "-b";
        else if (((!strcmp(a, "-q")) || (!strcmp(a, "--quiet"))))
            bav[(bn++)] = "-q";
        else if (((!strcmp(a, "-w")) || (!strcmp(a, "--width")))) {
            if (((++i) >= argc)) {
                io_eprintf(io, "sgbasic: -w requires a width\n");
                sb_free((&text));
                return 2;
            }
            bav[(bn++)] = "-w";
            bav[(bn++)] = argv[i];
        } else if ((!strcmp(a, "--long-errors")))
            bav[(bn++)] = "--long-errors";
        else if (((!strcmp(a, "-v")) || (!strcmp(a, "--verbose"))))
            bav[(bn++)] = "-v";
        else if ((!strcmp(a, "--version")))
            bav[(bn++)] = "--version";
        else if (((!strcmp(a, "-h")) || (!strcmp(a, "--help")))) {
            basic_usage(io);
            sb_free((&text));
            return 0;
        } else if ((a[0] == '-')) {
            io_eprintf(io, "sgbasic: unknown option %s\n", a);
            sb_free((&text));
            return 2;
        } else if ((npos < (int)(sizeof pos / sizeof pos[0])))
            pos[(npos++)] = a;
        else {
            io_eprintf(io, "sgbasic: too many arguments\n");
            sb_free((&text));
            return 2;
        }
    }
    const char *file = ((((!use_text) && (npos > 0)) ? pos[0] : NULL));
    const int arg0 = ((file ? 1 : 0));
    if ((file && use_text)) {
        io_eprintf(io, "sgbasic: use either -e or a program file\n");
        sb_free((&text));
        return 2;
    }
    if (((check && (!file)) && (!use_text))) {
        io_eprintf(io, "sgbasic: -c requires -e or a program file\n");
        sb_free((&text));
        return 2;
    }
    bool repl = (((!file) && (!use_text)));
    if (((!file) && (!use_text))) {
        sbuf_t in = {0};
        if (read_stdin(io, (&in))) {
            sb_add((&text), sb_str((&in)), in.n);
            use_text = true;
            repl = false;
            sb_free((&in));
        }
    }
    char abs[SH_PATH], name[64];
    uint32_t size = 0;
    if (file) {
        if ((!resolve_file(io, "sgbasic", file, abs, (&size)))) {
            sb_free((&text));
            return 1;
        }
        base_name(file, name, sizeof name);
        bav[(bn++)] = abs;
    } else {
        snprintf(name, sizeof name, "%s", (use_text ? "-e" : "sgbasic"));
        if (use_text) {
            bav[(bn++)] = "-e";
            bav[(bn++)] = sb_str((&text));
        }
    }
    for (int i = arg0; (i < npos); (i++))
        bav[(bn++)] = pos[i]; // COMMAND$ の語
    sh_lang_opts_t o = {
        .lang = SH_LANG_BASIC,
        .path = ((file ? abs : NULL)),
        .size = size,
        .name = name,
        .cwd = sh_cwd(),
        .basic_argv = (const char *const *)bav,
        .basic_argc = bn,
        .repl = repl,
        .check_only = check,
        .repl_after = repl_after,
    };
    const int code = sh_lang_run((&o), io);
    sb_free((&text));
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
int c_sgbc(int argc, char **argv, io_t *io) {
    const char *file = NULL, *outopt = NULL;
    bool check = false;
    for (int i = 1; (i < argc); (i++)) {
        const char *a = argv[i];
        if ((!strcmp(a, "-c")))
            check = true;
        else if ((!strcmp(a, "-o"))) {
            if (((++i) >= argc)) {
                io_eprintf(io, "sgbc: -o requires a path\n");
                return 2;
            }
            outopt = argv[i];
        } else if (((!strncmp(a, "-o", 2)) && a[2]))
            outopt = ((a + 2));
        else if ((!strcmp(a, "-v")))
            io_printf(io, "%s\n", LANG_VERSION_BASIC);
        else if ((!strcmp(a, "--version"))) {
            io_printf(io, "%s\n", LANG_VERSION_BASIC);
            return 0;
        } else if (((!strcmp(a, "-h")) || (!strcmp(a, "--help")))) {
            io_puts(io, "sgbc [-c] [-o outfile] programfile\n");
            return 0;
        } else if ((a[0] == '-')) {
            io_eprintf(io, "sgbc: unknown option %s\n", a);
            return 2;
        } else if ((!file))
            file = a;
        else {
            io_eprintf(io, "sgbc: too many files\n");
            return 2;
        }
    }
    if ((!file)) {
        io_eprintf(io, "sgbc: no program file\n");
        return 2;
    }
    char abs[SH_PATH], out[SH_PATH];
    uint32_t size = 0;
    if ((!resolve_file(io, "sgbc", file, abs, (&size))))
        return 1;
    if (outopt) {
        if ((!sh_resolve(outopt, out, sizeof out))) {
            io_eprintf(io, "sgbc: %s: bad output path\n", outopt);
            return 1;
        }
    } else
        basic_output_name(abs, out, sizeof out);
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
