// sgcore の MicroPython ヘッドレス SMP 実行エンジン（2026-12-20）。
// build_micropython/rp2350/libmicropython.a を最大 PY_MAX_INST 本並行で走らせる。
// PSRAM があるときはキャッシュ窓、無いときは SRAM のみで動作する。
#include "sgcore.h"
#include <m33beatos.h>
#include <stdio.h>
#include <string.h>
#include "gpio/userio.h"
#include "ipc/ipc.h"
#include "mem/vmem.h"
#include "pico/stdlib.h"
#include "psram/psram.h"
#include "python/prelude.h"
#include "python/pyrun.h"
#include "python/sgnano_py.h"
#include "ruby/rbfs.h"
#include "ruby/rbpath.h"
#include "ruby/rbterm.h"
#include "sgx_api.h"
#include "sgnano_heap.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "py/builtin.h"
#include "py/compile.h"
#include "py/gc.h"
#include "py/lexer.h"
#include "py/mperrno.h"
#include "py/mphal.h"
#include "py/mpprint.h"
#include "py/mpstate.h"
#include "py/nlr.h"
#include "py/runtime.h"
#include "py/stackctrl.h"
#include "shared/runtime/pyexec.h"
#pragma GCC diagnostic pop

#define PY_MAX_INST 4u
#define PY_STACK_PSRAM (64u * 1024u)
#define PY_STACK_SRAM (24u * 1024u)
#define PY_HEAP_INIT_PSRAM SGNANO_HEAP_MIN
#define PY_HEAP_INIT_SRAM (32u * 1024u)
#define PY_GC_AREAS 72u

static void py_err_print_strn(void *data, const char *str, size_t len) {
    (void)data;
    rbterm_write_err(str, (unsigned)len);
}
const mp_print_t sgnano_py_error_print = {NULL, py_err_print_strn};

typedef struct py_slot py_slot_t;

typedef struct {
    mp_state_ctx_t mp_state;
    py_slot_t *slot;
    uint8_t *heap, *stack;
    uint32_t stack_bytes;
    char *stack_top;
    void *gc_areas[PY_GC_AREAS];
    uint32_t heap_init_bytes, heap_min, gc_area_bytes;
    uint32_t hook_count;
    bool shrink_tried, shrink_allowed, in_gc;
    char *src;
    uint32_t src_len;
    char cwd[264];
    char name[64];
    volatile int intr_char;
    bool repl_after, compile_only;
    char argv[4][100];
    int argc;
    rbterm_sink_t sink;
    bool has_sink;
    char os_err[128];
} py_inst_t;

struct py_slot {
    mb_task_t tcb;
    py_inst_t *inst;
    volatile bool used;
    volatile bool done;
    volatile bool stop_req;
    volatile bool suspended;
    volatile bool vm_up;
    volatile bool executing;
    int exit_code;
};

static mb_mutex_t py_mx;
static py_slot_t py_slots[PY_MAX_INST];
static volatile int py_fg_child = -1;

void py_init(void) {
    mb_mutex_init((&py_mx), "py");
}

static void plock(void) {
    mb_mutex_lock_always((&py_mx));
}
static void punlock(void) {
    (void)mb_mutex_unlock((&py_mx));
}

static py_slot_t *py_cur_slot(void) {
    const mb_task_t *self = mb_self();
    if ((!self))
        return NULL;
    for (unsigned i = 0; (i < PY_MAX_INST); (i++)) {
        if ((py_slots[i].inst && ((&py_slots[i].tcb) == self)))
            return (&py_slots[i]);
    }
    return NULL;
}

static py_inst_t *py_cur(void) {
    py_slot_t *s = py_cur_slot();
    return ((s ? s->inst : NULL));
}

// MicroPython コアが現在タスクの VM 状態を取る口
mp_state_ctx_t *mp_get_state_ctx(void) {
    py_inst_t *p = py_cur();
    return ((p ? (&p->mp_state) : NULL));
}

