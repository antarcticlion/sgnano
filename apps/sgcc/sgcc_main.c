// sgcc_main.c — sgnano C99 コンパイラ CLI ドライバ (MIT License)
// 2026-12-14
//   使い方: sgcc [-target=<name>] [-I<dir>] [-D<name>[=<val>]] [-E] [-o <out.sgx>] <in.c>
//           sgcc --list-targets | --version | -h
#include "sgcc.h"
#include "sgcc_link.h"
#ifndef SGCC_HOST_TEST
#include <sgx_api.h>
extern const sgx_api_t *sgx;
#endif
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static void sgcc_out(const char *s, size_t n) {
    if (n == 0) return;
#ifndef SGCC_HOST_TEST
    if (sgx && sgx->term_write) sgx->term_write(s, (uint32_t)n);
#else
    fwrite(s, 1, n, stdout);
#endif
}

static void sgcc_puts(const char *s) {
    if (s) sgcc_out(s, strlen(s));
}

static void sgcc_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void sgcc_printf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) sgcc_out(buf, (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1);
}

static void sgcc_errf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void sgcc_errf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
#ifndef SGCC_HOST_TEST
    if (sgx && sgx->term_write_err) sgx->term_write_err(buf, (uint32_t)len);
    else if (sgx && sgx->term_write) sgx->term_write(buf, (uint32_t)len);
#else
    fwrite(buf, 1, len, stderr);
#endif
}

static void *need_mem(void *p, size_t n) {
    if ((p == NULL) && (n != 0)) {
        sgcc_errf("sgcc: out of memory (%lu bytes)\n", (unsigned long)n);
        exit(1);
    }
    return p;
}
void *sgcc_xmalloc(size_t n) { // (malloc) と書くと sgcc.h のマクロを通らない
    return need_mem((malloc)(n), n);
}
void *sgcc_xcalloc(size_t n, size_t size) {
    return need_mem((calloc)(n, size), (n * size));
}
void *sgcc_xrealloc(void *p, size_t n) {
    return need_mem((realloc)(p, n), n);
}

static void default_object_name(const char *in, char *out, size_t n) {
    const char *base = in;
    for (const char *p = in; *p; p++)
        if (*p == '/' || *p == '\\' || *p == ':') base = p + 1;
    size_t len = strlen(base);
    const char *dot = strrchr(base, '.');
    if (dot && dot != base) len = (size_t)(dot - base);
    if (len + 3u >= n) len = n - 4u;
    memcpy(out, base, len);
    out[len] = '.';
    out[len + 1] = 'o';
    out[len + 2] = 0;
}

static bool write_mem_file(const char *path, const uint8_t *data, uint32_t len,
                           sgcc_diag_t *diag) {
    if (!path) {
        sgcc_error(diag, NULL, 0, "output path is missing");
        return false;
    }
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        sgcc_error(diag, NULL, 0, "cannot open '%s' for writing", path ? path : "");
        return false;
    }
    bool ok = (len == 0 || fwrite(data, 1, len, fp) == len);
    fclose(fp);
    if (!ok) sgcc_error(diag, NULL, 0, "cannot write '%s'", path ? path : "");
    return ok;
}

// -E の出力から、標準ヘッダの範囲の印（SGCC_SYS_BEGIN / END）を除く
static void strip_sys_marks(char *s) {
    char *w = s;
    for (const char *r = s; *r != 0; r++) {
        if ((*r != SGCC_SYS_BEGIN) && (*r != SGCC_SYS_END)) *w++ = *r;
    }
    *w = 0;
}

typedef struct { sgcc_elf_obj_t *const *objs; int n; } obj_list_t;

// 読み終えたユニットを ELF オブジェクトにする。unit は返す
static bool unit_to_object(sgcc_unit_t *unit, const sgcc_opts_t *co, uint8_t **out,
                           uint32_t *out_len, sgcc_diag_t *diag) {
    sgcc_lower(unit, diag);
    sgcc_args_prepare(unit, co, diag);
    sgcc_stdio_prepare(unit, co);
    sgcc_libc_prepare(unit, co, diag);
    if (!diag->has_error) sgcc_optimize(unit, co);
    sgcc_soft_prepare(unit, co, diag);
    if (!diag->has_error) sgcc_optimize(unit, co);
    if (!diag->has_error) sgcc_gc_nodes(unit);
    bool ok = !diag->has_error;
    if (ok) ok = unit->target->build_object(unit, co, out, out_len, diag);
    sgcc_free_unit(unit);
    if (!ok) {
        free(*out);
        *out = NULL;
        *out_len = 0;
        return false;
    }
    return true;
}

