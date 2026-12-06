// 起動バナーと毎秒の報告（2026-10-02 のリファクタリングで main.c から移した）
#include "app/app.h"

#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"
#include "video/vga.h"
#include "video/timing.h"
#include "video/render.h"
#include "core0/c0task.h"
#include "video/video.h"
#include "video/font.h"
#include "video/text.h"
#include "video/lowres.h"
#include "video/lrdemo.h"
#include "psram/psram.h"
#include "audio/audio.h"
#include "audio/sndmgr.h"
#include "input/usbkbd.h"
#include "input/usbmouse.h"
#include "input/usbpad.h"

// WATCHDOG_REASON: bit0=TIMER（時限切れ＝アプリのループが止まった）、
// bit1=FORCE（意図的な再起動。OpenOCD の reset もこちらを使う）。
// 起動直後に読んで覚えておき、バナーでも出す（コンソールを後からつないでも分かるように）。
static uint32_t boot_reason;
static uint32_t boot_crumb[4]; // 止まった場所の印（crumb.h）
void app_boot_reason_capture(void) {
    boot_reason = watchdog_hw->reason;
    for (unsigned i = 0; (i < 4); (i++)) {
        boot_crumb[i] = watchdog_hw->scratch[i];
        watchdog_hw->scratch[i] = 0;
    }
}
// 止まった場所の印（crumb.h）。ウォッチドッグで再起動したときだけ意味がある
void app_boot_crumb_print(void) {
    if ((!(boot_reason & WATCHDOG_REASON_TIMER_BITS)))
        return;
    printf(
        "[boot] the stopped boot was at: loop stage %lu, usb stage 0x%02lx, usb call 0x%02lx (#%lu), loop count %lu\n",
        (unsigned long)boot_crumb[0], (unsigned long)boot_crumb[1],
        (unsigned long)(boot_crumb[2] & 0xFFu),
        (unsigned long)(boot_crumb[2] >> 8), (unsigned long)boot_crumb[3]);
}
const char *app_boot_reason_text(void) {
    if ((boot_reason & WATCHDOG_REASON_TIMER_BITS))
        return "  (previous boot was ended by the WATCHDOG timeout)";
    if ((boot_reason & WATCHDOG_REASON_FORCE_BITS))
        return "  (restarted by a watchdog force / debugger reset)";
    return "";
}

void app_banner(void) {
    printf("\n=== sgnano: analog RGB 640x480, 2-core pair render ===\n");
    vga_print_info();
    // タイミング記述子（T3）。表を検査して出し、いま使う行が本当に載るかを確かめる
    vga_timing_print_table();
    {
        const vga_timing_t *tm = vga_timing_current();
        vga_timing_print(tm);
        const char *e = vga_timing_check_pio(tm);
        if (e)
            printf("[tm] ERROR: %s\n", e);
        e = vga_timing_check_render(tm);
        if (e)
            printf("[tm] ERROR: %s\n", e);
        if (((!vga_timing_check_pio(tm)) && (!vga_timing_check_render(tm))))
            printf(
                "[tm] the descriptor matches the PIO program and render.c\n");
        // フレームの tick（T4）。アプリは「毎秒いくつ」で書き、ここから1フレームぶんへ直す
        printf(
            "[tm] freq state = %s, frame %u us (%u.%03u Hz), "
            "60/sec advances %u.%03u per frame\n",
            vga_timing_freq_name(vga_timing_freq()),
            (unsigned)video_frame_period_us(),
            (unsigned)(video_frame_hz_q16() >> 16),
            (unsigned)(((video_frame_hz_q16() & 0xFFFFu) * 1000u) >> 16),
            (unsigned)(video_per_second_q16(60) >> 16),
            (unsigned)(((video_per_second_q16(60) & 0xFFFFu) * 1000u) >> 16));
    }
    font_print_info();
    text_print_info();
    // キーボードの状態はここでは出さない。USB の列挙は起動から1秒ほどかかるので、
    // バナーの時点では必ず「no keyboard」になってしまい、失敗と誤解する（実際そうした）。
    // 着脱は tuh_mount_cb / tuh_umount_cb が出すし、いつでも U キーで見られる。
#if SGNANO_AUDIO_ENABLE
    audio_print_info();
#endif
    // 【2026-10-17】テスト用アプリのキーの案内は外した（テスト用アプリを外したので。ソースは src/app/keys.c などに残してある）
    printf("[sys] clk_peri     : %.3f MHz\n", (clock_get_hz(clk_peri) / 1e6));
#if LIB_PICO_STDIO_UART
    printf("[sys] console      : UART%d TX=GP%d RX=GP%d @%d baud\n",
           PICO_DEFAULT_UART, PICO_DEFAULT_UART_TX_PIN,
           PICO_DEFAULT_UART_RX_PIN, PICO_DEFAULT_UART_BAUD_RATE);
#endif
#if LIB_PICO_STDIO_USB
    printf("[sys] console      : USB-CDC\n");
#endif
    printf("[sys] watchdog    : %u ms%s\n", (unsigned)SGNANO_WATCHDOG_MS,
           app_boot_reason_text());
    printf("[psram] qmi clkdiv=%u rxdelay=%u (%.1f MHz)\n",
           (unsigned)psram_clkdiv(), (unsigned)psram_rxdelay(),
           ((clock_get_hz(clk_sys) / 1e6) / psram_clkdiv()));
}

