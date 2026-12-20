// sgcore（2026-12-19）: 画面・音・MIDI の無いヘッドレス構成。RP2350 の両コアで
// M33BEATOS（SMP）を走らせ、シリアルの端末でシェル sgsh を使う。
// PSRAM は初期化して使えたときだけ使い、無ければ SRAM だけで動く。
// 説明は docs/notes/sgcore.md
#include "sgcore.h"
#include <m33beatos.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "hardware/structs/scb.h"
#include "hardware/watchdog.h"
#include "ipc/ipc_port.h"
#include "ruby/rbfs.h"
#include "mem/vmem.h"
#include "pico/multicore.h"
#include "app/rtcsave.h"
#include "input/usbpart.h"
#include "pico/stdlib.h"
#include "shell/sh.h"

#define SHELL_STACK (64u * 1024u)

int sgsh_builtin_main(const void *api, int argc, char **argv);
void api_free_all(void);

static mb_task_t shell;
static uint64_t core1_stack[512]; // RTOS が始まったあとは割り込みのスタック

static void run_startup_cfg(void) {
    // クラッシュ・WDT タイムアウトによる異常再起動後は無限ループ防止のため自動起動をスキップ。
    // reboot コマンドによる正常再起動（SGCORE_REBOOT_MAGIC）は実行する。
    const uint32_t mark = watchdog_hw->scratch[2];
    watchdog_hw->scratch[2] = 0;
    const bool crashed = (mark == SGCORE_CRASH_MAGIC);
    const bool normal_reboot = (mark == SGCORE_REBOOT_MAGIC);
    if ((crashed || ((!normal_reboot) && watchdog_enable_caused_reboot()))) {
        printf("[startup] skipped after abnormal reboot\n");
        return;
    }
    uint8_t buf[1024];
    uint32_t n = 0;
    if ((rbfs_read("S:/SystemSettings/Startup.cfg", buf, (sizeof buf - 1u),
                   (&n)) != RBFS_OK) ||
        (!n))
        return;
    buf[n] = 0;
    char path[200] = "", args[256] = "";
    bool enabled = true;
    char *p = (char *)buf;
    while ((*p)) {
        char *nl = strchr(p, '\n');
        if (nl)
            *nl = 0;
        while (((*p == ' ') || (*p == '\t') || (*p == '\r')))
            p++;
        if (((*p) && (*p != '#'))) {
            char *eq = strchr(p, '=');
            if (eq) {
                *eq = 0;
                char *k = p, *v = (eq + 1);
                char *ke = (eq - 1);
                while (((ke >= k) && ((*ke == ' ') || (*ke == '\t'))))
                    *ke-- = 0;
                while (((*v == ' ') || (*v == '\t')))
                    v++;
                char *ve = (v + strlen(v));
                while (((ve > v) &&
                        ((ve[-1] == ' ') || (ve[-1] == '\t') ||
                         (ve[-1] == '\r'))))
                    *--ve = 0;
                if (((*v == '"') || (*v == '\''))) {
                    char q = *v++;
                    char *qe = strrchr(v, q);
                    if (qe)
                        *qe = 0;
                }
                if ((!strcmp(k, "path")))
                    snprintf(path, sizeof path, "%s", v);
                else if ((!strcmp(k, "args")))
                    snprintf(args, sizeof args, "%s", v);
                else if ((!strcmp(k, "enabled")))
                    enabled = (v[0] != '0');
            }
        }
        if (!nl)
            break;
        p = (nl + 1);
    }
    if (((!enabled) || (!path[0])))
        return;
    const char *ext = strrchr(path, '.');
    const char *runner = "";
    if (ext) {
        if (((!strcasecmp(ext, ".rb")) || (!strcasecmp(ext, ".mrb"))))
            runner = "mruby ";
        else if ((!strcasecmp(ext, ".py")))
            runner = "micropython ";
        else if (((!strcasecmp(ext, ".bas")) || (!strcasecmp(ext, ".sgb"))))
            runner = "sgbasic ";
        else if ((!strcasecmp(ext, ".csh")))
            runner = "source ";
    }
    char cmdline[512];
    if (args[0])
        snprintf(cmdline, sizeof cmdline, "%s%s %s", runner, path, args);
    else
        snprintf(cmdline, sizeof cmdline, "%s%s", runner, path);
    printf("[startup] running: %s\n", cmdline);
    char *av[] = {"sgsh", "-c", cmdline, NULL};
    const int rc = sgsh_builtin_main((&sgcore_api), 3, av);
    api_free_all();
    printf("[startup] finished with %d\n", rc);
}

