// 映像タイミングの記述子表と、そこから PIO の分周・DMA のライン表・アプリ時間の窓を作る。
// 表はフラッシュ（__in_flash）に置く。熱い経路（描画・ライン割り込み）は
// render_start() / display_start() が写した値だけを使い、この表を直接読まない
// （check_sram_funcs.py が「フラッシュを指す定数」を禁じているため）。
// 数値の根拠と T3 / T6 の経緯は docs/notes/video.md。
#include "video/timing.h"
#include "video/vga.h"
#include "video/vga_pio_gen.h"

#include <stdio.h>
#include "hardware/clocks.h"

// ホスト試験（scripts/test_timing.py / test_pio_gen.py）にはフラッシュの区別が無いので、何もしない定義にする。
// 【2026-10-03】C7 でタイミング表に __in_flash を付けたとき、これが無くてホスト試験がコンパイルできなくなっていた
#ifndef __in_flash
#define __in_flash(group)
#endif

// ============================ 表 ============================
//
// 数値の出どころ:
//   31kHz … 現行の実装そのまま（実測 水平 31.461kHz / 垂直 59.92Hz）
//   24kHz … PC-98 のタイミング（ドットクロック 21.0526MHz、848 x 440、24.83kHz / 56.42Hz）に
//           時間を揃えたもの。21.0526MHz は 302.4MHz の整数分周で作れないので、
//           **1ライン = clk_sys の 12,180 サイクル**に固定し、÷14（21.6MHz）で 870 ドットとした。
//           有効表示が PC-98 より 0.77µs 短いぶんは左右へ均等に振ってある。
//           **同期極性は H・V とも負論理**（2026-09-27 ユーザー決定）。
//   15kHz … RGB モニタ向け。**1ライン = clk_sys の 19,200 サイクル**に固定し、
//           有効表示を 50.8µs と広めに取る（家庭用テレビのオーバースキャン向けの
//           約47.5µs 系は採用しない）。320幅は ÷48、256幅は ÷60 で**有効表示の時間が揃う**。
//
// `implemented` が false の行は、記述子としては正しいが経路がまだ無いもの。
// 選ぼうとすると `vga_timing_check_pio()` が断る。**T6 で全12行が埋まった**（2026-10-02）。
// 【2026-10-03】**フラッシュに置く**（`__in_flash`）。読むのは表示経路を作り直すとき・毎秒の報告・キー操作だけで、
// 熱い経路（描画・割り込み）は `render_start()` / `display_start()` が写した値を使う。
// 熱い経路がここを読むと、ビルドのたびに走る check_sram_funcs.py が「フラッシュを指す定数」で止める。
// （SRAM の .bss の先頭の 4KB 整列の詰め物が増え、溢れたための手当て。576 B）
static const vga_timing_t __in_flash("timing") table[] = {
    // ---- 31kHz ----
    {.name = "640x480@60 (31kHz)",
     .freq = VGA_FREQ_31K,
     .clks_per_dot = 12,
     .src_w = 640,
     .src_h = 480,
     .h_repeat = 1,
     .v_repeat = 1,
     .h_fp = 16,
     .h_sync = 96,
     .h_bp = 49,
     .v_fp = 10,
     .v_sync = 2,
     .v_bp = 33,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .ring_lines = 32,
     .ring_lead = 28,
     .app_done_line = 453,
     .app_deadline_line = 488,
     .implemented = true},
    {.name = "320x240 x2 (31kHz)",
     .freq = VGA_FREQ_31K,
     .clks_per_dot = 12,
     .src_w = 320,
     .src_h = 240,
     .h_repeat = 2,
     .v_repeat = 2,
     .h_fp = 16,
     .h_sync = 96,
     .h_bp = 49,
     .v_fp = 10,
     .v_sync = 2,
     .v_bp = 33,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .ring_lines = 32,
     .ring_lead = 28,
     .app_done_line = 453,
     .app_deadline_line = 488,
     .implemented = true},
    {// 60Hz を保つため、400ラインぶんを出して上下に40ラインずつ余白を置く
     .name = "320x200 x2 (31kHz)",
     .freq = VGA_FREQ_31K,
     .clks_per_dot = 12,
     .src_w = 320,
     .src_h = 200,
     .h_repeat = 2,
     .v_repeat = 2,
     .v_margin_top = 40,
     .v_margin_bottom = 40,
     .h_fp = 16,
     .h_sync = 96,
     .h_bp = 49,
     .v_fp = 10,
     .v_sync = 2,
     .v_bp = 33,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .ring_lines = 32,
     .ring_lead = 28,
     .app_done_line = 453,
     .app_deadline_line = 488,
     .implemented = true},
    {// 512幅 + 左右64画素の余白（ドットクロックは 25.2MHz のまま変えない）
     .name = "256x224 x2 (31kHz)",
     .freq = VGA_FREQ_31K,
     .clks_per_dot = 12,
     .src_w = 256,
     .src_h = 224,
     .h_repeat = 2,
     .v_repeat = 2,
     .h_margin_left = 64,
     .h_margin_right = 64,
     .v_margin_top = 16,
     .v_margin_bottom = 16,
     .h_fp = 16,
     .h_sync = 96,
     .h_bp = 49,
     .v_fp = 10,
     .v_sync = 2,
     .v_bp = 33,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .ring_lines = 32,
     .ring_lead = 28,
     .app_done_line = 453,
     .app_deadline_line = 488,
     .implemented = true},
    {.name = "256x192 x2 (31kHz)",
     .freq = VGA_FREQ_31K,
     .clks_per_dot = 12,
     .src_w = 256,
     .src_h = 192,
     .h_repeat = 2,
     .v_repeat = 2,
     .h_margin_left = 64,
     .h_margin_right = 64,
     .v_margin_top = 48,
     .v_margin_bottom = 48,
     .h_fp = 16,
     .h_sync = 96,
     .h_bp = 49,
     .v_fp = 10,
     .v_sync = 2,
     .v_bp = 33,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .ring_lines = 32,
     .ring_lead = 28,
     .app_done_line = 453,
     .app_deadline_line = 488,
     .implemented = true},

    // ---- 24kHz（PC-98 基準。1ライン = 12,180 sysclk）----
    {.name = "640x400@56 (24kHz)",
     .freq = VGA_FREQ_24K,
     .clks_per_dot = 14,
     .src_w = 640,
     .src_h = 400,
     .h_repeat = 1,
     .v_repeat = 1,
     .h_fp = 74,
     .h_sync = 66,
     .h_bp = 90,
     .v_fp = 7,
     .v_sync = 8,
     .v_bp = 25,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .ring_lines = 16,
     .ring_lead = 12,
     .app_done_line = 373,
     .app_deadline_line = 414,
     // 640幅・h_repeat=1 なので、いまのラインバッファ（640エントリ）のまま動く
     .implemented = true},
    {.name = "320x200 x2 (24kHz)",
     .freq = VGA_FREQ_24K,
     .clks_per_dot = 28,
     .src_w = 320,
     .src_h = 200,
     .h_repeat = 1,
     .v_repeat = 2,
     .h_fp = 37,
     .h_sync = 33,
     .h_bp = 45,
     .v_fp = 7,
     .v_sync = 8,
     .v_bp = 25,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .ring_lines = 16,
     .ring_lead = 12,
     .app_done_line = 373,
     .app_deadline_line = 414,
     .implemented = true},
    {// ÷36（8.4MHz、24.852kHz）。÷35 は奇数で 2画素ループに載らないため偶数を採る
     .name = "256x192 x2 (24kHz)",
     .freq = VGA_FREQ_24K,
     .clks_per_dot = 36,
     .src_w = 256,
     .src_h = 192,
     .h_repeat = 1,
     .v_repeat = 2,
     .v_margin_top = 8,
     .v_margin_bottom = 8,
     .h_fp = 25,
     .h_sync = 26,
     .h_bp = 31,
     .v_fp = 7,
     .v_sync = 8,
     .v_bp = 25,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .ring_lines = 16,
     .ring_lead = 12,
     .app_done_line = 373,
     .app_deadline_line = 414,
     .implemented = true},

    // ---- 15kHz（RGB モニタ向け。1ライン = 19,200 sysclk、有効表示 50.8µs）----
    {.name = "320x240 (15kHz)",
     .freq = VGA_FREQ_15K,
     .clks_per_dot = 48,
     .src_w = 320,
     .src_h = 240,
     .h_repeat = 1,
     .v_repeat = 1,
     .h_fp = 15,
     .h_sync = 30,
     .h_bp = 35,
     .v_fp = 3,
     .v_sync = 3,
     .v_bp = 16,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .csync = true,
     .ring_lines = 16,
     .ring_lead = 12,
     .app_done_line = 215,
     .app_deadline_line = 246,
     // 320幅ネイティブ（h_repeat=1、clk/48）。ローレゾの倍化を止めて出す
     .implemented = true},
    {.name = "320x200 (15kHz)",
     .freq = VGA_FREQ_15K,
     .clks_per_dot = 48,
     .src_w = 320,
     .src_h = 200,
     .h_repeat = 1,
     .v_repeat = 1,
     .v_margin_top = 20,
     .v_margin_bottom = 20,
     .h_fp = 15,
     .h_sync = 30,
     .h_bp = 35,
     .v_fp = 3,
     .v_sync = 3,
     .v_bp = 16,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .csync = true,
     .ring_lines = 16,
     .ring_lead = 12,
     .app_done_line = 215,
     .app_deadline_line = 246,
     .implemented = true},
    {.name = "256x224 (15kHz)",
     .freq = VGA_FREQ_15K,
     .clks_per_dot = 60,
     .src_w = 256,
     .src_h = 224,
     .h_repeat = 1,
     .v_repeat = 1,
     .v_margin_top = 8,
     .v_margin_bottom = 8,
     .h_fp = 12,
     .h_sync = 24,
     .h_bp = 28,
     .v_fp = 3,
     .v_sync = 3,
     .v_bp = 16,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .csync = true,
     .ring_lines = 16,
     .ring_lead = 12,
     .app_done_line = 215,
     .app_deadline_line = 246,
     .implemented = true},
    {.name = "256x192 (15kHz)",
     .freq = VGA_FREQ_15K,
     .clks_per_dot = 60,
     .src_w = 256,
     .src_h = 192,
     .h_repeat = 1,
     .v_repeat = 1,
     .v_margin_top = 24,
     .v_margin_bottom = 24,
     .h_fp = 12,
     .h_sync = 24,
     .h_bp = 28,
     .v_fp = 3,
     .v_sync = 3,
     .v_bp = 16,
     .h_sync_negative = true,
     .v_sync_negative = true,
     .csync = true,
     .ring_lines = 16,
     .ring_lead = 12,
     .app_done_line = 215,
     .app_deadline_line = 246,
     .implemented = true},
};