// ---- 毎秒の報告 ----
// ライン数は**記述子の v_total** で数える（T4）。固定値だと周波数を変えた途端にずれる
static uint64_t t_prev;
static uint32_t lines_prev;

static bool rep_first =
    true; // 次の報告は差の起点を取り直す（2026-12-04、監査・低: 初めの 1 秒に起動からの累計が混ざった）
void app_report_start(void) {
    rep_first = true;
    t_prev = time_us_64();
    lines_prev =
        (((vga_frame_count * vga_timing_v_total(vga_timing_current())) +
          vga_line_index));
}

// USB HID の様子（マウスが止まる件の追跡用）とパッドごとの状態
static void report_hid(void) {
    const usbmouse_state_t *ms = usbmouse_state();
    printf(
        "[run] hid: kbd_reports=%u mouse=%s reports=%u x=%ld y=%ld wheel=%ld btn=%02x rearm=%u/%u ctrl=%d ok=%u fail=%u\n",
        (unsigned)usbkbd_reports, (ms->connected ? "ok" : "--"),
        (unsigned)ms->reports, (long)ms->x, (long)ms->y, (long)ms->wheel,
        (unsigned)ms->buttons, (unsigned)usbkbd_hid_rearm,
        (unsigned)usbkbd_hid_rearm_fail, (int)ms->poll_ctrl,
        (unsigned)ms->poll_ok, (unsigned)ms->poll_fail);
    for (unsigned k = 0; (k < USBPAD_MAX); (k++)) {
        const usbpad_t *pk = usbpad_get(k);
        if (((!pk) || (!pk->connected)))
            continue;
        printf("[run] pad%u: %04X:%04X addr=%u reports=%u btn=%08lx hat=%u"
               " X=%+4d Y=%+4d Z=%+4d Rz=%+4d\n",
               k, pk->vid, pk->pid, pk->daddr, (unsigned)pk->reports,
               (unsigned long)pk->buttons, pk->hat, pk->axis[0], pk->axis[1],
               pk->axis[2], pk->axis[3]);
    }
}

// 【2026-11-05】毎秒の詳細出力を減らす。
// 実測（m640.sgx、RGB555）: いまの 4〜5 行の [run] を出していると fifo_stall が 6 秒で 46、
// 出力を止めると 8 だった。1 秒ごとの printf（USB-CDC の待ち）が次のフレームの開始を遅らせ、
// 画面に 1 秒ごとのグリッチが出ていた。
// 既定は何も出さない（異常時だけ [vga] state と [audio] を出す）。診断時は
// `REPORT ON`（app_report_fast）で毎秒の詳細に戻す。表示の取得を妨げないため。
static bool report_fast;
void app_report_fast(bool on) {
    report_fast = on;
}

