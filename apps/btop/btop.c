// btop.c — sgnano ネイティブ・リアルタイムシステムモニター (sgcurses 製、MIT License)
// 2026-12-14
//   Core 0 / Core 1 稼働率履歴グラフ、RP2350 温度、SRAM/PSRAM ゲージ、
//   マウントドライブ容量、M33BEATOS タスク一覧（選択・ソート・更新間隔切替）を表示。
//   --selftest: 1 フレーム描画して終了し "btop: selftest OK" を出力。

#include <curses.h>
#include <sgx_api.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef BTOP_HOST_TEST
extern const sgx_api_t *sgx;
#endif

#define BTOP_HIST_LEN 96
#define BTOP_MAX_TASKS 32
#define BTOP_MAX_DRIVES 12

enum {
    SORT_CPU = 0,
    SORT_STACK,
    SORT_SWITCHES,
    SORT_NAME,
    SORT_COUNT
};

static const char *const k_sort_names[SORT_COUNT] = {
    "CPU%", "STACK", "SW", "NAME"
};

typedef struct {
    sgx_task_info_t info;
    uint32_t cpu_pct_x10; // 0..1000
} btop_task_row_t;

typedef struct {
    sgx_core_stat_t core;
    uint32_t wait_pct_x10;
    uint32_t wait_us;
    sgx_sys_info_t sys;
    sgx_mem_info_t mem;
    int32_t temp_mc;
    bool temp_ok;

    unsigned n_drives;
    sgx_drive_stat_t drives[BTOP_MAX_DRIVES];

    unsigned n_tasks;
    btop_task_row_t tasks[BTOP_MAX_TASKS];

    uint32_t core0_busy_x10;
    uint32_t core1_busy_x10;

    // CPU 履歴リング (0..1000)
    uint16_t hist_c0[BTOP_HIST_LEN];
    uint16_t hist_c1[BTOP_HIST_LEN];
    unsigned hist_pos;
    unsigned hist_cnt;

    // 前回のタスク run_us（デルタ計算用。SMP で同名 idle が 2 コアに居るため core も保持）
    char prev_name[BTOP_MAX_TASKS][16];
    int8_t prev_core[BTOP_MAX_TASKS];
    uint32_t prev_run_us[BTOP_MAX_TASKS];
    unsigned prev_n;
    uint32_t prev_ms;
} btop_state_t;

static void fmt_bytes(uint64_t b, char *out, size_t n) {
    if (b >= 1024ull * 1024ull * 1024ull) {
        uint64_t g10 = (b * 10ull) / (1024ull * 1024ull * 1024ull);
        snprintf(out, n, "%llu.%uG", (unsigned long long)(g10 / 10ull), (unsigned)(g10 % 10ull));
    } else if (b >= 1024ull * 1024ull) {
        uint64_t m10 = (b * 10ull) / (1024ull * 1024ull);
        snprintf(out, n, "%llu.%uM", (unsigned long long)(m10 / 10ull), (unsigned)(m10 % 10ull));
    } else if (b >= 1024ull) {
        snprintf(out, n, "%lluK", (unsigned long long)(b / 1024ull));
    } else {
        snprintf(out, n, "%lluB", (unsigned long long)b);
    }
}

static int pct_color_pair(uint32_t pct_x10) {
    if (pct_x10 >= 850u) return 3; // Red
    if (pct_x10 >= 600u) return 6; // Yellow
    return 4;                      // Green
}

static void draw_bar(WINDOW *w, int y, int x, int width, uint32_t pct_x10) {
    if (width <= 0) return;
    if (pct_x10 > 1000u) pct_x10 = 1000u;
    int filled = (int)((pct_x10 * (uint32_t)width + 500u) / 1000u);
    if (filled > width) filled = width;
    int pair = pct_color_pair(pct_x10);

    wmove(w, y, x);
    wattrset(w, COLOR_PAIR(pair) | A_BOLD);
    for (int i = 0; i < filled; i++) waddch(w, '#');
    wattrset(w, COLOR_PAIR(8));
    for (int i = filled; i < width; i++) waddch(w, '-');
    wattrset(w, A_NORMAL);
}