const void *py_ipc_owner(void) {
    return py_cur();
}

// ---- GC ヒープ拡張・縮小 ----
void *sgnano_py_gc_heap_alloc(size_t bytes) {
    py_inst_t *p = py_cur();
    if ((!p))
        return NULL;
    if ((p->gc_area_bytes >= SGNANO_HEAP_MAX))
        return NULL;
    unsigned slot = PY_GC_AREAS;
    for (unsigned i = 0; (i < PY_GC_AREAS); (i++)) {
        if ((!p->gc_areas[i])) {
            slot = i;
            break;
        }
    }
    if ((slot >= PY_GC_AREAS))
        return NULL;
    if ((bytes > (SGNANO_HEAP_MAX - p->gc_area_bytes)))
        return NULL;
    void *ptr = pmem_alloc(bytes, 8u, VMEM_PLANE, "python gc");
    if ((!ptr))
        return NULL;
    p->gc_areas[slot] = ptr;
    p->gc_area_bytes += (uint32_t)bytes;
    return ptr;
}

void sgnano_py_gc_heap_free(void *ptr) {
    py_inst_t *p = py_cur();
    if (((!p) || (!ptr)))
        return;
    for (unsigned i = 0; (i < PY_GC_AREAS); (i++)) {
        if ((p->gc_areas[i] == ptr)) {
            const size_t sz = pmem_block_size(ptr);
            p->gc_areas[i] = NULL;
            if ((p->gc_area_bytes >= sz))
                p->gc_area_bytes -= (uint32_t)sz;
            (void)pmem_free(ptr);
            return;
        }
    }
}

int sgnano_py_gc_can_shrink(const void *area) {
    const py_inst_t *p = py_cur();
    if (((!p) || (!p->shrink_allowed) || (area == p->heap)))
        return 0;
    return ((p->gc_area_bytes > p->heap_min) ? 1 : 0);
}

size_t gc_get_max_new_split(void) {
    const py_inst_t *p = py_cur();
    if (((!p) || (p->gc_area_bytes >= SGNANO_HEAP_MAX)))
        return 0;
    const size_t avail = (SGNANO_HEAP_MAX - p->gc_area_bytes);
    const size_t n = pmem_free_largest();
    const size_t m = ((n > 8192u) ? (n - 8192u) : 0u);
    return ((m < avail) ? m : avail);
}

static void py_heap_add_area(void) {
    const size_t chunk = (psram_bytes ? SGNANO_HEAP_CHUNK : (16u * 1024u));
    void *ptr = sgnano_py_gc_heap_alloc(chunk);
    if (ptr)
        gc_add(ptr, ((uint8_t *)ptr + chunk));
}

uint32_t sgnano_py_heap_reserve(uint32_t bytes) {
    py_inst_t *p = py_cur();
    if ((!p))
        return 0;
    if ((bytes < p->heap_init_bytes))
        bytes = p->heap_init_bytes;
    if ((bytes > SGNANO_HEAP_MAX))
        bytes = SGNANO_HEAP_MAX;
    if ((bytes > p->heap_min))
        p->heap_min = bytes;
    if ((!p->slot->vm_up))
        return p->gc_area_bytes;
    while ((p->gc_area_bytes < p->heap_min)) {
        const uint32_t before = p->gc_area_bytes;
        py_heap_add_area();
        if ((p->gc_area_bytes == before))
            break;
    }
    return p->gc_area_bytes;
}
uint32_t sgnano_py_heap_min(void) {
    const py_inst_t *p = py_cur();
    return ((p ? p->heap_min : 0));
}
uint32_t sgnano_py_heap_total(void) {
    const py_inst_t *p = py_cur();
    return ((p ? p->gc_area_bytes : 0));
}
uint32_t sgnano_py_heap_used(void) {
    gc_info_t i;
    gc_info_fast((&i));
    return (uint32_t)i.used;
}
uint32_t sgnano_py_heap_free_bytes(void) {
    gc_info_t i;
    gc_info_fast((&i));
    return (uint32_t)i.free;
}

