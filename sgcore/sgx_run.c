// sgcore の SGX ローダー・実行エンジン（2026-12-20）。
// 再配置可能な .sgx ファイルを PSRAM（無ければ SRAM）へ読み込み、M33BEATOS（SMP）
// のタスクとして両コアで実行する。画面・音・MIDI は持たないヘッドレス構成。
#include "sgcore.h"
#include <m33beatos.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app/rtc.h"
#include "archive/arcfw.h"
#include "dsp/fft_work.h"
#include "filer/filer.h"
#include "gpio/userio.h"
#include "sgx/sgx_fft.h"
#include "hardware/clocks.h"
#include "hardware/sync.h"
#include "input/ansikey.h"
#include "input/keycode.h"
#include "ipc/ipc.h"
#include "mem/vmem.h"
#include "pico/stdlib.h"
#include "psram/psram.h"
#include "ruby/rbfs.h"
#include "ruby/rbmach.h"
#include "ruby/rbpath.h"
#include "ruby/rbterm.h"
#include "sgx/cpu_guess.h"
#include "sgx/sgx.h"
#include "sgx/sgx_fmt.h"
#include "sgx/sgx_strtod.h"
#include "sgx_api.h"
#include "shell/sh_int.h"
#include "storage/sysdisk.h"

#define SGX_MAX_PROGS 8u
#define SGX_MAX_TASKS 20u
#define SGX_MAX_ALLOCS 64u
#define SGX_MAX_FILES 16u
#define SGX_MAX_SHARES 16u
#define SGX_STACK_MAX (4u * 1024u * 1024u)

// ARM VFP (-mfloat-abi=softfp) で s16-s31 を保存する自前 setjmp / longjmp
typedef struct {
    uint32_t core[10]; // r4-r11, sp, lr
    uint32_t vfp[16];  // s16-s31
} sgx_jmp_buf[1];