static void draw_spark_graph(WINDOW *w, int y0, int x0, int rows, int cols,
                             const uint16_t *hist, unsigned pos, unsigned cnt,
                             int color_pair) {
    // 縦 rows 行 × 横 cols 列のブロックグラフ（下から上へ塗る）
    // 各セルは 8 段階 (U+2581..U+2588) または空白
    static const char *const blocks[8] = {
        "\xe2\x96\x81", "\xe2\x96\x82", "\xe2\x96\x83", "\xe2\x96\x84",
        "\xe2\x96\x85", "\xe2\x96\x86", "\xe2\x96\x87", "\xe2\x96\x88"
    };
    int max_levels = rows * 8;
    int n_show = (int)cnt;
    if (n_show > cols) n_show = cols;
    int start_x = cols - n_show;

    for (int r = 0; r < rows; r++) {
        wmove(w, y0 + r, x0);
        for (int c = 0; c < cols; c++) {
            if (c < start_x) {
                wattrset(w, COLOR_PAIR(8));
                waddch(w, '.');
                continue;
            }
            int age = cols - 1 - c; // 0 = newest
            int idx = (int)((pos + BTOP_HIST_LEN - 1u - (unsigned)age) % BTOP_HIST_LEN);
            uint32_t v = hist[idx];
            if (v > 1000u) v = 1000u;
            int level = (int)((v * (uint32_t)max_levels + 500u) / 1000u);
            int row_from_bottom = rows - 1 - r;
            int row_base = row_from_bottom * 8;
            int sub = level - row_base;
            if (sub <= 0) {
                wattrset(w, COLOR_PAIR(8));
                waddch(w, ' ');
            } else if (sub >= 8) {
                wattrset(w, COLOR_PAIR(color_pair) | A_BOLD);
                waddstr(w, blocks[7]);
            } else {
                wattrset(w, COLOR_PAIR(color_pair));
                waddstr(w, blocks[sub - 1]);
            }
        }
    }
    wattrset(w, A_NORMAL);
}

#ifndef BTOP_HOST_TEST
static uint32_t find_prev_run(const btop_state_t *st, const char *name, int8_t core, bool match_core) {
    for (unsigned i = 0; i < st->prev_n; i++) {
        if (strncmp(st->prev_name[i], name, 16) == 0 &&
            (!match_core || st->prev_core[i] == core)) {
            return st->prev_run_us[i];
        }
    }
    return 0;
}
#endif

