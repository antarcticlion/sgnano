// sgnano の MicroPython の実行（2026-10-30）。ファイラーから REPL / .py を走らせる。
// 複数インスタンス同時実行対応（2026-11-24）: 最大 PY_MAX_INST 本の独立した MicroPython VM を並行実行する。
// MicroPython のコアは build_micropython/rp2350/libmicropython.a（src/python/Makefile CROSS=1）。
// 端末は Ruby と同じ rbterm、キーはファイラーが py_key で届ける。
#include "ipc/ipc.h"
#include "gfx/gfx_sys.h"
#include "ruby/rbrun.h"
#include "ruby/rbchild.h"
#include "python/pyrun.h"
#include "python/sgnano_py.h"
#include "prelude.h"
// MicroPython のヘッダ（third_party）の inline 関数の使わない引数の警告は、ここで取り込む間だけ黙らせる（2026-11-28。手を入れずに済むように）
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "py/stackctrl.h"
#include "py/builtin.h"
#include "py/mperrno.h"
#include "py/compile.h"
#include "py/gc.h"
#include "py/lexer.h"
#include "py/mphal.h"
#include "py/mpprint.h"
#include "py/mpstate.h"
#include "py/nlr.h"
#include "py/runtime.h"
#include "shared/runtime/pyexec.h"
#pragma GCC diagnostic pop
#include "ruby/rbterm.h"
#include "sgx/sgx.h"
#include "input/keycode.h"
#include "input/msc512.h"
#include "input/usbufi.h"
#include "ruby/rbfs.h"
#include "ruby/rbpath.h"
#include "filer/filer.h"
#include "gpio/userio.h"
#include "net/netsock.h"
#include "net/ecm.h"
#include "net/tlsclient.h"
#include "video/text.h"
#include "video/video.h"
#include "video/vga.h"
#include "video/render.h"
#include "video/screen.h"
#include "video/lowres.h"
#include "video/bitmap8.h"
#include "app/app.h"
#include "hardware/watchdog.h"
void rbm_lr_shadow_reset(void);
void rbm_lr_apply(void);
#include "audio/sndseq.h"
#include "audio/sndmgr.h"
#include "mem/vmem.h"
#include "rtos/m33beatos.h"
#include "psram/psram.h"
#include "sgnano_heap.h"
#include "pico/stdlib.h"
#include "hardware/xip_cache.h"
#include <stdio.h>
#include <string.h>

#define PY_MAX_INST 4u
#define PY_HEAP_INIT_BYTES                                                     \
    SGNANO_HEAP_MIN // 最初の 64KB（足りなければ GC が 64KB ずつ増やす）
#define PY_STACK_BYTES (64u * 1024u)
#define PY_KEYS 64u
#define PY_GC_AREAS 72u
#define STATUS_ROW 29u // 状態の行（Ruby の rbrun.c と同じ。2026-10-31）
#define C_STATUS (TATTR(15, 1))

// MicroPython のエラー（Traceback）の行き先（2026-11-02）。mpconfigport.h の MICROPY_ERROR_PRINTER が指す
static void py_err_print_strn(void *data, const char *str, size_t len) {
    (void)data;
    rbterm_write_err(str, (unsigned)len);
}
const mp_print_t sgnano_py_error_print = {NULL, py_err_print_strn};

struct sgnano_py_socket {
    netsock_t *tcp;
    tlsclient_t *tls;
    struct sgnano_py_socket *next;
};

typedef struct py_slot py_slot_t;

// インスタンス本体（PSRAM のキャッシュ窓に動的確保。SRAM 消費を抑える）
typedef struct {
    mp_state_ctx_t mp_state; // MicroPython の VM / GC / スレッド状態（888 B）
    py_slot_t *slot;         // SRAM 側スロットへの逆ポインタ
    uint8_t *heap_u, *stack_u, *src_u;
    uint8_t *heap, *stack;
    char *stack_top;
    void *gc_areas[PY_GC_AREAS]; // 増やした面（最初の面は heap_u）
    uint32_t heap_init_bytes, heap_min, gc_area_bytes;
    uint32_t hook_count;
    bool shrink_tried, shrink_allowed, in_gc;
    char *src;
    uint32_t src_len, src_alloc;
    char cwd[264];
    uint16_t keys[PY_KEYS];
    volatile uint8_t head, tail;
    int prev_mode, disp0, write0;
    bool fb_was_visible, lr_opened, bm8_opened, lan_off, own_screen;
    int pio2_owner, gfx_owner; // 走り始めたときの持ち主の番号（止められたときに返す。監査 M2-15）
    char name[64]; // 状態の行に出す名前（.py の名前か "REPL"）
    char status[192];
    volatile bool status_dirty;
    bool finished, close_req; // 終わって「何かキー」を待っている / キーが来た
    volatile bool ime_line;   // readline・input() で IME が組み立て中
    volatile int
        intr_char;    // pyexec が渡す割り込みの字（Ctrl-C）。-1 = 受けない
    uint8_t quit_seq; // REPL の入力待ちで ESC: Ctrl-C -> Ctrl-D
    bool compiled, ran;
    uint32_t compile_us, run_us;
    bool term_shared,
        term_opened; // シェルの開いている端末の写しを借りた / 自分で開いた
    bool park_was, lr_small_was, lr_allow_was;
    uint8_t lr_planes_was;
    bool repl_after, compile_only; // -i / -X compile-only
    char argv[4][100];
    int argc; // sys.argv（argv[0] はプログラム名）
    rbterm_sink_t sink;
    bool has_sink; // シェルの子の行き先（背景・パイプの段）
    struct sgnano_py_socket *socks;
    char sock_err[128];
    char os_err[128];
    char ime_pend[1024]; // IME が確定した、まだ渡していない字
    unsigned ime_pn, ime_pi;
} py_inst_t;

// SRAM 上の軽量管理スロット（mb_task_t とタスク間同期フラグだけを保持）
struct py_slot {
    mb_task_t tcb;
    py_inst_t *inst;         // PSRAM cached
    void *inst_u;            // PSRAM uncached
    volatile bool reserved;  // 起動処理中（他からのスロット取得を防ぐ）
    volatile bool active;    // タスク稼働中または回収待ち
    volatile bool child;     // シェル / マクロの子
    volatile bool done;      // タスク本体が終了した
    volatile bool stop_req;  // 停止要求
    volatile bool suspended; // 一時停止中（MB_SIGSTOP）
    volatile bool vm_up;     // mp_init 〜 mp_deinit の間
    volatile bool executing; // Python コード実行中（KeyboardInterrupt 可）
    volatile bool
        keep; // 子ハンドル: py_child_release(id) までスロットと exit_code を保持
    int exit_code;
};

static py_slot_t py_slots[PY_MAX_INST];
static bool py_last_was_child;