static const vga_timing_t *current = (&table[0]);

unsigned vga_timing_count(void) {
    return (unsigned)(sizeof table / sizeof table[0]);
}

const vga_timing_t *vga_timing_get(unsigned i) {
    return (((i < vga_timing_count()) ? (&table[i]) : NULL));
}

const vga_timing_t *vga_timing_find(vga_freq_t freq, uint16_t w, uint16_t h) {
    for (unsigned i = 0; (i < vga_timing_count()); (i++))
        if ((((table[i].freq == freq) && (table[i].src_w == w)) &&
             (table[i].src_h == h)))
            return (&table[i]);
    return NULL; // 表に無い組み合わせ
}

const vga_timing_t *vga_timing_current(void) {
    return current;
}
void vga_timing_set_current(const vga_timing_t *t) {
    if (t)
        current = t;
}

// ---- 「いまの周波数」（T4）----
vga_freq_t vga_timing_freq(void) {
    return current->freq;
}

const char *vga_timing_freq_name(vga_freq_t f) {
    switch (f) {
    case VGA_FREQ_31K:
        return "31kHz";
    case VGA_FREQ_24K:
        return "24kHz";
    case VGA_FREQ_15K:
        return "15kHz";
    default:
        return "?";
    }
}

const vga_timing_t *vga_timing_next_implemented(const vga_timing_t *from) {
    const unsigned n = vga_timing_count();
    unsigned start = 0;
    for (unsigned i = 0; (i < n); (i++))
        if (((&table[i]) == from)) {
            start = i;
            break;
        }
    for (unsigned k = 1; (k <= n); (k++)) {
        const vga_timing_t *t = (&table[((start + k) % n)]);
        if ((t->implemented && (!vga_timing_validate(t))))
            return t;
    }
    return NULL;
}

