// sgsh の組み込みのコマンド（2026-11-01）。どれも io（stdin / stdout / stderr）を通して読み書きするので、パイプとリダイレクトがそのまま効く
#include "sh_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>

// ---- 小さな道具 ----
static bool resolve_or_err(io_t *io, const char *cmd, const char *path,
                           char *abs) {
    if (sh_resolve(path, abs, SH_PATH))
        return true;
    io_eprintf(io, "%s: %s: bad path\n", cmd, path);
    return false;
}

// 引数のファイルを順に、なければ stdin を 1 つの塊として渡す
typedef int (*each_fn)(const char *name, const char *data, uint32_t len,
                       io_t *io, void *user);
static int for_inputs(int argc, char **argv, int first, io_t *io,
                      const char *cmd, each_fn fn, void *user) {
    int st = 0;
    if ((first >= argc)) {
        sbuf_t all = {0};
        io_readall(io, (&all));
        st = fn(NULL, sb_str((&all)), all.n, io, user);
        sb_free((&all));
        return st;
    }
    for (int i = first; ((i < argc) && (!sh_intr())); (i++)) {
        if ((!strcmp(argv[i], "-"))) {
            sbuf_t all = {0};
            io_readall(io, (&all));
            if (fn("-", sb_str((&all)), all.n, io, user))
                st = 1;
            sb_free((&all));
            continue;
        }
        char abs[SH_PATH];
        if ((!resolve_or_err(io, cmd, argv[i], abs))) {
            st = 1;
            continue;
        }
        char *d;
        uint32_t L;
        const int e = sh_read_file(abs, (&d), (&L));
        if (e) {
            io_eprintf(io, "%s: %s: %s\n", cmd, argv[i], sh_strerror(e));
            st = 1;
            continue;
        }
        if (fn(argv[i], d, L, io, user))
            st = 1;
        sh_free(d);
    }
    return st;
}

// 行に分ける（終わりの改行の後ろの空の行は数えない）
typedef struct {
    char **v;
    unsigned n;
} lines_t;
static void split_lines(const char *d, uint32_t len, lines_t *L) {
    unsigned n = 0;
    for (uint32_t i = 0; (i < len); (i++))
        if ((d[i] == '\n'))
            n++;
    if ((len && (d[(len - 1u)] != '\n')))
        n++;
    L->v = sh_xalloc((sizeof(char *) * (n + 1u)));
    L->n = 0;
    uint32_t s = 0;
    for (uint32_t i = 0; ((i <= len) && (L->n < n)); (i++)) {
        if (((i == len) || (d[i] == '\n'))) {
            uint32_t e = i;
            if (((e > s) && (d[(e - 1u)] == '\r')))
                e--;
            L->v[(L->n++)] = sh_strndup((d + s), (e - s));
            s = ((i + 1u));
        }
    }
}
static void free_lines(lines_t *L) {
    for (unsigned i = 0; (i < L->n); (i++))
        sh_free(L->v[i]);
    sh_free(L->v);
    L->v = NULL;
    L->n = 0;
}

// -n 5 / -5 の形の数
static int opt_count(int argc, char **argv, int *i, long def) {
    long n = def;
    while (((((*i) < argc) && (argv[(*i)][0] == '-')) && argv[(*i)][1])) {
        if (((!strcmp(argv[(*i)], "-n")) && (((*i) + 1) < argc))) {
            n = strtol(argv[((*i) + 1)], NULL, 10);
            *i += 2;
        } else if (((argv[(*i)][1] >= '0') && (argv[(*i)][1] <= '9'))) {
            n = strtol((argv[(*i)] + 1), NULL, 10);
            (*i)++;
        } else
            break;
    }
    return (int)n;
}

// ---- ナビゲーション ----
static int c_cd(int argc, char **argv, io_t *io) {
    const char *to =
        (((argc > 1) ? argv[1]
                     : (sh_getvar("home") ? sh_getvar("home") : "S:/")));
    char abs[SH_PATH];
    // 【2026-12-05、監査 M2-1】sh_getvar の返す受け場は共有で、あとの sh_resolve が
    // sh_getvar("home") を呼ぶと上書きされ、cd - がいつも $home へ行っていた。写して使う
    char owd[SH_PATH];
    if ((!strcmp(to, "-"))) {
        const char *o = sh_getvar("owd");
        if ((!o)) {
            io_eprintf(io, "cd: no previous directory\n");
            return 1;
        }
        snprintf(owd, sizeof owd, "%s", o);
        to = owd;
    } else if ((argc <= 1)) { // $home も同じ受け場
        snprintf(owd, sizeof owd, "%s", to);
        to = owd;
    }
    char old[SH_PATH];
    snprintf(old, sizeof old, "%s", sh_cwd());
    if ((!resolve_or_err(io, "cd", to, abs)))
        return 1;
    if ((!sh_chdir(abs))) {
        io_eprintf(io, "%s: No such file or directory.\n", to);
        return 1;
    }
    sh_setvar1("owd", old);
    return 0;
}
static int c_pwd(int argc, char **argv, io_t *io) {
    (void)argc;
    (void)argv;
    io_printf(io, "%s\n", sh_cwd());
    return 0;
}

// ---- echo・printf ----
static int c_echo(int argc, char **argv, io_t *io) {
    int i = 1;
    bool nl = true;
    if (((i < argc) && (!strcmp(argv[i], "-n")))) {
        nl = false;
        i++;
    }
    for (; (i < argc); (i++)) {
        if ((i > (1 + (nl ? 0 : 1))))
            io_puts(io, " ");
        io_puts(io, argv[i]);
    }
    if (nl)
        io_puts(io, "\n");
    return 0;
}

// \n \t \e \033 \x1b などを直す（printf と echo -e で使う）
static void unescape(const char *s, sbuf_t *o) {
    for (; (*s); (s++)) {
        if ((((*s) != '\\') || (!s[1]))) {
            sb_addc(o, (*s));
            continue;
        }
        s++;
        switch ((*s)) {
        case 'n':
            sb_addc(o, '\n');
            break;
        case 't':
            sb_addc(o, '\t');
            break;
        case 'r':
            sb_addc(o, '\r');
            break;
        case 'a':
            sb_addc(o, 7);
            break;
        case 'b':
            sb_addc(o, 8);
            break;
        case 'e':
        case 'E':
            sb_addc(o, 0x1b);
            break;
        case '\\':
            sb_addc(o, '\\');
            break;
        case 'x': {
            unsigned v = 0, k = 0;
            while (
                ((k < 2) && (((s[1] >= '0') && (s[1] <= '9')) ||
                             (((s[1] | 32) >= 'a') && ((s[1] | 32) <= 'f'))))) {
                s++;
                v = (((v * 16u) +
                      (unsigned)(((*s) <= '9') ? ((*s) - '0')
                                               : ((((*s) | 32) - 'a') + 10))));
                k++;
            }
            sb_addc(o, (char)v);
            break;
        }
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7': {
            unsigned v = (unsigned)((*s) - '0'), k = 1;
            while ((((k < 3) && (s[1] >= '0')) && (s[1] <= '7'))) {
                s++;
                v = (((v * 8u) + (unsigned)((*s) - '0')));
                k++;
            }
            sb_addc(o, (char)v);
            break;
        }
        default:
            sb_addc(o, '\\');
            sb_addc(o, (*s));
            break;
        }
    }
}

static int c_printf(int argc, char **argv, io_t *io) {
    if ((argc < 2)) {
        io_eprintf(io, "usage: printf format [args...]\n");
        return 1;
    }
    sbuf_t fmt = {0};
    unescape(argv[1], (&fmt));
    int ai = 2;
    do {
        const char *f = sb_str((&fmt));
        for (; (*f); (f++)) {
            if (((*f) != '%')) {
                io_write(io, f, 1);
                continue;
            }
            f++;
            if (((*f) == '%')) {
                io_puts(io, "%");
                continue;
            }
            char spec[16] = "%";
            unsigned k = 1;
            while ((((*f) && strchr("-+ #0123456789.", (*f))) && (k < 12u)))
                spec[(k++)] = (*(f++));
            const char conv = (*f);
            if ((!conv))
                break;
            const char *arg = (((ai < argc) ? argv[(ai++)] : ""));
            char t[300];
            if (((conv == 'd') || (conv == 'i'))) {
                spec[(k++)] = 'l';
                spec[(k++)] = 'd';
                spec[k] = 0;
                snprintf(t, sizeof t, spec, strtol(arg, NULL, 0));
            } else if (((((conv == 'u') || (conv == 'x')) || (conv == 'X')) ||
                        (conv == 'o'))) {
                spec[(k++)] = 'l';
                spec[(k++)] = conv;
                spec[k] = 0;
                snprintf(t, sizeof t, spec,
                         (unsigned long)strtoul(arg, NULL, 0));
            } else if ((conv == 'c')) {
                t[0] = arg[0];
                t[1] = 0;
            } else if ((conv == 'b')) {
                sbuf_t u = {0};
                unescape(arg, (&u));
                io_write(io, sb_str((&u)), u.n);
                sb_free((&u));
                continue;
            } else {
                spec[(k++)] = 's';
                spec[k] = 0;
                snprintf(t, sizeof t, spec, arg);
            }
            io_puts(io, t);
        }
    } while (((ai < argc) && (ai > 2)));
    sb_free((&fmt));
    return 0;
}

