// mruby 4.0.0 の中核（試作、2026-10-16）。rbcore.h の口を mruby で作る（mruby/c 版は src/ruby/rbcore.c）。フラッシュ。
// 複数インスタンス同時実行対応（2026-11-24）: 最大 RB_VM_MAX 本の独立した mruby VM を並行実行する。
// - メモリ: mruby の割り当ての口 mrb_basic_alloc_func() をここで定義し、mruby/c の割り当て器（alloc.c、TLSF）で
//   各 VM 専用の PSRAM チャンク配列から配る。TLSF の現在プール切替は rb_heap_mx で排他する。
// - コンパイル: mruby 同梱のコンパイラ（yacc）。.rb と .mrb を同じ道で走らせる
// - 実行: mruby-task。mrb_tick() を tick（rbtick.c の 1ms）から 4 回に 1 回、稼働中の全 VM へ送る
// - 出力: MRB_NO_STDIO で組んだので、print / puts / p をここで定義して mrbc_hal_write（rbrun.c の端末）へ
#include "rbcore.h"
#include "rbvm_internal.h"
#include "ipc/ipc.h"
#include <stdio.h>
#include <string.h>
#include <mruby.h>
#include <mruby/array.h>
#include <mruby/compile.h>
#include <mruby/dump.h>
#include <mruby/internal.h>
#include <mruby/irep.h>
#include <mruby/proc.h>
#include <mruby/string.h>
#include <mruby/variable.h>
#include <task.h>
#include <task_hal.h>
#include "alloc.h" // mruby/c の割り当て器（third_party/mrubyc/src/alloc.c）
#include "app/app.h"
#include "storage/sysdisk.h" // デフラグの途中の片付け（2026-11-02）
#include "rtos/m33beatos.h"  // Ruby のタスクの眠り・ヒープ排他
#include "mem/vmem.h"
#include "hardware/xip_cache.h"
#include "psram/psram.h"
#include "sgnano_heap.h"
#include "pico/stdlib.h"

int mrbc_hal_write(int fd, const void *buf,
                   int nbytes); // rbrun.c: Ruby の出力の端末へ
void rb_hal_after_slice(
    void); // rbrun.c: 区切り（アプリのループへ譲る、ESC なら longjmp）
void mrbc_hal_idle_cpu(
    void); // rbrun.c: 走れるタスクが無い（ESC なら longjmp、アプリのループへ 1 周譲る）
bool rbmachine_mrb_init(mrb_state *mrb); // mrb/rbmachine_mrb.c
void rbfh_finish_slot(int slot_id);      // src/ruby/rbfh.c
void rbfh_abandon_slot(
    int slot_id); // src/ruby/rbfh.c（SIGKILL 等で書き出さずに返す）

#define RB_HEAP_MAX_CHUNKS 64u

typedef struct {
    uint8_t *base;
    uint32_t size;
    void *pool;
    bool owned; // true = このモジュールが pmem から取った（終わりに返す）
} rb_heap_chunk_t;

// VM 1 インスタンスの全状態（PSRAM のキャッシュ窓に動的確保）
typedef struct {
    rb_vm_ctx_t ctx; // 先頭: mrb->ud がここを指す
    mrb_state *mrb;
    mrb_value main_task;
    bool have_task;
    volatile bool tick_ready; // true の間だけ ISR から mrb_tick(mrb) を呼ぶ
    rb_heap_chunk_t chunks[RB_HEAP_MAX_CHUNKS];
    unsigned chunks_n;
    uint32_t heap_min;
    uint32_t heap_free_hint;
    uint32_t heap_shrink_skip;
    bool heap_cleanup;
    bool heap_gc;
    bool heap_corrupt;
    unsigned gc_depth;
} rb_vm_state_t;

static rb_vm_state_t *rb_vms[RB_VM_MAX];
static void *rb_vms_u[RB_VM_MAX];
static mb_mutex_t rb_heap_mx;
static bool rb_heap_mx_ready;

