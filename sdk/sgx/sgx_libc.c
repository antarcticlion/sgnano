// SGX の libc の口（2026-10-24、docs/sgx_abi.md）。newlib の libc（文字列・数学など、OS に頼らないもの）はそのまま使い、
// OS に頼るものだけ API へ向ける: printf の仲間（ファームの書式化）・malloc の仲間（PSRAM の置き場に先頭適合）・exit・abort。
// ファイルの stdio（fopen など）は無い（API の read_file / ra_* を使う。Doom は自分の口で包む）
#include "sgx_api.h"
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

extern const sgx_api_t *sgx;

// ---- 書式化 ----
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap) {
    return sgx->vsnprintf(buf, n, fmt, ap);
}
int snprintf(char *buf, size_t n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}
int vsprintf(char *buf, const char *fmt, va_list ap) {
    return vsnprintf(buf, 0x7FFFFFFF, fmt, ap);
}
int sprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = vsprintf(buf, fmt, ap);
    va_end(ap);
    return r;
}
int vprintf(const char *fmt, va_list ap) {
    char b[256];
    const int r = vsnprintf(b, sizeof b, fmt, ap);
    sgx->log(b, ((r < 0)
                     ? 0u
                     : (((unsigned)r < sizeof b) ? (unsigned)r
                                                 : ((unsigned)sizeof b - 1u))));
    return r;
}
int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = vprintf(fmt, ap);
    va_end(ap);
    return r;
}
int puts(const char *s) {
    sgx->log(s, (unsigned)strlen(s));
    sgx->log("\n", 1);
    return 1;
}
int putchar(int c) {
    const char ch = (char)c;
    sgx->log((&ch), 1);
    return c;
}
// newlib の再入版（2026-11-06）。C++ の標準ライブラリなどがこちらを呼ぶ。置いておかないと newlib の同じ部品の snprintf まで引き込まれてぶつかる
struct _reent;
int _vsnprintf_r(struct _reent *r, char *buf, size_t n, const char *fmt,
                 va_list ap) {
    (void)r;
    return vsnprintf(buf, n, fmt, ap);
}
int _snprintf_r(struct _reent *r, char *buf, size_t n, const char *fmt, ...) {
    (void)r;
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return k;
}
int _vsprintf_r(struct _reent *r, char *buf, const char *fmt, va_list ap) {
    (void)r;
    return vsprintf(buf, fmt, ap);
}
int _sprintf_r(struct _reent *r, char *buf, const char *fmt, ...) {
    (void)r;
    va_list ap;
    va_start(ap, fmt);
    const int k = vsprintf(buf, fmt, ap);
    va_end(ap);
    return k;
}
// 整数だけの別名（strftime などが呼ぶ。中身は同じ）
int vsniprintf(char *buf, size_t n, const char *fmt, va_list ap) {
    return vsnprintf(buf, n, fmt, ap);
}
int sniprintf(char *buf, size_t n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return k;
}
int siprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int k = vsprintf(buf, fmt, ap);
    va_end(ap);
    return k;
}
int vsiprintf(char *buf, const char *fmt, va_list ap) {
    return vsprintf(buf, fmt, ap);
}
int _sniprintf_r(struct _reent *r, char *buf, size_t n, const char *fmt, ...) {
    (void)r;
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return k;
}
int _vsniprintf_r(struct _reent *r, char *buf, size_t n, const char *fmt,
                  va_list ap) {
    (void)r;
    return vsnprintf(buf, n, fmt, ap);
}