static void sample_system(btop_state_t *st) {
#ifdef BTOP_HOST_TEST
    // ホスト単体試験用の模擬データ
    static uint32_t tick = 0;
    tick++;
    memset(&st->core, 0, sizeof(st->core));
    st->core.busy_pct_x10 = 250u + (tick * 37u) % 400u;
    st->core.idle_pct_x10 = 1000u - st->core.busy_pct_x10;
    st->core.pairs[0] = 240u;
    st->core.pairs[1] = 120u;
    st->core.pair_max_us[0] = 48u;
    st->core.pair_max_us[1] = 32u;
    st->core.min_ready = 18u;
    st->wait_pct_x10 = 35u;
    st->wait_us = 35000u;
    st->sys.uptime_s = 3661u + tick;
    st->mem.sram_total = 176128u;
    st->mem.sram_free = 112000u;
    st->mem.sram_largest = 96000u;
    st->mem.psram_total = 8388608u;
    st->mem.psram_free = 5242880u;
    st->mem.psram_largest = 4194304u;
    st->mem.app_sram_bytes = 8192u;
    st->mem.app_psram_bytes = 262144u;
    st->mem.shell_heap_total = 2097152u;
    st->mem.shell_heap_free = 1900000u;
    st->mem.shell_backlog_lines = 42u;
    st->temp_mc = 38400;
    st->temp_ok = true;

    st->n_drives = 2;
    memset(st->drives, 0, sizeof(st->drives));
    st->drives[0].letter = 'S';
    st->drives[0].ready = true;
    st->drives[0].total_bytes = 4u * 1024u * 1024u;
    st->drives[0].free_bytes = 1200u * 1024u;
    strcpy(st->drives[0].fs_name, "FAT12");
    st->drives[1].letter = 'A';
    st->drives[1].ready = true;
    st->drives[1].total_bytes = 320ull * 1024ull * 1024ull * 1024ull;
    st->drives[1].free_bytes = 210ull * 1024ull * 1024ull * 1024ull;
    strcpy(st->drives[1].fs_name, "exFAT");

    st->n_tasks = 3;
    memset(st->tasks, 0, sizeof(st->tasks));
    strcpy(st->tasks[0].info.name, "idle");
    st->tasks[0].info.state = SGX_TASK_READY;
    st->tasks[0].info.core = 1;
    st->tasks[0].info.stack_size = 2048;
    st->tasks[0].info.stack_unused = 1500;
    st->tasks[0].info.switches = 1000 + tick * 10;
    st->tasks[0].cpu_pct_x10 = 700;

    strcpy(st->tasks[1].info.name, "btop");
    st->tasks[1].info.state = SGX_TASK_READY;
    st->tasks[1].info.current = 1;
    st->tasks[1].info.core = 1;
    st->tasks[1].info.prio = 2;
    st->tasks[1].info.stack_size = 16384;
    st->tasks[1].info.stack_unused = 12000;
    st->tasks[1].info.switches = 500 + tick * 5;
    st->tasks[1].cpu_pct_x10 = 180;

    strcpy(st->tasks[2].info.name, "usb");
    st->tasks[2].info.state = SGX_TASK_SLEEP;
    st->tasks[2].info.core = 1;
    st->tasks[2].info.prio = 3;
    st->tasks[2].info.stack_size = 4096;
    st->tasks[2].info.stack_unused = 2200;
    st->tasks[2].info.switches = 300 + tick * 2;
    st->tasks[2].cpu_pct_x10 = 120;

    st->core0_busy_x10 = st->core.busy_pct_x10;
    st->core1_busy_x10 = 300;
    st->hist_c0[st->hist_pos] = (uint16_t)st->core0_busy_x10;
    st->hist_c1[st->hist_pos] = (uint16_t)st->core1_busy_x10;
    st->hist_pos = (st->hist_pos + 1u) % BTOP_HIST_LEN;
    if (st->hist_cnt < BTOP_HIST_LEN) st->hist_cnt++;
#else
    if (!sgx) return;
    if (sgx->core_stat) sgx->core_stat(&st->core);
    if (sgx->core_stat_wait) sgx->core_stat_wait(&st->wait_pct_x10, &st->wait_us);
    if (sgx->sys_info) sgx->sys_info(&st->sys);
    if (sgx->mem_info) sgx->mem_info(&st->mem);
    if (sgx->adc_temperature_mc) {
        st->temp_ok = (sgx->adc_temperature_mc(&st->temp_mc) == 0);
    }

    // ドライブ一覧
    st->n_drives = 0;
    if (sgx->drives && sgx->drive_stat) {
        sgx_drive_t dl[BTOP_MAX_DRIVES];
        unsigned nd = sgx->drives(dl, BTOP_MAX_DRIVES);
        for (unsigned i = 0; i < nd && st->n_drives < BTOP_MAX_DRIVES; i++) {
            if (!dl[i].ready) continue;
            sgx_drive_stat_t ds;
            memset(&ds, 0, sizeof(ds));
            if (sgx->drive_stat(dl[i].letter, &ds) == 0 && ds.ready) {
                st->drives[st->n_drives++] = ds;
            }
        }
    }

    // タスク一覧と Core 1 実働率の算出
    uint32_t now_ms = sgx->ms ? sgx->ms() : 0u;
    uint32_t dt_us = (st->prev_ms != 0u && now_ms > st->prev_ms)
                         ? (now_ms - st->prev_ms) * 1000u
                         : 0u;

    sgx_task_info_t raw[BTOP_MAX_TASKS];
    unsigned nt = sgx->task_info ? sgx->task_info(raw, BTOP_MAX_TASKS) : 0u;
    if (nt > BTOP_MAX_TASKS) nt = BTOP_MAX_TASKS;

    uint64_t total_delta = 0;
    uint64_t busy_delta = 0;
    uint64_t idle_delta_c0 = 0;
    uint64_t idle_delta_c1 = 0;
    bool has_idle_c0 = false;
    bool has_idle_c1 = false;
    uint32_t deltas[BTOP_MAX_TASKS];
    for (unsigned i = 0; i < nt; i++) {
        bool is_idle = (strcmp(raw[i].name, "idle") == 0 || strcmp(raw[i].name, "IDLE") == 0);
        uint32_t prev = find_prev_run(st, raw[i].name, raw[i].core, is_idle);
        uint32_t d = (st->prev_n > 0u && raw[i].run_us >= prev) ? (raw[i].run_us - prev) : 0u;
        deltas[i] = d;
        total_delta += d;
        if (!is_idle) {
            busy_delta += d;
        } else if (raw[i].core == 0) {
            has_idle_c0 = true;
            idle_delta_c0 += d;
        } else {
            has_idle_c1 = true;
            idle_delta_c1 += d;
        }
    }

    uint64_t denom = total_delta > 0u ? total_delta : (uint64_t)dt_us;
    st->n_tasks = nt;
    for (unsigned i = 0; i < nt; i++) {
        st->tasks[i].info = raw[i];
        if (denom > 0u) {
            uint64_t p = (uint64_t)deltas[i] * 1000ull / denom;
            st->tasks[i].cpu_pct_x10 = (p > 1000ull) ? 1000u : (uint32_t)p;
        } else {
            st->tasks[i].cpu_pct_x10 = 0u;
        }
        memcpy(st->prev_name[i], raw[i].name, 16);
        st->prev_core[i] = raw[i].core;
        st->prev_run_us[i] = raw[i].run_us;
    }
    st->prev_n = nt;
    st->prev_ms = now_ms;

    if (has_idle_c0 && has_idle_c1 && dt_us > 0u) {
        // SMP (sgcore): Core 0 / Core 1 それぞれの idle タスク稼働時間から各コア負荷を算出
        uint64_t per_core_us = (total_delta > 0u) ? (total_delta / 2ull) : (uint64_t)dt_us;
        if (per_core_us == 0u) per_core_us = (uint64_t)dt_us;
        uint64_t i0 = (idle_delta_c0 > per_core_us) ? per_core_us : idle_delta_c0;
        uint64_t i1 = (idle_delta_c1 > per_core_us) ? per_core_us : idle_delta_c1;
        st->core0_busy_x10 = (uint32_t)(((per_core_us - i0) * 1000ull) / per_core_us);
        st->core1_busy_x10 = (uint32_t)(((per_core_us - i1) * 1000ull) / per_core_us);
    } else {
        st->core0_busy_x10 = (st->core.busy_pct_x10 > 1000u) ? 1000u : st->core.busy_pct_x10;
        if (denom > 0u) {
            uint64_t c1 = busy_delta * 1000ull / denom;
            st->core1_busy_x10 = (c1 > 1000ull) ? 1000u : (uint32_t)c1;
        } else {
            st->core1_busy_x10 = 0u;
        }
    }

    st->hist_c0[st->hist_pos] = (uint16_t)st->core0_busy_x10;
    st->hist_c1[st->hist_pos] = (uint16_t)st->core1_busy_x10;
    st->hist_pos = (st->hist_pos + 1u) % BTOP_HIST_LEN;
    if (st->hist_cnt < BTOP_HIST_LEN) st->hist_cnt++;
#endif
}

