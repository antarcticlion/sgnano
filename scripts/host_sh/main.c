// シェル sgsh（src/shell/）をホストで走らせる台（2026-12-13）。
// Ruby の system() と同じ画面なしの口 rb_shell_system_run に台本を丸ごと渡し、
// 出力（rb_out_write）を標準出力へ出す。ファイル操作（rbfs_*）はホストの
// フォルダへつなぐ（"S:/a/b" -> $SHROOT/S/a/b）。言語のサブタスク・SGX・書庫・
// ファイラー・仮想ディスクは「無い・失敗」を返す偽物。時計は呼ぶたびに 1 ms
// 進む偽の時計で、出力が毎回同じになる（リファクタリングの新旧の比べに使う）。
// 使い方: shhost 台本のファイル   （$SHROOT に S フォルダなどを作っておく）
//         shhost -i キーのファイル
//         （対話のシェル sgsh_builtin_main をキーの列で動かし、最後の画面
//         （30 行 x 80 桁）と記録（SA->log）を出す。キーは 10 進の数を
//         空白で区切る。頭に s を付けると Shift を押したまま。
//         キーを使い切ったあと 200 回続けて聞かれたら止める頼みを出す）
#include "sgx_api.h"
#include "archive/arcfw.h"
#include "filer/filer.h"
#include "mem/vmem.h"
#include "python/pyrun.h"
#include "rtos/m33beatos.h"
#include "ruby/rbchild.h"
#include "ruby/rbfh.h"
#include "ruby/rbfs.h"
#include "ruby/rbmach.h"
bool rb_stop_requested(void);
#include "ruby/rbterm.h"
#include "sgx/sgx.h"
#include "storage/vimg.h"
unsigned text_cell_width(uint32_t cp);
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool rb_shell_system_run(const char *cmd, int *status);
bool rb_child_is_background(void);
int rb_out_write(const void *buf, int n);
int sgbasic_builtin_main(const void *api, int argc, char **argv);
const uint8_t sgcalc_image[1];
const uint32_t sgcalc_image_size = 0;
const uint8_t tracker_image[1];
const uint32_t tracker_image_size = 0;
const uint8_t comrun_image[1];
const uint32_t comrun_image_size = 0;

static const char *root;
static uint64_t clock_us = 1000000;

// ---- 出力・時計・キー ----
int rb_out_write(const void *buf, int n) {
    fwrite(buf, 1, (size_t)n, stdout);
    return n;
}
uint32_t rbm_ms(void) {
    clock_us += 1000u;
    return (uint32_t)(clock_us / 1000u);
}
uint64_t mb_now_us(void) {
    clock_us += 1000u;
    return clock_us;
}
int mb_sleep_us(int64_t us) {
    if ((us > 0))
        clock_us += (uint64_t)us;
    return 0;
}
uint64_t rbm_utc_us(void) {
    return 1796000000000000ull;
}
bool rbm_clock_set(void) {
    return true;
}
int rbm_key(bool wait) {
    (void)wait;
    return -1;
}
void rbm_key_clear(void) {
}
bool rbm_key_down(int key) {
    (void)key;
    return false;
}
bool rb_stop_requested(void) {
    return false;
}
bool rb_child_is_background(void) {
    return false;
}
unsigned text_cell_width(uint32_t cp) { // 全角の目安（フォント ROM の代わり）
    if (((((cp >= 0x1100) && (cp <= 0x115F)) ||
         ((cp >= 0x2E80) && (cp <= 0xA4CF))) ||
        ((cp >= 0xAC00) && (cp <= 0xD7A3))))
        return 2;
    return 1;
}

// ---- PSRAM の代わり ----
void *pmem_alloc(size_t bytes, size_t align, vmem_life_t life,
                 const char *name) {
    (void)life;
    (void)name;
    if ((align < 8u))
        align = 8u;
    void *p = aligned_alloc(align, ((((bytes + align) - 1u) / align) * align));
    if (p)
        memset(p, 0, bytes);
    return p;
}
bool pmem_free(void *p) {
    free(p);
    return true;
}
size_t pmem_free_largest(void) {
    return (size_t)(4u << 20);
}