static void *cached(const void *p) {
    return (
        (p ? (void *)(((uintptr_t)p - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE)
           : NULL));
}
static void *uncached(const void *p) {
    return (
        (p ? (void *)(((uintptr_t)p - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE)
           : NULL));
}

// 現在のタスクに紐づくスロット・インスタンスを引く（最大 4 要素の比較のみ）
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
const void *py_ipc_owner(void) {
    return (const void *)py_cur();
}

// MicroPython コアから mp_state_ctx として呼ばれる（MICROPY_PER_TASK_STATE=1）
mp_state_ctx_t *mp_get_state_ctx(void) {
    py_inst_t *p = py_cur();
    if (p)
        return (&p->mp_state);
    for (unsigned i = 0; (i < PY_MAX_INST); (i++)) {
        if (py_slots[i].inst)
            return (&py_slots[i].inst->mp_state);
    }
    return NULL;
}

// 任意のインスタンスへ KeyboardInterrupt を注入する（外部タスク・core0 から安全に呼べる）
// 【2026-12-05、監査 M2-14】s->inst を読むのと py_free が NULL にして返すのを、割り込みを止めた
// 区間で互いに外す（シェルのタスクの py_child_stop と、アプリ時間の py_free が取り合っていた）。
// 書くのは VM の状態の 2 語だけ（PSRAM のキャッシュを通らない窓なので短い）
static void py_sched_kbd_intr(py_slot_t *s) {
    if ((!s))
        return;
    const uint32_t irq = save_and_disable_interrupts();
    if ((((s->inst) && s->vm_up) && s->executing)) {
        mp_state_ctx_t *st = (&s->inst->mp_state);
        st->vm.mp_kbd_exception.traceback_data = NULL;
        st->thread.mp_pending_exception =
            MP_OBJ_FROM_PTR((&st->vm.mp_kbd_exception));
    }
    restore_interrupts(irq);
}

static unsigned py_active_count(void) {
    unsigned n = 0;
    for (unsigned i = 0; (i < PY_MAX_INST); (i++))
        if (py_slots[i].active)
            n++;
    return n;
}

bool py_active(void) {
    for (unsigned i = 0; (i < PY_MAX_INST); (i++))
        if (py_slots[i].active)
            return true;
    return false;
}

// キャッシュの窓の古い行を捨てる（Ruby の rbrun.c と同じ。2026-10-31）
static void inval(const void *c, uint32_t bytes) {
    if (((!c) || (!bytes)))
        return;
    const uintptr_t off = ((((uintptr_t)c - XIP_BASE) &
                            (~(uintptr_t)(XIP_CACHE_LINE_SIZE - 1u))));
    const uintptr_t end =
        (((((((uintptr_t)c - XIP_BASE) + bytes) + XIP_CACHE_LINE_SIZE) - 1u) &
          (~(uintptr_t)(XIP_CACHE_LINE_SIZE - 1u))));
    xip_cache_invalidate_range(off, (end - off));
}

// ---- 64KB ずつ増える GC の面（2026-11-03）----
static void py_gc_area_put(py_inst_t *p, void *ptr) {
    for (unsigned i = 0; (i < PY_GC_AREAS); (i++))
        if ((!p->gc_areas[i])) {
            p->gc_areas[i] = ptr;
            return;
        }
}
static bool py_gc_area_take(py_inst_t *p, void *ptr) {
    for (unsigned i = 0; (i < PY_GC_AREAS); (i++))
        if ((p->gc_areas[i] == ptr)) {
            p->gc_areas[i] = NULL;
            return true;
        }
    return false;
}
void *sgnano_py_gc_heap_alloc(size_t n) {
    py_inst_t *p = py_cur();
    if ((!p))
        return NULL;
    if (((n > SGNANO_HEAP_MAX) ||
         (p->gc_area_bytes > (SGNANO_HEAP_MAX - (uint32_t)n))))
        return NULL;
    // 2026-12-18: PSRAM に入る空きが無ければ、取りに行かずに断る（GC が回すたびに失敗の行が出て、
    // ヒープを PSRAM いっぱいまで伸ばすプログラム（jumps.py）では 1 秒に 1 行以上ログを埋めた）
    if ((pmem_free_largest() < n))
        return NULL;
    void *u = pmem_alloc(n, 8, VMEM_PLANE, "python heap");
    if ((!u))
        u = pmem_alloc(n, 8, VMEM_HEAP_HIGH, "python heap");
    if ((!u))
        return NULL;
    void *c = cached(u);
    inval(c, (uint32_t)n);
    py_gc_area_put(p, c);
    p->gc_area_bytes += (uint32_t)n;
    p->shrink_tried = false;
    return c;
}
void sgnano_py_gc_heap_free(void *ptr) {
    py_inst_t *p = py_cur();
    if ((((!p) || (!ptr)) || (!py_gc_area_take(p, ptr))))
        return;
    const uint32_t n = (uint32_t)pmem_block_size(uncached(ptr));
    if (n)
        inval(ptr, n);
    pmem_free(uncached(ptr));
    if ((p->gc_area_bytes >= n))
        p->gc_area_bytes -= n;
    else
        p->gc_area_bytes = 0;
}
int sgnano_py_gc_can_shrink(const void *area) {
    const py_inst_t *p = py_cur();
    if (((!p) || (!p->shrink_allowed)))
        return 0;
    const uint32_t n = (uint32_t)pmem_block_size(uncached(area));
    return (((((n != 0) && (p->gc_area_bytes >= n)) &&
              (p->gc_area_bytes > p->heap_min)) &&
             ((p->gc_area_bytes - n) >= p->heap_min)));
}
static void py_gc_areas_release(py_inst_t *p) {
    for (unsigned i = 0; (i < PY_GC_AREAS); (i++)) {
        if ((!p->gc_areas[i]))
            continue;
        const uint32_t n = (uint32_t)pmem_block_size(uncached(p->gc_areas[i]));
        if (n)
            inval(p->gc_areas[i], n);
        pmem_free(uncached(p->gc_areas[i]));
        p->gc_areas[i] = NULL;
    }
    p->gc_area_bytes = 0;
}
size_t gc_get_max_new_split(void) {
    const py_inst_t *p = py_cur();
    if ((!p))
        return 0;
    const size_t avail = (((p->gc_area_bytes < SGNANO_HEAP_MAX)
                               ? (SGNANO_HEAP_MAX - p->gc_area_bytes)
                               : 0));
    const size_t n = pmem_free_largest();
    const size_t m = (((n > 8192u) ? (n - 8192u) : 0));
    return (((m < avail) ? m : avail));
}
static void py_heap_add_area(void) {
    void *ptr = sgnano_py_gc_heap_alloc(SGNANO_HEAP_CHUNK);
    if (ptr)
        gc_add(ptr, ((uint8_t *)ptr + SGNANO_HEAP_CHUNK));
}
uint32_t sgnano_py_heap_reserve(uint32_t bytes) {
    py_inst_t *p = py_cur();
    if ((!p))
        return 0;
    if ((bytes < SGNANO_HEAP_MIN))
        bytes = SGNANO_HEAP_MIN;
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
    if ((p->gc_area_bytes < p->heap_min)) {
        (void)sgnano_py_heap_reserve(p->heap_min);
    } else if ((info.free < SGNANO_HEAP_LOW)) {
        // 2026-12-18: 足す前に一度集める。集めずに足していたので、ごみが溜まるたびにヒープが伸び、
        // jumps.py は PSRAM を使い切った（3.3MB。画面の写しなどほかの仕事が PSRAM を取れなくなった）
        p->in_gc = true;
        gc_collect();
        p->in_gc = false;
        gc_info_fast((&info));
        if ((info.free < SGNANO_HEAP_LOW))
            py_heap_add_area();
    } else if ((((info.free >= SGNANO_HEAP_HIGH) &&
                 (p->gc_area_bytes > p->heap_min)) &&
                (!p->shrink_tried))) {
        p->shrink_tried = true;
        p->shrink_allowed = true;
        p->in_gc = true;
        gc_collect();
        p->in_gc = false;
        p->shrink_allowed = false;
    } else if ((info.free < SGNANO_HEAP_HIGH)) {
        p->shrink_tried = false;
    }
}

static void set_status(py_inst_t *p, const char *s) {
    snprintf(p->status, sizeof p->status, "%s", s);
    p->status_dirty = true;
}
static void finished_status(py_inst_t *p) {
    const char *t =
        rb_set_timing(p->compiled, p->compile_us, p->ran, p->run_us);
    char s[192];
    snprintf(s, sizeof s, " %s  finished  %s%s-- press any key", p->name, t,
             (t[0] ? " " : ""));
    set_status(p, s);
}

void sgnano_py_set_interrupt_char(int c) {
    py_inst_t *p = py_cur();
    if ((!p))
        return;
    p->intr_char = c;
    p->slot->executing = ((c >= 0));
}

// ---- MicroPython の下回り ----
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
    for (;;) {
    }
}

void MP_NORETURN __fatal_error(const char *msg) {
    printf("[python] fatal: %s\n", msg);
    for (;;) {
    }
}

uint64_t mp_hal_time_ns(void) {
    return (((uint64_t)sgnano_py_us() * 1000u));
}

// ---- 実行 ----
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
        const uint32_t t0 = time_us_32();
        mp_lexer_t *lex =
            mp_lexer_new_from_str_len(MP_QSTR__lt_stdin_gt_, src, len, 0);
        const qstr source_name = lex->source_name;
        mp_parse_tree_t tree = mp_parse(lex, MP_PARSE_FILE_INPUT);
        mp_obj_t fun = mp_compile((&tree), source_name, false);
        if (timed) {
            p->compile_us = ((time_us_32() - t0));
            p->compiled = true;
            p->ran = (!compile_only);
        }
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
    p->pio2_owner = userio_current_owner();
    p->gfx_owner = gfx_sys_current_owner();
    if (s->stop_req) {
        s->done = true;
        return;
    }
    if (p->has_sink)
        rbterm_bind_task(mb_self(), p->sink.out, p->sink.in, p->sink.user);
    gc_init(p->heap, (p->heap + p->heap_init_bytes));
    mp_init();
    // スタックの見張り: このタスクのスタックの上の端から測る。C の部品（画像・書庫・描画）が一度に使う分を
    // 12KB 残して RecursionError にする（2026-12-05）
    mp_stack_set_top(p->stack_top);
    mp_stack_set_limit((PY_STACK_BYTES - (12u * 1024u)));
    mp_obj_list_init(MP_OBJ_TO_PTR(mp_sys_argv), 0);
    for (int i = 0; (i < p->argc); (i++))
        mp_obj_list_append(mp_sys_argv,
                           mp_obj_new_str(p->argv[i], strlen(p->argv[i])));
    s->vm_up = true;
    run_source(p, py_prelude, (sizeof(py_prelude) - 1u), false);
    if (p->src) {
        if ((!s->stop_req)) {
            const uint32_t t0 = time_us_32();
            run_source(p, p->src, p->src_len, true);
            if (p->ran)
                p->run_us = (((time_us_32() - t0) - p->compile_us));
        }
        if (((!s->stop_req) && p->repl_after))
            pyexec_friendly_repl();
    } else if ((!s->stop_req))
        pyexec_friendly_repl();
    s->executing = false;
    s->vm_up = false;
    gc_sweep_all();
    mp_deinit();
    ipc_close_owner(p); // IPC の口を閉じ、持っていたミューテックスを返す
    // 【2026-12-05、監査・低】ほかの Python だけでなく、Ruby・SGX（シェルを含む）が走っている間は
    // 音を止めない（並行して鳴っている音まで止めていた）。そのときはそれらの終わりが閉じる
    if ((((py_active_count() <= 1u) && (!rb_active())) && (!sgx_active()))) {
        // 2026-12-18: sndseq_stop は曲を止めるだけで曲データ（"sound song"）を返さず、PSRAM の
        // 真ん中に残って次の大きな取得を割っていた。Ruby の終わりと同じく end_all で返す
        sndseq_end_all();
        if (snd_is_open())
            snd_close();
    }
    userio_pio2_release(userio_current_owner());
    userio_mculink_release(userio_current_owner());
    gfx_sys_release_owner(gfx_sys_current_owner());
    s->done = true;
    rbterm_unbind_task(mb_self());
}