// ---- ls ----
typedef struct {
    char *name;
    bool dir;
    uint8_t attr;
    uint32_t size, mtime;
} ent_t;
typedef struct {
    ent_t *v;
    unsigned n, cap;
    bool all;
} ents_t;
static void ents_cb(const sgx_dirent_t *e, void *user) {
    ents_t *E = user;
    char n[260];
    const unsigned L =
        (((e->name_len < (sizeof n - 1u)) ? e->name_len
                                          : ((unsigned)sizeof n - 1u)));
    memcpy(n, e->name, L);
    n[L] = 0;
    if (((!strcmp(n, ".")) || (!strcmp(n, ".."))))
        return;
    if (((!E->all) && ((n[0] == '.') || (e->attr & SGX_ATTR_HID))))
        return;
    if ((E->n == E->cap)) {
        E->cap = ((E->cap ? (E->cap * 2u) : 64u));
        E->v = sh_realloc(E->v, (sizeof(ent_t) * E->cap));
    }
    ent_t *x = (&E->v[(E->n++)]);
    x->name = sh_strdup(n);
    x->dir = e->is_dir;
    x->attr = e->attr;
    x->size = e->size;
    x->mtime = e->mtime;
}
static int ent_cmp(const void *a, const void *b) {
    const char *x = ((const ent_t *)a)->name, *y = ((const ent_t *)b)->name;
    for (; ((*x) && (*y)); (x++), (y++)) {
        const char cx = (((((*x) >= 'A') && ((*x) <= 'Z')) ? (char)((*x) + 32)
                                                           : (*x))),
                   cy = (((((*y) >= 'A') && ((*y) <= 'Z')) ? (char)((*y) + 32)
                                                           : (*y)));
        if ((cx != cy))
            return (((unsigned char)cx - (unsigned char)cy));
    }
    return (((unsigned char)(*x) - (unsigned char)(*y)));
}
static unsigned str_cols(const char *s) { // 端末での桁
    unsigned w = 0;
    const uint8_t *p = (const uint8_t *)s;
    while ((*p)) {
        uint32_t c;
        unsigned k;
        if (((*p) < 0x80u)) {
            c = (*p);
            k = 1;
        } else if (((*p) < 0xE0u)) {
            c = (((*p) & 31u));
            k = 2;
        } else if (((*p) < 0xF0u)) {
            c = (((*p) & 15u));
            k = 3;
        } else {
            c = (((*p) & 7u));
            k = 4;
        }
        for (unsigned j = 1; ((j < k) && p[j]); (j++))
            c = (((c << 6) | (p[j] & 63u)));
        p += k;
        w += term_cell_width(c);
    }
    return w;
}
static bool is_prog(const char *n) {
    const char *d = strrchr(n, '.');
    if ((!d))
        return false;
    char e[5] = {0};
    for (int i = 0; ((i < 4) && d[(1 + i)]); (i++))
        e[i] = (char)(((d[(1 + i)] >= 'a') && (d[(1 + i)] <= 'z'))
                          ? (d[(1 + i)] - 32)
                          : d[(1 + i)]);
    return ((
        (((((!strcmp(e, "RB")) || (!strcmp(e, "MRB"))) || (!strcmp(e, "PY"))) ||
          (!strcmp(e, "BAS"))) ||
         (!strcmp(e, "SGB"))) ||
        (!strcmp(e, "SGX"))));
}
static void ls_name(io_t *io, const ent_t *e, bool color, bool classify) {
    if ((color && e->dir))
        io_puts(io, "\x1b[1;34m");
    else if ((color && is_prog(e->name)))
        io_puts(io, "\x1b[1;32m");
    else if ((color && (e->attr & SGX_ATTR_SYS)))
        io_puts(io, "\x1b[33m");
    io_puts(io, e->name);
    if ((color && ((e->dir || is_prog(e->name)) || (e->attr & SGX_ATTR_SYS))))
        io_puts(io, "\x1b[0m");
    if ((classify && e->dir))
        io_puts(io, "/");
}
static void ls_long(io_t *io, const ent_t *e, bool color) {
    int y, mo, d, h, mi, s, wd;
    sh_time_parts(((uint64_t)e->mtime * 1000000u), (&y), (&mo), (&d), (&h),
                  (&mi), (&s), (&wd));
    io_printf(io, "%c%c%c%c%c %10lu %04d-%02d-%02d %02d:%02d ",
              (e->dir ? 'd' : '-'), ((e->attr & SGX_ATTR_RO) ? 'r' : '-'),
              ((e->attr & SGX_ATTR_HID) ? 'h' : '-'),
              ((e->attr & SGX_ATTR_SYS) ? 's' : '-'),
              ((e->attr & SGX_ATTR_ARC) ? 'a' : '-'), (unsigned long)e->size, y,
              mo, d, h, mi);
    ls_name(io, e, color, false);
    io_puts(io, "\n");
}
static void ls_columns(io_t *io, ents_t *E, bool color, bool classify) {
    unsigned w = 1;
    for (unsigned i = 0; (i < E->n); (i++)) {
        const unsigned c =
            ((str_cols(E->v[i].name) + ((classify && E->v[i].dir) ? 1u : 0u)));
        if ((c > w))
            w = c;
    }
    w += 2u;
    unsigned per = ((term_cols() / w));
    if ((!per))
        per = 1;
    const unsigned rows = ((((E->n + per) - 1u) / per));
    for (unsigned r = 0; (r < rows); (r++)) {
        for (unsigned c = 0; (c < per); (c++)) {
            const unsigned i = (((c * rows) + r));
            if ((i >= E->n))
                continue;
            ls_name(io, (&E->v[i]), color, classify);
            if (((((c + 1u) * rows) + r) < E->n))
                for (unsigned k = (str_cols(E->v[i].name) +
                                   ((classify && E->v[i].dir) ? 1u : 0u));
                     (k < w); (k++))
                    io_puts(io, " ");
        }
        io_puts(io, "\n");
    }
}
static int c_ls(int argc, char **argv, io_t *io) {
    bool lng = false, all = false, one = false, cls = false, dironly = false;
    int i = 1;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++))
        for (const char *o = (argv[i] + 1); (*o); (o++)) {
            if (((*o) == 'l'))
                lng = true;
            else if (((*o) == 'a'))
                all = true;
            else if (((*o) == '1'))
                one = true;
            else if (((*o) == 'F'))
                cls = true;
            else if (((*o) == 'd'))
                dironly = true;
            else {
                io_eprintf(io, "ls: unknown option -%c\n", (*o));
                return 1;
            }
        }
    const bool tty = io_out_tty(io);
    const bool color = tty;
    const char *def[1] = {"."};
    char **paths = (((i < argc) ? (argv + i) : (char **)def));
    const int np = (((i < argc) ? (argc - i) : 1));
    int st = 0;
    ents_t files = {0};
    files.all = true;
    for (int k = 0; (k < np); (k++)) { // ファイルの引数を先に
        char abs[SH_PATH];
        sgx_stat_t s;
        if ((!resolve_or_err(io, "ls", paths[k], abs))) {
            st = 1;
            continue;
        }
        if ((!sh_stat(abs, (&s)))) {
            io_eprintf(io, "ls: %s: No such file or directory\n", paths[k]);
            st = 1;
            continue;
        }
        if ((s.is_dir && (!dironly)))
            continue;
        if ((files.n == files.cap)) {
            files.cap = ((files.cap ? (files.cap * 2u) : 16u));
            files.v = sh_realloc(files.v, (sizeof(ent_t) * files.cap));
        }
        ent_t *x = (&files.v[(files.n++)]);
        x->name = sh_strdup(paths[k]);
        x->dir = s.is_dir;
        x->attr = s.attr;
        x->size = s.size;
        x->mtime = s.mtime;
    }
    if (files.n) {
        if (lng)
            for (unsigned k = 0; (k < files.n); (k++))
                ls_long(io, (&files.v[k]), color);
        else if ((one || (!tty)))
            for (unsigned k = 0; (k < files.n); (k++)) {
                ls_name(io, (&files.v[k]), color, cls);
                io_puts(io, "\n");
            }
        else
            ls_columns(io, (&files), color, cls);
    }
    bool printed = ((files.n > 0));
    for (unsigned k = 0; (k < files.n); (k++))
        sh_free(files.v[k].name);
    sh_free(files.v);
    if (dironly)
        return st;
    for (int k = 0; ((k < np) && (!sh_intr())); (k++)) {
        char abs[SH_PATH];
        sgx_stat_t s;
        if ((((!sh_resolve(paths[k], abs, sizeof abs)) ||
              (!sh_stat(abs, (&s)))) ||
             (!s.is_dir)))
            continue;
        ents_t E = {0};
        E.all = all;
        if (SA->list(abs, ents_cb, (&E))) {
            io_eprintf(io, "ls: %s: cannot read\n", paths[k]);
            st = 1;
            continue;
        }
        sh_sort(E.v, E.n, sizeof(ent_t), ent_cmp);
        if ((np > 1))
            io_printf(io, "%s%s:\n", (printed ? "\n" : ""), paths[k]);
        if (lng) {
            uint32_t total = 0;
            for (unsigned j = 0; (j < E.n); (j++))
                total += E.v[j].size;
            io_printf(io, "total %lu bytes in %u entries\n",
                      (unsigned long)total, E.n);
            for (unsigned j = 0; ((j < E.n) && (!sh_intr())); (j++))
                ls_long(io, (&E.v[j]), color);
        } else if ((one || (!tty)))
            for (unsigned j = 0; (j < E.n); (j++)) {
                ls_name(io, (&E.v[j]), color, cls);
                io_puts(io, "\n");
            }
        else if (E.n)
            ls_columns(io, (&E), color, cls);
        printed = true;
        for (unsigned j = 0; (j < E.n); (j++))
            sh_free(E.v[j].name);
        sh_free(E.v);
    }
    return st;
}