__attribute__((naked, returns_twice, noinline)) static int
sgx_setjmp(sgx_jmp_buf jb) {
    (void)jb;
    __asm__ volatile("mov ip, sp\n"
                     "stmia r0!, {r4-r11, ip, lr}\n"
                     "vstmia r0!, {s16-s31}\n"
                     "movs r0, #0\n"
                     "bx lr\n");
}
__attribute__((naked, noreturn, noinline)) static void
sgx_longjmp(sgx_jmp_buf jb, int val) {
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

typedef struct {
    void *p;
    bool sram;
} sgx_alloc_t;

typedef struct {
    bool used;
    volatile bool done;
    volatile bool stop_req;
    bool suspended;
    int id;
    int code;
    uint8_t *mem;
    uint32_t mem_bytes;
    uint8_t *base;
    uint32_t flags;
    uint32_t stack;
    uint16_t abi_major, abi_minor;
    sgx_entry_t builtin;
    int argc;
    char **argv;
    char *argv_buf;
    char dir[260];
    char path[260];
    bool has_sink;
    rbterm_sink_t sink;
    sgx_alloc_t allocs[SGX_MAX_ALLOCS];
    rbfs_ra_t *files[SGX_MAX_FILES];
} sgx_prog_t;

struct sgx_task {
    bool used;
    bool is_main;
    volatile bool done;
    volatile bool joined;
    sgx_prog_t *prog;
    mb_task_t tcb;
    uint8_t *stack_mem;
    bool stack_sram;
    void (*fn)(void *);
    void *arg;
    sgx_jmp_buf jb;
};

typedef struct {
    char name[16];
    void *ptr;
} sgx_share_t;

typedef struct sgx_queue {
    uint8_t *buf;
    uint32_t item_bytes, cap, head, tail, count;
    mb_mutex_t mx;
    mb_sem_t items, spaces;
} sgx_queue_impl_t;

static mb_mutex_t sgx_mx;
static sgx_prog_t progs[SGX_MAX_PROGS];
static struct sgx_task tasks[SGX_MAX_TASKS];
static sgx_share_t shares[SGX_MAX_SHARES];
static const sgx_api_t sgx_api_tbl;
static bool tp_valid;

static void slock(void) {
    mb_mutex_lock_always((&sgx_mx));
}
static void sunlock(void) {
    (void)mb_mutex_unlock((&sgx_mx));
}

void sgx_init(void) {
    mb_mutex_init((&sgx_mx), "sgx");
}

static struct sgx_task *cur_task(void) {
    mb_task_t *me = mb_self();
    if ((!me))
        return NULL;
    for (unsigned i = 0; (i < SGX_MAX_TASKS); (i++))
        if ((tasks[i].used && ((&tasks[i].tcb) == me)))
            return (&tasks[i]);
    return NULL;
}
static sgx_prog_t *cur_prog(void) {
    struct sgx_task *t = cur_task();
    return ((t ? t->prog : NULL));
}
int sgx_current_program_id(void) {
    const sgx_prog_t *g = cur_prog();
    return ((g ? g->id : -1));
}

static bool path_abs(const char *path, char *out, unsigned max) {
    if (((!path) || (!path[0])))
        return false;
    if ((path[1] == ':')) {
        snprintf(out, max, "%s", path);
        return true;
    }
    const sgx_prog_t *g = cur_prog();
    const char *dir = ((g && g->dir[0]) ? g->dir : "S:/");
    const size_t dl = strlen(dir);
    if ((path[0] == '/'))
        snprintf(out, max, "%c:%s", dir[0], path);
    else if ((dl && (dir[dl - 1u] == '/')))
        snprintf(out, max, "%s%s", dir, path);
    else
        snprintf(out, max, "%s/%s", dir, path);
    return true;
}

// ---- ヘッダ検査・読み込み・再配置 ----
bool sgx_is_image(const uint8_t *p, uint32_t n) {
    return (((n >= sizeof(sgx_header_t)) &&
             (((const sgx_header_t *)(const void *)p)->magic == SGX_MAGIC)));
}

static const char *check_header(const sgx_header_t *h, uint32_t n) {
    if (((h->magic != SGX_MAGIC) || (h->header_size < sizeof(sgx_header_t))))
        return "not an SGX program";
    if (((h->abi_major != SGX_ABI_MAJOR) &&
         (h->abi_major != SGX_ABI_COMPAT_MAJOR)))
        return "the program needs another ABI version";
    if (((h->abi_major == SGX_ABI_MAJOR) && (h->abi_minor > SGX_ABI_MINOR)))
        return "the program needs a newer firmware (ABI minor)";
    if ((h->link_base != SGX_LINK_BASE))
        return "the program is linked at another address";
    if (((((uint64_t)h->image_size + ((uint64_t)h->reloc_count * 4u)) != n) ||
         (((uint64_t)h->image_size + h->bss_size) > SGX_LOAD_MAX)))
        return "bad image size";
    if ((((h->entry < sizeof *h) || (h->entry >= h->image_size)) ||
         (!(h->entry & 1u))))
        return "bad entry";
    if ((h->stack_size > SGX_STACK_MAX))
        return "bad stack size";
    return NULL;
}

static const char *place_image(sgx_prog_t *g, const sgx_header_t *h,
                               uint32_t n) {
    const uint32_t need =
        ((((h->image_size + h->bss_size) > n) ? (h->image_size + h->bss_size)
                                              : n));
    g->mem = pmem_alloc(need, 32, VMEM_HEAP_HIGH, "sgx program");
    if ((!g->mem))
        g->mem = pmem_alloc(need, 32, VMEM_PLANE, "sgx program");
    if ((!g->mem))
        return "not enough memory for the program";
    g->mem_bytes = need;
    g->base = g->mem; // sgcore の pmem はキャッシュ窓または SRAM
    return NULL;
}

static const char *fixup_image(sgx_prog_t *g, const sgx_header_t *h0) {
    const sgx_header_t h = (*h0);
    const uint32_t delta = ((uint32_t)(uintptr_t)g->base - h.link_base);
    const uint32_t *rel =
        (const uint32_t *)(const void *)(g->mem + h.image_size);
    for (uint32_t i = 0; (i < h.reloc_count); (i++)) {
        const uint32_t off = rel[i];
        if ((((off > h.image_size) || ((h.image_size - off) < 4u)) ||
             (off & 3u)))
            return "bad relocation";
        uint32_t *w = (uint32_t *)(void *)(g->mem + off);
        *w += delta;
    }
    memset((g->mem + h.image_size), 0, (g->mem_bytes - h.image_size));
    __dsb();
    __isb();
    g->flags = h.flags;
    g->stack = ((h.stack_size ? h.stack_size : (16u * 1024u)));
    g->abi_major = h.abi_major;
    g->abi_minor = h.abi_minor;
    return NULL;
}

static const char *load_image(sgx_prog_t *g, const uint8_t *img, uint32_t n) {
    sgx_header_t h;
    if ((n < sizeof h))
        return "not an SGX program";
    memcpy((&h), img, sizeof h);
    const char *e = check_header((&h), n);
    if ((!e))
        e = place_image(g, (&h), n);
    if (e)
        return e;
    memcpy(g->mem, img, n);
    return fixup_image(g, (&h));
}

static const char *load_image_file(sgx_prog_t *g, const char *abs) {
    rbfs_ra_t *ra = pmem_alloc(sizeof *ra, 8, VMEM_HEAP_HIGH, "sgx load");
    if ((!ra))
        return "not enough memory";
    memset(ra, 0, sizeof *ra);
    const char *e = NULL;
    sgx_header_t h;
    if (rbfs_ra_open(abs, ra))
        e = "could not open the file";
    else if ((ra->size < sizeof h))
        e = "not an SGX program";
    else if (rbfs_ra_read(ra, 0, (uint8_t *)(&h), sizeof h))
        e = "could not read the file";
    if ((!e))
        e = check_header((&h), ra->size);
    if ((!e))
        e = place_image(g, (&h), ra->size);
    if (((!e) && rbfs_ra_read(ra, 0, g->mem, ra->size)))
        e = "could not read the file";
    if (ra->open)
        rbfs_ra_close(ra);
    (void)pmem_free(ra);
    return ((e ? e : fixup_image(g, (&h))));
}

// ---- タスク実行・後片づけ ----
static void task_entry(void *arg) {
    struct sgx_task *t = arg;
    const int why = sgx_setjmp(t->jb);
    if ((!why)) {
        if (t->is_main) {
            sgx_entry_t entry = t->prog->builtin;
            if ((!entry)) {
                const sgx_header_t *h =
                    (const sgx_header_t *)(const void *)t->prog->base;
                entry = (sgx_entry_t)(uintptr_t)h->entry;
            }
            t->prog->code = entry((&sgx_api_tbl), t->prog->argc, t->prog->argv);
        } else {
            t->fn(t->arg);
        }
    }
    // 持ったままのミューテックスを手放す
    for (unsigned n = 0; (mb_self()->owned && (n < 64u)); (n++)) {
        mb_mutex_t *m = mb_self()->owned;
        m->count = 1;
        (void)mb_mutex_unlock(m);
    }
    t->done = true;
    if (t->is_main) {
        if (tp_valid) {
            tp_valid = false;
            rbterm_write("\x1b[0m\x1b[0 e\x1b[100;100 B\r\n", 21u);
        }
        t->prog->stop_req = true;
        t->prog->done = true;
    }
}

static struct sgx_task *task_new(sgx_prog_t *g, void (*fn)(void *), void *arg,
                                 uint32_t stack, unsigned prio, bool sram,
                                 const char *name, bool is_main) {
    if ((stack > SGX_STACK_MAX))
        return NULL;
    if ((stack < 2048u))
        stack = 2048u;
    slock();
    struct sgx_task *t = NULL;
    for (unsigned i = 0; (i < SGX_MAX_TASKS); (i++))
        if ((!tasks[i].used)) {
            t = (&tasks[i]);
            memset(t, 0, sizeof *t);
            t->used = true;
            break;
        }
    sunlock();
    if ((!t))
        return NULL;
    uint8_t *st = NULL;
    bool in_sram = false;
    if (sram) {
        st = vmem_alloc(stack, 8, VMEM_PLANE, "sgx stack");
        if (st)
            in_sram = true;
    }
    if ((!st))
        st = pmem_alloc(stack, 8, VMEM_HEAP_HIGH, "sgx stack");
    if ((!st)) {
        slock();
        t->used = false;
        sunlock();
        return NULL;
    }
    t->is_main = is_main;
    t->prog = g;
    t->stack_mem = st;
    t->stack_sram = in_sram;
    t->fn = fn;
    t->arg = arg;
    unsigned p = (20u + (2u * prio));
    if ((p > 30u))
        p = 30u;
    if ((mb_task_create((&t->tcb), (name ? name : "sgx"), task_entry, t, st,
                        stack, p) != MB_OK)) {
        if (in_sram)
            (void)vmem_free(st);
        else
            (void)pmem_free(st);
        slock();
        t->used = false;
        sunlock();
        return NULL;
    }
    return t;
}

static void reap_tasks(void) {
    slock();
    for (unsigned i = 0; (i < SGX_MAX_TASKS); (i++)) {
        struct sgx_task *t = (&tasks[i]);
        if (((!t->used) || (t->tcb.state != MB_T_DEAD)))
            continue;
        if (t->stack_mem) {
            if (t->stack_sram)
                (void)vmem_free(t->stack_mem);
            else
                (void)pmem_free(t->stack_mem);
            t->stack_mem = NULL;
        }
        // 子タスクは親が task_join するかプログラムが終わるまでスロットを保持する（SMP 再利用競合の防止）
        if ((t->is_main || t->joined || (!t->prog) || (!t->prog->used) ||
             t->prog->done))
            t->used = false;
    }
    sunlock();
}

static void prog_cleanup(sgx_prog_t *g) {
    g->stop_req = true;
    userio_pio2_release(g->id);
    userio_mculink_release(g->id);
    // 子タスクが終わるのを少し待ち、残っていれば強制停止
    for (unsigned w = 0; (w < 200u); (w++)) {
        bool any = false;
        for (unsigned i = 0; (i < SGX_MAX_TASKS); (i++))
            if (((tasks[i].used && (tasks[i].prog == g)) &&
                 (tasks[i].tcb.state != MB_T_DEAD)))
                any = true;
        if ((!any))
            break;
        (void)mb_sleep_us(5000);
    }
    for (unsigned i = 0; (i < SGX_MAX_TASKS); (i++))
        if (((tasks[i].used && (tasks[i].prog == g)) &&
             (tasks[i].tcb.state != MB_T_DEAD)))
            (void)mb_kill((&tasks[i].tcb), MB_SIGKILL);
    for (unsigned w = 0; (w < 40u); (w++)) {
        bool any = false;
        for (unsigned i = 0; (i < SGX_MAX_TASKS); (i++))
            if (((tasks[i].used && (tasks[i].prog == g)) &&
                 (tasks[i].tcb.state != MB_T_DEAD)))
                any = true;
        if ((!any))
            break;
        (void)mb_sleep_us(5000);
    }
    reap_tasks();
    ipc_close_owner(g);
    for (unsigned i = 0; (i < SGX_MAX_FILES); (i++)) {
        if (g->files[i]) {
            rbfs_ra_close(g->files[i]);
            (void)pmem_free(g->files[i]);
            g->files[i] = NULL;
        }
    }
    for (unsigned i = 0; (i < SGX_MAX_ALLOCS); (i++)) {
        if (g->allocs[i].p) {
            if (g->allocs[i].sram)
                (void)vmem_free(g->allocs[i].p);
            else
                (void)pmem_free(g->allocs[i].p);
            g->allocs[i].p = NULL;
        }
    }
    if (g->argv) {
        (void)pmem_free(g->argv);
        g->argv = NULL;
    }
    if (g->argv_buf) {
        (void)pmem_free(g->argv_buf);
        g->argv_buf = NULL;
    }
    if (g->mem) {
        (void)pmem_free(g->mem);
        g->mem = NULL;
    }
}

static sgx_prog_t *prog_new(const char *path, const char *dir, int argc,
                            const char *const *argv) {
    reap_tasks();
    slock();
    sgx_prog_t *g = NULL;
    for (unsigned i = 0; (i < SGX_MAX_PROGS); (i++))
        if ((!progs[i].used)) {
            g = (&progs[i]);
            memset(g, 0, sizeof *g);
            g->used = true;
            g->id = (int)i;
            break;
        }
    sunlock();
    if ((!g))
        return NULL;
    snprintf(g->path, sizeof g->path, "%s", (path ? path : ""));
    snprintf(g->dir, sizeof g->dir, "%s", (dir ? dir : "S:/"));
    const unsigned n = ((argc > 0) ? (unsigned)argc : 0u);
    size_t tot = 0;
    for (unsigned i = 0; (i < n); (i++))
        tot += (strlen((argv[i] ? argv[i] : "")) + 1u);
    g->argv = pmem_alloc(((size_t)(n + 2u) * sizeof(char *)), 8,
                         VMEM_HEAP_HIGH, "sgx argv");
    g->argv_buf = pmem_alloc((tot ? tot : 1u), 4, VMEM_HEAP_HIGH,
                             "sgx argv buf");
    if (((!g->argv) || (!g->argv_buf))) {
        prog_cleanup(g);
        slock();
        g->used = false;
        sunlock();
        return NULL;
    }
    char *p = g->argv_buf;
    g->argv[0] = g->path;
    for (unsigned i = 0; (i < n); (i++)) {
        const char *s = (argv[i] ? argv[i] : "");
        const size_t l = (strlen(s) + 1u);
        memcpy(p, s, l);
        g->argv[(i + 1u)] = p;
        p += l;
    }
    g->argv[(n + 1u)] = NULL;
    g->argc = (int)(n + 1u);
    return g;
}

// ---- シェルからの起動・管理口 ----
int sgx_spawn_builtin(int (*entry)(const void *api, int argc, char **argv),
                      const char *title, uint32_t stack, uint32_t flags,
                      const char *path, const char *dir, int argc,
                      const char *const *argv, const rbterm_sink_t *sink) {
    sgx_prog_t *g = prog_new(path, dir, argc, argv);
    if ((!g))
        return -SGX_ENOMEM;
    if (sink) {
        g->sink = (*sink);
        g->has_sink = true;
    }
    if (((!psram_bytes) && (stack > (32u * 1024u))))
        stack = (32u * 1024u);
    g->builtin = (sgx_entry_t)entry;
    g->stack = stack;
    g->flags = flags;
    if ((!task_new(g, NULL, NULL, stack, 1, ((flags & SGX_F_SRAM_STACK) != 0),
                   (title ? title : "sgx"), true))) {
        prog_cleanup(g);
        slock();
        g->used = false;
        sunlock();
        return -SGX_ENOMEM;
    }
    return g->id;
}

int sgx_spawn_image(const uint8_t *img, uint32_t n, const char *title,
                    const char *dir, int argc, const char *const *argv,
                    const rbterm_sink_t *sink) {
    if (((!img) || (!n)))
        return -SGX_ENODEV;
    sgx_prog_t *g = prog_new(title, dir, argc, argv);
    if ((!g))
        return -SGX_ENOMEM;
    if (sink) {
        g->sink = (*sink);
        g->has_sink = true;
    }
    const char *why = load_image(g, img, n);
    if (why) {
        printf("[sgx] spawn %s: %s\n", (title ? title : "?"), why);
        prog_cleanup(g);
        slock();
        g->used = false;
        sunlock();
        return -SGX_EINVAL;
    }
    if ((!task_new(g, NULL, NULL, g->stack, 1,
                   ((g->flags & SGX_F_SRAM_STACK) != 0),
                   (title ? title : "sgx"), true))) {
        prog_cleanup(g);
        slock();
        g->used = false;
        sunlock();
        return -SGX_ENOMEM;
    }
    return g->id;
}

int sgx_spawn_program(const char *path, const char *dir, int argc,
                      const char *const *argv, const rbterm_sink_t *sink) {
    char abs[260];
    if ((!path_abs(path, abs, sizeof abs)))
        return -SGX_EINVAL;
    rbfs_st_t st;
    const rbfs_err_t re = rbfs_stat_ex(abs, (&st));
    if (re)
        return (-(int)re);
    if (st.is_dir)
        return -SGX_EISDIR;
    sgx_prog_t *g = prog_new(abs, dir, argc, argv);
    if ((!g))
        return -SGX_ENOMEM;
    if (sink) {
        g->sink = (*sink);
        g->has_sink = true;
    }
    const char *why = load_image_file(g, abs);
    if (why) {
        printf("[sgx] spawn %s: %s\n", abs, why);
        prog_cleanup(g);
        slock();
        g->used = false;
        sunlock();
        if (strstr(why, "memory"))
            return -SGX_ENOMEM;
        if ((strstr(why, "open") || strstr(why, "read")))
            return -SGX_EIO;
        if ((strstr(why, "ABI") || strstr(why, "not an SGX")))
            return -SGX_ENOTSUP;
        return -SGX_EINVAL;
    }
    if ((!task_new(g, NULL, NULL, g->stack, 1,
                   ((g->flags & SGX_F_SRAM_STACK) != 0), rb_path_base(abs),
                   true))) {
        prog_cleanup(g);
        slock();
        g->used = false;
        sunlock();
        return -SGX_ENOMEM;
    }
    printf("[sgx] spawned %s as program %d (%u B at %p)\n", abs, g->id,
           (unsigned)g->mem_bytes, (void *)g->base);
    return g->id;
}

bool sgx_prog_alive(int id) {
    if (((id < 0) || (id >= (int)SGX_MAX_PROGS)))
        return false;
    reap_tasks();
    return ((progs[id].used && (!progs[id].done)));
}
int sgx_prog_code(int id) {
    if (((id < 0) || (id >= (int)SGX_MAX_PROGS)))
        return 1;
    return progs[id].code;
}
void sgx_prog_stop(int id) {
    if (((id < 0) || (id >= (int)SGX_MAX_PROGS)))
        return;
    progs[id].stop_req = true;
    if (progs[id].suspended)
        (void)sgx_prog_resume(id);
}
void sgx_prog_force_stop(int id) {
    if (((id < 0) || (id >= (int)SGX_MAX_PROGS)))
        return;
    sgx_prog_t *g = (&progs[id]);
    g->stop_req = true;
    g->suspended = false;
    for (unsigned i = 0; (i < SGX_MAX_TASKS); (i++))
        if (((tasks[i].used && (tasks[i].prog == g)) &&
             (tasks[i].tcb.state != MB_T_DEAD)))
            (void)mb_kill((&tasks[i].tcb), MB_SIGKILL);
    g->done = true;
}
bool sgx_prog_suspend(int id) {
    if (((id < 0) || (id >= (int)SGX_MAX_PROGS)))
        return false;
    sgx_prog_t *g = (&progs[id]);
    if (((!g->used) || g->done))
        return false;
    bool any = false;
    for (unsigned i = 0; (i < SGX_MAX_TASKS); (i++))
        if (((tasks[i].used && (tasks[i].prog == g)) &&
             (tasks[i].tcb.state != MB_T_DEAD))) {
            (void)mb_kill((&tasks[i].tcb), MB_SIGSTOP);
            any = true;
        }
    if (any)
        g->suspended = true;
    return any;
}
bool sgx_prog_resume(int id) {
    if (((id < 0) || (id >= (int)SGX_MAX_PROGS)))
        return false;
    sgx_prog_t *g = (&progs[id]);
    if (((!g->used) || g->done))
        return false;
    bool any = false;
    for (unsigned i = 0; (i < SGX_MAX_TASKS); (i++))
        if (((tasks[i].used && (tasks[i].prog == g)) &&
             (tasks[i].tcb.state != MB_T_DEAD))) {
            (void)mb_kill((&tasks[i].tcb), MB_SIGCONT);
            any = true;
        }
    g->suspended = false;
    return any;
}
bool sgx_prog_suspended(int id) {
    if (((id < 0) || (id >= (int)SGX_MAX_PROGS)))
        return false;
    return ((progs[id].used && progs[id].suspended));
}
void sgx_prog_release(int id) {
    if (((id < 0) || (id >= (int)SGX_MAX_PROGS)))
        return;
    sgx_prog_t *g = (&progs[id]);
    if ((!g->used))
        return;
    prog_cleanup(g);
    slock();
    g->used = false;
    sunlock();
}

// ---- SGX API 実装 ----
static void a_exit(int code) {
    struct sgx_task *t = cur_task();
    if (t) {
        if (t->is_main)
            t->prog->code = code;
        sgx_longjmp(t->jb, 2);
    }
    for (;;)
        (void)mb_sleep_us(1000000);
}
static bool a_stop_requested(void) {
    sgx_prog_t *g = cur_prog();
    return ((g ? g->stop_req : false));
}
static void a_sleep_us(uint32_t us) {
    (void)mb_sleep_us(us);
}
static void a_yield(void) {
    (void)mb_sleep_us(1000);
}
static uint64_t a_us(void) {
    return mb_now_us();
}
static uint32_t a_random_seed(void) {
    return ((uint32_t)mb_now_us() ^ 0x5A3C96A5u);
}
static void a_log(const char *s, unsigned n) {
    if ((s && n))
        printf("%.*s", (int)n, s);
}
static int a_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap) {
    return sgx_fmt_vsnprintf(buf, n, fmt, ap);
}

