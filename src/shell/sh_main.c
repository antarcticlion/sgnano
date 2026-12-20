// sgsh の本体（2026-11-01）: 入口、パス、変数・環境変数・別名、履歴の置き換え（!）、字句、語の展開（変数・コマンドの置き換え・
// ワイルドカード・~）、パイプとリダイレクト（stdin / stdout / stderr を分ける）、制御の文（if・while・foreach・repeat・@・break・continue）
#include "archive/arcfw.h"
#include "sh_int.h"
#include "sgx/cpu_guess.h"
#include "filer/filer.h"
#include "mem/vmem.h"
#include "ruby/rbfs.h"
#include "ruby/rbpath.h"
#include "ruby/rbfh.h"
#include "ruby/rbmach.h"
#include "rtos/m33beatos.h"
#include <limits.h>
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

#ifndef SH_HEAP_MAX
#define SH_HEAP_MAX (2u * 1024u * 1024u)
#endif
#define HEAP_MAX SH_HEAP_MAX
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
// 【2026-12-20】-mfloat-abi=softfp の newlib setjmp/longjmp は FPU の
// s16〜s31 を保存せず、呼び元のスピル先が壊れて HardFault になるため、
// ARM VFP 環境では自前でコアレジスタと s16〜s31 を保存・復元する
#if defined(__arm__) && defined(__VFP_FP__) && !defined(__SOFTFP__)
typedef struct {
    uint32_t core[10]; // r4-r11, sp, lr
    uint32_t vfp[16];  // s16-s31 (d8-d15)
} sh_jmp_buf[1];

__attribute__((naked, returns_twice, noinline)) static int
sh_setjmp(sh_jmp_buf jb) {
    (void)jb;
    __asm__ volatile("mov ip, sp\n"
                     "stmia r0!, {r4-r11, ip, lr}\n"
                     "vstmia r0!, {s16-s31}\n"
                     "movs r0, #0\n"
                     "bx lr\n");
}

__attribute__((naked, noreturn, noinline)) static void
sh_longjmp(sh_jmp_buf jb, int val) {
    (void)jb;
    (void)val;
    __asm__ volatile("ldmia r0!, {r4-r11, ip, lr}\n"
                     "mov sp, ip\n"
                     "vldmia r0!, {s16-s31}\n"
                     "movs r0, r1\n"
                     "it eq\n"
                     "moveq r0, #1\n"
                     "bx lr\n");
}
#else
typedef jmp_buf sh_jmp_buf;
#define sh_setjmp(jb) setjmp(jb)
#define sh_longjmp(jb, val) longjmp((jb), (val))
#endif

static sh_jmp_buf *err_jb;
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
        sh_longjmp((*err_jb), 1);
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
        if (((io->in_pos >= io->in_n) && (!sh_in_more(io))))
            return false;
        for (;;) { // 1 行が窓の継ぎ目をまたぐことがある
            uint32_t s = io->in_pos, e = s;
            while (((e < io->in_n) && (io->in[e] != '\n')))
                e++;
            sb_add(line, (io->in + s), (e - s));
            if ((e < io->in_n)) {
                io->in_pos = (e + 1u);
                break;
            }
            io->in_pos = e;
            if ((!sh_in_more(io)))
                break;
        }
        if ((line->n && (line->p[(line->n - 1u)] == '\r')))
            line->p[(--line->n)] = 0;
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

// ~・ドライブ・/・相対のパスを X:/... の形に（まだ畳まない）。
// ドライブで始まらなければ false
static bool res_absolute(const char *path, char *tmp, size_t n) {
    const char *home = sh_getvar("home");
    if ((!home))
        home = "S:/";
    if (((path[0] == '~') && ((path[1] == 0) || (path[1] == '/'))))
        snprintf(tmp, n, "%s/%s", home, (path[1] ? (path + 2) : ""));
    else if ((path[0] && (path[1] == ':')))
        snprintf(tmp, n, "%c:/%s", upc(path[0]),
                 ((path[2] == '/') ? (path + 3) : (path + 2)));
    else if ((path[0] == '/'))
        snprintf(tmp, n, "%c:%s", cwd[0], path);
    else
        snprintf(tmp, n, "%s/%s", cwd, path);
    // 【2026-12-05、監査 M2-7】$home が空などでドライブで始まらないと、
    // 呼び手の tmp + 2 が終わりを越えた
    return ((tmp[0] && (tmp[1] == ':')));
}