// ---- cat・head・tail・wc ----
static int cat_one(const char *name, const char *d, uint32_t len, io_t *io,
                   void *user) {
    (void)name;
    const bool number = (*(const bool *)user);
    if ((!number)) {
        io_write(io, d, len);
        return 0;
    }
    lines_t L;
    split_lines(d, len, (&L));
    for (unsigned i = 0; ((i < L.n) && (!sh_intr())); (i++))
        io_printf(io, "%6u  %s\n", (i + 1u), L.v[i]);
    free_lines((&L));
    return 0;
}
static int c_cat(int argc, char **argv, io_t *io) {
    int i = 1;
    bool number = false;
    if (((i < argc) && (!strcmp(argv[i], "-n")))) {
        number = true;
        i++;
    }
    return for_inputs(argc, argv, i, io, "cat", cat_one, (&number));
}
typedef struct {
    int n;
    bool tail;
    bool many;
} ht_t;
static int ht_one(const char *name, const char *d, uint32_t len, io_t *io,
                  void *user) {
    ht_t *h = user;
    if ((h->many && name))
        io_printf(io, "==> %s <==\n", name);
    lines_t L;
    split_lines(d, len, (&L));
    const unsigned n = (unsigned)((h->n < 0) ? 0 : h->n);
    const unsigned from = ((h->tail ? ((L.n > n) ? (L.n - n) : 0u) : 0u));
    const unsigned to = ((h->tail ? L.n : ((L.n < n) ? L.n : n)));
    for (unsigned i = from; (i < to); (i++))
        io_printf(io, "%s\n", L.v[i]);
    free_lines((&L));
    return 0;
}
static int c_head(int argc, char **argv, io_t *io) {
    int i = 1;
    ht_t h = {opt_count(argc, argv, (&i), 10), false, (((argc - i) > 1))};
    return for_inputs(argc, argv, i, io, argv[0], ht_one, (&h));
}
static int c_tail(int argc, char **argv, io_t *io) {
    int i = 1;
    ht_t h = {opt_count(argc, argv, (&i), 10), true, (((argc - i) > 1))};
    return for_inputs(argc, argv, i, io, argv[0], ht_one, (&h));
}

typedef struct {
    bool l, w, c;
    unsigned long tl, tw, tc;
    int files;
} wc_t;
static int wc_one(const char *name, const char *d, uint32_t len, io_t *io,
                  void *user) {
    wc_t *x = user;
    unsigned long l = 0, w = 0;
    bool in = false;
    for (uint32_t i = 0; (i < len); (i++)) {
        if ((d[i] == '\n'))
            l++;
        const bool sp =
            (((((d[i] == ' ') || (d[i] == '\t')) || (d[i] == '\n')) ||
              (d[i] == '\r')));
        if (((!sp) && (!in)))
            w++;
        in = (!sp);
    }
    if (x->l)
        io_printf(io, "%8lu", l);
    if (x->w)
        io_printf(io, "%8lu", w);
    if (x->c)
        io_printf(io, "%8lu", (unsigned long)len);
    io_printf(io, "%s%s\n", (name ? " " : ""), (name ? name : ""));
    x->tl += l;
    x->tw += w;
    x->tc += len;
    x->files++;
    return 0;
}
static int c_wc(int argc, char **argv, io_t *io) {
    wc_t x = {0};
    int i = 1;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++))
        for (const char *o = (argv[i] + 1); (*o); (o++)) {
            if (((*o) == 'l'))
                x.l = true;
            else if (((*o) == 'w'))
                x.w = true;
            else if ((((*o) == 'c') || ((*o) == 'm')))
                x.c = true;
        }
    if ((((!x.l) && (!x.w)) && (!x.c)))
        x.l = ((x.w = ((x.c = true))));
    const int st = for_inputs(argc, argv, i, io, "wc", wc_one, (&x));
    if ((x.files > 1)) {
        if (x.l)
            io_printf(io, "%8lu", x.tl);
        if (x.w)
            io_printf(io, "%8lu", x.tw);
        if (x.c)
            io_printf(io, "%8lu", x.tc);
        io_puts(io, " total\n");
    }
    return st;
}

// ---- grep（小さな正規表現: ^ $ . * + ? [..] \） ----
static bool re_here(const char *re, const char *s, bool icase);
static bool re_class(const char **pre, char c,
                     bool icase) { // *pre は '[' の次。] の次へ進める
    const char *p = (*pre);
    bool neg = false, ok = false;
    if (((*p) == '^')) {
        neg = true;
        p++;
    }
    if (((*p) == ']')) {
        if ((c == ']'))
            ok = true;
        p++;
    }
    const char lc =
        ((((icase && (c >= 'A')) && (c <= 'Z')) ? (char)(c + 32) : c));
    while (((*p) && ((*p) != ']'))) {
        char a = (*p);
        char b = a;
        if ((((p[1] == '-') && p[2]) && (p[2] != ']'))) {
            b = p[2];
            p += 3;
        } else
            p++;
        if (icase) {
            if (((a >= 'A') && (a <= 'Z')))
                a = (char)(a + 32);
            if (((b >= 'A') && (b <= 'Z')))
                b = (char)(b + 32);
        }
        if (((lc >= a) && (lc <= b)))
            ok = true;
    }
    if (((*p) == ']'))
        p++;
    *pre = p;
    return ((ok != neg));
}
static const char *re_atom_end(const char *re) {
    if ((((*re) == '\\') && re[1]))
        return ((re + 2));
    if (((*re) == '[')) {
        const char *p = ((re + 1));
        if (((*p) == '^'))
            p++;
        if (((*p) == ']'))
            p++;
        while (((*p) && ((*p) != ']')))
            p++;
        return (((*p) ? (p + 1) : p));
    }
    return ((re + 1));
}
static bool re_atom(const char *re, char c, bool icase) {
    if ((!c))
        return false;
    if (((*re) == '.'))
        return true;
    if (((*re) == '[')) {
        const char *p = ((re + 1));
        return re_class((&p), c, icase);
    }
    char r = ((((*re) == '\\') ? re[1] : (*re)));
    if (icase) {
        if (((r >= 'A') && (r <= 'Z')))
            r = (char)(r + 32);
        if (((c >= 'A') && (c <= 'Z')))
            c = (char)(c + 32);
    }
    return ((r == c));
}
static bool re_here(const char *re, const char *s, bool icase) {
    if ((!(*re)))
        return true;
    if (((re[0] == '$') && (!re[1])))
        return (!(*s));
    const char *e = re_atom_end(re);
    if (((((*e) == '*') || ((*e) == '+')) || ((*e) == '?'))) {
        const char op = (*e);
        const char *rest = ((e + 1));
        if ((op == '?'))
            return (
                ((re_atom(re, (*s), icase) && re_here(rest, (s + 1), icase)) ||
                 re_here(rest, s, icase)));
        const char *t = s;
        if ((op == '+')) {
            if ((!re_atom(re, (*t), icase)))
                return false;
            t++;
        }
        const char *u = t;
        while (re_atom(re, (*u), icase))
            u++;
        for (;;) {
            if (re_here(rest, u, icase))
                return true;
            if ((u == t))
                return false;
            u--;
        }
    }
    return ((re_atom(re, (*s), icase) && re_here(e, (s + 1), icase)));
}
static bool re_match(const char *re, const char *s, bool icase) {
    if ((re[0] == '^'))
        return re_here((re + 1), s, icase);
    do {
        if (re_here(re, s, icase))
            return true;
    } while ((*(s++)));
    return false;
}
typedef struct {
    const char *re;
    bool i, v, n, c, l, h, many, fixed;
    long total;
} grep_t;
static bool grep_hit(const grep_t *g, const char *line) {
    bool m;
    if (g->fixed) {
        if ((!g->i))
            m = ((strstr(line, g->re) != NULL));
        else {
            m = false;
            const size_t L = strlen(g->re);
            for (const char *p = line; ((*p) && (!m)); (p++)) {
                size_t k = 0;
                while (
                    (((k < L) && p[k]) &&
                     (((p[k] | 32) == (g->re[k] | 32)) || (p[k] == g->re[k]))))
                    k++;
                if ((k == L))
                    m = true;
            }
        }
    } else
        m = re_match(g->re, line, g->i);
    return ((m != g->v));
}
static int grep_one(const char *name, const char *d, uint32_t len, io_t *io,
                    void *user) {
    grep_t *g = user;
    lines_t L;
    split_lines(d, len, (&L));
    long cnt = 0;
    for (unsigned i = 0; ((i < L.n) && (!sh_intr())); (i++)) {
        if ((!grep_hit(g, L.v[i])))
            continue;
        cnt++;
        if ((g->c || g->l))
            continue;
        if (((g->many && (!g->h)) && name))
            io_printf(io, "%s:", name);
        if (g->n)
            io_printf(io, "%u:", (i + 1u));
        io_printf(io, "%s\n", L.v[i]);
    }
    if (g->c) {
        if (((g->many && (!g->h)) && name))
            io_printf(io, "%s:", name);
        io_printf(io, "%ld\n", cnt);
    }
    if ((g->l && cnt))
        io_printf(io, "%s\n", (name ? name : "(standard input)"));
    g->total += cnt;
    free_lines((&L));
    return 0;
}
static int c_grep(int argc, char **argv, io_t *io) {
    grep_t g = {0};
    int i = 1;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++)) {
        if ((!strcmp(argv[i], "--"))) {
            i++;
            break;
        }
        for (const char *o = (argv[i] + 1); (*o); (o++)) {
            switch ((*o)) {
            case 'i':
                g.i = true;
                break;
            case 'v':
                g.v = true;
                break;
            case 'n':
                g.n = true;
                break;
            case 'c':
                g.c = true;
                break;
            case 'l':
                g.l = true;
                break;
            case 'h':
                g.h = true;
                break;
            case 'F':
                g.fixed = true;
                break;
            default:
                io_eprintf(io, "grep: unknown option -%c\n", (*o));
                return 2;
            }
        }
    }
    if ((i >= argc)) {
        io_eprintf(io, "usage: grep [-ivncl hF] pattern [file...]\n");
        return 2;
    }
    g.re = argv[(i++)];
    g.many = (((argc - i) > 1));
    const int st = for_inputs(argc, argv, i, io, "grep", grep_one, (&g));
    return ((st ? 2 : (g.total ? 0 : 1)));
}