static unsigned rb_slot_clamped(void) {
    const int s = rb_vm_slot();
    return ((((s >= 0) && ((unsigned)s < RB_VM_MAX)) ? (unsigned)s : 0u));
}
static rb_vm_state_t *rb_cur_vm(void) {
    return rb_vms[rb_slot_clamped()];
}
// IPC の口の持ち主（ipc.h）。Ruby の VM ごと
const void *rb_ipc_owner(void) {
    return (const void *)rb_cur_vm();
}
#ifdef SGNANO_SGCORE
void rb_core_init_lock(void);
void rb_core_init_lock(void) {
    if ((!rb_heap_mx_ready)) {
        mb_mutex_init((&rb_heap_mx), "rb_heap");
        rb_heap_mx_ready = true;
    }
}
static void heap_lock(void) {
    if ((!rb_heap_mx_ready))
        rb_core_init_lock();
    while ((mb_mutex_lock((&rb_heap_mx), MB_FOREVER) == MB_ERR_INTR)) {
    }
}
static void heap_unlock(void) {
    mb_mutex_unlock((&rb_heap_mx));
}
static void *rb_cached(const void *p) {
    return (void *)p;
}
static void *rb_uncached(const void *p) {
    return (void *)p;
}
static void rb_cache_inval(const void *c, uint32_t n) {
    (void)c, (void)n;
}
#else
static void heap_lock(void) {
    if ((!rb_heap_mx_ready)) {
        const bool held = vmem_lock_take();
        if ((!rb_heap_mx_ready)) {
            mb_mutex_init((&rb_heap_mx), "rb_heap");
            rb_heap_mx_ready = true;
        }
        vmem_lock_give(held);
    }
    // 【2026-12-04、監査 H2-8】シグナルで MB_ERR_INTR が返ると取れていないので、取れるまでやり直す
    while ((mb_mutex_lock((&rb_heap_mx), MB_FOREVER) == MB_ERR_INTR)) {
    }
}
static void heap_unlock(void) {
    mb_mutex_unlock((&rb_heap_mx));
}