// ---- ファイル（"X:/a/b" -> $SHROOT/X/a/b） ----
static bool host_path(const char *abs, char *out, size_t cap) {
    if ((((!abs) || (strlen(abs) < 2u)) || (abs[1] != ':')))
        return false;
    const char *rest = ((abs + 2));
    while (((*rest) == '/'))
        rest++;
    snprintf(out, cap, "%s/%c/%s", root, abs[0], rest);
    return true;
}
static rbfs_err_t from_errno(void) {
    switch (errno) {
    case ENOENT:
        return RBFS_ENOENT;
    case EEXIST:
        return RBFS_EEXIST;
    case ENOTEMPTY:
        return RBFS_ENOTEMPTY;
    case ENOTDIR:
        return RBFS_ENOTDIR;
    case EISDIR:
        return RBFS_EISDIR;
    case EACCES:
        return RBFS_EACCES;
    default:
        return RBFS_EIO;
    }
}
const char *rbfs_strerror(rbfs_err_t e) {
    static const char *const s[] = {
        "ok",          "No such file or directory",
        "File exists", "Permission denied",
        "Directory not empty", "Not a directory",
        "Is a directory", "Read-only file system",
        "No space left", "Input/output error",
        "Not supported", "Invalid argument",
        "Out of memory", "No such device"};
    return ((((unsigned)e < (sizeof s / sizeof s[0])) ? s[e] : "error"));
}
const char *rbfh_cwd(void) {
    return "S:/";
}
rbfs_err_t rbfs_stat_ex(const char *abs, rbfs_st_t *st) {
    char p[1024];
    struct stat s;
    if ((!host_path(abs, p, sizeof p)))
        return RBFS_EINVAL;
    if ((stat(p, (&s)) != 0))
        return from_errno();
    memset(st, 0, sizeof *st);
    st->is_dir = S_ISDIR(s.st_mode);
    st->size = (uint32_t)s.st_size;
    st->mtime = ((st->ctime = ((st->atime = 1796000000u))));
    return RBFS_OK;
}
static int cmp_name(const void *a, const void *b) {
    return strcmp((*(char *const *)a), (*(char *const *)b));
}
rbfs_err_t rbfs_list_ex(const char *abs, rbfs_entry_ex_fn fn, void *user,
                        bool *truncated) {
    char p[1024];
    if (truncated)
        *truncated = false;
    if ((!host_path(abs, p, sizeof p)))
        return RBFS_EINVAL;
    DIR *d = opendir(p);
    if ((!d))
        return from_errno();
    char *names[512] = {0};
    unsigned n = 0;
    const struct dirent *e;
    while ((((e = readdir(d)) != NULL) && (n < 512u)))
        if ((strcmp(e->d_name, ".") && strcmp(e->d_name, "..")))
            names[(n++)] = strdup(e->d_name);
    closedir(d);
    qsort(names, n, sizeof names[0], cmp_name); // 決まった並び
    for (unsigned i = 0; (i < n); (i++)) {
        char q[1100];
        struct stat s;
        snprintf(q, sizeof q, "%s/%s", p, names[i]);
        rbfs_entry_t ent;
        memset((&ent), 0, sizeof ent);
        ent.name = names[i];
        ent.name_len = (unsigned)strlen(names[i]);
        if ((stat(q, (&s)) == 0)) {
            ent.is_dir = S_ISDIR(s.st_mode);
            ent.size = (uint32_t)s.st_size;
        }
        ent.mtime = ((ent.ctime = ((ent.atime = 1796000000u))));
        fn((&ent), user);
        free(names[i]);
    }
    return RBFS_OK;
}
rbfs_err_t rbfs_read(const char *abs, uint8_t *buf, uint32_t size,
                     uint32_t *got) {
    char p[1024];
    if ((!host_path(abs, p, sizeof p)))
        return RBFS_EINVAL;
    FILE *f = fopen(p, "rb");
    if ((!f))
        return from_errno();
    *got = (uint32_t)fread(buf, 1, size, f);
    fclose(f);
    return RBFS_OK;
}
rbfs_err_t rbfs_write(const char *abs, const uint8_t *buf, uint32_t len) {
    char p[1024];
    if ((!host_path(abs, p, sizeof p)))
        return RBFS_EINVAL;
    FILE *f = fopen(p, "wb");
    if ((!f))
        return from_errno();
    fwrite(buf, 1, len, f);
    fclose(f);
    return RBFS_OK;
}
rbfs_err_t rbfs_delete(const char *abs) {
    char p[1024];
    struct stat s;
    if ((!host_path(abs, p, sizeof p)))
        return RBFS_EINVAL;
    if ((stat(p, (&s)) != 0))
        return from_errno();
    if (((S_ISDIR(s.st_mode) ? rmdir(p) : unlink(p)) != 0))
        return from_errno();
    return RBFS_OK;
}
rbfs_err_t rbfs_mkdir(const char *abs) {
    char p[1024];
    if ((!host_path(abs, p, sizeof p)))
        return RBFS_EINVAL;
    return (((mkdir(p, 0777) == 0) ? RBFS_OK : from_errno()));
}
rbfs_err_t rbfs_rename(const char *a, const char *b) {
    char p[1024], q[1024];
    if (((!host_path(a, p, sizeof p)) || (!host_path(b, q, sizeof q))))
        return RBFS_EINVAL;
    return (((rename(p, q) == 0) ? RBFS_OK : from_errno()));
}
bool rbfs_writable(const char *abs) {
    (void)abs;
    return true;
}
bool filer_drive_lookup(char letter, filer_drive_t *out) {
    char p[1024];
    struct stat s;
    snprintf(p, sizeof p, "%s/%c", root, letter);
    if ((stat(p, (&s)) != 0))
        return false;
    memset(out, 0, sizeof *out);
    out->ready = true;
    return true;
}
void filer_refresh_drives(void) {
}
void filer_request_shot(const char *dir) {
    (void)dir;
}
bool filer_shot_busy(void) {
    return false;
}