// ---- malloc（PSRAM の置き場）----
// 中身はファームの sgx_heap_fw.c（ABI 5.49、2026-12-19）。ここには状態と、C の名前の薄い口だけを置く。
// 64KB から始め、空きが 32KB を切ったら 64KB 増やし、128KB 空いたら 64KB 返す。sgx_heap_reserve() で最小値を上げられる
#include "sgnano_heap.h"
#include "sgx_heap_abi.h"
static sgx_heap_t heap;
uint32_t sgx_heap_bytes; // いま確保してある合計（見るだけ）
// SRAM の印（Core 0 のサブタスクとも取り合うため）。[0] heap, [1] compat boost::thread glock, [2] __cxa_get_globals
volatile uint8_t *sgx_sram_locks;
// 切り分け用（2026-11-06）: 0 より大きくすると、その大きさ以上の malloc を呼び出しの道筋つきでログへ出す
uint32_t sgx_heap_trace_min;
extern const sgx_header_t sgx_header;
// 呼び出しの道筋は sgx_heap_bt.c（巻き戻しの表を読む）を一緒に組んだときだけ（2026-12-18）。ここで
// _Unwind_Backtrace を呼ぶと、malloc を使うすべての SGX に libgcc の巻き戻し（約 4KB）が入った
__attribute__((weak)) unsigned sgx_heap_backtrace(uintptr_t *pc, unsigned max);
static sgx_heap_t *heap_get(void) {
    heap.api = sgx;
    heap.lock = sgx_sram_locks;
    heap.trace_min = sgx_heap_trace_min;
    if ((!heap.struct_size)) {
        heap.backtrace = sgx_heap_backtrace;
        heap.image_base = (uintptr_t)(&sgx_header);
        heap.struct_size = sizeof heap;
    }
    return (&heap);
}
void *malloc(size_t n) {
    void *p = sgx_hf_malloc(heap_get(), n);
    sgx_heap_bytes = heap.total;
    if ((!p))
        errno = ENOMEM;
    return p;
}
void free(void *q) {
    if ((!q))
        return;
    sgx_hf_free(heap_get(), q);
    sgx_heap_bytes = heap.total;
}
void *realloc(void *q, size_t n) {
    void *p = sgx_hf_realloc(heap_get(), q, n);
    sgx_heap_bytes = heap.total;
    if (((!p) && n))
        errno = ENOMEM;
    return p;
}
uint32_t sgx_heap_reserve(uint32_t bytes) {
    const uint32_t r = sgx_hf_reserve(heap_get(), bytes);
    sgx_heap_bytes = heap.total;
    return r;
}
// 置き場をヒープに足す（2026-11-06）。fb_lend_spare で借りた FB のページなど、プログラムの終わりまで持つものに使う。
// 返さないので、終わる前に元へ返す（fb_return など）ときはその前に使い終えること。8 バイトに揃えて使う
int sgx_heap_add_region(void *p, uint32_t bytes) {
    const int rc = sgx_hf_add_region(heap_get(), p, bytes);
    sgx_heap_bytes = heap.total;
    return rc;
}
// 【2026-11-06】memset は volatile な関数ポインタ越しに呼ぶ。GCC は「malloc のあとの memset(0)」を calloc に置き換えるので、
// そのまま書くと calloc が自分を末尾で呼び続けて止まらなかった（sgnano_povray が実機で見つけた。-fno-builtin-calloc では止まらない）
static void *(*volatile const calloc_memset)(void *, int, size_t) = memset;
void *calloc(size_t a, size_t b) {
    if ((a && (b > (SIZE_MAX / a)))) {
        errno = ENOMEM;
        return NULL;
    }
    void *p = malloc((a * b));
    if (p)
        calloc_memset(p, 0, (a * b));
    return p;
}
uint32_t sgx_heap_peak(void) {
    return heap.peak;
}
uint32_t sgx_heap_total(void) {
    return heap.total;
}
uint32_t sgx_heap_free_bytes(void) {
    return heap.free_bytes;
}
uint32_t sgx_heap_min_bytes(void) {
    return (heap.min_bytes ? heap.min_bytes : SGNANO_HEAP_MIN);
}

// ---- 終わり ----
void exit(int code) {
    sgx->exit(code);
    for (;;) {
    }
}
void _exit(int code) {
    sgx->exit(code);
    for (;;) {
    }
}
void abort(void) {
    sgx->log("abort\n", 6);
    sgx->exit(134);
    for (;;) {
    }
}
void __assert_func(const char *file, int line, const char *fn,
                   const char *expr) {
    printf("assertion failed: %s (%s:%d %s)\n", expr, file, line,
           (fn ? fn : ""));
    sgx->exit(134);
    for (;;) {
    }
}
// newlib の中身が頼む口
void *_sbrk(ptrdiff_t n) {
    (void)n;
    errno = ENOMEM;
    return (void *)-1;
}

