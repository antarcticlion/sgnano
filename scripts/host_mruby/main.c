// ホスト試験用の mruby の実行器（2026-10-16、mruby への差し替え）。
//   host_mruby run file.rb      -- ソースを走らせる（出力は stdout）
// ファイル操作は自前の IO・File・Dir（src/ruby/mrb/rbfile_mrb.c）。共通の層 src/ruby/rbfh.c と
// ホストの下回り scripts/host_ruby/rbfs_host.c（環境変数 RBFS_HOST_ROOT の下のフォルダをドライブに見立てる）を使う。
// Machine は src/ruby/mrb/rbmachine*_mrb.c と scripts/host_ruby/rbmach_host.c（RBM_PPM で FB を画像に）
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <mruby.h>
#include <mruby/compile.h>
#include <mruby/irep.h>
#include <mruby/string.h>
#include "rbfh.h"
#include "alloc.h"
#include "rtos/m33beatos.h"

// ホストには M33BEATOS のタスクが無い。rbterm の sink はタスクごとに持つが、ここでは 1 つ（NULL）で足りる
mb_task_t *mb_self(void) { return NULL; }
uint32_t mb_lock(void) { return 0; }
void mb_unlock(uint32_t saved) { (void)saved; }
// ホスト試験は rbcore_mrb.c（PSRAM のヒープ）をリンクしない。Machine.heap_* の試験は実機で行う
uint32_t rb_core_heap_reserve(uint32_t bytes) { return bytes; }
uint32_t rb_core_heap_total(void) { return 0; }
uint32_t rb_core_heap_free(void) { return 0; }
uint32_t rb_core_heap_min(void) { return 0; }
void rb_heap_stat(uint32_t *total, uint32_t *used, uint32_t *free_, uint32_t *frags) {
    if (total) *total = 0; if (used) *used = 0; if (free_) *free_ = 0; if (frags) *frags = 0;
}

// HEAP_KB を決めたときは、本体と同じ TLSF の割り当て器をホストの配列の上で使う（2026-10-29）。
// 決めていなければ今までどおり libc の malloc/realloc（mruby の既定と同じ）。
static bool heap_tlsf;
static size_t heap_cur, heap_peak;
void *mrb_basic_alloc_func(void *p, size_t size) {
    if (!heap_tlsf) {
        if (size == 0) { free(p); return NULL; }
        return realloc(p, size);
    }
    if (size == 0) { if (p) { heap_cur -= mrbc_alloc_usable_size(p); mrbc_raw_free(p); } return NULL; }
    if (!p) {
        void *q = mrbc_raw_alloc((unsigned)size);
        if (q) { heap_cur += mrbc_alloc_usable_size(q); if (heap_cur > heap_peak) heap_peak = heap_cur; }
        return q;
    }
    const size_t old = mrbc_alloc_usable_size(p);
    void *q = mrbc_raw_realloc(p, (unsigned)size);
    if (q) { heap_cur = heap_cur - old + mrbc_alloc_usable_size(q); if (heap_cur > heap_peak) heap_peak = heap_cur; }
    return q;
}
void mrbc_hal_write(int fd, const void *buf, int n) { (void)fd; (void)buf; (void)n; }
void mrbc_hal_abort(const char *s) {
    if (heap_tlsf) {
        struct MRBC_ALLOC_STATISTICS st; mrbc_alloc_statistics(&st);
        fprintf(stderr, "[heap] ABORT %s used %u free %u peak %lu\n", s ? s : "", st.used, st.free, (unsigned long)heap_peak);
    } else {
        fprintf(stderr, "abort: %s\n", s ? s : "");
    }
    exit(4);
}
void mrbc_hal_init(void) {}
void mrbc_hal_enable_irq(void) {}
void mrbc_hal_disable_irq(void) {}
void mrbc_hal_idle_cpu(void) {}
void mrbc_printf(const char *fstr, ...) { (void)fstr; }

bool rbmachine_mrb_init(mrb_state *mrb);
bool rbkernel_mrb_init(mrb_state *mrb);
bool rbtime_mrb_init(mrb_state *mrb);
bool rbfile_mrb_init(mrb_state *mrb);
bool rbipc_mrb_init(mrb_state *mrb);
// POSIX IPC（2026-12-12）: ホストでは持ち主は 1 つ、止める頼みは来ない
const void *rb_ipc_owner(void) { static char own; return &own; }
bool rb_stop_requested(void) { return false; }
extern const uint8_t rbfile_mrb_prelude_irep[];
void rbm_host_dump(void);