const char *vga_timing_select(vga_freq_t freq, uint16_t w, uint16_t h) {
    const vga_timing_t *t = vga_timing_find(freq, w, h);
    if ((!t))
        return "no such combination in the table";
    const char *e = vga_timing_check_pio(t); // validate も内側で通る
    if (e)
        return e;
    e = vga_timing_check_render(t);
    if (e)
        return e;
    current = t; // 通ったときだけ差し替える
    return NULL;
}

// ============================ 検査 ============================

const char *vga_timing_validate(const vga_timing_t *t) {
    if ((!t))
        return "no timing";
    if ((t->clks_per_dot < 2))
        return "clks_per_dot must be 2 or more";
    if (((!t->h_repeat) || (!t->v_repeat)))
        return "repeat must be 1 or more";
    if (((!t->src_w) || (!t->src_h)))
        return "source size must not be zero";
    if (((!t->h_sync) || (!t->v_sync)))
        return "sync width must not be zero";
    const uint16_t vt = vga_timing_v_total(t);
    // ライン表は最大 VGA_V_TOTAL 件で確保してある（現行 31kHz の 525 が最大）
    if ((vt > VGA_V_TOTAL))
        return "v_total exceeds the line table size";
    if ((vga_timing_h_active(t) % 2))
        return "h_active must be even (the RGB SM emits 2 dots per loop)";
    // ---- 余白（T6）----
    // 左右の余白はスロットの画素で数えて偶数（1ワード = 2画素なので、ワード境界に乗せる）
    if (((t->h_margin_left % t->h_repeat) || (t->h_margin_right % t->h_repeat)))
        return "h margins must be a multiple of h_repeat";
    if ((((t->h_margin_left / t->h_repeat) % 2u) ||
         ((t->h_margin_right / t->h_repeat) % 2u)))
        return "h margins must be an even number of line-buffer pixels (word aligned)";
    if (((vga_timing_h_active(t) / t->h_repeat) % 2u))
        return "the line buffer must hold an even number of pixels (2 pixels per word)";
    // 上下の余白は偶数（ペア = 2ライン単位で描くので、映像の端でペアを割らない）
    if (((t->v_margin_top % 2u) || (t->v_margin_bottom % 2u)))
        return "v margins must be even (pairs of lines are rendered together)";
    if ((t->v_repeat > 2u))
        return "v_repeat must be 1 or 2";
    // アプリ時間の窓は表示期間の中に収める。期限は「次フレームのペア0に着手できるライン」より前
    if ((t->app_deadline_line >= vt))
        return "app deadline is past the end of the frame";
    if ((t->app_done_line > t->app_deadline_line))
        return "app done line is after the deadline";
    if ((t->app_deadline_line <= vga_timing_v_active(t)))
        return "app deadline must be in the blanking period";
    // ---- リングの幾何 ----
    if (((!t->ring_lines) || (!t->ring_lead)))
        return "ring geometry is not set";
    if ((t->ring_lines > VGA_RING_LINES))
        return "ring_lines exceeds the allocated ring";
    if ((vga_timing_v_active(t) % t->ring_lines))
        return "v_active must be a multiple of ring_lines (the slot mapping must not shift between frames)";
    if ((t->ring_lines & (t->ring_lines - 1u)))
        return "ring_lines must be a power of two (the slot index uses a mask)";
    if ((t->ring_lead % 4u))
        return "ring_lead must be a multiple of 4 (the pre-filled pair count must be even)";
    if (((t->ring_lead + 2) > t->ring_lines))
        return "ring_lead must be ring_lines-2 or less";
    // **期限は「次フレームの先頭ペアに着手できるライン」より前**。
    // ここを守らないと、強制開始の瞬間に両コアが同時に着手し、
    // 表示用 DMA が「1ライン分の先行」を失う（自力では戻らない）
    if ((t->app_deadline_line >= vga_timing_first_start_line(t)))
        return "app deadline is not before the first start line (both cores would start at once)";
    if ((vga_timing_first_start_line(t) <= vga_timing_v_active(t)))
        return "the blanking period is shorter than ring_lead -- reduce ring_lead";
    return NULL;
}