void sgnano_py_vm_hook_loop(void) {
    py_inst_t *p = py_cur();
    if ((!p))
        return;
    if ((((++p->hook_count) & 0x3FFu) != 0u))
        return;
    if (((!p->slot->vm_up) || p->in_gc))
        return;
    gc_info_t info;
    gc_info_fast((&info));
    const uint32_t low = (psram_bytes ? SGNANO_HEAP_LOW : (8u * 1024u));
    const uint32_t high = (psram_bytes ? SGNANO_HEAP_HIGH : (32u * 1024u));
    if ((p->gc_area_bytes < p->heap_min)) {
        (void)sgnano_py_heap_reserve(p->heap_min);
    } else if ((info.free < low)) {
        p->in_gc = true;
        gc_collect();
        p->in_gc = false;
        gc_info_fast((&info));
        if ((info.free < low))
            py_heap_add_area();
    } else if ((((info.free >= high) && (p->gc_area_bytes > p->heap_min)) &&
                (!p->shrink_tried))) {
        p->shrink_tried = true;
        p->shrink_allowed = true;
        p->in_gc = true;
        gc_collect();
        p->in_gc = false;
        p->shrink_allowed = false;
    } else if ((info.free < high)) {
        p->shrink_tried = false;
    }
}

void sgnano_py_set_interrupt_char(int c) {
    py_inst_t *p = py_cur();
    if ((!p))
        return;
    p->intr_char = c;
    p->slot->executing = ((c >= 0));
}

bool sgnano_py_stop_requested(void) {
    const py_slot_t *s = py_cur_slot();
    return ((s ? s->stop_req : false));
}

// ---- MicroPython コアフック ----
void gc_collect(void) {
    const py_inst_t *p = py_cur();
    if ((!p))
        return;
    void *dummy;
    gc_collect_start();
    gc_collect_root((&dummy), (((uintptr_t)p->stack_top - (uintptr_t)(&dummy)) /
                               sizeof(void *)));
    gc_collect_end();
}

mp_lexer_t *mp_lexer_new_from_file(qstr filename) {
    const char *name = qstr_str(filename);
    bool is_dir = false;
    uint32_t size = 0;
    if (((((!name) || (!(*name))) ||
          sgnano_py_os_stat(name, (&is_dir), (&size), NULL)) ||
         is_dir))
        mp_raise_OSError(MP_ENOENT);
    char *buf = m_new(char, (size + 1u));
    uint32_t got = 0;
    if (sgnano_py_os_read_file(name, buf, size, (&got))) {
        m_free(buf);
        mp_raise_OSError(MP_EIO);
    }
    return mp_lexer_new_from_str_len(filename, buf, got, (size + 1u));
}

mp_import_stat_t mp_import_stat(const char *path) {
    bool is_dir = false;
    uint32_t size = 0;
    if ((((!path) || (!(*path))) ||
         sgnano_py_os_stat(path, (&is_dir), (&size), NULL)))
        return MP_IMPORT_STAT_NO_EXIST;
    return ((is_dir ? MP_IMPORT_STAT_DIR : MP_IMPORT_STAT_FILE));
}

void nlr_jump_fail(void *val) {
    (void)val;
    printf("[python] nlr_jump_fail\n");
    for (;;)
        (void)mb_sleep_us(100000);
}

void MP_NORETURN __fatal_error(const char *msg) {
    printf("[python] fatal: %s\n", (msg ? msg : "?"));
    for (;;)
        (void)mb_sleep_us(100000);
}

uint64_t mp_hal_time_ns(void) {
    return ((uint64_t)mb_now_us() * 1000u);
}