static bool obj_user_def(const void *ctx, const char *name) {
    return sgcc_elf_defines((sgcc_elf_obj_t *const *)((const obj_list_t *)ctx)->objs,
                            ((const obj_list_t *)ctx)->n, name);
}

// malloc とファイル入出力（M33 以外）を、参照があるときだけ 1 つのオブジェクトにする。
// 要らなければ *out は NULL のまま
static bool build_libc_object(sgcc_elf_obj_t *const *objs, int nobj, const sgcc_target_t *tgt,
                              const sgcc_opts_t *opts, sgcc_elf_obj_t **out, sgcc_diag_t *diag) {
    *out = NULL;
    if ((tgt == NULL) || (tgt->build_object == NULL) || (strcmp(tgt->name, "m33-sgx") == 0)) {
        return true;
    }
    char **und = NULL;
    int nund = 0;
    sgcc_unit_t *const u = (sgcc_unit_t *)calloc(1, sizeof(*u));
    if ((u == NULL) || !sgcc_elf_collect_undefined(objs, nobj, &und, &nund)) {
        free(u);
        sgcc_error(diag, NULL, 0, "out of memory");
        return false;
    }
    u->target = tgt;
    u->str_id = 1;
    sgcc_opts_t co = *opts;
    co.emit_object = true;
    const obj_list_t list = {objs, nobj};
    bool ok = sgcc_libc_build(u, (const char *const *)und, nund, obj_user_def, &list, &co, diag);
    sgcc_elf_strip_optional(objs, nobj);
    if (!ok || (u->globals == NULL)) {
        sgcc_free_unit(u);
        sgcc_elf_free_names(und, nund);
        return ok;
    }
    for (int i = 0; i < nund; i++) { // 使う口だけを残す
        const size_t n = strlen(und[i]);
        if ((n > 0u) && (und[i][n - 1u] == '?')) und[i][n - 1u] = '\0';
    }
    u->reach_roots = (const char *const *)und;
    u->n_reach_roots = nund;
    uint8_t *b = NULL;
    uint32_t bl = 0;
    ok = unit_to_object(u, &co, &b, &bl, diag);
    sgcc_elf_free_names(und, nund);
    if (ok) *out = sgcc_elf_parse_memory(b, bl, "<libc>", diag);
    free(b);
    return (*out != NULL);
}

// 1 つの C ソースを、実行時を除いた ELF オブジェクトにする。
static bool compile_c_object(const char *in_path, const sgcc_target_t *tgt,
                             const sgcc_opts_t *opts, uint8_t **out,
                             uint32_t *out_len, sgcc_diag_t *diag) {
    *out = NULL;
    *out_len = 0;
    if (!tgt || !tgt->build_object) {
        sgcc_error(diag, NULL, 0,
                   "target '%s' does not support ELF object output (-c) yet",
                   tgt && tgt->name ? tgt->name : "?");
        return false;
    }
    sgcc_opts_t co = *opts;
    co.emit_object = true;
    char *pp = sgcc_preprocess_file(in_path, &co, tgt, diag);
    if (!pp) return false;
    if (co.preprocess_only) {
        strip_sys_marks(pp);
        sgcc_out(pp, strlen(pp));
        free(pp);
        return true;
    }
    sgcc_fold_ucn(pp);
    sgcc_tok_t *tok = sgcc_tokenize(pp, in_path, diag);
    if (!tok) { free(pp); return false; }
    sgcc_unit_t *unit = sgcc_parse(tok, in_path, tgt, diag);
    sgcc_free_tokens(tok);
    free(pp);
    if (!unit) return false;
    return unit_to_object(unit, &co, out, out_len, diag);
}