static int g_sort_mode = SORT_CPU;
static bool g_sort_rev = false;

static int cmp_task_row(const void *a, const void *b) {
    const btop_task_row_t *ta = (const btop_task_row_t *)a;
    const btop_task_row_t *tb = (const btop_task_row_t *)b;
    int r = 0;
    switch (g_sort_mode) {
    case SORT_CPU:
        if (ta->cpu_pct_x10 != tb->cpu_pct_x10)
            r = (ta->cpu_pct_x10 < tb->cpu_pct_x10) ? 1 : -1;
        else if (ta->info.switches != tb->info.switches)
            r = (ta->info.switches < tb->info.switches) ? 1 : -1;
        break;
    case SORT_STACK:
        if (ta->info.stack_unused != tb->info.stack_unused)
            r = (ta->info.stack_unused > tb->info.stack_unused) ? 1 : -1;
        break;
    case SORT_SWITCHES:
        if (ta->info.switches != tb->info.switches)
            r = (ta->info.switches < tb->info.switches) ? 1 : -1;
        break;
    case SORT_NAME:
        r = strcmp(ta->info.name, tb->info.name);
        break;
    default:
        break;
    }
    if (r == 0) r = strcmp(ta->info.name, tb->info.name);
    return g_sort_rev ? -r : r;
}

static char state_char(const sgx_task_info_t *t) {
    if (t->current) return 'R';
    if (t->suspended) return 'T';
    switch (t->state) {
    case SGX_TASK_READY:   return 'r';
    case SGX_TASK_BLOCKED: return 'B';
    case SGX_TASK_SLEEP:   return 'S';
    case SGX_TASK_DEAD:    return 'Z';
    default:               return '?';
    }
}

