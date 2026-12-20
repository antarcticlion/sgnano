/*
 * main.c - SG BASIC POSIX front end
 */
#include "sgbasic/compiler.h"
#include "sgbasic/vm.h"
#include "sgbasic/target.h"
#include "sgbasic/version.h"

#include <ctype.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef SG_TARGET_SGNANO
static void on_sigint(int sig) {
    (void)sig;
    basic_interrupt = 1;
}

static void install_signals(void) {
    struct sigaction sa;
    memset((&sa), 0, sizeof(sa));
    sa.sa_handler = on_sigint;
    sigemptyset((&sa.sa_mask));
    sa.sa_flags = 0;
    sigaction(SIGINT, (&sa), NULL);
}
#endif

static double monotonic_seconds(VM *vm) {
    return vm->target->monotonic(vm->target->ctx);
}

static void vm_recover(VM *vm) {
    vm->in_run = false;
    vm->nctx = 0;
    vm->reg_top = ((vm->code ? vm->code->max_regs : 0));
    vm->expr_depth = 0;
    vm->fn_depth = 0;
    vm->handling_error = false;
    vm->sp = 0;
    vm->normal_end = false;
}

// 表計算のマクロのソース（--macro）。sgnano のファームが上書きする（src/basic/fw/sgb_fw.c）
__attribute__((weak)) const char *sgb_macro_source(void) {
    return NULL;
}

// -e の文（行番号なし）をプログラムにする（2026-11-02、シェルの sgbasic -e）
static bool load_text(Program *p, const char *text) {
    char *copy = strdup(text);
    if ((!copy))
        return false;
    unsigned line_no = 0;
    char *s = copy;
    for (;;) {
        char *nl = strchr(s, '\n');
        if (nl)
            *nl = 0;
        size_t len = strlen(s);
        while (((len > 0) && (s[(len - 1)] == '\r')))
            s[(--len)] = 0;
        if ((len > 0)) {
            byte *tok = NULL;
            size_t tlen = 0;
            line_normalize(s, len, (&tok), (&tlen));
            if ((!tok)) {
                free(copy);
                return false;
            }
            prog_append(p, (uint16_t)((line_no + 1u) * 10u), 0, "", tok, tlen);
            free(tok);
            line_no++;
        }
        if ((!nl))
            break;
        s = ((nl + 1));
    }
    free(copy);
    return true;
}

static bool load_startup(Program *p, VM *vm, const char *path) {
    if (code_file_magic(vm->target, path)) {
        char err[160];
        Code *code = code_read_file(vm->target, path, err, sizeof(err));
        if ((!code)) {
            printf("%s: %s\n", path, err);
            return false;
        }
        vm_set_code(vm, code);
        return true;
    }
    if ((!prog_load_ascii(p, vm->target, path)))
        return false;
    Code *code = compiler_compile(p, vm);
    vm_set_code(vm, code);
    return true;
}

static void usage(const char *prog) {
    printf(
        SG_BASIC_NAME
        " " SG_BASIC_REVISION_LABEL " - register-VM Microsoft BASIC\n"
        "usage: %s [options] [program-file]\n"
        "\n"
        "  -e 'statement'      one-line program (may be repeated; no line numbers needed)\n"
        "  -c                  check syntax only (Syntax OK)\n"
        "  -i                  enter direct mode after running\n"
        "  -b                  load a .sgb program\n"
        "  -q, --quiet         suppress the banner and OK prompts\n"
        "      --long-errors   print long error names\n"
        "  -w, --width N       terminal width (default 72)\n"
        "  -r, --run           accepted for compatibility\n"
        "  -v, --verbose       print the version, then run\n"
        "  -C, --compile       compile a program to .sgb bytecode and exit\n"
        "  -o, --output FILE   output path for -C\n"
        "      --version       print version information\n"
        "  -h, --help          show this help\n"
        "\n"
        "Program files ending in .sgb are loaded as bytecode.  Other files\n"
        "are ASCII BASIC source and are compiled before execution.\n",
        prog);
}

static char *default_output(const char *input) {
    size_t len = strlen(input);
    const char *slash = strrchr(input, '/');
    const char *dot = strrchr(input, '.');
    size_t stem =
        (((dot && ((!slash) || (dot > slash))) ? (size_t)(dot - input) : len));
    char *out = malloc((stem + 5));
    if ((!out))
        return NULL;
    memcpy(out, input, stem);
    memcpy((out + stem), ".sgb", 5);
    return out;
}