// ---- sort・uniq・tee ----
static bool sort_num, sort_rev, sort_fold;
static int sort_cmp(const void *a, const void *b) {
    const char *x = (*(char *const *)a), *y = (*(char *const *)b);
    int r;
    if (sort_num) {
        const long p = strtol(x, NULL, 10), q = strtol(y, NULL, 10);
        r = (((p < q) ? -1 : (p > q)));
    } else if (sort_fold) {
        r = 0;
        for (; ((*x) || (*y)); (x++), (y++)) {
            const char cx = (((((*x) >= 'A') && ((*x) <= 'Z'))
                                  ? (char)((*x) + 32)
                                  : (*x))),
                       cy = (((((*y) >= 'A') && ((*y) <= 'Z'))
                                  ? (char)((*y) + 32)
                                  : (*y)));
            if ((cx != cy)) {
                r = (((unsigned char)cx - (unsigned char)cy));
                break;
            }
            if (((!(*x)) || (!(*y))))
                break;
        }
    } else
        r = strcmp(x, y);
    return ((sort_rev ? (-r) : r));
}
// 行が多いと挿入では遅いので、ここはシェルソート
static void shell_sort(char **v, unsigned n) {
    for (unsigned gap = (n / 2u); gap; (gap /= 2u))
        for (unsigned i = gap; (i < n); (i++)) {
            char *t = v[i];
            unsigned j = i;
            while (((j >= gap) && (sort_cmp((&v[(j - gap)]), (&t)) > 0))) {
                v[j] = v[(j - gap)];
                j -= gap;
            }
            v[j] = t;
        }
}
static int c_sort(int argc, char **argv, io_t *io) {
    bool uniq = false;
    sort_num = ((sort_rev = ((sort_fold = false))));
    int i = 1;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++))
        for (const char *o = (argv[i] + 1); (*o); (o++)) {
            if (((*o) == 'n'))
                sort_num = true;
            else if (((*o) == 'r'))
                sort_rev = true;
            else if (((*o) == 'u'))
                uniq = true;
            else if (((*o) == 'f'))
                sort_fold = true;
        }
    sbuf_t all = {0};
    if ((i >= argc))
        io_readall(io, (&all));
    for (; (i < argc); (i++)) {
        char abs[SH_PATH], *d;
        uint32_t L;
        if ((!resolve_or_err(io, "sort", argv[i], abs)))
            continue;
        const int e = sh_read_file(abs, (&d), (&L));
        if (e) {
            io_eprintf(io, "sort: %s: %s\n", argv[i], sh_strerror(e));
            continue;
        }
        sb_add((&all), d, L);
        if ((L && (d[(L - 1u)] != '\n')))
            sb_addc((&all), '\n');
        sh_free(d);
    }
    lines_t Ls;
    split_lines(sb_str((&all)), all.n, (&Ls));
    sb_free((&all));
    shell_sort(Ls.v, Ls.n);
    for (unsigned k = 0; ((k < Ls.n) && (!sh_intr())); (k++)) {
        if (((uniq && k) && (!sort_cmp((&Ls.v[(k - 1u)]), (&Ls.v[k])))))
            continue;
        io_printf(io, "%s\n", Ls.v[k]);
    }
    free_lines((&Ls));
    return 0;
}
static int c_uniq(int argc, char **argv, io_t *io) {
    bool count = false, dup = false;
    int i = 1;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++))
        for (const char *o = (argv[i] + 1); (*o); (o++)) {
            if (((*o) == 'c'))
                count = true;
            else if (((*o) == 'd'))
                dup = true;
        }
    sbuf_t all = {0};
    if ((i < argc)) {
        char abs[SH_PATH], *d;
        uint32_t L;
        if ((!resolve_or_err(io, "uniq", argv[i], abs)))
            return 1;
        const int e = sh_read_file(abs, (&d), (&L));
        if (e) {
            io_eprintf(io, "uniq: %s: %s\n", argv[i], sh_strerror(e));
            return 1;
        }
        sb_add((&all), d, L);
        sh_free(d);
    } else
        io_readall(io, (&all));
    lines_t L;
    split_lines(sb_str((&all)), all.n, (&L));
    sb_free((&all));
    for (unsigned k = 0; (k < L.n);) {
        unsigned e = ((k + 1u));
        while (((e < L.n) && (!strcmp(L.v[e], L.v[k]))))
            e++;
        if (((!dup) || ((e - k) > 1u))) {
            if (count)
                io_printf(io, "%7u %s\n", (e - k), L.v[k]);
            else
                io_printf(io, "%s\n", L.v[k]);
        }
        k = e;
    }
    free_lines((&L));
    return 0;
}
static int c_tee(int argc, char **argv, io_t *io) {
    int i = 1;
    bool app = false;
    if (((i < argc) && (!strcmp(argv[i], "-a")))) {
        app = true;
        i++;
    }
    sbuf_t all = {0};
    io_readall(io, (&all));
    io_write(io, sb_str((&all)), all.n);
    int st = 0;
    for (; (i < argc); (i++)) {
        char abs[SH_PATH];
        if ((!resolve_or_err(io, "tee", argv[i], abs))) {
            st = 1;
            continue;
        }
        sbuf_t t = {0};
        char *old;
        uint32_t L;
        if ((app && (!sh_read_file(abs, (&old), (&L))))) {
            sb_add((&t), old, L);
            sh_free(old);
        }
        sb_add((&t), sb_str((&all)), all.n);
        const int e = sh_write_file(abs, sb_str((&t)), t.n);
        sb_free((&t));
        if (e) {
            io_eprintf(io, "tee: %s: %s\n", argv[i], sh_strerror(e));
            st = 1;
        }
    }
    sb_free((&all));
    return st;
}

// ---- ファイルの操作 ----
static int copy_tree(io_t *io, const char *src, const char *dst,
                     bool recursive);