static void render_btop(WINDOW *w_cpu, WINDOW *w_mem, WINDOW *w_disk, WINDOW *w_proc,
                        const btop_state_t *st, int sel_idx, int scroll_top,
                        int rate_ms, bool paused) {
    int maxy = LINES;
    int maxx = COLS;

    // 1. ヘッダ (row 0)
    werase(stdscr);
    attrset(COLOR_PAIR(7) | A_BOLD);
    mvhline(0, 0, ' ', maxx);
    unsigned up = st->sys.uptime_s;
    unsigned uh = up / 3600u, um = (up / 60u) % 60u, us = up % 60u;
    if (st->temp_ok) {
        int t10 = st->temp_mc / 100;
        mvprintw(0, 1, "btop  sgnano RP2350B   up %02u:%02u:%02u   %d.%dC   %dms%s",
                 uh, um, us, t10 / 10, abs(t10 % 10), rate_ms, paused ? " [PAUSED]" : "");
    } else {
        mvprintw(0, 1, "btop  sgnano RP2350B   up %02u:%02u:%02u   %dms%s",
                 uh, um, us, rate_ms, paused ? " [PAUSED]" : "");
    }
    mvprintw(0, maxx - 16, "sort:%-5s %s", k_sort_names[g_sort_mode], g_sort_rev ? "ASC " : "DESC");
    attrset(A_NORMAL);

    // 2. CPU パネル（画面幅 maxx に合わせてグラフとゲージを動的拡張）
    int cpu_w = getmaxx(w_cpu);
    int stats_w = (cpu_w >= 100) ? 38 : 32;
    int stats_x = cpu_w - stats_w - 1;
    if (stats_x < 46) {
        stats_x = 46;
        stats_w = cpu_w - stats_x - 1;
    }
    int graph_avail = stats_x - 3; // 左マージン 1 + 中央隙間 2
    int g_cols = graph_avail / 2;
    if (g_cols > BTOP_HIST_LEN) g_cols = BTOP_HIST_LEN;
    if (g_cols < 8) g_cols = 8;
    int g1_x = 1 + g_cols + 2;
    int bar_w = stats_w - 11;
    if (bar_w < 6) bar_w = 6;

    werase(w_cpu);
    wattrset(w_cpu, COLOR_PAIR(5));
    sg_box_lines(w_cpu);
    wattrset(w_cpu, COLOR_PAIR(5) | A_BOLD);
    mvwaddstr(w_cpu, 0, 1, " CPU (Core0 & Core1) ");

    // 左半分: Core 0 (シアン) & Core 1 (緑) 並列履歴グラフ
    draw_spark_graph(w_cpu, 1, 1, 5, g_cols, st->hist_c0, st->hist_pos, st->hist_cnt, 5);
    draw_spark_graph(w_cpu, 1, g1_x, 5, g_cols, st->hist_c1, st->hist_pos, st->hist_cnt, 4);
    wattrset(w_cpu, COLOR_PAIR(5));
    mvwprintw(w_cpu, 6, 1, "%-*.*s", g_cols, g_cols, "Core0 history (cyan)");
    wattrset(w_cpu, COLOR_PAIR(4));
    mvwprintw(w_cpu, 6, g1_x, "%-*.*s", g_cols, g_cols, "Core1 history (green)");

    // 右半分: 数値 & ゲージ
    wattrset(w_cpu, A_NORMAL);
    mvwprintw(w_cpu, 1, stats_x, "C0:%3u.%u%%", st->core0_busy_x10 / 10u, st->core0_busy_x10 % 10u);
    draw_bar(w_cpu, 1, stats_x + 10, bar_w, st->core0_busy_x10);

    mvwprintw(w_cpu, 2, stats_x, "C1:%3u.%u%%", st->core1_busy_x10 / 10u, st->core1_busy_x10 % 10u);
    draw_bar(w_cpu, 2, stats_x + 10, bar_w, st->core1_busy_x10);

    mvwprintw(w_cpu, 3, stats_x, "FB:%3u.%u%%", st->wait_pct_x10 / 10u, st->wait_pct_x10 % 10u);
    draw_bar(w_cpu, 3, stats_x + 10, bar_w, st->wait_pct_x10);

    wattrset(w_cpu, COLOR_PAIR(2));
    mvwprintw(w_cpu, 4, stats_x, "Pairs : C0=%-4u C1=%-4u", st->core.pairs[0], st->core.pairs[1]);
    mvwprintw(w_cpu, 5, stats_x, "MaxUs : C0=%-4u C1=%-4u", st->core.pair_max_us[0], st->core.pair_max_us[1]);
    mvwprintw(w_cpu, 6, stats_x, "MinRdy: %-3u  USB:%u Pad:%u",
              st->core.min_ready, st->sys.usb_devices, st->sys.pads);
    wattrset(w_cpu, A_NORMAL);

    // 3. MEM パネル
    int mem_w = getmaxx(w_mem);
    int mem_bar_w = mem_w - 3;
    if (mem_bar_w < 10) mem_bar_w = 10;

    werase(w_mem);
    wattrset(w_mem, COLOR_PAIR(4));
    sg_box_lines(w_mem);
    wattrset(w_mem, COLOR_PAIR(4) | A_BOLD);
    mvwaddstr(w_mem, 0, 1, " MEMORY ");
    wattrset(w_mem, A_NORMAL);

    uint32_t sram_used = (st->mem.sram_total >= st->mem.sram_free)
                             ? (st->mem.sram_total - st->mem.sram_free) : 0u;
    uint32_t sram_pct = st->mem.sram_total ? (uint32_t)((uint64_t)sram_used * 1000ull / st->mem.sram_total) : 0u;
    uint32_t psram_used = (st->mem.psram_total >= st->mem.psram_free)
                              ? (st->mem.psram_total - st->mem.psram_free) : 0u;
    uint32_t psram_pct = st->mem.psram_total ? (uint32_t)((uint64_t)psram_used * 1000ull / st->mem.psram_total) : 0u;

    char b1[16], b2[16], b3[16];
    fmt_bytes(sram_used, b1, sizeof(b1));
    fmt_bytes(st->mem.sram_total, b2, sizeof(b2));
    mvwprintw(w_mem, 1, 1, "SRAM  %5s/%-5s %2u.%u%%", b1, b2, sram_pct / 10u, sram_pct % 10u);
    draw_bar(w_mem, 2, 1, mem_bar_w, sram_pct);
    fmt_bytes(st->mem.sram_largest, b1, sizeof(b1));
    fmt_bytes(st->mem.app_sram_bytes, b2, sizeof(b2));
    wattrset(w_mem, COLOR_PAIR(8));
    mvwprintw(w_mem, 3, 1, " max:%-6s app:%-6s", b1, b2);

    wattrset(w_mem, A_NORMAL);
    fmt_bytes(psram_used, b1, sizeof(b1));
    fmt_bytes(st->mem.psram_total, b2, sizeof(b2));
    mvwprintw(w_mem, 4, 1, "PSRAM %5s/%-5s %2u.%u%%", b1, b2, psram_pct / 10u, psram_pct % 10u);
    draw_bar(w_mem, 5, 1, mem_bar_w, psram_pct);
    fmt_bytes(st->mem.psram_largest, b1, sizeof(b1));
    fmt_bytes(st->mem.app_psram_bytes, b2, sizeof(b2));
    wattrset(w_mem, COLOR_PAIR(8));
    mvwprintw(w_mem, 6, 1, " max:%-6s app:%-6s", b1, b2);

    if (st->mem.shell_heap_total > 0u && getmaxy(w_mem) >= 9) {
        uint32_t sh_used = st->mem.shell_heap_total - st->mem.shell_heap_free;
        fmt_bytes(sh_used, b1, sizeof(b1));
        fmt_bytes(st->mem.shell_heap_total, b2, sizeof(b2));
        snprintf(b3, sizeof(b3), "%u", st->mem.shell_backlog_lines);
        mvwprintw(w_mem, 7, 1, " sgsh %s/%s log:%s", b1, b2, b3);
    }
    wattrset(w_mem, A_NORMAL);

    // 4. DISK パネル
    int disk_w = getmaxx(w_disk);
    int disk_bar_w = disk_w - 27;
    if (disk_bar_w < 8) disk_bar_w = 8;

    werase(w_disk);
    wattrset(w_disk, COLOR_PAIR(6));
    sg_box_lines(w_disk);
    wattrset(w_disk, COLOR_PAIR(6) | A_BOLD);
    mvwaddstr(w_disk, 0, 1, " DISKS ");
    wattrset(w_disk, A_NORMAL);

    int max_d = getmaxy(w_disk) - 2;
    if (st->n_drives == 0) {
        wattrset(w_disk, COLOR_PAIR(8));
        mvwaddstr(w_disk, 2, 2, "(no drives)");
    } else {
        for (unsigned i = 0; i < st->n_drives && (int)i < max_d; i++) {
            const sgx_drive_stat_t *d = &st->drives[i];
            uint64_t used = (d->total_bytes >= d->free_bytes) ? (d->total_bytes - d->free_bytes) : 0ull;
            uint32_t pct = d->total_bytes ? (uint32_t)(used * 1000ull / d->total_bytes) : 0u;
            fmt_bytes(d->free_bytes, b1, sizeof(b1));
            wattrset(w_disk, COLOR_PAIR(6) | A_BOLD);
            mvwprintw(w_disk, 1 + (int)i, 1, "%c:", d->letter);
            wattrset(w_disk, A_NORMAL);
            mvwprintw(w_disk, 1 + (int)i, 4, "%-5.5s", d->fs_name[0] ? d->fs_name : "FS");
            draw_bar(w_disk, 1 + (int)i, 10, disk_bar_w, pct);
            mvwprintw(w_disk, 1 + (int)i, 11 + disk_bar_w, "%2u%% %6s free", pct / 10u, b1);
        }
    }
    wattrset(w_disk, A_NORMAL);

    // 5. PROC パネル
    int proc_w = getmaxx(w_proc);
    werase(w_proc);
    wattrset(w_proc, COLOR_PAIR(3));
    sg_box_lines(w_proc);
    wattrset(w_proc, COLOR_PAIR(3) | A_BOLD);
    mvwprintw(w_proc, 0, 1, " TASKS (%u) ", st->n_tasks);

    wattrset(w_proc, COLOR_PAIR(1) | A_UNDERLINE);
    mvwhline(w_proc, 1, 1, ' ', proc_w - 2);
    mvwprintw(w_proc, 1, 1, "CORE NAME             ST PRIO   STACK FREE/SIZE     CPU%%      SWITCHES");
    wattrset(w_proc, A_NORMAL);

    int list_h = getmaxy(w_proc) - 3;
    if (list_h < 1) list_h = 1;
    for (int row = 0; row < list_h; row++) {
        int idx = scroll_top + row;
        if (idx >= (int)st->n_tasks) break;
        const btop_task_row_t *tr = &st->tasks[idx];
        const sgx_task_info_t *t = &tr->info;
        bool is_sel = (idx == sel_idx);
        if (is_sel) {
            wattrset(w_proc, COLOR_PAIR(1) | A_REVERSE);
            mvwhline(w_proc, 2 + row, 1, ' ', proc_w - 2);
        } else if (t->current) {
            wattrset(w_proc, COLOR_PAIR(4) | A_BOLD);
        } else if (t->stack_size > 0u && t->stack_unused < 512u) {
            wattrset(w_proc, COLOR_PAIR(3) | A_BOLD);
        } else {
            wattrset(w_proc, A_NORMAL);
        }
        mvwprintw(w_proc, 2 + row, 1, " C%u  %-16.16s  %c %2u/%-2u  %6u / %-6u  %3u.%u%%  %10u",
                  t->core, t->name, state_char(t), t->prio, t->base_prio,
                  t->stack_unused, t->stack_size,
                  tr->cpu_pct_x10 / 10u, tr->cpu_pct_x10 % 10u,
                  t->switches);
    }
    wattrset(w_proc, A_NORMAL);

    // 6. フッタ (row LINES-1)
    attrset(COLOR_PAIR(7) | A_REVERSE);
    mvhline(maxy - 1, 0, ' ', maxx);
    mvaddstr(maxy - 1, 1, "[Up/Dn]Sel  [s]Sort  [r]Rev  [+/-]Rate  [p]Pause  [Mouse/Pad]  [q/ESC]Quit");
    attrset(A_NORMAL);

    wnoutrefresh(stdscr);
    wnoutrefresh(w_cpu);
    wnoutrefresh(w_mem);
    wnoutrefresh(w_disk);
    wnoutrefresh(w_proc);
    doupdate();
}