static int run_object_flow(const sgcc_target_t *tgt, const sgcc_opts_t *opts,
                           char *const *inputs, int n_inputs,
                           const char *out_path) {
    sgcc_diag_t diag = {0};
    sgcc_opts_t eff = *opts;
    uint8_t **objs_bytes = NULL;
    sgcc_elf_obj_t **objs = NULL;
    int nobj = 0, cap = n_inputs + 4;
    bool ok = false;

    if (opts->emit_object) {
        if (n_inputs != 1) {
            sgcc_errf("sgcc: -c expects exactly one source file\n");
            return 1;
        }
        if (sgcc_elf_is_elf_file(inputs[0])) {
            sgcc_errf("sgcc: -c does not accept an object file '%s'\n", inputs[0]);
            return 1;
        }
        uint8_t *bytes = NULL;
        uint32_t blen = 0;
        if (!compile_c_object(inputs[0], tgt, &eff, &bytes, &blen, &diag)) {
            sgcc_errf("sgcc: %s\n", diag.msg);
            return 1;
        }
        bool wr = write_mem_file(out_path, bytes, blen, &diag);
        free(bytes);
        if (!wr) {
            sgcc_errf("sgcc: %s\n", diag.msg);
            return 1;
        }
        return 0;
    }

    objs = (sgcc_elf_obj_t **)calloc((size_t)cap, sizeof *objs);
    objs_bytes = (uint8_t **)calloc((size_t)cap, sizeof *objs_bytes);
    if (!objs || !objs_bytes) {
        sgcc_errf("sgcc: out of memory\n");
        free(objs); free(objs_bytes);
        return 1;
    }
    for (int i = 0; i < n_inputs; i++) {
        if (nobj >= cap - 1) {
            int nc = cap * 2;
            sgcc_elf_obj_t **no = (sgcc_elf_obj_t **)realloc(objs, (size_t)nc * sizeof *no);
            uint8_t **nb = (uint8_t **)realloc(objs_bytes, (size_t)nc * sizeof *nb);
            if (!no || !nb) { sgcc_errf("sgcc: out of memory\n"); goto done; }
            objs = no; objs_bytes = nb; cap = nc;
        }
        sgcc_elf_obj_t *o = NULL;
        if (sgcc_elf_is_elf_file(inputs[i])) {
            o = sgcc_elf_parse_file(inputs[i], &diag);
            if (!o) { sgcc_errf("sgcc: %s\n", diag.msg); goto done; }
        } else {
            uint8_t *bytes = NULL;
            uint32_t blen = 0;
            if (!compile_c_object(inputs[i], tgt, &eff, &bytes, &blen, &diag)) {
                sgcc_errf("sgcc: %s\n", diag.msg);
                goto done;
            }
            o = sgcc_elf_parse_memory(bytes, blen, inputs[i], &diag);
            free(bytes);
            if (!o) { sgcc_errf("sgcc: %s\n", diag.msg); goto done; }
        }
        objs[nobj++] = o;
    }
    sgcc_elf_obj_t *lo = NULL;
    if (!build_libc_object(objs, nobj, tgt, &eff, &lo, &diag)) {
        sgcc_errf("sgcc: %s\n", diag.msg[0] ? diag.msg : "libc build failed");
        goto done;
    }
    if (lo != NULL) {
        if (nobj >= cap) {
            sgcc_elf_obj_t **const no =
                (sgcc_elf_obj_t **)realloc(objs, (size_t)(cap + 2) * sizeof(*no));
            if (no == NULL) {
                sgcc_elf_obj_free(lo);
                sgcc_errf("sgcc: out of memory\n");
                goto done;
            }
            objs = no;
            cap += 2;
        }
        objs[nobj++] = lo;
    }
    // 必要な実行時（base / math / stdio）を 1 つのオブジェクトにしてリンクする
    bool need_base = false, need_math = false;
    int need_stdio = -1;
    sgcc_elf_runtime_needs(objs, nobj, &need_base, &need_math, &need_stdio);
    if (need_base || need_math || (need_stdio >= 0)) {
        if (!tgt || !tgt->build_object) {
            sgcc_errf("sgcc: target '%s' does not support ELF object linking yet\n",
                      tgt && tgt->name ? tgt->name : "?");
            goto done;
        }
        sgcc_unit_t *rt = (sgcc_unit_t *)calloc(1, sizeof *rt);
        if (!rt) { sgcc_errf("sgcc: out of memory\n"); goto done; }
        rt->target = tgt;
        rt->str_id = 1;
        char **unds = NULL;
        int nunds = 0;
        if (!sgcc_elf_collect_undefined(objs, nobj, &unds, &nunds)) {
            sgcc_free_unit(rt);
            sgcc_errf("sgcc: out of memory\n");
            goto done;
        }
        rt->reach_roots = (const char *const *)unds;
        rt->n_reach_roots = nunds;
        sgcc_opts_t ropts = eff;
        ropts.emit_object = true;
        if (!sgcc_soft_build_runtime(rt, &ropts, need_math, need_stdio, &diag)) {
            sgcc_errf("sgcc: %s\n", diag.msg[0] ? diag.msg : "runtime build failed");
            sgcc_free_unit(rt);
            sgcc_elf_free_names(unds, nunds);
            goto done;
        }
        sgcc_optimize(rt, &ropts);
        uint8_t *rb = NULL;
        uint32_t rl = 0;
        bool rok = tgt->build_object(rt, &ropts, &rb, &rl, &diag);
        sgcc_free_unit(rt);
        sgcc_elf_free_names(unds, nunds);
        if (!rok) {
            sgcc_errf("sgcc: %s\n", diag.msg);
            free(rb);
            goto done;
        }
        sgcc_elf_obj_t *ro = sgcc_elf_parse_memory(rb, rl, "<runtime>", &diag);
        free(rb);
        if (!ro) { sgcc_errf("sgcc: %s\n", diag.msg); goto done; }
        if (nobj >= cap) {
            int nc = cap * 2;
            sgcc_elf_obj_t **no = (sgcc_elf_obj_t **)realloc(objs, (size_t)nc * sizeof *no);
            if (!no) { sgcc_elf_obj_free(ro); sgcc_errf("sgcc: out of memory\n"); goto done; }
            objs = no; cap = nc;
        }
        objs[nobj++] = ro;
    }
    if (strcmp(tgt->name, "6502") == 0)
        ok = sgcc_elf_link_6502(objs, nobj, out_path, opts->map_path,
                                opts->disasm_out, &diag);
    else
        ok = sgcc_elf_link_objects(objs, nobj, tgt, opts, out_path, &diag);
    if (!ok) sgcc_errf("sgcc: %s\n", diag.msg);
done:
    if (objs) for (int i = 0; i < nobj; i++) sgcc_elf_obj_free(objs[i]);
    free(objs);
    free(objs_bytes);
    return ok ? 0 : 1;
}