// ---- 無いもの（言語のサブタスク・SGX・書庫・仮想ディスク・端末の写し） ----
int arcfw_create(const char *abs, int kind, arc_fmt_t method, int level,
                 const char *const *paths, unsigned n, arcfw_tick_fn tick,
                 void *tu, unsigned *items_out) {
    (void)abs, (void)kind, (void)method, (void)level, (void)paths, (void)n;
    (void)tick, (void)tu, (void)items_out;
    return -1;
}
int arcfw_extract(const char *abs, const char *dest_dir, const char *only,
                  unsigned flags, arcfw_tick_fn tick, void *tu,
                  unsigned *files_out) {
    (void)abs, (void)dest_dir, (void)only, (void)flags, (void)tick, (void)tu;
    (void)files_out;
    return -1;
}
int arcfw_file(bool compress, int fmt, int level, const char *in_abs,
               const char *out_abs, arcfw_tick_fn tick, void *tu) {
    (void)compress, (void)fmt, (void)level, (void)in_abs, (void)out_abs;
    (void)tick, (void)tu;
    return -1;
}
bool arcfw_kind_of(const char *name, int *kind, arc_fmt_t *method) {
    (void)name, (void)kind, (void)method;
    return false;
}
const char *arcfw_last_why(void) {
    return "not on the host";
}
int arcfw_list(const char *abs, arcfw_list_fn fn, void *u) {
    (void)abs, (void)fn, (void)u;
    return -1;
}
int arcfw_mem(bool compress, arc_fmt_t fmt, int level, const void *src,
              uint32_t n, void *dst, uint32_t cap, uint32_t *out_n) {
    (void)compress, (void)fmt, (void)level, (void)src, (void)n, (void)dst;
    (void)cap, (void)out_n;
    return -1;
}
int py_open_child_ex(const py_child_opts_t *o, const char **why) {
    (void)o;
    if (why)
        *why = "no MicroPython on the host";
    return -1;
}
bool py_child_active(int id) {
    (void)id;
    return false;
}
int py_child_code(int id) {
    (void)id;
    return 1;
}
void py_child_force_stop(int id) {
    (void)id;
}
void py_child_release(int id) {
    (void)id;
}
bool py_child_resume(int id) {
    (void)id;
    return false;
}
void py_child_set_fg(int id) {
    (void)id;
}
void py_child_stop(int id) {
    (void)id;
}
bool py_child_suspend(int id) {
    (void)id;
    return false;
}
int rb_child_open_ex(const rb_child_opts_t *o, const char **why) {
    (void)o;
    if (why)
        *why = "no mruby on the host";
    return -1;
}
bool rb_child_active(int id) {
    (void)id;
    return false;
}
int rb_child_code(int id) {
    (void)id;
    return 1;
}
void rb_child_force_stop(int id) {
    (void)id;
}
void rb_child_output_done(int id) {
    (void)id;
}
void rb_child_release(int id) {
    (void)id;
}
void rb_child_reset_stop(void) {
}
bool rb_child_resume(int id) {
    (void)id;
    return false;
}
void rb_child_set_fg(int id) {
    (void)id;
}
void rb_child_stop(int id) {
    (void)id;
}
bool rb_child_suspend(int id) {
    (void)id;
    return false;
}
bool rb_child_take_output(int id, const char **path, uint8_t **buf,
                          uint32_t *len) {
    (void)id, (void)path, (void)buf, (void)len;
    return false;
}
void rb_shell_child_busy(bool on) {
    (void)on;
}
bool rb_take_shell_child_stop(void) {
    return false;
}
bool rb_take_shell_child_susp(void) {
    return false;
}
void rbterm_capture_begin(char *buf, unsigned size) {
    (void)buf, (void)size;
}
unsigned rbterm_capture_end(bool *overflow) {
    if (overflow)
        *overflow = false;
    return 0;
}
void rbterm_locate(unsigned x, unsigned y) {
    (void)x, (void)y;
}
void rbterm_set_cursor_hint(int x, int y) {
    (void)x, (void)y;
}
void rbterm_set_sink(rbterm_out_fn out, rbterm_in_fn in, void *user) {
    (void)out, (void)in, (void)user;
}
bool sgx_prog_alive(int id) {
    (void)id;
    return false;
}
int sgx_prog_code(int id) {
    (void)id;
    return 1;
}
void sgx_prog_force_stop(int id) {
    (void)id;
}
void sgx_prog_release(int id) {
    (void)id;
}
bool sgx_prog_resume(int id) {
    (void)id;
    return false;
}
void sgx_prog_stop(int id) {
    (void)id;
}
bool sgx_prog_suspend(int id) {
    (void)id;
    return false;
}
int sgx_spawn_builtin(int (*entry)(const void *api, int argc, char **argv),
                      const char *title, uint32_t stack, uint32_t flags,
                      const char *path, const char *dir, int argc,
                      const char *const *argv, const struct rbterm_sink *sink) {
    (void)entry, (void)title, (void)stack, (void)flags, (void)path, (void)dir;
    (void)argc, (void)argv, (void)sink;
    return -1;
}
int sgx_spawn_image(const uint8_t *img, uint32_t n, const char *title,
                    const char *dir, int argc, const char *const *argv,
                    const struct rbterm_sink *sink) {
    (void)img, (void)n, (void)title, (void)dir, (void)argc, (void)argv;
    (void)sink;
    return -1;
}
int sgx_spawn_program(const char *path, const char *dir, int argc,
                      const char *const *argv,
                      const struct rbterm_sink *sink) {
    (void)path, (void)dir, (void)argc, (void)argv, (void)sink;
    return -1;
}
int sgbasic_builtin_main(const void *api, int argc, char **argv) {
    (void)api, (void)argc, (void)argv;
    return 1;
}
const char *vimg_fmt_name(vimg_fmt_t fmt) {
    (void)fmt;
    return "?";
}
bool vimg_get(unsigned slot, vimg_status_t *out) {
    (void)slot, (void)out;
    return false;
}
int vimg_mount(const char *abs_path, unsigned disk_idx, char *err,
               size_t err_cap) {
    (void)abs_path, (void)disk_idx;
    snprintf(err, err_cap, "not on the host");
    return -1;
}
bool vimg_umount(unsigned slot, char *err, size_t err_cap) {
    (void)slot;
    snprintf(err, err_cap, "not on the host");
    return false;
}
void vimg_umount_all(void) {
}