// ---- Python の Socket / TLS ----
static void py_sock_err_set(py_inst_t *p, const char *why) {
    if ((!p))
        return;
    snprintf(p->sock_err, sizeof p->sock_err, "%s",
             (why ? why : "socket error"));
}
static void py_sock_close_inst(py_inst_t *p, struct sgnano_py_socket *sock) {
    if ((!sock))
        return;
    if (sock->tls) {
        tlsclient_close(sock->tls);
        sock->tls = NULL;
    }
    if (sock->tcp) {
        netsock_close(sock->tcp);
        sock->tcp = NULL;
    }
    if (p) {
        for (struct sgnano_py_socket **pp = (&p->socks); (*pp);
             (pp = (&(*pp)->next))) {
            if (((*pp) == sock)) {
                *pp = sock->next;
                break;
            }
        }
    }
    pmem_free(sock);
}
sgnano_py_socket_t *sgnano_py_sock_open(const char *host, uint16_t port,
                                        bool tls, bool verify,
                                        const char *ca_pem,
                                        uint32_t timeout_ms) {
    py_inst_t *p = py_cur();
    if ((!p))
        return NULL;
    if ((((!host) || (!(*host))) || (!port))) {
        py_sock_err_set(p, "invalid host or port");
        return NULL;
    }
    struct sgnano_py_socket *sock =
        pmem_alloc(sizeof *sock, 8, VMEM_PLANE, "python socket");
    if ((!sock)) {
        py_sock_err_set(p, "no PSRAM for the socket");
        return NULL;
    }
    memset(sock, 0, sizeof *sock);
    const char *why = NULL;
    netsock_t *tcp = netsock_open(host, port, timeout_ms, (&why));
    if ((!tcp)) {
        pmem_free(sock);
        py_sock_err_set(p, why);
        return NULL;
    }
    if (tls) {
        sock->tls =
            tlsclient_open(tcp, host, verify, ca_pem, timeout_ms, (&why));
        if ((!sock->tls)) {
            pmem_free(sock);
            py_sock_err_set(p, why);
            return NULL;
        }
    } else
        sock->tcp = tcp;
    sock->next = p->socks;
    p->socks = sock;
    return sock;
}
int sgnano_py_sock_write(sgnano_py_socket_t *s, const void *buf, uint32_t len,
                         uint32_t timeout_ms) {
    if ((!s))
        return -1;
    const int r = ((
        s->tls ? tlsclient_write(s->tls, buf, len, timeout_ms)
               : (s->tcp ? netsock_write(s->tcp, buf, len, timeout_ms) : -1)));
    if ((r < 0))
        py_sock_err_set(py_cur(), (s->tls ? tlsclient_error(s->tls)
                                          : (s->tcp ? netsock_error(s->tcp)
                                                    : "closed socket")));
    return r;
}
int sgnano_py_sock_read(sgnano_py_socket_t *s, void *buf, uint32_t len,
                        uint32_t timeout_ms) {
    if ((!s))
        return -2;
    const int r =
        ((s->tls ? tlsclient_read(s->tls, buf, len, timeout_ms)
                 : (s->tcp ? netsock_read(s->tcp, buf, len, timeout_ms) : -2)));
    if ((r < 0))
        py_sock_err_set(py_cur(), (s->tls ? tlsclient_error(s->tls)
                                          : (s->tcp ? netsock_error(s->tcp)
                                                    : "closed socket")));
    return r;
}
void sgnano_py_sock_close(sgnano_py_socket_t *s) {
    py_sock_close_inst(py_cur(), s);
}
bool sgnano_py_sock_closed(sgnano_py_socket_t *s) {
    if ((!s))
        return true;
    if (s->tls)
        return tlsclient_closed(s->tls);
    if (s->tcp)
        return netsock_closed(s->tcp);
    return true;
}
const char *sgnano_py_sock_error(sgnano_py_socket_t *s) {
    if ((s && s->tls))
        return tlsclient_error(s->tls);
    if ((s && s->tcp))
        return netsock_error(s->tcp);
    const py_inst_t *p = py_cur();
    return ((p ? p->sock_err : "socket error"));
}
unsigned sgnano_py_sock_available(sgnano_py_socket_t *s) {
    if ((!s))
        return 0;
    if (s->tls)
        return tlsclient_available(s->tls);
    if (s->tcp)
        return netsock_available(s->tcp);
    return 0;
}
bool sgnano_py_sock_peer(sgnano_py_socket_t *s, char *ip, uint32_t n,
                         uint16_t *port) {
    if ((((!s) || (!ip)) || (!n)))
        return false;
    ip[0] = 0;
    if (port)
        *port = 0;
    if (s->tls)
        tlsclient_peer(s->tls, ip, n, port);
    else if (s->tcp)
        netsock_peer(s->tcp, ip, n, port);
    else
        return false;
    return ((ip[0] != 0));
}