const char *vga_timing_check_pio(const vga_timing_t *t) {
    const char *e = vga_timing_validate(t);
    if (e)
        return e;
    if ((!t->implemented))
        return "not implemented yet";
    // 【T6 で意味が変わった】PIO プログラムは**記述子から組み立てる**ようになったので、
    // 「固定のプログラムと一致するか」ではなく「組み立てられて 32 語に収まるか」を見る。
    // 実際に作ってみるのがいちばん確か（作る処理は数十命令ぶんで軽い）。
    static vga_pio_hsync_t h;
    static vga_pio_rgb_t g;
    vga_pio_build_hsync(t, (32u - 8u), (&h));
    if ((!h.n))
        return h.err;
    vga_pio_build_rgb(t, (32u - h.n), (&g));
    if ((!g.n))
        return g.err;
    if (((h.n + g.n) > 32u))
        return "the two PIO programs do not fit in 32 words";
    // 表示が1ラインに収まること
    if (((((uint32_t)g.pixels * g.cycles_per_px) +
          ((uint32_t)(t->h_sync + t->h_bp) * t->clks_per_dot)) >
         vga_timing_line_clks(t)))
        return "the active area does not fit in one line";
    return NULL;
}

const char *vga_timing_check_render(const vga_timing_t *t) {
    // 【T6 で意味が変わった】render.c は記述子から幾何を写すようになったので、
    // 「コンパイル時定数と一致するか」ではなく「**確保してある資源に収まるか**」を見る
    if ((vga_timing_v_total(t) > VGA_V_TOTAL))
        return "v_total exceeds the line table";
    if ((t->ring_lines > VGA_RING_LINES))
        return "ring_lines exceeds the allocated ring";
    if (((vga_timing_h_active(t) / t->h_repeat) > VGA_H_ACTIVE))
        return "the line buffer is wider than a ring slot";
    // ローレゾ専用のタイミングでは、ローレゾ面がそのまま横幅になる
    if (vga_timing_is_native_lowres(t)) {
        if (((t->src_w > 320u) || (t->src_w % 4u)))
            return "a lowres-only width must be 320 or less and a multiple of 4";
        if ((t->src_h > 240u))
            return "a lowres-only height must be 240 or less";
    }
    return NULL;
}