static void *rb_cached(const void *p) {
    return (
        (p ? (void *)(((uintptr_t)p - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE)
           : NULL));
}
static void *rb_uncached(const void *p) {
    return (
        (p ? (void *)(((uintptr_t)p - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE)
           : NULL));
}
static uintptr_t rb_xip_off(const void *c) {
    return (((uintptr_t)c - XIP_BASE));
}
static void rb_cache_inval(const void *c, uint32_t n) {
    if (((!c) || (!n)))
        return;
    const uintptr_t off =
        ((rb_xip_off(c) & (~(uintptr_t)(XIP_CACHE_LINE_SIZE - 1u))));
    const uintptr_t end = (((((rb_xip_off(c) + n) + XIP_CACHE_LINE_SIZE) - 1u) &
                            (~(uintptr_t)(XIP_CACHE_LINE_SIZE - 1u))));
    xip_cache_invalidate_range(off, (end - off));
}
#endif

static uint32_t rb_heap_total_locked(const rb_vm_state_t *vm) {
    uint32_t t = 0;
    for (unsigned i = 0; (i < vm->chunks_n); (i++))
        t += vm->chunks[i].size;
    return t;
}
static void rb_heap_refresh_hint_locked(rb_vm_state_t *vm) {
    uint32_t fr = 0;
    for (unsigned i = 0; (i < vm->chunks_n); (i++)) {
        mrbc_alloc_set_pool(vm->chunks[i].pool);
        struct MRBC_ALLOC_STATISTICS st;
        mrbc_alloc_statistics((&st));
        fr += st.free;
    }
    vm->heap_free_hint = fr;
    if (vm->chunks_n)
        mrbc_alloc_set_pool(vm->chunks[0].pool);
}
static rb_heap_chunk_t *rb_heap_owner_in(rb_vm_state_t *vm, const void *p) {
    const uintptr_t a = (uintptr_t)p;
    for (unsigned i = 0; (i < vm->chunks_n); (i++)) {
        const uintptr_t b = (uintptr_t)vm->chunks[i].base;
        if (((a >= b) && (a < (b + vm->chunks[i].size))))
            return (&vm->chunks[i]);
    }
    return NULL;
}
static rb_heap_chunk_t *rb_heap_owner_locked(rb_vm_state_t *pref, const void *p,
                                             rb_vm_state_t **out_vm) {
    if (pref) {
        rb_heap_chunk_t *c = rb_heap_owner_in(pref, p);
        if (c) {
            if (out_vm)
                *out_vm = pref;
            return c;
        }
    }
    for (unsigned s = 0; (s < RB_VM_MAX); (s++)) {
        rb_vm_state_t *vm = rb_vms[s];
        if (((!vm) || (vm == pref)))
            continue;
        rb_heap_chunk_t *c = rb_heap_owner_in(vm, p);
        if (c) {
            if (out_vm)
                *out_vm = vm;
            return c;
        }
    }
    return NULL;
}
static bool rb_heap_add_cached_locked(rb_vm_state_t *vm, uint8_t *base,
                                      uint32_t size, bool owned) {
    if ((((!base) || (size < 1024u)) || (vm->chunks_n >= RB_HEAP_MAX_CHUNKS)))
        return false;
    if ((rb_heap_total_locked(vm) > (SGNANO_HEAP_MAX - size)))
        return false;
    mrbc_init_alloc(base, size);
    vm->chunks[(vm->chunks_n++)] =
        (rb_heap_chunk_t){base, size, mrbc_alloc_pool(), owned};
    rb_heap_refresh_hint_locked(vm);
    return true;
}
static uint32_t rb_chunk_bytes(void) {
#ifdef SGNANO_SGCORE
    extern uint32_t psram_bytes;
    return (psram_bytes ? SGNANO_HEAP_CHUNK : (8u * 1024u));
#else
    return SGNANO_HEAP_CHUNK;
#endif
}
static uint32_t rb_low_bytes(void) {
#ifdef SGNANO_SGCORE
    extern uint32_t psram_bytes;
    return (psram_bytes ? SGNANO_HEAP_LOW : (4u * 1024u));
#else
    return SGNANO_HEAP_LOW;
#endif
}
static bool rb_heap_add_new_locked(rb_vm_state_t *vm, uint32_t bytes) {
    const uint32_t chunk = rb_chunk_bytes();
    bytes = ((((bytes + chunk) - 1u) & (~(chunk - 1u))));
    if ((bytes < chunk))
        bytes = chunk;
    if (((bytes > SGNANO_HEAP_MAX) ||
         (rb_heap_total_locked(vm) > (SGNANO_HEAP_MAX - bytes))))
        return false;
    uint8_t *u = pmem_alloc(bytes, 8, VMEM_HEAP_LOW, "ruby heap");
    if ((!u))
        u = pmem_alloc(bytes, 8, VMEM_HEAP_HIGH, "ruby heap");
    if ((!u))
        return false;
    uint8_t *c = rb_cached(u);
    rb_cache_inval(c, bytes);
    if ((!rb_heap_add_cached_locked(vm, c, bytes, true))) {
        pmem_free(u);
        return false;
    }
    return true;
}
static void rb_heap_maybe_shrink_locked(rb_vm_state_t *vm, bool force) {
    if ((vm->heap_cleanup || vm->heap_gc))
        return;
    if ((vm->heap_free_hint < SGNANO_HEAP_HIGH)) {
        vm->heap_shrink_skip = 0;
        return;
    }
    if (((!force) && ((++vm->heap_shrink_skip) < 16u)))
        return;
    vm->heap_shrink_skip = 0;
    rb_heap_refresh_hint_locked(vm);
    if ((vm->heap_free_hint < SGNANO_HEAP_HIGH))
        return;
    uint32_t total = rb_heap_total_locked(vm);
    for (;;) {
        if ((total <= vm->heap_min))
            break;
        int pick = -1;
        for (unsigned i = 0; (i < vm->chunks_n); (i++)) {
            if (((!vm->chunks[i].owned) ||
                 ((total - vm->chunks[i].size) < vm->heap_min)))
                continue;
            mrbc_alloc_set_pool(vm->chunks[i].pool);
            struct MRBC_ALLOC_STATISTICS st;
            mrbc_alloc_statistics((&st));
            if ((st.used != 0))
                continue;
            pick = (int)i;
            if ((vm->chunks[i].size == SGNANO_HEAP_CHUNK))
                break;
        }
        if ((pick < 0))
            break;
        const rb_heap_chunk_t *c = (&vm->chunks[pick]);
        total -= c->size;
        rb_cache_inval(c->base, c->size);
        pmem_free(rb_uncached(c->base));
        for (unsigned i = (unsigned)pick; ((i + 1u) < vm->chunks_n); (i++))
            vm->chunks[i] = vm->chunks[(i + 1u)];
        vm->chunks_n--;
    }
    rb_heap_refresh_hint_locked(vm);
}
static void *rb_raw_alloc_locked(rb_vm_state_t *vm, uint32_t size) {
    const uint32_t chunk = rb_chunk_bytes();
    if (((!vm->chunks_n) && (!rb_heap_add_new_locked(vm, chunk))))
        return NULL;
    if ((vm->heap_free_hint < rb_low_bytes()))
        (void)rb_heap_add_new_locked(vm, chunk);
    for (;;) {
        for (unsigned i = 0; (i < vm->chunks_n); (i++)) {
            mrbc_alloc_set_pool(vm->chunks[i].pool);
            mrbc_alloc_set_soft_fail(1);
            void *p = mrbc_raw_alloc(size);
            mrbc_alloc_set_soft_fail(0);
            if (p) {
                const uint32_t got = ((mrbc_alloc_usable_size(p) + 4u));
                vm->heap_free_hint =
                    (((got < vm->heap_free_hint) ? (vm->heap_free_hint - got)
                                                 : 0));
                return p;
            }
        }
        const uint32_t want = (((size > 0xFFFFFFE0u) ? size : (size + 32u)));
        const uint32_t add = (((want > chunk) ? want : chunk));
        if ((!rb_heap_add_new_locked(vm, add)))
            return NULL;
    }
}
static void rb_raw_free_locked(rb_vm_state_t *vm, void *p) {
    rb_vm_state_t *owner = NULL;
    rb_heap_chunk_t *c = rb_heap_owner_locked(vm, p, (&owner));
    if (((!c) || (!owner)))
        return;
    mrbc_alloc_set_pool(c->pool);
    const uint32_t got = ((mrbc_alloc_usable_size(p) + 4u));
    mrbc_raw_free(p);
    if ((owner->heap_free_hint <= (0x7FFFFFFFu - got)))
        owner->heap_free_hint += got;
    rb_heap_maybe_shrink_locked(owner, false);
}

void *mrb_basic_alloc_func(void *p, size_t size) {
    heap_lock();
    rb_vm_state_t *vm = rb_cur_vm();
    if ((!vm)) {
        heap_unlock();
        return NULL;
    }
    if ((size == 0)) {
        if (p)
            rb_raw_free_locked(vm, p);
        heap_unlock();
        return NULL;
    }
    if ((!p)) {
        void *q = rb_raw_alloc_locked(
            vm, ((size > 0x7FFFFFF0u) ? 0x7FFFFFF0u : (uint32_t)size));
        heap_unlock();
        return q;
    }
    rb_vm_state_t *owner = NULL;
    rb_heap_chunk_t *c = rb_heap_owner_locked(vm, p, (&owner));
    if (((!c) || (!owner))) {
        heap_unlock();
        return NULL;
    }
    mrbc_alloc_set_pool(c->pool);
    const uint32_t old = mrbc_alloc_usable_size(p);
    if ((size <= old)) {
        heap_unlock();
        return p;
    }
    void *q = rb_raw_alloc_locked(
        owner, ((size > 0x7FFFFFF0u) ? 0x7FFFFFF0u : (uint32_t)size));
    if ((!q)) {
        heap_unlock();
        return NULL;
    }
    memcpy(q, p, old);
    rb_raw_free_locked(owner, p);
    heap_unlock();
    return q;
}

uint32_t rb_core_heap_reserve(uint32_t bytes) {
    heap_lock();
    rb_vm_state_t *vm = rb_cur_vm();
    if ((!vm)) {
        heap_unlock();
        return 0;
    }
    if ((bytes < SGNANO_HEAP_MIN))
        bytes = SGNANO_HEAP_MIN;
    if ((bytes > SGNANO_HEAP_MAX))
        bytes = SGNANO_HEAP_MAX;
    if ((bytes > vm->heap_min))
        vm->heap_min = bytes;
    if (((!vm->chunks_n) && (!rb_heap_add_new_locked(vm, vm->heap_min)))) {
        heap_unlock();
        return 0;
    }
    while ((rb_heap_total_locked(vm) < vm->heap_min)) {
        if ((!rb_heap_add_new_locked(vm, SGNANO_HEAP_CHUNK)))
            break;
    }
    const uint32_t tot = rb_heap_total_locked(vm);
    const uint32_t ret = (((tot < vm->heap_min) ? tot : vm->heap_min));
    heap_unlock();
    return ret;
}
uint32_t rb_core_heap_total(void) {
    heap_lock();
    const rb_vm_state_t *vm = rb_cur_vm();
    const uint32_t r = ((vm ? rb_heap_total_locked(vm) : 0));
    heap_unlock();
    return r;
}
uint32_t rb_core_heap_free(void) {
    heap_lock();
    rb_vm_state_t *vm = rb_cur_vm();
    uint32_t r = 0;
    if (vm) {
        rb_heap_refresh_hint_locked(vm);
        r = vm->heap_free_hint;
    }
    heap_unlock();
    return r;
}
uint32_t rb_core_heap_min(void) {
    const rb_vm_state_t *vm = rb_cur_vm();
    return ((vm ? vm->heap_min : SGNANO_HEAP_MIN));
}

void sgnano_task_nested_slice(mrb_state *mrb) {
    mrb_task *t = (mrb_task *)mrb->task.queues[MRB_TASK_QUEUE_READY];
    if (t)
        t->state.timeslice = MRB_TIMESLICE_TICK_COUNT;
    rb_hal_after_slice();
}

void rb_tick_feed_set(unsigned bit, bool on);

void sgnano_gc_begin(mrb_state *mrb) {
    rb_vm_state_t *vm =
        (((mrb && mrb->ud) ? (rb_vm_state_t *)mrb->ud : rb_cur_vm()));
    if (vm) {
        if (((vm->gc_depth++) == 0))
            vm->heap_gc = true;
    }
    // GC の間は撫でる（監査 M2-12: VM の枠ごとのビット 8+n。全体の数と前の値の控えはやめた）
    rb_tick_feed_set((8u + (unsigned)rb_vm_slot()), true);
}
void sgnano_gc_end(mrb_state *mrb) {
    rb_vm_state_t *vm =
        (((mrb && mrb->ud) ? (rb_vm_state_t *)mrb->ud : rb_cur_vm()));
    bool do_shrink = false;
    if (((vm && vm->gc_depth) && ((--vm->gc_depth) == 0))) {
        vm->heap_gc = false;
        do_shrink = true;
    }
    if (((!vm) || (!vm->gc_depth)))
        rb_tick_feed_set((8u + (unsigned)rb_vm_slot()), false);
    if ((do_shrink && vm)) {
        heap_lock();
        rb_heap_maybe_shrink_locked(vm, true);
        heap_unlock();
    }
}

void rb_heap_stat(uint32_t *total, uint32_t *used, uint32_t *free_,
                  uint32_t *frags) {
    heap_lock();
    rb_vm_state_t *vm = rb_cur_vm();
    uint32_t t = 0, u = 0, f = 0, fr = 0;
    if (vm) {
        vm->heap_corrupt = false;
        for (unsigned i = 0; (i < vm->chunks_n); (i++)) {
            mrbc_alloc_set_pool(vm->chunks[i].pool);
            struct MRBC_ALLOC_STATISTICS st;
            mrbc_alloc_statistics((&st));
            if (mrbc_alloc_pool_corrupt())
                vm->heap_corrupt = true;
            t += st.total;
            u += st.used;
            f += st.free;
            fr += st.fragmentation;
        }
        if (vm->chunks_n)
            mrbc_alloc_set_pool(vm->chunks[0].pool);
    }
    heap_unlock();
    if (total)
        *total = t;
    if (used)
        *used = u;
    if (free_)
        *free_ = f;
    if (frags)
        *frags = fr;
}

// ---- ファイル操作 ----
#include "rbfh.h"
void *rb_big_alloc(size_t n) {
    return pmem_alloc((n ? n : 1u), 8, VMEM_PLANE, "ruby files");
}
void rb_big_free(void *p) {
    if (p)
        pmem_free(p);
}
__attribute__((weak)) unsigned rb_stdin_read(unsigned char *buf, unsigned max) {
    (void)buf;
    (void)max;
    return 0;
}
bool rbfile_mrb_init(mrb_state *mrb);
extern const uint8_t rbfile_mrb_prelude_irep[];

bool rb_core_files_init(const char *cwd, char *err, unsigned errn) {
    rb_vm_state_t *vm = rb_cur_vm();
    if (((!vm) || (!vm->mrb))) {
        snprintf(err, errn, "no VM");
        return false;
    }
    if ((!rbfh_init(cwd))) {
        snprintf(err, errn, "no PSRAM");
        return false;
    }
    rbfile_mrb_init(vm->mrb);
#ifdef SGNANO_SGCORE
    mrb_full_gc(vm->mrb);
#endif
    mrb_load_irep(vm->mrb, rbfile_mrb_prelude_irep);
    if (vm->mrb->exc) {
        mrb_value s = mrb_inspect(vm->mrb, mrb_obj_value(vm->mrb->exc));
        snprintf(err, errn, "prelude: %.*s", (int)RSTRING_LEN(s),
                 RSTRING_PTR(s));
        vm->mrb->exc = NULL;
        return false;
    }
    return true;
}

// ---- 出力 ----
int rb_out_write(const void *buf, int n) {
    return mrbc_hal_write(1, buf, n);
}
int rb_err_write(const void *buf, int n) {
    return mrbc_hal_write(2, buf, n);
}
bool rbkernel_mrb_init(mrb_state *mrb);
bool rbtime_mrb_init(mrb_state *mrb);
bool rbsound_mrb_init(mrb_state *mrb);
bool rbarchive_mrb_init(mrb_state *mrb);
bool rbipc_mrb_init(mrb_state *mrb);
bool rbsocket_mrb_init(mrb_state *mrb);
bool rbsysdisk_mrb_init(mrb_state *mrb);
bool rbmachine_io_mrb_init(mrb_state *mrb);
bool rbsheet_mrb_init(mrb_state *mrb);

// ---- 初めと終わり ----
unsigned rb_core_symtab_bytes(void) {
    return 64u;
}

void rb_core_init(void *heap, uint32_t heap_bytes, void *symtab) {
    (void)symtab;
    const unsigned sl = rb_slot_clamped();
    void *u = pmem_alloc(sizeof(rb_vm_state_t), 8, VMEM_HEAP_HIGH, "ruby vm");
    if ((!u))
        return;
    rb_vm_state_t *vm = rb_cached(u);
    rb_cache_inval(vm, sizeof *vm);
    memset(vm, 0, sizeof *vm);
    vm->heap_min = SGNANO_HEAP_MIN;
    rb_vms_u[sl] = u;
    rb_vms[sl] = vm;

    heap_lock();
    bool ok = false;
    if ((heap && (heap_bytes >= 1024u)))
        ok = rb_heap_add_cached_locked(vm, (uint8_t *)heap, heap_bytes, false);
    else
        ok = rb_heap_add_new_locked(vm, SGNANO_HEAP_MIN);
    heap_unlock();
    if ((!ok)) {
        rb_vms[sl] = NULL;
        rb_vms_u[sl] = NULL;
        rb_cache_inval(vm, sizeof *vm);
        pmem_free(u);
        return;
    }
    mrb_state *mrb = mrb_open();
    if ((!mrb))
        return;
    mrb->ud = (&vm->ctx);
    vm->mrb = mrb;
    rbkernel_mrb_init(mrb);
    rbtime_mrb_init(mrb);
    rbmachine_mrb_init(mrb);
    rbsound_mrb_init(mrb);
    rbarchive_mrb_init(mrb);
    rbipc_mrb_init(mrb);
    rbsocket_mrb_init(mrb);
    rbsysdisk_mrb_init(mrb);
    rbmachine_io_mrb_init(mrb);
    rbsheet_mrb_init(mrb);
    mrb_task_disable_irq();
    vm->tick_ready = true;
    mrb_task_enable_irq();
}

void rb_core_set_argv(int argc, const char *const *argv) {
    rb_vm_state_t *vm = rb_cur_vm();
    if (((!vm) || (!vm->mrb)))
        return;
    mrb_state *mrb = vm->mrb;
    mrb_value a = mrb_ary_new_capa(mrb, argc);
    for (int i = 0; (i < argc); (i++))
        mrb_ary_push(mrb, a, mrb_str_new_cstr(mrb, (argv[i] ? argv[i] : "")));
    mrb_define_global_const(mrb, "ARGV", a);
}

static void rb_release_chunks_locked(rb_vm_state_t *vm) {
    for (unsigned i = 0; (i < vm->chunks_n); (i++)) {
        if ((!vm->chunks[i].owned))
            continue;
        rb_cache_inval(vm->chunks[i].base, vm->chunks[i].size);
        pmem_free(rb_uncached(vm->chunks[i].base));
    }
    vm->chunks_n = 0;
    vm->heap_free_hint = 0;
    vm->heap_min = SGNANO_HEAP_MIN;
}

static bool rb_any_other_vm(unsigned exclude_sl) {
    for (unsigned i = 0; (i < RB_VM_MAX); (i++)) {
        if (((i != exclude_sl) && rb_vms[i]))
            return true;
    }
    return false;
}

static void rb_core_finish_slot(int slot, bool abandon) {
    const unsigned sl =
        ((((slot >= 0) && ((unsigned)slot < RB_VM_MAX)) ? (unsigned)slot : 0u));
    rb_vm_state_t *vm = rb_vms[sl];
    if ((!vm))
        return;
    mrb_task_disable_irq();
    vm->tick_ready = false;
    mrb_task_enable_irq();
    if ((!rb_any_other_vm(sl)))
        sysdisk_work_abort();
    if (abandon)
        rbfh_abandon_slot((int)sl);
    else
        rbfh_finish_slot((int)sl);
    vm->heap_cleanup = true;
    if (((!abandon) && vm->mrb))
        mrb_close(vm->mrb);
    ipc_close_owner(vm); // IPC の口（GC で閉じなかった分・捨てたヒープの分）
    vm->heap_cleanup = false;
    vm->mrb = NULL;
    vm->have_task = false;
    heap_lock();
    rb_release_chunks_locked(vm);
    if ((!rb_any_other_vm(sl)))
        mrbc_cleanup_alloc();
    heap_unlock();
    void *u = rb_vms_u[sl];
    rb_vms[sl] = NULL;
    rb_vms_u[sl] = NULL;
    rb_cache_inval(vm, sizeof *vm);
    if (u)
        pmem_free(u);
}

void rb_core_cleanup(void) {
    rb_core_finish_slot((int)rb_slot_clamped(), false);
}
void rb_core_abandon(void) {
    rb_core_finish_slot((int)rb_slot_clamped(), true);
}
void rb_core_abandon_slot(int slot) {
    rb_core_finish_slot(slot, true);
}

bool rb_core_heap_corrupt(void) {
    const rb_vm_state_t *vm = rb_cur_vm();
    return ((vm ? vm->heap_corrupt : false));
}

bool rb_is_mrb(const uint8_t *p, uint32_t len) {
    return (((len >= 22u) && (!memcmp(p, "RITE0400", 8))));
}

uint8_t *rb_compile(const char *src, uint32_t len, uint32_t *mrb_len, char *err,
                    unsigned errn) {
    rb_vm_state_t *vm = rb_cur_vm();
    mrb_state *mrb = ((vm ? vm->mrb : NULL));
    if ((!mrb)) {
        if (err)
            snprintf(err, errn, "no VM (out of memory)");
        return NULL;
    }
    const int ai = mrb_gc_arena_save(mrb);
    mrb_ccontext *c = mrb_ccontext_new(mrb);
    if ((!c)) {
        if (err)
            snprintf(err, errn, "out of memory (compiler)");
        return NULL;
    }
    c->capture_errors = TRUE;
    struct mrb_parser_state *p = mrb_parse_nstring(mrb, src, len, c);
    uint8_t *bin = NULL;
    if ((!p)) {
        if (err)
            snprintf(err, errn, "out of memory (parser)");
    } else if (p->nerr) {
        if (err)
            snprintf(err, errn, "%u:%d: %s",
                     (unsigned)p->error_buffer[0].lineno,
                     p->error_buffer[0].column,
                     (p->error_buffer[0].message ? p->error_buffer[0].message
                                                 : "syntax error"));
    } else {
        const struct RProc *proc = mrb_generate_code(mrb, p);
        size_t n = 0;
        if ((!proc)) {
            if (err)
                snprintf(err, errn, "could not generate the code");
        } else if (((mrb_dump_irep(mrb, proc->body.irep, 0, (&bin), (&n)) !=
                     MRB_DUMP_OK) ||
                    (!bin))) {
            if (err)
                snprintf(err, errn, "could not write the bytecode");
            bin = NULL;
        } else if (mrb_len)
            *mrb_len = (uint32_t)n;
    }
    if (p)
        mrb_parser_free(p);
    mrb_ccontext_free(mrb, c);
    mrb->exc = NULL;
    mrb_gc_arena_restore(mrb, ai);
    return bin;
}

void rb_free(void *p) {
    rb_vm_state_t *vm = rb_cur_vm();
    if (((p && vm) && vm->mrb))
        mrb_free(vm->mrb, p);
}

bool rb_load(const uint8_t *bin, char *err, unsigned errn) {
    rb_vm_state_t *vm = rb_cur_vm();
    mrb_state *mrb = ((vm ? vm->mrb : NULL));
    if ((!mrb)) {
        if (err)
            snprintf(err, errn, "no VM");
        return false;
    }
    const uint32_t size =
        ((((((uint32_t)bin[8] << 24) | ((uint32_t)bin[9] << 16)) |
           ((uint32_t)bin[10] << 8)) |
          bin[11]));
    mrb_irep *irep = mrb_read_irep_buf(mrb, bin, size);
    if ((!irep)) {
        if (err)
            snprintf(err, errn,
                     "could not load the bytecode (bad file or out of memory)");
        return false;
    }
    struct RProc *proc = mrb_proc_new(mrb, irep);
    mrb_irep_decref(mrb, irep);
    MRB_PROC_SET_TARGET_CLASS(proc, mrb->object_class);
    vm->main_task = mrb_create_task(mrb, proc, mrb_str_new_lit(mrb, "main"),
                                    mrb_nil_value(), mrb_top_self(mrb));
    if (mrb->exc) {
        if (err)
            snprintf(err, errn, "could not create the task");
        mrb->exc = NULL;
        return false;
    }
    mrb_gc_register(mrb, vm->main_task);
    vm->have_task = true;
    return true;
}

bool rb_run_now(const uint8_t *mrb, char *err, unsigned errn) {
    (void)mrb;
    (void)err;
    (void)errn;
    return true;
}

bool rb_repl_eval(const char *src, uint32_t len, bool *more, char *err,
                  unsigned errn) {
    if (more)
        *more = false;
    rb_vm_state_t *vm = rb_cur_vm();
    mrb_state *mrb = ((vm ? vm->mrb : NULL));
    if ((!mrb)) {
        snprintf(err, errn, "no VM");
        return false;
    }
    const int ai = mrb_gc_arena_save(mrb);
    mrb->exc = NULL;
    mrb_ccontext *c = mrb_ccontext_new(mrb);
    if ((!c)) {
        snprintf(err, errn, "out of memory");
        mrb_gc_arena_restore(mrb, ai);
        return false;
    }
    c->capture_errors = TRUE;
    struct mrb_parser_state *p = mrb_parse_nstring(mrb, src, len, c);
    if ((!p)) {
        snprintf(err, errn, "out of memory");
        mrb_ccontext_free(mrb, c);
        mrb_gc_arena_restore(mrb, ai);
        return false;
    }
    if (p->nerr) {
        const char *msg =
            ((p->error_buffer[0].message ? p->error_buffer[0].message
                                         : "syntax error"));
        snprintf(err, errn, "%u:%d: %s", (unsigned)p->error_buffer[0].lineno,
                 p->error_buffer[0].column, msg);
        if (more)
            *more = ((strstr(msg, "unexpected end of file") != NULL));
        mrb_parser_free(p);
        mrb_ccontext_free(mrb, c);
        mrb_gc_arena_restore(mrb, ai);
        return false;
    }
    struct RProc *proc = mrb_generate_code(mrb, p);
    mrb_parser_free(p);
    mrb_ccontext_free(mrb, c);
    if ((!proc)) {
        snprintf(err, errn, "could not generate the code");
        mrb_gc_arena_restore(mrb, ai);
        return false;
    }
    MRB_PROC_SET_TARGET_CLASS(proc, mrb->object_class);
    mrb_value task = mrb_create_task(mrb, proc, mrb_str_new_lit(mrb, "repl"),
                                     mrb_nil_value(), mrb_top_self(mrb));
    if (mrb->exc) {
        mrb_value s = mrb_inspect(mrb, mrb_obj_value(mrb->exc));
        rb_out_write("Exception: ", 11);
        rb_out_write(RSTRING_PTR(s), (int)RSTRING_LEN(s));
        rb_out_write("\n", 1);
        mrb->exc = NULL;
        mrb_gc_arena_restore(mrb, ai);
        return true;
    }
    mrb_gc_register(mrb, task);
    const mrb_sym dormant = mrb_intern_lit(mrb, "DORMANT");
    for (;;) {
        mrb_value r = mrb_task_run_once(mrb);
        mrb_value st = mrb_task_status(mrb, task);
        if ((mrb_symbol_p(st) && (mrb_symbol(st) == dormant)))
            break;
        if (mrb_nil_p(r))
            mrbc_hal_idle_cpu();
        else
            rb_hal_after_slice();
    }
    mrb_value v = mrb_task_value(mrb, task);
    mrb_gc_unregister(mrb, task);
    if (mrb_exception_p(v)) {
        mrb_value s = mrb_inspect(mrb, v);
        rb_out_write("Exception: ", 11);
        rb_out_write(RSTRING_PTR(s), (int)RSTRING_LEN(s));
        rb_out_write("\n", 1);
    } else if ((!mrb_nil_p(v))) {
        mrb_value s = mrb_inspect(mrb, v);
        rb_out_write("=> ", 3);
        rb_out_write(RSTRING_PTR(s), (int)RSTRING_LEN(s));
        rb_out_write("\n", 1);
    }
    mrb_gc_arena_restore(mrb, ai);
    return true;
}

bool rb_vm_run(void) {
    rb_vm_state_t *vm = rb_cur_vm();
    if ((((!vm) || (!vm->mrb)) || (!vm->have_task)))
        return true;
    mrb_state *mrb = vm->mrb;
    const mrb_sym dormant = mrb_intern_lit(mrb, "DORMANT");
    for (;;) {
        mrb_value r = mrb_task_run_once(mrb);
        mrb_value st = mrb_task_status(mrb, vm->main_task);
        if ((mrb_symbol_p(st) && (mrb_symbol(st) == dormant)))
            break;
        if (mrb_nil_p(r))
            mrbc_hal_idle_cpu();
        else
            rb_hal_after_slice();
    }
    mrb_value v = mrb_task_value(mrb, vm->main_task);
    if (mrb_exception_p(v)) {
        mrb_value s = mrb_inspect(mrb, v);
        rb_err_write("Exception: ", 11);
        rb_err_write(RSTRING_PTR(s), (int)RSTRING_LEN(s));
        rb_err_write("\n", 1);
        return false;
    }
    return true;
}

void mrbc_hal_abort(const char *s);
void rb_mrb_abort(void) {
    mrbc_hal_abort("mruby abort");
    for (;;) {
    }
}
long rb_mrb_time(long *t) {
    const long v = (((long)(time_us_64() / 1000000u) + 0x60000000L));
    if (t)
        *t = v;
    return v;
}

// ---- tick（rbtick.c の割り込みから 1ms ごと）----
void rb_vm_tick(void) {
    static unsigned n;
    if (((++n) < MRB_TICK_UNIT))
        return;
    n = 0;
    for (unsigned i = 0; (i < RB_VM_MAX); (i++)) {
        rb_vm_state_t *vm = rb_vms[i];
        if (((vm && vm->tick_ready) && vm->mrb))
            mrb_tick(vm->mrb);
    }
}

void mrb_hal_task_init(mrb_state *mrb) {
    (void)mrb;
}
void mrb_hal_task_final(mrb_state *mrb) {
    (void)mrb;
}
void mrb_hal_task_idle_cpu(mrb_state *mrb) {
    (void)mrb;
    (void)mb_sleep_us(1000);
}
void mrb_hal_task_sleep_us(mrb_state *mrb, mrb_int usec) {
    (void)mrb;
    const uint64_t end = ((time_us_64() + (uint64_t)usec));
    while ((time_us_64() < end)) {
        const uint64_t now = time_us_64();
        const uint64_t left = ((end - now));
        (void)mb_sleep_us((int64_t)((left > 1000u) ? 1000u : left));
    }
}