static void py_free(py_slot_t *s) {
    py_inst_t *p = s->inst;
    if ((!p))
        return;
    // 【2026-12-05、監査 M2-15】SIGKILL などで py_task の終わりの片づけを通らずに消えたとき、
    // 持っていた PIO2 と描画の画像を返す（以前は持ち主が消えたまま残った）
    if ((!s->done)) {
        userio_pio2_release(p->pio2_owner);
        userio_mculink_release(p->pio2_owner);
        gfx_sys_release_owner(p->gfx_owner);
    }
    if ((p->own_screen && lr_is_open())) {
        memset(lr_oam, 0, sizeof lr_oam);
        lr_ctrl.bg_enable[0] = ((lr_ctrl.bg_enable[1] = true));
        lr_ctrl.obj_enable = true;
        lr_ctrl.sx[0] =
            ((lr_ctrl.sy[0] = ((lr_ctrl.sx[1] = ((lr_ctrl.sy[1] = 0))))));
        lr_ctrl.enable = false;
        const char *e = lr_close();
        if (e)
            printf("[py] lowres close: %s\n", e);
        p->lr_opened = false;
    }
    while (p->socks)
        py_sock_close_inst(p, p->socks);
    if (p->src_u) {
        inval(cached(p->src_u), p->src_alloc);
        pmem_free(p->src_u);
        p->src_u = NULL;
        p->src = NULL;
        p->src_len = 0;
    }
    py_gc_areas_release(p);
    if (p->heap_u) {
        inval(cached(p->heap_u), p->heap_init_bytes);
        pmem_free(p->heap_u);
        p->heap_u = NULL;
        p->heap = NULL;
    }
    if (p->stack_u) {
        inval(cached(p->stack_u), PY_STACK_BYTES);
        pmem_free(p->stack_u);
        p->stack_u = NULL;
        p->stack = NULL;
    }
    if (p->own_screen) {
        // 【2026-11-27】表示中のビットマップは bm8_close が断る（"the bitmap is shown"）。モードを戻す前に閉じていたので、mode7.py のあと
        // ビットマップ（64KB）が SRAM に残り続けた。先に表示から外してから閉じる
        if (p->bm8_opened) {
            bm8_enable(false);
            const char *be = bm8_close();
            if (be)
                printf("[py] bitmap close: %s\n", be);
            p->bm8_opened = false;
        }
        if (((p->prev_mode >= 0) && ((int)screen_get_mode() != p->prev_mode))) {
            app_fb_keep = true;
            const char *se = screen_set_mode((screen_mode_t)p->prev_mode);
            if (se) {
                printf("[py] screen mode %d: %s (fallback to text)\n",
                       p->prev_mode, se);
                (void)screen_set_mode(SCREEN_TEXT);
            }
            app_fb_keep = false;
        }
        vga_raster_clear();
        vga_set_fb_visible((app_fb_is_allocated() && p->fb_was_visible));
        if ((app_fb_is_allocated() && (!app_fb_needs_wallpaper))) {
            app_fb_set_disp((unsigned)p->disp0);
            app_fb_set_write((unsigned)p->write0);
        }
        if (p->lan_off) {
            ecm_set_enabled(true);
            p->lan_off = false;
        }
        p->prev_mode = -1;
        screen_lowres_small = ((s->child ? p->lr_small_was : false));
        screen_lowres_allow_small = ((s->child ? p->lr_allow_was : false));
        screen_lowres_planes = ((s->child ? p->lr_planes_was : 0));
        render_park_on = ((s->child ? p->park_was : true));
    }
    if (p->term_shared)
        rbterm_unbind_task((&s->tcb));
    else if (p->term_opened)
        rbterm_close();
    p->term_shared = false;
    p->term_opened = false;
    s->suspended = false;
    const uint32_t irq = save_and_disable_interrupts(); // py_sched_kbd_intr と外す（監査 M2-14）
    void *inst_u = s->inst_u;
    s->inst = NULL;
    s->inst_u = NULL;
    restore_interrupts(irq);
    inval(p, sizeof *p);
    if (inst_u)
        pmem_free(inst_u);
}

static mb_mutex_t py_rq_mx;
static bool py_rq_mx_ready;

