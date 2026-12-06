// ホスト試験用の rbfs（src/ruby/rbfs.h）: ドライブ文字ごとに、環境変数 RBFS_HOST_ROOT の下のフォルダ（A, B, ...）を使う。
// ドライブ "R" は読み出し専用のドライブとして扱う（CD の代わり）。PSRAM の確保（pmem_alloc）は malloc で代用
#include "rbfs.h"
#include "rbpath.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>

void *pmem_alloc(size_t bytes, size_t align, int life, const char *name) { (void)align; (void)life; (void)name; return malloc(bytes ? bytes : 1); }
int pmem_free(void *p) { free(p); return 1; }

volatile rbfs_io_t rbfs_io;

static bool host(const char *abs, char *out, unsigned n) {
    const char *root = getenv("RBFS_HOST_ROOT");
    const char letter = rb_path_drive(abs);
    if (!root || !letter) return false;
    char drv[512];
    snprintf(drv, sizeof drv, "%s/%c", root, letter);
    struct stat st;
    if (stat(drv, &st) || !S_ISDIR(st.st_mode)) return false;   // ドライブが無い
    snprintf(out, n, "%s/%s", drv, rb_path_rel(abs));
    return true;
}
static rbfs_err_t from_errno(int e) {
    switch (e) {
    case ENOENT: return RBFS_ENOENT;  case EEXIST: return RBFS_EEXIST;  case EACCES: return RBFS_EACCES;
    case ENOTEMPTY: return RBFS_ENOTEMPTY;  case ENOTDIR: return RBFS_ENOTDIR;  case EISDIR: return RBFS_EISDIR;
    default: return RBFS_EIO;
    }
}
static bool ro(const char *abs) { return rb_path_drive(abs) == 'R'; }

const char *rbfs_strerror(rbfs_err_t e) {
    static const char *const s[] = { "ok", "No such file or directory", "File exists", "Permission denied", "Directory not empty",
        "Not a directory", "Is a directory", "Read-only file system", "No space left on device", "Input/output error",
        "Not supported on this drive", "Invalid path", "Out of memory", "No such drive" };
    return (unsigned)e < sizeof s / sizeof s[0] ? s[e] : "?";
}
rbfs_err_t rbfs_stat(const char *abs, bool *is_dir, uint32_t *size) {
    char p[1024]; struct stat st;
    if (!host(abs, p, sizeof p)) return RBFS_ENODEV;
    if (stat(p, &st)) return from_errno(errno);
    *is_dir = S_ISDIR(st.st_mode); *size = S_ISDIR(st.st_mode) ? 0 : (uint32_t)st.st_size;
    return RBFS_OK;
}
// 属性（2026-10-16）: 読み出し専用はホストの書き込みの許可（ファイルだけ。chmod 0444）、隠し・システム・アーカイブとフォルダの読み出し専用は
// この表に覚える（実機の FAT と同じく、新しいファイルはアーカイブの印つき）
#include "input/usbfat.h"
static struct { char path[1024]; uint8_t bits; } atab[64];
static unsigned atab_n;
static int atab_find(const char *p) { for (unsigned i = 0; i < atab_n; i++) if (!strcmp(atab[i].path, p)) return (int)i; return -1; }
rbfs_err_t rbfs_stat_ex(const char *abs, rbfs_st_t *out) {
    char p[1024]; struct stat st;
    memset(out, 0, sizeof *out);
    if (!host(abs, p, sizeof p)) return RBFS_ENODEV;
    if (stat(p, &st)) return from_errno(errno);
    out->is_dir = S_ISDIR(st.st_mode); out->size = out->is_dir ? 0 : (uint32_t)st.st_size;
    const int k = atab_find(p);
    uint8_t a = k >= 0 ? atab[k].bits : (out->is_dir ? 0u : USBFAT_ATTR_ARCHIVE);
    if (!out->is_dir) a = (uint8_t)((a & ~USBFAT_ATTR_RO) | ((st.st_mode & S_IWUSR) ? 0u : USBFAT_ATTR_RO));
    if (ro(abs)) a |= USBFAT_ATTR_RO;
    out->attr = (uint8_t)(a | (out->is_dir ? USBFAT_ATTR_DIR : 0u));
    out->mtime = (uint32_t)st.st_mtime; out->ctime = (uint32_t)st.st_ctime; out->atime = (uint32_t)st.st_atime;
    return RBFS_OK;
}
rbfs_err_t rbfs_set_attr(const char *abs, uint8_t attr) {
    char p[1024]; rbfs_st_t st;
    if (!host(abs, p, sizeof p)) return RBFS_ENODEV;
    if (ro(abs)) return RBFS_EROFS;
    const rbfs_err_t e = rbfs_stat_ex(abs, &st);
    if (e) return e;
    struct stat hs; stat(p, &hs);
    if (!st.is_dir) chmod(p, (attr & USBFAT_ATTR_RO) ? (hs.st_mode & 07555) : (hs.st_mode | S_IWUSR));
    int k = atab_find(p);
    if (k < 0 && atab_n < 64) { k = (int)atab_n++; snprintf(atab[k].path, sizeof atab[k].path, "%s", p); }
    if (k >= 0) atab[k].bits = attr & USBFAT_ATTR_CHANGE;
    return RBFS_OK;
}
static bool host_ro_file(const char *abs) { rbfs_st_t st; return !rbfs_stat_ex(abs, &st) && (st.attr & USBFAT_ATTR_RO); }