// ---- 端末・時間・キー ----
void sgnano_py_term_write(const char *s, size_t n) {
    rbterm_write(s, (unsigned)n);
}
void sgnano_py_term_write_err(const char *s, size_t n) {
    rbterm_write_err(s, (unsigned)n);
}
unsigned sgnano_py_term_cols(void) {
    return 80u;
}
unsigned sgnano_py_term_rows(void) {
    return rbterm_rows();
}
uint32_t sgnano_py_ms(void) {
    return (uint32_t)(mb_now_us() / 1000u);
}
uint32_t sgnano_py_us(void) {
    return (uint32_t)mb_now_us();
}
void sgnano_py_delay_us(uint32_t us) {
    const py_slot_t *s = py_cur_slot();
    const uint64_t end = (mb_now_us() + us);
    while ((mb_now_us() < end)) {
        if ((s && s->stop_req))
            break;
        const uint64_t rem = (end - mb_now_us());
        if ((rem > 2000u))
            (void)mb_sleep_us(2000u);
        else
            (void)mb_sleep_us((uint32_t)rem);
    }
}

int sgnano_py_key_read(void) {
    const py_slot_t *s = py_cur_slot();
    if (rbterm_sink_has_in()) {
        unsigned char c = 0;
        const int r = rbterm_sink_read((&c), 1u);
        if ((r <= 0))
            return 0x04; // Ctrl-D (EOF)
        if ((c == '\n'))
            return '\r';
        return c;
    }
    for (;;) {
        if ((s && s->stop_req))
            return 0x03;
        const int k = rbm_key(false);
        if ((k > 0))
            return k;
        (void)mb_sleep_us(5000u);
    }
}

int sgnano_py_key_read_nb(void) {
    if (rbterm_sink_has_in()) {
        unsigned char c = 0;
        const int r = rbterm_sink_read((&c), 1u);
        if ((r <= 0))
            return -1;
        return c;
    }
    return rbm_key(false);
}

int sgnano_py_key_read_line(void) {
    return sgnano_py_key_read();
}

// ---- ファイル / OS モジュール ----
static bool py_abs(const char *path, char *out, unsigned n) {
    const py_inst_t *p = py_cur();
    const char *cwd = ((p && p->cwd[0]) ? p->cwd : "S:/");
    return rb_path_resolve(cwd, ((path && (*path)) ? path : "."), out, n);
}
bool py_path_abs(const char *path, char *out, unsigned n) {
    return py_abs(path, out, n);
}
bool sgnano_py_abs_path(const char *path, char *out, unsigned n) {
    return py_abs(path, out, n);
}

static int py_os_fail(rbfs_err_t e) {
    py_inst_t *p = py_cur();
    if (p)
        snprintf(p->os_err, sizeof p->os_err, "%s", rbfs_strerror(e));
    switch (e) {
    case RBFS_ENOENT:
        return MP_ENOENT;
    case RBFS_EEXIST:
        return MP_EEXIST;
    case RBFS_EISDIR:
        return MP_EISDIR;
    case RBFS_ENOTDIR:
        return MP_ENOTDIR;
    case RBFS_EINVAL:
        return MP_EINVAL;
    case RBFS_EROFS:
        return MP_EROFS;
    default:
        return MP_EIO;
    }
}

const char *sgnano_py_os_error(void) {
    const py_inst_t *p = py_cur();
    return ((p && p->os_err[0]) ? p->os_err : "I/O error");
}

int sgnano_py_os_getcwd(char *buf, unsigned n) {
    const py_inst_t *p = py_cur();
    snprintf(buf, n, "%s", ((p && p->cwd[0]) ? p->cwd : "S:/"));
    return 0;
}

int sgnano_py_os_stat(const char *path, bool *is_dir, uint32_t *size,
                      uint32_t *mtime) {
    char abs[264];
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_fail(RBFS_EINVAL);
    rbfs_st_t st;
    const rbfs_err_t e = rbfs_stat_ex(abs, (&st));
    if ((e != RBFS_OK))
        return py_os_fail(e);
    if (is_dir)
        *is_dir = st.is_dir;
    if (size)
        *size = st.size;
    if (mtime)
        *mtime = st.mtime;
    return 0;
}