static bool py_start(py_slot_t *s, const char **why) {
    py_inst_t *p = s->inst;
    // Machine の下回り（rbm_*）が使う状態を先に（2026-12-13。起動して初めての
    // 実行が Python だと無く、fb_palette などがブート ROM を読み書きしていた）
    if ((!rb_state_ensure())) {
        *why = "no PSRAM";
        return false;
    }
    if ((!py_rq_mx_ready)) {
        const bool held = vmem_lock_take();
        if ((!py_rq_mx_ready)) {
            mb_mutex_init((&py_rq_mx), "py_rq");
            py_rq_mx_ready = true;
        }
        vmem_lock_give(held);
    }
    const bool own_screen = (!(s->child && p->has_sink));
    p->own_screen = own_screen;
    p->prev_mode = -1;
    if (own_screen) {
        p->park_was = render_park_on;
        p->lr_small_was = screen_lowres_small;
        p->lr_allow_was = screen_lowres_allow_small;
        p->lr_planes_was = screen_lowres_planes;
        render_park_on = true;
        msc512_release();
        usbufi_release();
#if SGNANO_WATCHDOG_MS
        watchdog_update();
#endif
        screen_lowres_allow_small = false;
        screen_lowres_planes = 0;
        screen_lowres_small = true;
        p->prev_mode = (int)screen_get_mode();
        p->disp0 = (int)app_fb_disp();
        p->write0 = (int)app_fb_write();
        p->fb_was_visible = vga_fb_visible();
        p->lr_opened = false;
        p->bm8_opened = false;
        p->lan_off = false;
        if ((p->prev_mode != (int)SCREEN_TEXT)) {
            const char *e = screen_set_mode(SCREEN_TEXT);
            if (e)
                printf("[py] screen mode 1: %s\n", e);
        }
#if SGNANO_WATCHDOG_MS
        watchdog_update();
#endif
        vga_set_fb_visible(false);
        vga_raster_clear();
    } else {
        render_park_on = true;
    }
    p->heap_init_bytes = PY_HEAP_INIT_BYTES;
    p->heap_min = PY_HEAP_INIT_BYTES;
    p->gc_area_bytes = p->heap_init_bytes;
    p->hook_count = 0;
    p->shrink_tried = false;
    p->shrink_allowed = false;
    p->in_gc = false;
    p->heap_u = pmem_alloc(p->heap_init_bytes, 8, VMEM_PLANE, "python heap");
    if ((!p->heap_u))
        p->heap_u =
            pmem_alloc(p->heap_init_bytes, 8, VMEM_HEAP_HIGH, "python heap");
    p->stack_u = pmem_alloc(PY_STACK_BYTES, 8, VMEM_HEAP_HIGH, "python stack");
#if SGNANO_WATCHDOG_MS
    watchdog_update();
#endif
    if (((!p->heap_u) || (!p->stack_u))) {
        *why = "no PSRAM for MicroPython";
        return false;
    }
    if ((!p->cwd[0]))
        filer_cwd(p->cwd, sizeof p->cwd);
    p->heap = cached(p->heap_u);
    p->stack = cached(p->stack_u);
    inval(p->heap, p->heap_init_bytes);
    inval(p->stack, PY_STACK_BYTES);
    p->stack_top = (((char *)p->stack + PY_STACK_BYTES));
    p->term_shared = ((s->child && rbterm_is_open()));
    if ((!p->term_shared)) {
        if ((!rbterm_open())) {
            *why = "no PSRAM for the terminal";
            return false;
        }
        p->term_opened = true;
    }
#if SGNANO_WATCHDOG_MS
    watchdog_update();
#endif
    if ((!p->term_shared)) {
        rbterm_set_rows(((screen_get_mode() == SCREEN_TEXT_BM8) ? BM8_TEXT_ROWS
                                                                : RBTERM_ROWS));
        rbterm_clear(TATTR_CLEAR);
    }
    if (own_screen)
        text_enable(true);
    s->done = false;
    s->stop_req = false;
    s->suspended = false;
    s->vm_up = false;
    s->executing = false;
    s->exit_code = 0;
    p->head = ((p->tail = 0));
    p->finished = ((p->close_req = false));
    p->intr_char = -1;
    p->quit_seq = 0;
    p->compiled = ((p->ran = false));
    p->compile_us = ((p->run_us = 0));
    char st[128];
    if (p->src)
        snprintf(st, sizeof st, " %s  running  (ESC: stop)", p->name);
    else
        snprintf(st, sizeof st, " %s  (Ctrl-D or ESC: quit)", p->name);
    set_status(p, st);
    if ((mb_task_create((&s->tcb), "python", py_task, s, p->stack,
                        PY_STACK_BYTES, (s->child ? 22u : 20u)) != MB_OK)) {
        *why = "could not start the Python task";
        return false;
    }
    // シェルの子（22）どうしで時間を分け合う（2026-12-13。背景で CPU を使い切る
    // 子がいると、後から起こした子が一度も走れなかった）
    if (s->child)
        mb_task_set_slice_us((&s->tcb), 10000u);
    s->active = true;
    s->reserved = false;
    return true;
}

static int py_reserve_slot(bool child) {
    const bool held = vmem_lock_take();
    int pick = -1;
    if ((!child)) {
        bool any = false;
        for (unsigned i = 0; (i < PY_MAX_INST); (i++)) {
            if ((py_slots[i].active || py_slots[i].reserved)) {
                any = true;
                break;
            }
        }
        if (((!any) && (!py_slots[0].keep))) {
            py_slots[0].reserved = true;
            pick = 0;
        }
    } else {
        for (unsigned i = 0; (i < PY_MAX_INST); (i++)) {
            if ((((!py_slots[i].reserved) && (!py_slots[i].active)) &&
                 (!py_slots[i].keep))) {
                py_slots[i].reserved = true;
                pick = (int)i;
                break;
            }
        }
    }
    vmem_lock_give(held);
    return pick;
}

static int py_open_common(const py_child_opts_t *o, bool child,
                          const char **why) {
    if ((!o)) {
        *why = "no source";
        return -1;
    }
    if (((!child) && rb_active())) {
        *why = "another program is running";
        return -1;
    }
    const int id = py_reserve_slot(child);
    if ((id < 0)) {
        *why = ((child ? "too many Python instances (max 4)"
                       : "Python is already running"));
        return -1;
    }
    py_slot_t *s = (&py_slots[id]);
    void *inst_u =
        pmem_alloc(sizeof(py_inst_t), 8, VMEM_HEAP_HIGH, "python inst");
    if ((!inst_u)) {
        s->reserved = false;
        *why = "no PSRAM for MicroPython";
        return -1;
    }
    py_inst_t *p = cached(inst_u);
    inval(p, sizeof *p);
    memset(p, 0, sizeof *p);
    p->pio2_owner = ((p->gfx_owner = -1)); // 走り始めるまで持ち主なし（-1 は誰のものでもない）
    p->slot = s;
    s->inst = p;
    s->inst_u = inst_u;
    s->child = child;
    s->keep = child;
    s->done = false;
    s->stop_req = false;
    s->suspended = false;
    s->vm_up = false;
    s->executing = false;
    s->exit_code = 0;
    py_last_was_child = child;

    if ((child && o->sink)) {
        p->sink = (*o->sink);
        p->has_sink = true;
    }
    p->repl_after = o->repl_after;
    p->compile_only = o->compile_only;
    snprintf(
        p->name, sizeof p->name, "%s",
        ((o->name && (*o->name)) ? o->name : (o->path ? o->path : "python")));
    if (o->text) {
        if (((!o->text_len) || (o->text_len > (1024u * 1024u)))) {
            *why = "the source is empty or too large (1 MB at most)";
            goto fail;
        }
        p->src_u =
            pmem_alloc((o->text_len + 1u), 4, VMEM_PLANE, "python source");
        if ((!p->src_u)) {
            *why = "no PSRAM for the source";
            goto fail;
        }
        p->src = cached(p->src_u);
        p->src_alloc = ((o->text_len + 1u));
        inval(p->src, p->src_alloc);
        memcpy(p->src, o->text, o->text_len);
        p->src[o->text_len] = 0;
        p->src_len = o->text_len;
    } else if (o->path) {
        const uint32_t size = o->size;
        if (((!size) || (size > (1024u * 1024u)))) {
            *why = "the file is empty or too large (1 MB at most)";
            goto fail;
        }
        p->src_u = pmem_alloc((size + 1u), 4, VMEM_PLANE, "python source");
        if ((!p->src_u)) {
            *why = "no PSRAM for the file";
            goto fail;
        }
        p->src = cached(p->src_u);
        p->src_alloc = ((size + 1u));
        inval(p->src, p->src_alloc);
        uint32_t got = 0;
        const rbfs_err_t e =
            rbfs_read(o->path, (uint8_t *)p->src, size, (&got));
        if (e) {
            *why = rbfs_strerror(e);
            goto fail;
        }
        p->src[got] = 0;
        p->src_len = got;
    } else if ((!o->repl)) {
        *why = "no source";
        goto fail;
    }
    if (child) {
        if ((o->cwd && (*o->cwd)))
            snprintf(p->cwd, sizeof p->cwd, "%s", o->cwd);
        else
            filer_cwd(p->cwd, sizeof p->cwd);
    } else if (o->path) {
        rb_path_parent(o->path, p->cwd, sizeof p->cwd);
    } else {
        filer_cwd(p->cwd, sizeof p->cwd);
    }
    p->argc = 0;
    for (int i = 0; ((o->argv && (i < o->argc)) && (i < 4)); (i++)) {
        snprintf(p->argv[i], sizeof p->argv[i], "%s",
                 (o->argv[i] ? o->argv[i] : ""));
        p->argc++;
    }
    if ((!child))
        filer_release_sram();
    if ((!py_start(s, why)))
        goto fail;
    return id;

fail:
    py_free(s);
    s->keep = false;
    s->reserved = false;
    return -1;
}