typedef struct {
    io_t *io;
    const char *src, *dst;
    int st;
} ct_t;
static void copy_child(const char *name, bool is_dir, void *user) {
    ct_t *c = user;
    (void)is_dir;
    if ((c->st || sh_intr()))
        return;
    char a[SH_PATH], b[SH_PATH];
    // パスが長すぎて切れたら断る（切れた名前で別のファイルを写す・消すことになる。監査・低）
    if (((snprintf(a, sizeof a, "%s/%s", c->src, name) >= (int)sizeof a) ||
         (snprintf(b, sizeof b, "%s/%s", c->dst, name) >= (int)sizeof b))) {
        io_eprintf(c->io, "cp: %s/%s: path too long\n", c->src, name);
        c->st = 1;
        return;
    }
    if (copy_tree(c->io, a, b, true))
        c->st = 1;
}
static int copy_tree(io_t *io, const char *src, const char *dst,
                     bool recursive) {
    sgx_stat_t s;
    if ((!sh_stat(src, (&s)))) {
        io_eprintf(io, "cp: %s: No such file or directory\n", src);
        return 1;
    }
    if (s.is_dir) {
        if ((!recursive)) {
            io_eprintf(io, "cp: %s: Is a directory (use -r)\n", src);
            return 1;
        }
        // 自分の中へは写さない（cp -r dir dir/sub が止まらなかった。監査・低）
        {
            const size_t L = strlen(src);
            if (((strncasecmp(dst, src, L) == 0) &&
                 ((dst[L] == '/') || (dst[L] == 0)))) {
                io_eprintf(io, "cp: cannot copy a directory into itself: %s\n",
                           src);
                return 1;
            }
        }
        sgx_stat_t d;
        if ((!sh_stat(dst, (&d)))) {
            const int e = SA->mkdir(dst);
            if (e) {
                io_eprintf(io, "cp: %s: %s\n", dst, sh_strerror(e));
                return 1;
            }
        }
        // 一覧を先に集める（写しながら一覧を読むと下回りがぶつかる）
        ents_t E = {0};
        E.all = true;
        SA->list(src, ents_cb, (&E));
        ct_t c = {io, src, dst, 0};
        for (unsigned i = 0; (i < E.n); (i++)) {
            copy_child(E.v[i].name, E.v[i].dir, (&c));
            sh_free(E.v[i].name);
        }
        sh_free(E.v);
        return c.st;
    }
    char *data;
    uint32_t L;
    int e = sh_read_file(src, (&data), (&L));
    if (e) {
        io_eprintf(io, "cp: %s: %s\n", src, sh_strerror(e));
        return 1;
    }
    e = sh_write_file(dst, data, L);
    sh_free(data);
    if (e) {
        io_eprintf(io, "cp: %s: %s\n", dst, sh_strerror(e));
        return 1;
    }
    return 0;
}
// 行き先がフォルダなら、その中の同じ名前。0 = よい、1 = 行き先がフォルダでない（複数を写すのに）、2 = つないだパスが長すぎる
// 【2026-11-28】以前は長すぎるパスを黙って切っていて、別の名前のファイルを作りえた（-Wformat-truncation で見つけた）
enum { TP_OK = 0, TP_NOTDIR = 1, TP_LONG = 2 };
static int target_path(const char *dst_abs, const char *src_abs, bool many,
                       char *out) {
    sgx_stat_t d;
    if ((sh_stat(dst_abs, (&d)) && d.is_dir)) {
        char b[SH_PATH];
        sh_basename(src_abs, b, sizeof b);
        const int n =
            snprintf(out, SH_PATH, "%s%s%s", dst_abs,
                     ((dst_abs[(strlen(dst_abs) - 1)] == '/') ? "" : "/"), b);
        return ((((n < 0) || (n >= (int)SH_PATH)) ? TP_LONG : TP_OK));
    }
    if (many)
        return TP_NOTDIR;
    snprintf(out, SH_PATH, "%s",
             dst_abs); // dst_abs はもう SH_PATH に収まっている
    return TP_OK;
}
static bool target_or_err(io_t *io, const char *cmd, const char *arg,
                          const char *dst, const char *src, bool many,
                          char *to) {
    const int r = target_path(dst, src, many, to);
    if ((r == TP_NOTDIR))
        io_eprintf(io, "%s: %s: Not a directory\n", cmd, arg);
    else if ((r == TP_LONG))
        io_eprintf(io, "%s: %s: File name too long\n", cmd, arg);
    return ((r == TP_OK));
}
static int c_cp(int argc, char **argv, io_t *io) {
    int i = 1;
    bool rec = false;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++))
        for (const char *o = (argv[i] + 1); (*o); (o++))
            if ((((*o) == 'r') || ((*o) == 'R')))
                rec = true;
    if (((argc - i) < 2)) {
        io_eprintf(io, "usage: cp [-r] source... target\n");
        return 1;
    }
    char dst[SH_PATH];
    if ((!resolve_or_err(io, "cp", argv[(argc - 1)], dst)))
        return 1;
    const bool many = (((argc - i) > 2));
    int st = 0;
    for (int k = i; ((k < (argc - 1)) && (!sh_intr())); (k++)) {
        char src[SH_PATH], to[SH_PATH];
        if ((!resolve_or_err(io, "cp", argv[k], src))) {
            st = 1;
            continue;
        }
        if ((!target_or_err(io, "cp", argv[(argc - 1)], dst, src, many, to)))
            return 1;
        if ((!strcmp(src, to))) {
            io_eprintf(io, "cp: %s and %s are the same file\n", argv[k],
                       argv[(argc - 1)]);
            st = 1;
            continue;
        }
        if (copy_tree(io, src, to, rec))
            st = 1;
    }
    return st;
}
static int remove_tree(io_t *io, const char *abs, bool rec, bool force,
                       const char *cmd);
static int remove_tree(io_t *io, const char *abs, bool rec, bool force,
                       const char *cmd) {
    sgx_stat_t s;
    if ((!sh_stat(abs, (&s)))) {
        if ((!force))
            io_eprintf(io, "%s: %s: No such file or directory\n", cmd, abs);
        return ((force ? 0 : 1));
    }
    if (s.is_dir) {
        if ((!rec)) {
            io_eprintf(io, "%s: %s: Is a directory\n", cmd, abs);
            return 1;
        }
        ents_t E = {0};
        E.all = true;
        SA->list(abs, ents_cb, (&E));
        int st = 0;
        for (unsigned i = 0; (i < E.n); (i++)) {
            char c[SH_PATH];
            if ((snprintf(c, sizeof c, "%s/%s", abs, E.v[i].name) >=
                 (int)sizeof c)) { // 切れた名前で別のものを消さない（監査・低）
                io_eprintf(io, "%s: %s/%s: path too long\n", cmd, abs,
                           E.v[i].name);
                st = 1;
                sh_free(E.v[i].name);
                continue;
            }
            if ((((!st) && (!sh_intr())) &&
                 remove_tree(io, c, true, force, cmd)))
                st = 1;
            sh_free(E.v[i].name);
        }
        sh_free(E.v);
        if (st)
            return st;
    }
    const int e = SA->remove(abs);
    if (e) {
        io_eprintf(io, "%s: %s: %s\n", cmd, abs, sh_strerror(e));
        return 1;
    }
    return 0;
}
static int c_rm(int argc, char **argv, io_t *io) {
    int i = 1;
    bool rec = false, force = false;
    for (; (((i < argc) && (argv[i][0] == '-')) && argv[i][1]); (i++))
        for (const char *o = (argv[i] + 1); (*o); (o++)) {
            if ((((*o) == 'r') || ((*o) == 'R')))
                rec = true;
            else if (((*o) == 'f'))
                force = true;
        }
    if ((i >= argc)) {
        io_eprintf(io, "usage: rm [-rf] file...\n");
        return 1;
    }
    int st = 0;
    for (; ((i < argc) && (!sh_intr())); (i++)) {
        char abs[SH_PATH];
        if ((!resolve_or_err(io, "rm", argv[i], abs))) {
            st = 1;
            continue;
        }
        if ((strlen(abs) <= 3)) {
            io_eprintf(io, "rm: refusing to remove a drive root\n");
            st = 1;
            continue;
        }
        if (remove_tree(io, abs, rec, force, "rm"))
            st = 1;
    }
    return st;
}
static int c_mv(int argc, char **argv, io_t *io) {
    if ((argc < 3)) {
        io_eprintf(io, "usage: mv source... target\n");
        return 1;
    }
    char dst[SH_PATH];
    if ((!resolve_or_err(io, "mv", argv[(argc - 1)], dst)))
        return 1;
    const bool many = ((argc > 3));
    int st = 0;
    for (int k = 1; ((k < (argc - 1)) && (!sh_intr())); (k++)) {
        char src[SH_PATH], to[SH_PATH], ps[SH_PATH], pt[SH_PATH];
        if ((!resolve_or_err(io, "mv", argv[k], src))) {
            st = 1;
            continue;
        }
        if ((!target_or_err(io, "mv", argv[(argc - 1)], dst, src, many, to)))
            return 1;
        sh_dirname(src, ps, sizeof ps);
        sh_dirname(to, pt, sizeof pt);
        if ((!strcmp(ps, pt))) { // 同じフォルダの中なら名前を変えるだけ
            char nb[SH_PATH];
            sh_basename(to, nb, sizeof nb);
            const int e = SA->rename(src, to);
            if (e) {
                io_eprintf(io, "mv: %s: %s\n", argv[k], sh_strerror(e));
                st = 1;
            }
            continue;
        }
        // フォルダをまたぐ: 写してから消す
        if ((copy_tree(io, src, to, true) ||
             remove_tree(io, src, true, false, "mv")))
            st = 1;
    }
    return st;
}
static int c_mkdir(int argc, char **argv, io_t *io) {
    int i = 1;
    bool parents = false;
    if (((i < argc) && (!strcmp(argv[i], "-p")))) {
        parents = true;
        i++;
    }
    if ((i >= argc)) {
        io_eprintf(io, "usage: mkdir [-p] dir...\n");
        return 1;
    }
    int st = 0;
    for (; (i < argc); (i++)) {
        char abs[SH_PATH];
        if ((!resolve_or_err(io, "mkdir", argv[i], abs))) {
            st = 1;
            continue;
        }
        if (parents) {
            for (char *p = (abs + 3);; (p++)) {
                if ((((*p) == '/') || ((*p) == 0))) {
                    const char c = (*p);
                    *p = 0;
                    sgx_stat_t s;
                    if ((!sh_stat(abs, (&s)))) {
                        const int e = SA->mkdir(abs);
                        if (e) {
                            io_eprintf(io, "mkdir: %s: %s\n", abs,
                                       sh_strerror(e));
                            st = 1;
                            *p = c;
                            break;
                        }
                    }
                    *p = c;
                    if ((!c))
                        break;
                }
            }
            continue;
        }
        const int e = SA->mkdir(abs);
        if (e) {
            io_eprintf(io, "mkdir: %s: %s\n", argv[i], sh_strerror(e));
            st = 1;
        }
    }
    return st;
}
static int c_rmdir(int argc, char **argv, io_t *io) {
    int st = 0;
    for (int i = 1; (i < argc); (i++)) {
        char abs[SH_PATH];
        sgx_stat_t s;
        if ((!resolve_or_err(io, "rmdir", argv[i], abs))) {
            st = 1;
            continue;
        }
        if (((!sh_stat(abs, (&s))) || (!s.is_dir))) {
            io_eprintf(io, "rmdir: %s: Not a directory\n", argv[i]);
            st = 1;
            continue;
        }
        const int e = SA->remove(abs);
        if (e) {
            io_eprintf(io, "rmdir: %s: %s\n", argv[i], sh_strerror(e));
            st = 1;
        }
    }
    return st;
}
static int c_touch(int argc, char **argv, io_t *io) {
    int st = 0;
    for (int i = 1; (i < argc); (i++)) {
        char abs[SH_PATH];
        sgx_stat_t s;
        if ((!resolve_or_err(io, "touch", argv[i], abs))) {
            st = 1;
            continue;
        }
        int e = 0;
        if ((!sh_stat(abs, (&s))))
            e = sh_write_file(abs, "", 0);
        else if ((!s.is_dir)) {
            char *d;
            uint32_t L;
            e = sh_read_file(abs, (&d), (&L));
            if ((!e)) {
                e = sh_write_file(abs, d, L);
                sh_free(d);
            }
        } // 書き直して日時を新しく
        if (e) {
            io_eprintf(io, "touch: %s: %s\n", argv[i], sh_strerror(e));
            st = 1;
        }
    }
    return st;
}

