// sgcore の mruby ヘッドレス SMP 実行エンジン（2026-12-20）。
// build_mruby/out/rp2350/lib/libmruby.a と src/ruby/mrb/* を最大 RB_CHILD_MAX 本並行で走らせる。
// PSRAM があるときはキャッシュ窓、無いときは SRAM のみで動作する。
#include "sgcore.h"
#include <m33beatos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app/rtc.h"
#include "gpio/userio.h"
#include "hardware/watchdog.h"
#include "ipc/ipc.h"
#include "mem/vmem.h"
#include "pico/stdlib.h"
#include "psram/psram.h"
#include "ruby/rbchild.h"
#include "ruby/rbcore.h"
#include "ruby/rbfs.h"
#include "ruby/rbmach.h"
#include "ruby/rbpath.h"
#include "ruby/rbrun.h"
#include "ruby/rbterm.h"
#include "sgnano_heap.h"

#define RB_CHILD_MAX 4u // rb_vm_slot 1..4 を使う（0 は予約）
#define RB_STACK_PSRAM (64u * 1024u)
#define RB_STACK_SRAM (16u * 1024u)
#define RB_HEAP_INIT_PSRAM (128u * 1024u)
#define RB_HEAP_INIT_SRAM (160u * 1024u)
#define RB_TICK_STACK (4u * 1024u)

// ARM VFP (-mfloat-abi=softfp) で s16-s31 を保存する自前 setjmp / longjmp
typedef struct {
    uint32_t core[10]; // r4-r11, sp, lr
    uint32_t vfp[16];  // s16-s31
} rb_jmp_buf[1];