bool py_open_repl(const char **why) {
    const py_child_opts_t o = {.name = "MicroPython REPL", .repl = true};
    return ((py_open_common((&o), false, why) >= 0));
}

bool py_open_file(const char *path, const char *name, uint32_t size,
                  const char **why) {
    const py_child_opts_t o = {.path = path, .size = size, .name = name};
    return ((py_open_common((&o), false, why) >= 0));
}

int py_open_child_ex(const py_child_opts_t *o, const char **why) {
    return py_open_common(o, true, why);
}
int py_open_child(const char *path, const char *name, uint32_t size,
                  const char *cwd, const char **why) {
    const py_child_opts_t o = {
        .path = path, .size = size, .name = name, .cwd = cwd};
    return py_open_common((&o), true, why);
}

static py_slot_t *py_child_slot(int id) {
    if (((id < 0) || (id >= (int)PY_MAX_INST)))
        return NULL;
    return (&py_slots[id]);
}

bool py_child_active(int id) {
    const py_slot_t *s = py_child_slot(id);
    return (((s && s->active) && s->child));
}
bool py_child_mode(void) {
    return py_last_was_child;
}
bool py_child_suspend(int id) {
    py_slot_t *s = py_child_slot(id);
    if ((((((!s) || (!s->active)) || (!s->child)) || s->done) ||
         (s->tcb.state == MB_T_DEAD)))
        return false;
    if ((mb_kill((&s->tcb), MB_SIGSTOP) != MB_OK))
        return false;
    s->suspended = true;
    return true;
}
bool py_child_resume(int id) {
    py_slot_t *s = py_child_slot(id);
    if ((((((!s) || (!s->active)) || (!s->child)) || s->done) ||
         (s->tcb.state == MB_T_DEAD)))
        return false;
    s->suspended = false;
    return ((mb_kill((&s->tcb), MB_SIGCONT) == MB_OK));
}
bool py_child_suspended(int id) {
    const py_slot_t *s = py_child_slot(id);
    return ((((s && s->active) && s->child) && s->suspended));
}
void py_child_stop(int id) {
    py_slot_t *s = py_child_slot(id);
    if (((!s) || (!s->active)))
        return;
    s->stop_req = true;
    if (s->suspended)
        (void)py_child_resume(id);
    py_sched_kbd_intr(s);
}
void py_child_force_stop(int id) {
    py_slot_t *s = py_child_slot(id);
    if (((((!s) || (!s->active)) || (!s->child)) ||
         (s->tcb.state == MB_T_DEAD)))
        return;
    s->stop_req = true;
    s->suspended = false;
    (void)mb_kill((&s->tcb), MB_SIGKILL);
}
int py_child_code(int id) {
    const py_slot_t *s = py_child_slot(id);
    return ((s ? s->exit_code : 0));
}
void py_child_release(int id) {
    py_slot_t *s = py_child_slot(id);
    if ((!s))
        return;
    s->keep = false;
}

bool py_app_time(void) {
    bool any = false;
    for (unsigned i = 0; (i < PY_MAX_INST); (i++)) {
        py_slot_t *s = (&py_slots[i]);
        if ((!s->active))
            continue;
        py_inst_t *p = s->inst;
        if ((!p)) {
            s->active = false;
            continue;
        }
        if (((s->done && (s->tcb.state == MB_T_DEAD)) && (!p->finished))) {
            p->finished = true;
            if ((!s->child)) {
                render_park_on = true;
                finished_status(p);
            }
        }
        if (s->child) {
            if (((s->done || s->stop_req) && (s->tcb.state == MB_T_DEAD))) {
                py_free(s);
                s->active = false;
                continue;
            }
            if ((p->term_shared && (!p->has_sink)))
                rbterm_draw();
            // 【2026-12-05】シェルの子は「このフレームは済んだ」と数えない（数えると呼び手が
            // rb_app_time を回さず、シェルの画面の頼みが 2 秒ずつ時間切れになっていた。Ctrl-Z で
            // 止めたあと画面を戻すのに 4 秒かかり、その間に打った字がキーの片づけで消えた。ユーザー報告）
            continue;
        }
        if ((p->finished && p->close_req)) {
            s->active = false;
            py_free(s);
            filer_enter();
            continue;
        }
        rbterm_draw();
        if ((p->status_dirty && (video_app_us_left() > 200u))) {
            p->status_dirty = false;
            text_clear_row((STATUS_ROW - 1u), TATTR_CLEAR);
            text_clear_row(STATUS_ROW, C_STATUS);
            text_puts_clip(0, STATUS_ROW, p->status, TEXT_COLS, C_STATUS);
        }
        any = true;
    }
    return any;
}

static volatile int py_fg_child =
    -1; // シェルのフォアグラウンド Python 子スロット (-1 = なし)

void py_child_set_fg(int id) {
    py_fg_child = id;
}

static py_slot_t *py_key_target(void) {
    for (unsigned i = 0; (i < PY_MAX_INST); (i++)) {
        if (((py_slots[i].active && (!py_slots[i].child)) && py_slots[i].inst))
            return (&py_slots[i]);
    }
    // 【2026-12-05】Ctrl-Z で止めた子にはキーを渡さない（止めた直後にシェルで打った 1 行目の字が
    // 止めた Python の子へ行き、シェルには Enter だけが届いていた。ユーザー報告）
    // 【2026-12-05】前景の子でも、標準入力をシェルから受ける子（has_sink。`python -c` など）には
    // キーを直に渡さない。シェルが行を打たせて子へ渡すので、キーはシェルのもの（直に渡していて
    // シェルに字が届かず、input() が止まったままになった）。Ctrl-C / Ctrl-Z / Shift+ESC はシェルが受ける
    const int fg = py_fg_child;
    if ((((((((fg >= 0) && (fg < (int)PY_MAX_INST)) && py_slots[fg].active) &&
            py_slots[fg].child) &&
           py_slots[fg].inst) &&
          (!py_slots[fg].suspended)) &&
         (!py_slots[fg].inst->has_sink)))
        return (&py_slots[fg]);
    for (unsigned i = 0; (i < PY_MAX_INST); (i++)) {
        if (((((py_slots[i].active && py_slots[i].child) && py_slots[i].inst) &&
              (!py_slots[i].inst->has_sink)) &&
             (!py_slots[i].suspended)))
            return (&py_slots[i]);
    }
    return NULL;
}

bool py_has_fg_target(void) {
    return ((py_key_target() != NULL));
}

void py_key(int key) {
    py_slot_t *s = py_key_target();
    if (((!s) || (!s->inst)))
        return;
    py_inst_t *p = s->inst;
    if (p->finished) {
        p->close_req = true;
        return;
    }
    if (((s->child && (key == 0x1A)) &&
         (!p->ime_line))) { // シェル子 Python の Ctrl-Z サスペンド
        rb_shell_post_susp();
        return;
    }
    if (((key == KEY_ESC) && (!p->ime_line))) {
        if ((!s->stop_req))
            set_status(p, " stopping...");
        s->stop_req = true;
        py_sched_kbd_intr(s);
        if (s->child)
            rb_shell_post_stop();
        return;
    }
    if (((((key == 0x03) || ((p->intr_char >= 0) && (key == p->intr_char))) &&
          s->vm_up) &&
         s->executing)) {
        s->stop_req = true;
        py_sched_kbd_intr(s);
        if (s->child)
            rb_shell_post_stop();
        return;
    }
    if (((uint8_t)(p->head - p->tail) < PY_KEYS)) {
        p->keys[(p->head % PY_KEYS)] = (uint16_t)key;
        p->head++;
    }
}