typedef struct {
    double idle_pct;
    double busy_pct;
    double sub_pct;
    uint32_t idle_us;
    uint32_t busy_us;
    uint32_t sub_us;
    uint32_t pair_max0;
    uint32_t pair_max1;
    double wait_pct; // ペアの中で FB の取得を待った割合（2026-12-04）
    uint32_t wait_us;
    uint32_t draw_max0; // 描く時間の最大（FB の取得の待ちを除く。2026-12-04）
    uint32_t draw_max1;
    uint32_t pa0;
    uint32_t pa1;
    uint32_t min_ready;
    char mode[16];
} app_core0_stat_t;

static app_core0_stat_t last_c0_stat = {.idle_pct = 0.0, .mode = "INIT"};

void app_core0_stat_line(char *buf, size_t cap) {
    snprintf(
        buf, cap,
        "@SG\tCORESTAT\tidle_pct=%.1f\tbusy_pct=%.1f\tsub_pct=%.1f\tidle_us=%lu\tbusy_us=%lu\tsub_us=%lu\tpair_max=%u\tpairs0=%lu\tpairs1=%lu\tmin_ready=%u\tmode=%s\tdraw_max=%u/%u\twait_pct=%.1f\twait_us=%lu",
        last_c0_stat.idle_pct, last_c0_stat.busy_pct, last_c0_stat.sub_pct,
        (unsigned long)last_c0_stat.idle_us,
        (unsigned long)last_c0_stat.busy_us, (unsigned long)last_c0_stat.sub_us,
        (unsigned)last_c0_stat.pair_max0, (unsigned long)last_c0_stat.pa0,
        (unsigned long)last_c0_stat.pa1, (unsigned)last_c0_stat.min_ready,
        (last_c0_stat.mode[0] ? last_c0_stat.mode : "NONE"),
        (unsigned)last_c0_stat.draw_max0, (unsigned)last_c0_stat.draw_max1,
        last_c0_stat.wait_pct, (unsigned long)last_c0_stat.wait_us);
}

void app_counts_line(char *buf, size_t cap) {
    snprintf(
        buf, cap,
        "@SG\tCOUNTS\tunderrun=%lu fifo_stall=%lu recover=%lu late_lines=%lu min_ready=%u",
        (unsigned long)vga_underrun_count, (unsigned long)vga_fifo_stall_count,
        (unsigned long)vga_recover_count,
        (unsigned long)(render_late_lines[0] + render_late_lines[1]),
        (unsigned)vga_min_ready);
}

void app_core_stat_get(app_core_stat_t *out) {
    if ((!out))
        return;
    out->idle_pct_x10 = (uint32_t)((last_c0_stat.idle_pct * 10.0) + 0.5);
    out->busy_pct_x10 = (uint32_t)((last_c0_stat.busy_pct * 10.0) + 0.5);
    out->idle_us = last_c0_stat.idle_us;
    out->busy_us = last_c0_stat.busy_us;
    // 【2026-12-04】core_stat の pair_max は描く時間の最大（取得の待ちを除く。
    // 稼働率と揃える）。待ちを含むペアの時間は video_info の pair_max
    out->pair_max_us[0] = last_c0_stat.draw_max0;
    out->pair_max_us[1] = last_c0_stat.draw_max1;
    out->pairs[0] = last_c0_stat.pa0;
    out->pairs[1] = last_c0_stat.pa1;
    out->min_ready = last_c0_stat.min_ready;
}

void app_core_stat_wait(uint32_t *wait_pct_x10, uint32_t *wait_us) {
    if (wait_pct_x10)
        *wait_pct_x10 = (uint32_t)((last_c0_stat.wait_pct * 10.0) + 0.5);
    if (wait_us)
        *wait_us = last_c0_stat.wait_us;
}
void app_core_stat_sub(uint32_t *sub_pct_x10, uint32_t *sub_us) {
    if (sub_pct_x10)
        *sub_pct_x10 = (uint32_t)((last_c0_stat.sub_pct * 10.0) + 0.5);
    if (sub_us)
        *sub_us = last_c0_stat.sub_us;
}