typedef struct {
    sgnano_py_dirent_cb cb;
    void *user;
} py_list_ctx_t;

static void py_list_cb(const char *name, unsigned name_len, bool is_dir,
                       uint32_t size, void *user) {
    py_list_ctx_t *c = user;
    c->cb(name, name_len, is_dir, size, c->user);
}

int sgnano_py_os_list(const char *path, sgnano_py_dirent_cb cb, void *user) {
    char abs[264];
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_fail(RBFS_EINVAL);
    py_list_ctx_t ctx = {cb, user};
    const rbfs_err_t e = rbfs_list(abs, py_list_cb, (&ctx));
    return ((e == RBFS_OK) ? 0 : py_os_fail(e));
}

int sgnano_py_os_remove(const char *path) {
    char abs[264];
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_fail(RBFS_EINVAL);
    const rbfs_err_t e = rbfs_delete(abs);
    return ((e == RBFS_OK) ? 0 : py_os_fail(e));
}

int sgnano_py_os_rename(const char *from, const char *to) {
    char a[264], b[264];
    if (((!py_abs(from, a, sizeof a)) || (!py_abs(to, b, sizeof b))))
        return py_os_fail(RBFS_EINVAL);
    const rbfs_err_t e = rbfs_rename(a, b);
    return ((e == RBFS_OK) ? 0 : py_os_fail(e));
}

int sgnano_py_os_mkdir(const char *path) {
    char abs[264];
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_fail(RBFS_EINVAL);
    const rbfs_err_t e = rbfs_mkdir(abs);
    return ((e == RBFS_OK) ? 0 : py_os_fail(e));
}

int sgnano_py_os_read_file(const char *path, void *buf, uint32_t max,
                           uint32_t *got) {
    char abs[264];
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_fail(RBFS_EINVAL);
    uint32_t n = 0;
    const rbfs_err_t e = rbfs_read(abs, (uint8_t *)buf, max, (&n));
    if ((e != RBFS_OK))
        return py_os_fail(e);
    if (got)
        *got = n;
    return 0;
}

int sgnano_py_os_write_file(const char *path, const void *buf, uint32_t len) {
    char abs[264];
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_fail(RBFS_EINVAL);
    const rbfs_err_t e = rbfs_write(abs, (const uint8_t *)buf, len);
    return ((e == RBFS_OK) ? 0 : py_os_fail(e));
}

// ---- システム情報（ヘッドレス SMP）----
uint32_t sgnano_py_core_id(void) {
    return mb_core_id();
}
void sgnano_py_core_stat(rbm_core_stat_t *o, uint32_t *sub_pct_x10,
                         uint32_t *sub_us) {
    if (o)
        memset(o, 0, sizeof *o);
    if (sub_pct_x10)
        *sub_pct_x10 = 0;
    if (sub_us)
        *sub_us = 0;
}
void sgnano_py_core_stat_wait(uint32_t *wait_pct_x10, uint32_t *wait_us) {
    if (wait_pct_x10)
        *wait_pct_x10 = 0;
    if (wait_us)
        *wait_us = 0;
}
unsigned sgnano_py_task_info(rbm_task_info_t *out, unsigned max) {
    unsigned n = 0;
    for (mb_task_t *t = mb_task_first(); t; (t = t->all_next)) {
        if ((out && (n < max))) {
            rbm_task_info_t *d = (&out[n]);
            memset(d, 0, sizeof *d);
            snprintf(d->name, sizeof d->name, "%s", (t->name ? t->name : "?"));
            d->state = (uint8_t)t->state;
            d->prio = (uint8_t)t->prio;
            d->base_prio = (uint8_t)t->base_prio;
            d->current = (t->on_core >= 0);
            d->suspended = (t->suspended != 0);
            d->stack_size = t->stack_size;
            d->stack_unused = mb_stack_unused(t);
            d->run_us = (uint32_t)t->run_us;
            d->switches = t->switches;
            d->core = (uint8_t)((t->on_core >= 0) ? t->on_core : 0);
        }
        n++;
    }
    return n;
}
void sgnano_py_sys_info(rbm_sys_info_t *o) {
    if ((!o))
        return;
    memset(o, 0, sizeof *o);
    mem_stat_t sm;
    mem_stat(false, (&sm));
    o->uptime_s = (uint32_t)(mb_now_us() / 1000000u);
    o->mem_free = sm.free;
    o->mem_largest = sm.largest;
}