// ---- ファイル / S:（os モジュール）----
static bool py_abs(const char *path, char *out, unsigned n) {
    const py_inst_t *p = py_cur();
    const char *cwd = (((p && p->cwd[0]) ? p->cwd : NULL));
    return rb_path_resolve(cwd, ((path && (*path)) ? path : "."), out, n);
}
bool py_path_abs(const char *path, char *out, unsigned n) {
    return py_abs(path, out, n);
}
static int py_os_fail(rbfs_err_t e) {
    py_inst_t *p = py_cur();
    if (p)
        snprintf(p->os_err, sizeof p->os_err, "%s", rbfs_strerror(e));
    return (-(int)e);
}
static int py_os_invalid(void) {
    py_inst_t *p = py_cur();
    if (p)
        snprintf(p->os_err, sizeof p->os_err, "invalid path");
    return -1;
}
const char *sgnano_py_os_error(void) {
    const py_inst_t *p = py_cur();
    return ((p ? p->os_err : "error"));
}
int sgnano_py_os_getcwd(char *buf, unsigned n) {
    const py_inst_t *p = py_cur();
    snprintf(buf, n, "%s", (p ? p->cwd : ""));
    return 0;
}
bool sgnano_py_abs_path(const char *path, char *out, unsigned n) {
    return py_abs(path, out, n);
}
int sgnano_py_os_stat(const char *path, bool *is_dir, uint32_t *size,
                      uint32_t *mtime) {
    char abs[300];
    rbfs_st_t st;
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_invalid();
    const rbfs_err_t e = rbfs_stat_ex(abs, (&st));
    if (e)
        return py_os_fail(e);
    if (is_dir)
        *is_dir = st.is_dir;
    if (size)
        *size = st.size;
    if (mtime)
        *mtime = st.mtime;
    return 0;
}
int sgnano_py_os_list(const char *path, sgnano_py_dirent_cb cb, void *user) {
    char abs[300];
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_invalid();
    const rbfs_err_t e = rbfs_list(abs, cb, user);
    return ((e ? py_os_fail(e) : 0));
}
int sgnano_py_os_remove(const char *path) {
    char abs[300];
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_invalid();
    const rbfs_err_t e = rbfs_delete(abs);
    return ((e ? py_os_fail(e) : 0));
}
int sgnano_py_os_rename(const char *from, const char *to) {
    char a[300], b[300];
    if (((!py_abs(from, a, sizeof a)) || (!py_abs(to, b, sizeof b))))
        return py_os_invalid();
    const rbfs_err_t e = rbfs_rename(a, b);
    return ((e ? py_os_fail(e) : 0));
}
int sgnano_py_os_mkdir(const char *path) {
    char abs[300];
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_invalid();
    const rbfs_err_t e = rbfs_mkdir(abs);
    return ((e ? py_os_fail(e) : 0));
}
int sgnano_py_os_read_file(const char *path, void *buf, uint32_t max,
                           uint32_t *got) {
    char abs[300];
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_invalid();
    const rbfs_err_t e = rbfs_read(abs, buf, max, got);
    return ((e ? py_os_fail(e) : 0));
}
int sgnano_py_os_write_file(const char *path, const void *buf, uint32_t len) {
    char abs[300];
    if ((!py_abs(path, abs, sizeof abs)))
        return py_os_invalid();
    const rbfs_err_t e = rbfs_write(abs, buf, len);
    return ((e ? py_os_fail(e) : 0));
}

// ---- 画面の頼み（アプリ時間に screen_set_mode / 表示の切り替えをする）----
static volatile uint8_t py_rq_kind;
static volatile int py_rq_arg;
static const char *py_rq_result;
static py_inst_t *py_rq_owner;