static void a_term_write_ex(const char *s, unsigned n, bool is_err) {
    if (((!s) || (!n)))
        return;
    sgx_prog_t *g = cur_prog();
    if ((g && g->has_sink && g->sink.out)) {
        g->sink.out(s, n, is_err, g->sink.user);
        return;
    }
    if (is_err)
        rbterm_write_err(s, n);
    else
        rbterm_write(s, n);
}
static void a_term_write(const char *s, unsigned n) {
    a_term_write_ex(s, n, false);
}
static void a_term_write_err(const char *s, unsigned n) {
    a_term_write_ex(s, n, true);
}
static int a_stdin_read(void *buf, uint32_t max) {
    sgx_prog_t *g = cur_prog();
    if ((g && g->has_sink && g->sink.in)) {
        if (((!buf) || (!max)))
            return 0;
        return g->sink.in((unsigned char *)buf, (unsigned)max, g->sink.user);
    }
    return rbterm_sink_read((unsigned char *)buf, (unsigned)max);
}
static bool a_stdout_is_tty(void) {
    sgx_prog_t *g = cur_prog();
    if ((g && g->has_sink && g->sink.out))
        return false;
    return (!rbterm_sink_active());
}
static unsigned a_term_getline(char *buf, unsigned max) {
    if (((!buf) || (max < 2u)))
        return 0;
    unsigned n = 0;
    while ((n < (max - 1u))) {
        unsigned char ch = 0;
        const int r = a_stdin_read((&ch), 1u);
        if ((r == 0))
            break;
        if ((r < 0)) {
            // 端末から直に 1 行読む
            const int k = rbm_key(true);
            if (((k < 0) || (a_stop_requested())))
                break;
            const int c = (k & 0xFF);
            if ((c == 4)) // Ctrl-D
                break;
            if (((c == '\r') || (c == '\n'))) {
                con_shell_write("\r\n", 2);
                buf[(n++)] = '\n';
                break;
            }
            if (((c == 8) || (c == 127))) {
                if (n) {
                    n--;
                    con_shell_write("\b \b", 3);
                }
                continue;
            }
            if ((c >= 0x20)) {
                buf[(n++)] = (char)c;
                con_shell_write((&buf[n - 1u]), 1);
            }
            continue;
        }
        buf[(n++)] = (char)ch;
        if ((ch == '\n'))
            break;
    }
    buf[n] = 0;
    return n;
}
static const char *a_program_dir(void) {
    sgx_prog_t *g = cur_prog();
    return ((g && g->dir[0]) ? g->dir : "S:/");
}
static const char *a_program_path(void) {
    sgx_prog_t *g = cur_prog();
    return ((g && g->path[0]) ? g->path : "");
}
static unsigned a_run_context(void) {
    sgx_prog_t *g = cur_prog();
    if ((g && g->has_sink))
        return SGX_RUN_PIPE;
    return SGX_RUN_SHELL;
}

// ---- メモリ ----
static void *prog_alloc(uint32_t bytes, uint32_t align, bool sram) {
    sgx_prog_t *g = cur_prog();
    if ((!g))
        return (sram ? vmem_alloc(bytes, align, VMEM_PLANE, "sgx")
                     : pmem_alloc(bytes, align, VMEM_PLANE, "sgx"));
    slock();
    int slot = -1;
    for (unsigned i = 0; (i < SGX_MAX_ALLOCS); (i++))
        if ((!g->allocs[i].p)) {
            slot = (int)i;
            break;
        }
    sunlock();
    if ((slot < 0))
        return NULL;
    void *p = (sram ? vmem_alloc(bytes, align, VMEM_PLANE, "sgx sram")
                    : pmem_alloc(bytes, align, VMEM_PLANE, "sgx psram"));
    if (p) {
        slock();
        g->allocs[slot].p = p;
        g->allocs[slot].sram = sram;
        sunlock();
    }
    return p;
}
static void prog_free(void *p, bool sram) {
    if ((!p))
        return;
    sgx_prog_t *g = cur_prog();
    if (g) {
        slock();
        for (unsigned i = 0; (i < SGX_MAX_ALLOCS); (i++))
            if ((g->allocs[i].p == p)) {
                sram = g->allocs[i].sram;
                g->allocs[i].p = NULL;
                break;
            }
        sunlock();
    }
    if (sram)
        (void)vmem_free(p);
    else
        (void)pmem_free(p);
}
static void *a_psram_alloc(uint32_t b, uint32_t al) {
    return prog_alloc(b, al, false);
}
static void a_psram_free(void *p) {
    prog_free(p, false);
}
static uint32_t a_psram_largest(void) {
    return (uint32_t)pmem_free_largest();
}
static void *a_sram_alloc(uint32_t b, uint32_t al) {
    return prog_alloc(b, al, true);
}
static void a_sram_free(void *p) {
    prog_free(p, true);
}
static uint32_t a_sram_largest(void) {
    return (uint32_t)vmem_free_largest();
}