static int sgcc_main_impl(int argc, char **argv) {
    sgcc_targets_init();
    sgcc_opts_t opts = {0};
    opts.opt_level = SGCC_OS; // 既定は -Os（2026-12-18 ユーザー指示）
    const char *in_path = NULL;
    const char *in_paths[64];
    int n_in_paths = 0;
    char default_out[256] = "a.sgx";

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!a) continue;
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            sgcc_puts("Usage: sgcc [OPTIONS] <file.c> [file.o ...]\n"
                      "  -o <file>             Output file path (default: a.sgx / a.com / a.bin)\n"
                      "  --target=<name>       Select target backend (default: m33-sgx)\n"
                      "  --cpu=<name>          x86: 8086/186/286; 6502: 6502/65c02; z80: z80; 68000: 68000\n"
                      "  --fpu=<name>          x86 FPU: none (default), 8087, 287\n"
                      "  --list-targets        List available target backends\n"
                      "  -I<dir>               Add include search directory\n"
                      "  -D<NAME>[=<VAL>]      Define preprocessor macro\n"
                      "  -T <script>           Use a GNU ld style linker script\n"
                      "  -O0 | -O1 | -Os       None / light / smallest output (default: -Os)\n"
                      "  -c                    Compile to an ELF object (-o file.o, all targets)\n"
                      "  -d, --disasm          Disassemble an ELF object or linked image/executable\n"
                      "  -Map <file>           Write a link map (--map=<file>, -Map<file>)\n"
                      "  --disasm-out <file>   Write whole-program disassembly while linking\n"
                      "  -E                    Preprocess only (print to terminal)\n"
                      "  --version             Show compiler version\n");
            return 0;
        }
        if (strcmp(a, "--version") == 0) {
            sgcc_puts("sgcc 0.1.0 (sgnano C99 compiler, Phase 1, default target: m33-sgx)\n");
            return 0;
        }
        if (strcmp(a, "--list-targets") == 0) {
            int n = sgcc_target_count();
            for (int k = 0; k < n; k++) {
                const sgcc_target_t *t = sgcc_target_get(k);
                sgcc_printf("  %-12s %s\n", t->name, t->desc);
            }
            return 0;
        }
        if (strcmp(a, "-o") == 0 && i + 1 < argc) {
            opts.out_path = argv[++i];
        } else if (strncmp(a, "--target=", 9) == 0) {
            opts.target_name = a + 9;
        } else if (strcmp(a, "-target") == 0 && i + 1 < argc) {
            opts.target_name = argv[++i];
        } else if (strncmp(a, "--cpu=", 6) == 0) {
            opts.cpu_name = a + 6;
        } else if (strcmp(a, "--cpu") == 0 && i + 1 < argc) {
            opts.cpu_name = argv[++i];
        } else if (strncmp(a, "--fpu=", 6) == 0) {
            opts.fpu_name = a + 6;
        } else if (strcmp(a, "--fpu") == 0 && i + 1 < argc) {
            opts.fpu_name = argv[++i];
        } else if (strncmp(a, "-I", 2) == 0) {
            const char *dir = (a[2] != '\0') ? (a + 2) : ((i + 1 < argc) ? argv[++i] : NULL);
            if (dir && opts.n_incs < SGCC_MAX_INCS) opts.inc_dirs[opts.n_incs++] = dir;
        } else if (strncmp(a, "-D", 2) == 0) {
            const char *def = (a[2] != '\0') ? (a + 2) : ((i + 1 < argc) ? argv[++i] : NULL);
            if (def && opts.n_defs < SGCC_MAX_DEFS) opts.defines[opts.n_defs++] = def;
        } else if (strcmp(a, "-T") == 0 && i + 1 < argc) {
            opts.linker_script = argv[++i];
        } else if (strncmp(a, "-T", 2) == 0 && a[2] != '\0') {
            opts.linker_script = a + 2;
        } else if (strncmp(a, "--linker-script=", 16) == 0) {
            opts.linker_script = a + 16;
        } else if (strcmp(a, "--linker-script") == 0 && i + 1 < argc) {
            opts.linker_script = argv[++i];
        } else if (strcmp(a, "-c") == 0 || strcmp(a, "--compile-only") == 0) {
            opts.emit_object = true;
        } else if (strcmp(a, "-d") == 0 || strcmp(a, "--disasm") == 0 ||
                   strcmp(a, "--disassemble") == 0) {
            opts.disasm_mode = true;
        } else if (strcmp(a, "-Map") == 0 && i + 1 < argc) {
            opts.map_path = argv[++i];
        } else if (strncmp(a, "-Map", 4) == 0 && a[4] != '\0') {
            opts.map_path = a + 4;
        } else if (strcmp(a, "--map") == 0 && i + 1 < argc) {
            opts.map_path = argv[++i];
        } else if (strncmp(a, "--map=", 6) == 0) {
            opts.map_path = a + 6;
        } else if (strcmp(a, "--disasm-out") == 0 && i + 1 < argc) {
            opts.disasm_out = argv[++i];
        } else if (strncmp(a, "--disasm-out=", 13) == 0) {
            opts.disasm_out = a + 13;
        } else if (strcmp(a, "-O0") == 0) {
            opts.opt_level = SGCC_O0;
        } else if ((strcmp(a, "-O1") == 0) || (strcmp(a, "-O") == 0)) {
            opts.opt_level = SGCC_O1;
        } else if (strcmp(a, "-Os") == 0) {
            opts.opt_level = SGCC_OS;
        } else if (strcmp(a, "-E") == 0) {
            opts.preprocess_only = true;
        } else if (a[0] == '-' && a[1] != '\0') {
            sgcc_errf("sgcc: unknown option '%s'\n", a);
            return 1;
        } else {
            in_path = a;
            if (n_in_paths < 64) in_paths[n_in_paths++] = a;
            else { sgcc_errf("sgcc: too many input files\n"); return 1; }
        }
    }

    if (!in_path) {
        sgcc_errf("sgcc: no input file\n");
        return 1;
    }

    if (opts.disasm_mode) {
        if (n_in_paths != 1) {
            sgcc_errf("sgcc: --disasm expects one input file\n");
            return 1;
        }
        sgcc_diag_t dd = {0};
        FILE *fo = stdout;
        if (opts.out_path) {
            fo = fopen(opts.out_path, "wb");
            if (!fo) {
                sgcc_errf("sgcc: cannot open '%s' for writing\n", opts.out_path);
                return 1;
            }
        }
        bool dok = sgcc_elf_disasm_file(in_paths[0], fo, &dd);
        if (fo != stdout) fclose(fo);
        if (!dok) sgcc_errf("sgcc: %s\n", dd.msg);
        return dok ? 0 : 1;
    }

    bool object_flow = opts.emit_object || n_in_paths > 1 || opts.map_path ||
                       opts.disasm_out;
    for (int k = 0; k < n_in_paths && !object_flow; k++)
        if (sgcc_elf_is_elf_file(in_paths[k])) object_flow = true;
    if (object_flow) {
        sgcc_target_t const *otgt = NULL;
        sgcc_opts_t eopts = opts;
        if (!opts.emit_object) {
            const char *first_elf = NULL;
            for (int k = 0; k < n_in_paths; k++)
                if (sgcc_elf_is_elf_file(in_paths[k])) { first_elf = in_paths[k]; break; }
            if (first_elf) {
                sgcc_diag_t pd = {0};
                sgcc_elf_obj_t *peek = sgcc_elf_parse_file(first_elf, &pd);
                if (!peek) {
                    sgcc_errf("sgcc: %s\n", pd.msg);
                    return 1;
                }
                uint16_t pm = sgcc_elf_obj_machine(peek);
                uint32_t pf = sgcc_elf_obj_flags(peek);
                sgcc_elf_obj_free(peek);
                const char *tn = NULL;
                if (pm == SGCC_ELF_MACHINE_6502) {
                    tn = "6502";
                    if (!opts.cpu_name) eopts.cpu_name = (pf & 1u) ? "65c02" : "6502";
                } else if (pm == SGCC_ELF_MACHINE_M33) {
                    tn = "m33-sgx";
                } else if (pm == SGCC_ELF_MACHINE_X86) {
                    tn = "x86";
                    if (!opts.cpu_name) {
                        unsigned c = pf & 0xFFu;
                        eopts.cpu_name = c == 0 ? "8086" : (c == 1 ? "186" : (c == 2 ? "286" : NULL));
                    }
                    if (!opts.fpu_name) {
                        unsigned f = (pf >> 8) & 0xFFu;
                        eopts.fpu_name = f == 0 ? "none" : (f == 1 ? "8087" : (f == 2 ? "287" : NULL));
                    }
                } else if (pm == SGCC_ELF_MACHINE_Z80) {
                    tn = "z80";
                } else if (pm == SGCC_ELF_MACHINE_68000) {
                    switch (pf & SGCC_ELF_68K_FMT_MASK) {
                    case 0: tn = "68000"; break;
                    case 1: tn = "68000-human"; break;
                    case 2: tn = "68000-cpm"; break;
                    case 3: tn = "68000-os9"; break;
                    default: break;
                    }
                }
                if (!tn) {
                    sgcc_errf("sgcc: ELF machine 0x%x (flags 0x%x) is not supported for linking yet\n",
                              (unsigned)pm, (unsigned)pf);
                    return 1;
                }
                otgt = sgcc_target_find(tn);
                if (!otgt) {
                    sgcc_errf("sgcc: target '%s' is not registered\n", tn);
                    return 1;
                }
                eopts.target_name = otgt->name;
            } else {
                otgt = sgcc_target_find(opts.target_name);
                if (!otgt) {
                    sgcc_errf("sgcc: unknown target '%s'\n", opts.target_name ? opts.target_name : "");
                    return 1;
                }
                eopts.target_name = otgt->name;
            }
        } else {
            otgt = sgcc_target_find(opts.target_name);
            if (!otgt) {
                sgcc_errf("sgcc: unknown target '%s'\n", opts.target_name ? opts.target_name : "");
                return 1;
            }
            eopts.target_name = otgt->name;
        }
        if (opts.emit_object && !otgt->build_object) {
            sgcc_errf("sgcc: target '%s' does not support ELF object output (-c) yet\n",
                      otgt->name);
            return 1;
        }
        if (!opts.out_path) {
            if (opts.emit_object) {
                default_object_name(in_paths[0], default_out, sizeof default_out);
            } else {
                const char *ext = otgt->out_ext ? otgt->out_ext : ".out";
                snprintf(default_out, sizeof default_out, "a%s", ext);
            }
            eopts.out_path = default_out;
        }
        {
            const char *base = eopts.out_path;
            for (const char *p = eopts.out_path; p && *p; p++)
                if (*p == '/' || *p == '\\' || *p == ':') base = p + 1;
            eopts.app_name = base;
        }
        char *const *paths = (char *const *)in_paths;
        return run_object_flow(otgt, &eopts, paths, n_in_paths, eopts.out_path);
    }

    const sgcc_target_t *tgt = sgcc_target_find(opts.target_name);
    if (!tgt) {
        sgcc_errf("sgcc: unknown target '%s'\n", opts.target_name ? opts.target_name : "");
        return 1;
    }

    if (!opts.out_path) {
        const char *ext = (tgt->out_ext != NULL) ? tgt->out_ext : ".sgx";
        snprintf(default_out, sizeof(default_out), "a%s", ext);
        opts.out_path = default_out;
    }
    // アプリ名は出力ファイル名のベース名を使う
    const char *base = opts.out_path;
    for (const char *p = opts.out_path; *p; p++) {
        if (*p == '/' || *p == '\\' || *p == ':') base = p + 1;
    }
    opts.app_name = base;

    sgcc_diag_t diag = {0};
    char *pp_src = sgcc_preprocess_file(in_path, &opts, tgt, &diag);
    if (!pp_src) {
        sgcc_errf("sgcc: %s\n", diag.msg);
        return 1;
    }
    if (opts.preprocess_only) {
        strip_sys_marks(pp_src);
        sgcc_puts(pp_src);
        free(pp_src);
        return 0;
    }

    sgcc_fold_ucn(pp_src); // 識別子の国際文字名（C99 6.4.3）
    sgcc_tok_t *tok = sgcc_tokenize(pp_src, in_path, &diag);
    if (!tok) {
        sgcc_errf("sgcc: %s\n", diag.msg);
        free(pp_src);
        return 1;
    }

    sgcc_unit_t *unit = sgcc_parse(tok, in_path, tgt, &diag);
    sgcc_free_tokens(tok);
    free(pp_src);
    if (!unit) {
        sgcc_errf("sgcc: %s\n", diag.msg);
        return 1;
    }

    sgcc_lower(unit, &diag);
    sgcc_args_prepare(unit, &opts, &diag);
    sgcc_stdio_prepare(unit, &opts);
    sgcc_libc_prepare(unit, &opts, &diag);
    if (!diag.has_error) sgcc_optimize(unit, &opts);
    sgcc_soft_prepare(unit, &opts, &diag);
    if (!diag.has_error) sgcc_optimize(unit, &opts);
    if (!diag.has_error) sgcc_gc_nodes(unit);
    if (diag.has_error) {
        sgcc_free_unit(unit);
        sgcc_errf("sgcc: %s\n", diag.msg);
        return 1;
    }

    bool ok = tgt->emit_file(unit, &opts, opts.out_path, &diag);
    sgcc_free_unit(unit);
    if (!ok) {
        sgcc_errf("sgcc: %s\n", diag.msg);
        return 1;
    }
    return 0;
}

#ifndef SGCC_HOST_TEST
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return sgcc_main_impl(argc, argv);
}
#else
int main(int argc, char **argv) {
    return sgcc_main_impl(argc, argv);
}
#endif