__attribute__((naked, returns_twice, noinline)) static int
rb_setjmp(rb_jmp_buf jb) {
    (void)jb;
    __asm__ volatile("mov ip, sp\n"
                     "stmia r0!, {r4-r11, ip, lr}\n"
                     "vstmia r0!, {s16-s31}\n"
                     "movs r0, #0\n"
                     "bx lr\n");
}
__attribute__((naked, noreturn, noinline)) static void
rb_longjmp(rb_jmp_buf jb, int val) {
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

void rb_core_init_lock(void);

typedef struct {
    mb_task_t tcb;
    volatile bool used;
    volatile bool done;
    volatile bool stop_req;
    volatile bool suspended;
    volatile bool jmp_ready;
    int slot; // 1..4
    int exit_code;
    rb_jmp_buf jb;
    uint8_t *heap;
    uint32_t heap_bytes;
    uint8_t *stack;
    uint32_t stack_bytes;
    uint8_t *src;
    uint32_t src_len;
    char cwd[264];
    char name[64];
    char out_path[264];
    char argv_buf[4][100];
    int argc;
    bool repl, check_only, compile_only;
    bool has_sink;
    rbterm_sink_t sink;
    uint8_t *out_buf;
    uint32_t out_len;
} rb_slot_t;

static mb_mutex_t rb_mx;
static mb_mutex_t rb_tick_mx;
static rb_slot_t rb_slots[RB_CHILD_MAX];
static volatile int rb_fg_child = -1;
static volatile bool rb_shell_busy;
static volatile bool rb_shell_stop;
static volatile bool rb_shell_susp;

// mruby-task 用 tick タスク（割り込みではなく M33BEATOS タスクから呼ぶことでフラッシュ安全・SMP 安全）
static mb_task_t tick_tcb;
static uint8_t tick_stack[RB_TICK_STACK] __attribute__((aligned(8)));
static volatile uint32_t tick_refs;
static volatile uint8_t irq_depth[8];
static volatile uint32_t irq_total;
volatile uint32_t rb_tick_feed_wd;
volatile uint32_t rb_tick_count;
volatile bool rb_want_run;

static void rlock(void) {
    mb_mutex_lock_always((&rb_mx));
}
static void runlock(void) {
    (void)mb_mutex_unlock((&rb_mx));
}

static rb_slot_t *rb_cur_slot(void) {
    const mb_task_t *me = mb_self();
    if ((!me))
        return NULL;
    for (unsigned i = 0; (i < RB_CHILD_MAX); (i++)) {
        if ((rb_slots[i].used && ((&rb_slots[i].tcb) == me)))
            return (&rb_slots[i]);
    }
    return NULL;
}

int rb_vm_slot(void) {
    const rb_slot_t *s = rb_cur_slot();
    return ((s ? s->slot : 0));
}

static void tick_task(void *arg) {
    (void)arg;
    for (;;) {
        if ((tick_refs > 0u)) {
            mb_mutex_lock_always((&rb_tick_mx));
            if ((irq_total == 0u)) {
                rb_tick_count++;
                rb_vm_tick();
            }
            (void)mb_mutex_unlock((&rb_tick_mx));
            (void)mb_sleep_us(1000u);
        } else {
            (void)mb_sleep_us(10000u);
        }
    }
}

void rb_init(void) {
    mb_mutex_init((&rb_mx), "rb");
    mb_mutex_init((&rb_tick_mx), "rb_tick");
    rb_core_init_lock();
    (void)mb_task_create((&tick_tcb), "rb_tick", tick_task, NULL, tick_stack,
                         sizeof tick_stack, 18u);
}

void rb_tick_start(void) {
    mb_mutex_lock_always((&rb_tick_mx));
    tick_refs++;
    (void)mb_mutex_unlock((&rb_tick_mx));
}
void rb_tick_stop(void) {
    mb_mutex_lock_always((&rb_tick_mx));
    if (tick_refs)
        tick_refs--;
    (void)mb_mutex_unlock((&rb_tick_mx));
}
void rb_tick_feed_set(unsigned bit, bool on) {
    if (on)
        rb_tick_feed_wd |= (1u << bit);
    else
        rb_tick_feed_wd &= (~(1u << bit));
}
void mrb_task_disable_irq(void) {
    const unsigned sl = (unsigned)rb_vm_slot();
    mb_mutex_lock_always((&rb_tick_mx));
    if ((sl < 8u)) {
        irq_depth[sl]++;
        irq_total++;
    }
    (void)mb_mutex_unlock((&rb_tick_mx));
}
void mrb_task_enable_irq(void) {
    const unsigned sl = (unsigned)rb_vm_slot();
    mb_mutex_lock_always((&rb_tick_mx));
    if (((sl < 8u) && irq_depth[sl])) {
        irq_depth[sl]--;
        irq_total--;
    }
    (void)mb_mutex_unlock((&rb_tick_mx));
}
void rb_tick_irq_reset(int slot) {
    if (((slot < 0) || (slot >= 8)))
        return;
    mb_mutex_lock_always((&rb_tick_mx));
    irq_total -= irq_depth[slot];
    irq_depth[slot] = 0;
    rb_tick_feed_wd &= (~((1u << (unsigned)slot) | (1u << (8u + (unsigned)slot))));
    (void)mb_mutex_unlock((&rb_tick_mx));
}
void mrbc_hal_disable_irq(void) {
    mrb_task_disable_irq();
}
void mrbc_hal_enable_irq(void) {
    mrb_task_enable_irq();
}
void mrbc_hal_init(void) {
}

// ---- mruby HAL ----
int mrbc_hal_write(int fd, const void *buf, int nbytes) {
    if (((!buf) || (nbytes <= 0)))
        return 0;
    if ((fd == 2))
        rbterm_write_err((const char *)buf, (unsigned)nbytes);
    else
        rbterm_write((const char *)buf, (unsigned)nbytes);
    return nbytes;
}

bool rb_stop_requested(void) {
    const rb_slot_t *s = rb_cur_slot();
    return ((s ? s->stop_req : false));
}

void rb_request_stop(void) {
    const int fg = rb_fg_child;
    if (((fg >= 0) && (fg < (int)RB_CHILD_MAX) && rb_slots[fg].used))
        rb_slots[fg].stop_req = true;
}

void rb_stop_point(void) {
    rb_slot_t *s = rb_cur_slot();
    if ((s && s->stop_req && s->jmp_ready))
        rb_longjmp(s->jb, 1);
}

void rb_hal_after_slice(void) {
    rb_stop_point();
    mb_yield();
}

void mrbc_hal_idle_cpu(void) {
    rb_stop_point();
    (void)mb_sleep_us(1000u);
}

unsigned rb_stdin_read(unsigned char *buf, unsigned max) {
    if (((!buf) || (!max)))
        return 0;
    if (rbterm_sink_has_in()) {
        unsigned n = 0;
        while ((n < max)) {
            unsigned char c = 0;
            const int r = rbterm_sink_read((&c), 1u);
            if ((r <= 0))
                break;
            buf[n++] = c;
            if ((c == '\n'))
                break;
        }
        return n;
    }
    unsigned n = 0;
    while ((n < max)) {
        rb_stop_point();
        const int k = rbm_key(false);
        if ((k < 0)) {
            (void)mb_sleep_us(5000u);
            continue;
        }
        if (((k == 0x03) || (k == 0x04)))
            break;
        if (((k == '\r') || (k == '\n'))) {
            rbterm_write("\n", 1u);
            buf[n++] = '\n';
            break;
        }
        if ((((k == 0x08) || (k == 0x7F)) && (n > 0u))) {
            n--;
            rbterm_back();
            continue;
        }
        if (((k >= 0x20) && (k < 0x7F))) {
            const char ch = (char)k;
            rbterm_write((&ch), 1u);
            buf[n++] = (unsigned char)k;
        }
    }
    return n;
}

bool rb_active(void) {
    for (unsigned i = 0; (i < RB_CHILD_MAX); (i++))
        if (rb_slots[i].used)
            return true;
    return false;
}

void mrbc_hal_abort(const char *msg);
void mrbc_hal_abort(const char *msg) {
    rbterm_puts_err("mruby abort: ");
    rbterm_puts_err(msg ? msg : "fatal");
    rbterm_puts_err("\n");
    rb_slot_t *s = rb_cur_slot();
    if ((s && s->jmp_ready)) {
        s->exit_code = 1;
        rb_longjmp(s->jb, 2);
    }
    for (;;)
        (void)mb_sleep_us(100000u);
}

bool rb_child_is_background(void);
bool rb_child_is_background(void) {
    const rb_slot_t *s = rb_cur_slot();
    return ((s && s->has_sink));
}

// ---- rbm_* 実体（時間・システム・ヘッドレス機器）----
uint32_t rbm_seed(void) {
    return (uint32_t)(mb_now_us() ^ 0xA5A55A5Au);
}
uint32_t rbm_core_id(void) {
    return mb_core_id();
}
void rbm_video_info(rbm_video_info_t *o) {
    if (!o)
        return;
    memset(o, 0, sizeof *o);
    o->timing = "headless";
    o->mode_name = "headless";
    o->fb_name = "none";
}
void rbm_core_stat(rbm_core_stat_t *o) {
    if (o)
        memset(o, 0, sizeof *o);
}
void rbm_core_stat_sub(uint32_t *sub_pct_x10, uint32_t *sub_us) {
    if (sub_pct_x10)
        *sub_pct_x10 = 0;
    if (sub_us)
        *sub_us = 0;
}
void rbm_core_stat_wait(uint32_t *wait_pct_x10, uint32_t *wait_us) {
    if (wait_pct_x10)
        *wait_pct_x10 = 0;
    if (wait_us)
        *wait_us = 0;
}
unsigned rbm_task_info(rbm_task_info_t *out, unsigned max) {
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
void rbm_sys_info(rbm_sys_info_t *o) {
    if ((!o))
        return;
    memset(o, 0, sizeof *o);
    mem_stat_t sm;
    mem_stat(false, (&sm));
    o->uptime_s = (uint32_t)(mb_now_us() / 1000000u);
    o->mem_free = sm.free;
    o->mem_largest = sm.largest;
}
void rbm_mouse(rbm_mouse_t *o) {
    if (o)
        memset(o, 0, sizeof *o);
}
void rbm_tablet(rbm_tablet_t *o) {
    if (o)
        memset(o, 0, sizeof *o);
}
bool rbm_pad(int i, rbm_pad_t *o) {
    (void)i;
    if (o)
        memset(o, 0, sizeof *o);
    return false;
}
bool rbm_pad_ex(int i, rbm_pad_ex_t *o) {
    (void)i;
    if (o)
        memset(o, 0, sizeof *o);
    return false;
}
bool rbm_pad_rumble(int i, int weak, int strong) {
    (void)i, (void)weak, (void)strong;
    return false;
}
bool rbm_msc(int i, rbm_msc_t *o) {
    (void)i;
    if (o)
        memset(o, 0, sizeof *o);
    return false;
}

// ---- ヘッドレスで外した mruby サブモジュールの空 init ----
struct mrb_state;
struct RClass;
void rbmachine_fb_init(struct mrb_state *mrb, struct RClass *cls_fb) {
    (void)mrb, (void)cls_fb;
}
void rbmachine_bitmap_init(struct mrb_state *mrb, struct RClass *cls_bm) {
    (void)mrb, (void)cls_bm;
}
void rbmachine_lowres_init(struct mrb_state *mrb, struct RClass *cls_lr) {
    (void)mrb, (void)cls_lr;
}
void rbmachine_gfx_init(struct mrb_state *mrb, struct RClass *m,
                        struct RClass *cls_fb, struct RClass *cls_bm) {
    (void)mrb, (void)m, (void)cls_fb, (void)cls_bm;
}
bool rbsound_mrb_init(struct mrb_state *mrb) {
    (void)mrb;
    return true;
}
bool rbsheet_mrb_init(struct mrb_state *mrb) {
    (void)mrb;
    return true;
}
bool rbsocket_mrb_init(struct mrb_state *mrb) {
    (void)mrb;
    return true;
}

// ---- mruby 実行タスク ----
static void rb_run_repl(rb_slot_t *s) {
    char acc[2048];
    unsigned acc_n = 0;
    char err[256];
    for (;;) {
        rb_stop_point();
        if ((!rbterm_sink_has_in()))
            rbterm_puts((acc_n ? "mirb* " : "mirb> "));
        unsigned char line[256];
        const unsigned r = rb_stdin_read(line, (sizeof(line) - 1u));
        if ((r == 0u))
            break;
        line[r] = 0;
        if (((acc_n == 0u) &&
             ((!strcmp((const char *)line, "exit\n")) ||
              (!strcmp((const char *)line, "quit\n")))))
            break;
        if (((acc_n + r) >= sizeof acc)) {
            rbterm_puts_err("mirb: line too long\n");
            acc_n = 0;
            continue;
        }
        memcpy((acc + acc_n), line, r);
        acc_n += r;
        acc[acc_n] = 0;
        bool more = false;
        err[0] = 0;
        if ((!rb_repl_eval(acc, acc_n, (&more), err, sizeof err))) {
            if (more)
                continue;
            if (err[0]) {
                rbterm_puts_err(err);
                rbterm_puts_err("\n");
            }
        }
        acc_n = 0;
    }
    (void)s;
}

static void rb_task(void *arg) {
    rb_slot_t *s = arg;
    if (s->stop_req) {
        s->done = true;
        return;
    }
    if (s->has_sink)
        rbterm_bind_task(mb_self(), s->sink.out, s->sink.in, s->sink.user);

    rb_core_init(s->heap, s->heap_bytes, NULL);
    char err[256];
    err[0] = 0;
    if ((!rb_core_files_init(s->cwd, err, sizeof err))) {
        if (err[0]) {
            rbterm_puts_err(err);
            rbterm_puts_err("\n");
        }
        s->exit_code = 1;
        goto cleanup;
    }
    if ((s->argc > 0)) {
        const char *av[4];
        for (int i = 0; (i < s->argc); (i++))
            av[i] = s->argv_buf[i];
        rb_core_set_argv(s->argc, av);
    }

    rb_tick_start();
    const int jmp = rb_setjmp(s->jb);
    if ((jmp == 0)) {
        s->jmp_ready = true;
        if (s->repl) {
            rb_run_repl(s);
            s->exit_code = 0;
        } else if (s->check_only) {
            uint32_t mlen = 0;
            uint8_t *mrb = rb_compile((const char *)s->src, s->src_len, (&mlen),
                                      err, sizeof err);
            if (mrb) {
                rb_free(mrb);
                rbterm_puts("Syntax OK\n");
                s->exit_code = 0;
            } else {
                rbterm_puts_err(err[0] ? err : "syntax error");
                rbterm_puts_err("\n");
                s->exit_code = 1;
            }
        } else if (s->compile_only) {
            uint32_t mlen = 0;
            uint8_t *mrb = rb_compile((const char *)s->src, s->src_len, (&mlen),
                                      err, sizeof err);
            if (mrb) {
                uint8_t *cp = pmem_alloc(mlen, 8u, VMEM_PLANE, "mrbc out");
                if (cp) {
                    memcpy(cp, mrb, mlen);
                    s->out_buf = cp;
                    s->out_len = mlen;
                    s->exit_code = 0;
                } else {
                    rbterm_puts_err("mrbc: out of memory\n");
                    s->exit_code = 1;
                }
                rb_free(mrb);
            } else {
                rbterm_puts_err(err[0] ? err : "compile error");
                rbterm_puts_err("\n");
                s->exit_code = 1;
            }
        } else {
            uint8_t *mrb = NULL;
            bool own_mrb = false;
            if (rb_is_mrb(s->src, s->src_len)) {
                mrb = s->src;
            } else {
                uint32_t mlen = 0;
                mrb = rb_compile((const char *)s->src, s->src_len, (&mlen), err,
                                 sizeof err);
                own_mrb = true;
            }
            if ((!mrb)) {
                rbterm_puts_err(err[0] ? err : "compile error");
                rbterm_puts_err("\n");
                s->exit_code = 1;
            } else if ((!rb_load(mrb, err, sizeof err))) {
                rbterm_puts_err(err[0] ? err : "load error");
                rbterm_puts_err("\n");
                s->exit_code = 1;
                if (own_mrb)
                    rb_free(mrb);
            } else {
                const bool ok = rb_vm_run();
                if (own_mrb)
                    rb_free(mrb);
                s->exit_code = (ok ? 0 : 1);
            }
        }
    } else {
        // stop_req (1) または abort (2) による停止
        if ((jmp == 1))
            s->exit_code = 130;
    }
    s->jmp_ready = false;
    rb_tick_stop();

cleanup:
    rb_core_cleanup();
    userio_pio2_release(-2);
    userio_mculink_release(-2);
    rb_tick_irq_reset(s->slot);
    rbterm_unbind_task(mb_self());
    s->done = true;
}

// ---- シェル子の口（rbchild.h）----
int rb_child_open_ex(const rb_child_opts_t *o, const char **why) {
    if ((!o)) {
        if (why)
            *why = "invalid options";
        return -1;
    }
    rlock();
    int id = -1;
    for (unsigned i = 0; (i < RB_CHILD_MAX); (i++)) {
        if ((!rb_slots[i].used)) {
            memset((&rb_slots[i]), 0, sizeof rb_slots[i]);
            rb_slots[i].used = true;
            rb_slots[i].slot = (int)(i + 1u);
            id = (int)i;
            break;
        }
    }
    runlock();
    if ((id < 0)) {
        if (why)
            *why = "too many mruby instances";
        return -1;
    }

    rb_slot_t *s = (&rb_slots[id]);
    snprintf(s->cwd, sizeof s->cwd, "%s",
             ((o->cwd && o->cwd[0]) ? o->cwd : "S:/"));
    snprintf(s->name, sizeof s->name, "%s",
             ((o->name && o->name[0]) ? o->name : "mruby"));
    if (o->out_path)
        snprintf(s->out_path, sizeof s->out_path, "%s", o->out_path);
    s->repl = o->repl;
    s->check_only = o->check_only;
    s->compile_only = o->compile_only;
    if (o->sink) {
        s->sink = *o->sink;
        s->has_sink = true;
    }
    int ac = ((o->argc > 4) ? 4 : o->argc);
    if ((ac < 0))
        ac = 0;
    s->argc = ac;
    for (int i = 0; (i < ac); (i++))
        snprintf(s->argv_buf[i], sizeof s->argv_buf[i], "%s",
                 (o->argv[i] ? o->argv[i] : ""));

    if (o->text) {
        s->src = pmem_alloc((o->text_len + 1u), 8u, VMEM_PLANE, "mruby src");
        if ((!s->src)) {
            if (why)
                *why = "no memory for mruby source";
            s->used = false;
            return -1;
        }
        memcpy(s->src, o->text, o->text_len);
        s->src[o->text_len] = 0;
        s->src_len = o->text_len;
    } else if (((!o->repl) && o->path && o->path[0])) {
        const uint32_t sz = (o->size ? o->size : 1u);
        s->src = pmem_alloc((sz + 1u), 8u, VMEM_PLANE, "mruby src");
        if ((!s->src)) {
            if (why)
                *why = "no memory for mruby source";
            s->used = false;
            return -1;
        }
        uint32_t got = 0;
        const rbfs_err_t e = rbfs_read(o->path, s->src, sz, (&got));
        if ((e != RBFS_OK)) {
            if (why)
                *why = rbfs_strerror(e);
            (void)pmem_free(s->src);
            s->src = NULL;
            s->used = false;
            return -1;
        }
        s->src[got] = 0;
        s->src_len = got;
    }

    s->heap_bytes = (psram_bytes ? RB_HEAP_INIT_PSRAM : RB_HEAP_INIT_SRAM);
    s->stack_bytes = (psram_bytes ? RB_STACK_PSRAM : RB_STACK_SRAM);
    s->heap = pmem_alloc(s->heap_bytes, 8u, VMEM_PLANE, "mruby heap");
    if (((!s->heap) && (!psram_bytes))) {
        static const uint32_t fb[] = {(144u * 1024u), (128u * 1024u),
                                      (112u * 1024u)};
        for (unsigned i = 0; ((i < 3u) && (!s->heap)); (i++)) {
            s->heap_bytes = fb[i];
            s->heap = pmem_alloc(s->heap_bytes, 8u, VMEM_PLANE, "mruby heap");
        }
    }
    s->stack = pmem_alloc(s->stack_bytes, 8u, VMEM_HEAP_HIGH, "mruby stack");
    if (((!s->heap) || (!s->stack))) {
        if (why)
            *why = "no memory for mruby heap/stack";
        if (s->heap)
            (void)pmem_free(s->heap);
        if (s->stack)
            (void)pmem_free(s->stack);
        if (s->src)
            (void)pmem_free(s->src);
        s->used = false;
        return -1;
    }

    if ((mb_task_create((&s->tcb), "mruby", rb_task, s, s->stack,
                        s->stack_bytes, 22u) != MB_OK)) {
        if (why)
            *why = "could not start the mruby task";
        (void)pmem_free(s->heap);
        (void)pmem_free(s->stack);
        if (s->src)
            (void)pmem_free(s->src);
        s->used = false;
        return -1;
    }
    return id;
}

bool rb_child_active(int id) {
    if (((id < 0) || (id >= (int)RB_CHILD_MAX)))
        return false;
    const rb_slot_t *s = (&rb_slots[id]);
    return (s->used && ((!s->done) || (s->tcb.state != MB_T_DEAD)));
}

int rb_child_code(int id) {
    if (((id < 0) || (id >= (int)RB_CHILD_MAX)))
        return 1;
    return rb_slots[id].exit_code;
}

void rb_child_stop(int id) {
    if (((id < 0) || (id >= (int)RB_CHILD_MAX)))
        return;
    rb_slot_t *s = (&rb_slots[id]);
    if ((!s->used))
        return;
    s->stop_req = true;
    if (s->suspended)
        (void)rb_child_resume(id);
}

void rb_child_force_stop(int id) {
    if (((id < 0) || (id >= (int)RB_CHILD_MAX)))
        return;
    rb_slot_t *s = (&rb_slots[id]);
    if (((!s->used) || (s->tcb.state == MB_T_DEAD)))
        return;
    s->stop_req = true;
    s->suspended = false;
    (void)mb_kill((&s->tcb), MB_SIGKILL);
}

bool rb_child_suspend(int id) {
    if (((id < 0) || (id >= (int)RB_CHILD_MAX)))
        return false;
    rb_slot_t *s = (&rb_slots[id]);
    if (((!s->used) || s->done || s->suspended))
        return false;
    if ((mb_kill((&s->tcb), MB_SIGSTOP) != MB_OK))
        return false;
    s->suspended = true;
    return true;
}

bool rb_child_resume(int id) {
    if (((id < 0) || (id >= (int)RB_CHILD_MAX)))
        return false;
    rb_slot_t *s = (&rb_slots[id]);
    if (((!s->used) || (!s->suspended)))
        return false;
    if ((mb_kill((&s->tcb), MB_SIGCONT) != MB_OK))
        return false;
    s->suspended = false;
    return true;
}

bool rb_child_suspended(int id) {
    if (((id < 0) || (id >= (int)RB_CHILD_MAX)))
        return false;
    return rb_slots[id].suspended;
}

void rb_child_set_fg(int id) {
    rb_fg_child = id;
}

void rb_child_reset_stop(void) {
    rb_shell_stop = false;
    rb_shell_susp = false;
}

bool rb_child_take_output(int id, const char **path, uint8_t **buf,
                          uint32_t *len) {
    if (((id < 0) || (id >= (int)RB_CHILD_MAX)))
        return false;
    rb_slot_t *s = (&rb_slots[id]);
    if (((!s->used) || (!s->out_buf)))
        return false;
    if (path)
        *path = s->out_path;
    if (buf)
        *buf = s->out_buf;
    if (len)
        *len = s->out_len;
    return true;
}

void rb_child_output_done(int id) {
    if (((id < 0) || (id >= (int)RB_CHILD_MAX)))
        return;
    rb_slot_t *s = (&rb_slots[id]);
    if (s->out_buf) {
        (void)pmem_free(s->out_buf);
        s->out_buf = NULL;
        s->out_len = 0;
    }
}

void rb_child_release(int id) {
    if (((id < 0) || (id >= (int)RB_CHILD_MAX)))
        return;
    rb_slot_t *s = (&rb_slots[id]);
    if ((!s->used))
        return;
    const uint64_t t0 = mb_now_us();
    while (((s->tcb.state != MB_T_DEAD) && ((mb_now_us() - t0) < 2000000u)))
        (void)mb_sleep_us(1000u);
    if ((!s->done)) {
        rb_core_abandon_slot(s->slot);
        rb_tick_irq_reset(s->slot);
    }
    rbterm_unbind_task((&s->tcb));
    if (s->out_buf) {
        (void)pmem_free(s->out_buf);
        s->out_buf = NULL;
    }
    if (s->heap) {
        (void)pmem_free(s->heap);
        s->heap = NULL;
    }
    if (s->stack) {
        (void)pmem_free(s->stack);
        s->stack = NULL;
    }
    if (s->src) {
        (void)pmem_free(s->src);
        s->src = NULL;
    }
    rlock();
    s->used = false;
    runlock();
}

void rb_shell_child_busy(bool on) {
    rb_shell_busy = on;
}
bool rb_shell_is_child_busy(void) {
    return rb_shell_busy;
}
bool rb_take_shell_child_stop(void) {
    const bool v = rb_shell_stop;
    rb_shell_stop = false;
    return v;
}
bool rb_take_shell_child_susp(void) {
    const bool v = rb_shell_susp;
    rb_shell_susp = false;
    return v;
}
void rb_shell_post_stop(void) {
    rb_shell_stop = true;
}
void rb_shell_post_susp(void) {
    rb_shell_susp = true;
}