// ---- 変数・環境・別名・履歴 ----
static int c_set(int argc, char **argv, io_t *io) {
    if ((argc == 1)) {
        sh_list_vars(io);
        return 0;
    }
    // set name / set name = word / set name = ( words ) / set a=b
    int i = 1;
    while ((i < argc)) {
        char name[64];
        const char *a = argv[i];
        const char *eq = strchr(a, '=');
        if (eq) {
            snprintf(name, sizeof name, "%.*s", (int)(eq - a), a);
            if (eq[1]) {
                sh_setvar1(name, (eq + 1));
                i++;
                continue;
            }
            i++;
        } else {
            snprintf(name, sizeof name, "%s", a);
            i++;
            if (((i < argc) && (!strcmp(argv[i], "="))))
                i++;
            else {
                char *e[1] = {""};
                sh_setvar(name, 0, e);
                continue;
            }
        }
        if (((i < argc) && (!strcmp(argv[i], "(")))) {
            int j = ((i + 1));
            while (((j < argc) && strcmp(argv[j], ")")))
                j++;
            sh_setvar(name, ((j - i) - 1), ((argv + i) + 1));
            i = (((j < argc) ? (j + 1) : j));
        } else if ((i < argc)) {
            sh_setvar1(name, argv[i]);
            i++;
        } else
            sh_setvar1(name, "");
    }
    return 0;
}
static int c_unset(int argc, char **argv, io_t *io) {
    (void)io;
    for (int i = 1; (i < argc); (i++))
        sh_unsetvar(argv[i]);
    return 0;
}
static int c_setenv(int argc, char **argv, io_t *io) {
    if ((argc == 1)) {
        sh_list_env(io);
        return 0;
    }
    sh_setenv(argv[1], ((argc > 2) ? argv[2] : ""));
    return 0;
}
static int c_unsetenv(int argc, char **argv, io_t *io) {
    (void)io;
    for (int i = 1; (i < argc); (i++))
        sh_unsetenv(argv[i]);
    return 0;
}
static int c_printenv(int argc, char **argv, io_t *io) {
    if ((argc == 1)) {
        sh_list_env(io);
        return 0;
    }
    const char *v = sh_getenv(argv[1]);
    if ((!v))
        return 1;
    io_printf(io, "%s\n", v);
    return 0;
}
static int c_alias(int argc, char **argv, io_t *io) {
    if ((argc == 1)) {
        sh_list_alias(io);
        return 0;
    }
    if ((argc == 2)) {
        const char *a = sh_alias_get(argv[1]);
        if (a)
            io_printf(io, "%s\n", a);
        return ((a ? 0 : 1));
    }
    sbuf_t t = {0};
    for (int i = 2; (i < argc); (i++)) {
        if ((i > 2))
            sb_addc((&t), ' ');
        sb_adds((&t), argv[i]);
    }
    sh_alias_set(argv[1], sb_str((&t)));
    sb_free((&t));
    return 0;
}
static int c_unalias(int argc, char **argv, io_t *io) {
    (void)io;
    for (int i = 1; (i < argc); (i++))
        sh_alias_unset(argv[i]);
    return 0;
}
static int c_history(int argc, char **argv, io_t *io) {
    if (((argc > 1) && (!strcmp(argv[1], "-c")))) {
        hist_clear();
        return 0;
    }
    long n = (((argc > 1) ? strtol(argv[1], NULL, 10) : (long)hist_count()));
    const unsigned first = hist_first_number(), cnt = hist_count();
    unsigned from = first;
    if (((n >= 0) && ((unsigned)n < cnt)))
        from = (((first + cnt) - (unsigned)n));
    for (unsigned k = from; (k < (first + cnt)); (k++))
        io_printf(io, "%6u  %s\n", k, hist_get_number(k));
    return 0;
}
static int c_source(int argc, char **argv, io_t *io) {
    if ((argc < 2)) {
        io_eprintf(io, "usage: source file\n");
        return 1;
    }
    char abs[SH_PATH];
    if ((!resolve_or_err(io, "source", argv[1], abs)))
        return 1;
    return sh_source(abs, io);
}
static int c_run(int argc, char **argv, io_t *io) {
    if ((argc < 2)) {
        io_eprintf(io, "usage: run file [args...]\n");
        return 1;
    }
    char abs[SH_PATH];
    if ((!resolve_or_err(io, "run", argv[1], abs)))
        return 1;
    return sh_child_run(abs, (argc - 1), (argv + 1), io);
}
static int c_exit(int argc, char **argv, io_t *io) {
    (void)io;
    sh_request_exit(((argc > 1) ? (int)strtol(argv[1], NULL, 10) : sh_status));
    return 0;
}

// ---- そのほか ----
static int c_clear(int argc, char **argv, io_t *io) {
    (void)argc;
    (void)argv;
    if (io_out_tty(io))
        term_clear_to_backlog();
    else
        io_puts(io, "\x1b[H\x1b[2J");
    return 0;
}
static int c_date(int argc, char **argv, io_t *io) {
    int y, mo, d, h, mi, s, wd;
    sh_time_parts(SA->utc_us(), (&y), (&mo), (&d), (&h), (&mi), (&s), (&wd));
    static const char *const W[7] = {"Sun", "Mon", "Tue", "Wed",
                                     "Thu", "Fri", "Sat"};
    if (((argc > 1) && (argv[1][0] == '+'))) { // +%Y-%m-%d などの小さな書式
        for (const char *p = (argv[1] + 1); (*p); (p++)) {
            if ((((*p) != '%') || (!p[1]))) {
                io_write(io, p, 1);
                continue;
            }
            p++;
            switch ((*p)) {
            case 'Y':
                io_printf(io, "%04d", y);
                break;
            case 'm':
                io_printf(io, "%02d", mo);
                break;
            case 'd':
                io_printf(io, "%02d", d);
                break;
            case 'H':
                io_printf(io, "%02d", h);
                break;
            case 'M':
                io_printf(io, "%02d", mi);
                break;
            case 'S':
                io_printf(io, "%02d", s);
                break;
            case 'a':
                io_puts(io, W[wd]);
                break;
            case 's':
                io_printf(io, "%lu", (unsigned long)(SA->utc_us() / 1000000u));
                break;
            case '%':
                io_puts(io, "%");
                break;
            default:
                io_printf(io, "%%%c", (*p));
                break;
            }
        }
        io_puts(io, "\n");
        return 0;
    }
    io_printf(io, "%04d-%02d-%02d (%s) %02d:%02d:%02d JST%s\n", y, mo, d, W[wd],
              h, mi, s, (SA->clock_set() ? "" : " (clock not set)"));
    return 0;
}
static bool ci_eq(const char *a, const char *b) {
    while (((*a) && (*b))) {
        char x = (*(a++)), y = (*(b++));
        if (((x >= 'A') && (x <= 'Z')))
            x = (char)(x + 32);
        if (((y >= 'A') && (y <= 'Z')))
            y = (char)(y + 32);
        if ((x != y))
            return false;
    }
    return (((!(*a)) && (!(*b))));
}

