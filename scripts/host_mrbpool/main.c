// 2 つの mruby を、それぞれ別の PSRAM ヒープ（ここではホストの配列）から動かす試し（2026-10-29）。
// mruby 4.0 の割り当ての口 mrb_basic_alloc_func は呼び手を渡さないので、ポインタの番地で持ち主の
// プールを選ぶ。TLSF のプールは mrbc_alloc_pool / mrbc_alloc_set_pool で切り替える。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mruby.h>
#include <mruby/string.h>
#include <mruby/variable.h>
#include <mruby/compile.h>
#include "alloc.h"

// alloc.c の表示と異常終了の口（この試しでは使わない）
void mrbc_hal_write(int fd, const void *buf, int n) { (void)fd; (void)buf; (void)n; }
void mrbc_hal_abort(const char *s) { (void)s; exit(4); }
void mrbc_printf(const char *fstr, ...) { (void)fstr; }
// mruby-task と random の口（ホストの試しではタスクを使わない）
void mrb_task_enable_irq(void) {}
void mrb_task_disable_irq(void) {}
void mrb_hal_task_init(mrb_state *mrb) { (void)mrb; }
void mrb_hal_task_final(mrb_state *mrb) { (void)mrb; }
void mrb_hal_task_idle_cpu(mrb_state *mrb) { (void)mrb; }
void mrb_hal_task_sleep_us(mrb_state *mrb, mrb_int usec) { (void)mrb; (void)usec; }
long rb_mrb_time(long *t) { if (t) *t = 0x60000000L; return 0x60000000L; }
void rb_mrb_abort(void) { fprintf(stderr, "mruby abort\n"); exit(3); }

#define HEAP_BYTES (512u * 1024u)
static uint8_t heap_a[HEAP_BYTES] __attribute__((aligned(16)));
static uint8_t heap_b[HEAP_BYTES] __attribute__((aligned(16)));
static void *pool_a, *pool_b, *cur_pool;
static unsigned errors;

#define FAIL(...) do { printf("NG: " __VA_ARGS__); printf("\n"); errors++; } while (0)

static void *owner(void *p) {
    const uintptr_t a = (uintptr_t)p;
    if (a >= (uintptr_t)heap_a && a < (uintptr_t)heap_a + HEAP_BYTES) return pool_a;
    if (a >= (uintptr_t)heap_b && a < (uintptr_t)heap_b + HEAP_BYTES) return pool_b;
    return cur_pool;
}

void *mrb_basic_alloc_func(void *p, size_t size) {
    void *pool = p ? owner(p) : cur_pool;
    if (pool) mrbc_alloc_set_pool(pool);
    if (size == 0) { if (p) mrbc_raw_free(p); return NULL; }
    if (!p) return mrbc_raw_alloc((unsigned)size);
    return mrbc_raw_realloc(p, (unsigned)size);
}

static int check_exc(mrb_state *mrb, const char *what) {
    if (!mrb->exc) return 0;
    mrb_value s = mrb_inspect(mrb, mrb_obj_value(mrb->exc));
    printf("NG: %s: %.*s\n", what, (int)RSTRING_LEN(s), RSTRING_PTR(s));
    mrb->exc = NULL;
    errors++;
    return 1;
}

static mrb_value run(mrb_state *mrb, void *pool, const char *src, const char *what) {
    cur_pool = pool;
    mrb_value v = mrb_load_string(mrb, src);
    check_exc(mrb, what);
    return v;
}

int main(void) {
    mrbc_init_alloc(heap_a, sizeof heap_a); pool_a = mrbc_alloc_pool();
    cur_pool = pool_a;
    mrb_state *a = mrb_open();
    if (!a) { printf("NG: mrb_open A\n"); return 1; }

    mrbc_init_alloc(heap_b, sizeof heap_b); pool_b = mrbc_alloc_pool();
    cur_pool = pool_b;
    mrb_state *b = mrb_open();
    if (!b) { printf("NG: mrb_open B\n"); return 1; }

    // それぞれの VM で、大きめの文字列とメソッドを作る
    run(a, pool_a, "$A = 'a' * 100000; def f_a(x) = x + 1", "A setup");
    run(b, pool_b, "$B = 'b' * 100000; def f_b(x) = x * 2", "B setup");
    mrb_value ra = run(a, pool_a, "f_a(41)", "A call");
    if (!mrb_fixnum_p(ra) || mrb_fixnum(ra) != 42) FAIL("A method result");
    mrb_value rb = run(b, pool_b, "f_b(21)", "B call");
    if (!mrb_fixnum_p(rb) || mrb_fixnum(rb) != 42) FAIL("B method result");

    // 定数と文字列は VM ごとに別
    cur_pool = pool_a;
    mrb_value sa = mrb_gv_get(a, mrb_intern_lit(a, "$A"));
    if (!mrb_string_p(sa) || RSTRING_LEN(sa) != 100000) FAIL("A string");
    if (mrb_const_defined(a, mrb_obj_value(a->object_class), mrb_intern_lit(a, "B"))) FAIL("A sees B");
    cur_pool = pool_b;
    mrb_value sb = mrb_gv_get(b, mrb_intern_lit(b, "$B"));
    if (!mrb_string_p(sb) || RSTRING_LEN(sb) != 100000) FAIL("B string");
    if (mrb_const_defined(b, mrb_obj_value(b->object_class), mrb_intern_lit(b, "A"))) FAIL("B sees A");

    struct MRBC_ALLOC_STATISTICS sa_stat, sb_stat;
    mrbc_alloc_set_pool(pool_a); mrbc_alloc_statistics(&sa_stat);
    mrbc_alloc_set_pool(pool_b); mrbc_alloc_statistics(&sb_stat);
    if (!sa_stat.used || !sb_stat.used) FAIL("a pool is unused");
    if (sa_stat.total != HEAP_BYTES || sb_stat.total != HEAP_BYTES) FAIL("pool size");
    if ((uintptr_t)sa_stat.free > HEAP_BYTES || (uintptr_t)sb_stat.free > HEAP_BYTES) FAIL("pool free");

    // 片方の VM を閉じても、もう片方はそのまま動く
    cur_pool = pool_a;
    mrb_close(a);
    if (mrb_fixnum(run(b, pool_b, "f_b(21)", "B after A close")) != 42) FAIL("B after A close");
    cur_pool = pool_b;
    mrb_close(b);

    memset(heap_a, 0, sizeof heap_a);
    memset(heap_b, 0, sizeof heap_b);
    printf("mrbpool: 2 VMs in separate 512KB pools, errors %u\n", errors);
    return errors ? 1 : 0;
}