static int compile_mode(Program *p, VM *vm, const char *input,
                        const char *output) {
    if ((!prog_load_ascii(p, vm->target, input))) {
        printf("%s: cannot load %s\n", SG_BASIC_NAME, input);
        return 1;
    }
    if ((setjmp(vm->error_jmp) != 0)) {
        vm_show_error(vm);
        return 1;
    }
    const Code *code = compiler_compile(p, vm);
    char err[160];
    char *out = ((output ? strdup(output) : default_output(input)));
    if ((!out)) {
        printf("%s: out of memory\n", SG_BASIC_NAME);
        return 1;
    }
    bool ok = code_write_file(code, vm->target, out, err, sizeof(err));
    if ((!ok))
        printf("%s: %s\n", SG_BASIC_NAME, err);
    else
        printf("%s: wrote %s\n", SG_BASIC_NAME, out);
    free(out);
    return ((ok ? 0 : 1));
}

// 直接モード（OK のプロンプト）。引数なしの起動と -i の後で使う（2026-11-02、段 4）
static int direct_loop(VM *vm, Program *program, CompilerHost *host) {
    char *line = NULL;
    size_t cap = 0;
    for (;;) {
        if (basic_interrupt) {
            basic_interrupt = 0;
            if ((vm->out_col != 0))
                vm_newline(vm);
            vm_puts(vm, "BREAK\n");
            vm_ready(vm);
        }
        int n = vm_getline(vm, (&line), (&cap));
        if ((n == -2)) {
            basic_interrupt = 0;
            if ((vm->out_col != 0))
                vm_newline(vm);
            vm_puts(vm, "BREAK\n");
            vm_ready(vm);
            continue;
        }
        if ((n < 0))
            break;

        char *s = line;
        while ((((*s) == ' ') || ((*s) == '\t')))
            s++;
        if (((*s) == 0))
            continue;

        if ((setjmp(vm->error_jmp) != 0)) {
            vm_show_error(vm);
            vm_recover(vm);
            vm_ready(vm);
            continue;
        }

        if (isdigit((unsigned char)(*s))) {
            unsigned long num = 0;
            const char *q = s;
            while (isdigit((unsigned char)(*q))) {
                num = (((num * 10) + (unsigned long)((*q) - '0')));
                if ((num > BASIC_MAX_LINENO)) {
                    vm->errcode = ERR_SN;
                    vm->err_has_line = false;
                    vm_show_error(vm);
                    q = NULL;
                    break;
                }
                q++;
            }
            if ((!q))
                continue;
            while ((((*q) == ' ') || ((*q) == '\t')))
                q++;
            if (((*q) == 0)) {
                prog_delete(program, (uint16_t)num);
                host->from_bytecode = false;
                vm->data_cursor = 0;
                continue;
            }
            byte *tok = NULL;
            size_t len = 0;
            line_normalize(q, strlen(q), (&tok), (&len));
            if ((!tok)) {
                vm->errcode = ERR_OM;
                vm->err_has_line = false;
                vm_show_error(vm);
                continue;
            }
            prog_insert(program, (uint16_t)num, tok, len);
            host->from_bytecode = false;
            free(tok);
            continue;
        }

        if (compiler_try_command(program, vm, s)) {
            vm->normal_end = false;
            continue;
        }

        byte *tok = NULL;
        size_t len = 0;
        line_normalize(s, strlen(s), (&tok), (&len));
        if ((!tok)) {
            vm->errcode = ERR_OM;
            vm->err_has_line = false;
            vm_show_error(vm);
            continue;
        }
        Code *code = compiler_compile_direct(tok, len, vm);
        free(tok);
        vm_run_direct(vm, code);
        vm_ready(vm);
    }

    if ((vm->target->is_tty(vm->target->ctx) && (vm->out_col != 0)))
        vm_newline(vm);
    free(line);
    files_close_all(vm);
    return 0;
}