// ---- 対話のシェルをキーの列で動かす（-i） ----
int sgsh_builtin_main(const void *api, int argc, char **argv);
#define ROWS 30u
#define COLS 80u
static uint32_t cell[ROWS][COLS];
static int keys[65536];
static bool key_shift[65536];
static unsigned nkeys, kpos;
static bool shift_now;
static unsigned i_text_rows(void) {
    return ROWS;
}
static unsigned i_text_cols(void) {
    return COLS;
}
static void i_text_clear(uint32_t attr) {
    (void)attr;
    for (unsigned r = 0; (r < ROWS); (r++))
        for (unsigned c = 0; (c < COLS); (c++))
            cell[r][c] = ' ';
}
static unsigned i_text_put(unsigned col, unsigned row, uint32_t cp,
                           uint32_t attr) {
    (void)attr;
    if (((row >= ROWS) || (col >= COLS))) {
        printf("PUT OUT OF RANGE %u %u\n", row, col);
        return 1;
    }
    cell[row][col] = cp;
    return 1;
}
static uint16_t i_pal(unsigned i) {
    return (uint16_t)(i * 0x0421u);
}
// キーを使い切ったら「キー無し」を返し、続けて 200 回聞かれたら止める頼みを出す
// （シェルはコマンドの間も sh_poll_intr でキーを全部読むので、使い切ったあとに
// キーを返し続けると抜けない。すぐ止めると最後のコマンドが Ctrl-C 扱いになる）
static unsigned starved;
static unsigned starve_max = 200u; // 時間のかかる試しは SHSTARVE で増やす
static int i_key(bool wait) {
    (void)wait;
    if ((kpos >= nkeys)) {
        shift_now = false;
        starved++;
        return -1;
    }
    starved = 0;
    shift_now = key_shift[kpos];
    return keys[(kpos++)];
}
static bool i_key_down(int k) {
    return (((k == SGX_KEY_SHIFT) && shift_now));
}
static void i_key_clear(void) {
}
static bool i_stop(void) {
    return ((starved > starve_max));
}
static void i_log(const char *s, unsigned n) {
    fputs("LOG ", stdout);
    fwrite(s, 1, n, stdout);
    fputc('\n', stdout);
}
static uint32_t i_ms(void) {
    return rbm_ms();
}
static uint64_t i_us(void) {
    return mb_now_us();
}
static void i_sleep(uint32_t us) {
    (void)mb_sleep_us(us);
}
static int i_mode(void) {
    return SGX_MODE_TEXT;
}
static const char *i_set_mode(int m) {
    (void)m;
    return NULL;
}
static bool i_text_visible(void) {
    return true;
}
static void i_set_vis(bool v) {
    (void)v;
}
static const char *i_dir(void) {
    return "S:/";
}
static void *i_alloc(uint32_t n, uint32_t al) {
    return pmem_alloc(n, al, VMEM_PLANE, "sh");
}
static void i_free(void *p) {
    free(p);
}
static uint32_t i_largest(void) {
    return ((4u << 20));
}
static int i_stat(const char *path, sgx_stat_t *st) {
    rbfs_st_t r;
    const rbfs_err_t e = rbfs_stat_ex(path, (&r));
    if (e)
        return (int)e;
    memset(st, 0, sizeof *st);
    st->is_dir = r.is_dir;
    st->size = r.size;
    st->attr = ((r.is_dir ? SGX_ATTR_DIR : 0));
    return 0;
}
typedef struct {
    sgx_dirent_fn fn;
    void *user;
} i_list_t;
static void i_list_cb(const rbfs_entry_t *e, void *user) {
    const i_list_t *l = user;
    sgx_dirent_t d;
    memset((&d), 0, sizeof d);
    d.name = e->name;
    d.name_len = e->name_len;
    d.is_dir = e->is_dir;
    d.size = e->size;
    d.attr = ((e->is_dir ? SGX_ATTR_DIR : 0));
    l->fn((&d), l->user);
}
static int i_list(const char *dir, sgx_dirent_fn fn, void *user) {
    i_list_t l = {fn, user};
    return (int)rbfs_list_ex(dir, i_list_cb, (&l), NULL);
}
static int i_read(const char *path, void *dst, uint32_t max, uint32_t *got) {
    rbfs_st_t st;
    uint32_t g = 0;
    rbfs_err_t e = rbfs_stat_ex(path, (&st));
    if ((e == RBFS_OK))
        e = rbfs_read(path, dst, ((st.size < max) ? st.size : max), (&g));
    if (got)
        *got = g;
    return (int)e;
}
static int i_write(const char *path, const void *src, uint32_t n) {
    return (int)rbfs_write(path, src, n);
}
static int i_remove(const char *p) {
    return (int)rbfs_delete(p);
}
static int i_mkdir(const char *p) {
    return (int)rbfs_mkdir(p);
}
static int i_rename(const char *a, const char *b) {
    return (int)rbfs_rename(a, b);
}
// 大きさを決めて作る・好きな位置の読み書き（sh_spill.c）。S: には作れないのも同じ
static int i_create(const char *path, uint32_t size) {
    char p[1024];
    if ((path[0] == 'S'))
        return SGX_EROFS;
    if ((!host_path(path, p, sizeof p)))
        return SGX_EINVAL;
    FILE *f = fopen(p, "wb");
    if ((!f))
        return SGX_EIO;
    const int e = ftruncate(fileno(f), (off_t)size);
    fclose(f);
    return (e ? SGX_EIO : 0);
}
static sgx_file_t *i_ra_open(const char *path, int *err) {
    char p[1024];
    FILE *f = (host_path(path, p, sizeof p) ? fopen(p, "r+b") : NULL);
    *err = (f ? 0 : SGX_ENOENT);
    return (sgx_file_t *)f;
}
static int i_ra_read(sgx_file_t *h, uint32_t off, void *d, uint32_t n) {
    FILE *f = (FILE *)h;
    fseek(f, (long)off, SEEK_SET);
    return ((fread(d, 1, n, f) == n) ? 0 : SGX_EIO);
}
static int i_ra_write(sgx_file_t *h, uint32_t off, const void *s, uint32_t n) {
    FILE *f = (FILE *)h;
    fseek(f, 0, SEEK_END);
    const uint32_t size = (uint32_t)ftell(f);
    // 実機の決まり: 512 の倍数。終わりに届く最後だけ端数でよい。大きさは変えない
    if (((off % 512u) || ((n % 512u) && ((off + n) != size)) ||
         ((off + n) > size)))
        return SGX_EINVAL;
    fseek(f, (long)off, SEEK_SET);
    return ((fwrite(s, 1, n, f) == n) ? 0 : SGX_EIO);
}
static void i_ra_close(sgx_file_t *h) {
    fclose((FILE *)h);
}
static bool i_writable(const char *p) {
    return rbfs_writable(p);
}
static const char *i_strerror(int e) {
    return rbfs_strerror((rbfs_err_t)e);
}
static unsigned i_drives(sgx_drive_t *out, unsigned max) {
    unsigned n = 0;
    for (char c = 'A'; ((c <= 'Z') && (n < max)); (c++)) {
        filer_drive_t d;
        if (filer_drive_lookup(c, (&d)))
            out[(n++)] = (sgx_drive_t){c, 6, true};
    }
    return n;
}
static uint64_t i_utc(void) {
    return rbm_utc_us();
}
static bool i_clock_set(void) {
    return true;
}