static void a_mem_info(sgx_mem_info_t *o) {
    if ((!o))
        return;
    memset(o, 0, sizeof *o);
    mem_stat_t s, p;
    mem_stat(false, (&s));
    mem_stat(true, (&p));
    o->sram_total = s.total;
    o->sram_free = s.free;
    o->sram_largest = s.largest;
    o->psram_total = p.total;
    o->psram_free = p.free;
    o->psram_largest = p.largest;
}

typedef struct {
    sgx_mem_block_t *out;
    uint32_t max, count;
} mw_ctx_t;
static void mw_cb(void *user, uintptr_t addr, uint32_t bytes,
                  const char *name) {
    mw_ctx_t *c = user;
    if ((c->out && (c->count < c->max))) {
        sgx_mem_block_t *b = (&c->out[c->count]);
        memset(b, 0, sizeof *b);
        b->addr = (uint32_t)addr;
        b->size = bytes;
        b->kind = (name ? SGX_MEM_BLK_USED : SGX_MEM_BLK_FREE);
        if (name)
            snprintf(b->name, sizeof b->name, "%s", name);
    }
    c->count++;
}
static uint32_t a_mem_walk(uint32_t arena, sgx_mem_block_t *out, uint32_t max,
                           uint32_t *base_out, uint32_t *limit_out) {
    if (base_out)
        *base_out = 0;
    if (limit_out)
        *limit_out = 0;
    mw_ctx_t ctx = {out, max, 0};
    if ((arena == SGX_MEM_ARENA_SRAM)) {
        mem_walk(false, mw_cb, (&ctx));
        return ctx.count;
    }
    if ((arena == SGX_MEM_ARENA_PSRAM)) {
        mem_walk(true, mw_cb, (&ctx));
        return ctx.count;
    }
    return 0;
}

// ---- 画面・端末（ヘッドレス） ----
static int a_mode(void) {
    return SGX_MODE_TEXT;
}
static const char *a_set_mode(int m) {
    return (((m & 0xFF) == SGX_MODE_TEXT) ? NULL : "headless (no display)");
}
static bool a_fb_visible(void) {
    return false;
}
static void a_set_fb_visible(bool on) {
    (void)on;
}
static bool a_text_visible(void) {
    return true;
}
static void a_set_text_visible(bool on) {
    (void)on;
}
static void a_wait_frames(unsigned n) {
    (void)mb_sleep_us((uint32_t)n * 16667u);
}
static uint32_t a_frame_count(void) {
    return (uint32_t)(mb_now_us() / 16667u);
}
static void a_video_info(sgx_video_info_t *o) {
    if (o)
        memset(o, 0, sizeof *o);
}
static unsigned a_fb_borrow(void **pages, unsigned max, uint32_t *pb) {
    (void)pages, (void)max;
    if (pb)
        *pb = 0;
    return 0;
}
static void a_fb_return(void) {
}
static unsigned a_fb_lend_spare(int keep, void **pages, unsigned max,
                                uint32_t *pb) {
    (void)keep, (void)pages, (void)max;
    if (pb)
        *pb = 0;
    return 0;
}
static int a_fb_pages(void) {
    return 0;
}
static unsigned a_snd_ports(void) {
    return 0;
}
static unsigned a_midi_available(void) {
    return 0;
}
static unsigned a_adc_pins(uint8_t *out, unsigned max) {
    (void)out, (void)max;
    return 0;
}
static uint64_t term_size_asked_us;
static void refresh_term_size(void) {
    if (!a_stdout_is_tty())
        return;
    const uint64_t now = mb_now_us();
    if (term_size_asked_us != 0u && (now - term_size_asked_us) < 500000u)
        return;
    term_size_asked_us = now;
    (void)term_ask_size();
}
static unsigned a_text_cols(void) {
    refresh_term_size();
    return term_cols();
}
static unsigned a_text_rows(void) {
    refresh_term_size();
    return term_rows();
}
static uint32_t cur_attr = SGX_T_FG(7);
static uint32_t a_term_attr(void) {
    return cur_attr;
}
static void a_term_set_attr(uint32_t a) {
    cur_attr = a;
}
static void a_term_locate(unsigned x, unsigned y) {
    char b[24];
    const int n = snprintf(b, sizeof b, "\x1b[%u;%uH", (y + 1u), (x + 1u));
    if ((n > 0))
        a_term_write(b, (unsigned)n);
}
static void a_term_cursor(unsigned *x, unsigned *y) {
    if (x)
        *x = 0;
    if (y)
        *y = 0;
}
static void a_term_clear(uint32_t attr) {
    (void)attr;
    a_term_write("\x1b[2J\x1b[H", 7);
}
static bool a_keyboard(void) {
    return false;
}

// ---- ファイル ----
static int a_stat(const char *path, sgx_stat_t *st) {
    char abs[260];
    if ((!path_abs(path, abs, sizeof abs)))
        return SGX_EINVAL;
    rbfs_st_t r;
    const rbfs_err_t e = rbfs_stat_ex(abs, (&r));
    if (e)
        return (int)e;
    *st = (sgx_stat_t){.is_dir = r.is_dir,
                       .attr = r.attr,
                       .size = r.size,
                       .mtime = r.mtime,
                       .ctime = r.ctime,
                       .atime = r.atime};
    return 0;
}
typedef struct {
    sgx_dirent_fn fn;
    void *user;
} slist_t;
static void slist_cb(const rbfs_entry_t *e, void *user) {
    const slist_t *l = user;
    const sgx_dirent_t d = {.name = e->name,
                            .name_len = e->name_len,
                            .is_dir = e->is_dir,
                            .attr = e->attr,
                            .size = e->size,
                            .mtime = e->mtime};
    l->fn((&d), l->user);
}
static int a_list(const char *dir, sgx_dirent_fn fn, void *user) {
    char abs[260];
    if ((!path_abs(dir, abs, sizeof abs)))
        return SGX_EINVAL;
    slist_t l = {fn, user};
    return (int)rbfs_list_ex(abs, slist_cb, (&l), NULL);
}
static int a_read_file(const char *path, void *dst, uint32_t max,
                       uint32_t *got) {
    char abs[260];
    if ((!path_abs(path, abs, sizeof abs)))
        return SGX_EINVAL;
    rbfs_st_t st;
    uint32_t g = 0;
    rbfs_err_t e = rbfs_stat_ex(abs, (&st));
    if ((e == RBFS_OK))
        e = ((st.is_dir ? RBFS_EISDIR
                       : rbfs_read(abs, dst, ((st.size < max) ? st.size : max),
                                   (&g))));
    if (got)
        *got = g;
    return (int)e;
}
static int a_write_file(const char *path, const void *src, uint32_t n) {
    char abs[260];
    if ((!path_abs(path, abs, sizeof abs)))
        return SGX_EINVAL;
    return (int)rbfs_write(abs, src, n);
}
static int a_remove(const char *p) {
    char abs[260];
    if ((!path_abs(p, abs, sizeof abs)))
        return SGX_EINVAL;
    return (int)rbfs_delete(abs);
}
static int a_mkdir(const char *p) {
    char abs[260];
    if ((!path_abs(p, abs, sizeof abs)))
        return SGX_EINVAL;
    return (int)rbfs_mkdir(abs);
}
static int a_rename(const char *a, const char *b) {
    char aa[260], bb[260];
    if (((!path_abs(a, aa, sizeof aa)) || (!path_abs(b, bb, sizeof bb))))
        return SGX_EINVAL;
    return (int)rbfs_rename(aa, bb);
}
static int a_set_attr(const char *p, uint8_t attr) {
    char abs[260];
    if ((!path_abs(p, abs, sizeof abs)))
        return SGX_EINVAL;
    return (int)rbfs_set_attr(abs, attr);
}
static bool a_writable(const char *p) {
    char abs[260];
    if ((!path_abs(p, abs, sizeof abs)))
        return false;
    return rbfs_writable(abs);
}
static int a_create_file(const char *path, uint32_t size) {
    (void)path, (void)size;
    return SGX_EROFS;
}
static sgx_file_t *a_ra_open(const char *path, int *err) {
    char abs[260];
    if ((!path_abs(path, abs, sizeof abs))) {
        if (err)
            *err = SGX_EINVAL;
        return NULL;
    }
    rbfs_ra_t *h = pmem_alloc(sizeof *h, 8, VMEM_PLANE, "sgx file");
    if ((!h)) {
        if (err)
            *err = SGX_ENOMEM;
        return NULL;
    }
    memset(h, 0, sizeof *h);
    const int e = (int)rbfs_ra_open(abs, h);
    if (err)
        *err = e;
    if (e) {
        (void)pmem_free(h);
        return NULL;
    }
    sgx_prog_t *g = cur_prog();
    if (g) {
        slock();
        for (unsigned i = 0; (i < SGX_MAX_FILES); (i++))
            if ((!g->files[i])) {
                g->files[i] = h;
                break;
            }
        sunlock();
    }
    return (sgx_file_t *)h;
}
static int a_ra_read(sgx_file_t *f, uint32_t off, void *d, uint32_t n) {
    return (int)rbfs_ra_read((rbfs_ra_t *)f, off, d, n);
}
static int a_ra_write(sgx_file_t *f, uint32_t off, const void *s, uint32_t n) {
    return (int)rbfs_ra_write((rbfs_ra_t *)f, off, s, n);
}
static uint32_t a_ra_size(sgx_file_t *f) {
    return (f ? ((rbfs_ra_t *)f)->size : 0u);
}
static void a_ra_close(sgx_file_t *f) {
    if ((!f))
        return;
    rbfs_ra_t *h = (rbfs_ra_t *)f;
    sgx_prog_t *g = cur_prog();
    if (g) {
        slock();
        for (unsigned i = 0; (i < SGX_MAX_FILES); (i++))
            if ((g->files[i] == h)) {
                g->files[i] = NULL;
                break;
            }
        sunlock();
    }
    rbfs_ra_close(h);
    (void)pmem_free(h);
}
static const char *a_strerror(int e) {
    return rbfs_strerror((rbfs_err_t)e);
}
static unsigned a_drives(sgx_drive_t *out, unsigned max) {
    if ((!max))
        return 0;
    unsigned n = 0;
    for (char c = 'A'; (c <= 'Z') && (n < max); c++) {
        filer_drive_t d;
        if (!filer_drive_lookup(c, &d))
            continue;
        out[n++] = (sgx_drive_t){c, (uint8_t)d.type, d.ready};
    }
    return n;
}
static int a_drive_stat(char letter, sgx_drive_stat_t *out) {
    if (!out)
        return -SGX_EINVAL;
    if (letter >= 'a' && letter <= 'z')
        letter = (char)(letter - ('a' - 'A'));
    filer_drive_t d;
    if (!filer_drive_lookup(letter, &d))
        return -SGX_ENOENT;
    memset(out, 0, sizeof *out);
    out->letter = letter;
    out->type = (uint8_t)d.type;
    out->ready = d.ready;
    if (letter == 'S' && sysdisk_ready()) {
        out->total_bytes = ((uint64_t)sysdisk_clusters() * SYSDISK_BLOCK);
        out->free_bytes = sysdisk_free_bytes();
        out->writable = true;
        snprintf(out->fs_name, sizeof out->fs_name, "FAT12");
        snprintf(out->label, sizeof out->label, "SYSTEM");
        return 0;
    }
    rbfs_drive_stat_t st;
    const rbfs_err_t e = rbfs_drive_stat(letter, &st);
    if (e)
        return -(int)e;
    out->total_bytes = st.total_bytes;
    out->free_bytes = st.free_bytes;
    out->writable = st.writable;
    snprintf(out->fs_name, sizeof out->fs_name, "%s", st.fs_name);
    snprintf(out->label, sizeof out->label, "%s", st.label);
    return 0;
}