static int c_sleep(int argc, char **argv, io_t *io) {
    const sh_launch_mode_t mode = sh_next_launch_mode;
    sh_next_launch_mode = SH_LAUNCH_FG;
    if ((argc < 2)) {
        io_eprintf(io, "usage: sleep seconds\n");
        return 1;
    }
    // 小数も（0.5 など）
    long sec = strtol(argv[1], NULL, 10);
    if ((sec > 1800000L)) // 約 20 日まで（掛け算の溢れを避ける。監査・低）
        sec = 1800000L;
    long ms = ((sec * 1000));
    const char *dot = strchr(argv[1], '.');
    if (dot) {
        long f = 0, k = 100;
        for (const char *p = (dot + 1); ((((*p) >= '0') && ((*p) <= '9')) && k);
             (p++), (k /= 10))
            f += ((((*p) - '0') * k));
        ms += f;
    }
    char text[64];
    snprintf(text, sizeof text, "sleep %s", argv[1]);
    return sh_job_start_sleep(ms, text, mode, io);
}
static int c_jobs(int argc, char **argv, io_t *io) {
    (void)argc;
    (void)argv;
    sh_bg_list(io);
    return 0;
}
static int c_wait(int argc, char **argv, io_t *io) {
    return sh_bg_wait(((argc > 1) ? argv[1] : NULL), io);
}
static int c_fg(int argc, char **argv, io_t *io) {
    return sh_job_fg(((argc > 1) ? argv[1] : NULL), io);
}
static int c_bg(int argc, char **argv, io_t *io) {
    return sh_job_bg(((argc > 1) ? argv[1] : NULL), io);
}
static int c_suspend(int argc, char **argv, io_t *io) {
    return sh_job_suspend(((argc > 1) ? argv[1] : NULL), io);
}
static int c_ends(int argc, char **argv, io_t *io) {
    bool force = false;
    int i = 1;
    if (((i < argc) && ((ci_eq(argv[i], "-9") || ci_eq(argv[i], "-f")) ||
                        ci_eq(argv[i], "-force")))) {
        force = true;
        i++;
    }
    if ((i >= argc)) {
        io_eprintf(io, "usage: ends [-9|-f] job_id | %%job_id\n");
        return 1;
    }
    int rc = 0;
    for (; (i < argc); (i++)) {
        if (sh_job_ends(argv[i], force, io))
            rc = 1;
    }
    return rc;
}
// OS/2 風の start [/f | /b] [/s] command [args...]（2026-11-24）
static int c_start(int argc, char **argv, io_t *io) {
    sh_launch_mode_t mode = SH_LAUNCH_FG;
    bool susp = false;
    int i = 1;
    while (((i < argc) && ((argv[i][0] == '/') || (argv[i][0] == '-')))) {
        const char *a = argv[i];
        if (((ci_eq(a, "/f") || ci_eq(a, "/fg")) || ci_eq(a, "-f"))) {
            mode = SH_LAUNCH_FG;
            i++;
        } else if (((ci_eq(a, "/b") || ci_eq(a, "/bg")) || ci_eq(a, "-b"))) {
            mode = SH_LAUNCH_BG;
            i++;
        } else if ((((ci_eq(a, "/s") || ci_eq(a, "/susp")) ||
                     ci_eq(a, "/suspend")) ||
                    ci_eq(a, "-s"))) {
            susp = true;
            i++;
        } else
            break;
    }
    if ((i >= argc)) {
        io_eprintf(io,
                   "usage: start [/f | /b] [/s] command [args...]\n"
                   "  /f  foreground (default)\n"
                   "  /b  background\n"
                   "  /s  start suspended (resume with fg / bg / resume)\n");
        return 1;
    }
    if (susp)
        mode = SH_LAUNCH_SUSP;
    return sh_launch_argv(mode, (argc - i), (argv + i), io);
}
// OS/2 風の detach command [args...]（バックグラウンド・非対話起動。2026-11-24）
static int c_detach(int argc, char **argv, io_t *io) {
    if ((argc < 2)) {
        io_eprintf(io, "usage: detach command [args...]\n");
        return 1;
    }
    return sh_launch_argv(SH_LAUNCH_BG, (argc - 1), (argv + 1), io);
}
static int c_true(int argc, char **argv, io_t *io) {
    (void)argc;
    (void)argv;
    (void)io;
    return 0;
}
static int c_false(int argc, char **argv, io_t *io) {
    (void)argc;
    (void)argv;
    (void)io;
    return 1;
}
static int c_which(int argc, char **argv, io_t *io) {
    int st = 0;
    for (int i = 1; (i < argc); (i++)) {
        const char *a = sh_alias_get(argv[i]);
        if (a)
            io_printf(io, "%s: \t aliased to %s\n", argv[i], a);
        else if (sh_find_cmd(argv[i]))
            io_printf(io, "%s: shell built-in command.\n", argv[i]);
        else {
            char abs[SH_PATH];
            if (sh_find_path(argv[i], abs, sizeof abs))
                io_printf(io, "%s: %s\n", argv[i], abs);
            else {
                io_eprintf(io, "%s: Command not found.\n", argv[i]);
                st = 1;
            }
        }
    }
    return st;
}
static int c_drives(int argc, char **argv, io_t *io) {
    (void)argc;
    (void)argv;
    sgx_drive_t d[26];
    const unsigned n = SA->drives(d, 26);
    static const char *const T[7] = {"?",    "FAT", "FAT (floppy)", "exFAT",
                                     "NTFS", "CD",  "other"};
    for (unsigned i = 0; (i < n); (i++))
        io_printf(io, "%c:  %-12s %s\n", d[i].letter,
                  ((d[i].type < 7) ? T[d[i].type] : "?"),
                  (d[i].ready ? "ready" : "not ready"));
    return 0;
}
static int hex_one(const char *name, const char *d, uint32_t len, io_t *io,
                   void *user) {
    (void)name;
    (void)user;
    for (uint32_t o = 0; ((o < len) && (!sh_intr())); (o += 16u)) {
        io_printf(io, "%08lx  ", (unsigned long)o);
        for (unsigned k = 0; (k < 16u); (k++)) {
            if (((o + k) < len))
                io_printf(io, "%02x ", (uint8_t)d[(o + k)]);
            else
                io_puts(io, "   ");
            if ((k == 7))
                io_puts(io, " ");
        }
        io_puts(io, " |");
        for (unsigned k = 0; ((k < 16u) && ((o + k) < len)); (k++)) {
            const char c = d[(o + k)];
            io_write(io, (((c >= 0x20) && (c < 0x7F)) ? (&c) : "."), 1);
        }
        io_puts(io, "|\n");
    }
    return 0;
}
static int c_hexdump(int argc, char **argv, io_t *io) {
    return for_inputs(argc, argv, 1, io, "hexdump", hex_one, NULL);
}
static int c_basename(int argc, char **argv, io_t *io) {
    if ((argc < 2))
        return 1;
    char b[SH_PATH];
    sh_basename(argv[1], b, sizeof b);
    if ((argc > 2)) {
        const size_t L = strlen(b), S = strlen(argv[2]);
        if (((L > S) && (!strcmp(((b + L) - S), argv[2]))))
            b[(L - S)] = 0;
    }
    io_printf(io, "%s\n", b);
    return 0;
}
static int c_dirname(int argc, char **argv, io_t *io) {
    if ((argc < 2))
        return 1;
    char b[SH_PATH];
    sh_dirname(argv[1], b, sizeof b);
    io_printf(io, "%s\n", b);
    return 0;
}
static int c_seq(int argc, char **argv, io_t *io) {
    long a = 1, inc = 1, b;
    if ((argc == 2))
        b = strtol(argv[1], NULL, 10);
    else if ((argc == 3)) {
        a = strtol(argv[1], NULL, 10);
        b = strtol(argv[2], NULL, 10);
    } else if ((argc == 4)) {
        a = strtol(argv[1], NULL, 10);
        inc = strtol(argv[2], NULL, 10);
        b = strtol(argv[3], NULL, 10);
    } else {
        io_eprintf(io, "usage: seq [first [incr]] last\n");
        return 1;
    }
    if ((!inc))
        return 1;
    for (long v = a; ((inc > 0) ? (v <= b) : (v >= b)); (v += inc)) {
        io_printf(io, "%ld\n", v);
        if (sh_intr())
            break;
    }
    return 0;
}
bool filer_shot_busy(void); // src/filer/filer.c（ファームの側）
void filer_request_shot(const char *dir);
// 見えている画面を PNG でいまのフォルダへ（Alt+PrintScreen と同じ。写し終わるまで画面を変えない）
typedef struct {
    unsigned n;
    char last[64];
} shotc_t;
static void shot_count(const char *name, bool is_dir, void *user) {
    shotc_t *c = user;
    if ((is_dir || (!sh_wild_match("scr_*.png", name))))
        return;
    c->n++;
    if ((strcmp(name, c->last) > 0))
        snprintf(c->last, sizeof c->last, "%s", name);
}
static int c_screenshot(int argc, char **argv, io_t *io) {
    (void)argc;
    (void)argv;
    shotc_t before = {0}, after = {0};
    sh_list_dir(
        sh_cwd(), shot_count,
        (&before)); // 前後で scr_*.png が増えたかで、書けたかを見る（空きが足りないと書けない。約 900KB）
    term_flush();
    filer_request_shot(sh_cwd());
    const uint32_t t0 = SA->ms();
    while ((filer_shot_busy() && ((SA->ms() - t0) < 60000u)))
        SA->sleep_us(20000);
    term_force_redraw(); // 進みの窓が上に描かれたので描き直す
    sh_list_dir(sh_cwd(), shot_count, (&after));
    if ((after.n > before.n)) {
        const char *c = sh_cwd();
        io_printf(io, "screenshot: %s%s%s\n", c,
                  ((c[(strlen(c) - 1u)] == '/') ? "" : "/"), after.last);
        return 0;
    }
    io_eprintf(
        io,
        "screenshot: could not save in %s (about 900 KB of free space is needed)\n",
        sh_cwd());
    return 1;
}
static int c_help(int argc, char **argv, io_t *io);