// ---- ファイル（2026-11-06、ABI 4.1 の SDK。fopen / fread / fwrite / fseek / fclose・open / read / write / lseek など C の口）----
// fd 0〜2 は端末（1・2 はこれまでどおりログへ。0 は読むと終わり）。3 から: 読むだけは ra_open / ra_read で必要な所だけ読む
// （大きいファイルも）。書く（O_WRONLY / O_RDWR）ものはヒープに丸ごと持ち、close で write_file して書き戻す（O_APPEND・O_RDWR は
// 初めに read_file で中身を読む）。パスはほかの API と同じ（"A:/dir/name" かプログラムのフォルダからの相対）
#define SGX_FD_MAX 16
typedef struct {
    bool used, wr, dirty;
    sgx_file_t *ra; // 読むだけ
    uint8_t *buf;
    uint32_t len, cap; // 書くもの（ヒープ）
    uint32_t pos;
    char path[200];
} sgx_fd_t;
static sgx_fd_t fds[SGX_FD_MAX];
static int set_errno(int e) { // SGX_E* -> errno
    static const int map[] = {0,       ENOENT, EEXIST, EACCES, ENOTEMPTY,
                              ENOTDIR, EISDIR, EROFS,  ENOSPC, EIO,
                              ENOSYS,  EINVAL, ENOMEM, ENODEV, EBUSY};
    errno =
        ((((e > 0) && (e < (int)(sizeof map / sizeof map[0]))) ? map[e] : EIO));
    return -1;
}
static sgx_fd_t *fd_of(int fd) {
    return (((((fd >= 3) && (fd < SGX_FD_MAX)) && fds[fd].used) ? (&fds[fd])
                                                                : NULL));
}
static bool fd_grow(sgx_fd_t *f, uint32_t need) {
    if ((need <= f->cap))
        return true;
    uint32_t c = ((f->cap ? f->cap : 4096u));
    while ((c < need))
        c = ((((c * 2u) > c) ? (c * 2u) : need));
    uint8_t *b = realloc(f->buf, c);
    if ((!b)) {
        errno = ENOMEM;
        return false;
    }
    if ((c > f->cap))
        memset((b + f->cap), 0, (c - f->cap));
    f->buf = b;
    f->cap = c;
    return true;
}
int _open(const char *path, int flags, int mode) {
    (void)mode;
    int fd = -1;
    for (int i = 3; (i < SGX_FD_MAX); (i++))
        if ((!fds[i].used)) {
            fd = i;
            break;
        }
    if ((fd < 0)) {
        errno = EMFILE;
        return -1;
    }
    sgx_fd_t *f = (&fds[fd]);
    memset(f, 0, sizeof *f);
    snprintf(f->path, sizeof f->path, "%s", path);
    const int acc = ((flags & O_ACCMODE));
    if ((acc == O_RDONLY)) {
        int e = 0;
        f->ra = sgx->ra_open(path, (&e));
        if ((!f->ra))
            return set_errno((e ? e : SGX_ENOENT));
        f->used = true;
        return fd;
    }
    f->wr = true;
    sgx_stat_t st;
    const bool exists = ((sgx->stat(path, (&st)) == 0));
    if ((exists && st.is_dir)) {
        errno = EISDIR;
        return -1;
    }
    if (((!exists) && (!(flags & O_CREAT)))) {
        errno = ENOENT;
        return -1;
    }
    if (((exists && (flags & O_CREAT)) && (flags & O_EXCL))) {
        errno = EEXIST;
        return -1;
    }
    if (((exists && (!(flags & O_TRUNC))) &&
         st.size)) { // 中身を残す（O_APPEND・O_RDWR）
        if ((!fd_grow(f, st.size)))
            return -1;
        uint32_t got = 0;
        const int e = sgx->read_file(path, f->buf, st.size, (&got));
        if (e) {
            free(f->buf);
            return set_errno(e);
        }
        f->len = got;
    }
    f->dirty =
        (((!exists) ||
          (flags &
           O_TRUNC))); // 作る・空にするなら、何も書かなくても close で書く
    if ((flags & O_APPEND))
        f->pos = f->len;
    f->used = true;
    return fd;
}
int _read(int fd, char *p, int n) {
    if ((fd == 0))
        return 0;
    sgx_fd_t *f = fd_of(fd);
    if (((!f) || (n < 0))) {
        errno = EBADF;
        return -1;
    }
    if (f->ra) {
        const uint32_t size = sgx->ra_size(f->ra);
        if ((f->pos >= size))
            return 0;
        const uint32_t k =
            ((((uint32_t)n < (size - f->pos)) ? (uint32_t)n : (size - f->pos)));
        if (sgx->ra_read(f->ra, f->pos, p, k)) {
            errno = EIO;
            return -1;
        }
        f->pos += k;
        return (int)k;
    }
    if ((f->pos >= f->len))
        return 0;
    const uint32_t k =
        ((((uint32_t)n < (f->len - f->pos)) ? (uint32_t)n : (f->len - f->pos)));
    memcpy(p, (f->buf + f->pos), k);
    f->pos += k;
    return (int)k;
}
int _write(int fd, const char *p, int n) {
    if (((fd == 1) || (fd == 2))) {
        sgx->log(p, (unsigned)n);
        return n;
    } // これまでどおり（printf はログへ）
    sgx_fd_t *f = fd_of(fd);
    if ((((!f) || (!f->wr)) || (n < 0))) {
        errno = EBADF;
        return -1;
    }
    if ((!fd_grow(f, (f->pos + (uint32_t)n))))
        return -1;
    memcpy((f->buf + f->pos), p, (size_t)n);
    f->pos += (uint32_t)n;
    if ((f->pos > f->len))
        f->len = f->pos;
    f->dirty = true;
    return n;
}
int _lseek(int fd, int o, int w) {
    sgx_fd_t *f = fd_of(fd);
    if ((!f)) {
        errno = EBADF;
        return -1;
    }
    const int64_t end =
        ((f->ra ? (int64_t)sgx->ra_size(f->ra) : (int64_t)f->len));
    const int64_t at = ((
        ((w == SEEK_SET) ? 0 : ((w == SEEK_CUR) ? (int64_t)f->pos : end)) + o));
    if (((at < 0) || (at > 0x7FFFFFFF))) {
        errno = EINVAL;
        return -1;
    }
    f->pos = (uint32_t)at;
    return (int)at;
}
int _close(int fd) {
    sgx_fd_t *f = fd_of(fd);
    if ((!f)) {
        errno = EBADF;
        return -1;
    }
    int r = 0;
    if (f->ra)
        sgx->ra_close(f->ra);
    if ((f->wr && f->dirty)) {
        const int e = sgx->write_file(
            f->path, (f->buf ? f->buf : (const uint8_t *)""), f->len);
        if (e)
            r = set_errno(e);
    }
    free(f->buf);
    memset(f, 0, sizeof *f);
    return r;
}
int _fstat(int fd, struct stat *st) {
    memset(st, 0, sizeof *st);
    if (((fd >= 0) && (fd < 3))) {
        st->st_mode = S_IFCHR;
        return 0;
    }
    sgx_fd_t *f = fd_of(fd);
    if ((!f)) {
        errno = EBADF;
        return -1;
    }
    st->st_mode = ((S_IFREG | 0644));
    st->st_size = ((f->ra ? (off_t)sgx->ra_size(f->ra) : (off_t)f->len));
    st->st_blksize = 4096;
    return 0;
}
int _stat(const char *path, struct stat *st) {
    sgx_stat_t s;
    memset(st, 0, sizeof *st);
    const int e = sgx->stat(path, (&s));
    if (e)
        return set_errno(e);
    st->st_mode = ((s.is_dir ? (S_IFDIR | 0755) : (S_IFREG | 0644)));
    st->st_size = (off_t)s.size;
    return 0;
}
int _unlink(const char *path) {
    const int e = sgx->remove(path);
    return ((e ? set_errno(e) : 0));
}
int _rename(const char *a, const char *b) {
    const int e = sgx->rename(a, b);
    return ((e ? set_errno(e) : 0));
}
// newlib の rename は _rename を使わず _link + _unlink で付け替えようとする（_link は無い）ので、rename そのものを置く
int rename(const char *a, const char *b) {
    return _rename(a, b);
}
int _link(const char *a, const char *b) {
    (void)a;
    (void)b;
    errno = EMLINK;
    return -1;
}
// 時刻（2026-11-06）: time()・gettimeofday() は API の日時（NTP で合わせた UTC。合わせていなければ既定の日時 + 起動からの時間）
#include <sys/time.h>
int _gettimeofday(struct timeval *tv, void *tz) {
    (void)tz;
    if (tv) {
        const uint64_t us = sgx->utc_us();
        tv->tv_sec = (time_t)(us / 1000000u);
        tv->tv_usec = (suseconds_t)(us % 1000000u);
    }
    return 0;
}
int _isatty(int fd) {
    return (((fd >= 0) && (fd < 3)));
}
int _getpid(void) {
    return 1;
}
int _kill(int pid, int sig) {
    (void)pid;
    (void)sig;
    return -1;
}