// ---- 実行本体 ----
static void run_source(py_inst_t *p, const char *src, uint32_t len,
                       bool timed) {
    py_slot_t *s = p->slot;
    nlr_buf_t nlr;
    const bool compile_only = ((timed && p->compile_only));
    if (timed) {
        s->exit_code = 0;
        sgnano_py_set_interrupt_char(3);
    }
    s->executing = true;
    if ((nlr_push((&nlr)) == 0)) {
        mp_lexer_t *lex =
            mp_lexer_new_from_str_len(MP_QSTR__lt_stdin_gt_, src, len, 0);
        const qstr source_name = lex->source_name;
        mp_parse_tree_t tree = mp_parse(lex, MP_PARSE_FILE_INPUT);
        mp_obj_t fun = mp_compile((&tree), source_name, false);
        if ((!compile_only)) {
            mp_call_function_0(fun);
            mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);
        }
        nlr_pop();
    } else {
        mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_CLEAR_EXCEPTIONS);
        mp_obj_print_exception((&sgnano_py_error_print),
                               MP_OBJ_FROM_PTR(nlr.ret_val));
        s->exit_code = 1;
    }
    if (timed)
        sgnano_py_set_interrupt_char(-1);
    s->executing = false;
}

static void py_task(void *arg) {
    py_slot_t *s = arg;
    py_inst_t *p = s->inst;
    if (s->stop_req) {
        s->done = true;
        return;
    }
    if (p->has_sink)
        rbterm_bind_task(mb_self(), p->sink.out, p->sink.in, p->sink.user);
    gc_init(p->heap, (p->heap + p->heap_init_bytes));
    mp_init();
    mp_stack_set_top(p->stack_top);
    const uint32_t margin = (psram_bytes ? (12u * 1024u) : (4u * 1024u));
    mp_stack_set_limit((p->stack_bytes - margin));
    mp_obj_list_init(MP_OBJ_TO_PTR(mp_sys_argv), 0);
    for (int i = 0; (i < p->argc); (i++))
        mp_obj_list_append(mp_sys_argv,
                           mp_obj_new_str(p->argv[i], strlen(p->argv[i])));
    s->vm_up = true;
    run_source(p, py_prelude, (sizeof(py_prelude) - 1u), false);
    if (p->src) {
        if ((!s->stop_req))
            run_source(p, p->src, p->src_len, true);
        if (((!s->stop_req) && p->repl_after))
            pyexec_friendly_repl();
    } else if ((!s->stop_req)) {
        pyexec_friendly_repl();
    }
    s->executing = false;
    s->vm_up = false;
    gc_sweep_all();
    mp_deinit();
    ipc_close_owner(p);
    userio_pio2_release(-2);
    userio_mculink_release(-2);
    rbterm_unbind_task(mb_self());
    s->done = true;
}

static void py_free_inst(py_inst_t *p) {
    if ((!p))
        return;
    for (unsigned i = 0; (i < PY_GC_AREAS); (i++)) {
        if (p->gc_areas[i]) {
            (void)pmem_free(p->gc_areas[i]);
            p->gc_areas[i] = NULL;
        }
    }
    if (p->heap)
        (void)pmem_free(p->heap);
    if (p->stack)
        (void)pmem_free(p->stack);
    if (p->src)
        (void)pmem_free(p->src);
    (void)pmem_free(p);
}