static void init_colors_btop(void) {
    if (!has_colors()) return;
    start_color();
    init_pair(1, COLOR_CYAN, COLOR_BLACK);
    init_pair(2, COLOR_WHITE, COLOR_BLACK);
    init_pair(3, COLOR_RED, COLOR_BLACK);
    init_pair(4, COLOR_GREEN, COLOR_BLACK);
    init_pair(5, COLOR_CYAN, COLOR_BLACK);
    init_pair(6, COLOR_YELLOW, COLOR_BLACK);
    init_pair(7, COLOR_WHITE, COLOR_BLUE);
    init_pair(8, COLOR_WHITE, COLOR_BLACK);
}

static int run_btop(bool selftest) {
    if (!initscr()) return 1;
    cbreak();
    noecho();
    keypad(stdscr, true);
    curs_set(0);
    mousemask(ALL_MOUSE_EVENTS, NULL);
    sg_pad_enable(true);
    init_colors_btop();

    int maxy = LINES;
    int maxx = COLS;
    if (maxx < 80) maxx = 80;
    int cpu_h = 8;
    int mid_h = (maxy >= 32) ? 9 : ((maxy >= 28) ? 8 : 7);
    int proc_y = 1 + cpu_h + mid_h;
    int proc_h = maxy - 1 - proc_y;
    if (proc_h < 5) proc_h = 5;

    int mem_w = maxx / 2;
    WINDOW *w_cpu  = newwin(cpu_h, maxx, 1, 0);
    WINDOW *w_mem  = newwin(mid_h, mem_w, 1 + cpu_h, 0);
    WINDOW *w_disk = newwin(mid_h, maxx - mem_w, 1 + cpu_h, mem_w);
    WINDOW *w_proc = newwin(proc_h, maxx, proc_y, 0);
    if (!w_cpu || !w_mem || !w_disk || !w_proc) {
        if (w_cpu) delwin(w_cpu);
        if (w_mem) delwin(w_mem);
        if (w_disk) delwin(w_disk);
        if (w_proc) delwin(w_proc);
        endwin();
        return 2;
    }

    btop_state_t *st = (btop_state_t *)calloc(1, sizeof(btop_state_t));
    if (!st) {
        delwin(w_cpu); delwin(w_mem); delwin(w_disk); delwin(w_proc);
        endwin();
        return 3;
    }

    int sel_idx = 0;
    int scroll_top = 0;
    int rate_ms = 500;
    bool paused = false;

    if (selftest) {
        sample_system(st);
        napms(50);
        sample_system(st);
        if (st->n_tasks > 1u) {
            qsort(st->tasks, st->n_tasks, sizeof(st->tasks[0]), cmp_task_row);
        }
        render_btop(w_cpu, w_mem, w_disk, w_proc, st, sel_idx, scroll_top, rate_ms, paused);
        napms(200);
        free(st);
        delwin(w_cpu); delwin(w_mem); delwin(w_disk); delwin(w_proc);
        endwin();
        fputs("btop: selftest OK\n", stdout);
        fflush(stdout);
        return 0;
    }

    sample_system(st);
    for (;;) {
        if (!paused) {
            sample_system(st);
        }
        if (st->n_tasks > 1u) {
            qsort(st->tasks, st->n_tasks, sizeof(st->tasks[0]), cmp_task_row);
        }
        int list_h = getmaxy(w_proc) - 3;
        if (list_h < 1) list_h = 1;
        if (sel_idx >= (int)st->n_tasks) sel_idx = (int)st->n_tasks - 1;
        if (sel_idx < 0) sel_idx = 0;
        if (sel_idx < scroll_top) scroll_top = sel_idx;
        if (sel_idx >= scroll_top + list_h) scroll_top = sel_idx - list_h + 1;
        if (scroll_top < 0) scroll_top = 0;

        render_btop(w_cpu, w_mem, w_disk, w_proc, st, sel_idx, scroll_top, rate_ms, paused);

        wtimeout(stdscr, rate_ms);
        int ch = wgetch(stdscr);
        if (ch == ERR) {
#ifndef BTOP_HOST_TEST
            if (sgx && sgx->stop_requested && sgx->stop_requested()) break;
#endif
            continue;
        }
        if (ch == 'q' || ch == 'Q' || ch == 27 || ch == KEY_PAD_B) break;
        if (ch == KEY_UP || ch == 'k' || ch == KEY_PAD_UP) {
            if (sel_idx > 0) sel_idx--;
        } else if (ch == KEY_DOWN || ch == 'j' || ch == KEY_PAD_DOWN) {
            if (sel_idx + 1 < (int)st->n_tasks) sel_idx++;
        } else if (ch == KEY_PPAGE) {
            sel_idx -= list_h;
            if (sel_idx < 0) sel_idx = 0;
        } else if (ch == KEY_NPAGE) {
            sel_idx += list_h;
            if (sel_idx >= (int)st->n_tasks) sel_idx = (int)st->n_tasks - 1;
        } else if (ch == 's' || ch == 'S' || ch == KEY_PAD_X) {
            g_sort_mode = (g_sort_mode + 1) % SORT_COUNT;
        } else if (ch == 'r' || ch == 'R' || ch == KEY_PAD_Y) {
            g_sort_rev = !g_sort_rev;
        } else if (ch == 'p' || ch == 'P' || ch == ' ' || ch == KEY_PAD_START) {
            paused = !paused;
        } else if (ch == '+' || ch == '=') {
            if (rate_ms > 200) rate_ms -= 100;
        } else if (ch == '-' || ch == '_') {
            if (rate_ms < 2000) rate_ms += 100;
        } else if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) == OK) {
                if (ev.bstate & BUTTON4_PRESSED) {
                    if (sel_idx > 0) sel_idx--;
                } else if (ev.bstate & BUTTON5_PRESSED) {
                    if (sel_idx + 1 < (int)st->n_tasks) sel_idx++;
                } else if ((ev.bstate & BUTTON1_PRESSED) &&
                           ev.y >= proc_y + 2 && ev.y < proc_y + 2 + list_h) {
                    int idx = scroll_top + (ev.y - (proc_y + 2));
                    if (idx < (int)st->n_tasks) sel_idx = idx;
                }
            }
        }
    }

    free(st);
    delwin(w_cpu); delwin(w_mem); delwin(w_disk); delwin(w_proc);
    endwin();
    return 0;
}

#ifndef BTOP_HOST_TEST
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    bool selftest = false;
    for (int i = 1; i < argc; i++) {
        if (argv[i] && strcmp(argv[i], "--selftest") == 0) selftest = true;
    }
    return run_btop(selftest);
}
#endif
