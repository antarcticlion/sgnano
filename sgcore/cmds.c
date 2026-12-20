// sgcore だけのシェルのコマンド（2026-12-19）。表は src/shell/sh_cmds.c にある
#include "sgcore.h"
#include <m33beatos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app/rtc.h"
#include "fs/fstime.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"
#include "input/usbkbd.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include "psram/psram.h"
#include "shell/sh_int.h"
#include "storage/sysdisk.h"

int c_dmesg(int argc, char **argv, io_t *io);
int c_ps(int argc, char **argv, io_t *io);
int c_mem(int argc, char **argv, io_t *io);
int c_board(int argc, char **argv, io_t *io);
int c_resize(int argc, char **argv, io_t *io);
int c_reboot(int argc, char **argv, io_t *io);
int c_bootsel(int argc, char **argv, io_t *io);
int c_fsck(int argc, char **argv, io_t *io);
int c_setdate(int argc, char **argv, io_t *io);
int c_clock(int argc, char **argv, io_t *io);
static void psram_now(io_t *io, const char *head);
int c_psram(int argc, char **argv, io_t *io);
int c_rz(int argc, char **argv, io_t *io);
int c_sz(int argc, char **argv, io_t *io);
void sh_flush_history(void); // src/shell/sh_main.c

static bool opt(int argc, char **argv, const char *o) {
    for (int i = 1; (i < argc); (i++))
        if ((!strcmp(argv[i], o)))
            return true;
    return false;
}

int c_dmesg(int argc, char **argv, io_t *io) {
    if (opt(argc, argv, "-c")) {
        con_log_clear();
        return 0;
    }
    if (opt(argc, argv, "-f")) {
        con_show_log();
        return 0;
    }
    uint32_t p = con_log_first();
    const uint32_t end = ((p + 16384u));
    char b[129];
    while ((p < end)) { // 出している間に増えた分で終わらなくならないように
        const uint32_t n = con_log_read((&p), b, 128);
        if ((!n))
            break;
        uint32_t k = 0;
        for (uint32_t i = 0; (i < n); (i++))
            if (((b[i] != '\r') && b[i]))
                b[(k++)] = b[i];
        b[k] = 0;
        io_puts(io, b);
    }
    return 0;
}

int c_ps(int argc, char **argv, io_t *io) {
    (void)argc, (void)argv;
    static const char *const st[] = {"?", "ready", "wait", "sleep", "done"};
    const uint64_t up = mb_now_us();
    io_puts(io, "TASK         PRIO STATE CORES ON   CPU%     STACK (used/size)\n");
    for (mb_task_t *t = mb_task_first(); t; (t = t->all_next)) {
        const unsigned cpu = (unsigned)((t->run_us * 1000u) / up);
        const uint32_t free_b = mb_stack_unused(t);
        const int on = t->on_core;
        io_printf(io, "%-12s %4u %-5s %s  %s  %3u.%u  %6u/%u\n",
                  (t->name ? t->name : "?"), t->prio,
                  ((on >= 0) ? "run" : st[((t->state <= 4u) ? t->state : 0u)]),
                  ((t->affinity == MB_CORE_ANY)
                       ? "0,1"
                       : ((t->affinity == MB_CORE0) ? "0  " : "1  ")),
                  ((on < 0) ? "- " : (on ? "1 " : "0 ")), (cpu / 10u),
                  (cpu % 10u), (unsigned)(t->stack_size - free_b),
                  (unsigned)t->stack_size);
    }
    return 0;
}

// 塊の一覧。鍵を持ったまま出力すると、出力の中の確保と待ち合うので、先に写す
typedef struct {
    uintptr_t a;
    uint32_t n;
    const char *name;
} ent_t;
static struct {
    ent_t v[40];
    unsigned n;
} snap;
static void snap_one(void *user, uintptr_t a, uint32_t n, const char *name) {
    (void)user;
    if ((snap.n < 40u))
        snap.v[(snap.n++)] = (ent_t){a, n, name};
}
int c_mem(int argc, char **argv, io_t *io) {
    for (unsigned k = 0; (k < 2u); (k++)) {
        mem_stat_t s;
        mem_stat((k != 0), (&s));
        if ((!s.total)) {
            io_puts(io, "PSRAM  none (everything lives in SRAM)\n");
            continue;
        }
        io_printf(io, "%-5s  %7u KB total, %7u KB free, %7u KB largest, "
                      "%u blocks\n",
                  (k ? "PSRAM" : "SRAM"), (unsigned)(s.total / 1024u),
                  (unsigned)(s.free / 1024u), (unsigned)(s.largest / 1024u),
                  (unsigned)s.blocks);
        if ((!opt(argc, argv, "-v")))
            continue;
        snap.n = 0;
        mem_walk((k != 0), snap_one, NULL);
        for (unsigned i = 0; (i < snap.n); (i++))
            io_printf(io, "  %08x %9u  %s\n", (unsigned)snap.v[i].a,
                      (unsigned)snap.v[i].n,
                      (snap.v[i].name ? snap.v[i].name : "-"));
    }
    return 0;
}