static void py_sched_kbd_intr(py_slot_t *s) {
    if (((!s) || (!s->inst) || (!s->vm_up)))
        return;
    mp_state_ctx_t *st = (&s->inst->mp_state);
    st->vm.mp_kbd_exception.traceback_data = NULL;
    if ((!st->thread.mp_pending_exception)) {
        st->thread.mp_pending_exception =
            MP_OBJ_FROM_PTR((&st->vm.mp_kbd_exception));
    }
}

// ---- シェル子の口（pyrun.h）----
int py_open_child_ex(const py_child_opts_t *o, const char **why) {
    if ((!o)) {
        if (why)
            *why = "invalid options";
        return -1;
    }
    plock();
    int id = -1;
    for (unsigned i = 0; (i < PY_MAX_INST); (i++)) {
        if ((!py_slots[i].used)) {
            py_slots[i].used = true;
            py_slots[i].inst = NULL;
            py_slots[i].done = false;
            py_slots[i].stop_req = false;
            py_slots[i].suspended = false;
            py_slots[i].vm_up = false;
            py_slots[i].executing = false;
            py_slots[i].exit_code = 0;
            id = (int)i;
            break;
        }
    }
    punlock();
    if ((id < 0)) {
        if (why)
            *why = "too many MicroPython instances";
        return -1;
    }

    py_slot_t *s = (&py_slots[id]);
    py_inst_t *p = pmem_alloc(sizeof *p, 8u, VMEM_HEAP_HIGH, "python inst");
    if ((!p)) {
        if (why)
            *why = "no memory for MicroPython";
        s->used = false;
        return -1;
    }
    memset(p, 0, sizeof *p);
    p->slot = s;
    p->intr_char = -1;
    snprintf(p->cwd, sizeof p->cwd, "%s",
             ((o->cwd && o->cwd[0]) ? o->cwd : "S:/"));
    snprintf(p->name, sizeof p->name, "%s",
             ((o->name && o->name[0]) ? o->name : "REPL"));
    p->compile_only = o->compile_only;
    p->repl_after = o->repl_after;
    if (o->sink) {
        p->sink = *o->sink;
        p->has_sink = true;
    }
    int ac = ((o->argc > 4) ? 4 : o->argc);
    if ((ac < 0))
        ac = 0;
    p->argc = ac;
    for (int i = 0; (i < ac); (i++))
        snprintf(p->argv[i], sizeof p->argv[i], "%s",
                 (o->argv[i] ? o->argv[i] : ""));

    if (o->text) {
        p->src = pmem_alloc((o->text_len + 1u), 8u, VMEM_PLANE, "python src");
        if ((!p->src)) {
            if (why)
                *why = "no memory for Python source";
            py_free_inst(p);
            s->used = false;
            return -1;
        }
        memcpy(p->src, o->text, o->text_len);
        p->src[o->text_len] = 0;
        p->src_len = o->text_len;
    } else if (((!o->repl) && o->path && o->path[0])) {
        const uint32_t sz = (o->size ? o->size : 1u);
        p->src = pmem_alloc((sz + 1u), 8u, VMEM_PLANE, "python src");
        if ((!p->src)) {
            if (why)
                *why = "no memory for Python source";
            py_free_inst(p);
            s->used = false;
            return -1;
        }
        uint32_t got = 0;
        const rbfs_err_t e = rbfs_read(o->path, (uint8_t *)p->src, sz, (&got));
        if ((e != RBFS_OK)) {
            if (why)
                *why = rbfs_strerror(e);
            py_free_inst(p);
            s->used = false;
            return -1;
        }
        p->src[got] = 0;
        p->src_len = got;
    }

    p->heap_init_bytes = (psram_bytes ? PY_HEAP_INIT_PSRAM : PY_HEAP_INIT_SRAM);
    p->heap_min = p->heap_init_bytes;
    p->gc_area_bytes = p->heap_init_bytes;
    p->stack_bytes = (psram_bytes ? PY_STACK_PSRAM : PY_STACK_SRAM);
    p->heap = pmem_alloc(p->heap_init_bytes, 8u, VMEM_PLANE, "python heap");
    p->stack = pmem_alloc(p->stack_bytes, 8u, VMEM_HEAP_HIGH, "python stack");
    if (((!p->heap) || (!p->stack))) {
        if (why)
            *why = "no memory for MicroPython heap/stack";
        py_free_inst(p);
        s->used = false;
        return -1;
    }
    p->stack_top = ((char *)p->stack + p->stack_bytes);
    s->inst = p;

    if ((mb_task_create((&s->tcb), "python", py_task, s, p->stack,
                        p->stack_bytes, 22u) != MB_OK)) {
        if (why)
            *why = "could not start the Python task";
        s->inst = NULL;
        py_free_inst(p);
        s->used = false;
        return -1;
    }
    return id;
}