static int run_keys(const char *file) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (getenv("SHSTARVE"))
        starve_max = (unsigned)atoi(getenv("SHSTARVE"));
    FILE *f = fopen(file, "r");
    if ((!f))
        return 2;
    char tok[32];
    while (((nkeys < 65536u) && (fscanf(f, "%31s", tok) == 1))) {
        const bool s = ((tok[0] == 's'));
        key_shift[nkeys] = s;
        keys[(nkeys++)] = (int)strtol((tok + (s ? 1 : 0)), NULL, 10);
    }
    fclose(f);
    static sgx_api_t a;
    a.abi_major = SGX_ABI_MAJOR;
    a.abi_minor = SGX_ABI_MINOR;
    a.size = sizeof a;
    a.ms = i_ms;
    a.us = i_us;
    a.utc_us = i_utc;
    a.clock_set = i_clock_set;
    a.sleep_us = i_sleep;
    a.log = i_log;
    a.stop_requested = i_stop;
    a.program_dir = i_dir;
    a.key = i_key;
    a.key_down = i_key_down;
    a.key_clear = i_key_clear;
    a.mode = i_mode;
    a.set_mode = i_set_mode;
    a.text_visible = i_text_visible;
    a.set_text_visible = i_set_vis;
    a.text_cols = i_text_cols;
    a.text_rows = i_text_rows;
    a.text_clear = i_text_clear;
    a.text_put = i_text_put;
    a.text_palette_get = i_pal;
    a.psram_alloc = i_alloc;
    a.psram_free = i_free;
    a.psram_largest = i_largest;
    a.stat = i_stat;
    a.list = i_list;
    a.read_file = i_read;
    a.write_file = i_write;
    a.remove = i_remove;
    a.mkdir = i_mkdir;
    a.rename = i_rename;
    a.writable = i_writable;
    a.create_file = i_create;
    a.ra_open = i_ra_open;
    a.ra_read = i_ra_read;
    a.ra_write = i_ra_write;
    a.ra_close = i_ra_close;
    a.strerror = i_strerror;
    a.drives = i_drives;
    i_text_clear(0);
    char *av[1] = {"sgsh"};
    const int rc = sgsh_builtin_main((&a), 1, av);
    for (unsigned r = 0; (r < ROWS); (r++)) {
        char line[COLS * 4 + 1];
        unsigned n = 0, last = 0;
        for (unsigned c = 0; (c < COLS); (c++)) {
            const uint32_t cp = cell[r][c];
            if ((cp < 0x80)) {
                line[(n++)] = (char)(cp ? cp : ' ');
            } else if ((cp < 0x800)) {
                line[(n++)] = (char)(0xC0 | (cp >> 6));
                line[(n++)] = (char)(0x80 | (cp & 63));
            } else {
                line[(n++)] = (char)(0xE0 | ((cp >> 12) & 15));
                line[(n++)] = (char)(0x80 | ((cp >> 6) & 63));
                line[(n++)] = (char)(0x80 | (cp & 63));
            }
            if ((cp != ' '))
                last = n;
        }
        line[last] = 0;
        printf("ROW %02u|%s\n", r, line);
    }
    printf("SHHOST rc=%d keys=%u/%u\n", rc, kpos, nkeys);
    return 0;
}

int main(int argc, char **argv) {
    if ((argc < 2)) {
        fprintf(stderr, "usage: shhost script\n");
        return 2;
    }
    root = getenv("SHROOT");
    if ((!root))
        root = ".";
    if (((argc > 2) && (!strcmp(argv[1], "-i"))))
        return run_keys(argv[2]);
    FILE *f = fopen(argv[1], "rb");
    if ((!f))
        return 2;
    static char text[256 * 1024];
    const size_t n = fread(text, 1, (sizeof text - 1u), f);
    fclose(f);
    text[n] = 0;
    int st = -1;
    const bool ok = rb_shell_system_run(text, (&st));
    fflush(stdout);
    printf("\nSHHOST ok=%d status=%d\n", (int)ok, st);
    return 0;
}