int c_board(int argc, char **argv, io_t *io) {
    (void)argc, (void)argv;
    // SYSINFO の PACKAGE_SEL: 1 = QFN60（A）、0 = QFN80（B）
    const bool a = ((((*(volatile uint32_t *)0x40000004u) & 1u) != 0));
    char id[(2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES) + 1];
    pico_get_unique_board_id_string(id, sizeof id);
    io_printf(io, "firmware  sgcore %s\n", SGCORE_VERSION);
    io_printf(io, "chip      RP2350%s rev %u, 2 cores at %u.%u MHz, "
                  "%u.%02u V, id %s\n",
              (a ? "A" : "B"), (unsigned)rp2350_chip_version(),
              (unsigned)(clock_get_hz(clk_sys) / 1000000u),
              (unsigned)((clock_get_hz(clk_sys) / 100000u) % 10u),
              (unsigned)(clock_mv() / 1000u),
              (unsigned)((clock_mv() % 1000u) / 10u), id);
    psram_now(io, "PSRAM     ");
    const uint32_t ft = flash_total_bytes();
    const uint32_t fw = SGCORE_FW_BYTES;
    const uint32_t sb = SYSDISK_BYTES;
    io_printf(io, "flash     %u MB (firmware %u.%u MB, S: %u.%u MB)\n",
              (unsigned)(ft >> 20), (unsigned)(fw >> 20),
              (unsigned)(((fw & 0xFFFFFu) * 10u) >> 20),
              (unsigned)(sb >> 20),
              (unsigned)(((sb & 0xFFFFFu) * 10u) >> 20));
    io_printf(io, "console   GP%u TX, GP%u RX, %u baud\n", SGCORE_UART_TX,
              SGCORE_UART_RX, SGCORE_UART_BAUD);
    io_printf(io, "free pins GP2-GP%s, PIO0, PIO1, PIO2\n",
              (a ? "25, GP28, GP29" : "43"));
    return 0;
}

int c_resize(int argc, char **argv, io_t *io) {
    if ((argc == 3))
        term_set_size((unsigned)strtoul(argv[1], NULL, 10),
                      (unsigned)strtoul(argv[2], NULL, 10));
    else if ((!term_ask_size())) {
        io_eprintf(io, "resize: the terminal did not answer\n");
        return 1;
    }
    io_printf(io, "%u columns, %u rows\n", term_cols(), term_rows());
    return 0;
}

static void finish(const char *msg) {
    sh_flush_history();
    disk_sync();
    clock_trial_end(); // 自分からの再起動は、失敗に数えない
    term_outs(msg);
    (void)mb_sleep_us(100000); // 送りの環を出し切る
}
int c_reboot(int argc, char **argv, io_t *io) {
    (void)argc, (void)argv, (void)io;
    finish("restarting...\r\n");
    watchdog_hw->scratch[2] = SGCORE_REBOOT_MAGIC;
    watchdog_reboot(0, 0, 10);
    for (;;)
        (void)mb_sleep_us(1000000);
}
int c_bootsel(int argc, char **argv, io_t *io) {
    (void)argc, (void)argv, (void)io;
    finish("copy a UF2 to the RP2350 drive...\r\n");
    rom_reset_usb_boot(0, 0);
    return 1;
}

int c_fsck(int argc, char **argv, io_t *io) {
    const bool fix = opt(argc, argv, "-y");
    disk_sync();
    sysdisk_check_t r;
    usb_lock();
    const bool ok = sysdisk_check(fix, (&r));
    usb_unlock();
    if ((!ok)) {
        io_eprintf(io, "fsck: S: is busy or there is no memory\n");
        return 2;
    }
    const unsigned errs = (unsigned)((((r.size_fixed + r.freed) + r.cross) +
                                      r.bad) +
                                     r.fat2_fixed);
    io_printf(io, "S: %u files, %u folders, %u KB free, %u problems%s\n",
              (unsigned)r.files, (unsigned)r.dirs,
              (unsigned)(sysdisk_free_bytes() / 1024u), errs,
              ((errs && fix) ? " (repaired)" : (errs ? " (fsck -y repairs)"
                                                     : "")));
    return (((errs && (!fix)) ? 1 : 0));
}