void py_machine_app_time(void) {
    rbm_lr_apply();
    if ((py_rq_kind == 1)) {
        filer_release_sram();
        const bool was_lr = lr_is_open(), was_bm = bm8_is_open();
        app_fb_keep = true;
        py_rq_result = screen_set_mode((screen_mode_t)py_rq_arg);
        if ((((py_rq_result && (py_rq_arg >= 3)) && (py_rq_arg <= 6)) &&
             ecm_is_enabled())) {
            ecm_set_enabled(false);
            if (py_rq_owner)
                py_rq_owner->lan_off = true;
            py_rq_result = screen_set_mode((screen_mode_t)py_rq_arg);
        }
        app_fb_keep = false;
        if (py_rq_result)
            printf("[py] mode %d failed: %s (free %u largest %u)\n", py_rq_arg,
                   py_rq_result, (unsigned)vmem_free_total(),
                   (unsigned)vmem_free_largest());
        if ((!py_rq_result)) {
            vga_set_fb_visible((((py_rq_arg == SCREEN_TEXT_FB) ||
                                 (py_rq_arg == SCREEN_TEXT_LR_C8)) ||
                                (py_rq_arg == SCREEN_TEXT_LR_C4)));
            if ((lr_is_open() && (!was_lr)))
                rbm_lr_shadow_reset();
            rbterm_set_rows(
                ((py_rq_arg == SCREEN_TEXT_BM8) ? BM8_TEXT_ROWS : RBTERM_ROWS));
            if ((((!was_lr) && lr_is_open()) && py_rq_owner))
                py_rq_owner->lr_opened = true;
            if ((((!was_bm) && bm8_is_open()) && py_rq_owner))
                py_rq_owner->bm8_opened = true;
        }
        py_rq_kind = 0;
    } else if ((py_rq_kind == 2)) {
        vga_set_fb_visible((py_rq_arg != 0));
        py_rq_kind = 0;
    } else if ((py_rq_kind == 3)) {
        text_enable((py_rq_arg != 0));
        py_rq_kind = 0;
    } else if ((py_rq_kind == 4)) {
        app_fb_set_disp((unsigned)py_rq_arg);
        py_rq_kind = 0;
    } else if ((py_rq_kind == 5)) {
        app_fb_set_write((unsigned)py_rq_arg);
        py_rq_kind = 0;
    }
}
static void py_request(uint8_t kind, int arg) {
    py_inst_t *p = py_cur();
    // 【2026-12-04、監査 H2-8】シグナルで MB_ERR_INTR が返ると取れていないので、取れるまでやり直す
    while ((mb_mutex_lock((&py_rq_mx), MB_FOREVER) == MB_ERR_INTR)) {
    }
    py_rq_owner = p;
    py_rq_arg = arg;
    py_rq_kind = kind;
    while (py_rq_kind) {
        if ((p && p->slot->stop_req)) {
            py_rq_kind = 0;
            break;
        }
        (void)mb_sleep_us(1000);
    }
    py_rq_owner = NULL;
    mb_mutex_unlock((&py_rq_mx));
}
int sgnano_py_set_mode(int m) {
    py_inst_t *p = py_cur();
    // 【2026-12-04、監査 H2-8】シグナルで MB_ERR_INTR が返ると取れていないので、取れるまでやり直す
    while ((mb_mutex_lock((&py_rq_mx), MB_FOREVER) == MB_ERR_INTR)) {
    }
    py_rq_result = NULL;
    py_rq_owner = p;
    py_rq_arg = m;
    py_rq_kind = 1;
    while (py_rq_kind) {
        if ((p && p->slot->stop_req)) {
            py_rq_kind = 0;
            py_rq_owner = NULL;
            mb_mutex_unlock((&py_rq_mx));
            return -1;
        }
        (void)mb_sleep_us(1000);
    }
    const char *res = py_rq_result;
    py_rq_owner = NULL;
    mb_mutex_unlock((&py_rq_mx));
    return ((res ? -1 : 0));
}
bool sgnano_py_fb_visible(void) {
    return vga_fb_visible();
}
void sgnano_py_set_fb_visible(bool on) {
    py_request(2, on);
}
bool sgnano_py_text_visible(void) {
    return text_enabled();
}
void sgnano_py_set_text_visible(bool on) {
    py_request(3, on);
}
void sgnano_py_set_disp_page(int p) {
    if (((p >= 0) && (p < rbm_pages())))
        py_request(4, p);
}
void sgnano_py_set_write_page(int p) {
    if (((p >= 0) && (p < rbm_pages())))
        py_request(5, p);
}
void sgnano_py_vsync(unsigned n) {
    const py_slot_t *s = py_cur_slot();
    if (((s && s->stop_req) && s->executing))
        mp_raise_type((&mp_type_KeyboardInterrupt));
    rbm_wait_frames((n ? n : 1u));
}
void sgnano_py_text_clear(uint32_t attr) {
    rbterm_clear(attr);
}
unsigned sgnano_py_text_put(unsigned x, unsigned y, const char *s, unsigned n,
                            uint32_t attr) {
    return rbterm_put_at(x, y, s, n, attr);
}
uint32_t sgnano_py_text_attr(void) {
    return rbterm_attr();
}
void sgnano_py_text_set_attr(uint32_t attr) {
    rbterm_set_attr(attr);
}
unsigned sgnano_py_text_rows(void) {
    return rbterm_rows();
}
unsigned sgnano_py_text_cols(void) {
    return 80u;
}
bool sgnano_py_text_get(unsigned x, unsigned y, uint32_t *code,
                        uint32_t *attr) {
    uint16_t c = 0;
    uint32_t a = 0;
    if ((!rbterm_cell(x, y, (&c), (&a))))
        return false;
    if (code) {
        *code = c;
    }
    if (attr) {
        *attr = a;
    }
    return true;
}
bool sgnano_py_text_attr_at(unsigned x, unsigned y, uint32_t attr) {
    return rbterm_set_cell_attr(x, y, attr);
}
void sgnano_py_video_info(rbm_video_info_t *o) {
    rbm_video_info(o);
}
void sgnano_py_core_stat(rbm_core_stat_t *o, uint32_t *sub_pct_x10,
                         uint32_t *sub_us) {
    rbm_core_stat(o);
    rbm_core_stat_sub(sub_pct_x10, sub_us);
}
void sgnano_py_core_stat_wait(uint32_t *wait_pct_x10, uint32_t *wait_us) {
    rbm_core_stat_wait(wait_pct_x10, wait_us);
}
uint32_t sgnano_py_core_id(void) {
    return rbm_core_id();
}
unsigned sgnano_py_task_info(rbm_task_info_t *out, unsigned max) {
    return rbm_task_info(out, max);
}
void sgnano_py_sys_info(rbm_sys_info_t *o) {
    rbm_sys_info(o);
}
void sgnano_py_mouse(rbm_mouse_t *o) {
    rbm_mouse(o);
}
void sgnano_py_tablet(rbm_tablet_t *o) {
    rbm_tablet(o);
}
bool sgnano_py_pad(int i, rbm_pad_t *o) {
    return rbm_pad(i, o);
}
bool sgnano_py_storage(int i, rbm_msc_t *o) {
    return rbm_msc(i, o);
}
bool sgnano_py_snd_play(const void *data, uint32_t len, bool loop,
                        const char **why) {
    if ((!snd_is_open()))
        snd_open();
    return sndseq_play((const uint8_t *)data, len, loop, why);
}
void sgnano_py_snd_stop(void) {
    sndseq_stop();
}
bool sgnano_py_snd_pause(bool pause) {
    return sndseq_pause(pause);
}
bool sgnano_py_snd_playing(void) {
    return sndseq_playing();
}
bool sgnano_py_snd_paused(void) {
    return sndseq_paused();
}
uint32_t sgnano_py_snd_length(void) {
    return sndseq_length_ms();
}

// ---- sgnano_py.h の口 ----
void sgnano_py_term_write(const char *s, size_t n) {
    rbterm_write(s, (unsigned)n);
}
void sgnano_py_term_write_err(const char *s, size_t n) {
    rbterm_write_err(s, (unsigned)n);
}

int sgnano_py_key_read(void) {
    py_inst_t *p = py_cur();
    if ((!p))
        return 0x04;
    py_slot_t *s = p->slot;
    for (;;) {
        if ((p->tail != p->head)) {
            const int k = p->keys[(p->tail % PY_KEYS)];
            p->tail++;
            return k;
        }
        if (s->stop_req) {
            if (s->executing)
                mp_raise_type((&mp_type_KeyboardInterrupt));
            return (((p->quit_seq++) ? 0x04 : 0x03));
        }
        if (rbterm_sink_has_in()) {
            unsigned char c;
            const int n = rbterm_sink_read((&c), 1);
            return (((n > 0) ? (int)c : 0x04));
        }
        (void)mb_sleep_us(1000);
    }
}

unsigned sgnano_py_cell_width(unsigned cp) {
    return text_cell_width(cp);
}
int sgnano_py_key_read_line(void) {
    py_inst_t *p = py_cur();
    if ((!p))
        return 0x04;
    py_slot_t *s = p->slot;
    for (;;) {
        if ((p->ime_pi < p->ime_pn))
            return (uint8_t)p->ime_pend[(p->ime_pi++)];
        const int k = sgnano_py_key_read();
        if (s->stop_req) {
            sgx_ime_undraw();
            p->ime_line = false;
            return k;
        }
        sgx_ime_undraw();
        char c[sizeof p->ime_pend];
        const bool used = ((sgx_ime_key(k, c, sizeof c) != 0));
        p->ime_pn = (unsigned)strlen(c);
        p->ime_pi = 0;
        if (p->ime_pn)
            memcpy(p->ime_pend, c, p->ime_pn);
        p->ime_line = sgx_ime_composing();
        if (p->ime_line)
            sgx_ime_draw_saved((TATTR(15, 0) | TATTR_UNDER));
        if ((!used))
            return k;
    }
}

int sgnano_py_key_read_nb(void) {
    py_inst_t *p = py_cur();
    if ((!p))
        return -1;
    if ((p->tail != p->head)) {
        const int k = p->keys[(p->tail % PY_KEYS)];
        p->tail++;
        return k;
    }
    if ((p->slot->stop_req && p->slot->executing))
        mp_raise_type((&mp_type_KeyboardInterrupt));
    return -1;
}

void sgnano_py_text_puts(const char *s) {
    rbterm_puts(s);
}
unsigned sgnano_py_term_cols(void) {
    return 80;
}
unsigned sgnano_py_term_rows(void) {
    return rbterm_rows();
}

uint32_t sgnano_py_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}
uint32_t sgnano_py_us(void) {
    return (uint32_t)time_us_64();
}
void sgnano_py_delay_us(uint32_t us) {
    (void)mb_sleep_us((us ? us : 1u));
}

void *sgnano_py_psram_alloc(size_t n, size_t align) {
    void *p =
        pmem_alloc(n, ((align < 8u) ? 8u : align), VMEM_PLANE, "python block");
    return cached(p);
}
void sgnano_py_psram_free(void *p) {
    if (p)
        pmem_free(uncached(p));
}
size_t sgnano_py_psram_largest(void) {
    return pmem_free_largest();
}
bool sgnano_py_stop_requested(void) {
    const py_slot_t *s = py_cur_slot();
    return ((s ? s->stop_req : false));
}