// 畳んだ区切りの並びを X:/a/b の形で書く。入らなければ false
static bool res_join(char drive, const char segs[][SH_PATH / 2], unsigned ns,
                     char *out, unsigned max) {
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

bool sh_resolve(const char *path, char *out, unsigned max) {
    char tmp[SH_PATH * 2];
    if ((!res_absolute(path, tmp, sizeof tmp)))
        return false;
    // 正規化: X:/a/b（. と .. を畳む）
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
        if ((((L == 2) && (p[0] == '.')) && (p[1] == '.'))) {
            if (ns)
                ns--;
        } else if (((L != 1) || (p[0] != '.'))) {
            if (((ns >= 32u) || (L >= sizeof segs[0])))
                return false;
            memcpy(segs[ns], p, L);
            segs[ns][L] = 0;
            ns++;
        }
        p = e;
    }
    return res_join(upc(tmp[0]), segs, ns, out, max);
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

typedef struct {
    const char *prefix;
    size_t len;
    sh_name_fn fn;
    void *user;
} path_cmp_t;

static void path_cmp_cb(const char *name, bool is_dir, void *user) {
    const path_cmp_t *c = user;
    if (is_dir || !name)
        return;
    const size_t nlen = strlen(name);
    if (nlen <= 4u)
        return;
    // .sgx の拡張子を外したコマンド名で補完候補にする
    const char *ext = name + (nlen - 4u);
    if (!((ext[0] == '.') &&
          ((ext[1] == 's') || (ext[1] == 'S')) &&
          ((ext[2] == 'g') || (ext[2] == 'G')) &&
          ((ext[3] == 'x') || (ext[3] == 'X'))))
        return;
    const size_t base_len = nlen - 4u;
    if (base_len < c->len || base_len >= 64u)
        return;
    char cmd[64];
    memcpy(cmd, name, base_len);
    cmd[base_len] = '\0';
    if (!strncmp(cmd, c->prefix, c->len))
        c->fn(cmd, false, c->user);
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
    // PATH 上の .sgx 外部コマンド（S:/bin, S:/sbin, A:/bin 等）も補完候補に含める
    const char *path = sh_getenv("PATH");
    if (!path || !path[0])
        path = "S:/bin;S:/sbin;A:/bin";
    path_cmp_t pc = {prefix, L, fn, user};
    const char *p = path;
    while (*p) {
        const char *q = p;
        while (*q && *q != ';')
            q++;
        const size_t dl = (size_t)(q - p);
        if (dl > 0u && dl < SH_PATH) {
            char dir[SH_PATH];
            memcpy(dir, p, dl);
            dir[dl] = '\0';
            (void)sh_list_dir(dir, path_cmp_cb, (&pc));
        }
        p = (*q ? (q + 1) : q);
    }
}

// ---- ワイルドカード ----
static char lowc(char c) {
    return ((((c >= 'A') && (c <= 'Z')) ? (char)(c + 32) : c));
}
// [...] の組に字 c が入るか。p は [ の位置。入れば ] の次、
// 入らない・閉じていなければ NULL
static const char *wild_class(const char *p, char c) {
    const char *q = ((p + 1));
    bool neg = false, ok = false;
    if ((((*q) == '!') || ((*q) == '^'))) {
        neg = true;
        q++;
    }
    while (((*q) && ((*q) != ']'))) {
        if ((((q[1] == '-') && q[2]) && (q[2] != ']'))) {
            if (((lowc(c) >= lowc(q[0])) && (lowc(c) <= lowc(q[2]))))
                ok = true;
            q += 3;
        } else {
            if ((lowc((*q)) == lowc(c)))
                ok = true;
            q++;
        }
    }
    if ((((*q) != ']') || (ok == neg)))
        return NULL;
    return ((q + 1));
}

// * の後ろ: 見本の残りがどこかから当たるか
static bool wild_star(const char *p, const char *s) {
    while (((*p) == '*'))
        p++;
    if ((!(*p)))
        return true;
    for (; (*s); (s++))
        if (sh_wild_match(p, s))
            return true;
    return false;
}

bool sh_wild_match(const char *p, const char *s) {
    while ((*p)) {
        if (((*p) == '*'))
            return wild_star(p, s);
        if ((!(*s)))
            return false;
        if ((((*p) == '\\') && p[1])) {
            // 引用された * ? [ \（seg_pattern が付ける）
            if ((lowc(p[1]) != lowc((*s))))
                return false;
            p += 2;
        } else if (((*p) == '?'))
            p++;
        else if (((*p) == '[')) {
            p = wild_class(p, (*s));
            if ((!p))
                return false;
        } else {
            if ((lowc((*p)) != lowc((*s))))
                return false;
            p++;
        }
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

// 区切りの記号（長い形を先に。( と ) だけは字も持つ）
static const struct {
    const char *s;
    uint8_t len;
    int type;
} lex_ops[] = {
    {"||", 2, T_OR},      {"|&", 2, T_PIPE_ERR},  {"|", 1, T_PIPE},
    {"&&", 2, T_AND},     {"&", 1, T_BG},         {">>&", 3, T_GTGTERR},
    {">>", 2, T_GTGT},    {">&", 2, T_GTERR},     {">", 1, T_GT},
    {"<", 1, T_LT},       {"(", 1, T_LP},         {")", 1, T_RP},
    {";", 1, T_SEMI},
};

// p の区切りの記号を 1 つ足し、その長さを返す（is_meta の字なので必ず当たる）
static unsigned lex_op(const char *p, toks_t *k) {
    for (unsigned i = 0; (i < (sizeof lex_ops / sizeof lex_ops[0])); (i++)) {
        const unsigned L = lex_ops[i].len;
        if ((!strncmp(p, lex_ops[i].s, L))) {
            const int ty = lex_ops[i].type;
            const bool keep = (((ty == T_LP) || (ty == T_RP)));
            toks_add(k, ty, (keep ? lex_ops[i].s : NULL), (keep ? 1u : 0u));
            return L;
        }
    }
    return 1;
}

// 引用の中の 1 字を進める（閉じれば *q を 0 に。"..." の中の \ は次の字ごと）
static const char *lex_in_quote(const char *p, char *q) {
    if (((*p) == (*q)))
        *q = 0;
    else if (((((*p) == '\\') && ((*q) == '"')) && p[1]))
        p++;
    return ((p + 1));
}

// 語の終わり（引用の中の空白・記号は語のうち）。閉じない引用は誤り
static const char *lex_word_end(const char *p) {
    char q = 0;
    while ((*p)) {
        if (q)
            p = lex_in_quote(p, (&q));
        else if ((((*p) == '\\') && p[1]))
            p += 2;
        else if (((((*p) == '\'') || ((*p) == '"')) || ((*p) == '`')))
            q = (*(p++));
        else if (((((*p) == ' ') || ((*p) == '\t')) || is_meta((*p))))
            break;
        else
            p++;
    }
    if (q)
        sh_err("Unmatched %c.", q);
    return p;
}

// 語の頭の 2> / 2>>（拡張）。読んだら長さ、ほかは 0。s は行の頭
static int lex_err_redirect(const char *p, const char *s, toks_t *k) {
    if (((p[0] != '2') || (p[1] != '>')))
        return 0;
    if ((((p != s) && (p[-1] != ' ')) && (p[-1] != '\t')))
        return 0;
    const bool app = ((p[2] == '>'));
    toks_add(k, (app ? T_ERR_GTGT : T_ERR_GT), NULL, 0);
    return ((app ? 3 : 2));
}

static const char *lex_skip_ws(const char *p) {
    while ((((((*p) == ' ') || ((*p) == '\t')) || ((*p) == '\r')) ||
            ((*p) == '\n')))
        p++;
    return p;
}

static void lex(const char *s, toks_t *k) {
    const char *p = s;
    for (;;) {
        p = lex_skip_ws(p);
        if (((!(*p)) || ((*p) == '#')))
            break; // # から行の残りはコメント
        const int er = lex_err_redirect(p, s, k);
        if (er) {
            p += er;
            continue;
        }
        if (is_meta((*p))) {
            p += lex_op(p, k);
            continue;
        }
        const char *st = p;
        p = lex_word_end(p);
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

// 頭の S:/・S:・/ を root に写し、段を読み始める位置を返す
static uint32_t gx_root(const char *s, uint32_t n, words_t *cur) {
    sbuf_t root = {0};
    uint32_t start = 0;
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
    words_add(cur, sb_str((&root)), root.n);
    sb_free((&root)); // 写したので返す（返し忘れていた。監査 M2-8）
    return start;
}

// dir と名前をつないで v に足す
static void gx_add_joined(words_t *v, const char *dir, const char *name,
                          size_t n) {
    sbuf_t t = {0};
    path_join((&t), dir, name, n);
    words_add(v, sb_str((&t)), t.n);
    sb_free((&t));
}

// 見本 pat に当たる名前を、cur の各フォルダの中から next へ。
// 最後の段でなければフォルダだけ
static void gx_match_seg(const char *s, const words_t *cur, const char *pat,
                         bool last, words_t *next) {
    for (int k = 0; (k < cur->n); (k++)) {
        char abs[SH_PATH];
        if ((!sh_resolve((cur->v[k][0] ? cur->v[k] : "."), abs, sizeof abs)))
            sh_err("%s: bad path", s);
        gx_t gx = {.pat = pat};
        sh_list_dir(abs, sh_glob_collect, (&gx));
        for (int m = 0; (m < gx.names.n); (m++))
            if ((last || gx.isdir[m]))
                gx_add_joined(next, cur->v[k], gx.names.v[m],
                              strlen(gx.names.v[m]));
        words_free((&gx.names));
        sh_free(gx.isdir);
    }
}

// 段 s[i, i+len) を cur の各パスの後ろへ広げた並びを返す
static words_t gx_step(const char *s, const char *q, uint32_t i, uint32_t len,
                       bool last, const words_t *cur) {
    words_t next = {0};
    if ((!seg_has_glob((s + i), (q + i), len))) {
        // ワイルドカードの無い段はそのままつなぐ
        for (int k = 0; (k < cur->n); (k++))
            gx_add_joined((&next), cur->v[k], (s + i), len);
        return next;
    }
    sbuf_t pat = {0};
    seg_pattern((s + i), (q + i), len, (&pat));
    gx_match_seg(s, cur, sb_str((&pat)), last, (&next));
    sb_free((&pat));
    return next;
}

// 末尾の / を戻す（無いものだけ）
static void gx_trailing_slash(words_t *cur) {
    for (int k = 0; (k < cur->n); (k++)) {
        const size_t L = strlen(cur->v[k]);
        if (((L) && (cur->v[k][(L - 1u)] == '/')))
            continue;
        sbuf_t t = {0};
        sb_adds((&t), cur->v[k]);
        sb_addc((&t), '/');
        sh_free(cur->v[k]);
        cur->v[k] = sh_strdup(sb_str((&t)));
        sb_free((&t));
    }
}

// パスの途中のフォルダにもワイルドカードを広げる（2026-11-02）。前は最後の部分だけだった。
// 表示は打ったとおり（S:/...・/...・相対）にし、一覧に出すフォルダは sh_resolve で絶対にする。
static void glob_expand(const char *s, const char *q, uint32_t n,
                        words_t *out) {
    words_t cur = {0};
    const uint32_t start = gx_root(s, n, (&cur));
    uint32_t end = n;
    while (((end > start) && (s[(end - 1u)] == '/')))
        end--;
    const bool trailing = ((end < n));
    for (uint32_t i = start; ((i < end) && (cur.n > 0));) {
        uint32_t j = i;
        while (((j < end) && (s[j] != '/')))
            j++;
        if ((j > i)) {
            // 末尾が / なら最後の段もフォルダだけ（csh の */。前はファイルにも
            // 当たり、m.txt/ のように出した）
            words_t next =
                gx_step(s, q, i, (j - i), ((j >= end) && (!trailing)), (&cur));
            words_free((&cur));
            cur = next;
        }
        i = ((j + 1u));
    }
    if ((cur.n == 0)) {
        words_free((&cur));
        sh_err("%s: No match.", s);
    }
    if (trailing)
        gx_trailing_slash((&cur));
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
    for (uint32_t i = 0; (i < w->b.n); (i++)) {
        if (q[i] != '0')
            continue;
        if ((s[i] == '*') || (s[i] == '?')) {
            glob = true;
            break;
        }
        if (s[i] == '[') {
            // 閉じ ']' がある場合だけ文字クラスグロブとして展開（単独の '[' コマンドを壊さない）
            for (uint32_t j = (i + 1u); (j < w->b.n); (j++)) {
                if ((q[j] == '0') && (s[j] == ']')) {
                    glob = true;
                    break;
                }
            }
            if (glob)
                break;
        }
    }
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

// 名前の本体（1 字の $ ? < と、後ろに名前の字が続かない数字 1 字も）。
// 長さを返す
static unsigned var_name_body(const char **pp, char *name, unsigned cap) {
    const char *p = (*pp);
    unsigned n = 0;
    if ((((((*p) == '$') || ((*p) == '?')) || ((*p) == '<')) ||
         ((((*p) >= '0') && ((*p) <= '9')) && (!name_char(p[1])))))
        name[(n++)] = (*(p++));
    else
        while ((name_char((*p)) && (n < (cap - 1u))))
            name[(n++)] = (*(p++));
    name[n] = 0;
    *pp = p;
    return n;
}

// $ の後ろの名前を読む（$#name・$?name・${name}・$$ $? $< $0〜$9 も）。
// 名前の長さを返し、p は名前（と } ）の後ろへ進める
static unsigned var_name(const char **pp, char *name, unsigned cap, bool *count,
                         bool *test) {
    const char *p = (*pp);
    if (((*p) == '#')) {
        *count = true;
        p++;
    } else if ((((*p) == '?') && (name_char(p[1]) || (p[1] == '{')))) {
        *test = true;
        p++;
    }
    const bool brace = (((*p) == '{'));
    if (brace)
        p++;
    const unsigned n = var_name_body((&p), name, cap);
    if (brace) {
        if (((*p) != '}'))
            sh_err("Missing }.");
        p++;
    }
    *pp = p;
    return n;
}

// 特別な名前（$$・$? と $status（同じ名前の変数が無いとき）・$<）。
// 受けたら true
static bool var_special(const char *name, bool count, bool test, words_t *v) {
    if ((!strcmp(name, "$"))) {
        words_add(v, "1", 1);
        return true;
    }
    if ((((((!strcmp(name, "?")) || (!strcmp(name, "status"))) && (!test)) &&
          (!count)) &&
         (!find_var(name)))) {
        char t[32];
        snprintf(t, sizeof t, "%d", sh_status);
        words_add(v, t, strlen(t));
        return true;
    }
    if ((!strcmp(name, "<"))) { // $<: 1 行読む
        char b[1024];
        const int k = edit_line("", b, sizeof b, false);
        words_add(v, b, ((k > 0) ? (size_t)k : 0u));
        return true;
    }
    return false;
}

// 添え字の数。int に入らない数は int の端に寄せる（以前は (int) で切り捨てて
// $x[4294967297] が $x[1] になった。2026-12-13）
static int sub_num(const char *s) {
    const long long v = strtoll(s, NULL, 10);
    return (((v > INT_MAX) ? INT_MAX : ((v < INT_MIN) ? INT_MIN : (int)v)));
}

// $name[n] / [n-m] / [n-] / [-m] / [*]。p は [ の位置。
// lo・hi に 1 から数えた範囲
static const char *var_subscript(const char *p, const char *name, int nw,
                                 int *lo, int *hi) {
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
        *lo = ((idx[0] ? sub_num(idx) : 1));
        *hi = ((dash[1] ? sub_num((dash + 1)) : nw));
    } else if ((!strcmp(idx, "*"))) {
        *lo = 1;
        *hi = nw;
    } else
        *lo = (((*hi) = sub_num(idx)));
    if ((((*lo) < 1) || ((*hi) > nw)))
        sh_err("%s: Subscript out of range.", name);
    return p;
}

// $... を読む。p は '$' の次。値の語の並びを v に（引用の中なら 1 つにつなぐのは呼び手）
static const char *expand_var(const char *p, words_t *v) {
    char name[64];
    bool count = false, test = false;
    if ((!var_name((&p), name, sizeof name, (&count), (&test)))) {
        words_add(v, "$", 1);
        return p;
    }
    if (var_special(name, count, test, v))
        return p;
    var_t *x = find_var(name);
    const char *env = ((x ? NULL : sh_getenv(name)));
    if (test) {
        words_add(v, ((x || env) ? "1" : "0"), 1);
        return p;
    }
    if (((!x) && (!env)))
        sh_err("%s: Undefined variable.", name);
    const int nw = ((x ? x->n : 1));
    if (count) {
        char t[32];
        snprintf(t, sizeof t, "%d", nw);
        words_add(v, t, strlen(t));
        return p;
    }
    int lo = 1, hi = nw;
    if (((*p) == '['))
        p = var_subscript(p, name, nw, (&lo), (&hi));
    if (x) {
        for (int i = lo; (i <= hi); (i++))
            words_add(v, x->v[(i - 1)], strlen(x->v[(i - 1)]));
    } else
        words_add(v, env, strlen(env));
    return p;
}

// 語を展開している途中の状態
typedef struct {
    wbuild_t w;
    bool any_quote;
    char q; // いまの引用（0・'\''・'"'）
    words_t *out;
} xw_t;

// いまの語を終えて次の語を始める
static void xw_break(xw_t *x) {
    finish_word((&x->w), x->out, x->any_quote);
    memset((&x->w), 0, sizeof x->w);
    x->any_quote = false;
}

// \ の後ろの字 n をそのまま取るか（引用の外は何でも、
// "..." の中は " \ $ ` だけ）
static bool xw_escaped(char q, char n) {
    if ((q != '"'))
        return ((n != 0));
    return (((((n == '"') || (n == '\\')) || (n == '$')) || (n == '`')));
}

// 引用と \ の字。受けたら後ろを返し、ほかは NULL
static const char *xw_quote(xw_t *x, const char *p) {
    const char c = (*p);
    if ((x->q == '\'')) {
        if ((c == '\''))
            x->q = 0;
        else
            wb_addc((&x->w), c, true);
        return ((p + 1));
    }
    if (((c == '\\') && xw_escaped(x->q, p[1]))) {
        wb_addc((&x->w), p[1], true);
        return ((p + 2));
    }
    if (((c == '\'') && (!x->q))) {
        x->q = '\'';
        x->any_quote = true;
        return ((p + 1));
    }
    if ((c == '"')) {
        x->q = ((x->q ? 0 : '"'));
        x->any_quote = true;
        return ((p + 1));
    }
    return NULL;
}

// $...。値の語は引用の中なら空白でつなぎ、外なら別の語に。p は $ の位置
static const char *xw_var(xw_t *x, const char *p) {
    words_t v = {0};
    p = expand_var((p + 1), (&v));
    for (int i = 0; (i < v.n); (i++)) {
        if (i) {
            if (x->q)
                wb_addc((&x->w), ' ', true);
            else
                xw_break(x);
        }
        // 変数の値の中のワイルドカードは広げない（csh は広げるが、名前に *
        // のあるファイルを避ける）
        wb_adds((&x->w), v.v[i], true);
    }
    words_free((&v));
    return p;
}

// `cmd` の出力を足す。終わりの改行は落とす。引用の外なら空白・改行で語に分ける
static void xw_add_output(xw_t *x, const char *s) {
    if (x->q) {
        for (; (*s); (s++))
            wb_addc((&x->w), ((((*s) == '\n') || ((*s) == '\r')) ? ' ' : (*s)),
                    true);
        return;
    }
    bool in_word = ((x->w.b.n > 0));
    for (; (*s); (s++)) {
        if ((((((*s) == ' ') || ((*s) == '\t')) || ((*s) == '\n')) ||
             ((*s) == '\r'))) {
            if (in_word) {
                xw_break(x);
                in_word = false;
            }
        } else {
            wb_addc((&x->w), (*s), true);
            in_word = true;
        }
    }
}

// `cmd`。p は ` の位置、返すのは閉じの ` の後ろ
static const char *xw_backquote(xw_t *x, const char *p) {
    const char *e = strchr((p + 1), '`');
    if ((!e))
        sh_err("Unmatched `.");
    char *cmd = sh_strndup((p + 1), (size_t)((e - p) - 1));
    sbuf_t o = {0};
    run_capture(cmd, (&o));
    sh_free(cmd);
    while ((o.n && ((o.p[(o.n - 1u)] == '\n') || (o.p[(o.n - 1u)] == '\r'))))
        o.p[(--o.n)] = 0;
    xw_add_output(x, sb_str((&o)));
    sb_free((&o));
    return ((e + 1));
}

static void expand_word(const char *raw, words_t *out) {
    xw_t x = {0};
    x.out = out;
    const char *p = raw;
    if (((p[0] == '~') && ((p[1] == 0) || (p[1] == '/')))) {
        const char *h = sh_getvar("home");
        wb_adds((&x.w), (h ? h : "S:/"), true);
        if ((((p[1] == '/') && x.w.b.n) && (x.w.b.p[(x.w.b.n - 1u)] == '/')))
            p++;
        p++;
    }
    while ((*p)) {
        const char *n = xw_quote((&x), p);
        if (n)
            p = n;
        else if (((((*p) == '$') && p[1]) && (p[1] != ' ')))
            p = xw_var((&x), p);
        else if (((*p) == '`'))
            p = xw_backquote((&x), p);
        else {
            wb_addc((&x.w), (*p), (x.q != 0));
            p++;
        }
    }
    finish_word((&x.w), out, x.any_quote);
}

// switch の値と case の見本用: 引用符を外し、$var を広げる。ファイル名のワイルドカードは広げない
// （case の * は見本のまま残す）。2026-11-02。
// 引用と \ の字を b へ。受けたら後ろを返し、ほかは NULL
static const char *nq_quote(const char *p, char *q, sbuf_t *b) {
    const char c = (*p);
    if (((*q) == '\'')) {
        if ((c == '\''))
            *q = 0;
        else
            sb_addc(b, c);
        return ((p + 1));
    }
    if ((((c == '\\') && ((*q) != '"')) && p[1])) {
        sb_addc(b, p[1]);
        return ((p + 2));
    }
    if (((((c == '\\') && ((*q) == '"')) && p[1]) && strchr("\"\\$`", p[1]))) {
        sb_addc(b, p[1]);
        return ((p + 2));
    }
    if (((c == '\'') && (!(*q)))) {
        *q = '\'';
        return ((p + 1));
    }
    if ((c == '"')) {
        *q = (((*q) ? 0 : '"'));
        return ((p + 1));
    }
    return NULL;
}

static char *expand_word_noglob(const char *raw) {
    sbuf_t b = {0};
    char q = 0;
    for (const char *p = raw; (*p);) {
        const char *n = nq_quote(p, (&q), (&b));
        if (n) {
            p = n;
            continue;
        }
        if (((((*p) == '$') && p[1]) && (p[1] != ' '))) {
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
        sb_addc((&b), (*p));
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
        ((((((!strcmp(e, "rb")) || (!strcmp(e, "mrb"))) ||
            (!strcmp(e, "py"))) ||
           (!strcmp(e, "bas"))) ||
          (!strcmp(e, "sgb"))) ||
         (!strcmp(e, "com")) ||
         (!strcmp(e, "68k")) ||
         (!strcmp(e, "x"))));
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
    return (
        (ext_eq_ci(dot, ".sh") || ext_eq_ci(dot, ".sgsh")) ||
        ext_eq_ci(
            dot,
            ".csh")); // .CSH もシェルスクリプト（ファイラーの A:/crossbench の台本。2026-12-17）
}
static bool find_in_dir(const char *dir, const char *name, char *abs,
                        unsigned max) {
    static const char *const exts[] = {"",     ".sh", ".sgsh", ".csh", ".sgx", ".rb",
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
             find_in_dir("S:/sbin", name, abs, max)) ||
            find_in_dir("A:/bin", name, abs, max));
}

// パスで書いた名前か（/ か \ を含む・X: で始まる）
static bool is_path_name(const char *n) {
    return (((strchr(n, '/') || strchr(n, '\\')) || (n[0] && (n[1] == ':'))));
}

// 名前がフォルダでないファイルなら、絶対のパスを abs に
static bool resolve_file(const char *n, char *abs) {
    sgx_stat_t st;
    return (((sh_resolve(n, abs, SH_PATH) && sh_stat(abs, (&st))) &&
             (!st.is_dir)));
}

static int run_argv(int argc, char **argv, io_t *io) {
    if ((argc == 0))
        return 0;
    // ドライブ切り替え（A: / B: / S: など）
    if (argc == 1 && argv[0][0] && argv[0][1] == ':' && argv[0][2] == '\0') {
        const char c = upc(argv[0][0]);
        if (c >= 'A' && c <= 'Z') {
            char old[SH_PATH];
            snprintf(old, sizeof old, "%s", sh_cwd());
            char drv[4] = {c, ':', '/', '\0'};
            if (!sh_chdir(drv)) {
                io_eprintf(io, "%c:: drive not ready\n", c);
                return 1;
            }
            sh_setvar1("owd", old);
            return 0;
        }
    }
    const sh_cmd_t *c = sh_find_cmd(argv[0]);
    if (c)
        return c->fn(argc, argv, io);
    char abs[SH_PATH];
    bool sgx = false;
    const bool found = ((is_path_name(argv[0]) ? resolve_file(argv[0], abs)
                                               : sh_find_path(argv[0], abs,
                                                              sizeof abs)));
    if (found) {
        if (shell_script_name(abs))
            return sh_source(abs, io);
        if (lang_file_name(abs, (&sgx)))
            return sh_child_run(abs, argc, argv, io);
        io_eprintf(io, "%s: cannot execute\n", argv[0]);
        return 1;
    }
    if ((lang_file_name(argv[0], (&sgx)) && resolve_file(argv[0], abs)))
        return sh_child_run(abs, argc, argv, io);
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
    int se = 0;
    if (sh_spill_end(b, append, (&se))) {
        if (se)
            io_eprintf(io, "%s: %s.\n", abs, sh_strerror(se));
        return;
    }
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

// 別名の中の !* !^ !$ !:N を引数に置き換える。p は ! の位置、
// 返すのは読んだ最後の字の位置
static const char *alias_ref(const char *p, const cmd_t *c, sbuf_t *t) {
    if ((p[1] == '*')) {
        for (int i = 1; (i < c->raw.n); (i++)) {
            if ((i > 1))
                sb_addc(t, ' ');
            sb_adds(t, c->raw.v[i]);
        }
        return ((p + 1));
    }
    if ((p[1] == '^')) {
        if ((c->raw.n > 1))
            sb_adds(t, c->raw.v[1]);
        return ((p + 1));
    }
    if ((p[1] == '$')) {
        if ((c->raw.n > 1))
            sb_adds(t, c->raw.v[(c->raw.n - 1)]);
        return ((p + 1));
    }
    // 【2026-12-05、監査 M2-2】!:N の N は 0 以上で数字があるときだけ
    // （負の数で前を読み、末尾の「!:」で終わりの 0 を飛び越えていた）
    if (((p[2] < '0') || (p[2] > '9'))) {
        sb_addc(t, '!');
        sb_addc(t, ':');
        return ((p + 1));
    }
    const long n = strtol((p + 2), NULL, 10);
    if (((n >= 0) && (n < (long)c->raw.n)))
        sb_adds(t, c->raw.v[n]);
    p += 2;
    while (((p[1] >= '0') && (p[1] <= '9')))
        p++;
    return p;
}

// 別名: コマンドの頭の語が別名なら、その語の並びを別名の字句に置き換えた
// 行を作り直して走らせる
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
        if (((p[0] == '!') && (p[1] && strchr("*^$:", p[1])))) {
            used = true;
            p = alias_ref(p, c, (&t));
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

static bool tok_is_redirect(int ty) {
    return ((((((((ty == T_GT) || (ty == T_GTGT)) || (ty == T_GTERR)) ||
                (ty == T_GTGTERR)) ||
               (ty == T_LT)) ||
              (ty == T_ERR_GT)) ||
             (ty == T_ERR_GTGT)));
}

// リダイレクト 1 つ（記号 ty と後ろの語 w）を c に入れる
static void cmd_redirect(cmd_t *c, int ty, const char *w) {
    switch (ty) {
    case T_LT:
        sh_free(c->in_file);
        expand_redirect(w, (&c->in_file));
        break;
    case T_ERR_GT:
    case T_ERR_GTGT:
        sh_free(c->err_file);
        expand_redirect(w, (&c->err_file));
        c->err_append = ((ty == T_ERR_GTGT));
        break;
    default:
        sh_free(c->out_file);
        expand_redirect(w, (&c->out_file));
        c->out_append = (((ty == T_GTGT) || (ty == T_GTGTERR)));
        c->out_err = (((ty == T_GTERR) || (ty == T_GTGTERR)));
        break;
    }
}

static void parse_cmd(toks_t *k, int *i, int b, cmd_t *c) {
    while (((*i) < b)) {
        const tok_t *t = (&k->t[(*i)]);
        if ((((t->type == T_WORD) || (t->type == T_LP)) || (t->type == T_RP))) {
            words_add((&c->raw), t->s, strlen(t->s));
            (*i)++;
            continue;
        }
        if ((!tok_is_redirect(t->type)))
            break;
        if (((((*i) + 1) >= b) || (k->t[((*i) + 1)].type != T_WORD)))
            sh_err("Missing name for redirect.");
        cmd_redirect(c, t->type, k->t[((*i) + 1)].s);
        *i += 2;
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
    if ((!strcmp(e, "com")))
        return 8u;
    if (((!strcmp(e, "68k")) || (!strcmp(e, "x"))))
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

// 流す道で走らせてよい言語のファイルか（mruby の .rb・.mrb 以外、Python）。
// 絶対のパスを abs に
static bool sp_streamable(const char *name, char *abs) {
    sgx_stat_t st;
    if (((((!sh_resolve(name, abs, SH_PATH)) || (!sh_stat(abs, (&st)))) ||
          st.is_dir) ||
         (st.size > (1024u * 1024u))))
        return false;
    const unsigned bit = stream_lang_bit(abs);
    // BASIC / SGX / .mrb は溜める道へ（大文字の .MRB も。監査・低）
    return (((bit == 1u) || ((bit == 2u) && (!ext_is_ci(abs, ".mrb")))));
}

// 引数の語の頭（run なら次）を言語のファイルとして読めるなら、その位置
static int sp_start(const words_t *w) {
    if ((w->n < 1))
        return -1;
    int start = 0;
    if ((!strcmp(w->v[0], "run")))
        start = 1;
    else {
        bool sgx;
        if ((!lang_file_name(w->v[0], (&sgx))))
            return -1;
    }
    return (((w->n <= start) ? -1 : start));
}

// 1 段を流す道の形にする。だめなら false（keep に渡したものは呼び手が返す）
static bool sp_stage(const cmd_t *cm, sh_pipe_cmd_t *pc, words_t *keep) {
    if ((((cm->in_file || cm->out_file) || cm->err_file) || cm->pipe_err))
        return false;
    if ((cm->raw.n && sh_alias_get(cm->raw.v[0])))
        return false;
    words_t w = {0};
    for (int j = 0; (j < cm->raw.n); (j++))
        expand_word(cm->raw.v[j], (&w));
    const int start = sp_start((&w));
    char abs[SH_PATH];
    // ソースは段を始める前に読む。段を同時に走らせると S: の読み出しが
    // 重なるため（2026-11-03）
    char *txt = NULL;
    uint32_t tlen = 0;
    if ((((start < 0) || (!sp_streamable(w.v[start], abs))) ||
         sh_read_file(abs, (&txt), (&tlen)))) {
        words_free((&w));
        return false;
    }
    *keep = w;
    pc->path = sh_strdup(abs);
    pc->argc = ((w.n - start));
    pc->argv = (&keep->v[start]); // w の並びはヒープ（keep に写した）
    pc->text = txt;
    pc->text_len = tlen;
    if ((!pc->path)) { // 二重解放を避ける
        sh_free(txt);
        pc->text = NULL;
        return false;
    }
    return true;
}

// 段の 0..n-1 に取ったものを返す
static void sp_free(sh_pipe_cmd_t *pc, words_t *keep, int n) {
    for (int i = 0; (i < n); (i++)) {
        sh_free((char *)pc[i].path);
        sh_free((char *)pc[i].text);
        words_free((&keep[i]));
    }
}

static bool stream_pipeline(cmd_t *cmds, int nc, io_t *io, int *status) {
    if (((nc < 2) || (nc > 5)))
        return false;
    sh_pipe_cmd_t pc[5];
    words_t keep[5];
    memset(pc, 0, sizeof pc);
    memset(keep, 0, sizeof keep);
    for (int n = 0; (n < nc); (n++)) {
        if ((!sp_stage((&cmds[n]), (&pc[n]), (&keep[n])))) {
            sp_free(pc, keep, (n + 1));
            return false;
        }
    }
    bool finished = false;
    *status = sh_child_pipeline_run(pc, nc, io, (&finished));
    // 段が残っている（時間切れ）ときは、その段がまだ読んでいるソース・引数を
    // 解放しない。シェルの PSRAM の塊は、シェルが終わるときにファームが
    // まとめて返す。
    if (finished)
        sp_free(pc, keep, nc);
    return true;
}

// トークンの a..b を | / |& で区切ってコマンドの並びに。数を返す
static int pl_parse(toks_t *k, int a, int b, cmd_t *cmds) {
    int nc = 0;
    int i = a;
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
    return nc;
}

// 別名で置き換えた行にリダイレクトを戻す。text は返して新しい行を返す
static char *pl_with_redirects(const cmd_t *cm, char *text) {
    if ((((!cm->in_file) && (!cm->out_file)) && (!cm->err_file)))
        return text;
    sbuf_t t = {0};
    sb_adds((&t), text);
    if (cm->in_file) {
        sb_adds((&t), " < '");
        sb_adds((&t), cm->in_file);
        sb_adds((&t), "'");
    }
    if (cm->out_file) {
        sb_adds((&t), (cm->out_append ? " >>" : " >"));
        if (cm->out_err)
            sb_adds((&t), "&");
        sb_adds((&t), " '");
        sb_adds((&t), cm->out_file);
        sb_adds((&t), "'");
    }
    if (cm->err_file) {
        sb_adds((&t), (cm->err_append ? " 2>> '" : " 2> '"));
        sb_adds((&t), cm->err_file);
        sb_adds((&t), "'");
    }
    sh_free(text);
    char *r = sh_strdup(sb_str((&t)));
    sb_free((&t));
    return r;
}

// 1 つだけのコマンドの別名は行ごと作り直して走らせる。走らせたら true
static bool pl_alias_line(cmd_t *cm, io_t *io, int *st) {
    char *text = NULL;
    if (((depth >= 16) || (!alias_expand(cm, (&text)))))
        return false;
    text = pl_with_redirects(cm, text);
    cmd_free(cm);
    depth++;
    *st = sh_run_text(text, io);
    depth--;
    sh_free(text);
    return true;
}

// パイプの中の別名: 語を置き換える（; や | を含む別名は使えない）
static void pl_alias_words(cmd_t *cm) {
    char *text = NULL;
    if (((!cm->raw.n) || (!sh_alias_get(cm->raw.v[0]))))
        return;
    if ((!alias_expand(cm, (&text))))
        return;
    toks_t kk = {0};
    lex(text, (&kk));
    words_free((&cm->raw));
    for (int j = 0; (j < kk.n); (j++))
        if (kk.t[j].s)
            words_add((&cm->raw), kk.t[j].s, strlen(kk.t[j].s));
    toks_free((&kk));
    sh_free(text);
}

// コマンドの入力を選ぶ（< のファイル・前の段の出力・呼び手の入力）。
// ファイルが読めなければ知らせて false。読んだ中身は *data（呼び手が返す）
static bool pl_input(const cmd_t *cm, io_t *io, sbuf_t *pipebuf,
                     bool have_pipe, io_t *sub, char **data) {
    if (cm->in_file) {
        uint32_t L;
        const int e = sh_read_file(cm->in_file, data, (&L));
        if (e) {
            io_eprintf(io, "%s: %s.\n", cm->in_file, sh_strerror(e));
            return false;
        }
        sub->in = (*data);
        sub->in_n = L;
    } else if (have_pipe) {
        sh_in_pipe(sub, pipebuf);
    } else {
        sub->in = ((io->in ? (io->in + io->in_pos) : NULL));
        sub->in_n = ((io->in ? (io->in_n - io->in_pos) : 0));
        sub->in_more = io->in_more; // 窓は自分のものを取る（呼び手の窓を壊さない）
        sub->in_part = io->in_part;
    }
    return true;
}

// コマンドの出力をファイルへ書き、パイプの次の段へ渡す
static void pl_output(const cmd_t *cm, sbuf_t *outb, sbuf_t *errb,
                      bool to_pipe, sbuf_t *pipebuf, bool *have_pipe,
                      io_t *io) {
    if (cm->err_file) {
        write_redirect(cm->err_file, errb, cm->err_append, io);
        sb_free(errb);
    }
    if (cm->out_file) {
        write_redirect(cm->out_file, outb, cm->out_append, io);
        sb_free(outb);
        if (to_pipe) {
            sb_free(pipebuf);
            *have_pipe = true;
        }
    } else if (to_pipe) {
        sb_free(pipebuf);
        *pipebuf = (*outb);
        *have_pipe = true;
    }
}

// パイプの 1 段を走らせる。< のファイルが読めなければ *stop を立てて 1
static int pl_run_one(cmd_t *cm, bool to_pipe, io_t *io, sbuf_t *pipebuf,
                      bool *have_pipe, bool *stop) {
    words_t argv = {0};
    for (int j = 0; (j < cm->raw.n); (j++))
        expand_word(cm->raw.v[j], (&argv));
    io_t sub = {0};
    sub.out_cb = io->out_cb;
    sub.out_user = io->out_user;
    char *infile_data = NULL;
    if ((!pl_input(cm, io, pipebuf, (*have_pipe), (&sub), (&infile_data)))) {
        words_free((&argv));
        *stop = true;
        return 1;
    }
    sbuf_t outb = {0}, errb = {0};
    if (cm->out_file)
        sh_spill_begin((&outb), cm->out_file);
    else if (to_pipe)
        sh_spill_begin_pipe((&outb));
    if (cm->err_file)
        sh_spill_begin((&errb), cm->err_file);
    sub.out = (((to_pipe || cm->out_file) ? (&outb) : io->out));
    sub.err = ((cm->err_file ? (&errb)
                             : (((to_pipe && cm->pipe_err) ||
                                 (cm->out_file && cm->out_err))
                                    ? (&outb)
                                    : io->err)));
    const int st = run_argv(argv.n, argv.v, (&sub));
    words_free((&argv));
    sh_free(infile_data);
    sh_in_close((&sub));
    pl_output(cm, (&outb), (&errb), to_pipe, pipebuf, have_pipe, io);
    return st;
}

static int run_pipeline(toks_t *k, int a, int b, io_t *io) {
    cmd_t cmds[16];
    memset(cmds, 0, sizeof cmds);
    const int nc = pl_parse(k, a, b, cmds);
    int st = 0;
    if (((nc == 1) && pl_alias_line((&cmds[0]), io, (&st))))
        return st;
    if ((!stream_pipeline(cmds, nc, io, (&st)))) {
        st = 0;
        sbuf_t pipebuf = {0};
        bool have_pipe = false, stop = false;
        for (int c = 0; (c < nc); (c++)) {
            if ((c > 0))
                pl_alias_words((&cmds[c]));
            st = pl_run_one((&cmds[c]), (c != (nc - 1)), io, (&pipebuf),
                            (&have_pipe), (&stop));
            if (((stop || intr_flag) || exit_req))
                break;
        }
        sb_free((&pipebuf));
    }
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

// 後ろで走らせられるか（sleep などの組み込み・言語のファイル・PATH の
// 言語のファイル）
static bool bg_capable(const char *name) {
    char abs[SH_PATH];
    sgx_stat_t s;
    bool sgx = false;
    if (is_bg_capable_builtin(name))
        return true;
    if ((((lang_file_name(name, (&sgx)) && sh_resolve(name, abs, sizeof abs)) &&
          sh_stat(abs, (&s))) &&
         (!s.is_dir)))
        return true;
    return ((sh_find_path(name, abs, sizeof abs) && lang_file_name(abs, (&sgx))));
}

// 語と ( ) だけのコマンドを後ろで始める。始めたら状態、だめなら -1
static int bg_try(toks_t *k, int a, int b, io_t *io) {
    for (int j = a; (j < b); (j++))
        if ((((k->t[j].type != T_WORD) && (k->t[j].type != T_LP)) &&
             (k->t[j].type != T_RP)))
            return -1;
    cmd_t c = {0};
    int i = a;
    parse_cmd(k, (&i), b, (&c));
    int st = -1;
    if (((((i == b) && (!c.in_file)) && (!c.out_file)) && (!c.err_file))) {
        words_t argv = {0};
        for (int j = 0; (j < c.raw.n); (j++))
            expand_word(c.raw.v[j], (&argv));
        if (((argv.n > 0) && bg_capable(argv.v[0])))
            st = sh_launch_argv(SH_LAUNCH_BG, argv.n, argv.v, io);
        words_free((&argv));
    }
    cmd_free((&c));
    return st;
}

// & : プログラムファイル・言語コマンド・sleep をバックグラウンドで走らせる
static int run_background(toks_t *k, int a, int b, io_t *io) {
    const int st = bg_try(k, a, b, io);
    if ((st >= 0))
        return st;
    io_eprintf(io, "sgsh: only a program file, language command, or sleep "
                   "runs in the background; ran in the foreground\n");
    return run_pipeline(k, a, b, io);
}

// i から ; && || & の前までの終わり
static int tok_list_end(const toks_t *k, int i, int b) {
    while ((i < b)) {
        const int ty = k->t[i].type;
        if (((((ty == T_SEMI) || (ty == T_AND)) || (ty == T_OR)) ||
             (ty == T_BG)))
            break;
        i++;
    }
    return i;
}

// 前の区切り op と前の結果 st から、次のコマンドを走らせるか
static bool tok_should_run(int op, int st) {
    if (((op == T_SEMI) || (op == T_BG)))
        return true;
    if ((op == T_AND))
        return ((st == 0));
    return (((op == T_OR) && (st != 0)));
}

// 並びを打ち切る印（中断・exit・break / continue・goto・breaksw）
static bool tok_stop(void) {
    return ((((((intr_flag || exit_req) || brk) || cont) || goto_req) ||
            breaksw_req));
}

static int run_tokens(toks_t *k, int a, int b, io_t *io) {
    int st = 0, i = a, op = T_SEMI;
    while ((i < b)) {
        const int e = tok_list_end(k, i, b);
        const bool bg = (((e < b) && (k->t[e].type == T_BG)));
        if ((tok_should_run(op, st) && (e > i))) {
            st = ((bg ? run_background(k, i, e, io)
                      : run_pipeline(k, i, e, io)));
            sh_status = st;
        }
        if (tok_stop())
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

// 式と @ の整数の算術。あふれは 2 の補数で巻き戻す（C の符号つきのあふれは
// 決まりの外なので unsigned で計算する）。
// LONG_MIN / -1 は LONG_MIN、% -1 は 0。
// シフトの数は 0〜63 に丸める（乱数の台本の新旧の比べで見つけた、2026-12-13）
static long ar_op(char op, long a, long b) {
    const unsigned long ua = (unsigned long)a, ub = (unsigned long)b;
    switch (op) {
    case '+':
        return (long)(ua + ub);
    case '-':
        return (long)(ua - ub);
    case '*':
        return (long)(ua * ub);
    case '/':
        if ((!b))
            sh_err("Divide by 0.");
        return (((b == -1) ? (long)(0ul - ua) : (a / b)));
    case '%':
        if ((!b))
            sh_err("Mod by 0.");
        return (((b == -1) ? 0 : (a % b)));
    case '<':
        return (long)(ua << (ub & ((sizeof(long) * 8u) - 1u)));
    case '>':
        return ((a >> (ub & ((sizeof(long) * 8u) - 1u))));
    default:
        return b;
    }
}
// ファイルの試し -e -r -x -o（ある）・-d・-f・-z（空）・-s（空でない）・-w
static bool file_test(char kind, const char *f) {
    char abs[SH_PATH];
    sgx_stat_t st;
    if (((!sh_resolve(f, abs, sizeof abs)) || (!sh_stat(abs, (&st)))))
        return false;
    switch (kind) {
    case 'd':
        return st.is_dir;
    case 'f':
        return (!st.is_dir);
    case 'z':
        return (((!st.is_dir) && (st.size == 0)));
    case 's':
        return (((!st.is_dir) && (st.size > 0)));
    case 'w':
        return (((!(st.attr & SGX_ATTR_RO)) && SA->writable(abs)));
    default: // e r x o
        return true;
    }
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
        return ltoa_tmp(ar_op('-', 0, num(v)));
    }
    const char *t = peek(x);
    if (((((t[0] == '-') && t[1]) && (!t[2])) &&
         strchr("edfzsrwxo", t[1]))) { // ファイルの試し
        x->i++;
        const char *f = peek(x);
        x->i++;
        return ((file_test(t[1], f) ? "1" : "0"));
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
            v = ar_op('*', v, num(eval_primary(x)));
        else if (accept(x, "/"))
            v = ar_op('/', v, num(eval_primary(x)));
        else if (accept(x, "%"))
            v = ar_op('%', v, num(eval_primary(x)));
        else
            return v;
    }
}
static long eval_add(expr_t *x) {
    long v = eval_mul(x);
    for (;;) {
        if (accept(x, "+"))
            v = ar_op('+', v, eval_mul(x));
        else if (accept(x, "-"))
            v = ar_op('-', v, eval_mul(x));
        else
            return v;
    }
}
static long eval_shift(expr_t *x) {
    long v = eval_add(x);
    for (;;) {
        if (accept(x, "<<"))
            v = ar_op('<', v, eval_add(x));
        else if (accept(x, ">>"))
            v = ar_op('>', v, eval_add(x));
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
// 式の中の語を展開して tk に足す（展開して何も無ければ空の語を 1 つ）
static void ev_add_expanded(words_t *tk, const char *s, size_t n, bool first) {
    char *raw = sh_strndup(s, n);
    words_t e = {0};
    expand_word(raw, (&e));
    sh_free(raw);
    if (first)
        words_add(tk, (e.n ? e.v[0] : ""), (e.n ? strlen(e.v[0]) : 0u));
    else {
        if ((e.n == 0))
            words_add(tk, "", 0);
        for (int i = 0; (i < e.n); (i++))
            words_add(tk, e.v[i], strlen(e.v[i]));
    }
    words_free((&e));
}

// ファイルの試し（-e path など）。後ろのパスは空白か ) までを 1 つの語に
// （/ や - を記号として切らない）。p は - の位置、返すのはパスの後ろ
static const char *ev_file_test(const char *p, words_t *tk) {
    words_add(tk, p, 2);
    p = skip_ws_c((p + 2));
    const char *s0 = p;
    char q2 = 0;
    while (((*p) &&
            (q2 || ((((*p) != ' ') && ((*p) != '\t')) && ((*p) != ')'))))) {
        if (q2) {
            if (((*p) == q2))
                q2 = 0;
        } else if ((((*p) == '"') || ((*p) == '\'')))
            q2 = (*p);
        p++;
    }
    ev_add_expanded(tk, s0, (size_t)(p - s0), true);
    return p;
}

// - のあとに数字が続き、前が記号か何も無い（負の数として語で読む）
static bool ev_negative_number(const char *p, const words_t *tk) {
    if (((p[1] < '0') || (p[1] > '9')))
        return false;
    if (((tk->n == 0) || (!tk->v[(tk->n - 1)][0]))) // 空の語（監査 M2-6）
        return true;
    const char *w = tk->v[(tk->n - 1)];
    return ((strchr("(|&=!<>+-*/%^~", w[(strlen(w) - 1)]) != NULL));
}

// 記号を 1 つ読む。読んだら後ろを返し、記号でなければ NULL
static const char *ev_op(const char *p, words_t *tk) {
    static const char *const ops[] = {"||", "&&", "==", "!=", "=~", "!~",
                                      "<=", ">=", "<<", ">>", "(",  ")",
                                      "!",  "~",  "+",  "-",  "*",  "/",
                                      "%",  "<",  ">",  "&",  "|",  "^"};
    for (unsigned i = 0; (i < (sizeof ops / sizeof ops[0])); (i++)) {
        const size_t L = strlen(ops[i]);
        if (strncmp(p, ops[i], L))
            continue;
        if (((ops[i][0] == '-') && (L == 1))) {
            if (((p[1] && strchr("edfzsrwxo", p[1])) &&
                 ((p[2] == ' ') || (p[2] == '\t'))))
                return ev_file_test(p, tk);
            if (ev_negative_number(p, tk))
                return NULL;
        }
        words_add(tk, ops[i], L);
        return ((p + L));
    }
    return NULL;
}

// 記号でない語を 1 つ読む（引用の中は語のうち）。返すのは語の後ろ
static const char *ev_word(const char *p, words_t *tk) {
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
             strchr("()|&=!<>+*/%^~", (*p))))
            break;
        p++;
    }
    if ((p == s)) { // 1 字だけの記号（= など）
        words_add(tk, p, 1);
        return ((p + 1));
    }
    ev_add_expanded(tk, s, (size_t)(p - s), false);
    return p;
}

static long eval_text(const char *text) {
    // 置き換え: 語ごとに展開してから空白でつなぐ（"..." の中の空白は 1 つの語のまま）
    words_t tk = {0};
    const char *p = text;
    while ((*p)) {
        while ((((*p) == ' ') || ((*p) == '\t')))
            p++;
        if ((!(*p)))
            break;
        const char *n = ev_op(p, (&tk));
        p = ((n ? n : ev_word(p, (&tk))));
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
    // 英字 1 文字 + ':'（A: / B: / S: 等）は csh ラベルではなくドライブ切り替えコマンドとする
    if (n == 1u && ((out[0] >= 'A' && out[0] <= 'Z') || (out[0] >= 'a' && out[0] <= 'z')))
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

// case 見本: の見本を読む（p は case の後ろ）。形が違えば NULL
static char *case_pattern(const char *p) {
    p = skip_ws(p);
    const char *colon = strrchr(p, ':');
    if ((!colon))
        return NULL;
    const char *e = skip_ws((colon + 1));
    if (((*e) && ((*e) != '#')))
        return NULL;
    char *raw = sh_strndup(p, (size_t)(colon - p));
    size_t L = strlen(raw);
    while ((L && ((raw[(L - 1u)] == ' ') || (raw[(L - 1u)] == '\t'))))
        raw[(--L)] = 0;
    char *pat = ((L ? expand_word_noglob(raw) : NULL));
    sh_free(raw);
    return pat;
}

// default: の行か（後ろは注釈だけ）
static bool default_label(const char *p) {
    if (((strncmp(p, "default", 7) != 0) ||
         (((p[7] != ':') && (p[7] != ' ')) && (p[7] != '\t'))))
        return false;
    p = skip_ws((p + 7));
    if (((*p) != ':'))
        return false;
    p = skip_ws((p + 1));
    return ((((*p) == 0) || ((*p) == '#')));
}

// case / default の行か。pat は呼び手が sh_free する（default は NULL）
static bool case_label(const char *line, char **pat, bool *is_default) {
    *pat = NULL;
    *is_default = false;
    const char *p = skip_ws(line);
    if (first_word_is(p, "case")) {
        *pat = case_pattern((p + 4));
        return (((*pat) != NULL));
    }
    *is_default = default_label(p);
    return (*is_default);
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

// 入れ子の深さの増減（if の塊なら if ... then / endif、ループなら
// foreach・while / end を数える）
static int block_delta(const char *t, bool is_if) {
    if ((first_word_is(t, "foreach") || first_word_is(t, "while")))
        return ((is_if ? 0 : 1));
    if (first_word_is(t, "end"))
        return ((is_if ? 0 : -1));
    if ((first_word_is(t, "if") && ends_with_then(t)))
        return ((is_if ? 1 : 0));
    if (first_word_is(t, "endif"))
        return ((is_if ? -1 : 0));
    return 0;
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
        const int d = block_delta(t, is_if);
        lv += d;
        if (((d < 0) && (lv == 0)))
            break;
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

// switch の体の中の入れ子の深さ（switch・if ... then・while / foreach）
typedef struct {
    int sw, iff, loop;
} nest_t;

// 体の 1 行で入れ子の深さを進める
static void nest_track(nest_t *n, const char *t) {
    if (first_word_is(t, "switch"))
        n->sw++;
    else if (first_word_is(t, "endsw")) {
        if (n->sw)
            n->sw--;
    } else if ((first_word_is(t, "if") && ends_with_then(t)))
        n->iff++;
    else if (first_word_is(t, "endif")) {
        if (n->iff)
            n->iff--;
    } else if ((first_word_is(t, "while") || first_word_is(t, "foreach")))
        n->loop++;
    else if (first_word_is(t, "end")) {
        if (n->loop)
            n->loop--;
    }
}

// 入れ子の外（この switch の case を数える所）
static bool nest_top(const nest_t *n) {
    return ((((!n->sw) && (!n->iff)) && (!n->loop)));
}

// 走らせ始める行（合った case の次。無ければ default の次。
// どちらも無ければ -1）
static int switch_start(const char *val, const words_t *body) {
    int start = -1, dflt = -1;
    nest_t n = {0};
    for (int i = 0; (i < body->n); (i++)) {
        const char *t = body->v[i];
        char *pat = NULL;
        bool def = false;
        if ((nest_top((&n)) && case_label(t, (&pat), (&def)))) {
            if (def) {
                if ((dflt < 0))
                    dflt = i;
            } else if (((start < 0) && sh_wild_match(pat, val)))
                start = ((i + 1));
            sh_free(pat);
        }
        nest_track((&n), t);
    }
    if ((start < 0))
        return (((dflt < 0) ? -1 : (dflt + 1)));
    return start;
}

// switch (値) ... case 見本: ... breaksw ... default: ... endsw
// 最初に合った case から breaksw（または終わり）までを走らせる。合わなければ default から。
// 見出しの走査では、入れ子の switch / if / while / foreach の中の case を数えない。
static int exec_switch(const char *val, words_t *body, io_t *io) {
    const int start = switch_start(val, body);
    if ((start < 0))
        return 0;
    words_t run = {0};
    nest_t n = {0};
    for (int i = start; (i < body->n); (i++)) {
        const char *t = body->v[i];
        char *pat = NULL;
        bool def = false;
        if ((nest_top((&n)) && case_label(t, (&pat), (&def)))) {
            sh_free(pat); // 落ちてきた見出しは飛ばす
            continue;
        }
        words_add((&run), t, strlen(t));
        nest_track((&n), t);
    }
    switch_depth++;
    const int st = exec_lines(run.v, run.n, io);
    switch_depth--;
    breaksw_req = false; // この switch の分を取る
    words_free((&run));
    return st;
}

// 体の 1 行が、この if の else か（入れ子の深さ lv も進める）
static bool if_is_else(const char *t, int *lv) {
    if ((first_word_is(t, "if") && ends_with_then(t)))
        (*lv)++;
    else if (first_word_is(t, "endif"))
        (*lv)--;
    else if ((((*lv) == 0) && first_word_is(t, "else")))
        return true;
    return false;
}

// else / else if (式) の後ろを走らせるか。done はもう走らせた枝があるか
static bool if_else_active(const char *t, bool *done) {
    const char *p = skip_ws((skip_ws(t) + 4));
    if ((!first_word_is(p, "if")))
        return (!(*done));
    const char *e;
    char *x = paren_text((skip_ws(p) + 2), (&e));
    const long c = eval_text(x);
    sh_free(x);
    const bool active = (((!(*done)) && c));
    if (active)
        *done = true;
    return active;
}

// if ... then の中身を、else / else if / endif の区切りで分けて走らせる
static int exec_if_block(long cond, words_t *body, io_t *io) {
    int lv = 0, start = 0;
    bool done = ((cond != 0));
    bool active = done;
    for (int i = 0; (i <= body->n); (i++)) {
        const char *t = (((i < body->n) ? body->v[i] : NULL));
        if ((t && (!if_is_else(t, (&lv)))))
            continue;
        if (active)
            return exec_lines((body->v + start), (i - start), io);
        if ((!t))
            break;
        active = if_else_active(t, (&done));
        start = ((i + 1));
    }
    return 0;
}

static int exec_statement(const char *line, src_t *s, io_t *io);

// switch (word) ... endsw
static int st_switch(const char *p, src_t *s, io_t *io) {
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

// 行の頭の変数の名前を var へ（64 バイトまで）。p は名前の後ろへ進める
static unsigned take_name(const char **p, char *var, unsigned cap) {
    unsigned n = 0;
    while ((name_char((*(*p))) && (n < (cap - 1u))))
        var[(n++)] = (*((*p)++));
    var[n] = 0;
    return n;
}

// ループの体を 1 周走らせたあとの片づけ。抜けるなら true
static bool loop_after_body(void) {
    if (brk) {
        brk = false;
        return true;
    }
    if ((goto_req || breaksw_req))
        return true;
    cont = false;
    sh_intr(); // 毎周キーを見る（2026-11-06）
    return false;
}

// 外へ抜ける頼み（Ctrl-C・exit・goto・breaksw）が出ている
static bool loop_stop_req(void) {
    return ((((intr_flag || exit_req) || goto_req) || breaksw_req));
}

// foreach var (list) ... end
static int st_foreach(const char *p, src_t *s, io_t *io) {
    p = skip_ws((p + 7));
    char var[64];
    if ((!take_name((&p), var, sizeof var)))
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
    for (int i = 0; ((i < vals.n) && (!loop_stop_req())); (i++)) {
        sh_setvar1(var, vals.v[i]);
        st = exec_lines(body.v, body.n, io);
        if (loop_after_body())
            break;
    }
    words_free((&vals));
    words_free((&body));
    return st;
}

// while (expr) ... end
static int st_while(const char *p, src_t *s, io_t *io) {
    const char *e;
    char *cond = paren_text((p + 5), (&e));
    words_t body = {0};
    collect_block(s, (&body), false, "while? ");
    int st = 0;
    while (((!loop_stop_req()) && eval_text(cond))) {
        st = exec_lines(body.v, body.n, io);
        if (loop_after_body())
            break;
    }
    sh_free(cond);
    words_free((&body));
    return st;
}

// if (expr) then ... endif と、1 行の if (expr) command
static int st_if(const char *p, src_t *s, io_t *io) {
    const char *e;
    char *cond = paren_text((p + 2), (&e));
    const char *rest = skip_ws(e);
    if (((!strncmp(rest, "then", 4)) && ((rest[4] == 0) || (rest[4] == ' ')))) {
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

// goto label
static int st_goto(const char *p) {
    p = skip_ws((p + 4));
    char lab[64];
    if ((!take_name((&p), lab, sizeof lab)))
        sh_err("goto: bad label.");
    snprintf(goto_label, sizeof goto_label, "%s", lab);
    goto_req = true;
    return 0;
}

// repeat n command
static int st_repeat(const char *p, src_t *s, io_t *io) {
    p = skip_ws((p + 6));
    const long n = strtol(p, (char **)(&p), 10);
    p = skip_ws(p);
    int st = 0;
    for (long i = 0; ((i < n) && (!loop_stop_req())); (i++)) {
        st = exec_statement(p, s, io);
        sh_intr();
    } // 毎周キーを見る（@ だけの repeat でも Ctrl-C が効くように。2026-11-06）
    return st;
}

// time command
static int st_time(const char *p, src_t *s, io_t *io) {
    p = skip_ws((p + 4));
    const uint64_t t0 = SA->us();
    const int st = (((*p) ? exec_statement(p, s, io) : 0));
    const uint64_t dt = ((SA->us() - t0));
    io_eprintf(io, "%lu.%03lu s\n", (unsigned long)(dt / 1000000u),
               (unsigned long)((dt / 1000u) % 1000u));
    return st;
}

// @ と @ var = expr（++ -- += -= *= /= %=）
static int st_at(const char *p, io_t *io) {
    p = skip_ws((p + 1));
    if ((!(*p))) {
        sh_list_vars(io);
        return 0;
    }
    char var[64];
    if ((!take_name((&p), var, sizeof var)))
        sh_err("@: Variable name must begin with a letter.");
    p = skip_ws(p);
    long v;
    const char *cur =
        (((find_var(var) && find_var(var)->n) ? find_var(var)->v[0] : "0"));
    if ((!strncmp(p, "++", 2)))
        v = ar_op('+', num(cur), 1);
    else if ((!strncmp(p, "--", 2)))
        v = ar_op('-', num(cur), 1);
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
        v = ar_op(op, num(cur), r); // op = 0 は =
    }
    sh_setvar1(var, ltoa_tmp(v));
    return 0;
}

// 体の中でだけ意味のある語（else endif end endsw case default）
static bool block_word(const char *p) {
    static const char *const w[] = {"else",  "endif", "end",
                                    "endsw", "case",  "default"};
    for (unsigned i = 0; (i < (sizeof w / sizeof w[0])); (i++))
        if (first_word_is(p, w[i]))
            return true;
    return false;
}

// 流れを変える語（break・continue・breaksw）。受けた語なら true
static bool st_flow(const char *p, int *st) {
    if (first_word_is(p, "break"))
        brk = true;
    else if (first_word_is(p, "continue"))
        cont = true;
    else if (first_word_is(p, "breaksw")) {
        if ((!switch_depth))
            sh_err("breaksw: Not in a switch.");
        breaksw_req = true;
    } else
        return false;
    *st = 0;
    return true;
}

// 体を持つ語（switch・foreach・while・if・repeat・time）。受けた語なら true
static bool st_compound(const char *p, src_t *s, io_t *io, int *st) {
    if (first_word_is(p, "switch"))
        *st = st_switch(p, s, io);
    else if (first_word_is(p, "foreach"))
        *st = st_foreach(p, s, io);
    else if (first_word_is(p, "while"))
        *st = st_while(p, s, io);
    else if (first_word_is(p, "if"))
        *st = st_if(p, s, io);
    else if (first_word_is(p, "repeat"))
        *st = st_repeat(p, s, io);
    else if (first_word_is(p, "time"))
        *st = st_time(p, s, io);
    else
        return false;
    return true;
}

static int exec_statement(const char *line, src_t *s, io_t *io) {
    const char *p = skip_ws(line);
    if (((!(*p)) || ((*p) == '#')))
        return sh_status;
    char lab[64];
    if (label_name(p, lab, sizeof lab))
        return sh_status; // goto の飛び先
    int st;
    if (block_word(p))
        sh_err("%.*s: Not in a block.", 6, p);
    if (st_compound(p, s, io, (&st)))
        return st;
    if (st_flow(p, (&st)))
        return st;
    if (first_word_is(p, "goto"))
        return st_goto(p);
    if (((p[0] == '@') && (((p[1] == 0) || (p[1] == ' ')) || (p[1] == '\t'))))
        return st_at(p, io);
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
    sh_jmp_buf jb, *prev = err_jb;
    err_jb = (&jb);
    const unsigned sp0 = sh_spill_mark();
    // 【2026-12-05、監査 M2-8】誤りで戻ったとき switch の深さを入ったときの値へ戻す
    // （0 にしていて、`…` の中の誤りで外側の switch が壊れた）
    const int sd0 = switch_depth;
    int st;
    if ((sh_setjmp(jb) == 0)) {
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
        sh_spill_unwind(sp0);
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
    sh_jmp_buf jb, *prev = err_jb;
    err_jb = (&jb);
    const unsigned sp0 = sh_spill_mark();
    const int sd0 = switch_depth;
    int st = 1;
    if ((sh_setjmp(jb) == 0)) {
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
        sh_spill_unwind(sp0);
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
static int hs_cpu_guess(const void *data, uint32_t len) {
    return cpu_guess_binary((const uint8_t *)data, len);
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
    .cpu_guess = hs_cpu_guess,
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
    char *pathv[3] = {"S:/bin", "S:/sbin", "A:/bin"};
    sh_setvar("path", 3, pathv);
    sh_setenv("PATH", "S:/bin;S:/sbin;A:/bin");
    return true;
}

// system の間だけ替えるシェルの状態（終わったら戻す）
typedef struct {
    bool exit_req, intr, brk, cont, go, bsw;
    int exit_code, switch_depth, status;
    char cwd[SH_PATH], vcwd[SH_PATH], vpwd[SH_PATH], vowd[SH_PATH];
} sys_save_t;

static void sys_copy_var(char *dst, const char *name) {
    const char *v = sh_getvar(name);
    dst[0] = 0;
    if (v)
        snprintf(dst, SH_PATH, "%s", v);
}

static void sys_save(sys_save_t *v) {
    v->exit_req = exit_req;
    v->exit_code = exit_code;
    v->intr = intr_flag;
    v->brk = brk;
    v->cont = cont;
    v->go = goto_req;
    v->bsw = breaksw_req;
    v->switch_depth = switch_depth;
    v->status = sh_status;
    snprintf(v->cwd, sizeof v->cwd, "%s", cwd);
    sys_copy_var(v->vcwd, "cwd");
    sys_copy_var(v->vpwd, "PWD");
    sys_copy_var(v->vowd, "owd");
    exit_req = false;
    exit_code = 0;
    intr_flag = false;
    brk = ((cont = false));
    goto_req = false;
    breaksw_req = false;
    switch_depth = 0;
}

static void sys_restore(const sys_save_t *v, bool headless) {
    exit_req = v->exit_req;
    exit_code = v->exit_code;
    intr_flag = v->intr;
    brk = v->brk;
    cont = v->cont;
    goto_req = v->go;
    breaksw_req = v->bsw;
    switch_depth = v->switch_depth;
    sh_status = v->status;
    snprintf(cwd, sizeof cwd, "%s", v->cwd);
    if (headless)
        return;
    // system の中の cd を呼び手に残さない（変数・別名の変更は残る）
    if (v->vcwd[0])
        sh_setvar1("cwd", v->vcwd);
    if (v->vpwd[0])
        sh_setenv("PWD", v->vpwd);
    if (v->vowd[0])
        sh_setvar1("owd", v->vowd);
    else
        sh_unsetvar("owd");
}

// 画面を持たないシェルを閉じる（ヒープと表を返す）
static void sys_close_headless(void) {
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
    sys_save_t sv;
    sys_save((&sv));
    sh_system_mode = true;
    io_t io = {0};
    io.out_cb = ((headless ? sys_out_ruby : sys_out_shell));
    const int st = sh_run_text(cmd, (&io));
    *status = ((exit_req ? exit_code : st));
    sh_system_mode = false;
    sys_restore((&sv), headless);
    if (headless)
        sys_close_headless();
    return true;
}

void sh_request_exit(int code) {
    exit_req = true;
    exit_code = code;
}

// ^old^new: 直前の行の最初の old を new に。受けた形なら true
static bool hist_caret(const char *in, const char *prev, sbuf_t *out) {
    if (((in[0] != '^') || (!prev)))
        return false;
    const char *a = ((in + 1)), *m = strchr(a, '^');
    if ((!m))
        return false;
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

// p の ! が履歴を指さない（'...' の中・行の終わり・空白・= ・( の前）
static bool hist_plain_bang(const char *p, char q) {
    return (((((((((*p) != '!') || (q == '\'')) || (!p[1])) || (p[1] == ' ')) ||
               (p[1] == '\t')) ||
              (p[1] == '=')) ||
             (p[1] == '(')));
}

// 頭が s[0, L) の行を新しい方から探す（!str）
static const char *hist_find_prefix(const char *s, size_t L, unsigned last) {
    for (unsigned n = last; ((n >= hist_first_number()) && (n > 0)); (n--)) {
        const char *h = hist_get_number(n);
        if ((h && (!strncmp(h, s, L))))
            return h;
    }
    return NULL;
}

// !! !n !-n !str の行を探す。*pe は ! の次から、出来事の名前の後ろへ進める
static const char *hist_event(const char **pe, const char *prev,
                              unsigned last) {
    const char *e = (*pe);
    if (((*e) == '!')) {
        (*pe) = ((e + 1));
        return prev;
    }
    if (((((*e) == '$') || ((*e) == '*')) || ((*e) == '^')))
        return prev;
    if ((((*e) == '-') || (((*e) >= '0') && ((*e) <= '9')))) {
        const long n = strtol(e, (char **)pe, 10);
        return (((n < 0) ? hist_get_number(((last + 1u) + (unsigned)n))
                         : hist_get_number((unsigned)n)));
    }
    const char *s = e;
    while (((((*e) && ((*e) != ' ')) && ((*e) != '\t')) && ((*e) != ':')))
        e++;
    (*pe) = e;
    return hist_find_prefix(s, (size_t)(e - s), last);
}

// 語を選ぶ印（!$ 最後の語、!* 2 つ目から、!^ 2 つ目。:$ などの形も）。
// 無ければ 0
static char hist_sel(const char *e) {
    if (((((*e) == '$') || ((*e) == '*')) || ((*e) == '^')))
        return (*e);
    if (((e[0] == ':') && (((e[1] == '$') || (e[1] == '*')) || (e[1] == '^'))))
        return e[1];
    return 0;
}

// ev の行から sel の語を out へ
static void hist_words(const char *ev, char sel, sbuf_t *out) {
    toks_t k = {0};
    lex(ev, (&k));
    const int nw = k.n;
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
}

// ---- 履歴の置き換え（!! !n !-n !str !$ !* !^ と ^old^new） ----
static bool hist_subst(const char *in, sbuf_t *out) {
    bool changed = false;
    const unsigned last = (((hist_first_number() + hist_count()) - 1u));
    const char *prev = ((hist_count() ? hist_get_number(last) : NULL));
    if (hist_caret(in, prev, out))
        return true;
    char q = 0;
    for (const char *p = in; (*p); (p++)) {
        if ((((*p) == '\'') && (q != '"')))
            q = ((q ? 0 : '\''));
        if ((((*p) == '\\') && (p[1] == '!'))) {
            sb_addc(out, '!');
            p++;
            continue;
        }
        if (hist_plain_bang(p, q)) {
            sb_addc(out, (*p));
            continue;
        }
        const char *e = ((p + 1));
        const char *ev = hist_event((&e), prev, last);
        if ((!ev))
            sh_err("%.*s: Event not found.", (int)(e - p), p);
        const char sel = hist_sel(e);
        if (sel) {
            if (((*e) == ':'))
                e++;
            e++;
            hist_words(ev, sel, out);
        } else
            sb_adds(out, ev);
        p = ((e - 1));
        changed = true;
    }
    return changed;
}

// ---- プロンプト ----
// プロンプトの %x のうち、決まった字に置き換わるもの
static const struct {
    char c;
    const char *s;
} prompt_fixed[] = {
    {'#', "%"},          {'%', "%"},
    {'B', "\x1b[1m"},    {'b', "\x1b[22m"}, // ボールド
    {'U', "\x1b[4m"},    {'u', "\x1b[24m"}, // 下線
    {'S', "\x1b[7m"},    {'s', "\x1b[27m"}, // 反転
};

// いまのフォルダを ~ で縮めて書く（home が S:/ のように短ければ縮めない）
static unsigned prompt_tilde(char *out, unsigned o, unsigned max) {
    const char *home = sh_getvar("home");
    const size_t L = ((home ? strlen(home) : 0));
    if ((((home && (L > 3)) && (!strncmp(cwd, home, L))) &&
         ((cwd[L] == 0) || (cwd[L] == '/'))))
        return ((o + (unsigned)snprintf((out + o), (max - o), "~%s",
                                        (cwd + L))));
    return ((o + (unsigned)snprintf((out + o), (max - o), "%s", cwd)));
}

// %T（時:分）と %D（日）
static unsigned prompt_time(char c, char *out, unsigned o, unsigned max) {
    int y, mo, d, h, mi, s, wd;
    sh_time_parts(SA->utc_us(), (&y), (&mo), (&d), (&h), (&mi), (&s), (&wd));
    if ((c == 'T'))
        return ((o + (unsigned)snprintf((out + o), (max - o), "%02d:%02d", h,
                                        mi)));
    return ((o + (unsigned)snprintf((out + o), (max - o), "%02d", d)));
}

// %c 1 つを書いて、書いた後ろの位置を返す（知らない字は %c のまま）
static unsigned prompt_item(char c, char *out, unsigned o, unsigned max) {
    for (unsigned i = 0; (i < (sizeof prompt_fixed / sizeof prompt_fixed[0]));
         (i++))
        if ((prompt_fixed[i].c == c))
            return ((o + (unsigned)snprintf((out + o), (max - o), "%s",
                                            prompt_fixed[i].s)));
    switch (c) {
    case '/':
        return ((o + (unsigned)snprintf((out + o), (max - o), "%s", cwd)));
    case '~':
        return prompt_tilde(out, o, max);
    case 'c':
    case 'C': {
        char b[SH_PATH];
        sh_basename(cwd, b, sizeof b);
        return ((o + (unsigned)snprintf((out + o), (max - o), "%s",
                                        (b[0] ? b : cwd))));
    }
    case 'h':
    case '!':
        return ((o + (unsigned)snprintf((out + o), (max - o), "%u",
                                        (hist_first_number() + hist_count()))));
    case 'T':
    case 'D':
        return prompt_time(c, out, o, max);
    default:
        out[(o++)] = '%';
        out[(o++)] = c;
        return o;
    }
}

static void make_prompt(char *out, unsigned max) {
    const char *f = sh_getvar("prompt");
    if ((!f))
        f = "%/%# ";
    char fmt[512];
    snprintf(fmt, sizeof fmt, "%s", f);
    unsigned o = 0;
    out[0] = 0;
    for (const char *p = fmt; ((*p) && ((o + 64u) < max)); (p++)) {
        if ((((*p) != '%') || (!p[1]))) {
            out[(o++)] = (*p);
            continue;
        }
        p++;
        o = prompt_item((*p), out, o, max);
        // 【2026-12-04、監査 H2-4】snprintf は切り詰めても入りきる長さを返すので、
        // 長い cwd で o が max を越え、下の out[o] が受け場の外へ書いていた
        if ((o >= max)) {
            o = ((max - 1u));
            break;
        }
        out[o] = 0;
    }
    if ((o >= max))
        o = ((max - 1u));
    out[o] = 0;
}

// ---- 入口 ----
// 走らせるたびに静的な変数を初めに戻す（ファームの中に残る。ヒープは毎回新しい）
static void sh_reset_state(void) {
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
    sh_posix_reset(); // POSIX ビルトインの状態を初期化（2026-12-14）
}

// ヒープ・受け場・行の編集・端末を用意する。だめなら false
static bool sh_init_heap(void) {
    uint32_t want = SA->psram_largest();
    // バックログ（256KB）とほかのために残す。SRAM 単体時は言語用に多く残す（64KB 上限）
    if ((want > (512u * 1024u))) {
        want = (want - (512u * 1024u));
    } else {
        want = (want / 2u);
#ifdef SGNANO_SGCORE
        if ((want > (44u * 1024u)))
            want = (44u * 1024u);
#endif
    }
    if ((want > HEAP_MAX))
        want = HEAP_MAX;
    if ((!sh_mem_init(want)))
        return false;
    joinbuf = sh_alloc(JOINBUF);
    vbuf = sh_alloc((256u * 16u));
    return (((((joinbuf != NULL) && (vbuf != NULL)) && edit_init()) &&
             term_init()));
}

// 言語の別名・変数・環境変数の初め
static void sh_init_defaults(int argc, char **argv) {
    // 言語の別名（2026-11-02、段 4。alias で上書きできる）
    sh_alias_set("ruby", "mruby !*");
    sh_alias_set("irb", "mirb !*");
    sh_alias_set("python", "micropython !*");
    sh_alias_set("python3", "micropython !*");
    sh_alias_set("basic", "sgbasic !*");
    sh_alias_set("dir", "ls !*");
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
    char *pathv[3] = {"S:/bin", "S:/sbin", "A:/bin"};
    sh_setvar("path", 3, pathv);
    sh_setenv("PATH", "S:/bin;S:/sbin;A:/bin");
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
}

// サブタスクが画面モードを残したまま終わった（モード 7 の .sgx など）とき、
// シェルの文字を出せる所へ戻す
static void sh_restore_screen(void) {
    if ((sh_child_busy ||
         ((SA->mode() == SGX_MODE_TEXT) && SA->text_visible())))
        return;
    (void)SA->set_mode(SGX_MODE_TEXT);
    if (SA->set_fb_visible)
        SA->set_fb_visible(false);
    if (((!sh_jobs_hold_fb()) && SA->fb_release))
        (void)SA->fb_release();
    SA->set_text_visible(true);
    term_force_redraw();
}

// 端末から打った 1 行を走らせる（履歴の置き換え・履歴に足す・誤りを受ける）。
// 履歴に足したら true（!99 などの置き換えの誤りでは足さない）
static bool sh_run_line(const char *line, io_t *tty) {
    volatile bool added = false; // setjmp をまたいで読む
    sh_jmp_buf jb;
    err_jb = (&jb);
    if ((sh_setjmp(jb) == 0)) {
        sbuf_t ex = {0};
        const char *run = line;
        if (hist_subst(line, (&ex))) {
            run = sb_str((&ex));
            term_outs(run);
            term_outs("\r\n");
        }
        hist_add(run);
        added = true;
        src_t s = {0};
        s.tty = true;
        s.io = tty;
        // 端末から if ... then / foreach / while を打つときは、続きの行を
        // ? のプロンプトで読む
        sh_status = exec_statement(run, (&s), tty);
        if (goto_req) {
            term_outs("goto: ");
            term_outs(goto_label);
            term_outs(": label not found.\r\n");
            goto_req = false;
            sh_status = 1;
        }
        sb_free((&ex));
    } else {
        sh_spill_unwind(0);
        switch_depth = 0;
        breaksw_req = false;
        goto_req = false;
        sh_status = 1;
    }
    err_jb = NULL;
    return added;
}

// 履歴を書き残す（変わったときだけ。$savehist 行まで）
static void sh_save_history(bool changed) {
    if ((!changed))
        return;
    const char *k = sh_getvar("savehist");
    const long keep = ((k ? strtol(k, NULL, 10) : 200));
    if ((keep > 0))
        hist_save(HIST_FILE, (unsigned)keep);
}

#ifdef SGNANO_SGCORE
// reboot・bootsel の前に、抜けずに履歴を書く（sgcore/cmds.c）
void sh_flush_history(void) {
    sh_save_history(true);
}
#endif

int sgsh_builtin_main(const void *api, int argc, char **argv);
int sgsh_builtin_main(const void *api, int argc, char **argv) {
    SA = api;
    sh_reset_state();
    if ((!sh_init_heap()))
        return 1;
    shell_active = true;
    // argv[1] が "-c" なら argv[2] の 1 行を実行して抜ける（sgcore Startup.cfg 等）。
    // argv[1] がファイルなら .CSH のスクリプトとして source して抜ける（2026-12-17）。
    // フォルダ（ふつうの起動）なら、そこを始めのフォルダにする対話シェル。
    if (((argc > 2) && argv[1] && (!strcmp(argv[1], "-c")) && argv[2])) {
        char *dav[2];
        dav[0] = argv[0];
        dav[1] = "S:/";
        sh_init_defaults(2, dav);
        io_t tty = {0};
        const int cmd_st = sh_run_text(argv[2], (&tty));
        sh_bg_shutdown();
        shell_active = false;
        return (exit_req ? exit_code : cmd_st);
    }
    char script[SH_PATH], script_dir[SH_PATH];
    bool script_mode = false;
    if (((argc > 1) && argv[1]) && argv[1][0]) {
        sgx_stat_t sst;
        if (((SA->stat(argv[1], (&sst)) == 0) && (!sst.is_dir))) {
            snprintf(script, sizeof script, "%s", argv[1]);
            sh_dirname(script, script_dir, sizeof script_dir);
            script_mode = true;
        }
    }
    if (script_mode) {
        char *dav[2];
        dav[0] = argv[0];
        dav[1] = script_dir;
        sh_init_defaults(2, dav);
    } else
        sh_init_defaults(argc, argv);
    io_t tty = {0};
    sgx_stat_t st;
    if (script_mode) {
        if (((SA->stat(RC_FILE, (&st)) == 0) && (!st.is_dir)))
            sh_source(RC_FILE, (&tty));
        const int script_st = sh_source(script, (&tty));
        sh_bg_shutdown();
        shell_active = false;
        return (exit_req ? exit_code : script_st);
    }
#ifdef SGNANO_SGCORE
    term_outs("sgsh 1.0 - a csh subset.  'help' lists the commands.\r\n"
              "Ctrl-[ shows the debug log, Ctrl-] comes back to this shell."
              "\r\n");
#else
    term_outs("sgsh 1.0 - a csh subset for sgnano.  'help' lists the "
              "commands.  exit / Ctrl-D: back to the filer\r\n");
#endif
    hist_load(HIST_FILE);
    const unsigned hist0 = hist_count();
    unsigned added = 0;
    if (((SA->stat(RC_FILE, (&st)) == 0) && (!st.is_dir)))
        sh_source(RC_FILE, (&tty));
    char line[1024], prompt[600];
    while ((!exit_req)) {
        intr_flag = false;
        susp_flag = false;
        brk = ((cont = false));
        sh_restore_screen();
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
        if (sh_run_line(line, (&tty)))
            added++;
        sh_bg_poll();
        if ((intr_flag && (!exit_req)))
            term_outs("\r\n");
        term_flush();
    }
    sh_bg_shutdown();
    sh_save_history(((added > 0) || (hist_count() != hist0)));
    shell_active = false;
    return exit_code;
}