rbfs_err_t rbfs_read(const char *abs, uint8_t *buf, uint32_t size, uint32_t *got) {
    char p[1024];
    if (!host(abs, p, sizeof p)) return RBFS_ENODEV;
    FILE *f = fopen(p, "rb");
    if (!f) return from_errno(errno);
    *got = (uint32_t)fread(buf, 1, size, f);
    fclose(f);
    return RBFS_OK;
}
rbfs_err_t rbfs_write(const char *abs, const uint8_t *buf, uint32_t len) {
    char p[1024];
    if (!host(abs, p, sizeof p)) return RBFS_ENODEV;
    if (ro(abs)) return RBFS_EROFS;
    FILE *f = fopen(p, "wb");
    if (!f) return from_errno(errno);
    fwrite(buf, 1, len, f);
    fclose(f);
    return RBFS_OK;
}
rbfs_err_t rbfs_delete(const char *abs) {
    char p[1024];
    if (!host(abs, p, sizeof p)) return RBFS_ENODEV;
    if (ro(abs)) return RBFS_EROFS;
    if (host_ro_file(abs)) return RBFS_EACCES;              // 実機と同じく、読み出し専用は消さない
    struct stat st;
    if (stat(p, &st)) return from_errno(errno);
    if ((S_ISDIR(st.st_mode) ? rmdir(p) : unlink(p))) return from_errno(errno);
    return RBFS_OK;
}
rbfs_err_t rbfs_mkdir(const char *abs) {
    char p[1024];
    if (!host(abs, p, sizeof p)) return RBFS_ENODEV;
    if (ro(abs)) return RBFS_EROFS;
    return mkdir(p, 0755) ? from_errno(errno) : RBFS_OK;
}
rbfs_err_t rbfs_rename(const char *a, const char *b) {
    char p[1024], q[1024];
    if (!host(a, p, sizeof p) || !host(b, q, sizeof q)) return RBFS_ENODEV;
    if (ro(a)) return RBFS_EROFS;
    if (host_ro_file(a)) return RBFS_EACCES;
    struct stat st;
    if (stat(p, &st)) return from_errno(errno);
    return rename(p, q) ? from_errno(errno) : RBFS_OK;
}
rbfs_err_t rbfs_list(const char *abs, rbfs_entry_fn fn, void *user) {
    char p[1024];
    if (!host(abs, p, sizeof p)) return RBFS_ENODEV;
    DIR *d = opendir(p);
    if (!d) return from_errno(errno);
    // 並びを決めるため名前で並べる（下回りの順は機器しだいなので、試験では並べ替えたものを見る）
    char names[256][256]; unsigned n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < 256) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) snprintf(names[n++], 256, "%s", e->d_name);
    closedir(d);
    for (unsigned i = 1; i < n; i++) for (unsigned j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) { char t[256]; strcpy(t, names[j]); strcpy(names[j], names[j - 1]); strcpy(names[j - 1], t); }
    for (unsigned i = 0; i < n; i++) {
        char q[1300]; struct stat st;
        snprintf(q, sizeof q, "%s/%s", p, names[i]);
        stat(q, &st);
        fn(names[i], (unsigned)strlen(names[i]), S_ISDIR(st.st_mode), (uint32_t)st.st_size, user);
    }
    return RBFS_OK;
}
bool rbfs_writable(const char *abs) { return !ro(abs); }
void rbfs_finish(void) {}