// C++ の静的なオブジェクトの後片づけの登録（__cxa_atexit）が見る印（2026-11-06。ふつうは起動のファイル crtbegin が置く）
void *__dso_handle = (&__dso_handle);

// 倍精度の計算の表（sgx_dmath.S が見る）。ファームが 1.1 以上で、表の数が SDK の並び以上なら使い、そうでなければ NULL（素のソフトウェアの計算）
enum {
#define SGX_DF(n) SGX_DF_N_##n,
#include "sgx_dfuncs.inc"
// ABI 5.49: C の関数も同じ表の続きで（sgx_cfuncs.inc）
#define SGX_DFR(n) SGX_DF(n)
#include "sgx_cfuncs.inc"
#undef SGX_DFR
#undef SGX_DF
    SGX_DF_COUNT
};
const void *const *__sgx_dtab;

// 文字列から浮動小数点へ（ABI 5.48、2026-12-18）: --wrap（sgx.cmake）でファームの newlib の版へ。
// 各 SGX が strtod・mprec・gdtoa（約 10KB）を持たないため。5.48 より前のファームはプログラムの
// abi_minor で読み込みを断るので、表の口はいつもある
struct _reent;
double __wrap_strtod(const char *s, char **end);
float __wrap_strtof(const char *s, char **end);
double __wrap__strtod_r(struct _reent *r, const char *s, char **end);
float __wrap__strtof_r(struct _reent *r, const char *s, char **end);
double __wrap_strtod(const char *s, char **end) {
    return sgx->strtod(s, end);
}
float __wrap_strtof(const char *s, char **end) {
    return sgx->strtof(s, end);
}
double __wrap__strtod_r(struct _reent *r, const char *s, char **end) {
    (void)r;
    return sgx->strtod(s, end);
}
float __wrap__strtof_r(struct _reent *r, const char *s, char **end) {
    (void)r;
    return sgx->strtof(s, end);
}
// float から double への変換（2026-12-18）。表（sgx_dfuncs.inc）に無く、libgcc では倍精度の足し算と同じ
// 部品（_arm_addsubdf3.o、約 900 B）にあるので、printf に float を渡すだけで足し算まで入っていた。
// ビットの組み替えだけで済む（非正規化数は正規化し、NaN は静かな NaN にする。ホストの cast と 7,700 万通りで一致）
uint64_t __aeabi_f2d(uint32_t f);
uint64_t __extendsfdf2(uint32_t f) __attribute__((alias("__aeabi_f2d")));
uint64_t __aeabi_f2d(uint32_t f) {
    const uint64_t s = ((uint64_t)(f >> 31)) << 63;
    int e = (int)((f >> 23) & 0xFFu);
    uint32_t m = f & 0x7FFFFFu;
    if ((e == 0xFF)) {
        return (((s | 0x7FF0000000000000ull) | ((uint64_t)m << 29)) |
                (m ? 0x0008000000000000ull : 0u));
    }
    if ((e == 0)) {
        if ((!m))
            return s;
        const int sh = (__builtin_clz(m) - 8);
        m = ((m << sh) & 0x7FFFFFu);
        e = (1 - sh);
    }
    return ((s | ((uint64_t)(e + 896) << 52)) | ((uint64_t)m << 29));
}