bool py_child_active(int id) {
    if (((id < 0) || (id >= (int)PY_MAX_INST)))
        return false;
    const py_slot_t *s = (&py_slots[id]);
    return (s->used && ((!s->done) || (s->tcb.state != MB_T_DEAD)));
}

int py_child_code(int id) {
    if (((id < 0) || (id >= (int)PY_MAX_INST)))
        return 1;
    return py_slots[id].exit_code;
}

void py_child_stop(int id) {
    if (((id < 0) || (id >= (int)PY_MAX_INST)))
        return;
    py_slot_t *s = (&py_slots[id]);
    if ((!s->used))
        return;
    s->stop_req = true;
    if (s->suspended)
        (void)py_child_resume(id);
    py_sched_kbd_intr(s);
}

void py_child_force_stop(int id) {
    if (((id < 0) || (id >= (int)PY_MAX_INST)))
        return;
    py_slot_t *s = (&py_slots[id]);
    if (((!s->used) || (s->tcb.state == MB_T_DEAD)))
        return;
    s->stop_req = true;
    s->suspended = false;
    (void)mb_kill((&s->tcb), MB_SIGKILL);
}

bool py_child_suspend(int id) {
    if (((id < 0) || (id >= (int)PY_MAX_INST)))
        return false;
    py_slot_t *s = (&py_slots[id]);
    if (((!s->used) || s->done || s->suspended))
        return false;
    if ((mb_kill((&s->tcb), MB_SIGSTOP) != MB_OK))
        return false;
    s->suspended = true;
    return true;
}

bool py_child_resume(int id) {
    if (((id < 0) || (id >= (int)PY_MAX_INST)))
        return false;
    py_slot_t *s = (&py_slots[id]);
    if (((!s->used) || (!s->suspended)))
        return false;
    if ((mb_kill((&s->tcb), MB_SIGCONT) != MB_OK))
        return false;
    s->suspended = false;
    return true;
}

void py_child_set_fg(int id) {
    py_fg_child = id;
}

void py_child_release(int id) {
    if (((id < 0) || (id >= (int)PY_MAX_INST)))
        return;
    py_slot_t *s = (&py_slots[id]);
    if ((!s->used))
        return;
    // タスクが完全に DEAD になるまで待つ（上限 2 秒）
    const uint64_t t0 = mb_now_us();
    while (((s->tcb.state != MB_T_DEAD) && ((mb_now_us() - t0) < 2000000u)))
        (void)mb_sleep_us(1000u);
    rbterm_unbind_task((&s->tcb));
    py_inst_t *p = s->inst;
    s->inst = NULL;
    if (p) {
        ipc_close_owner(p);
        py_free_inst(p);
    }
    plock();
    s->used = false;
    punlock();
}