int sgbasic_main(int argc, char **argv) {
    bool quiet_opt = false;
    bool compile_opt = false;
    bool check_opt = false;
    bool interactive_opt = false;
    const char *loadfile = NULL;
    const char *output = NULL;
    const char *cmd_args[16];
    int ncmd = 0;
    char *eval_buf = NULL;
    size_t eval_len = 0, eval_cap = 0;

    for (int i = 1; (i < argc); (i++)) {
        const char *a = argv[i];
        if (((!strcmp(a, "-q")) || (!strcmp(a, "--quiet")))) {
            quiet_opt = true;
        } else if ((!strcmp(a, "--long-errors"))) {
            /* applied after VM creation */
        } else if (((!strcmp(a, "-w")) || (!strcmp(a, "--width")))) {
            if (((i + 1) >= argc)) {
                printf("%s: missing width\n", argv[0]);
                return 2;
            }
            i++;
        } else if (((!strcmp(a, "-r")) || (!strcmp(a, "--run")))) {
        } else if ((!strcmp(a, "-e"))) {
            if (((i + 1) >= argc)) {
                printf("%s: -e requires a statement\n", argv[0]);
                free(eval_buf);
                return 2;
            }
            const char *s = argv[(++i)];
            const size_t n = strlen(s);
            if ((((eval_len + n) + 2u) > eval_cap)) {
                size_t nc = ((eval_cap ? (eval_cap * 2u) : 256u));
                while ((nc < ((eval_len + n) + 2u)))
                    nc *= 2u;
                char *p = realloc(eval_buf, nc);
                if ((!p)) {
                    free(eval_buf);
                    return 2;
                }
                eval_buf = p;
                eval_cap = nc;
            }
            memcpy((eval_buf + eval_len), s, n);
            eval_len += n;
            eval_buf[(eval_len++)] = '\n';
            eval_buf[eval_len] = 0;
        } else if ((!strcmp(a, "--macro"))) {
            // sgnano の表計算のマクロ（2026-11-15）: ソースはファームから（sgb_macro_source）。-e と同じく行番号なしの文の並び
            const char *s = sgb_macro_source();
            // cppcheck-suppress knownConditionTrueFalse   // 弱い関数: 実機では sgb_macro_source がリンク時に差し替わる
            if ((!s)) {
                printf("%s: --macro: no macro is running\n", argv[0]);
                free(eval_buf);
                return 2;
            }
            const size_t n = strlen(s);
            if ((((eval_len + n) + 2u) > eval_cap)) {
                size_t nc = ((eval_cap ? (eval_cap * 2u) : 256u));
                while ((nc < ((eval_len + n) + 2u)))
                    nc *= 2u;
                char *p = realloc(eval_buf, nc);
                if ((!p)) {
                    free(eval_buf);
                    return 2;
                }
                eval_buf = p;
                eval_cap = nc;
            }
            memcpy((eval_buf + eval_len), s, n);
            eval_len += n;
            eval_buf[(eval_len++)] = '\n';
            eval_buf[eval_len] = 0;
        } else if ((!strcmp(a, "-c"))) {
            check_opt = true;
        } else if ((!strcmp(a, "-i"))) {
            interactive_opt = true;
        } else if ((!strcmp(a, "-b"))) {
            /* .sgb is detected by the magic */
        } else if (((!strcmp(a, "-v")) || (!strcmp(a, "--verbose")))) {
            printf(SG_BASIC_NAME " " SG_BASIC_REVISION_LABEL "\n");
        } else if (((!strcmp(a, "-C")) || (!strcmp(a, "--compile")))) {
            compile_opt = true;
        } else if (((!strcmp(a, "-o")) || (!strcmp(a, "--output")))) {
            if (((i + 1) >= argc)) {
                printf("%s: missing output path\n", argv[0]);
                return 2;
            }
            output = argv[(++i)];
        } else if ((!strcmp(a, "--version"))) {
            printf(SG_BASIC_NAME " " SG_BASIC_REVISION_LABEL "\n");
            return 0;
        } else if (((!strcmp(a, "-h")) || (!strcmp(a, "--help")))) {
            usage(argv[0]);
            return 0;
        } else if ((a[0] == '-')) {
            printf("%s: unknown option %s\n", argv[0], a);
            return 2;
        } else if (((!eval_buf) && (!loadfile))) {
            loadfile = a;
        } else if ((ncmd < (int)(sizeof cmd_args / sizeof cmd_args[0]))) {
            cmd_args[(ncmd++)] = a; // COMMAND$ へ（2026-11-02、段 5）
        } else {
            printf("%s: too many arguments\n", argv[0]);
            return 2;
        }
    }

    if ((eval_buf && loadfile)) {
        printf("%s: use either -e or a program file\n", argv[0]);
        free(eval_buf);
        return 2;
    }
    if ((eval_buf && compile_opt)) {
        printf("%s: -e cannot be combined with -C\n", argv[0]);
        free(eval_buf);
        return 2;
    }
    if (((check_opt && (!eval_buf)) && (!loadfile))) {
        printf("%s: -c requires -e or a program file\n", argv[0]);
        free(eval_buf);
        return 2;
    }
    { // COMMAND$: プログラムの後ろの語を空白でつなぐ
        char *cmdline = (char *)malloc(BASIC_MAX_STR + 1u);
        if (cmdline) {
            size_t cl = 0;
            cmdline[0] = 0;
            for (int i = 0; ((i < ncmd) && (cl < BASIC_MAX_STR)); (i++)) {
                if (i)
                    cmdline[(cl++)] = ' ';
                for (const char *p = cmd_args[i];
                     ((*p) && (cl < BASIC_MAX_STR)); (p++))
                    cmdline[(cl++)] = (*p);
                cmdline[cl] = 0;
            }
            vm_set_command_line(cmdline);
            free(cmdline);
        }
    }

    SgTarget *target =
#ifdef SG_TARGET_SGNANO
        sgx_target_sgnano();
#elif defined(SG_TARGET_MINIMAL)
        sg_target_minimal();
#else
        sg_target_posix();
#endif
    VM *vm = (VM *)malloc(sizeof(*vm));
    if ((!vm)) {
        printf("%s: out of memory\n", SG_BASIC_NAME);
        free(eval_buf);
        return 1;
    }
    vm_init(vm, target);
    Program *program = program_new();
    CompilerHost host = {program, vm, false};
    compiler_install_host(vm, (&host));

    if ((target->text_width && (target->text_width(target->ctx) > 0)))
        vm->width = target->text_width(target->ctx);
    // -e / -c はバナーを出さない。-i はこれから対話するので、-q でなければ出す
    vm->quiet = (((quiet_opt ||
                  ((!interactive_opt) && ((eval_buf != NULL) || check_opt))) ||
                 (!target->is_tty(target->ctx))));
    vm->long_errors = false;
    for (int i = 1; (i < argc); (i++))
        if ((!strcmp(argv[i], "--long-errors")))
            vm->long_errors = true;
    for (int i = 1; (i < argc); (i++)) {
        if (((!strcmp(argv[i], "-w")) || (!strcmp(argv[i], "--width")))) {
            char *end = NULL;
            long w = strtol(argv[(i + 1)], (&end), 10);
            if (((((!end) || (*end)) || (w < 16)) || (w > 4096))) {
                printf("%s: invalid width\n", argv[0]);
                free(eval_buf);
                program_free(program);
                vm_destroy(vm);
                free(vm);
                return 2;
            }
            vm->width = (int)w;
        }
    }

#ifndef SG_TARGET_SGNANO
    install_signals();
#endif

    if (compile_opt) {
        if ((!loadfile)) {
            printf("%s: -C requires a program file\n", argv[0]);
            free(eval_buf);
            program_free(program);
            vm_destroy(vm);
            free(vm);
            return 2;
        }
        int rc = compile_mode(program, vm, loadfile, output);
        free(eval_buf);
        program_free(program);
        vm_destroy(vm);
        free(vm);
        return rc;
    }

    if ((!vm->quiet)) {
        vm_puts(vm, SG_BASIC_BANNER);
        if (((!eval_buf) && (!loadfile)))
            vm_ready(vm);
    }

    int rc = 0;
    bool have_program = false;
    if (eval_buf) {
        if ((setjmp(vm->error_jmp) != 0)) {
            vm_show_error(vm);
            vm_recover(vm);
            rc = 1;
            goto done;
        }
        if ((!load_text(program, eval_buf))) {
            printf("%s: out of memory\n", SG_BASIC_NAME);
            rc = 1;
            goto done;
        }
        if ((!check_opt)) {
            Code *code = compiler_compile(program, vm);
            vm_set_code(vm, code);
        }
        have_program = true;
    } else if (loadfile) {
        if ((setjmp(vm->error_jmp) != 0)) {
            vm_show_error(vm);
            vm_recover(vm);
            rc = 1;
            goto done;
        }
        if ((!load_startup(program, vm, loadfile))) {
            printf("%s: cannot load %s\n", SG_BASIC_NAME, loadfile);
            rc = 1;
            goto done;
        }
        have_program = true;
    }

    if (check_opt) {
        if (eval_buf) {
            if ((setjmp(vm->error_jmp) != 0)) {
                vm_show_error(vm);
                rc = 1;
                goto done;
            }
            (void)compiler_compile(program, vm);
        }
        printf("Syntax OK\n");
        goto done;
    }

    if (have_program) {
        double start = monotonic_seconds(vm);
        bool ran = vm_run(vm, true);
        double elapsed = ((monotonic_seconds(vm) - start));
        if ((ran && vm->normal_end)) {
            if ((vm->out_col != 0))
                vm_newline(vm);
            vm_printf(vm, "EXECUTION TIME: %.3f SEC\n", elapsed);
        }
        if (interactive_opt) {
            if ((!vm->quiet))
                vm_ready(vm);
            rc = direct_loop(vm, program, (&host));
        } else {
            files_close_all(vm);
        }
    } else {
        rc = direct_loop(vm, program, (&host));
    }

done:
    free(eval_buf);
    program_free(program);
    vm_destroy(vm);
    free(vm);
    return rc;
}

#ifndef SG_TARGET_SGNANO
int main(int argc, char **argv) {
    return sgbasic_main(argc, argv);
}
#endif