void sgx_libc_init(const sgx_api_t *api) {
    __sgx_dtab = 0;
    if (((((api->abi_major >= 2u) || (api->abi_minor >= 1u)) &&
          (api->size >=
           (offsetof(sgx_api_t, double_funcs) + sizeof api->double_funcs))) &&
         api->double_funcs)) {
        unsigned n = 0;
        const void *const *t = api->double_funcs((&n));
        if ((t && (n >= SGX_DF_COUNT)))
            __sgx_dtab = t;
    }
    if ((!__sgx_dtab)) // 下の memset も表を通る。止めるのは sgx_start
        return;
    if (((!sgx_sram_locks) && api->sram_alloc)) {
        uint8_t *lk = (uint8_t *)api->sram_alloc(32u, 32u);
        if (lk) {
            memset(lk, 0, 32u);
            sgx_sram_locks = lk;
        }
    }
}

// newlib の再入用の確保の口（2026-10-31）: strdup・asprintf などは中で _malloc_r を呼ぶ。用意していないと NULL が返った（sgbasic の LOAD が失敗）
struct _reent;
void *_malloc_r(struct _reent *r, size_t n) {
    (void)r;
    return malloc(n);
}
void _free_r(struct _reent *r, void *p) {
    (void)r;
    free(p);
}
void *_realloc_r(struct _reent *r, void *p, size_t n) {
    (void)r;
    return realloc(p, n);
}
void *_calloc_r(struct _reent *r, size_t a, size_t b) {
    (void)r;
    return calloc(a, b);
}