// setdate 2026-12-19 12:34[:56]（日本時間。時計の電池は無いので、再起動で消え
// る）
int c_setdate(int argc, char **argv, io_t *io) {
    int y, mo, d, h, mi, s = 0;
    if (((((argc != 3) ||
          (sscanf(argv[1], "%d-%d-%d", (&y), (&mo), (&d)) != 3)) ||
         (sscanf(argv[2], "%d:%d:%d", (&h), (&mi), (&s)) < 2)) ||
        ((((y < 2026) || (y > 2099)) || ((mo < 1) || (mo > 12))) ||
         (((d < 1) || (d > 31)) ||
          (((h < 0) || (h > 23)) ||
           (((mi < 0) || (mi > 59)) || ((s < 0) || (s > 59)))))))) {
        io_eprintf(io, "usage: setdate YYYY-MM-DD HH:MM[:SS]\n");
        return 1;
    }
    const int64_t day = fs_days_from_civil(y, (unsigned)mo, (unsigned)d);
    const int64_t sec = (((((day * 86400) + (h * 3600)) + ((mi * 60) + s)) -
                         (RTC_TZ_MIN * 60)));
    rtc_set_manual(((uint64_t)sec * 1000000u));
    return 0;
}

// ---- 起動の設定 sgcore.cfg（clock・psram。次の起動から効く）----
#define CFG_CAP 1025u
static void cfg_load(char *t) {
    uint32_t got = 0;
    if ((SA->read_file(SGCORE_CFG, t, (CFG_CAP - 1u), (&got)) != 0))
        got = 0;
    t[got] = 0;
    if ((!got))
        strcpy(t, clock_cfg_template);
}
static int cfg_save(io_t *io, const char *t, const char *cmd) {
    const int e = SA->write_file(SGCORE_CFG, t, (uint32_t)strlen(t));
    if (e)
        io_eprintf(io, "%s: %s\n", cmd, SA->strerror(e));
    return ((e ? 1 : 0));
}

// clock               いまの値と、次の起動の値
// clock 302.4 1.30    設定に書く（次の起動から）
// clock default       定格に戻す
int c_clock(int argc, char **argv, io_t *io) {
    char t[CFG_CAP], u[CFG_CAP], vk[16], vv[16];
    uint32_t khz, mv;
    cfg_load(t);
    clock_parse(t, (&khz), (&mv));
    if ((argc > 1)) {
        khz = 150000u;
        mv = 1100u;
        if (strcmp(argv[1], "default")) {
            khz = clock_milli(argv[1]);
            if ((argc > 2))
                mv = clock_milli(argv[2]);
        }
        const char *why = clock_bad(khz, mv);
        if (why) {
            io_eprintf(io, "clock: %s\n", why);
            return 1;
        }
        snprintf(vk, sizeof vk, "%u.%03u", (unsigned)(khz / 1000u),
                 (unsigned)(khz % 1000u));
        snprintf(vv, sizeof vv, "%u.%02u", (unsigned)(mv / 1000u),
                 (unsigned)((mv % 1000u) / 10u));
        if (((!cfg_set(t, "clock", vk, u, CFG_CAP)) ||
             (!cfg_set(u, "voltage", vv, t, CFG_CAP)))) {
            io_eprintf(io, "clock: sgcore.cfg is too long\n");
            return 1;
        }
        if (cfg_save(io, t, "clock"))
            return 1;
    }
    io_printf(io, "now         %u.%u MHz, %u.%02u V%s\n",
              (unsigned)(clock_khz() / 1000u),
              (unsigned)((clock_khz() % 1000u) / 100u),
              (unsigned)(clock_mv() / 1000u),
              (unsigned)((clock_mv() % 1000u) / 10u),
              (clock_fell_back() ? "  (the setting did not work)" : ""));
    io_printf(io, "next start  %u.%u MHz, %u.%02u V\n",
              (unsigned)(khz / 1000u), (unsigned)((khz % 1000u) / 100u),
              (unsigned)(mv / 1000u), (unsigned)((mv % 1000u) / 10u));
    return 0;
}