const sh_cmd_t sh_cmds[] = {
    {"7z", c_7z,
     "7z a archive.7z path... | x archive [-oDIR] [name...] | e (no folders) | l archive  (-mx=N)"},
    {"alias", c_alias, "alias [name [text]]  (\\!* = the arguments)"},
    {"basename", c_basename, "basename path [suffix]"},
    {"bunzip2", c_compress1, "bunzip2 [-k] [-f] [-v] file.bz2..."},
    {"bzip2", c_compress1,
     "bzip2 [-d] [-k] [-f] [-v] [-1..-9] file...  (file.bz2; -k keeps the original)"},
    {"cat", c_cat, "cat [-n] [file...]"},
    {"cd", c_cd, "cd [dir | - | ~]"},
    {"chdir", c_cd, "same as cd"},
    {"clear", c_clear, "clear the screen (the lines go to the backlog)"},
    {"cp", c_cp, "cp [-r] source... target"},
    {"date", c_date, "date [+format]  (%Y %m %d %H %M %S %a %s)"},
    {"dirname", c_dirname, "dirname path"},
    {"drives", c_drives, "list the drives"},
    {"echo", c_echo, "echo [-n] words..."},
    {"env", c_printenv, "same as printenv"},
    {"exit", c_exit, "exit [status]"},
    {"false", c_false, "status 1"},
    {"gunzip", c_compress1, "gunzip [-k] [-f] [-v] file.gz..."},
    {"gzip", c_compress1,
     "gzip [-d] [-k] [-f] [-v] [-1..-9] file...  (file.gz; -k keeps the original)"},
    {"grep", c_grep, "grep [-ivnclhF] pattern [file...]  (^ $ . * + ? [..])"},
    {"head", c_head, "head [-n N | -N] [file...]"},
    {"help", c_help, "this list"},
    {"hexdump", c_hexdump, "hexdump [file...]"},
    {"history", c_history, "history [N | -c]"},
    {"logout", c_exit, "same as exit"},
    {"lzma", c_compress1,
     "lzma [-d] [-k] [-f] [-v] [-0..-9] file...  (file.lzma)"},
    {"ls", c_ls, "ls [-la1Fd] [path...]"},
    {"micropython", c_micropython,
     "micropython [opts] [-c command | file] [args...]"},
    {"mkdir", c_mkdir, "mkdir [-p] dir..."},
    {"mirb", c_mirb, "mirb [switches]  (Ruby REPL)"},
    {"mpy-cross", c_mpy_cross, "mpy-cross ...  (not built in this firmware)"},
    {"mrbc", c_mrbc, "mrbc [switches] programfile  (-o outfile; .mrb)"},
    {"mruby", c_mruby, "mruby [switches] [-e command | file] [args...]"},
    {"mv", c_mv, "mv source... target"},
    {"printenv", c_printenv, "printenv [name]"},
    {"printf", c_printf,
     "printf format [args...]  (\\e \\033 \\x1b \\n; %s %d %x %c %b)"},
    {"pwd", c_pwd, "print the current directory"},
    {"rm", c_rm, "rm [-rf] file..."},
    {"rmdir", c_rmdir, "rmdir dir..."},
    {"run", c_run,
     "run file [args...]  (a language child: .rb / .mrb / .py / .bas / .sgb / .sgx)"},
    {"screenshot", c_screenshot,
     "save the screen as PNG in the current folder (same as Alt+PrintScreen)"},
    {"seq", c_seq, "seq [first [incr]] last"},
    {"set", c_set, "set [name [= word | = (words)]]"},
    {"setenv", c_setenv, "setenv [name [value]]"},
    {"sgbasic", c_sgbasic,
     "sgbasic [switches] [-e statement | file] [args...]"},
    {"sgbc", c_sgbc, "sgbc [-c] [-o outfile] programfile  (.sgb)"},
    {"sgcalc", c_sgcalc,
     "sgcalc [file]  (built-in spreadsheet: .ods / .fods / .csv)"},
    {"tracker", c_tracker,
     "tracker [file]  (built-in music tracker: .sgt / .smf)"},
    {"sleep", c_sleep, "sleep seconds"},
    {"start", c_start,
     "start [/f | /b] [/s] cmd [args...]  (OS/2 style: foreground / background / suspended)"},
    {"detach", c_detach,
     "detach cmd [args...]  (OS/2 style: start in background)"},
    {"jobs", c_jobs, "jobs  (list background / suspended jobs)"},
    {"fg", c_fg, "fg [id | %id]  (move job to foreground)"},
    {"bg", c_bg, "bg [id | %id]  (resume suspended job in background)"},
    {"resume", c_bg, "resume [id | %id]  (same as bg)"},
    {"suspend", c_suspend, "suspend [id | %id]  (suspend a background job)"},
    {"stop", c_suspend, "stop [id | %id]  (same as suspend)"},
    {"ends", c_ends, "ends [-9|-f] id | %id  (terminate a job)"},
    {"wait", c_wait, "wait [id | %id]  (wait for background job(s))"},
    {"sort", c_sort, "sort [-nrfu] [file...]"},
    {"source", c_source, "source file"},
    {"tail", c_tail, "tail [-n N | -N] [file...]"},
    {"tar", c_tar,
     "tar -c|-x|-t [-z|-j|-J|--lzma] [-v] -f archive [-C dir] [path...]  (c: the name picks .tar.gz etc.)"},
    {"tee", c_tee, "tee [-a] file..."},
    {"touch", c_touch, "touch file..."},
    {"true", c_true, "status 0"},
    {"uniq", c_uniq, "uniq [-cd] [file]"},
    {"unalias", c_unalias, "unalias name..."},
    {"unlzma", c_compress1, "unlzma [-k] [-f] [-v] file.lzma..."},
    {"unset", c_unset, "unset name..."},
    {"unsetenv", c_unsetenv, "unsetenv name..."},
    {"unxz", c_compress1, "unxz [-k] [-f] [-v] file.xz..."},
    {"unzip", c_unzip, "unzip [-l] [-q] [-j] [-d dir] archive [name...]"},
    {"wc", c_wc, "wc [-lwc] [file...]"},
    {"where", c_which, "same as which"},
    {"which", c_which, "which name..."},
    {"xz", c_compress1, "xz [-d] [-k] [-f] [-v] [-0..-9] file...  (file.xz)"},
    {"zip", c_zip,
     "zip [-r] [-q] [-0..-9] [-Z store|deflate|bzip2|lzma] archive[.zip] path..."},
};
const unsigned sh_ncmds = ((sizeof sh_cmds / sizeof sh_cmds[0]));

const sh_cmd_t *sh_find_cmd(const char *name) {
    for (unsigned i = 0; (i < sh_ncmds); (i++))
        if ((!strcmp(sh_cmds[i].name, name)))
            return (&sh_cmds[i]);
    return NULL;
}

static int c_help(int argc, char **argv, io_t *io) {
    (void)argc;
    (void)argv;
    for (unsigned i = 0; (i < sh_ncmds); (i++))
        io_printf(io, "  %-9s %s\n", sh_cmds[i].name, sh_cmds[i].help);
    io_puts(
        io,
        "  control: if (expr) cmd / if (expr) then ... else if (expr) then ... else ... endif,\n"
        "           while (expr) ... end, foreach v (words) ... end, repeat N cmd, break, continue,\n"
        "           switch (word) case pat: ... breaksw ... default: ... endsw, goto label (name:),\n"
        "           @ v = expr (@ v++, @ v += 2), time cmd\n"
        "  expr:    || && | ^ & == != =~ !~ <= >= < > << >> + - * / % ! ~ ( ), -e -d -f -z -s -w file\n"
        "  words:   $v ${v} $v[2] $v[2-3] $#v $?v $status $? $$ $<, `cmd`, 'quoted' \"$expanded\", \\x, ~, * ? [a-z] (also in the middle of a path)\n"
        "  I/O:     a | b, a |& b (stderr too), > >> >& >>& (stderr too), 2> 2>> (stderr only), < file, ; && || & (background: a program file or sleep)\n"
        "  history: !! !n !-n !str !$ !* !^ ^old^new; Up / Down search the history by what you typed\n"
        "  jobs:    cmd &, start [/f|/b] [/s] cmd, detach cmd, jobs, fg/bg/resume/suspend/stop/ends/wait [id], Ctrl-Z (suspend)\n"
        "  keys:    Tab completes (twice: list), Ctrl-A E B F K U W Y L C D Z, PgUp / PgDn: the backlog (256 KB)\n"
        "  files:   S:/SystemSettings/sgshrc (read at start), sgsh_history ($savehist lines)\n"
        "  screen:  VT220 escapes and all text attributes (SGR, SCO rotation, GSM / DECDHL / DECDWL double size)\n");
    return 0;
}
