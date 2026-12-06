// sgsh の本体（2026-11-01）: 入口、パス、変数・環境変数・別名、履歴の置き換え（!）、字句、語の展開（変数・コマンドの置き換え・
// ワイルドカード・~）、パイプとリダイレクト（stdin / stdout / stderr を分ける）、制御の文（if・while・foreach・repeat・@・break・continue）
#include "archive/arcfw.h"
#include "sh_int.h"
#include "filer/filer.h"
#include "mem/vmem.h"
#include "ruby/rbfs.h"
#include "ruby/rbpath.h"
#include "ruby/rbfh.h"
#include "ruby/rbmach.h"
#include "rtos/m33beatos.h"
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const sgx_api_t *SA;
int sh_status;
volatile bool
    sh_system_mode; // Kernel#system の実行中（言語の子を入れ子にしない。Ruby のタスクが立て、シェルのタスクが読む）
static bool shell_active; // sgsh が対話の入口を走らせている

#define HEAP_MAX (2u * 1024u * 1024u)
#define HIST_FILE "S:/SystemSettings/sgsh_history"
#define RC_FILE "S:/SystemSettings/sgshrc"

static char cwd[SH_PATH];
static bool exit_req;
static int exit_code;
static bool brk, cont;   // break / continue
static bool breaksw_req; // switch の breaksw
static int switch_depth; // いま走っている switch の深さ
static bool goto_req;    // goto の飛び先（sh_source が受ける）
static char goto_label[64];
static bool intr_flag, susp_flag;
bool sh_child_busy; // 子の言語を走らせている間（sh_child.c が立てる）
bool
    sh_child_owns_screen; // 前景の SGX の子が画面を持つ間（シェルの端末を描かない。2026-11-04）
bool rb_take_shell_child_stop(
    void); // rbrun.c: 子を止める頼み（Ctrl-C・Shift+ESC）を 1 度だけ取る
bool rb_take_shell_child_susp(
    void); // rbrun.c: 子を一時停止する頼み（Ctrl-Z）を 1 度だけ取る
static uint32_t last_poll_ms, last_flush_ms;

// 子が画面モード 2〜7 を使っている間は、シェルの端末を描かない（段 3）。テキスト面は子のものでもある
bool sh_draw_ok(void) {
    return (((!sh_child_owns_screen) &&
             ((!sh_child_busy) || (SA->mode() == SGX_MODE_TEXT))));
}

// ---- 誤りの戻り先（語の展開の途中の誤りなど） ----
static jmp_buf *err_jb;
static void sh_err(const char *fmt, ...)
    __attribute__((noreturn, format(printf, 1, 2)));