// psram               いまの様子と、次の起動の値
// psram gp0           CS を選ぶ（gp0・gp47・none）
// psram 1/2           分周を選ぶ（auto・1/1・1/2・1/3）。並べて書いてもよい
static void psram_now(io_t *io, const char *head) {
    if ((!psram_bytes)) {
        io_printf(io, "%snone (%s)\n", head, psram_why());
        return;
    }
    const uint32_t khz = ((clock_khz() / psram_clkdiv()));
    io_printf(io, "%s%u MB on GP%u at %u.%u MHz (1/%u)%s\n", head,
              (unsigned)(psram_bytes >> 20), PSRAM_CS_PIN,
              (unsigned)(khz / 1000u), (unsigned)((khz % 1000u) / 100u),
              (unsigned)psram_clkdiv(),
              (psram_div_fell_back ? "  (psram_div did not work)" : ""));
}
int c_psram(int argc, char **argv, io_t *io) {
    char t[CFG_CAP], u[CFG_CAP], v[8];
    cfg_load(t);
    for (int i = 1; (i < argc); (i++)) {
        const int c = psram_cs_value(argv[i]), d = psram_div_value(argv[i]);
        // "0" は CS、"1"〜"3" は分周で、重ならない
        if (((c == PSRAM_CS_BAD) && (d < 0))) {
            io_eprintf(io, "psram: %s: it must be %s, or %s\n", argv[i],
                       PSRAM_CS_CHOICES, PSRAM_DIV_CHOICES);
            return 1;
        }
        if ((c == PSRAM_CS_BAD))
            snprintf(v, sizeof v, (d ? "1/%d" : "auto"), d);
        else
            snprintf(v, sizeof v, ((c < 0) ? "none" : "gp%d"), c);
        if ((!cfg_set(t, ((c == PSRAM_CS_BAD) ? "psram_div" : "psram"), v, u,
                      CFG_CAP))) {
            io_eprintf(io, "psram: sgcore.cfg is too long\n");
            return 1;
        }
        strcpy(t, u);
    }
    if (((argc > 1) && cfg_save(io, t, "psram")))
        return 1;
    const int cs = psram_cs_parse(t), div = psram_div_parse(t);
    snprintf(v, sizeof v, ((div > 0) ? "1/%d" : (div ? "bad" : "auto")), div);
    psram_now(io, "now         ");
    if ((cs >= 0))
        io_printf(io, "next start  GP%d, %s\n", cs, v);
    else
        io_printf(io, "next start  none%s\n",
                  ((cs == PSRAM_CS_BAD) ? " (the setting cannot be read)"
                                        : ""));
    return 0;
}

// まだ sgcore に入れていない部品（言語・書庫）のコマンド。help に出さない
bool sgcore_cmd_missing(const char *name) {
    static const char *const miss[] = {
        "7z",        "bunzip2", "bzip2",  "comrun", "gunzip", "gzip",
        "lzma",      "mpy-cross",
        "tar",       "unlzma",  "unxz",   "unzip",  "zip",    "xz"};
    for (unsigned i = 0; (i < (sizeof miss / sizeof miss[0])); (i++))
        if ((!strcmp(miss[i], name)))
            return true;
    return false;
}

// ---- ZMODEM（xfer.c）----
// rz [dir]   端末の側の「送る」と組。sz file   端末の側が受け取る
static int zm_cmd(int argc, char **argv, io_t *io, bool send) {
    const char *me = argv[0];
    char abs[256], msg[320];
    if (((argc > 2) || (send && (argc != 2)))) {
        io_eprintf(io, "usage: %s\n", (send ? "sz file" : "rz [dir]"));
        return 1;
    }
    if ((!sh_resolve(((argc > 1) ? argv[1] : "."), abs, sizeof abs))) {
        io_eprintf(io, "%s: %s: bad path\n", me, argv[1]);
        return 1;
    }
    if ((!send))
        io_eprintf(io, "Send the files with ZMODEM now. Ctrl-C stops.\n");
    const bool ok = ((send ? xfer_send(abs, msg, sizeof msg)
                          : xfer_receive(abs, msg, sizeof msg)));
    io_eprintf(io, "\n%s: %s\n", me, msg);
    return ((ok ? 0 : 1));
}
int c_rz(int argc, char **argv, io_t *io) {
    return zm_cmd(argc, argv, io, false);
}
int c_sz(int argc, char **argv, io_t *io) {
    return zm_cmd(argc, argv, io, true);
}