// ---- 本体と共通の口のホストの版 ----
#include "rbterm.h"
// 出力は stdout へ。端末（rbterm.c、2026-10-16）にも流す（Machine.text_get などで画面の中身を確かめられるよう）
int rb_out_write(const void *buf, int n) { fwrite(buf, 1, (size_t)n, stdout); rbterm_echo((const char *)buf, (unsigned)n); return n; }
int rb_err_write(const void *buf, int n) { fwrite(buf, 1, (size_t)n, stderr); return n; }   // STDERR（2026-11-06。CRuby と同じく stderr へ）
unsigned rb_stdin_read(unsigned char *buf, unsigned max) { return (unsigned)fread(buf, 1, max, stdin); }   // ホストの標準入力（試験は入力を流し込む）
void *rb_big_alloc(size_t n) { return malloc(n ? n : 1); }
void rb_big_free(void *p) { free(p); }
void rb_mrb_abort(void) { fprintf(stderr, "mruby abort\n"); exit(3); }
long rb_mrb_time(long *t) { if (t) *t = 0x60000000L; return 0x60000000L; }
// Kernel#system / exec のホストの版（2026-11-03）。本体は sgsh、ホストは /bin/sh。
bool rb_shell_system_run(const char *cmd, int *status) {
    const int r = system(cmd);
    if (r < 0) return false;
    *status = WIFEXITED(r) ? WEXITSTATUS(r) : 128 + WTERMSIG(r);
    return true;
}
void rb_mrb_exit_with_status(int status) { exit(status); }
// mruby-task の HAL（ホスト試験ではタスクを使わずにその場で走らせる）
void mrb_hal_task_init(mrb_state *mrb) { (void)mrb; }
void mrb_hal_task_final(mrb_state *mrb) { (void)mrb; }
void mrb_hal_task_idle_cpu(mrb_state *mrb) { (void)mrb; }
void mrb_hal_task_sleep_us(mrb_state *mrb, mrb_int usec) { (void)mrb; (void)usec; }
void mrb_task_enable_irq(void) {}
void mrb_task_disable_irq(void) {}

static int report(mrb_state *mrb) {
    if (!mrb->exc) return 0;
    mrb_value s = mrb_inspect(mrb, mrb_obj_value(mrb->exc));
    fflush(stdout);
    printf("Exception: %.*s\n", (int)RSTRING_LEN(s), RSTRING_PTR(s));
    mrb->exc = NULL;
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 3 || strcmp(argv[1], "run")) { fprintf(stderr, "usage: %s run file.rb\n", argv[0]); return 2; }
    FILE *f = fopen(argv[2], "rb");
    if (!f) { perror(argv[2]); return 2; }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *src = malloc((size_t)n + 1);
    if (fread(src, 1, (size_t)n, f) != (size_t)n) return 2;
    src[n] = 0;
    fclose(f);

    static uint8_t heap[4u * 1024u * 1024u] __attribute__((aligned(16)));
    const char *hk = getenv("HEAP_KB");
    if (hk) {
        size_t heap_bytes = (size_t)atoi(hk) * 1024u;
        if (heap_bytes > sizeof heap) heap_bytes = sizeof heap;
        mrbc_init_alloc(heap, (unsigned)heap_bytes);
        heap_tlsf = true;
        fprintf(stderr, "[heap] size %lu\n", (unsigned long)heap_bytes);
    }
    mrb_state *mrb = mrb_open();
    if (!mrb) return 2;
    const char *cwd = getenv("RBFS_HOST_CWD");
    if (!rbfh_init(cwd ? cwd : "A:/")) return 2;
    if (!rbterm_open()) return 2;
    rbmachine_mrb_init(mrb);
    rbkernel_mrb_init(mrb);
    rbtime_mrb_init(mrb);
    rbfile_mrb_init(mrb);
    rbipc_mrb_init(mrb);
    mrb_load_irep(mrb, rbfile_mrb_prelude_irep);
    if (report(mrb)) { printf("prelude failed\n"); return 2; }
    mrb_ccontext *c = mrb_ccontext_new(mrb);
    mrb_ccontext_filename(mrb, c, argv[2]);
    mrb_load_nstring_cxt(mrb, src, (size_t)n, c);
    const int rc = report(mrb);
    mrb_ccontext_free(mrb, c);
    rbfh_finish();
    rbm_host_dump();
    fflush(stdout);
    if (heap_tlsf) {
        struct MRBC_ALLOC_STATISTICS st; mrbc_alloc_statistics(&st);
        fprintf(stderr, "[heap] total %u used %u free %u frags %u peak %lu\n", st.total, st.used, st.free,
                st.fragmentation, (unsigned long)heap_peak);
    }
    mrb_close(mrb);
    free(src);
    return rc;
}