// ============================ 表示 ============================

void vga_timing_print(const vga_timing_t *t) {
    if ((!t)) {
        printf("[tm] (none)\n");
        return;
    }
    const uint32_t dot = ((clock_get_hz(clk_sys) / t->clks_per_dot));
    const uint32_t lc = vga_timing_line_clks(t);
    const double hf = (((double)clock_get_hz(clk_sys) / (double)lc));
    printf(
        "[tm] %-22s dot %.3f MHz (clk/%u)  H %u+%u+%u+%u=%u  V %u+%u+%u+%u=%u\n",
        t->name, (dot / 1e6), t->clks_per_dot, vga_timing_h_active(t), t->h_fp,
        t->h_sync, t->h_bp, vga_timing_h_total(t), vga_timing_v_active(t),
        t->v_fp, t->v_sync, t->v_bp, vga_timing_v_total(t));
    printf(
        "[tm]   source %ux%u x%u/%u, margins %u/%u %u/%u, %.3f kHz / %.2f Hz, "
        "sync %c%c%s, app %u..%u%s\n",
        t->src_w, t->src_h, t->h_repeat, t->v_repeat, t->h_margin_left,
        t->h_margin_right, t->v_margin_top, t->v_margin_bottom, (hf / 1e3),
        (hf / vga_timing_v_total(t)), (t->h_sync_negative ? '-' : '+'),
        (t->v_sync_negative ? '-' : '+'), (t->csync ? " csync" : ""),
        t->app_done_line, t->app_deadline_line,
        (t->implemented ? "" : "   [not implemented yet]"));
}

// 表を1行ずつ。**起動時に全行を検査する**ので、書き間違いはここで分かる
void vga_timing_print_table(void) {
    unsigned bad = 0;
    printf("[tm] %u timings (current: %s)\n", vga_timing_count(),
           (current ? current->name : "-"));
    for (unsigned i = 0; (i < vga_timing_count()); (i++)) {
        const vga_timing_t *t = (&table[i]);
        const char *e = vga_timing_validate(t);
        if (e) {
            printf("[tm]  %-20s INVALID: %s\n", t->name, e);
            bad++;
            continue;
        }
        const uint32_t lc = vga_timing_line_clks(t);
        const double hf = (((double)clock_get_hz(clk_sys) / (double)lc));
        printf(
            "[tm]  %-20s clk/%-2u  H %4u/%-3u  V %3u/%-3u  %6.3f kHz %5.2f Hz  %s\n",
            t->name, t->clks_per_dot, vga_timing_h_active(t),
            vga_timing_h_total(t), vga_timing_v_active(t),
            vga_timing_v_total(t), (hf / 1e3), (hf / vga_timing_v_total(t)),
            (t->implemented ? "ready" : "(no PIO program yet)"));
    }
    if (bad)
        printf("[tm] %u rows are invalid -- fix the table\n", bad);
}