// ---- 機械・タスク・同期（SMP） ----
static void a_sys_info(sgx_sys_info_t *o) {
    if ((!o))
        return;
    memset(o, 0, sizeof *o);
    o->uptime_s = (uint32_t)(mb_now_us() / 1000000u);
    o->mem_free = (uint32_t)vmem_free_total();
    o->mem_largest = (uint32_t)vmem_free_largest();
}
static unsigned a_task_info(sgx_task_info_t *out, unsigned max) {
    unsigned n = 0;
    for (mb_task_t *t = mb_task_first(); t; (t = t->all_next)) {
        if ((out && (n < max))) {
            sgx_task_info_t *d = (&out[n]);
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
static unsigned a_core_id(void) {
    return (unsigned)mb_core_id();
}
static void a_core_stat(sgx_core_stat_t *o) {
    if (o)
        memset(o, 0, sizeof *o);
}
static void a_core_stat_sub(uint32_t *busy_pct_x10, uint32_t *busy_us) {
    if (busy_pct_x10)
        *busy_pct_x10 = 0;
    if (busy_us)
        *busy_us = 0;
}
static void a_core_stat_wait(uint32_t *wait_pct_x10, uint32_t *wait_us) {
    if (wait_pct_x10)
        *wait_pct_x10 = 0;
    if (wait_us)
        *wait_us = 0;
}
static sgx_task_t *a_task_create(void (*fn)(void *), void *arg,
                                 uint32_t stack_bytes, unsigned prio,
                                 bool sram_stack, const char *name) {
    sgx_prog_t *g = cur_prog();
    if (((!g) || (!fn)))
        return NULL;
    return task_new(g, fn, arg, stack_bytes, prio, sram_stack, name, false);
}
static sgx_task_t *a_task_create_core0(void (*fn)(void *), void *arg,
                                       uint32_t stack_bytes, bool sram_stack,
                                       const char *name) {
    return a_task_create(fn, arg, stack_bytes, 0, sram_stack, name);
}
static bool a_task_alive(sgx_task_t *t) {
    return ((t && t->used) && (!t->done));
}
static int a_task_join(sgx_task_t *t, uint32_t timeout_us) {
    if ((!t))
        return 0;
    const uint64_t t0 = mb_now_us();
    while ((t->used && (!t->done))) {
        if (((timeout_us != SGX_WAIT_FOREVER) &&
             ((mb_now_us() - t0) >= timeout_us)))
            return -1;
        (void)mb_sleep_us(1000);
    }
    t->joined = true;
    reap_tasks();
    return 0;
}
static void a_task_exit(void) {
    struct sgx_task *t = cur_task();
    if (t)
        sgx_longjmp(t->jb, 2);
}
static sgx_task_t *a_task_self(void) {
    return cur_task();
}

static sgx_mutex_t *a_mutex_new(void) {
    mb_mutex_t *m = vmem_alloc(sizeof *m, 8, VMEM_HEAP_HIGH, "sgx mutex");
    if (m)
        mb_mutex_init(m, "sgx");
    return (sgx_mutex_t *)m;
}
static int a_mutex_lock(sgx_mutex_t *m, uint32_t timeout_us) {
    if ((!m))
        return -1;
    const int64_t to =
        ((timeout_us == SGX_WAIT_FOREVER) ? MB_FOREVER : (int64_t)timeout_us);
    return ((mb_mutex_lock((mb_mutex_t *)m, to) == MB_OK) ? 0 : -1);
}
static void a_mutex_unlock(sgx_mutex_t *m) {
    if (m)
        (void)mb_mutex_unlock((mb_mutex_t *)m);
}
static void a_mutex_free(sgx_mutex_t *m) {
    if (m)
        (void)vmem_free(m);
}
static sgx_sem_t *a_sem_new(uint32_t count, uint32_t max) {
    mb_sem_t *s = vmem_alloc(sizeof *s, 8, VMEM_HEAP_HIGH, "sgx sem");
    if (s)
        mb_sem_init(s, count, max);
    return (sgx_sem_t *)s;
}
static int a_sem_take(sgx_sem_t *s, uint32_t timeout_us) {
    if ((!s))
        return -1;
    const int64_t to =
        ((timeout_us == SGX_WAIT_FOREVER) ? MB_FOREVER : (int64_t)timeout_us);
    return ((mb_sem_take((mb_sem_t *)s, to) == MB_OK) ? 0 : -1);
}
static void a_sem_give(sgx_sem_t *s) {
    if (s)
        (void)mb_sem_give((mb_sem_t *)s);
}
static void a_sem_free(sgx_sem_t *s) {
    if (s)
        (void)vmem_free(s);
}
static sgx_queue_t *a_queue_new(uint32_t item_bytes, uint32_t cap) {
    if (((!item_bytes) || (!cap)))
        return NULL;
    sgx_queue_impl_t *q =
        vmem_alloc(sizeof *q, 8, VMEM_HEAP_HIGH, "sgx queue");
    if ((!q))
        return NULL;
    q->buf = pmem_alloc((item_bytes * cap), 8, VMEM_HEAP_HIGH, "sgx qbuf");
    if ((!q->buf)) {
        (void)vmem_free(q);
        return NULL;
    }
    q->item_bytes = item_bytes;
    q->cap = cap;
    q->head = 0;
    q->tail = 0;
    q->count = 0;
    mb_mutex_init((&q->mx), "sgx_q");
    mb_sem_init((&q->items), 0, cap);
    mb_sem_init((&q->spaces), cap, cap);
    return q;
}
static int a_queue_send(sgx_queue_t *q, const void *item, uint32_t timeout_us) {
    if (((!q) || (!item)))
        return -1;
    const int64_t to =
        ((timeout_us == SGX_WAIT_FOREVER) ? MB_FOREVER : (int64_t)timeout_us);
    if ((mb_sem_take((&q->spaces), to) != MB_OK))
        return -1;
    mb_mutex_lock_always((&q->mx));
    memcpy((q->buf + (q->head * q->item_bytes)), item, q->item_bytes);
    q->head = ((q->head + 1u) % q->cap);
    q->count++;
    (void)mb_mutex_unlock((&q->mx));
    (void)mb_sem_give((&q->items));
    return 0;
}
static int a_queue_recv(sgx_queue_t *q, void *item, uint32_t timeout_us) {
    if (((!q) || (!item)))
        return -1;
    const int64_t to =
        ((timeout_us == SGX_WAIT_FOREVER) ? MB_FOREVER : (int64_t)timeout_us);
    if ((mb_sem_take((&q->items), to) != MB_OK))
        return -1;
    mb_mutex_lock_always((&q->mx));
    memcpy(item, (q->buf + (q->tail * q->item_bytes)), q->item_bytes);
    q->tail = ((q->tail + 1u) % q->cap);
    q->count--;
    (void)mb_mutex_unlock((&q->mx));
    (void)mb_sem_give((&q->spaces));
    return 0;
}
static void a_queue_free(sgx_queue_t *q) {
    if ((!q))
        return;
    (void)pmem_free(q->buf);
    (void)vmem_free(q);
}

static int a_spawn(const char *path, int argc, const char *const *argv) {
    sgx_prog_t *g = cur_prog();
    const char *dir = ((g && g->dir[0]) ? g->dir : "S:/");
    const rbterm_sink_t *sk = ((g && g->has_sink) ? (&g->sink) : NULL);
    return sgx_spawn_program(path, dir, argc, argv, sk);
}
static int a_program_wait(int id, uint32_t timeout_us, int *exit_code) {
    const uint64_t t0 = mb_now_us();
    while (sgx_prog_alive(id)) {
        if (((timeout_us != SGX_WAIT_FOREVER) &&
             ((mb_now_us() - t0) >= timeout_us)))
            return -1;
        (void)mb_sleep_us(2000);
    }
    if (exit_code)
        *exit_code = sgx_prog_code(id);
    sgx_prog_release(id);
    return 0;
}
static int a_program_id(void) {
    sgx_prog_t *g = cur_prog();
    return ((g ? g->id : -1));
}
static bool a_share_set(const char *name, void *ptr) {
    if (((!name) || (!name[0])))
        return false;
    slock();
    for (unsigned i = 0; (i < SGX_MAX_SHARES); (i++))
        if ((!strcmp(shares[i].name, name))) {
            if (ptr)
                shares[i].ptr = ptr;
            else
                shares[i].name[0] = 0;
            sunlock();
            return true;
        }
    if ((!ptr)) {
        sunlock();
        return true;
    }
    for (unsigned i = 0; (i < SGX_MAX_SHARES); (i++))
        if ((!shares[i].name[0])) {
            snprintf(shares[i].name, sizeof shares[i].name, "%s", name);
            shares[i].ptr = ptr;
            sunlock();
            return true;
        }
    sunlock();
    return false;
}
static void *a_share_get(const char *name) {
    if (((!name) || (!name[0])))
        return NULL;
    slock();
    void *r = NULL;
    for (unsigned i = 0; (i < SGX_MAX_SHARES); (i++))
        if ((!strcmp(shares[i].name, name))) {
            r = shares[i].ptr;
            break;
        }
    sunlock();
    return r;
}

// ---- 倍精度 DCP + C ランタイム表（ABI 1.1 / 5.49） ----
#define SGX_DF(n) extern const char sgxdf_##n[] __asm__(#n);
#define SGX_DFR(n) extern const char sgxdf_##n[] __asm__("__real_" #n);
#include "sgx_dfuncs.inc"
#include "sgx_cfuncs.inc"
#undef SGX_DFR
#undef SGX_DF

static const void *const dfuncs[] = {
#define SGX_DF(n) (const void *)sgxdf_##n,
#define SGX_DFR(n) SGX_DF(n)
#include "sgx_dfuncs.inc"
#include "sgx_cfuncs.inc"
#undef SGX_DFR
#undef SGX_DF
};

static const void *const *a_double_funcs(unsigned *count) {
    if (count)
        *count = (unsigned)(sizeof dfuncs / sizeof dfuncs[0]);
    return dfuncs;
}
static double a_strtod(const char *s, char **end) {
    return sgx_strtod(s, end);
}
static float a_strtof(const char *s, char **end) {
    return sgx_strtof(s, end);
}

// ---- POSIX IPC（ABI 5.42） ----
static bool a_ipc_stop(void) {
    return a_stop_requested();
}
static int a_ipc_shm_open(const char *name, uint32_t flags, uint32_t size) {
    return ipc_shm_open(cur_prog(), name, flags, size);
}
static int a_ipc_mq_open(const char *name, uint32_t flags, uint32_t maxmsg,
                         uint32_t msgsize) {
    return ipc_mq_open(cur_prog(), name, flags, maxmsg, msgsize);
}
static int a_ipc_mq_send(int h, const void *msg, uint32_t len, unsigned prio,
                         uint32_t timeout_us) {
    return ipc_mq_send(h, msg, len, prio, timeout_us, a_ipc_stop);
}
static int a_ipc_mq_receive(int h, void *buf, uint32_t size, unsigned *prio,
                            uint32_t timeout_us) {
    return ipc_mq_receive(h, buf, size, prio, timeout_us, a_ipc_stop);
}
static int a_ipc_mq_getattr(int h, sgx_mq_attr_t *a) {
    ipc_mq_attr_t t;
    const int r = ipc_mq_getattr(h, (&t));
    if (((r == 0) && a)) {
        a->maxmsg = t.maxmsg;
        a->msgsize = t.msgsize;
        a->curmsgs = t.curmsgs;
    }
    return r;
}
static int a_ipc_sem_open(const char *name, uint32_t flags, uint32_t value) {
    return ipc_sem_open(cur_prog(), name, flags, value);
}
static int a_ipc_sem_wait(int h, uint32_t timeout_us) {
    return ipc_sem_wait(h, timeout_us, a_ipc_stop);
}
static int a_ipc_mutex_open(const char *name, uint32_t flags) {
    return ipc_mutex_open(cur_prog(), name, flags);
}
static int a_ipc_mutex_lock(int h, uint32_t timeout_us) {
    return ipc_mutex_lock(h, timeout_us, a_ipc_stop);
}
static int a_ipc_list(sgx_ipc_info_t *out, unsigned max) {
    ipc_info_t tmp[IPC_NAMES];
    const int n = ipc_list(tmp, IPC_NAMES);
    if (out) {
        const unsigned lim = (((unsigned)n < max) ? (unsigned)n : max);
        for (unsigned i = 0; (i < lim); (i++)) {
            memset((&out[i]), 0, sizeof out[i]);
            out[i].kind = tmp[i].kind;
            out[i].unlinked = tmp[i].unlinked;
            out[i].refs = tmp[i].refs;
            memcpy(out[i].name, tmp[i].name, sizeof out[i].name);
            out[i].size = tmp[i].size;
            out[i].maxmsg = tmp[i].maxmsg;
            out[i].curmsgs = tmp[i].curmsgs;
            out[i].value = tmp[i].value;
        }
    }
    return n;
}
static const char *a_translate(const char *en) {
    return en;
}
static int a_cpu_guess(const void *d, uint32_t n) {
    return cpu_guess_binary(d, n);
}

static int a_fft(float *re, float *im, uint32_t n, bool inverse) {
    if ((((!re) || (!im)) || (!sgx_fft_size_ok(n))))
        return -SGX_EINVAL;
    float *w = fft_work_get(n);
    if ((!w))
        return -SGX_ENOMEM;
    const int r = sgx_fft_core(re, im, n, inverse, w);
    fft_work_put(w, n);
    return ((r ? -SGX_EINVAL : 0));
}
static int a_fft_real(const float *in, float *out, uint32_t n) {
    if ((((!in) || (!out)) || (!sgx_fft_size_ok(n))))
        return -SGX_EINVAL;
    float *w = fft_work_get(n);
    if ((!w))
        return -SGX_ENOMEM;
    const int r = sgx_fft_real_core(in, out, n, w);
    fft_work_put(w, n);
    return ((r ? -SGX_EINVAL : 0));
}

static int arc_err(int r) {
    switch (r) {
    case ARC_OK: return 0;
    case ARC_EINVAL: return -SGX_EINVAL;
    case ARC_ENOMEM: return -SGX_ENOMEM;
    case ARC_EDATA: return -SGX_EDATA;
    case ARC_ECANCEL: return -SGX_ECANCELED;
    case ARC_EUNSUP: return -SGX_ENOTSUP;
    case ARC_ENOENT: return -SGX_ENOENT;
    default: return -SGX_EIO;
    }
}
typedef struct { const sgx_arc_cb_t *cb; } arc_tick_t;
static bool arc_tick_cb(void *u, uint64_t in, uint64_t out, const char *name) {
    const arc_tick_t *t = (const arc_tick_t *)u;
    if (a_stop_requested())
        return false;
    return ((!(t->cb && t->cb->tick)) || t->cb->tick(t->cb->user, in, out, name));
}
static int a_arc_mem(unsigned op, unsigned fmt, int level, const void *src,
                     uint32_t n, void *dst, uint32_t cap, uint32_t *out_n) {
    if ((((fmt >= ARC_FMT_COUNT) || ((!src) && n)) || ((!dst) && cap)))
        return -SGX_EINVAL;
    return arc_err(arcfw_mem((op == SGX_ARC_COMPRESS), (arc_fmt_t)fmt, level,
                             src, n, dst, cap, out_n));
}
static int a_arc_file(unsigned op, unsigned fmt, int level, const char *in,
                      const char *out, const sgx_arc_cb_t *cb) {
    char ai[260], ao[260];
    if (((!path_abs(in, ai, sizeof ai)) || (!path_abs(out, ao, sizeof ao))))
        return -SGX_EINVAL;
    if (((op == SGX_ARC_COMPRESS) && (fmt >= ARC_FMT_COUNT)))
        return -SGX_EINVAL;
    if ((!rbfs_writable(ao)))
        return -SGX_EROFS;
    arc_tick_t t = {cb};
    return arc_err(arcfw_file((op == SGX_ARC_COMPRESS),
                              ((fmt == SGX_ARC_AUTO) ? -1 : (int)fmt), level, ai,
                              ao, arc_tick_cb, (&t)));
}
typedef struct { sgx_arc_entry_t *v; unsigned max, n; } arc_list_t;
static int arc_list_cb(void *u, const arcfw_entry_t *e) {
    arc_list_t *l = (arc_list_t *)u;
    if ((l->n < l->max)) {
        sgx_arc_entry_t *x = (&l->v[l->n]);
        memcpy(x->name, e->name, sizeof x->name);
        x->size = e->size; x->csize = e->csize; x->mtime = e->mtime;
        x->crc = e->crc; x->method = e->method;
        x->attr = (uint8_t)(e->attr | (e->is_dir ? SGX_ATTR_DIR : 0u));
        x->is_dir = e->is_dir; x->truncated = e->truncated;
    }
    l->n++;
    return (a_stop_requested() ? ARC_ECANCEL : 0);
}
static int a_arc_list(const char *archive, sgx_arc_entry_t *ents, unsigned max,
                      unsigned *total) {
    char abs[260];
    if (((!path_abs(archive, abs, sizeof abs)) || ((!ents) && max)))
        return -SGX_EINVAL;
    arc_list_t l = {ents, max, 0};
    const int r = arcfw_list(abs, arc_list_cb, (&l));
    if (total)
        *total = l.n;
    return arc_err(r);
}
static int a_arc_extract(const char *archive, const char *dest,
                         const char *only, unsigned flags,
                         const sgx_arc_cb_t *cb, unsigned *files) {
    char abs[260], ad[260];
    if (((!path_abs(archive, abs, sizeof abs)) ||
         (!path_abs((dest ? dest : "."), ad, sizeof ad))))
        return -SGX_EINVAL;
    if ((!rbfs_writable(ad)))
        return -SGX_EROFS;
    arc_tick_t t = {cb};
    return arc_err(arcfw_extract(abs, ad, ((only && (*only)) ? only : NULL),
                                 ((flags & SGX_ARC_X_FLAT) ? ARCFW_X_FLAT : 0u),
                                 arc_tick_cb, (&t), files));
}
static int a_arc_create(const char *archive, unsigned kind, unsigned method,
                        int level, const char *const *paths, unsigned n,
                        const sgx_arc_cb_t *cb, unsigned *items) {
    char abs[260];
    if (((((!path_abs(archive, abs, sizeof abs)) || (!paths)) || (!n)) ||
         (n > 256u)))
        return -SGX_EINVAL;
    int k = (int)kind;
    arc_fmt_t m = (arc_fmt_t)method;
    if ((kind == SGX_ARC_AUTO)) {
        if ((!arcfw_kind_of(abs, (&k), (&m))))
            return -SGX_EINVAL;
        if (((method != SGX_ARC_AUTO) && (k == ARC_KIND_ZIP)))
            m = (arc_fmt_t)method;
    } else if ((kind == SGX_ARC_ZIP)) {
        k = ARC_KIND_ZIP;
    } else if ((kind == SGX_ARC_7Z)) {
        k = ARC_KIND_7Z;
    } else if ((kind == SGX_ARC_TAR)) {
        k = ARC_KIND_TAR;
    } else {
        return -SGX_EINVAL;
    }
    if ((k == ARC_KIND_7Z))
        m = ARC_LZMA;
    if ((m >= ARC_FMT_COUNT))
        return -SGX_EINVAL;
    if ((((((k == ARC_KIND_ZIP) && (m != ARC_STORE)) && (m != ARC_DEFLATE)) &&
          (m != ARC_BZIP2)) &&
         (m != ARC_LZMA)))
        return -SGX_EINVAL;
    if ((!rbfs_writable(abs)))
        return -SGX_EROFS;
    char (*ap)[260] = (char (*)[260])pmem_alloc((n * 260u), 4, VMEM_PLANE, "sgx arc");
    const char **pp = (const char **)pmem_alloc((n * sizeof(char *)), 4, VMEM_PLANE, "sgx arc");
    if (((!ap) || (!pp))) {
        if (ap) pmem_free(ap);
        if (pp) pmem_free(pp);
        return -SGX_ENOMEM;
    }
    int r = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        if (((!paths[i]) || (!path_abs(paths[i], ap[i], 260u)))) {
            r = -SGX_EINVAL;
            break;
        }
        pp[i] = ap[i];
    }
    if ((!r)) {
        arc_tick_t t = {cb};
        r = arc_err(arcfw_create(abs, k, m, level, pp, n, arc_tick_cb, (&t), items));
    }
    pmem_free(ap);
    pmem_free(pp);
    return r;
}
static const char *a_arc_why(void) {
    return arcfw_last_why();
}

static unsigned tp_col, tp_row;
static uint32_t tp_attr;
static uint8_t tp_dh[80][32]; // (row, col) が縦倍角の上半分か（最大 80 行 x 256 列）

static bool tp_dh_get(unsigned row, unsigned col) {
    if (row >= 80u || col >= 256u)
        return false;
    return (tp_dh[row][col >> 3] & (1u << (col & 7u))) != 0;
}
static void tp_dh_set(unsigned row, unsigned col, bool on) {
    if (row >= 80u || col >= 256u)
        return;
    if (on)
        tp_dh[row][col >> 3] |= (uint8_t)(1u << (col & 7u));
    else
        tp_dh[row][col >> 3] &= (uint8_t)~(1u << (col & 7u));
}

static unsigned cp_cell_width(uint32_t u) {
    if ((u >= 0x1100u && u <= 0x115Fu) || u == 0x2329u || u == 0x232Au ||
        (u >= 0x2E80u && u <= 0x303Eu) || (u >= 0x3041u && u <= 0x33FFu) ||
        (u >= 0x3400u && u <= 0x4DBFu) || (u >= 0x4E00u && u <= 0xA4CFu) ||
        (u >= 0xAC00u && u <= 0xD7A3u) || (u >= 0xF900u && u <= 0xFAFFu) ||
        (u >= 0xFE10u && u <= 0xFE19u) || (u >= 0xFE30u && u <= 0xFE6Fu) ||
        (u >= 0xFF01u && u <= 0xFF60u) || (u >= 0xFFE0u && u <= 0xFFE6u))
        return 2u;
    return 1u;
}

static void a_text_clear(uint32_t attr) {
    (void)attr;
    tp_valid = false;
    memset(tp_dh, 0, sizeof(tp_dh));
    rbterm_write("\x1b[0m\x1b[0 e\x1b[100;100 B\x1b[2J\x1b[H", 27u);
}

static unsigned a_text_put(unsigned col, unsigned row, uint32_t cp,
                           uint32_t attr) {
    const unsigned w = cp_cell_width(cp) * ((attr & SGX_T_DW) ? 2u : 1u);
    const bool is_dh = ((attr & SGX_T_DH) != 0);
    // 上の行が縦倍角の上半分で覆っているセルへの通常空白の上書きはスキップ（下半分を消さない）
    const uint32_t draw_flags = SGX_T_DH | SGX_T_DW | SGX_T_REVERSE | SGX_T_UNDER |
                                SGX_T_OVER | SGX_T_STRIKE | SGX_T_LEFT_LINE | SGX_T_RIGHT_LINE;
    if (row > 0u && tp_dh_get(row - 1u, col) && cp <= ' ' && !(attr & draw_flags)) {
        tp_valid = false;
        return w;
    }
    for (unsigned k = 0; k < w; k++)
        tp_dh_set(row, col + k, is_dh);

    char buf[112];
    int n = 0;

    // 連続した位置への出力は CUP を省略して UART 転送量を大幅に減らす
    if (!tp_valid || row != tp_row || col != tp_col) {
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, "\x1b[%u;%uH",
                      row + 1u, col + 1u);
    }

    // 属性が変わったときだけ SGR / 回転 / 倍角を送る
    const uint32_t mask = 0x01FFFFu | SGX_T_BOLD | SGX_T_ROT270 | SGX_T_DH |
                          SGX_T_DW | SGX_T_LEFT_LINE | SGX_T_RIGHT_LINE;
    const uint32_t cur_a = attr & mask;
    if (!tp_valid || cur_a != tp_attr) {
        const unsigned fg = (attr & 0xFu);
        const unsigned bg = ((attr >> 4) & 0xFu);
        static const unsigned fg_ansi[16] = {30, 34, 31, 35, 32, 36, 33, 37,
                                             90, 94, 91, 95, 92, 96, 93, 97};
        static const unsigned bg_ansi[16] = {40, 44, 41, 45, 42, 46, 43, 47,
                                             100, 104, 101, 105, 102, 106, 103, 107};
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, "\x1b[0;%u;%u",
                      fg_ansi[fg], bg_ansi[bg]);
        if (attr & SGX_T_BOLD)       n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";1");
        if (attr & SGX_T_UNDER)      n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";4");
        if (attr & SGX_T_BLINK)      n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";5");
        if (attr & SGX_T_REVERSE)    n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";7");
        if (attr & SGX_T_FG_TRANS)   n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";8");
        if (attr & SGX_T_STRIKE)     n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";9");
        if (attr & SGX_T_OVER)       n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";53");
        if (attr & SGX_T_RIGHT_LINE) n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";60");
        if (attr & SGX_T_LEFT_LINE)  n += snprintf(buf + n, sizeof(buf) - (size_t)n, ";62");
        if ((size_t)n < sizeof(buf) - 1u)
            buf[n++] = 'm';

        const unsigned rot = (attr >> 17) & 3u;
        const unsigned prev_rot = tp_valid ? ((tp_attr >> 17) & 3u) : 0u;
        if (rot != prev_rot || (!tp_valid && rot != 0u)) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n, "\x1b[%u e", rot * 2u);
        }

        const uint32_t dhw = attr & (SGX_T_DH | SGX_T_DW);
        const uint32_t prev_dhw = tp_valid ? (tp_attr & (SGX_T_DH | SGX_T_DW)) : 0u;
        if (dhw != prev_dhw || (!tp_valid && dhw != 0u)) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n, "\x1b[%u;%u B",
                          (dhw & SGX_T_DH) ? 200u : 100u,
                          (dhw & SGX_T_DW) ? 200u : 100u);
        }
        tp_attr = cur_a;
    }

    if (n >= 0 && (size_t)n < sizeof(buf) - 5u) {
        if (cp < 0x20u)
            cp = ' ';
        if (cp < 0x80u) {
            buf[n++] = (char)cp;
        } else if (cp < 0x800u) {
            buf[n++] = (char)(0xC0u | (cp >> 6));
            buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            buf[n++] = (char)(0xE0u | (cp >> 12));
            buf[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            buf[n++] = (char)(0xF0u | (cp >> 18));
            buf[n++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            buf[n++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            buf[n++] = (char)(0x80u | (cp & 0x3Fu));
        }
        rbterm_write(buf, (unsigned)n);
    }

    tp_valid = true;
    tp_row = row;
    tp_col = col + w;
    return w;
}
static unsigned a_text_puts(unsigned col, unsigned row, const char *utf8,
                            uint32_t attr) {
    if (!utf8)
        return 0;
    unsigned used = 0;
    const uint8_t *p = (const uint8_t *)utf8;
    while (*p) {
        uint32_t cp = *p++;
        if ((cp & 0xE0u) == 0xC0u && p[0]) {
            cp = ((cp & 0x1Fu) << 6) | (*p++ & 0x3Fu);
        } else if ((cp & 0xF0u) == 0xE0u && p[0] && p[1]) {
            cp = ((cp & 0x0Fu) << 12) | ((uint32_t)(p[0] & 0x3Fu) << 6) |
                 (p[1] & 0x3Fu);
            p += 2;
        } else if ((cp & 0xF8u) == 0xF0u && p[0] && p[1] && p[2]) {
            cp = ((cp & 0x07u) << 18) | ((uint32_t)(p[0] & 0x3Fu) << 12) |
                 ((uint32_t)(p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
            p += 3;
        }
        used += a_text_put(col + used, row, cp, attr);
    }
    return used;
}
static void a_mouse(sgx_mouse_t *o) {
    if (o)
        memset(o, 0, sizeof *o);
}
static bool a_pad(int i, sgx_pad_t *o) {
    (void)i;
    if (o)
        memset(o, 0, sizeof *o);
    return false;
}
static int a_ime_key(int key, char *commit, unsigned n) {
    (void)commit, (void)n;
    return key;
}
static bool a_ime_false(void) { return false; }
static unsigned a_ime_draw(unsigned c, unsigned r, unsigned m, uint32_t a) {
    (void)c, (void)r, (void)m, (void)a;
    return 0;
}
static const char *a_ime_state(void) { return ""; }
static void a_ime_cancel(void) {}

static const sgx_api_t sgx_api_tbl = {
    .abi_major = SGX_ABI_MAJOR,
    .abi_minor = SGX_ABI_MINOR,
    .size = sizeof(sgx_api_t),
    .exit = a_exit,
    .stop_requested = a_stop_requested,
    .sleep_us = a_sleep_us,
    .yield = a_yield,
    .ms = rbm_ms,
    .us = a_us,
    .utc_us = rbm_utc_us,
    .clock_set = rbm_clock_set,
    .random_seed = a_random_seed,
    .log = a_log,
    .vsnprintf = a_vsnprintf,
    .term_write = a_term_write,
    .term_getline = a_term_getline,
    .program_dir = a_program_dir,
    .program_path = a_program_path,
    .psram_alloc = a_psram_alloc,
    .psram_free = a_psram_free,
    .psram_largest = a_psram_largest,
    .sram_alloc = a_sram_alloc,
    .sram_free = a_sram_free,
    .sram_largest = a_sram_largest,
    .fb_borrow = a_fb_borrow,
    .fb_return = a_fb_return,
    .mode = a_mode,
    .set_mode = a_set_mode,
    .fb_visible = a_fb_visible,
    .set_fb_visible = a_set_fb_visible,
    .text_visible = a_text_visible,
    .set_text_visible = a_set_text_visible,
    .wait_frames = a_wait_frames,
    .frame_count = a_frame_count,
    .video_info = a_video_info,
    .fb_pages = a_fb_pages,
    .text_cols = a_text_cols,
    .text_rows = a_text_rows,
    .text_clear = a_text_clear,
    .text_put = a_text_put,
    .text_puts = a_text_puts,
    .term_attr = a_term_attr,
    .term_set_attr = a_term_set_attr,
    .term_locate = a_term_locate,
    .term_cursor = a_term_cursor,
    .term_clear = a_term_clear,
    .key = rbm_key,
    .key_clear = rbm_key_clear,
    .key_down = rbm_key_down,
    .keyboard = a_keyboard,
    .mouse = a_mouse,
    .pad = a_pad,
    .ime_key = a_ime_key,
    .ime_on = a_ime_false,
    .ime_composing = a_ime_false,
    .ime_draw = a_ime_draw,
    .ime_state = a_ime_state,
    .ime_cancel = a_ime_cancel,
    .snd_ports = a_snd_ports,
    .strerror = a_strerror,
    .stat = a_stat,
    .list = a_list,
    .read_file = a_read_file,
    .write_file = a_write_file,
    .remove = a_remove,
    .mkdir = a_mkdir,
    .rename = a_rename,
    .set_attr = a_set_attr,
    .writable = a_writable,
    .create_file = a_create_file,
    .ra_open = a_ra_open,
    .ra_read = a_ra_read,
    .ra_write = a_ra_write,
    .ra_size = a_ra_size,
    .ra_close = a_ra_close,
    .drives = a_drives,
    .sys_info = a_sys_info,
    .task_create = a_task_create,
    .task_alive = a_task_alive,
    .task_join = a_task_join,
    .task_exit = a_task_exit,
    .task_self = a_task_self,
    .mutex_new = a_mutex_new,
    .mutex_lock = a_mutex_lock,
    .mutex_unlock = a_mutex_unlock,
    .mutex_free = a_mutex_free,
    .sem_new = a_sem_new,
    .sem_take = a_sem_take,
    .sem_give = a_sem_give,
    .sem_free = a_sem_free,
    .queue_new = a_queue_new,
    .queue_send = a_queue_send,
    .queue_recv = a_queue_recv,
    .queue_free = a_queue_free,
    .spawn = a_spawn,
    .program_alive = sgx_prog_alive,
    .program_wait = a_program_wait,
    .program_stop = sgx_prog_stop,
    .program_id = a_program_id,
    .share_set = a_share_set,
    .share_get = a_share_get,
    .double_funcs = a_double_funcs,
    .fft = a_fft,
    .fft_real = a_fft_real,
    .arc_mem = a_arc_mem,
    .arc_file = a_arc_file,
    .arc_list = a_arc_list,
    .arc_extract = a_arc_extract,
    .arc_create = a_arc_create,
    .arc_why = a_arc_why,
    .mem_info = a_mem_info,
    .task_info = a_task_info,
    .sysdisk_clusters = sysdisk_clusters,
    .sysdisk_free_clusters = sysdisk_free_clusters,
    .sysdisk_free_bytes = sysdisk_free_bytes,
    .sysdisk_cluster_map = sysdisk_cluster_map,
    .sysdisk_defrag_start_dir = sysdisk_defrag_start_dir,
    .sysdisk_defrag_step = sysdisk_defrag_step,
    .sysdisk_enfrag_start = sysdisk_enfrag_start,
    .sysdisk_enfrag_step = sysdisk_enfrag_step,
    .sysdisk_enfrag_seed = sysdisk_enfrag_seed,
    .sysdisk_zero_start = sysdisk_zero_start,
    .sysdisk_zero_step = sysdisk_zero_step,
    .sysdisk_work_active = sysdisk_work_active,
    .sysdisk_work_abort = sysdisk_work_abort,
    .translate = a_translate,
    .term_write_err = a_term_write_err,
    .fb_lend_spare = a_fb_lend_spare,
    .midi_available = a_midi_available,
    .gpio_init = userio_gpio_init,
    .gpio_set_dir = userio_gpio_set_dir,
    .gpio_set_pull = userio_gpio_set_pull,
    .gpio_set_function = userio_gpio_set_function,
    .gpio_put = userio_gpio_put,
    .gpio_get = userio_gpio_get,
    .pio2_available = userio_pio2_available,
    .pio2_load = userio_pio2_load,
    .pio2_insn = userio_pio2_insn,
    .pio2_load_staged = userio_pio2_load_staged,
    .pio2_gpio_init = userio_pio2_gpio_init,
    .pio2_sm_claim = userio_pio2_sm_claim,
    .pio2_sm_unclaim = userio_pio2_sm_unclaim,
    .pio2_sm_config = userio_pio2_sm_config,
    .pio2_sm_pins = userio_pio2_sm_pins,
    .pio2_sm_shift = userio_pio2_sm_shift,
    .pio2_sm_clkdiv = userio_pio2_sm_clkdiv,
    .pio2_sm_enable = userio_pio2_sm_enable,
    .pio2_sm_restart = userio_pio2_sm_restart,
    .pio2_sm_clear_fifos = userio_pio2_sm_clear_fifos,
    .pio2_sm_exec = userio_pio2_sm_exec,
    .pio2_sm_put = userio_pio2_sm_put,
    .pio2_sm_get = userio_pio2_sm_get,
    .pio2_sm_tx_level = userio_pio2_sm_tx_level,
    .pio2_sm_rx_level = userio_pio2_sm_rx_level,
    .pio2_sm_tx_full = userio_pio2_sm_tx_full,
    .pio2_sm_rx_empty = userio_pio2_sm_rx_empty,
    .pio2_sm_set_pins = userio_pio2_sm_set_pins,
    .pio2_sm_set_pindirs = userio_pio2_sm_set_pindirs,
    .pio2_sm_drain_tx = userio_pio2_sm_drain_tx,
    .pio2_irq_flags = userio_pio2_irq_flags,
    .pio2_irq_clear = userio_pio2_irq_clear,
    .adc_pins = a_adc_pins,
    .run_context = a_run_context,
    .task_create_core0 = a_task_create_core0,
    .core_id = a_core_id,
    .core_stat = a_core_stat,
    .core_stat_sub = a_core_stat_sub,
    .core_stat_wait = a_core_stat_wait,
    .ipc_shm_open = a_ipc_shm_open,
    .ipc_shm_addr = ipc_shm_addr,
    .ipc_mq_open = a_ipc_mq_open,
    .ipc_mq_send = a_ipc_mq_send,
    .ipc_mq_receive = a_ipc_mq_receive,
    .ipc_mq_getattr = a_ipc_mq_getattr,
    .ipc_sem_open = a_ipc_sem_open,
    .ipc_sem_wait = a_ipc_sem_wait,
    .ipc_sem_post = ipc_sem_post,
    .ipc_sem_getvalue = ipc_sem_getvalue,
    .ipc_mutex_open = a_ipc_mutex_open,
    .ipc_mutex_lock = a_ipc_mutex_lock,
    .ipc_mutex_unlock = ipc_mutex_unlock,
    .ipc_close = ipc_close,
    .ipc_unlink = ipc_unlink,
    .ipc_list = a_ipc_list,
    .stdin_read = a_stdin_read,
    .stdout_is_tty = a_stdout_is_tty,
    .mem_walk = a_mem_walk,
    .drive_stat = a_drive_stat,
    .cpu_guess = a_cpu_guess,
    .strtod = a_strtod,
    .strtof = a_strtof,
    .pio_available_mask = userio_pio_available_mask,
    .pio_select = userio_pio_select,
    .pio_set_gpio_base = userio_pio_set_gpio_base,
    .mculink_open = userio_mculink_open,
    .mculink_close = userio_mculink_close,
    .mculink_poll = userio_mculink_poll,
    .mculink_send = userio_mculink_send,
    .mculink_recv = userio_mculink_recv,
    .mculink_state = userio_mculink_state,
    .mculink_mtu = userio_mculink_mtu,
    .mculink_tx_space = userio_mculink_tx_space,
    .mculink_stats = userio_mculink_stats,
};