// ---- C++ の例外の置き場（2026-11-06）----
// libsupc++ は例外の頭（__cxa_refcounted_exception）の参照の数を、スレッドの有無を見ずに不可分の命令（LDAEX / STLEX）で
// 増減する（catch の終わりの __gxx_exception_cleanup・exception_ptr・set_terminate）。RP2350 の排他アクセスは SRAM の番地にしか
// 効かず、PSRAM（ヒープ・.bss）では STLEX が失敗し続けてその場で回る（POV-Ray が最初の catch で止まった）。
// そこで例外の置き場だけを SRAM から取る: 256 バイトの枠 16 個の溜め（4KB、初めて投げたときに取る）、大きいもの・溢れは 1 つずつ。
// 頭の大きさは arm-none-eabi の GCC 10.3 の libsupc++ のもの（__cxa_allocate_exception が足す 128、依存の例外は 120）。
// リンクは sgx.cmake の --wrap（libsupc++ の中の呼び出しも差し替わる。緊急用の溜め eh_alloc.o は引き込まれない）
#define EH_HDR 128u
#define EH_DEP 120u
#define EH_SLOT 256u
#define EH_SLOTS 16u
typedef struct {
    uint32_t used;
    // cppcheck-suppress unusedStructMember   // slot を 8 バイトに整列するための詰めもの
    uint32_t pad;
    uint8_t slot[EH_SLOTS][EH_SLOT];
} eh_pool_t;
static eh_pool_t
    *volatile eh_pool; // 2 つのタスクが同時に初めて投げると 1 つ余分に取るが、余りは終わりに返る（害は無い）
void sgx_eh_pool_preinit(void) {
    if ((((!eh_pool) && sgx) && sgx->sram_alloc)) {
        eh_pool_t *p = (eh_pool_t *)sgx->sram_alloc(sizeof *p, 8u);
        if (p) {
            p->used = 0u;
            eh_pool = p;
        }
    }
}

static void *eh_take(size_t n) {
    if ((n <= EH_SLOT)) {
        eh_pool_t *p = eh_pool;
        if ((!p)) {
            p = sgx->sram_alloc(sizeof *p, 8);
            if (p) {
                p->used = 0;
                eh_pool = p;
            }
        }
        if (p) {
            // 印は SRAM にあるので不可分の命令が効く
            uint32_t u = __atomic_load_n((&p->used), __ATOMIC_ACQUIRE);
            while ((u != 0xFFFFu)) {
                const unsigned k = (unsigned)__builtin_ctz((~u));
                if (__atomic_compare_exchange_n(
                        (&p->used), (&u), (u | (1u << k)), false,
                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                    return p->slot[k];
            }
        }
    }
    return sgx->sram_alloc((uint32_t)n, 8);
}
static void eh_give(void *q) {
    eh_pool_t *p = eh_pool;
    uint8_t *base = ((p ? p->slot[0] : NULL));
    const uint8_t *end = ((base ? (base + (EH_SLOTS * EH_SLOT)) : NULL));
    if (((p && ((uint8_t *)q >= base)) && ((uint8_t *)q < end))) {
        const unsigned k = (unsigned)(((uint8_t *)q - base) / EH_SLOT);
        __atomic_fetch_and((&p->used), (~(1u << k)), __ATOMIC_RELEASE);
        return;
    }
    sgx->sram_free(q);
}
void *__wrap___cxa_allocate_exception(size_t thrown);
void __wrap___cxa_free_exception(void *obj);
void *__wrap___cxa_allocate_dependent_exception(void);
void __wrap___cxa_free_dependent_exception(void *d);
void *__wrap___cxa_allocate_exception(size_t thrown) {
    uint8_t *p = eh_take((thrown + EH_HDR));
    if ((!p)) {
        sgx->log("no SRAM for a C++ exception\n", 28);
        abort();
    }
    memset(p, 0, EH_HDR);
    return ((p + EH_HDR));
}
void __wrap___cxa_free_exception(void *obj) {
    eh_give(((uint8_t *)obj - EH_HDR));
}
void *__wrap___cxa_allocate_dependent_exception(void) {
    void *p = eh_take(EH_DEP);
    if ((!p)) {
        sgx->log("no SRAM for a C++ exception\n", 28);
        abort();
    }
    memset(p, 0, EH_DEP);
    return p;
}
void __wrap___cxa_free_dependent_exception(void *d) {
    eh_give(d);
}