void app_report(uint64_t now, uint32_t loop_max_us, uint32_t app_us_max) {
    const bool fast = report_fast;
    const uint16_t vt = vga_timing_v_total(vga_timing_current());
    uint32_t lines = (((vga_frame_count * vt) + vga_line_index));
    double sec = (((now - t_prev) / 1e6));
    uint32_t lm0 = lr_max_us[0], lm1 = lr_max_us[1];
    lr_max_us[0] = ((lr_max_us[1] = 0));
    uint32_t om =
        (((lr_obj_line_max[0] > lr_obj_line_max[1]) ? lr_obj_line_max[0]
                                                    : lr_obj_line_max[1]));
    lr_obj_line_max[0] = ((lr_obj_line_max[1] = 0));
    uint32_t oe = ((lr_obj_range_err[0] + lr_obj_range_err[1]));
    uint32_t ti = lr_t_init[0], tb = lr_t_bg[0], to = lr_t_obj[0],
             tv = lr_t_out[0];
    for (unsigned k = 0; (k < 2); (k++)) {
        if ((lr_t_init[k] > ti))
            ti = lr_t_init[k];
        if ((lr_t_bg[k] > tb))
            tb = lr_t_bg[k];
        if ((lr_t_obj[k] > to))
            to = lr_t_obj[k];
        if ((lr_t_out[k] > tv))
            tv = lr_t_out[k];
        lr_t_init[k] = ((lr_t_bg[k] = ((lr_t_obj[k] = ((lr_t_out[k] = 0))))));
    }
    uint32_t pm0 =
        render_pair_max_us[0]; // 直近1秒間の最大値（読み出し後にリセット）
    uint32_t pm1 = render_pair_max_us[1];
    render_pair_max_us[0] = ((render_pair_max_us[1] = 0));
    const uint32_t dm0 = render_draw_max_us[0], dm1 = render_draw_max_us[1];
    render_draw_max_us[0] = ((render_draw_max_us[1] = 0));
    uint32_t min_ready =
        vga_min_ready; // 直近1秒間の最小値（読み出し後にリセット）
    vga_min_ready = 0xFFFF;
    uint32_t dmin = video_done_line_min, dmax = video_done_line_max,
             smax = video_start_line_max;
    video_done_line_min = 0xFFFFFFFFu;
    video_done_line_max = 0;
    video_start_line_max = 0;
    vga_mode_t vm = vga_get_mode();
    // ワーカーごとのこの 1 秒に描いたペア（2026-10-16、ペアの取り合い。重いと両方が取り、軽いと片方がほとんど取る）と、書かずに捨てたライン
    static uint32_t pairs_prev[RENDER_WORKERS];
    static uint32_t c0_idle_prev, c0_busy_prev, c0_sub_prev, c0_wait_prev;
    if (rep_first) { // 起点をいまに合わせる（この回の差は 0 から）
        rep_first = false;
        pairs_prev[0] = render_core_pairs[0];
        pairs_prev[1] = render_core_pairs[1];
        c0_idle_prev = render_core0_idle_us;
        c0_busy_prev = render_draw_sum_us[0];
        c0_sub_prev = c0task_total_run_us;
        c0_wait_prev = render_pair_wait_sum_us[0];
    }
    const uint32_t pa0 = ((render_core_pairs[0] - pairs_prev[0])),
                   pa1 = ((render_core_pairs[1] - pairs_prev[1]));
    pairs_prev[0] = render_core_pairs[0];
    pairs_prev[1] = render_core_pairs[1];

    // core0 の余裕度（WFE待機時間）・描画稼働時間・サブタスク稼働時間・取得の待ち。
    // 【2026-12-04】稼働は描く時間だけ（ペアの中で FB の取得を待った時間は wait に分ける。
    // FB のあるモードでは帰線の間に約 8 ライン待つので、含めると稼働が 90% に見えた）
    const uint32_t c0_idle_now = render_core0_idle_us;
    const uint32_t c0_busy_now = render_draw_sum_us[0];
    const uint32_t c0_sub_now = c0task_total_run_us;
    const uint32_t c0_wait_now = render_pair_wait_sum_us[0];
    const uint32_t c0_idle_delta = ((c0_idle_now - c0_idle_prev));
    const uint32_t c0_busy_delta = ((c0_busy_now - c0_busy_prev));
    const uint32_t c0_sub_delta = ((c0_sub_now - c0_sub_prev));
    const uint32_t c0_wait_delta = ((c0_wait_now - c0_wait_prev));
    c0_idle_prev = c0_idle_now;
    c0_busy_prev = c0_busy_now;
    c0_sub_prev = c0_sub_now;
    c0_wait_prev = c0_wait_now;

    const double dt_us = (((sec > 0.0) ? (sec * 1e6) : 1e6));
    double c0_idle_pct = ((((double)c0_idle_delta * 100.0) / dt_us));
    double c0_busy_pct = ((((double)c0_busy_delta * 100.0) / dt_us));
    double c0_sub_pct = ((((double)c0_sub_delta * 100.0) / dt_us));
    double c0_wait_pct = ((((double)c0_wait_delta * 100.0) / dt_us));
    if ((c0_wait_pct > 100.0))
        c0_wait_pct = 100.0;
    if ((c0_idle_pct > 100.0))
        c0_idle_pct = 100.0;
    if ((c0_busy_pct > 100.0))
        c0_busy_pct = 100.0;
    if ((c0_sub_pct > 100.0))
        c0_sub_pct = 100.0;

    last_c0_stat.idle_pct = c0_idle_pct;
    last_c0_stat.busy_pct = c0_busy_pct;
    last_c0_stat.sub_pct = c0_sub_pct;
    last_c0_stat.idle_us = c0_idle_delta;
    last_c0_stat.busy_us = c0_busy_delta;
    last_c0_stat.sub_us = c0_sub_delta;
    last_c0_stat.wait_pct = c0_wait_pct;
    last_c0_stat.wait_us = c0_wait_delta;
    last_c0_stat.pair_max0 = pm0;
    last_c0_stat.pair_max1 = pm1;
    last_c0_stat.draw_max0 = dm0;
    last_c0_stat.draw_max1 = dm1;
    last_c0_stat.pa0 = pa0;
    last_c0_stat.pa1 = pa1;
    last_c0_stat.min_ready = min_ready;
    snprintf(last_c0_stat.mode, sizeof last_c0_stat.mode, "%s",
             vga_mode_name(vm));

    if (fast) {
        printf(
            "[run] %s: %.3f kHz line, %.3f Hz frame (frames=%u) c0_margin=%.1f%%(idle=%.1f%%,busy=%.1f%%,sub=%.1f%%,wait=%.1f%%) underrun=%u fifo_stall=%u min_ready=%u "
            "pair_max=%u/%uus draw_max=%u/%uus pairs=%u/%u late_lines=%u late_start=%u late_render=%u/%u/%u/%u done=%u-%u start=%u timeout=%u/%u/%u recover=%u\n",
            vga_mode_name(vm), (((lines - lines_prev) / sec) / 1e3),
            (((lines - lines_prev) / (double)vt) / sec),
            (unsigned)vga_frame_count, c0_idle_pct, c0_idle_pct, c0_busy_pct,
            c0_sub_pct, c0_wait_pct, (unsigned)vga_underrun_count,
            (unsigned)vga_fifo_stall_count, (unsigned)min_ready, (unsigned)pm0,
            (unsigned)pm1, (unsigned)dm0, (unsigned)dm1, (unsigned)pa0,
            (unsigned)pa1,
            (unsigned)(render_late_lines[0] + render_late_lines[1]),
            (unsigned)video_late_start, (unsigned)video_late_render,
            (unsigned)video_carried_start, (unsigned)video_skipped_frames,
            (unsigned)video_late_frame_starts,
            (unsigned)((dmin == 0xFFFFFFFFu) ? 0 : dmin), (unsigned)dmax,
            (unsigned)smax, (unsigned)render_timeout[0],
            (unsigned)render_timeout[1], (unsigned)video_wait_timeout,
            (unsigned)vga_recover_count);
        { // late_render が増えたら、そのときのコアの遅れを1行（2026-10-09）
            static uint32_t last_lr;
            if ((video_late_render != last_lr)) {
                last_lr = video_late_render;
                printf(
                    "[run] last late_render: display abs %lu, core0 next %+ld, core1 next %+ld lines\n",
                    (unsigned long)video_late_snap[0],
                    (long)(int32_t)(video_late_snap[1] - video_late_snap[0]),
                    (long)(int32_t)(video_late_snap[2] - video_late_snap[0]));
            }
        }
        printf(
            "[run] app time max=%uus, loop max=%uus, tuh_task max=%uus, glyph refresh max=%uus (%u cells last frame), lr_max=%u/%uus, "
            "obj_line_max=%u/line obj_range_err=%u\n",
            (unsigned)app_us_max, (unsigned)loop_max_us,
            (unsigned)usbkbd_task_max_us, (unsigned)video_refresh_max_us,
            (unsigned)video_refresh_cells, (unsigned)lm0, (unsigned)lm1,
            (unsigned)om, (unsigned)oe);
        report_hid();
        printf("[run] lr breakdown (max us): init=%u bg=%u obj=%u out=%u\n",
               (unsigned)ti, (unsigned)tb, (unsigned)to, (unsigned)tv);
    }
    video_refresh_max_us = 0;
    { // 音声の切り分け（2026-11-03）: 1 秒あたりの切り替えと PIO FIFO の枯渇。
        // 異常（dsum/dto/dq）は既定でも毎秒出す。正常時は REPORT ON のときだけ。
        static uint32_t aud_t_prev, aud_sw_prev, aud_q_prev, aud_to_prev,
            aud_f_prev[AUDIO_MAX_VOICES];
        const uint32_t dt = ((snd_ticks - aud_t_prev)),
                       dsw = ((snd_switches - aud_sw_prev)),
                       dq = ((snd_queue_full - aud_q_prev));
        const uint32_t dto = ((audio_switch_timeouts - aud_to_prev));
        uint32_t df[AUDIO_MAX_VOICES], dsum = 0;
        for (unsigned v = 0; (v < AUDIO_MAX_VOICES); (v++)) {
            df[v] = ((audio_fifo_stalls[v] - aud_f_prev[v]));
            aud_f_prev[v] += df[v];
            dsum += df[v];
        }
        aud_t_prev = snd_ticks;
        aud_sw_prev = snd_switches;
        aud_q_prev = snd_queue_full;
        aud_to_prev = audio_switch_timeouts;
        const uint32_t amax = audio_abort_us_max;
        audio_abort_us_max = 0;
        if ((((dsum || dto) || dq) || fast))
            printf(
                "[audio] ticks=%lu switches=%lu queue_full=%lu timeouts=%lu abort_max=%luus fifo_stall=%lu/%lu/%lu/%lu/%lu/%lu"
                " retry=%lu skip=%lu\n", // 切り替えのやり直し・見送り（起動からの累計、2026-11-07）
                (unsigned long)dt, (unsigned long)dsw, (unsigned long)dq,
                (unsigned long)dto, (unsigned long)amax, (unsigned long)df[0],
                (unsigned long)df[1], (unsigned long)df[2],
                (unsigned long)df[3], (unsigned long)df[4],
                (unsigned long)df[5], (unsigned long)audio_switch_retries,
                (unsigned long)audio_switch_skipped);
    }

    // 詳細は本当に異常なときだけ出す。fifo_stall は RGB555 の表示中に少しずつ増えるので、
    // これを毎秒のきっかけにすると、状態の出力（10ms ほど）自体が表示の取得を妨げて
    // fifo_stall を増やし、毎秒のグリッチが止まらなくなる（2026-11-04）。
    // 1 秒ごとの数字は上の [run] の行に出ている。ここは復帰（recover）か、まとまった取りこぼしだけ。
    static uint32_t prev_under, prev_rec, prev_dump_ms;
    static uint32_t stall_seen;
    const uint32_t now_ms = to_ms_since_boot(get_absolute_time());
    const uint32_t under_delta = ((vga_underrun_count - prev_under));
    const uint32_t stall_delta = ((vga_fifo_stall_count - stall_seen));
    stall_seen = vga_fifo_stall_count;
    const bool dump =
        ((((vga_recover_count != prev_rec) || (under_delta >= 100u)) ||
          (stall_delta >= 2000u)));
    if ((dump && ((prev_dump_ms == 0) || ((now_ms - prev_dump_ms) >= 2000u)))) {
        vga_print_state();
        prev_dump_ms = now_ms;
    }
    prev_under = vga_underrun_count;
    prev_rec = vga_recover_count;
    t_prev = now;
    lines_prev = lines;
}