static void shell_task(void *arg) {
    (void)arg;
    ipc_port_lock(); // 初めの 1 回（鍵を作る）を 1 つのタスクで済ませておく
    ipc_port_unlock();
    rbfs_st_t st;
    if ((rbfs_stat_ex(SGCORE_CFG, (&st)) == RBFS_ENOENT)) // 見本を置く
        (void)rbfs_write(SGCORE_CFG, (const uint8_t *)clock_cfg_template,
                         (uint32_t)strlen(clock_cfg_template));
    if (rtcsave_want_create())
        rtcsave_create_work();
    con_shell_ready();
    if (clock_fell_back())
        term_outs("\r\nThe clock and voltage in sgcore.cfg did not work; "
                  "running at 150 MHz, 1.10 V.\r\n");
    if ((psram_bytes && psram_div_fell_back))
        term_outs("\r\npsram_div in sgcore.cfg did not work; the PSRAM runs "
                  "with auto.\r\n");
    if (((!psram_bytes) && (psram_cs_setting() != PSRAM_CS_NONE))) {
        term_outs("\r\nPSRAM is not used (");
        term_outs(psram_why());
        term_outs("); running from SRAM only.\r\n");
    }
    term_outs("\r\n");
    (void)term_ask_size();
    run_startup_cfg();
    for (;;) {
        char *av[] = {"sgsh", "S:/", NULL};
        const int rc = sgsh_builtin_main((&sgcore_api), 2, av);
        api_free_all();
        printf("[sgcore] the shell ended with %d; starting it again\n", rc);
        (void)mb_sleep_us(300000); // すぐ終わり続けても、ログを見られるように
    }
}

static void core1_main(void) {
    mb_port_rp2350_init();
    flash_park_init();
    mb_start_secondary();
}

// ---- 止まったとき: 理由と終わりのログをシリアルへ出して、再起動する ----
static void __attribute__((noreturn)) stop_and_restart(void) {
    watchdog_hw->scratch[2] = SGCORE_CRASH_MAGIC;
    watchdog_reboot(0, 0, 3000);
    for (;;)
        tight_loop_contents();
}
void mb_crash_note(int kind, const char *what, uint32_t pc, uint32_t lr);
void mb_crash_note(int kind, const char *what, uint32_t pc, uint32_t lr) {
    const mb_task_t *t = mb_self();
    con_panic();
    printf("[sgcore] STOP %d: %s pc=%08x lr=%08x core=%u task=%s\n", kind,
           what, (unsigned)pc, (unsigned)lr, mb_core_id(),
           ((t && t->name) ? t->name : "-"));
    stop_and_restart();
}
static void __attribute__((used)) hardfault_c(const uint32_t *f) {
    con_panic();
    printf("[sgcore] HARDFAULT cfsr=%08x hfsr=%08x bfar=%08x\n",
           (unsigned)scb_hw->cfsr, (unsigned)scb_hw->hfsr,
           (unsigned)scb_hw->bfar);
    mb_crash_note(2, "HardFault", f[6], f[5]);
    stop_and_restart();
}
void __attribute__((naked)) isr_hardfault(void);
void __attribute__((naked)) isr_hardfault(void) {
    __asm volatile("tst lr, #4\n"
                   "ite eq\n"
                   "mrseq r0, msp\n"
                   "mrsne r0, psp\n"
                   "b hardfault_c\n");
}

int main(void) {
    clock_peri_usb();
    con_init();
    printf("\n[sgcore] %s, build %s %s\n", SGCORE_VERSION, __DATE__, __TIME__);
    if (watchdog_caused_reboot())
        printf("[sgcore] restarted by the watchdog or by 'reboot'\n");
    mem_init();
    mb_init();
    rbterm_init();
    api_init();
    userio_init();
    userio_mculink_init();
    disk_init();
    sgx_init();
    py_init();
    rb_init();
    clock_apply(); // ここまでは SDK の既定の 150MHz・1.10V
    if (psram_probe())
        mem_add_psram();
    usbpart_poll(false); // 永続ブロック "partitions" を端へ事前確保して SRAM 分断を防ぐ
    rtcsave_boot();
    con_start_task();
    disk_start_task();
    remote_start_task();
    const uint32_t sh_stack = (psram_bytes ? SHELL_STACK : (32u * 1024u));
    void *st = vmem_alloc(sh_stack, 8, VMEM_FIXED, "shell stack");
    (void)mb_task_create((&shell), "shell", shell_task, NULL, st, sh_stack,
                         PRIO_SHELL);
    mb_port_rp2350_init();
    flash_park_init();
    multicore_launch_core1_with_stack(core1_main, (uint32_t *)core1_stack,
                                      sizeof core1_stack);
    mem_start_lock(); // ミューテックスはタスクからしか使えない
    mb_start();
}