static void sh_err(const char *fmt, ...) {
    char t[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    term_outs(t);
    term_outs("\r\n");
    if (err_jb)
        longjmp((*err_jb), 1);
    SA->exit(1);
    for (;;) {
    }
}
void sh_oom(void) {
    sh_err("out of memory");
}

static void poll_keys_and_flush(void) {
    const uint32_t now = SA->ms();
    if (((now - last_poll_ms) >=
         30u)) { // キーは 30ms ごと、画面は 100ms ごと（描くのが重いので）
        last_poll_ms = now;
        if (sh_child_busy) {
            if (rb_take_shell_child_stop())
                intr_flag = true;
            if (rb_take_shell_child_susp())
                susp_flag = true;
        } else {
            if (sh_poll_intr())
                intr_flag = true;
            if (sh_take_susp())
                susp_flag = true;
        }
        if (SA->stop_requested()) {
            intr_flag = true;
            if ((!sh_child_busy))
                exit_req = true;
        }
        if (((now - last_flush_ms) >= 100u)) {
            last_flush_ms = now;
            if (sh_draw_ok())
                term_flush();
        }
    }
}

bool sh_intr(void) {
    if (intr_flag)
        return true;
    poll_keys_and_flush();
    return intr_flag;
}
bool sh_susp(void) {
    if (susp_flag)
        return true;
    poll_keys_and_flush();
    return susp_flag;
}
void sh_clear_intr(void) {
    intr_flag = false;
}
void sh_clear_susp(void) {
    susp_flag = false;
}

// ---- 入出力 ----
bool io_out_tty(const io_t *io) {
    return (((io->out == NULL) && (io->out_cb == NULL)));
}
static void
tty_write(const char *s,
          uint32_t n) { // \n -> \r\n（端末の LF は行を送るだけなので）
    uint32_t a = 0;
    for (uint32_t i = 0; (i < n); (i++)) {
        if ((s[i] == '\n')) {
            term_out((s + a), (i - a));
            term_out("\r\n", 2);
            a = ((i + 1u));
        }
    }
    term_out((s + a), (n - a));
    sh_intr();
}
static void io_cb_write(io_t *io, const char *s, uint32_t n, bool err) {
    if ((err ? io->err : io->out)) {
        sb_add((err ? io->err : io->out), s, n);
        return;
    }
    if (io->out_cb) {
        io->out_cb(io->out_user, s, n, err);
        sh_intr();
        return;
    }
    tty_write(s, n);
}
void io_write(io_t *io, const char *s, uint32_t n) {
    io_cb_write(io, s, n, false);
}
void io_ewrite(io_t *io, const char *s, uint32_t n) {
    io_cb_write(io, s, n, true);
}
void io_puts(io_t *io, const char *s) {
    io_write(io, s, (uint32_t)strlen(s));
}
void io_printf(io_t *io, const char *fmt, ...) {
    char t[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if ((n > 0))
        io_write(io, t,
                 (uint32_t)((n < (int)sizeof t) ? n : ((int)sizeof t - 1)));
}
void io_eprintf(io_t *io, const char *fmt, ...) {
    char t[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if ((n <= 0))
        return;
    const uint32_t L =
        (uint32_t)((n < (int)sizeof t) ? n : ((int)sizeof t - 1));
    if (io->err)
        sb_add(io->err, t, L);
    else
        tty_write(t, L);
}
bool io_getline(io_t *io, sbuf_t *line) {
    line->n = 0;
    if (line->p)
        line->p[0] = 0;
    if (io->in) {
        if ((io->in_pos >= io->in_n))
            return false;
        uint32_t s = io->in_pos, e = s;
        while (((e < io->in_n) && (io->in[e] != '\n')))
            e++;
        uint32_t L = ((e - s));
        if ((L && (io->in[((s + L) - 1u)] == '\r')))
            L--;
        sb_add(line, (io->in + s), L);
        io->in_pos = (((e < io->in_n) ? (e + 1u) : e));
        return true;
    }
    if (io->in_eof)
        return false;
    char b[1024];
    const int n = edit_line("", b, sizeof b, false);
    if ((n < 0)) {
        io->in_eof = true;
        if ((n == -2))
            intr_flag = true;
        return false;
    }
    sb_add(line, b, (uint32_t)n);
    return true;
}
void io_readall(io_t *io, sbuf_t *all) {
    sbuf_t L = {0};
    while (((!sh_intr()) && io_getline(io, (&L)))) {
        sb_add(all, sb_str((&L)), L.n);
        sb_addc(all, '\n');
    }
    sb_free((&L));
}

// ---- 日時（日本時間） ----
void sh_time_parts(uint64_t utc_us, int *y, int *mo, int *d, int *h, int *mi,
                   int *s, int *wd) {
    int64_t t = (((int64_t)(utc_us / 1000000u) + (9 * 3600)));
    int64_t days = ((t / 86400)), rem = ((t % 86400));
    if ((rem < 0)) {
        rem += 86400;
        days--;
    }
    *h = (int)(rem / 3600);
    *mi = (int)((rem / 60) % 60);
    *s = (int)(rem % 60);
    *wd = (int)((days + 4) % 7);
    if (((*wd) < 0))
        *wd += 7;
    days += 719468;
    const int64_t era = ((((days >= 0) ? days : (days - 146096)) / 146097));
    const unsigned doe = (unsigned)(days - (era * 146097));
    const unsigned yoe =
        (((((doe - (doe / 1460)) + (doe / 36524)) - (doe / 146096)) / 365));
    const unsigned doy = ((doe - (((365 * yoe) + (yoe / 4)) - (yoe / 100))));
    const unsigned mp = ((((5 * doy) + 2) / 153));
    *d = (int)((doy - (((153 * mp) + 2) / 5)) + 1);
    *mo = (int)((mp < 10) ? (mp + 3) : (mp - 9));
    *y = (int)((yoe + (era * 400)) + ((*mo) <= 2));
}

// ---- パス ----
const char *sh_cwd(void) {
    return cwd;
}
static char upc(char c) {
    return ((((c >= 'a') && (c <= 'z')) ? (char)(c - 32) : c));
}

bool sh_resolve(const char *path, char *out, unsigned max) {
    char tmp[SH_PATH * 2];
    const char *home = sh_getvar("home");
    if ((!home))
        home = "S:/";
    if (((path[0] == '~') && ((path[1] == 0) || (path[1] == '/'))))
        snprintf(tmp, sizeof tmp, "%s/%s", home, (path[1] ? (path + 2) : ""));
    else if ((path[0] && (path[1] == ':')))
        snprintf(tmp, sizeof tmp, "%c:/%s", upc(path[0]),
                 ((path[2] == '/') ? (path + 3) : (path + 2)));
    else if ((path[0] == '/'))
        snprintf(tmp, sizeof tmp, "%c:%s", cwd[0], path);
    else
        snprintf(tmp, sizeof tmp, "%s/%s", cwd, path);
    // 【2026-12-05、監査 M2-7】$home が空などでドライブで始まらないと、下の tmp + 2 が終わりを越えた
    if (((!tmp[0]) || (tmp[1] != ':')))
        return false;
    // 正規化: X:/a/b（. と .. を畳む）
    char drive = upc(tmp[0]);
    const char *p = ((tmp + 2));
    char segs[32][SH_PATH / 2];
    unsigned ns = 0;
    while ((*p)) {
        while (((*p) == '/'))
            p++;
        if ((!(*p)))
            break;
        const char *e = p;
        while (((*e) && ((*e) != '/')))
            e++;
        const size_t L = (size_t)(e - p);
        if (((L == 1) && (p[0] == '.'))) {
        } else if ((((L == 2) && (p[0] == '.')) && (p[1] == '.'))) {
            if (ns)
                ns--;
        } else {
            if (((ns >= 32u) || (L >= sizeof segs[0])))
                return false;
            memcpy(segs[ns], p, L);
            segs[ns][L] = 0;
            ns++;
        }
        p = e;
    }
    unsigned o = (unsigned)snprintf(out, max, "%c:", drive);
    if ((ns == 0)) {
        if (((o + 2u) > max))
            return false;
        out[(o++)] = '/';
        out[o] = 0;
        return true;
    }
    for (unsigned i = 0; (i < ns); (i++)) {
        const int n = snprintf((out + o), (max - o), "/%s", segs[i]);
        if (((n < 0) || ((o + (unsigned)n) >= max)))
            return false;
        o += (unsigned)n;
    }
    return true;
}

bool sh_stat(const char *abs, sgx_stat_t *st) {
    memset(st, 0, sizeof *st);
    if (((abs[0] && (abs[1] == ':')) &&
         ((abs[2] == 0) ||
          ((abs[2] == '/') && (abs[3] == 0))))) { // ドライブのルート
        sgx_drive_t d[26];
        const unsigned n = SA->drives(d, 26);
        for (unsigned i = 0; (i < n); (i++))
            if ((d[i].letter == upc(abs[0]))) {
                st->is_dir = true;
                st->attr = SGX_ATTR_DIR;
                return d[i].ready;
            }
        return false;
    }
    return ((SA->stat(abs, st) == 0));
}

bool sh_chdir(const char *abs) {
    sgx_stat_t st;
    if (((!sh_stat(abs, (&st))) || (!st.is_dir)))
        return false;
    snprintf(cwd, sizeof cwd, "%s", abs);
    sh_setvar1("cwd", cwd);
    sh_setenv("PWD", cwd);
    return true;
}

void sh_basename(const char *path, char *out, unsigned max) {
    size_t L = strlen(path);
    while (((L > 3) && (path[(L - 1)] == '/')))
        L--;
    size_t s = L;
    while ((((s > 0) && (path[(s - 1)] != '/')) && (path[(s - 1)] != ':')))
        s--;
    snprintf(out, max, "%.*s", (int)(L - s), (path + s));
}
void sh_dirname(const char *path, char *out, unsigned max) {
    const char *sl = strrchr(path, '/');
    if ((!sl)) {
        snprintf(out, max, ".");
        return;
    }
    if (((sl == path) || ((sl == (path + 2)) && (path[1] == ':')))) {
        snprintf(out, max, "%.*s", ((int)(sl - path) + 1), path);
        return;
    }
    snprintf(out, max, "%.*s", (int)(sl - path), path);
}

const char *sh_strerror(int e) {
    switch (e) {
    case SGX_ENOENT:
        return "No such file or directory";
    case SGX_EEXIST:
        return "File exists";
    case SGX_EACCES:
        return "Permission denied";
    case SGX_ENOTEMPTY:
        return "Directory not empty";
    case SGX_ENOTDIR:
        return "Not a directory";
    case SGX_EISDIR:
        return "Is a directory";
    case SGX_EROFS:
        return "Read-only file system";
    case SGX_ENOSPC:
        return "No space left on device";
    case SGX_ENOMEM:
        return "Out of memory";
    case SGX_ENODEV:
        return "No such device";
    default: {
        const char *s = SA->strerror(e);
        return ((s ? s : "I/O error"));
    }
    }
}

int sh_read_file(const char *abs, char **data, uint32_t *len) {
    sgx_stat_t st;
    *data = NULL;
    *len = 0;
    if (SA->stat(abs, (&st)))
        return SGX_ENOENT;
    if (st.is_dir)
        return SGX_EISDIR;
    char *b = sh_alloc((st.size + 1u));
    if ((!b))
        return SGX_ENOMEM;
    uint32_t got = 0;
    const int e = ((st.size ? SA->read_file(abs, b, st.size, (&got)) : 0));
    if (e) {
        sh_free(b);
        return e;
    }
    b[got] = 0;
    *data = b;
    *len = got;
    return 0;
}
int sh_write_file(const char *abs, const char *data, uint32_t len) {
    return SA->write_file(abs, data, len);
}

typedef struct {
    sh_name_fn fn;
    void *user;
} listc_t;
static void list_cb(const sgx_dirent_t *e, void *user) {
    const listc_t *c = user;
    char n[260];
    const unsigned L =
        (((e->name_len < (sizeof n - 1u)) ? e->name_len
                                          : ((unsigned)sizeof n - 1u)));
    memcpy(n, e->name, L);
    n[L] = 0;
    if (((!strcmp(n, ".")) || (!strcmp(n, ".."))))
        return;
    c->fn(n, e->is_dir, c->user);
}
bool sh_list_dir(const char *abs_dir, sh_name_fn fn, void *user) {
    listc_t c = {fn, user};
    return ((SA->list(abs_dir, list_cb, (&c)) == 0));
}

// ---- 変数 ----
typedef struct {
    char *name;
    int n;
    char **v;
} var_t;
typedef struct {
    char *name;
    char *val;
} kv_t;
static var_t *vars;
static unsigned nvars, cvars;
static kv_t *envs;
static unsigned nenvs, cenvs;
static kv_t *aliases;
static unsigned naliases, caliases;

static var_t *find_var(const char *name) {
    for (unsigned i = 0; (i < nvars); (i++))
        if ((!strcmp(vars[i].name, name)))
            return (&vars[i]);
    return NULL;
}
static void free_var_words(var_t *v) {
    for (int i = 0; (i < v->n); (i++))
        sh_free(v->v[i]);
    sh_free(v->v);
    v->v = NULL;
    v->n = 0;
}
void sh_setvar(const char *name, int n, char **v) {
    var_t *x = find_var(name);
    if ((!x)) {
        if ((nvars == cvars)) {
            cvars = ((cvars ? (cvars * 2u) : 32u));
            vars = sh_realloc(vars, (sizeof(var_t) * cvars));
        }
        x = (&vars[(nvars++)]);
        x->name = sh_strdup(name);
        x->n = 0;
        x->v = NULL;
    } else
        free_var_words(x);
    x->v = sh_xalloc((sizeof(char *) * (unsigned)((n > 0) ? n : 1)));
    for (int i = 0; (i < n); (i++))
        x->v[i] = sh_strdup(v[i]);
    x->n = n;
}
void sh_setvar1(const char *name, const char *v) {
    char *a[1] = {(char *)v};
    sh_setvar(name, 1, a);
}
bool sh_unsetvar(const char *name) {
    var_t *x = find_var(name);
    if ((!x))
        return false;
    free_var_words(x);
    sh_free(x->name);
    *x = vars[(--nvars)];
    return true;
}
static int var_cmp(const void *a, const void *b) {
    return strcmp(((const var_t *)a)->name, ((const var_t *)b)->name);
}
void sh_list_vars(io_t *io) {
    sh_sort(vars, nvars, sizeof(var_t), var_cmp);
    for (unsigned i = 0; (i < nvars); (i++)) {
        io_printf(io, "%s\t", vars[i].name);
        if ((vars[i].n != 1))
            io_puts(io, "(");
        for (int k = 0; (k < vars[i].n); (k++)) {
            if (k)
                io_puts(io, " ");
            io_puts(io, vars[i].v[k]);
        }
        if ((vars[i].n != 1))
            io_puts(io, ")");
        io_puts(io, "\n");
    }
}

static kv_t *kv_find(kv_t *t, unsigned n, const char *name) {
    for (unsigned i = 0; (i < n); (i++))
        if ((!strcmp(t[i].name, name)))
            return (&t[i]);
    return NULL;
}
static void kv_set(kv_t **t, unsigned *n, unsigned *c, const char *name,
                   const char *val) {
    kv_t *x = kv_find((*t), (*n), name);
    if (x) {
        sh_free(x->val);
        x->val = sh_strdup(val);
        return;
    }
    if (((*n) == (*c))) {
        *c = (((*c) ? ((*c) * 2u) : 16u));
        *t = sh_realloc((*t), (sizeof(kv_t) * (*c)));
    }
    (*t)[(*n)].name = sh_strdup(name);
    (*t)[(*n)].val = sh_strdup(val);
    (*n)++;
}
static bool kv_unset(kv_t *t, unsigned *n, const char *name) {
    kv_t *x = kv_find(t, (*n), name);
    if ((!x))
        return false;
    sh_free(x->name);
    sh_free(x->val);
    *x = t[(--(*n))];
    return true;
}
static int kv_cmp(const void *a, const void *b) {
    return strcmp(((const kv_t *)a)->name, ((const kv_t *)b)->name);
}

const char *sh_getenv(const char *name) {
    kv_t *x = kv_find(envs, nenvs, name);
    return ((x ? x->val : NULL));
}
void sh_setenv(const char *name, const char *v) {
    kv_set((&envs), (&nenvs), (&cenvs), name, v);
}
bool sh_unsetenv(const char *name) {
    return kv_unset(envs, (&nenvs), name);
}
void sh_list_env(io_t *io) {
    sh_sort(envs, nenvs, sizeof(kv_t), kv_cmp);
    for (unsigned i = 0; (i < nenvs); (i++))
        io_printf(io, "%s=%s\n", envs[i].name, envs[i].val);
}
bool sh_alias_set(const char *name, const char *text) {
    kv_set((&aliases), (&naliases), (&caliases), name, text);
    return true;
}
bool sh_alias_unset(const char *name) {
    return kv_unset(aliases, (&naliases), name);
}
const char *sh_alias_get(const char *name) {
    kv_t *x = kv_find(aliases, naliases, name);
    return ((x ? x->val : NULL));
}
void sh_list_alias(io_t *io) {
    sh_sort(aliases, naliases, sizeof(kv_t), kv_cmp);
    for (unsigned i = 0; (i < naliases); (i++))
        io_printf(io, "%s\t%s\n", aliases[i].name, aliases[i].val);
}

static char *joinbuf; // PSRAM のヒープ（静的な配列は SRAM に入る）
#define JOINBUF 4096u
const char *sh_getvar(const char *name) {
    const var_t *x = find_var(name);
    if (x) {
        unsigned o = 0;
        joinbuf[0] = 0;
        for (int i = 0; (i < x->n); (i++)) {
            const int k = snprintf((joinbuf + o), (JOINBUF - o), "%s%s",
                                   (i ? " " : ""), x->v[i]);
            if (((k < 0) || ((o + (unsigned)k) >= JOINBUF)))
                break;
            o += (unsigned)k;
        }
        return joinbuf;
    }
    return sh_getenv(name);
}

void sh_complete_commands(const char *prefix, sh_name_fn fn, void *user) {
    const size_t L = strlen(prefix);
    for (unsigned i = 0; (i < sh_ncmds); (i++))
        if ((!strncmp(sh_cmds[i].name, prefix, L)))
            fn(sh_cmds[i].name, false, user);
    for (unsigned i = 0; (i < naliases); (i++))
        if ((!strncmp(aliases[i].name, prefix, L)))
            fn(aliases[i].name, false, user);
    static const char *const kw[] = {
        "if",     "else",    "endif",    "while", "foreach", "end",
        "repeat", "break",   "continue", "time",  "@",       "switch",
        "case",   "default", "breaksw",  "endsw", "goto"};
    for (unsigned i = 0; (i < (sizeof kw / sizeof kw[0])); (i++))
        if ((!strncmp(kw[i], prefix, L)))
            fn(kw[i], false, user);
}

// ---- ワイルドカード ----
static char lowc(char c) {
    return ((((c >= 'A') && (c <= 'Z')) ? (char)(c + 32) : c));
}
bool sh_wild_match(const char *p, const char *s) {
    while ((*p)) {
        if (((*p) == '*')) {
            while (((*p) == '*'))
                p++;
            if ((!(*p)))
                return true;
            for (; (*s); (s++))
                if (sh_wild_match(p, s))
                    return true;
            return false;
        }
        if ((!(*s)))
            return false;
        if ((((*p) == '\\') &&
             p[1])) { // 引用された * ? [ \（seg_pattern が付ける）
            if ((lowc(p[1]) != lowc((*s))))
                return false;
            p += 2;
            s++;
            continue;
        }
        if (((*p) == '?')) {
            p++;
            s++;
            continue;
        }
        if (((*p) == '[')) {
            const char *q = ((p + 1));
            bool neg = false, ok = false;
            if ((((*q) == '!') || ((*q) == '^'))) {
                neg = true;
                q++;
            }
            while (((*q) && ((*q) != ']'))) {
                if ((((q[1] == '-') && q[2]) && (q[2] != ']'))) {
                    if (((lowc((*s)) >= lowc(q[0])) &&
                         (lowc((*s)) <= lowc(q[2]))))
                        ok = true;
                    q += 3;
                } else {
                    if ((lowc((*q)) == lowc((*s))))
                        ok = true;
                    q++;
                }
            }
            if (((*q) != ']'))
                return false;
            if ((ok == neg))
                return false;
            p = ((q + 1));
            s++;
            continue;
        }
        if ((lowc((*p)) != lowc((*s))))
            return false;
        p++;
        s++;
    }
    return (((*s) == 0));
}

// ---- 語の並び ----
typedef struct {
    char **v;
    int n, cap;
} words_t;
static void words_add(words_t *w, const char *s, size_t n) {
    if (((w->n + 1) >= w->cap)) {
        w->cap = ((w->cap ? (w->cap * 2) : 16));
        w->v = sh_realloc(w->v, (sizeof(char *) * (unsigned)w->cap));
    }
    w->v[(w->n++)] = sh_strndup(s, n);
    w->v[w->n] = NULL;
}
static void words_free(words_t *w) {
    for (int i = 0; (i < w->n); (i++))
        sh_free(w->v[i]);
    sh_free(w->v);
    memset(w, 0, sizeof *w);
}
static int str_ci_cmp(const void *a, const void *b) {
    const char *x = (*(const char *const *)a), *y = (*(const char *const *)b);
    while (((*x) && (lowc((*x)) == lowc((*y))))) {
        x++;
        y++;
    }
    return (((unsigned char)lowc((*x)) - (unsigned char)lowc((*y))));
}

// ---- 字句: 1 行を語と記号に分ける。語は引用符をそのまま残す（展開のときに外す） ----
enum {
    T_WORD,
    T_SEMI,
    T_PIPE,
    T_PIPE_ERR,
    T_AND,
    T_OR,
    T_BG,
    T_GT,
    T_GTGT,
    T_GTERR,
    T_GTGTERR,
    T_LT,
    T_ERR_GT,
    T_ERR_GTGT,
    T_LP,
    T_RP
};
typedef struct {
    int type;
    char *s;
} tok_t;
typedef struct {
    tok_t *t;
    int n, cap;
} toks_t;
static void toks_add(toks_t *k, int type, const char *s, size_t n) {
    if ((k->n == k->cap)) {
        k->cap = ((k->cap ? (k->cap * 2) : 16));
        k->t = sh_realloc(k->t, (sizeof(tok_t) * (unsigned)k->cap));
    }
    k->t[k->n].type = type;
    k->t[k->n].s = ((s ? sh_strndup(s, n) : NULL));
    k->n++;
}
static void toks_free(toks_t *k) {
    for (int i = 0; (i < k->n); (i++))
        sh_free(k->t[i].s);
    sh_free(k->t);
    memset(k, 0, sizeof *k);
}
static bool is_meta(char c) {
    return ((((((((c == ';') || (c == '|')) || (c == '&')) || (c == '<')) ||
               (c == '>')) ||
              (c == '(')) ||
             (c == ')')));
}

static void lex(const char *s, toks_t *k) {
    const char *p = s;
    for (;;) {
        while ((((((*p) == ' ') || ((*p) == '\t')) || ((*p) == '\r')) ||
                ((*p) == '\n')))
            p++;
        if ((!(*p)))
            break;
        if (((*p) == '#'))
            break; // 行の残りはコメント
        if ((((p[0] == '2') && (p[1] == '>')) &&
             (((p == s) || (p[-1] == ' ')) ||
              (p[-1] == '\t')))) { // 2> / 2>>（拡張）
            if ((p[2] == '>')) {
                toks_add(k, T_ERR_GTGT, NULL, 0);
                p += 3;
            } else {
                toks_add(k, T_ERR_GT, NULL, 0);
                p += 2;
            }
            continue;
        }
        if (is_meta((*p))) {
            if (((p[0] == '|') && (p[1] == '|'))) {
                toks_add(k, T_OR, NULL, 0);
                p += 2;
            } else if (((p[0] == '|') && (p[1] == '&'))) {
                toks_add(k, T_PIPE_ERR, NULL, 0);
                p += 2;
            } else if ((p[0] == '|')) {
                toks_add(k, T_PIPE, NULL, 0);
                p++;
            } else if (((p[0] == '&') && (p[1] == '&'))) {
                toks_add(k, T_AND, NULL, 0);
                p += 2;
            } else if ((p[0] == '&')) {
                toks_add(k, T_BG, NULL, 0);
                p++;
            } else if ((((p[0] == '>') && (p[1] == '>')) && (p[2] == '&'))) {
                toks_add(k, T_GTGTERR, NULL, 0);
                p += 3;
            } else if (((p[0] == '>') && (p[1] == '>'))) {
                toks_add(k, T_GTGT, NULL, 0);
                p += 2;
            } else if (((p[0] == '>') && (p[1] == '&'))) {
                toks_add(k, T_GTERR, NULL, 0);
                p += 2;
            } else if ((p[0] == '>')) {
                toks_add(k, T_GT, NULL, 0);
                p++;
            } else if ((p[0] == '<')) {
                toks_add(k, T_LT, NULL, 0);
                p++;
            } else if ((p[0] == '(')) {
                toks_add(k, T_LP, "(", 1);
                p++;
            } else if ((p[0] == ')')) {
                toks_add(k, T_RP, ")", 1);
                p++;
            } else if ((p[0] == ';')) {
                toks_add(k, T_SEMI, NULL, 0);
                p++;
            }
            continue;
        }
        const char *st = p;
        char q = 0;
        while ((*p)) {
            if (q) {
                if (((*p) == q))
                    q = 0;
                else if (((((*p) == '\\') && (q == '"')) && p[1]))
                    p++;
                p++;
                continue;
            }
            if ((((*p) == '\\') && p[1])) {
                p += 2;
                continue;
            }
            if (((((*p) == '\'') || ((*p) == '"')) || ((*p) == '`'))) {
                q = (*(p++));
                continue;
            }
            if (((((*p) == ' ') || ((*p) == '\t')) || is_meta((*p))))
                break;
            p++;
        }
        if (q)
            sh_err("Unmatched %c.", q);
        toks_add(k, T_WORD, st, (size_t)(p - st));
    }
}

// ---- 語の展開 ----
static int run_capture(const char *text, sbuf_t *out);

typedef struct {
    sbuf_t b;
    sbuf_t q;
} wbuild_t; // 字と、引用されたか（'1' / '0'）
static void wb_addc(wbuild_t *w, char c, bool quoted) {
    sb_addc((&w->b), c);
    sb_addc((&w->q), (quoted ? '1' : '0'));
}
static void wb_adds(wbuild_t *w, const char *s, bool quoted) {
    for (; (*s); (s++))
        wb_addc(w, (*s), quoted);
}

typedef struct {
    const char *pat;
    words_t names;
    bool *isdir;
    int cap;
} gx_t;
static void sh_glob_collect(const char *name, bool is_dir, void *user) {
    gx_t *g = user;
    if (((name[0] == '.') && (g->pat[0] != '.')))
        return;
    if ((!sh_wild_match(g->pat, name)))
        return;
    const int k = g->names.n;
    if ((k == g->cap)) {
        g->cap = ((g->cap ? (g->cap * 2) : 32));
        g->isdir = sh_realloc(g->isdir, (sizeof(bool) * (unsigned)g->cap));
    }
    words_add((&g->names), name, strlen(name));
    g->isdir[k] = is_dir;
}

static void path_join(sbuf_t *b, const char *dir, const char *name, size_t n) {
    sb_adds(b, dir);
    if (((b->n && (b->p[(b->n - 1u)] != '/')) && (b->p[(b->n - 1u)] != ':')))
        sb_addc(b, '/');
    sb_add(b, name, (uint32_t)n);
}

static bool seg_has_glob(const char *s, const char *q, size_t n) {
    for (size_t i = 0; (i < n); (i++))
        if (((q[i] == '0') &&
             (((s[i] == '*') || (s[i] == '?')) || (s[i] == '['))))
            return true;
    return false;
}

// 区切りの / はそのまま。引用された * ? [ \ は、当たるときに字として扱う（前に \ を置く）
static void seg_pattern(const char *s, const char *q, size_t n, sbuf_t *pat) {
    for (size_t i = 0; (i < n); (i++)) {
        const char c = s[i];
        if (((q[i] != '0') &&
             ((((c == '*') || (c == '?')) || (c == '[')) || (c == '\\'))))
            sb_addc(pat, '\\');
        sb_addc(pat, c);
    }
}

// パスの途中のフォルダにもワイルドカードを広げる（2026-11-02）。前は最後の部分だけだった。
// 表示は打ったとおり（S:/...・/...・相対）にし、一覧に出すフォルダは sh_resolve で絶対にする。
static void glob_expand(const char *s, const char *q, uint32_t n,
                        words_t *out) {
    uint32_t start = 0, end = n;
    sbuf_t root = {0};
    if (((n >= 2) && (s[1] == ':'))) { // S:/... と S:... の両方
        sb_addc((&root), s[0]);
        sb_addc((&root), ':');
        sb_addc((&root), '/');
        start = ((((n >= 3) && (s[2] == '/')) ? 3u : 2u));
    } else if ((n && (s[0] == '/'))) { // いまのドライブの根
        sb_addc((&root), '/');
        start = 1;
        while (((start < n) && (s[start] == '/')))
            start++;
    }
    while (((end > start) && (s[(end - 1u)] == '/')))
        end--;
    const bool trailing = ((end < n));
    words_t cur = {0};
    words_add((&cur), sb_str((&root)), root.n);
    sb_free((&root)); // 写したので返す（返し忘れていた。監査 M2-8）
    for (uint32_t i = start; (i < end);) {
        uint32_t j = i;
        while (((j < end) && (s[j] != '/')))
            j++;
        const uint32_t len = ((j - i));
        if ((!len)) {
            i = ((j + 1u));
            continue;
        }
        const bool last = ((j >= end));
        words_t next = {0};
        if ((!seg_has_glob((s + i), (q + i),
                           len))) { // ワイルドカードの無い段はそのままつなぐ
            for (int k = 0; (k < cur.n); (k++)) {
                sbuf_t t = {0};
                path_join((&t), cur.v[k], (s + i), len);
                words_add((&next), sb_str((&t)), t.n);
                sb_free((&t));
            }
        } else {
            sbuf_t pat = {0};
            seg_pattern((s + i), (q + i), len, (&pat));
            for (int k = 0; (k < cur.n); (k++)) {
                char abs[SH_PATH];
                if ((!sh_resolve((cur.v[k][0] ? cur.v[k] : "."), abs,
                                 sizeof abs)))
                    sh_err("%s: bad path", s);
                gx_t gx = {.pat = sb_str((&pat))};
                sh_list_dir(abs, sh_glob_collect, (&gx));
                for (int m = 0; (m < gx.names.n); (m++)) {
                    if (((!last) && (!gx.isdir[m])))
                        continue;
                    sbuf_t t = {0};
                    path_join((&t), cur.v[k], gx.names.v[m],
                              strlen(gx.names.v[m]));
                    words_add((&next), sb_str((&t)), t.n);
                    sb_free((&t));
                }
                words_free((&gx.names));
                sh_free(gx.isdir);
            }
            sb_free((&pat));
        }
        words_free((&cur));
        cur = next;
        if ((cur.n == 0))
            break;
        i = ((j + 1u));
    }
    if ((cur.n == 0)) {
        words_free((&cur));
        sh_err("%s: No match.", s);
    }
    if (trailing) { // 末尾の / は残す
        for (int k = 0; (k < cur.n); (k++)) {
            const size_t L = strlen(cur.v[k]);
            if (((!L) || (cur.v[k][(L - 1u)] != '/'))) {
                sbuf_t t = {0};
                sb_adds((&t), cur.v[k]);
                sb_addc((&t), '/');
                sh_free(cur.v[k]);
                cur.v[k] = sh_strdup(sb_str((&t)));
                sb_free((&t));
            }
        }
    }
    sh_sort(cur.v, (size_t)cur.n, sizeof(char *), str_ci_cmp);
    for (int k = 0; (k < cur.n); (k++))
        words_add(out, cur.v[k], strlen(cur.v[k]));
    words_free((&cur));
}

static void finish_word(wbuild_t *w, words_t *out, bool any_quote) {
    if (((w->b.n == 0) && (!any_quote)))
        return;
    const char *s = sb_str((&w->b)), *q = sb_str((&w->q));
    bool glob = false;
    for (uint32_t i = 0; (i < w->b.n); (i++))
        if (((q[i] == '0') &&
             (((s[i] == '*') || (s[i] == '?')) || (s[i] == '['))))
            glob = true;
    if ((!glob))
        words_add(out, s, w->b.n);
    else
        glob_expand(s, q, w->b.n, out);
    sb_free((&w->b));
    sb_free((&w->q));
}

static bool name_char(char c) {
    return ((((((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z'))) ||
              ((c >= '0') && (c <= '9'))) ||
             (c == '_')));
}

// $... を読む。p は '$' の次。値の語の並びを v に（引用の中なら 1 つにつなぐのは呼び手）
static const char *expand_var(const char *p, words_t *v) {
    char name[64];
    bool count = false, test = false;
    if (((*p) == '#')) {
        count = true;
        p++;
    } else if ((((*p) == '?') && (name_char(p[1]) || (p[1] == '{')))) {
        test = true;
        p++;
    }
    bool brace = false;
    if (((*p) == '{')) {
        brace = true;
        p++;
    }
    unsigned n = 0;
    if ((((((*p) == '$') || ((*p) == '?')) || ((*p) == '<')) ||
         ((((*p) >= '0') && ((*p) <= '9')) && (!name_char(p[1])))))
        name[(n++)] = (*(p++));
    else
        while ((name_char((*p)) && (n < (sizeof name - 1u))))
            name[(n++)] = (*(p++));
    name[n] = 0;
    if (brace) {
        if (((*p) != '}'))
            sh_err("Missing }.");
        p++;
    }
    if ((!n)) {
        words_add(v, "$", 1);
        return p;
    }
    char t[32];
    if ((!strcmp(name, "$"))) {
        words_add(v, "1", 1);
        return p;
    }
    if ((((((!strcmp(name, "?")) || (!strcmp(name, "status"))) && (!test)) &&
          (!count)) &&
         (!find_var(name)))) {
        snprintf(t, sizeof t, "%d", sh_status);
        words_add(v, t, strlen(t));
        return p;
    }
    if ((!strcmp(name, "<"))) { // $<: 1 行読む
        char b[1024];
        const int k = edit_line("", b, sizeof b, false);
        words_add(v, b, ((k > 0) ? (size_t)k : 0u));
        return p;
    }
    var_t *x = find_var(name);
    const char *env = ((x ? NULL : sh_getenv(name)));
    if (test) {
        words_add(v, ((x || env) ? "1" : "0"), 1);
        return p;
    }
    if (((!x) && (!env)))
        sh_err("%s: Undefined variable.", name);
    int nw = ((x ? x->n : 1));
    if (count) {
        snprintf(t, sizeof t, "%d", nw);
        words_add(v, t, strlen(t));
        return p;
    }
    int lo = 1, hi = nw;
    if (((*p) == '[')) { // $name[n] / [n-m] / [n-] / [-m]
        p++;
        char idx[32];
        unsigned k = 0;
        while ((((*p) && ((*p) != ']')) && (k < (sizeof idx - 1u))))
            idx[(k++)] = (*(p++));
        idx[k] = 0;
        if (((*p) != ']'))
            sh_err("Missing ].");
        p++;
        char *dash = strchr(idx, '-');
        if (dash) {
            *dash = 0;
            lo = ((idx[0] ? (int)strtol(idx, NULL, 10) : 1));
            hi = ((dash[1] ? (int)strtol((dash + 1), NULL, 10) : nw));
        } else if ((!strcmp(idx, "*"))) {
            lo = 1;
            hi = nw;
        } else
            lo = ((hi = (int)strtol(idx, NULL, 10)));
        if (((lo < 1) || (hi > nw))) {
            if ((((lo > nw) || (hi > nw)) || (lo < 1)))
                sh_err("%s: Subscript out of range.", name);
        }
    }
    if (x) {
        for (int i = lo; (i <= hi); (i++))
            words_add(v, x->v[(i - 1)], strlen(x->v[(i - 1)]));
    } else
        words_add(v, env, strlen(env));
    return p;
}

static void expand_word(const char *raw, words_t *out) {
    wbuild_t w = {0};
    bool any_quote = false;
    const char *p = raw;
    char q = 0;
    if (((p[0] == '~') && ((p[1] == 0) || (p[1] == '/')))) {
        const char *h = sh_getvar("home");
        wb_adds((&w), (h ? h : "S:/"), true);
        if ((((p[1] == '/') && w.b.n) && (w.b.p[(w.b.n - 1u)] == '/')))
            p++;
        p++;
    }
    while ((*p)) {
        const char c = (*p);
        if ((q == '\'')) {
            if ((c == '\''))
                q = 0;
            else
                wb_addc((&w), c, true);
            p++;
            continue;
        }
        if ((((c == '\\') && (q != '"')) && p[1])) {
            wb_addc((&w), p[1], true);
            p += 2;
            continue;
        }
        if ((((c == '\\') && (q == '"')) &&
             ((((p[1] == '"') || (p[1] == '\\')) || (p[1] == '$')) ||
              (p[1] == '`')))) {
            wb_addc((&w), p[1], true);
            p += 2;
            continue;
        }
        if (((c == '\'') && (!q))) {
            q = '\'';
            any_quote = true;
            p++;
            continue;
        }
        if ((c == '"')) {
            q = ((q ? 0 : '"'));
            any_quote = true;
            p++;
            continue;
        }
        if ((((c == '$') && p[1]) && (p[1] != ' '))) {
            words_t v = {0};
            p = expand_var((p + 1), (&v));
            for (int i = 0; (i < v.n); (i++)) {
                if (i) {
                    if (q)
                        wb_addc((&w), ' ', true);
                    else {
                        finish_word((&w), out, any_quote);
                        memset((&w), 0, sizeof w);
                        any_quote = false;
                    }
                }
                wb_adds(
                    (&w), v.v[i],
                    true); // 変数の値の中のワイルドカードは広げない（csh は広げるが、名前に * のあるファイルを避ける）
            }
            words_free((&v));
            continue;
        }
        if ((c == '`')) {
            const char *e = strchr((p + 1), '`');
            if ((!e))
                sh_err("Unmatched `.");
            char *cmd = sh_strndup((p + 1), (size_t)((e - p) - 1));
            sbuf_t o = {0};
            run_capture(cmd, (&o));
            sh_free(cmd);
            // 終わりの改行は落とす。引用の外なら空白・改行で語に分ける
            while ((o.n &&
                    ((o.p[(o.n - 1u)] == '\n') || (o.p[(o.n - 1u)] == '\r'))))
                o.p[(--o.n)] = 0;
            const char *s = sb_str((&o));
            if (q) {
                for (; (*s); (s++))
                    wb_addc((&w),
                            ((((*s) == '\n') || ((*s) == '\r')) ? ' ' : (*s)),
                            true);
            } else {
                bool in_word = ((w.b.n > 0));
                for (; (*s); (s++)) {
                    if ((((((*s) == ' ') || ((*s) == '\t')) ||
                          ((*s) == '\n')) ||
                         ((*s) == '\r'))) {
                        if (in_word) {
                            finish_word((&w), out, any_quote);
                            memset((&w), 0, sizeof w);
                            any_quote = false;
                            in_word = false;
                        }
                    } else {
                        wb_addc((&w), (*s), true);
                        in_word = true;
                    }
                }
            }
            sb_free((&o));
            p = ((e + 1));
            continue;
        }
        wb_addc((&w), c, (q != 0));
        p++;
    }
    finish_word((&w), out, any_quote);
}

// switch の値と case の見本用: 引用符を外し、$var を広げる。ファイル名のワイルドカードは広げない
// （case の * は見本のまま残す）。2026-11-02。
static char *expand_word_noglob(const char *raw) {
    sbuf_t b = {0};
    char q = 0;
    for (const char *p = raw; (*p);) {
        const char c = (*p);
        if ((q == '\'')) {
            if ((c == '\''))
                q = 0;
            else
                sb_addc((&b), c);
            p++;
            continue;
        }
        if ((((c == '\\') && (q != '"')) && p[1])) {
            sb_addc((&b), p[1]);
            p += 2;
            continue;
        }
        if (((((c == '\\') && (q == '"')) && p[1]) && strchr("\"\\$`", p[1]))) {
            sb_addc((&b), p[1]);
            p += 2;
            continue;
        }
        if (((c == '\'') && (!q))) {
            q = '\'';
            p++;
            continue;
        }
        if ((c == '"')) {
            q = ((q ? 0 : '"'));
            p++;
            continue;
        }
        if ((((c == '$') && p[1]) && (p[1] != ' '))) {
            words_t v = {0};
            p = expand_var((p + 1), (&v));
            for (int i = 0; (i < v.n); (i++)) {
                if (i)
                    sb_addc((&b), ' ');
                sb_adds((&b), v.v[i]);
            }
            words_free((&v));
            continue;
        }
        sb_addc((&b), c);
        p++;
    }
    char *r = sh_strdup(sb_str((&b)));
    sb_free((&b));
    return r;
}

// ---- 実行 ----
typedef struct {
    words_t raw; // 展開の前の語
    char *in_file, *out_file, *err_file;
    bool out_append, err_append, out_err; // >& / >>& は stderr も
    bool pipe_err;                        // |& で次へ（stderr も）
} cmd_t;

static void cmd_free(cmd_t *c) {
    words_free((&c->raw));
    sh_free(c->in_file);
    sh_free(c->out_file);
    sh_free(c->err_file);
    memset(c, 0, sizeof *c);
}

// 語の末尾が言語の拡張子か（大文字小文字を区別しない。2026-11-02、段 4）
static bool lang_file_name(const char *s, bool *sgx) {
    const char *dot = strrchr(s, '.');
    *sgx = false;
    if ((!dot))
        return false;
    char e[6];
    unsigned n = 0;
    for (const char *p = (dot + 1); ((*p) && (n < (sizeof e - 1u))); (p++))
        e[(n++)] =
            (char)((((*p) >= 'A') && ((*p) <= 'Z')) ? (((*p) - 'A') + 'a')
                                                    : (*p));
    e[n] = 0;
    if ((!strcmp(e, "sgx"))) {
        *sgx = true;
        return true;
    }
    return (
        (((((!strcmp(e, "rb")) || (!strcmp(e, "mrb"))) || (!strcmp(e, "py"))) ||
          (!strcmp(e, "bas"))) ||
         (!strcmp(e, "sgb"))));
}

// ---- PATH（2026-11-02）: $path（配列）か環境変数 PATH（; か : 区切り）からコマンドを探す ----
static bool ext_eq_ci(const char *s, const char *e) {
    while (((*s) && (*e))) {
        char a = (*(s++)), b = (*(e++));
        if (((a >= 'A') && (a <= 'Z')))
            a = (char)((a - 'A') + 'a');
        if (((b >= 'A') && (b <= 'Z')))
            b = (char)((b - 'A') + 'a');
        if ((a != b))
            return false;
    }
    return (((!(*s)) && (!(*e))));
}
static bool shell_script_name(const char *s) {
    const char *dot = strrchr(s, '.'), *slash = strrchr(s, '/');
    if (((!dot) || (slash && (dot < slash))))
        return true; // 拡張子なし = シェルスクリプト
    return ((ext_eq_ci(dot, ".sh") || ext_eq_ci(dot, ".sgsh")));
}
static bool find_in_dir(const char *dir, const char *name, char *abs,
                        unsigned max) {
    static const char *const exts[] = {"",     ".sh", ".sgsh", ".sgx", ".rb",
                                       ".mrb", ".py", ".bas",  ".sgb"};
    const size_t dl = strlen(dir);
    for (unsigned i = 0; (i < (sizeof exts / sizeof exts[0])); (i++)) {
        char path[SH_PATH * 2], full[SH_PATH * 2];
        snprintf(path, sizeof path, "%s%s%s", dir,
                 (((dl && (dir[(dl - 1u)] != '/')) && (dir[(dl - 1u)] != ':'))
                      ? "/"
                      : ""),
                 name);
        snprintf(full, sizeof full, "%s%s", path, exts[i]);
        char r[SH_PATH];
        if ((!sh_resolve(full, r, sizeof r)))
            continue;
        sgx_stat_t st;
        if ((sh_stat(r, (&st)) && (!st.is_dir))) {
            snprintf(abs, max, "%s", r);
            return true;
        }
    }
    return false;
}
static bool path_from_env(const char *name, char *abs, unsigned max) {
    const char *e = sh_getenv("PATH");
    if (((!e) || (!(*e))))
        return false;
    char buf[SH_PATH * 4];
    snprintf(buf, sizeof buf, "%s", e);
    char *p = buf;
    while ((*p)) {
        char *s = p;
        while (((*p) && ((*p) != ';'))) {
            if ((((*p) == ':') &&
                 (!((p == (s + 1)) && ((((*s) >= 'A') && ((*s) <= 'Z')) ||
                                       (((*s) >= 'a') && ((*s) <= 'z')))))))
                break;
            p++;
        }
        const char c = (*p);
        *p = 0;
        if (((*s) && find_in_dir(s, name, abs, max)))
            return true;
        if ((!c))
            break;
        p++;
    }
    return false;
}
bool sh_find_path(const char *name, char *abs, unsigned max) {
    if (((((!name) || (!(*name))) || strchr(name, '/')) || strchr(name, '\\')))
        return false;
    if ((name[0] && (name[1] == ':')))
        return false;
    const var_t *pv = find_var("path");
    if ((pv && pv->n)) {
        for (int i = 0; (i < pv->n); (i++))
            if (find_in_dir(pv->v[i], name, abs, max))
                return true;
        return false;
    }
    if (path_from_env(name, abs, max))
        return true;
    return ((find_in_dir("S:/bin", name, abs, max) ||
             find_in_dir("S:/sbin", name, abs, max)));
}

static int run_argv(int argc, char **argv, io_t *io) {
    if ((argc == 0))
        return 0;
    const sh_cmd_t *c = sh_find_cmd(argv[0]);
    if (c)
        return c->fn(argc, argv, io);
    char abs[SH_PATH];
    bool found = false;
    if (((strchr(argv[0], '/') || strchr(argv[0], '\\')) ||
         (argv[0][0] && (argv[0][1] == ':')))) {
        sgx_stat_t st;
        found =
            (((sh_resolve(argv[0], abs, sizeof abs) && sh_stat(abs, (&st))) &&
              (!st.is_dir)));
    } else
        found = sh_find_path(argv[0], abs, sizeof abs);
    if (found) {
        if (shell_script_name(abs))
            return sh_source(abs, io);
        bool sgx = false;
        if (lang_file_name(abs, (&sgx))) {
            (void)sgx;
            return sh_child_run(abs, argc, argv, io);
        }
        io_eprintf(io, "%s: cannot execute\n", argv[0]);
        return 1;
    }
    bool sgx = false;
    if (lang_file_name(argv[0], (&sgx))) {
        sgx_stat_t st;
        if (((sh_resolve(argv[0], abs, sizeof abs) && sh_stat(abs, (&st))) &&
             (!st.is_dir))) {
            (void)sgx;
            return sh_child_run(abs, argc, argv, io);
        }
    }
    io_eprintf(io, "%s: Command not found.\n", argv[0]);
    return 1;
}

static void expand_redirect(const char *raw, char **dst) {
    words_t w = {0};
    expand_word(raw, (&w));
    if ((w.n != 1)) {
        words_free((&w));
        sh_err("Ambiguous redirect.");
    }
    char abs[SH_PATH];
    if ((!sh_resolve(w.v[0], abs, sizeof abs))) {
        words_free((&w));
        sh_err("bad path");
    }
    words_free((&w));
    *dst = sh_strdup(abs);
}

static void write_redirect(const char *abs, sbuf_t *b, bool append, io_t *io) {
    if (append) {
        char *old;
        uint32_t L;
        if ((!sh_read_file(abs, (&old), (&L)))) {
            sbuf_t t = {0};
            sb_add((&t), old, L);
            sb_add((&t), sb_str(b), b->n);
            sh_free(old);
            const int e = sh_write_file(abs, sb_str((&t)), t.n);
            sb_free((&t));
            if (e)
                io_eprintf(io, "%s: %s.\n", abs, sh_strerror(e));
            return;
        }
    }
    const int e = sh_write_file(abs, sb_str(b), b->n);
    if (e)
        io_eprintf(io, "%s: %s.\n", abs, sh_strerror(e));
}

static int depth;
static int run_tokens(toks_t *k, int a, int b, io_t *io);

// 別名: コマンドの頭の語が別名なら、その語の並びを別名の字句に置き換えた行を作り直して走らせる
static bool alias_expand(cmd_t *c, char **out_text) {
    if ((c->raw.n == 0))
        return false;
    const char *name = c->raw.v[0];
    if (((strchr(name, '\'') || strchr(name, '"')) || strchr(name, '\\')))
        return false;
    const char *a = sh_alias_get(name);
    if ((!a))
        return false;
    sbuf_t t = {0};
    bool used = false;
    for (const char *p = a; (*p); (p++)) {
        if (((p[0] == '\\') && (p[1] == '!')))
            p++;
        if (((p[0] == '!') &&
             ((((p[1] == '*') || (p[1] == '^')) || (p[1] == '$')) ||
              (p[1] == ':')))) {
            used = true;
            if ((p[1] == '*')) {
                for (int i = 1; (i < c->raw.n); (i++)) {
                    if ((i > 1))
                        sb_addc((&t), ' ');
                    sb_adds((&t), c->raw.v[i]);
                }
                p++;
            } else if ((p[1] == '^')) {
                if ((c->raw.n > 1))
                    sb_adds((&t), c->raw.v[1]);
                p++;
            } else if ((p[1] == '$')) {
                if ((c->raw.n > 1))
                    sb_adds((&t), c->raw.v[(c->raw.n - 1)]);
                p++;
            } else {
                // 【2026-12-05、監査 M2-2】!:N の N は 0 以上で数字があるときだけ（負の数で前を読み、
                // 末尾の「!:」で終わりの 0 を飛び越えていた）
                if (((p[2] >= '0') && (p[2] <= '9'))) {
                    const long n = strtol((p + 2), NULL, 10);
                    if (((n >= 0) && (n < (long)c->raw.n)))
                        sb_adds((&t), c->raw.v[n]);
                    p += 2;
                    while (((p[1] >= '0') && (p[1] <= '9')))
                        p++;
                } else {
                    sb_addc((&t), '!');
                    sb_addc((&t), ':');
                    p++;
                }
            }
            continue;
        }
        sb_addc((&t), (*p));
    }
    if ((!used))
        for (int i = 1; (i < c->raw.n); (i++)) {
            sb_addc((&t), ' ');
            sb_adds((&t), c->raw.v[i]);
        }
    *out_text = sh_strdup(sb_str((&t)));
    sb_free((&t));
    return true;
}

static void parse_cmd(toks_t *k, int *i, int b, cmd_t *c) {
    while (((*i) < b)) {
        const tok_t *t = (&k->t[(*i)]);
        if ((((t->type == T_WORD) || (t->type == T_LP)) || (t->type == T_RP))) {
            words_add((&c->raw), t->s, strlen(t->s));
            (*i)++;
            continue;
        }
        if ((((((((t->type == T_GT) || (t->type == T_GTGT)) ||
                 (t->type == T_GTERR)) ||
                (t->type == T_GTGTERR)) ||
               (t->type == T_LT)) ||
              (t->type == T_ERR_GT)) ||
             (t->type == T_ERR_GTGT))) {
            if (((((*i) + 1) >= b) || (k->t[((*i) + 1)].type != T_WORD)))
                sh_err("Missing name for redirect.");
            const char *w = k->t[((*i) + 1)].s;
            switch (t->type) {
            case T_LT:
                sh_free(c->in_file);
                expand_redirect(w, (&c->in_file));
                break;
            case T_ERR_GT:
            case T_ERR_GTGT:
                sh_free(c->err_file);
                expand_redirect(w, (&c->err_file));
                c->err_append = ((t->type == T_ERR_GTGT));
                break;
            default:
                sh_free(c->out_file);
                expand_redirect(w, (&c->out_file));
                c->out_append =
                    (((t->type == T_GTGT) || (t->type == T_GTGTERR)));
                c->out_err = (((t->type == T_GTERR) || (t->type == T_GTGTERR)));
                break;
            }
            *i += 2;
            continue;
        }
        break;
    }
}

// パイプでつないだコマンドを、前から順に走らせる（前の出力を貯めて次の入力に）
// 言語のファイルだけのパイプなら、全体を貯めずに前の段から流す（2026-11-03）。
// 途中に組み込みコマンド・リダイレクト・別名があれば false を返し、いままでの溜める道へ。
// ストリーミングの段に使う言語の印（同じ言語は 1 つまで。いまの R / PY は 1 つずつしか持てない）
static unsigned stream_lang_bit(const char *path) {
    const char *dot = strrchr(path, '.');
    if ((!dot))
        return 0;
    char e[6];
    unsigned n = 0;
    for (const char *p = (dot + 1); ((*p) && (n < (sizeof e - 1u))); (p++))
        e[(n++)] =
            (char)((((*p) >= 'A') && ((*p) <= 'Z')) ? (((*p) - 'A') + 'a')
                                                    : (*p));
    e[n] = 0;
    if ((!strcmp(e, "py")))
        return 1u;
    if (((!strcmp(e, "rb")) || (!strcmp(e, "mrb"))))
        return 2u;
    if (((!strcmp(e, "bas")) || (!strcmp(e, "sgb"))))
        return 4u;
    if ((!strcmp(e, "sgx")))
        return 8u;
    return 0;
}
// 名前の終わりが ext か（大文字小文字を区別しない。FAT の名前が大文字のことがあるため）
static bool ext_is_ci(const char *path, const char *ext) {
    const size_t n = strlen(path), m = strlen(ext);
    if ((n < m))
        return false;
    for (size_t i = 0; (i < m); (i++)) {
        char a = path[((n - m) + i)], b = ext[i];
        if (((a >= 'A') && (a <= 'Z')))
            a = (char)((a - 'A') + 'a');
        if (((b >= 'A') && (b <= 'Z')))
            b = (char)((b - 'A') + 'a');
        if ((a != b))
            return false;
    }
    return true;
}

static bool stream_pipeline(cmd_t *cmds, int nc, io_t *io, int *status) {
    if (((nc < 2) || (nc > 5)))
        return false;
    sh_pipe_cmd_t pc[5];
    words_t keep[5];
    memset(pc, 0, sizeof pc);
    memset(keep, 0, sizeof keep);
    int n = 0;
    for (; (n < nc); (n++)) {
        const cmd_t *cm = (&cmds[n]);
        if ((((cm->in_file || cm->out_file) || cm->err_file) || cm->pipe_err))
            goto no;
        if ((cm->raw.n && sh_alias_get(cm->raw.v[0])))
            goto no;
        words_t w = {0};
        for (int j = 0; (j < cm->raw.n); (j++))
            expand_word(cm->raw.v[j], (&w));
        if ((w.n < 1)) {
            words_free((&w));
            goto no;
        }
        int start = 0;
        if ((!strcmp(w.v[0], "run")))
            start = 1;
        else {
            bool sgx;
            if ((!lang_file_name(w.v[0], (&sgx)))) {
                words_free((&w));
                goto no;
            }
        }
        if ((w.n <= start)) {
            words_free((&w));
            goto no;
        }
        char abs[SH_PATH];
        sgx_stat_t st;
        if (((((!sh_resolve(w.v[start], abs, sizeof abs)) ||
               (!sh_stat(abs, (&st)))) ||
              st.is_dir) ||
             (st.size > (1024u * 1024u)))) {
            words_free((&w));
            goto no;
        }
        const unsigned bit = stream_lang_bit(abs);
        if ((!bit)) {
            words_free((&w));
            goto no;
        }
        // ソースは段を始める前に読む。段を同時に走らせると S: の読み出しが重なるため（2026-11-03）
        char *txt = NULL;
        uint32_t tlen = 0;
        const bool preload =
            (((bit == 1u) ||
              ((bit == 2u) && (!ext_is_ci(abs, ".mrb"))))); // 大文字の .MRB も（監査・低）
        if ((!preload)) {
            words_free((&w));
            goto no;
        } // BASIC / SGX / .mrb は溜める道へ
        if (sh_read_file(abs, (&txt), (&tlen))) {
            words_free((&w));
            goto no;
        }
        keep[n] = w;
        pc[n].path = sh_strdup(abs);
        pc[n].argc = ((w.n - start));
        pc[n].argv = (&w.v[start]);
        pc[n].text = txt;
        pc[n].text_len = tlen;
        if ((!pc[n].path)) {
            sh_free(txt);
            pc[n].text = NULL;
            goto no;
        } // 二重解放を避ける
    }
    bool finished = false;
    *status = sh_child_pipeline_run(pc, nc, io, (&finished));
    // 段が残っている（時間切れ）ときは、その段がまだ読んでいるソース・引数を解放しない。
    // シェルの PSRAM の塊は、シェルが終わるときにファームがまとめて返す。
    if (finished) {
        for (int i = 0; (i < nc); (i++)) {
            sh_free((char *)pc[i].path);
            sh_free((char *)pc[i].text);
            words_free((&keep[i]));
        }
    }
    return true;
no:
    for (int i = 0; ((i <= n) && (i < nc)); (i++)) {
        sh_free((char *)pc[i].path);
        sh_free((char *)pc[i].text);
        words_free((&keep[i]));
    }
    return false;
}

static int run_pipeline(toks_t *k, int a, int b, io_t *io) {
    cmd_t cmds[16];
    int nc = 0;
    int i = a;
    memset(cmds, 0, sizeof cmds);
    while ((i < b)) {
        if ((nc == 16))
            sh_err("Too many commands in a pipeline.");
        parse_cmd(k, (&i), b, (&cmds[nc]));
        nc++;
        if (((i < b) &&
             ((k->t[i].type == T_PIPE) || (k->t[i].type == T_PIPE_ERR)))) {
            cmds[(nc - 1)].pipe_err = ((k->t[i].type == T_PIPE_ERR));
            i++;
            if ((i >= b))
                sh_err("Invalid null command.");
            continue;
        }
        if ((i < b))
            sh_err("Syntax error.");
    }
    // 別名（1 つだけのコマンドなら行ごと作り直す）
    if (((nc == 1) && (depth < 16))) {
        char *text = NULL;
        if (alias_expand((&cmds[0]), (&text))) {
            if (((cmds[0].in_file || cmds[0].out_file) ||
                 cmds[0].err_file)) { // 置き換えた行にリダイレクトを戻す
                sbuf_t t = {0};
                sb_adds((&t), text);
                if (cmds[0].in_file) {
                    sb_adds((&t), " < '");
                    sb_adds((&t), cmds[0].in_file);
                    sb_adds((&t), "'");
                }
                if (cmds[0].out_file) {
                    sb_adds((&t), (cmds[0].out_append ? " >>" : " >"));
                    if (cmds[0].out_err)
                        sb_adds((&t), "&");
                    sb_adds((&t), " '");
                    sb_adds((&t), cmds[0].out_file);
                    sb_adds((&t), "'");
                }
                if (cmds[0].err_file) {
                    sb_adds((&t), (cmds[0].err_append ? " 2>> '" : " 2> '"));
                    sb_adds((&t), cmds[0].err_file);
                    sb_adds((&t), "'");
                }
                sh_free(text);
                text = sh_strdup(sb_str((&t)));
                sb_free((&t));
            }
            cmd_free((&cmds[0]));
            depth++;
            const int r = sh_run_text(text, io);
            depth--;
            sh_free(text);
            return r;
        }
    }
    int streamed = 0;
    if (stream_pipeline(cmds, nc, io, (&streamed))) {
        for (int c = 0; (c < nc); (c++))
            cmd_free((&cmds[c]));
        return streamed;
    }
    sbuf_t pipebuf = {0};
    bool have_pipe = false;
    int st = 0;
    for (int c = 0; (c < nc); (c++)) {
        cmd_t *cm = (&cmds[c]);
        if ((((c > 0) && cm->raw.n) &&
             sh_alias_get(
                 cm->raw.v
                     [0]))) { // パイプの中の別名: 語を置き換える（; や | を含む別名は使えない）
            char *text = NULL;
            if (alias_expand(cm, (&text))) {
                toks_t kk = {0};
                lex(text, (&kk));
                words_free((&cm->raw));
                for (int j = 0; (j < kk.n); (j++))
                    if (kk.t[j].s)
                        words_add((&cm->raw), kk.t[j].s, strlen(kk.t[j].s));
                toks_free((&kk));
                sh_free(text);
            }
        }
        words_t argv = {0};
        for (int j = 0; (j < cm->raw.n); (j++))
            expand_word(cm->raw.v[j], (&argv));
        // 入力
        io_t sub = {0};
        sub.out_cb = io->out_cb;
        sub.out_user = io->out_user;
        char *infile_data = NULL;
        if (cm->in_file) {
            uint32_t L;
            const int e = sh_read_file(cm->in_file, (&infile_data), (&L));
            if (e) {
                io_eprintf(io, "%s: %s.\n", cm->in_file, sh_strerror(e));
                words_free((&argv));
                st = 1;
                break;
            }
            sub.in = infile_data;
            sub.in_n = L;
        } else if (have_pipe) {
            sub.in = sb_str((&pipebuf));
            sub.in_n = pipebuf.n;
        } else {
            sub.in = ((io->in ? (io->in + io->in_pos) : NULL));
            sub.in_n = ((io->in ? (io->in_n - io->in_pos) : 0));
        }
        // 出力
        sbuf_t outb = {0}, errb = {0};
        const bool last = ((c == (nc - 1)));
        const bool to_pipe = (!last);
        sub.out = (((to_pipe || cm->out_file) ? (&outb) : io->out));
        sub.err = ((cm->err_file ? (&errb)
                                 : (((to_pipe && cm->pipe_err) ||
                                     (cm->out_file && cm->out_err))
                                        ? (&outb)
                                        : io->err)));
        st = run_argv(argv.n, argv.v, (&sub));
        words_free((&argv));
        sh_free(infile_data);
        if (cm->err_file) {
            write_redirect(cm->err_file, (&errb), cm->err_append, io);
            sb_free((&errb));
        }
        if (cm->out_file) {
            write_redirect(cm->out_file, (&outb), cm->out_append, io);
            sb_free((&outb));
            if (to_pipe) {
                sb_free((&pipebuf));
                have_pipe = true;
            }
        } else if (to_pipe) {
            sb_free((&pipebuf));
            pipebuf = outb;
            have_pipe = true;
        }
        if ((intr_flag || exit_req))
            break;
    }
    sb_free((&pipebuf));
    for (int c = 0; (c < nc); (c++))
        cmd_free((&cmds[c]));
    return st;
}

// start / detach / & 共通の起動入口（2026-11-24）
static bool is_bg_capable_builtin(const char *name) {
    return ((((((((((((!strcmp(name, "sleep")) || (!strcmp(name, "run"))) ||
                     (!strcmp(name, "mruby"))) ||
                    (!strcmp(name, "ruby"))) ||
                   (!strcmp(name, "micropython"))) ||
                  (!strcmp(name, "python"))) ||
                 (!strcmp(name, "python3"))) ||
                (!strcmp(name, "sgbasic"))) ||
               (!strcmp(name, "basic"))) ||
              (!strcmp(name, "sgcalc"))) ||
             (!strcmp(name, "tracker"))));
}

static int launch_argv_body(sh_launch_mode_t mode, int argc, char **argv,
                            io_t *io);
int sh_launch_argv(sh_launch_mode_t mode, int argc, char **argv, io_t *io) {
    if ((argc <= 0))
        return 0;
    // 別名（ruby -> mruby, python -> micropython, basic -> sgbasic など）を展開
    // 【2026-12-04、監査 H2-1】argv[0] は呼び手のヒープの語なので、文字列の定数で
    // 置いたまま返すと、呼び手の words_free が定数（フラッシュ）を sh_free して
    // 止まり、元の語も漏れていた。走らせる間だけ差し替え、戻る前に必ず戻す。
    char *const orig0 = argv[0];
    char *mapped = NULL;
    if ((!strcmp(orig0, "ruby")))
        mapped = "mruby";
    else if (((!strcmp(orig0, "python")) || (!strcmp(orig0, "python3"))))
        mapped = "micropython";
    else if ((!strcmp(orig0, "basic")))
        mapped = "sgbasic";
    if (mapped)
        argv[0] = mapped;
    const int rc = launch_argv_body(mode, argc, argv, io);
    argv[0] = orig0;
    return rc;
}

static int launch_argv_body(sh_launch_mode_t mode, int argc, char **argv,
                            io_t *io) {
    if ((mode == SH_LAUNCH_FG)) {
        sh_next_launch_mode = SH_LAUNCH_FG;
        return run_argv(argc, argv, io);
    }
    // バックグラウンド・サスペンド起動: 組み込み言語・sleep・プログラムファイルに対応
    if (is_bg_capable_builtin(argv[0])) {
        const sh_cmd_t *c = sh_find_cmd(argv[0]);
        if (c) {
            sh_next_launch_mode = mode;
            const int rc = c->fn(argc, argv, io);
            sh_next_launch_mode = SH_LAUNCH_FG;
            return rc;
        }
    }
    char abs[SH_PATH];
    sgx_stat_t s;
    bool sgx = false, ok = false;
    if (lang_file_name(argv[0], (&sgx))) {
        ok = (((sh_resolve(argv[0], abs, sizeof abs) && sh_stat(abs, (&s))) &&
               (!s.is_dir)));
    } else if ((sh_find_path(argv[0], abs, sizeof abs) &&
                lang_file_name(abs, (&sgx)))) {
        ok = true;
    }
    if (ok)
        return sh_job_start_file(abs, argc, argv, mode, io);
    io_eprintf(
        io,
        "%s: only a program file, language command, or sleep can run in background/suspended mode\n",
        argv[0]);
    return 1;
}

// & : プログラムファイル・言語コマンド・sleep をバックグラウンドで走らせる
static int run_background(toks_t *k, int a, int b, io_t *io) {
    bool simple = true;
    for (int j = a; (j < b); (j++))
        if ((((k->t[j].type != T_WORD) && (k->t[j].type != T_LP)) &&
             (k->t[j].type != T_RP))) {
            simple = false;
            break;
        }
    if (simple) {
        cmd_t c = {0};
        int i = a;
        parse_cmd(k, (&i), b, (&c));
        if (((((i == b) && (!c.in_file)) && (!c.out_file)) && (!c.err_file))) {
            words_t argv = {0};
            for (int j = 0; (j < c.raw.n); (j++))
                expand_word(c.raw.v[j], (&argv));
            int st = -1;
            if ((argv.n > 0)) {
                char abs[SH_PATH];
                sgx_stat_t s;
                bool sgx = false;
                const bool can_bg =
                    (((is_bg_capable_builtin(argv.v[0]) ||
                       (((lang_file_name(argv.v[0], (&sgx)) &&
                          sh_resolve(argv.v[0], abs, sizeof abs)) &&
                         sh_stat(abs, (&s))) &&
                        (!s.is_dir))) ||
                      (sh_find_path(argv.v[0], abs, sizeof abs) &&
                       lang_file_name(abs, (&sgx)))));
                if (can_bg)
                    st = sh_launch_argv(SH_LAUNCH_BG, argv.n, argv.v, io);
            }
            words_free((&argv));
            if ((st >= 0)) {
                cmd_free((&c));
                return st;
            }
        }
        cmd_free((&c));
    }
    io_eprintf(
        io,
        "sgsh: only a program file, language command, or sleep runs in the background; ran in the foreground\n");
    return run_pipeline(k, a, b, io);
}

static int run_tokens(toks_t *k, int a, int b, io_t *io) {
    int st = 0, i = a, op = T_SEMI;
    while ((i < b)) {
        int e = i;
        while ((((((e < b) && (k->t[e].type != T_SEMI)) &&
                  (k->t[e].type != T_AND)) &&
                 (k->t[e].type != T_OR)) &&
                (k->t[e].type != T_BG)))
            e++;
        const bool run = (((((op == T_SEMI) || (op == T_BG)) ||
                            ((op == T_AND) && (st == 0))) ||
                           ((op == T_OR) && (st != 0))));
        const bool bg = (((e < b) && (k->t[e].type == T_BG)));
        if ((run && (e > i))) {
            st = ((bg ? run_background(k, i, e, io)
                      : run_pipeline(k, i, e, io)));
            sh_status = st;
        }
        if ((((((intr_flag || exit_req) || brk) || cont) || goto_req) ||
             breaksw_req))
            break;
        if ((e < b))
            op = k->t[e].type;
        i = ((e + 1));
    }
    return st;
}

static int run_line_tokens(const char *text, io_t *io) {
    toks_t k = {0};
    lex(text, (&k));
    const int st = run_tokens((&k), 0, k.n, io);
    toks_free((&k));
    return st;
}

// コマンドの置き換え（`...`）: 出力を貯める
static int run_capture(const char *text, sbuf_t *out) {
    io_t sub = {0};
    sub.out = out;
    return sh_run_text(text, (&sub));
}

// ---- 式（if・while・@） ----
typedef struct {
    char **t;
    int n, i;
} expr_t;
static long eval_or(expr_t *x);

static bool is_num(const char *s) {
    if ((((*s) == '-') || ((*s) == '+')))
        s++;
    if ((!(*s)))
        return false;
    for (; (*s); (s++))
        if ((((*s) < '0') || ((*s) > '9')))
            return false;
    return true;
}
static long num(const char *s) {
    if ((!(*s)))
        return 0;
    if ((!is_num(s)))
        sh_err("Expression Syntax.");
    return strtol(s, NULL, 10);
}
static const char *peek(expr_t *x) {
    return (((x->i < x->n) ? x->t[x->i] : ""));
}
static bool accept(expr_t *x, const char *op) {
    if ((!strcmp(peek(x), op))) {
        x->i++;
        return true;
    }
    return false;
}

static char (*vbuf)[256]; // 16 本（PSRAM のヒープ）
static unsigned vbi;
static const char *ltoa_tmp(long v) {
    char *b = vbuf[((vbi++) % 16u)];
    snprintf(b, 256, "%ld", v);
    return b;
}

static const char *eval_primary(expr_t *x) {
    if (accept(x, "(")) {
        const long v = eval_or(x);
        if ((!accept(x, ")")))
            sh_err("Expression Syntax.");
        return ltoa_tmp(v);
    }
    if (accept(x, "!")) {
        const char *v = eval_primary(x);
        return ltoa_tmp((!num(v)));
    }
    if (accept(x, "~")) {
        const char *v = eval_primary(x);
        return ltoa_tmp((~num(v)));
    }
    if (accept(x, "-")) {
        const char *v = eval_primary(x);
        return ltoa_tmp((-num(v)));
    }
    const char *t = peek(x);
    if (((((t[0] == '-') && t[1]) && (!t[2])) &&
         strchr("edfzsrwxo", t[1]))) { // ファイルの試し
        x->i++;
        const char *f = peek(x);
        x->i++;
        char abs[SH_PATH];
        sgx_stat_t st;
        const bool ok =
            ((sh_resolve(f, abs, sizeof abs) && sh_stat(abs, (&st))));
        bool r = false;
        switch (t[1]) {
        case 'e':
        case 'r':
        case 'x':
        case 'o':
            r = ok;
            break;
        case 'd':
            r = ((ok && st.is_dir));
            break;
        case 'f':
            r = ((ok && (!st.is_dir)));
            break;
        case 'z':
            r = (((ok && (!st.is_dir)) && (st.size == 0)));
            break;
        case 's':
            r = (((ok && (!st.is_dir)) && (st.size > 0)));
            break;
        case 'w':
            r = (((ok && (!(st.attr & SGX_ATTR_RO))) && SA->writable(abs)));
            break;
        default:
            break;
        }
        return ((r ? "1" : "0"));
    }
    if ((x->i >= x->n))
        sh_err("Expression Syntax.");
    x->i++;
    return t;
}
static long eval_mul(expr_t *x) {
    long v = num(eval_primary(x));
    for (;;) {
        if (accept(x, "*"))
            v *= num(eval_primary(x));
        else if (accept(x, "/")) {
            const long d = num(eval_primary(x));
            if ((!d))
                sh_err("Divide by 0.");
            v /= d;
        } else if (accept(x, "%")) {
            const long d = num(eval_primary(x));
            if ((!d))
                sh_err("Mod by 0.");
            v %= d;
        } else
            return v;
    }
}
static long eval_add(expr_t *x) {
    long v = eval_mul(x);
    for (;;) {
        if (accept(x, "+"))
            v += eval_mul(x);
        else if (accept(x, "-"))
            v -= eval_mul(x);
        else
            return v;
    }
}
static long eval_shift(expr_t *x) {
    long v = eval_add(x);
    for (;;) {
        if (accept(x, "<<"))
            v <<= eval_add(x);
        else if (accept(x, ">>"))
            v >>= eval_add(x);
        else
            return v;
    }
}
static long eval_rel(expr_t *x) {
    long v = eval_shift(x);
    for (;;) {
        if (accept(x, "<="))
            v = ((v <= eval_shift(x)));
        else if (accept(x, ">="))
            v = ((v >= eval_shift(x)));
        else if (accept(x, "<"))
            v = ((v < eval_shift(x)));
        else if (accept(x, ">"))
            v = ((v > eval_shift(x)));
        else
            return v;
    }
}
// == != =~ !~ は文字として比べる
static long eval_eq(expr_t *x) {
    const int save = x->i;
    const char *l = NULL;
    // 左が 1 つの語で、すぐ後ろが比べる記号なら、文字として比べる
    if ((((x->i + 1) < x->n) && ((((!strcmp(x->t[(x->i + 1)], "==")) ||
                                   (!strcmp(x->t[(x->i + 1)], "!="))) ||
                                  (!strcmp(x->t[(x->i + 1)], "=~"))) ||
                                 (!strcmp(x->t[(x->i + 1)], "!~"))))) {
        l = x->t[x->i];
        x->i++;
    }
    if ((!l)) {
        x->i = save;
        long v = eval_rel(x);
        while ((accept(x, "==") || accept(x, "!="))) {
            const char *op = x->t[(x->i - 1)];
            const long r = eval_rel(x);
            v = (((op[0] == '=') ? (v == r) : (v != r)));
        }
        return v;
    }
    const char *op = x->t[(x->i++)];
    const char *r = eval_primary(x);
    if ((!strcmp(op, "==")))
        return (!strcmp(l, r));
    if ((!strcmp(op, "!=")))
        return ((strcmp(l, r) != 0));
    if ((!strcmp(op, "=~")))
        return sh_wild_match(r, l);
    return (!sh_wild_match(r, l));
}
static long eval_band(expr_t *x) {
    long v = eval_eq(x);
    while (accept(x, "&"))
        v &= eval_eq(x);
    return v;
}
static long eval_bxor(expr_t *x) {
    long v = eval_band(x);
    while (accept(x, "^"))
        v ^= eval_band(x);
    return v;
}
static long eval_bor(expr_t *x) {
    long v = eval_bxor(x);
    while (accept(x, "|"))
        v |= eval_bxor(x);
    return v;
}
static long eval_and(expr_t *x) {
    long v = eval_bor(x);
    while (accept(x, "&&")) {
        const long r = eval_bor(x);
        v = ((v && r));
    }
    return v;
}
static long eval_or(expr_t *x) {
    long v = eval_and(x);
    while (accept(x, "||")) {
        const long r = eval_and(x);
        v = ((v || r));
    }
    return v;
}

static const char *skip_ws_c(const char *p) {
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    return p;
}

// 式の字を語に分ける（記号は空白が無くても分ける）。変数・コマンドの置き換えは先に済ませる
static long eval_text(const char *text) {
    // 置き換え: 語ごとに展開してから空白でつなぐ（"..." の中の空白は 1 つの語のまま）
    words_t tk = {0};
    const char *p = text;
    while ((*p)) {
        while ((((*p) == ' ') || ((*p) == '\t')))
            p++;
        if ((!(*p)))
            break;
        static const char *const ops[] = {"||", "&&", "==", "!=", "=~", "!~",
                                          "<=", ">=", "<<", ">>", "(",  ")",
                                          "!",  "~",  "+",  "-",  "*",  "/",
                                          "%",  "<",  ">",  "&",  "|",  "^"};
        bool matched = false;
        for (unsigned i = 0; (i < (sizeof ops / sizeof ops[0])); (i++)) {
            const size_t L = strlen(ops[i]);
            if ((!strncmp(p, ops[i], L))) {
                // -e などのファイルの試しと、負の数
                if ((((((ops[i][0] == '-') && (L == 1)) && p[1]) &&
                      strchr("edfzsrwxo", p[1])) &&
                     ((p[2] == ' ') || (p[2] == '\t')))) {
                    // ファイルの試し: 後ろのパスは空白か ) までを 1 つの語に（/ や - を記号として切らない）
                    words_add((&tk), p, 2);
                    p = skip_ws_c((p + 2));
                    const char *s0 = p;
                    char q2 = 0;
                    while (((*p) && (q2 || ((((*p) != ' ') && ((*p) != '\t')) &&
                                            ((*p) != ')'))))) {
                        if (q2) {
                            if (((*p) == q2))
                                q2 = 0;
                        } else if ((((*p) == '"') || ((*p) == '\'')))
                            q2 = (*p);
                        p++;
                    }
                    char *raw = sh_strndup(s0, (size_t)(p - s0));
                    words_t e = {0};
                    expand_word(raw, (&e));
                    sh_free(raw);
                    words_add((&tk), (e.n ? e.v[0] : ""),
                              (e.n ? strlen(e.v[0]) : 0u));
                    words_free((&e));
                    matched = true;
                    break;
                }
                if ((((((ops[i][0] == '-') && (L == 1)) && (p[1] >= '0')) &&
                      (p[1] <= '9')) &&
                     (((tk.n == 0) || (!tk.v[(tk.n - 1)][0])) || // 空の語（監査 M2-6）
                      strchr(
                          "(|&=!<>+-*/%^~",
                          tk.v[(tk.n - 1)][(strlen(tk.v[(tk.n - 1)]) - 1)]))))
                    break;
                words_add((&tk), ops[i], L);
                p += L;
                matched = true;
                break;
            }
        }
        if (matched)
            continue;
        const char *s = p;
        char q = 0;
        while ((*p)) {
            if (q) {
                if (((*p) == q))
                    q = 0;
                p++;
                continue;
            }
            if (((((*p) == '"') || ((*p) == '\'')) || ((*p) == '`'))) {
                q = (*(p++));
                continue;
            }
            if (((((*p) == ' ') || ((*p) == '\t')) ||
                 strchr("()|&=!<>+*/%^~", (*p)))) {
                if (((*p) == '-')) {
                }
                break;
            }
            p++;
        }
        if ((p == s)) {
            words_add((&tk), p, 1);
            p++;
            continue;
        }
        char *raw = sh_strndup(s, (size_t)(p - s));
        words_t e = {0};
        expand_word(raw, (&e));
        sh_free(raw);
        if ((e.n == 0))
            words_add((&tk), "", 0);
        for (int i = 0; (i < e.n); (i++))
            words_add((&tk), e.v[i], strlen(e.v[i]));
        words_free((&e));
    }
    expr_t x = {tk.v, tk.n, 0};
    const long v = ((tk.n ? eval_or((&x)) : 0));
    if ((x.i != x.n)) {
        words_free((&tk));
        sh_err("Expression Syntax.");
    }
    words_free((&tk));
    return v;
}

// "(...)" の中を取り出す。end には ) の次
static char *paren_text(const char *p, const char **end) {
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    if (((*p) != '('))
        sh_err("Missing (.");
    int lv = 0;
    const char *s = ((p + 1));
    char q = 0;
    for (; (*p); (p++)) {
        if (q) {
            if (((*p) == q))
                q = 0;
            continue;
        }
        if (((((*p) == '"') || ((*p) == '\'')) || ((*p) == '`'))) {
            q = (*p);
            continue;
        }
        if (((*p) == '('))
            lv++;
        else if ((((*p) == ')') && ((--lv) == 0))) {
            *end = ((p + 1));
            return sh_strndup(s, (size_t)(p - s));
        }
    }
    sh_err("Missing ).");
}

// ---- 行の出どころ（打つか、くり返しの中身の並び） ----
typedef struct src {
    bool tty; // 端末で打つ
    char **lines;
    int n, i; // 並び
    io_t *io;
} src_t;

static bool src_next(src_t *s, sbuf_t *line, const char *prompt) {
    line->n = 0;
    if (line->p)
        line->p[0] = 0;
    if (s->tty) {
        char b[1024];
        const int n = edit_line(prompt, b, sizeof b, false);
        if ((n < 0))
            return false;
        sb_add(line, b, (uint32_t)n);
        return true;
    }
    if ((s->i >= s->n))
        return false;
    sb_adds(line, s->lines[(s->i++)]);
    return true;
}

static const char *skip_ws(const char *p) {
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    return p;
}
static bool first_word_is(const char *line, const char *w) {
    const char *p = skip_ws(line);
    const size_t L = strlen(w);
    return ((
        (!strncmp(p, w, L)) &&
        ((((p[L] == 0) || (p[L] == ' ')) || (p[L] == '\t')) || (p[L] == '('))));
}
static bool ends_with_then(const char *line) {
    size_t L = strlen(line);
    while ((L && ((line[(L - 1)] == ' ') || (line[(L - 1)] == '\t'))))
        L--;
    return (
        (((L >= 4) && (!strncmp(((line + L) - 4), "then", 4))) &&
         ((((L == 4) || (line[(L - 5)] == ' ')) || (line[(L - 5)] == ')')) ||
          (line[(L - 5)] == '\t'))));
}

// 行が「名前:」だけならラベル（csh の goto 用）
static bool label_name(const char *line, char *out, unsigned max) {
    const char *p = skip_ws(line);
    unsigned n = 0;
    if ((!name_char((*p))))
        return false;
    while ((name_char((*p)) && ((n + 1u) < max)))
        out[(n++)] = (*(p++));
    out[n] = 0;
    if (((*p) != ':'))
        return false;
    p = skip_ws((p + 1));
    return ((((*p) == 0) || ((*p) == '#')));
}
static int find_label(char **lines, int n, const char *want) {
    char lab[64];
    for (int i = 0; (i < n); (i++))
        if ((label_name(lines[i], lab, sizeof lab) && (!strcmp(lab, want))))
            return i;
    return -1;
}

// case / default の行か。pat は呼び手が sh_free する（default は NULL）
static bool case_label(const char *line, char **pat, bool *is_default) {
    *pat = NULL;
    *is_default = false;
    const char *p = skip_ws(line);
    if (first_word_is(p, "case")) {
        p = skip_ws((p + 4));
        const char *colon = strrchr(p, ':');
        if ((!colon))
            return false;
        const char *e = skip_ws((colon + 1));
        if (((*e) && ((*e) != '#')))
            return false;
        char *raw = sh_strndup(p, (size_t)(colon - p));
        size_t L = strlen(raw);
        while ((L && ((raw[(L - 1u)] == ' ') || (raw[(L - 1u)] == '\t'))))
            raw[(--L)] = 0;
        if ((!L)) {
            sh_free(raw);
            return false;
        }
        *pat = expand_word_noglob(raw);
        sh_free(raw);
        return true;
    }
    if (((!strncmp(p, "default", 7)) &&
         (((p[7] == ':') || (p[7] == ' ')) || (p[7] == '\t')))) {
        p = skip_ws((p + 7));
        if (((*p) != ':'))
            return false;
        p = skip_ws((p + 1));
        if (((*p) && ((*p) != '#')))
            return false;
        *is_default = true;
        return true;
    }
    return false;
}

// switch の終わりまで集める（入れ子の switch / endsw を数える）
static void collect_switch(src_t *s, words_t *body) {
    int lv = 1;
    sbuf_t L = {0};
    for (;;) {
        if ((!src_next(s, (&L), "switch? "))) {
            sb_free((&L));
            sh_err("Missing endsw.");
        }
        const char *t = sb_str((&L));
        if (first_word_is(t, "switch"))
            lv++;
        else if (first_word_is(t, "endsw")) {
            if (((--lv) == 0))
                break;
        }
        words_add(body, t, L.n);
    }
    sb_free((&L));
}

// end / endif までを集める（入れ子を数える）
static void collect_block(src_t *s, words_t *body, bool is_if,
                          const char *prompt) {
    int lv = 1;
    sbuf_t L = {0};
    for (;;) {
        if ((!src_next(s, (&L), prompt))) {
            sb_free((&L));
            sh_err((is_if ? "Missing endif." : "Missing end."));
        }
        const char *t = sb_str((&L));
        if ((first_word_is(t, "foreach") || first_word_is(t, "while"))) {
            if ((!is_if))
                lv++;
        } else if (first_word_is(t, "end")) {
            if (((!is_if) && ((--lv) == 0)))
                break;
        } else if ((first_word_is(t, "if") && ends_with_then(t))) {
            if (is_if)
                lv++;
        } else if (first_word_is(t, "endif")) {
            if ((is_if && ((--lv) == 0)))
                break;
        }
        words_add(body, t, L.n);
    }
    sb_free((&L));
}

static int exec_src(src_t *s, io_t *io);

static int exec_lines(char **lines, int n, io_t *io) {
    src_t s = {0};
    s.lines = lines;
    s.n = n;
    s.io = io;
    return exec_src((&s), io);
}

// switch (値) ... case 見本: ... breaksw ... default: ... endsw
// 最初に合った case から breaksw（または終わり）までを走らせる。合わなければ default から。
// 見出しの走査では、入れ子の switch / if / while / foreach の中の case を数えない。
static int exec_switch(const char *val, words_t *body, io_t *io) {
    int start = -1, dflt = -1;
    int sw = 0, iff = 0, loop = 0;
    for (int i = 0; (i < body->n); (i++)) {
        const char *t = body->v[i];
        if ((((!sw) && (!iff)) && (!loop))) {
            char *pat = NULL;
            bool def = false;
            if (case_label(t, (&pat), (&def))) {
                if (def) {
                    if ((dflt < 0))
                        dflt = i;
                } else if (((start < 0) && sh_wild_match(pat, val)))
                    start = ((i + 1));
                sh_free(pat);
            }
        }
        if (first_word_is(t, "switch"))
            sw++;
        else if (first_word_is(t, "endsw")) {
            if (sw)
                sw--;
        } else if ((first_word_is(t, "if") && ends_with_then(t)))
            iff++;
        else if (first_word_is(t, "endif")) {
            if (iff)
                iff--;
        } else if ((first_word_is(t, "while") || first_word_is(t, "foreach")))
            loop++;
        else if (first_word_is(t, "end")) {
            if (loop)
                loop--;
        }
    }
    if ((start < 0)) {
        if ((dflt < 0))
            return 0;
        start = ((dflt + 1));
    }
    words_t run = {0};
    sw = ((iff = ((loop = 0))));
    for (int i = start; (i < body->n); (i++)) {
        const char *t = body->v[i];
        if ((((!sw) && (!iff)) && (!loop))) { // 落ちてきた見出しは飛ばす
            char *pat = NULL;
            bool def = false;
            if (case_label(t, (&pat), (&def))) {
                sh_free(pat);
                continue;
            }
        }
        words_add((&run), t, strlen(t));
        if (first_word_is(t, "switch"))
            sw++;
        else if (first_word_is(t, "endsw")) {
            if (sw)
                sw--;
        } else if ((first_word_is(t, "if") && ends_with_then(t)))
            iff++;
        else if (first_word_is(t, "endif")) {
            if (iff)
                iff--;
        } else if ((first_word_is(t, "while") || first_word_is(t, "foreach")))
            loop++;
        else if (first_word_is(t, "end")) {
            if (loop)
                loop--;
        }
    }
    switch_depth++;
    const int st = exec_lines(run.v, run.n, io);
    switch_depth--;
    if (breaksw_req)
        breaksw_req = false; // この switch の分を取る
    words_free((&run));
    return st;
}

// if ... then の中身を、else / else if / endif の区切りで分けて走らせる
static int exec_if_block(long cond, words_t *body, io_t *io) {
    int lv = 0, start = 0;
    bool done = ((cond != 0));
    bool active = done;
    int st = 0;
    for (int i = 0; (i <= body->n); (i++)) {
        const char *t = (((i < body->n) ? body->v[i] : NULL));
        bool sep = false;
        if (t) {
            if ((first_word_is(t, "if") && ends_with_then(t)))
                lv++;
            else if (first_word_is(t, "endif"))
                lv--;
            else if (((lv == 0) && first_word_is(t, "else")))
                sep = true;
        }
        if (((!t) || sep)) {
            if (active) {
                st = exec_lines((body->v + start), (i - start), io);
                return st;
            }
            if ((!t))
                break;
            const char *p = ((skip_ws(t) + 4));
            p = skip_ws(p);
            if (first_word_is(p, "if")) {
                const char *e;
                char *x = paren_text((skip_ws(p) + 2), (&e));
                const long c = eval_text(x);
                sh_free(x);
                active = (((!done) && c));
                if (active)
                    done = true;
            } else
                active = (!done);
            start = ((i + 1));
        }
    }
    return st;
}

static int exec_statement(const char *line, src_t *s, io_t *io) {
    const char *p = skip_ws(line);
    if (((!(*p)) || ((*p) == '#')))
        return sh_status;
    {
        char lab[64];
        if (label_name(p, lab, sizeof lab))
            return sh_status;
    } // goto の飛び先
    if (first_word_is(p, "switch")) {
        const char *e;
        char *expr = paren_text((p + 6), (&e));
        char *val = expand_word_noglob(expr);
        sh_free(expr);
        words_t body = {0};
        collect_switch(s, (&body));
        const int st = exec_switch(val, (&body), io);
        sh_free(val);
        words_free((&body));
        return st;
    }
    if (first_word_is(p, "foreach")) {
        p = skip_ws((p + 7));
        char var[64];
        unsigned n = 0;
        while ((name_char((*p)) && (n < (sizeof var - 1u))))
            var[(n++)] = (*(p++));
        var[n] = 0;
        if ((!n))
            sh_err("foreach: bad variable name.");
        const char *e;
        char *list = paren_text(p, (&e));
        words_t vals = {0};
        toks_t k = {0};
        lex(list, (&k));
        sh_free(list);
        for (int i = 0; (i < k.n); (i++))
            if (k.t[i].s)
                expand_word(k.t[i].s, (&vals));
        toks_free((&k));
        words_t body = {0};
        collect_block(s, (&body), false, "foreach? ");
        int st = 0;
        for (int i = 0; (((((i < vals.n) && (!intr_flag)) && (!exit_req)) &&
                          (!goto_req)) &&
                         (!breaksw_req));
             (i++)) {
            sh_setvar1(var, vals.v[i]);
            st = exec_lines(body.v, body.n, io);
            if (brk) {
                brk = false;
                break;
            }
            if ((goto_req || breaksw_req))
                break;
            cont = false;
            sh_intr(); // 毎周キーを見る（2026-11-06）
        }
        words_free((&vals));
        words_free((&body));
        return st;
    }
    if (first_word_is(p, "while")) {
        const char *e;
        char *cond = paren_text((p + 5), (&e));
        words_t body = {0};
        collect_block(s, (&body), false, "while? ");
        int st = 0;
        while ((((((!intr_flag) && (!exit_req)) && (!goto_req)) &&
                 (!breaksw_req)) &&
                eval_text(cond))) {
            st = exec_lines(body.v, body.n, io);
            if (brk) {
                brk = false;
                break;
            }
            if ((goto_req || breaksw_req))
                break;
            cont = false;
            sh_intr();
        }
        sh_free(cond);
        words_free((&body));
        return st;
    }
    if (first_word_is(p, "if")) {
        const char *e;
        char *cond = paren_text((p + 2), (&e));
        const char *rest = skip_ws(e);
        if (((!strncmp(rest, "then", 4)) &&
             ((rest[4] == 0) || (rest[4] == ' ')))) {
            words_t body = {0};
            collect_block(s, (&body), true, "if? ");
            const long c = eval_text(cond);
            sh_free(cond);
            const int st = exec_if_block(c, (&body), io);
            words_free((&body));
            return st;
        }
        const long c = eval_text(cond);
        sh_free(cond);
        if ((!(*rest)))
            sh_err("if: Empty if.");
        return ((c ? exec_statement(rest, s, io) : 0));
    }
    if ((((((first_word_is(p, "else") || first_word_is(p, "endif")) ||
            first_word_is(p, "end")) ||
           first_word_is(p, "endsw")) ||
          first_word_is(p, "case")) ||
         first_word_is(p, "default")))
        sh_err("%.*s: Not in a block.", 6, p);
    if (first_word_is(p, "break")) {
        brk = true;
        return 0;
    }
    if (first_word_is(p, "continue")) {
        cont = true;
        return 0;
    }
    if (first_word_is(p, "goto")) {
        p = skip_ws((p + 4));
        char lab[64];
        unsigned n = 0;
        while ((name_char((*p)) && ((n + 1u) < sizeof lab)))
            lab[(n++)] = (*(p++));
        lab[n] = 0;
        if ((!n))
            sh_err("goto: bad label.");
        snprintf(goto_label, sizeof goto_label, "%s", lab);
        goto_req = true;
        return 0;
    }
    if (first_word_is(p, "breaksw")) {
        if ((!switch_depth))
            sh_err("breaksw: Not in a switch.");
        breaksw_req = true;
        return 0;
    }
    if (first_word_is(p, "repeat")) {
        p = skip_ws((p + 6));
        const long n = strtol(p, (char **)(&p), 10);
        p = skip_ws(p);
        int st = 0;
        for (long i = 0;
             (((((i < n) && (!intr_flag)) && (!exit_req)) && (!goto_req)) &&
              (!breaksw_req));
             (i++)) {
            st = exec_statement(p, s, io);
            sh_intr();
        } // 毎周キーを見る（@ だけの repeat でも Ctrl-C が効くように。2026-11-06）
        return st;
    }
    if (first_word_is(p, "time")) {
        p = skip_ws((p + 4));
        const uint64_t t0 = SA->us();
        const int st = (((*p) ? exec_statement(p, s, io) : 0));
        const uint64_t dt = ((SA->us() - t0));
        io_eprintf(io, "%lu.%03lu s\n", (unsigned long)(dt / 1000000u),
                   (unsigned long)((dt / 1000u) % 1000u));
        return st;
    }
    if (((p[0] == '@') && (((p[1] == 0) || (p[1] == ' ')) || (p[1] == '\t')))) {
        p = skip_ws((p + 1));
        if ((!(*p))) {
            sh_list_vars(io);
            return 0;
        }
        char var[64];
        unsigned n = 0;
        while ((name_char((*p)) && (n < (sizeof var - 1u))))
            var[(n++)] = (*(p++));
        var[n] = 0;
        if ((!n))
            sh_err("@: Variable name must begin with a letter.");
        p = skip_ws(p);
        long v;
        const char *cur =
            (((find_var(var) && find_var(var)->n) ? find_var(var)->v[0] : "0"));
        if ((!strncmp(p, "++", 2)))
            v = ((num(cur) + 1));
        else if ((!strncmp(p, "--", 2)))
            v = ((num(cur) - 1));
        else {
            char op = 0;
            if (((p[0] && (p[1] == '=')) && strchr("+-*/%", p[0]))) {
                op = p[0];
                p += 2;
            } else if ((p[0] == '='))
                p++;
            else
                sh_err("@: Missing =.");
            const long r = eval_text(p);
            const long c = num(cur);
            switch (op) {
            case '+':
                v = ((c + r));
                break;
            case '-':
                v = ((c - r));
                break;
            case '*':
                v = ((c * r));
                break;
            case '/':
                if ((!r))
                    sh_err("Divide by 0.");
                v = ((c / r));
                break;
            case '%':
                if ((!r))
                    sh_err("Mod by 0.");
                v = ((c % r));
                break;
            default:
                v = r;
                break;
            }
        }
        sh_setvar1(var, ltoa_tmp(v));
        return 0;
    }
    return run_line_tokens(p, io);
}

static int exec_src(src_t *s, io_t *io) {
    sbuf_t L = {0};
    int st = 0;
    while ((((((((!exit_req) && (!intr_flag)) && (!brk)) && (!cont)) &&
              (!goto_req)) &&
             (!breaksw_req)) &&
            src_next(s, (&L), ""))) {
        st = exec_statement(sb_str((&L)), s, io);
        sh_status = st;
    }
    sb_free((&L));
    return st;
}

int sh_run_text(const char *text, io_t *io) {
    jmp_buf jb, *prev = err_jb;
    err_jb = (&jb);
    // 【2026-12-05、監査 M2-8】誤りで戻ったとき switch の深さを入ったときの値へ戻す
    // （0 にしていて、`…` の中の誤りで外側の switch が壊れた）
    const int sd0 = switch_depth;
    int st;
    if ((setjmp(jb) == 0)) {
        // 1 行に ; で if / while などを並べた形もあるので、文として走らせる
        src_t s = {0};
        s.io = io;
        st = exec_statement(text, (&s), io);
        if (goto_req) {
            io_eprintf(io, "goto: %s: label not found.\n", goto_label);
            goto_req = false;
            st = 1;
        }
    } else {
        switch_depth = sd0;
        breaksw_req = false;
        goto_req = false;
        st = 1;
    }
    err_jb = prev;
    return st;
}

int sh_source(const char *abs, io_t *io) {
    char *d;
    uint32_t L;
    const int e = sh_read_file(abs, (&d), (&L));
    if (e) {
        io_eprintf(io, "%s: %s.\n", abs, sh_strerror(e));
        return 1;
    }
    words_t lines = {0};
    char *p = d;
    while ((*p)) {
        char *nl = strchr(p, '\n');
        size_t n = ((nl ? (size_t)(nl - p) : strlen(p)));
        if ((n && (p[(n - 1)] == '\r')))
            n--;
        words_add((&lines), p, n);
        if ((!nl))
            break;
        p = ((nl + 1));
    }
    sh_free(d);
    jmp_buf jb, *prev = err_jb;
    err_jb = (&jb);
    const int sd0 = switch_depth;
    int st = 1;
    if ((setjmp(jb) == 0)) {
        int start = 0;
        for (;;) {
            src_t s = {0};
            s.lines = lines.v;
            s.n = lines.n;
            s.i = start;
            s.io = io;
            st = exec_src((&s), io);
            if ((!goto_req))
                break;
            goto_req = false;
            // 飛ぶたびにキーを見る（2026-11-06 の精査で足した）。`loop:` と `goto loop` だけの輪はコマンドを走らせないので、
            // ここで見ないと Ctrl-C も Shift+ESC（sh_intr が見る）も効かず、シェルが回り続けた
            if ((sh_intr() || exit_req))
                break;
            const int target = find_label(lines.v, lines.n, goto_label);
            if ((target < 0)) {
                io_eprintf(io, "goto: %s: label not found.\n", goto_label);
                st = 1;
                break;
            }
            start = ((target + 1));
        }
    } else {
        switch_depth = sd0;
        breaksw_req = false;
        goto_req = false;
        st = 1;
    }
    err_jb = prev;
    brk = ((cont = false));
    words_free((&lines));
    return st;
}

// ---- 画面を持たないシェル（mruby の Kernel#system / exec 用、2026-11-03）----
// sgsh の 1 行実行を、シェルが走っていないときは一時的なヒープで行う。画面は持たず、出力は
// 呼び手（mruby）の端末へ流す。ファイル操作は Ruby と同じ rbfs を使う。
#define SYS_HEAP (256u * 1024u)

static uint32_t hs_ms(void) {
    return rbm_ms();
}
static uint64_t hs_us(void) {
    return mb_now_us();
}
static uint64_t hs_utc_us(void) {
    return rbm_utc_us();
}
static bool hs_clock_set(void) {
    return rbm_clock_set();
}
static void hs_sleep_us(uint32_t us) {
    (void)mb_sleep_us(us);
}
static void hs_log(const char *s, unsigned n) {
    (void)s;
    (void)n;
}
bool rb_stop_requested(void); // src/ruby/rbrun.c
static bool hs_stop_requested(void) {
    return rb_stop_requested();
}
static const char *hs_program_dir(void) {
    return rbfh_cwd();
}
static int hs_key(bool wait) {
    return rbm_key(wait);
}
static bool hs_key_down(int k) {
    return rbm_key_down(k);
}
static void hs_key_clear(void) {
    rbm_key_clear();
}
static int hs_mode(void) {
    return SGX_MODE_TEXT;
}
static const char *hs_set_mode(int m) {
    (void)m;
    return NULL;
}
static bool hs_text_visible(void) {
    return true;
}
static void hs_set_text_visible(bool on) {
    (void)on;
}
static unsigned hs_text_cols(void) {
    return 80;
}
static unsigned hs_text_rows(void) {
    return 24;
}
static void hs_text_clear(uint32_t a) {
    (void)a;
}
static unsigned hs_text_put(unsigned c, unsigned r, uint32_t cp, uint32_t a) {
    (void)c;
    (void)r;
    (void)cp;
    (void)a;
    return 1;
}
static uint16_t hs_text_palette_get(unsigned i) {
    (void)i;
    return 0;
}

static int hs_stat(const char *path, sgx_stat_t *st) {
    rbfs_st_t r;
    const rbfs_err_t e = rbfs_stat_ex(path, (&r));
    if (e)
        return (int)e;
    memset(st, 0, sizeof *st);
    st->is_dir = r.is_dir;
    st->attr = r.attr;
    st->size = r.size;
    st->mtime = r.mtime;
    st->ctime = r.ctime;
    st->atime = r.atime;
    return 0;
}
typedef struct {
    sgx_dirent_fn fn;
    void *user;
} hs_list_t;
static void hs_list_cb(const rbfs_entry_t *e, void *user) {
    hs_list_t *l = user;
    sgx_dirent_t d = {e->name, e->name_len, e->is_dir,
                      e->attr, e->size,     e->mtime};
    l->fn((&d), l->user);
}
static int hs_list(const char *dir, sgx_dirent_fn fn, void *user) {
    hs_list_t l = {fn, user};
    return (int)rbfs_list_ex(dir, hs_list_cb, (&l), NULL);
}
static int hs_read_file(const char *path, void *dst, uint32_t max,
                        uint32_t *got) {
    rbfs_st_t st;
    rbfs_err_t e = rbfs_stat_ex(path, (&st));
    if (((!e) && st.is_dir))
        e = RBFS_EISDIR;
    uint32_t g = 0;
    if ((!e))
        e = rbfs_read(path, dst, ((st.size < max) ? st.size : max), (&g));
    if (got)
        *got = g;
    return (int)e;
}
static int hs_write_file(const char *path, const void *src, uint32_t n) {
    return (int)rbfs_write(path, src, n);
}
static int hs_remove(const char *path) {
    return (int)rbfs_delete(path);
}
static int hs_mkdir(const char *path) {
    return (int)rbfs_mkdir(path);
}
static int hs_rename(const char *from, const char *to) {
    return (int)rbfs_rename(from, to);
}
static bool hs_writable(const char *path) {
    return rbfs_writable(path);
}
static const char *hs_strerror(int e) {
    return rbfs_strerror((rbfs_err_t)e);
}
static unsigned hs_drives(sgx_drive_t *out, unsigned max) {
    unsigned n = 0;
    for (char c = 'A'; ((c <= 'Z') && (n < max)); (c++)) {
        filer_drive_t d;
        if ((!filer_drive_lookup(c, (&d))))
            continue;
        out[(n++)] = (sgx_drive_t){c, ((d.type ? d.type : 6)), d.ready};
    }
    return n;
}
// 画面を持たないシェルのヒープは PSRAM のキャッシュを通らない窓でよい（system の間だけ。速さは問わない）
static void *hs_psram_alloc(uint32_t bytes, uint32_t align) {
    return pmem_alloc(bytes, ((align < 8u) ? 8u : align), VMEM_PLANE,
                      "ruby system shell");
}
static void hs_psram_free(void *p) {
    if (p)
        pmem_free(p);
}
static uint32_t hs_psram_largest(void) {
    return (uint32_t)pmem_free_largest();
}

// 圧縮と書庫（ABI 5.12、2026-11-17）: Ruby の system から書庫のコマンドを使えるように（無いと空の関数を呼んで止まった）。
// パスはシェルが絶対に直して渡す。止める頼みは Ruby の ESC
static int hs_arc_err(int e) {
    switch (e) {
    case ARC_OK:
        return 0;
    case ARC_ENOMEM:
        return -SGX_ENOMEM;
    case ARC_EDATA:
        return -SGX_EDATA;
    case ARC_EUNSUP:
        return -SGX_ENOTSUP;
    case ARC_ECANCEL:
        return -SGX_ECANCELED;
    case ARC_EINVAL:
        return -SGX_EINVAL;
    case ARC_ENOENT:
        return -SGX_ENOENT;
    default:
        return -SGX_EIO;
    }
}
static bool hs_arc_tick(void *u, uint64_t in, uint64_t out, const char *name) {
    const sgx_arc_cb_t *cb = (const sgx_arc_cb_t *)u;
    (void)name;
    if (hs_stop_requested())
        return false;
    return (((!(cb && cb->tick)) || cb->tick(cb->user, in, out, name)));
}
static int hs_arc_mem(unsigned op, unsigned fmt, int level, const void *src,
                      uint32_t n, void *dst, uint32_t cap, uint32_t *out_n) {
    if ((fmt >= ARC_FMT_COUNT))
        return -SGX_EINVAL;
    return hs_arc_err(arcfw_mem((op == SGX_ARC_COMPRESS), (arc_fmt_t)fmt, level,
                                src, n, dst, cap, out_n));
}
static int hs_arc_file(unsigned op, unsigned fmt, int level, const char *in,
                       const char *out, const sgx_arc_cb_t *cb) {
    return hs_arc_err(arcfw_file((op == SGX_ARC_COMPRESS),
                                 ((fmt == SGX_ARC_AUTO) ? -1 : (int)fmt), level,
                                 in, out, hs_arc_tick, (void *)cb));
}
typedef struct {
    sgx_arc_entry_t *v;
    unsigned max, n;
} hs_arcl_t;
static int hs_arc_list_cb(void *u, const arcfw_entry_t *e) {
    hs_arcl_t *l = (hs_arcl_t *)u;
    if ((l->n < l->max)) {
        sgx_arc_entry_t *x = (&l->v[l->n]);
        memcpy(x->name, e->name, sizeof x->name);
        x->size = e->size;
        x->csize = e->csize;
        x->mtime = e->mtime;
        x->crc = e->crc;
        x->method = e->method;
        x->attr = (uint8_t)(e->attr | (e->is_dir ? SGX_ATTR_DIR : 0u));
        x->is_dir = e->is_dir;
        x->truncated = e->truncated;
    }
    l->n++;
    return 0;
}
static int hs_arc_list(const char *archive, sgx_arc_entry_t *ents, unsigned max,
                       unsigned *total) {
    hs_arcl_t l = {ents, max, 0};
    const int r = arcfw_list(archive, hs_arc_list_cb, (&l));
    if (total)
        *total = l.n;
    return hs_arc_err(r);
}
static int hs_arc_extract(const char *archive, const char *dest,
                          const char *only, unsigned flags,
                          const sgx_arc_cb_t *cb, unsigned *files) {
    return hs_arc_err(
        arcfw_extract(archive, dest, ((only && (*only)) ? only : NULL),
                      ((flags & SGX_ARC_X_FLAT) ? ARCFW_X_FLAT : 0u),
                      hs_arc_tick, (void *)cb, files));
}
static int hs_arc_create(const char *archive, unsigned kind, unsigned method,
                         int level, const char *const *paths, unsigned n,
                         const sgx_arc_cb_t *cb, unsigned *items) {
    int k = (int)kind;
    arc_fmt_t m = (arc_fmt_t)method;
    if ((kind == SGX_ARC_AUTO)) {
        if ((!arcfw_kind_of(archive, (&k), (&m))))
            return -SGX_EINVAL;
        if (((method != SGX_ARC_AUTO) && (k == ARC_KIND_ZIP)))
            m = (arc_fmt_t)method;
    }
    if ((k == ARC_KIND_7Z))
        m = ARC_LZMA;
    if ((m >= ARC_FMT_COUNT))
        return -SGX_EINVAL;
    return hs_arc_err(arcfw_create(archive, k, m, level, paths, n, hs_arc_tick,
                                   (void *)cb, items));
}
static const char *hs_arc_why(void) {
    return arcfw_last_why();
}

static const sgx_api_t sys_api = {
    .abi_major = SGX_ABI_MAJOR,
    .abi_minor = SGX_ABI_MINOR,
    .size = sizeof(sgx_api_t),
    .ms = hs_ms,
    .us = hs_us,
    .utc_us = hs_utc_us,
    .clock_set = hs_clock_set,
    .sleep_us = hs_sleep_us,
    .log = hs_log,
    .stop_requested = hs_stop_requested,
    .program_dir = hs_program_dir,
    .key = hs_key,
    .key_down = hs_key_down,
    .key_clear = hs_key_clear,
    .mode = hs_mode,
    .set_mode = hs_set_mode,
    .text_visible = hs_text_visible,
    .set_text_visible = hs_set_text_visible,
    .text_cols = hs_text_cols,
    .text_rows = hs_text_rows,
    .text_clear = hs_text_clear,
    .text_put = hs_text_put,
    .text_palette_get = hs_text_palette_get,
    .psram_alloc = hs_psram_alloc,
    .psram_free = hs_psram_free,
    .psram_largest = hs_psram_largest,
    .stat = hs_stat,
    .list = hs_list,
    .read_file = hs_read_file,
    .write_file = hs_write_file,
    .remove = hs_remove,
    .mkdir = hs_mkdir,
    .rename = hs_rename,
    .writable = hs_writable,
    .strerror = hs_strerror,
    .drives = hs_drives,
    .arc_mem = hs_arc_mem,
    .arc_file = hs_arc_file,
    .arc_list = hs_arc_list,
    .arc_extract = hs_arc_extract,
    .arc_create = hs_arc_create,
    .arc_why = hs_arc_why,
};

int rb_out_write(const void *buf, int n); // src/ruby/mrb/rbcore_mrb.c
static void sys_out_shell(void *user, const char *s, uint32_t n, bool err) {
    (void)user;
    (void)err;
    // 【2026-12-05】端末の LF は行を送るだけなので、ふだんの出力（tty_write）と同じく \r\n にする
    // （term_out へそのまま書いていて、Kernel#system のあとの Ruby の出力が右へずれた。ユーザー報告）
    uint32_t a = 0;
    for (uint32_t i = 0; (i < n); (i++)) {
        if ((s[i] == '\n')) {
            term_out((s + a), (i - a));
            term_out("\r\n", 2);
            a = ((i + 1u));
        }
    }
    term_out((s + a), (n - a));
}
static void sys_out_ruby(void *user, const char *s, uint32_t n, bool err) {
    (void)user;
    (void)err;
    if (n)
        (void)rb_out_write(s, (int)n);
}

static bool sys_init_headless(void) {
    void *pool = hs_psram_alloc(SYS_HEAP, 8);
    if ((!pool))
        return false;
    if ((!sh_mem_open_pool(pool, SYS_HEAP))) {
        hs_psram_free(pool);
        return false;
    }
    SA = (&sys_api);
    vars = NULL;
    nvars = ((cvars = 0));
    envs = NULL;
    nenvs = ((cenvs = 0));
    aliases = NULL;
    naliases = ((caliases = 0));
    exit_req = false;
    exit_code = 0;
    brk = ((cont = false));
    intr_flag = false;
    err_jb = NULL;
    depth = 0;
    sh_status = 0;
    breaksw_req = false;
    switch_depth = 0;
    goto_req = false;
    goto_label[0] = 0;
    joinbuf = sh_alloc(JOINBUF);
    vbuf = sh_alloc((256u * 16u));
    if ((((!joinbuf) || (!vbuf)) || (!edit_init()))) {
        // 【2026-12-05、監査・低】途中で失敗したらヒープ（256KB）と表を返す（漏れて SA も残っていた）
        sh_mem_close();
        SA = NULL;
        joinbuf = NULL;
        vbuf = NULL;
        return false;
    }
    term_headless_init();
    snprintf(cwd, sizeof cwd, "%s", rbfh_cwd());
    sh_setvar1("home", "S:/");
    sh_setvar1("prompt", "%/%# ");
    sh_setvar1("shell", "sgsh");
    sh_setvar1("cwd", cwd);
    char *pathv[2] = {"S:/bin", "S:/sbin"};
    sh_setvar("path", 2, pathv);
    sh_setenv("PATH", "S:/bin;S:/sbin");
    return true;
}

bool rb_child_is_background(void);
bool rb_shell_system_run(const char *cmd, int *status) {
    if (((!cmd) || (!status)))
        return false;
    *status = 1;
    // 【2026-12-04、監査 H2-5】背景・パイプの段の Ruby はシェルのタスクと同時に走る。
    // ここはシェルのヒープ・変数・端末を排他なしに使うので、走っているシェルとぶつかって
    // 壊していた。前景（シェルが待っている）の子だけに許し、ほかは nil（exec は例外）にする。
    // 画面を持たないシェル（headless）も同じ静的な状態を使うので、シェルが走っている間は使えない。
    if ((shell_active && rb_child_is_background())) {
        printf("[sgsh] system: not available from a background Ruby job\n");
        return false;
    }
    const bool headless = (!shell_active);
    if (headless) {
        if ((!sys_init_headless()))
            return false;
        term_set_ext_out(sys_out_ruby, NULL);
    }
    // いまのシェルの状態を退避する（headless は初期化したばかり）
    const bool se = exit_req;
    const int sec = exit_code;
    const bool si = intr_flag;
    const bool sb = brk, sc = cont, sg = goto_req, sbw = breaksw_req;
    const int sd = switch_depth, ss = sh_status;
    char cwd_save[SH_PATH], vcwd[SH_PATH] = "", vpwd[SH_PATH] = "",
                            vowd[SH_PATH] = "";
    snprintf(cwd_save, sizeof cwd_save, "%s", cwd);
    const char *vv;
    if ((vv = sh_getvar("cwd")))
        snprintf(vcwd, sizeof vcwd, "%s", vv);
    if ((vv = sh_getvar("PWD")))
        snprintf(vpwd, sizeof vpwd, "%s", vv);
    if ((vv = sh_getvar("owd")))
        snprintf(vowd, sizeof vowd, "%s", vv);
    exit_req = false;
    exit_code = 0;
    intr_flag = false;
    brk = ((cont = false));
    goto_req = false;
    breaksw_req = false;
    switch_depth = 0;
    sh_system_mode = true;
    io_t io = {0};
    io.out_cb = ((headless ? sys_out_ruby : sys_out_shell));
    const int st = sh_run_text(cmd, (&io));
    *status = ((exit_req ? exit_code : st));
    sh_system_mode = false;
    exit_req = se;
    exit_code = sec;
    intr_flag = si;
    brk = sb;
    cont = sc;
    goto_req = sg;
    breaksw_req = sbw;
    switch_depth = sd;
    sh_status = ss;
    snprintf(cwd, sizeof cwd, "%s", cwd_save);
    if ((!headless)) { // system の中の cd を呼び手に残さない（変数・別名の変更は残る）
        if (vcwd[0])
            sh_setvar1("cwd", vcwd);
        if (vpwd[0])
            sh_setenv("PWD", vpwd);
        if (vowd[0])
            sh_setvar1("owd", vowd);
        else
            sh_unsetvar("owd");
    }
    if (headless) {
        term_set_ext_out(NULL, NULL);
        sh_bg_shutdown();
        sh_mem_close();
        SA = NULL;
        vars = NULL;
        nvars = ((cvars = 0));
        envs = NULL;
        nenvs = ((cenvs = 0));
        aliases = NULL;
        naliases = ((caliases = 0));
        joinbuf = NULL;
        vbuf = NULL;
    }
    return true;
}

void sh_request_exit(int code) {
    exit_req = true;
    exit_code = code;
}

// ---- 履歴の置き換え（!! !n !-n !str !$ !* !^ と ^old^new） ----
static bool hist_subst(const char *in, sbuf_t *out) {
    bool changed = false;
    const unsigned last = (((hist_first_number() + hist_count()) - 1u));
    const char *prev = ((hist_count() ? hist_get_number(last) : NULL));
    if (((in[0] == '^') && prev)) {
        const char *a = ((in + 1)), *m = strchr(a, '^');
        if (m) {
            char *old = sh_strndup(a, (size_t)(m - a));
            const char *nw = ((m + 1));
            const char *e = strchr(nw, '^');
            char *rep = sh_strndup(nw, (e ? (size_t)(e - nw) : strlen(nw)));
            const char *f = strstr(prev, old);
            if ((!f)) {
                sh_free(old);
                sh_free(rep);
                sh_err("Modifier failed.");
            }
            sb_add(out, prev, (uint32_t)(f - prev));
            sb_adds(out, rep);
            sb_adds(out, (f + strlen(old)));
            sh_free(old);
            sh_free(rep);
            return true;
        }
    }
    char q = 0;
    for (const char *p = in; (*p); (p++)) {
        if ((((*p) == '\'') && (q != '"')))
            q = ((q ? 0 : '\''));
        if ((((*p) == '\\') && (p[1] == '!'))) {
            sb_addc(out, '!');
            p++;
            continue;
        }
        if (((((((((*p) != '!') || (q == '\'')) || (!p[1])) || (p[1] == ' ')) ||
               (p[1] == '\t')) ||
              (p[1] == '=')) ||
             (p[1] == '('))) {
            sb_addc(out, (*p));
            continue;
        }
        const char *ev = NULL;
        const char *e = ((p + 1));
        if (((*e) == '!')) {
            ev = prev;
            e++;
        } else if (((((*e) == '$') || ((*e) == '*')) || ((*e) == '^')))
            ev = prev;
        else if ((((*e) == '-') || (((*e) >= '0') && ((*e) <= '9')))) {
            const long n = strtol(e, (char **)(&e), 10);
            ev = (((n < 0) ? hist_get_number(((last + 1u) + (unsigned)n))
                           : hist_get_number((unsigned)n)));
        } else {
            const char *s = e;
            while (
                ((((*e) && ((*e) != ' ')) && ((*e) != '\t')) && ((*e) != ':')))
                e++;
            const size_t L = (size_t)(e - s);
            for (unsigned n = last; ((n >= hist_first_number()) && (n > 0));
                 (n--)) {
                const char *h = hist_get_number(n);
                if ((h && (!strncmp(h, s, L)))) {
                    ev = h;
                    break;
                }
            }
        }
        if ((!ev))
            sh_err("%.*s: Event not found.", (int)(e - p), p);
        // 語を選ぶ: !$ 最後の語、!* 2 つ目から、!^ 2 つ目
        const char sel =
            ((((((*e) == '$') || ((*e) == '*')) || ((*e) == '^'))
                  ? (*e)
                  : (((e[0] == ':') &&
                      (((e[1] == '$') || (e[1] == '*')) || (e[1] == '^')))
                         ? e[1]
                         : 0)));
        if (sel) {
            if (((*e) == ':'))
                e++;
            e++;
            toks_t k = {0};
            lex(ev, (&k));
            int nw = k.n;
            if ((sel == '$')) {
                if (nw)
                    sb_adds(out, (k.t[(nw - 1)].s ? k.t[(nw - 1)].s : ""));
            } else if ((sel == '^')) {
                if (((nw > 1) && k.t[1].s))
                    sb_adds(out, k.t[1].s);
            } else
                for (int i = 1; (i < nw); (i++)) {
                    if ((i > 1))
                        sb_addc(out, ' ');
                    if (k.t[i].s)
                        sb_adds(out, k.t[i].s);
                }
            toks_free((&k));
        } else
            sb_adds(out, ev);
        p = ((e - 1));
        changed = true;
    }
    return changed;
}

// ---- プロンプト ----
static void make_prompt(char *out, unsigned max) {
    const char *f = sh_getvar("prompt");
    if ((!f))
        f = "%/%# ";
    char fmt[512];
    snprintf(fmt, sizeof fmt, "%s", f);
    unsigned o = 0;
    out[0] = 0;
    const char *home = sh_getvar("home");
    for (const char *p = fmt; ((*p) && ((o + 64u) < max)); (p++)) {
        if ((((*p) != '%') || (!p[1]))) {
            out[(o++)] = (*p);
            continue;
        }
        p++;
        int y, mo, d, h, mi, s, wd;
        switch ((*p)) {
        case '/':
            o += (unsigned)snprintf((out + o), (max - o), "%s", cwd);
            break;
        case '~': {
            const size_t L = ((home ? strlen(home) : 0));
            if ((((home && (L > 3)) && (!strncmp(cwd, home, L))) &&
                 ((cwd[L] == 0) || (cwd[L] == '/'))))
                o += (unsigned)snprintf((out + o), (max - o), "~%s", (cwd + L));
            else
                o += (unsigned)snprintf((out + o), (max - o), "%s", cwd);
            break;
        }
        case 'c':
        case 'C': {
            char b[SH_PATH];
            sh_basename(cwd, b, sizeof b);
            o += (unsigned)snprintf((out + o), (max - o), "%s",
                                    (b[0] ? b : cwd));
            break;
        }
        case '#':
            out[(o++)] = '%';
            break;
        case 'h':
        case '!':
            o += (unsigned)snprintf((out + o), (max - o), "%u",
                                    (hist_first_number() + hist_count()));
            break;
        case 'T':
            sh_time_parts(SA->utc_us(), (&y), (&mo), (&d), (&h), (&mi), (&s),
                          (&wd));
            o += (unsigned)snprintf((out + o), (max - o), "%02d:%02d", h, mi);
            break;
        case 'D':
            sh_time_parts(SA->utc_us(), (&y), (&mo), (&d), (&h), (&mi), (&s),
                          (&wd));
            o += (unsigned)snprintf((out + o), (max - o), "%02d", d);
            break;
        case 'B':
            o += (unsigned)snprintf((out + o), (max - o), "\x1b[1m");
            break;
        case 'b':
            o += (unsigned)snprintf((out + o), (max - o), "\x1b[22m");
            break;
        case 'U':
            o += (unsigned)snprintf((out + o), (max - o), "\x1b[4m");
            break;
        case 'u':
            o += (unsigned)snprintf((out + o), (max - o), "\x1b[24m");
            break;
        case 'S':
            o += (unsigned)snprintf((out + o), (max - o), "\x1b[7m");
            break;
        case 's':
            o += (unsigned)snprintf((out + o), (max - o), "\x1b[27m");
            break;
        case '%':
            out[(o++)] = '%';
            break;
        default:
            out[(o++)] = '%';
            out[(o++)] = (*p);
            break;
        }
        // 【2026-12-04、監査 H2-4】snprintf は切り詰めても入りきる長さを返すので、
        // 長い cwd で o が max を越え、下の out[o] が受け場の外へ書いていた
        if ((o >= max)) {
            o = (max - 1u);
            break;
        }
        out[o] = 0;
    }
    if ((o >= max))
        o = (max - 1u);
    out[o] = 0;
}

// ---- 入口 ----
int sgsh_builtin_main(const void *api, int argc, char **argv);
int sgsh_builtin_main(const void *api, int argc, char **argv) {
    SA = api;
    // 走らせるたびに静的な変数を初めに戻す（ファームの中に残る。ヒープは毎回新しい）
    vars = NULL;
    nvars = ((cvars = 0));
    envs = NULL;
    nenvs = ((cenvs = 0));
    aliases = NULL;
    naliases = ((caliases = 0));
    exit_req = false;
    exit_code = 0;
    brk = ((cont = false));
    intr_flag = false;
    susp_flag = false;
    err_jb = NULL;
    depth = 0;
    sh_status = 0;
    breaksw_req = false;
    switch_depth = 0;
    goto_req = false;
    goto_label[0] = 0;
    sh_pipe_reset(); // 前のシェルの PSRAM の番地を捨てる（2026-11-03）
    sh_jobs_reset(); // ジョブ表を初期化（2026-11-24）
    uint32_t want = SA->psram_largest();
    want = (((want > (512u * 1024u))
                 ? (want - (512u * 1024u))
                 : (want / 2u))); // バックログ（256KB）とほかのために残す
    if ((want > HEAP_MAX))
        want = HEAP_MAX;
    if ((!sh_mem_init(want)))
        return 1;
    joinbuf = sh_alloc(JOINBUF);
    vbuf = sh_alloc((256u * 16u));
    if (((((!joinbuf) || (!vbuf)) || (!edit_init())) || (!term_init())))
        return 1;
    shell_active = true;
    // 言語の別名（2026-11-02、段 4。alias で上書きできる）
    sh_alias_set("ruby", "mruby !*");
    sh_alias_set("irb", "mirb !*");
    sh_alias_set("python", "micropython !*");
    sh_alias_set("python3", "micropython !*");
    sh_alias_set("basic", "sgbasic !*");
    const char *dir = SA->program_dir();
    snprintf(cwd, sizeof cwd, "%s", ((dir && dir[0]) ? dir : "S:/"));
    if ((((argc > 1) && argv[1]) && argv[1][0]))
        snprintf(cwd, sizeof cwd, "%s", argv[1]);
    char t[64];
    sh_setvar1("home", "S:/");
    sh_setvar1("prompt", "%/%# ");
    sh_setvar1("history", "1000");
    sh_setvar1("savehist", "200");
    sh_setvar1("shell", "sgsh");
    sh_setvar1("cwd", cwd);
    char *pathv[2] = {"S:/bin", "S:/sbin"};
    sh_setvar("path", 2, pathv);
    sh_setenv("PATH", "S:/bin;S:/sbin");
    (void)SA->mkdir("S:/bin");
    (void)SA->mkdir("S:/sbin");
    sh_setenv("HOME", "S:/");
    sh_setenv("PWD", cwd);
    sh_setenv("SHELL", "sgsh");
    sh_setenv("TERM", "vt220");
    sh_setenv("USER", "sgnano");
    snprintf(t, sizeof t, "%u", term_cols());
    sh_setenv("COLUMNS", t);
    snprintf(t, sizeof t, "%u", term_rows());
    sh_setenv("LINES", t);
    term_outs(
        "sgsh 1.0 - a csh subset for sgnano.  'help' lists the commands.  exit / Ctrl-D: back to the filer\r\n");
    hist_load(HIST_FILE);
    const unsigned hist0 = hist_count();
    unsigned added = 0;
    io_t tty = {0};
    sgx_stat_t st;
    if (((SA->stat(RC_FILE, (&st)) == 0) && (!st.is_dir)))
        sh_source(RC_FILE, (&tty));
    char line[1024], prompt[600];
    while ((!exit_req)) {
        intr_flag = false;
        susp_flag = false;
        brk = ((cont = false));
        // 子が画面モードを残したまま終わった（モード 7 の .sgx など）とき、シェルの文字を出せる所へ戻す
        if (((!sh_child_busy) &&
             ((SA->mode() != SGX_MODE_TEXT) || (!SA->text_visible())))) {
            (void)SA->set_mode(SGX_MODE_TEXT);
            if (SA->set_fb_visible)
                SA->set_fb_visible(false);
            if (((!sh_jobs_hold_fb()) && SA->fb_release))
                (void)SA->fb_release();
            SA->set_text_visible(true);
            term_force_redraw();
        }
        sh_bg_poll(); // 後ろの仕事の出力を流す（行の編集中には流さない）
        make_prompt(prompt, sizeof prompt);
        const int n = edit_line(prompt, line, sizeof line, true);
        if ((n == -1)) {
            if (SA->stop_requested())
                break;
            term_outs("exit\r\n");
            break;
        }
        if ((n <= 0))
            continue;
        jmp_buf jb;
        err_jb = (&jb);
        if ((setjmp(jb) == 0)) {
            sbuf_t ex = {0};
            const char *run = line;
            if (hist_subst(line, (&ex))) {
                run = sb_str((&ex));
                term_outs(run);
                term_outs("\r\n");
            }
            hist_add(run);
            added++;
            src_t s = {0};
            s.tty = true;
            s.io = (&tty);
            // 端末から if ... then / foreach / while を打つときは、続きの行を ? のプロンプトで読む
            sh_status = exec_statement(run, (&s), (&tty));
            if (goto_req) {
                term_outs("goto: ");
                term_outs(goto_label);
                term_outs(": label not found.\r\n");
                goto_req = false;
                sh_status = 1;
            }
            sb_free((&ex));
        } else {
            switch_depth = 0;
            breaksw_req = false;
            goto_req = false;
            sh_status = 1;
        }
        err_jb = NULL;
        sh_bg_poll();
        if ((intr_flag && (!exit_req)))
            term_outs("\r\n");
        term_flush();
    }
    sh_bg_shutdown();
    if ((added || (hist_count() != hist0))) {
        const char *k = sh_getvar("savehist");
        const long keep = ((k ? strtol(k, NULL, 10) : 200));
        if ((keep > 0))
            hist_save(HIST_FILE, (unsigned)keep);
    }
    shell_active = false;
    return exit_code;
}
