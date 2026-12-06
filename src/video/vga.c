// sgnano VGA 出力（表示経路）
//
// 構成:
//   PIO0 SM0 : HSYNC 生成 + ライン割り込み発報 + RGB用SMへの表示開始通知
//   PIO0 SM1 : 640ドット出力
//   DMA      : データch（1ライン=320ワードを SM1 の TX FIFO へ）+ 制御ch（アドレス表を順に読みデータchを起動）
//   割り込み : PIO0_IRQ_0（最高優先度）でライン数を数え、VSYNC操作とフレーム先頭のDMA再設定を行う
//
// リングへのライン生成（PSRAM 取得・CLUT 展開・テキスト合成）は render.c が両コアで分担する。
//
// 表示開始位置: HSYNC 立ち下がり(t=0)から 1740 sysclk 後（同期96+バックポーチ49 ドット）。
// 詳細な計算は vga.pio を参照。

#include <stdio.h>
#include <string.h>
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/gpio.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/busctrl.h"
#include "video/vtrace.h"
#include "hardware/structs/timer.h"
#include "hardware/structs/io_bank0.h"
#include "vga.pio.h"
#include "video/vga.h"
#include "video/vga_internal.h"
#include "mem/vmem.h"
#include "hardware/regs/addressmap.h"
#include "video/timing.h"
#include "video/vga_pio_gen.h"
#include "video/lowres.h"
#include "video/render.h"
#include "video/video.h"
#include "core0/c0task.h"

#define VGA_PIO pio0
#define SM_HSYNC 0
#define SM_RGB 1
#define WORDS_PER_LINE                                                         \
    (VGA_H_ACTIVE / 2) // 2ピクセル/ワード（640幅のときの語数）
// 1ラインの語数。**記述子から決まる**（320幅ネイティブなら 160）。T6
static uint32_t words_per_line = WORDS_PER_LINE;

// 黒ライン（ブランキングライン用）
static uint16_t black_line[VGA_H_ACTIVE] __attribute__((aligned(4)));

// 組み立てた HSYNC プログラム（T6）。PIO へ載せている間は生き続ける必要がある
static vga_pio_hsync_t hsync_gen;
static struct pio_program hsync_prog;
static vga_pio_rgb_t rgb_gen;
static struct pio_program rgb_prog;
static bool pio_progs_loaded;
static const char *
load_pio_programs(const vga_timing_t *t); // 前方宣言（定義は下）
static uint pio_off_hsync, pio_off_rgb;

// ラインバッファのリング（40KB）。render.c が書き、表示用DMAが読む
// 【重要・2026-09-27 実測】**整列は 32 バイトにする（4 では足りない）。**
// 4バイト整列だと、無関係なコードを足しただけでこの配列が4バイト動き、
// `pair_max` が 55/58µs -> 58/61µs と 3µs 悪化した（lrdemo に数十バイト足しただけで再現。
// シンボルの位置を比べて確定させた）。RP2350 の SRAM は語単位で銀行に振り分けられるので、
// 配置が1語ずれると2コアの取り合いが変わる。
// 32バイトに固定しておけば、他の変更に引きずられない（1ライン 1280B は 32 の倍数）。
#ifndef SGNANO_RING_SPLIT
#define SGNANO_RING_SPLIT 1
#endif
#if SGNANO_RING_SPLIT
// lo は .bss の頭（4KB 整列。リンカが整列の大きい順に並べるので先頭へ来る）= SRAM0〜3。hi は vga_init でアリーナの上の端から（SRAM4〜7）
static uint16_t vga_ring_lo[VGA_RING_LINES / 2u][VGA_H_ACTIVE]
    __attribute__((aligned(4096)));
static uint16_t (*vga_ring_hi)[VGA_H_ACTIVE];
#else
static uint16_t vga_ring[VGA_RING_LINES][VGA_H_ACTIVE]
    __attribute__((aligned(32)));
#endif
uint16_t *vga_ring_slot[VGA_RING_LINES];

// スロットの番地の表を作る（起動時に 1 回、vga_init から）
static void ring_setup(void) {
#if SGNANO_RING_SPLIT
    memset(
        vga_ring_lo, 0,
        sizeof vga_ring_lo); // 専用セクション（NOLOAD）なので、起動時に自分で消す
    vga_ring_hi =
        vmem_alloc(((sizeof(uint16_t) * VGA_H_ACTIVE) * (VGA_RING_LINES / 2u)),
                   32, VMEM_FIXED, "vga ring hi");
    if ((!vga_ring_hi)) { // 取れなければ（起こらないはず）lo だけで 16 本を使い回すことはできないので、ログに出して lo を指す
        printf("[vga] ** ring hi: no SRAM in the arena\n");
        vga_ring_hi = vga_ring_lo;
    }
    for (unsigned s = 0; (s < VGA_RING_LINES); (s++)) {
        const unsigned
            pair = ((s >> 1)),
            idx = ((((pair >> 1) << 1) |
                    (s & 1u))); // ペアごとに lo / hi、それぞれの中は 0, 1, 2, …
        vga_ring_slot[s] =
            (((pair & 1u) ? vga_ring_hi[idx] : vga_ring_lo[idx]));
    }
    const uintptr_t lo0 = (uintptr_t)vga_ring_lo,
                    lo1 = ((lo0 + sizeof vga_ring_lo)),
                    hi0 = (uintptr_t)vga_ring_hi;
    printf(
        "[vga] ring split: lo 0x%08lx-0x%08lx (SRAM0-3), hi 0x%08lx (SRAM4-7)%s\n",
        (unsigned long)lo0, (unsigned long)lo1, (unsigned long)hi0,
        (((lo1 <= SRAM4_BASE) && (hi0 >= SRAM4_BASE))
             ? ""
             : "  ** not split (check the linker placement)"));
#else
    for (unsigned s = 0; (s < VGA_RING_LINES); (s++))
        vga_ring_slot[s] = vga_ring[s];
#endif
}

// アドレス表: 525ライン分の読み出し開始アドレス。RAM 配置（差し替え可能）
static const uint32_t *line_table[VGA_V_TOTAL] __attribute__((aligned(4)));

static uint dma_data, dma_ctrl;
static vga_mode_t fb_mode = VGA_MODE_RGB555;

volatile uint32_t vga_frame_count;
volatile uint32_t vga_line_index =
    ((VGA_V_TOTAL - 1)); // 最初の割り込みで 0 になる
// 表示中ラインの絶対番号（フレームをまたいで単調増加）。frame*VGA_V_TOTAL + line。最初の割り込みで フレーム1のライン0 になる
volatile uint32_t vga_abs_line = ((VGA_V_TOTAL - 1));
volatile uint32_t vga_underrun_count;
volatile uint32_t vga_fifo_stall_count;
volatile uint32_t vga_min_ready = 0xFFFF;
volatile uint32_t vga_recover_count;
volatile uint32_t vga_recover_request;
volatile uint32_t
    vga_start_timeout; // display_start() の FIFO 待ちが上限に達した回数（0 が正常）
volatile uint16_t vga_stall_lines[VGA_STALL_LOG];
volatile uint32_t vga_stall_log_n;
volatile uint32_t vga_stall_flags
    [VGA_STALL_LOG]; // 切り分け用（2026-10-18、render_stall_flags）
volatile uint32_t vga_stall_snap_first[VGA_STALL_SNAP_N];
volatile uint32_t vga_stall_snap_last[VGA_STALL_SNAP_N];
volatile uint32_t vga_snap_ok[VGA_STALL_SNAP_N];

// 枯渇した瞬間の表示経路の状態を、ひとつの割り込みの中でまとめて読む
// ライン割り込みが使う垂直の値。**記述子から display_start() で写す**。
// ISR は毎ライン（31,461 回/秒）走るので、構造体をたどらず素の変数を読む。
static uint16_t tm_v_sync_start = VGA_V_SYNC_START;
static uint16_t tm_v_sync_end = VGA_V_SYNC_END;
static uint16_t tm_v_last = ((VGA_V_TOTAL - 1));
static uint16_t tm_v_active = VGA_V_ACTIVE; // underrun を数える範囲
static uint16_t tm_ring_mask = ((VGA_RING_LINES - 1));
static bool tm_csync; // いまのタイミングで複合同期を出す

// ---- 複合同期（CSYNC）----
// 【作り方】PIO の命令メモリは残り2語しかないので、PIO には足さない。
// ライン割り込みで **HSYNC ピンの出力を GPIO の上書き機能で Low に固定する**（AND 型の複合同期）。
//   VSYNC の先頭ライン : 割り込みの時点（t≈0）は HSYNC が Low の最中。ここで Low に固定する
//   VSYNC の最終ライン+1: 同じく HSYNC が Low の最中に固定を外す。あとは PIO どおり同期解除で High
// どちらも「Low の最中に Low へ固定 / 外す」なので**余計なエッジが出ない**。
// 割り込みの遅れが同期幅（15kHz で約4.7µs）を超えない限り、エッジは PIO が作ったものだけになる。
// （XOR 型＝垂直同期中に反転する方式は、切り替えの瞬間にエッジが割り込みの遅れぶんずれるので採らない）
#ifndef SGNANO_CSYNC
#define SGNANO_CSYNC 0
#endif
static bool csync_on = SGNANO_CSYNC;

/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static inline void __not_in_flash_func(hsync_force_low)(bool on) {
    // gpio_set_outover() はフラッシュ上の関数なので、レジスタを直接書く（hw_write_masked はインライン）
    hw_write_masked((&io_bank0_hw->io[VGA_PIN_HSYNC].ctrl),
                    ((on ? GPIO_OVERRIDE_LOW : GPIO_OVERRIDE_NORMAL)
                     << IO_BANK0_GPIO0_CTRL_OUTOVER_LSB),
                    IO_BANK0_GPIO0_CTRL_OUTOVER_BITS);
}

bool vga_csync_enabled(void) {
    return csync_on;
}
bool vga_csync_active(void) {
    return tm_csync;
}

/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static inline void __not_in_flash_func(stall_snapshot)(volatile uint32_t *d,
                                                       uint32_t line) {
    d[0] = line;
    d[1] = (((dma_hw->ch[dma_ctrl].read_addr - (uint32_t)line_table) / 4));
    d[2] = dma_hw->ch[dma_data].transfer_count;
    d[3] = pio_sm_get_tx_fifo_level(VGA_PIO, SM_RGB);
    d[4] = ((VGA_PIO->sm[SM_RGB].addr - pio_off_rgb));
    d[5] = ((video_render_active() ? 1u : 0u));
}
static uint32_t stall_run; // TX FIFO 枯渇が連続したライン数

// ライン割り込み（HSYNC 立ち下がり t=0 で発報）。最小限の処理のみ。
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static void __not_in_flash_func(vga_line_isr)(void) {
    pio0_hw->irq = ((1u << 0)); // IRQ フラグ0 をクリア（フラグ4 は触らない）

    const uint32_t abs_line = ((vga_abs_line + 1));
    vga_abs_line = abs_line;
    uint32_t line = ((vga_line_index + 1));
    if ((line == ((uint32_t)tm_v_last + 1u))) {
        line = 0;
        vga_frame_count++;
    }
    vga_line_index = line;

    // 次に表示するラインが完成済みか確認（DMA はこの時点で次ラインを保持中のため、間に合わないと表示が乱れる）
    const uint32_t next = (((line == tm_v_last) ? 0 : (line + 1)));
    if ((next < tm_v_active)) {
        if ((render_slot_ready[(next & tm_ring_mask)] != (abs_line + 1)))
            vga_underrun_count++;
        // 表示直前の完成済みライン数（余裕）の最小値を記録。まだ描き終わっていないいちばん前のラインで見る
        int32_t ready = (int32_t)(render_earliest_abs() - (abs_line + 1));
        if ((ready < 0))
            ready = 0;
        if (((uint32_t)ready < vga_min_ready))
            vga_min_ready = (uint32_t)ready;
        render_help_check(
            ready); // 余裕が少なければ core1 の手伝いを起こす（2026-10-17）
    }
    const uint32_t stall_bit =
        ((1u << (PIO_FDEBUG_TXSTALL_LSB +
                 SM_RGB))); // RGB用SMが空のFIFOで待たされた
    if ((pio0_hw->fdebug & stall_bit)) {
        vga_fifo_stall_count++;
        pio0_hw->fdebug = stall_bit; // 書き込み1でクリア
        // 毎ライン枯渇する状態は「表示経路が死んだ」サイン（ライン同期の喪失、
        // またはデータ/制御chのチェーン停止）で、自力では戻らない。メインループに復帰を頼む。
        if ((vga_stall_log_n == 0))
            stall_snapshot(vga_stall_snap_first, line);
        vtrace(VT_STALL, line);
        vtrace_trigger();
        {
            extern uint32_t render_stall_flags(uint32_t d);
            vga_stall_flags[(vga_stall_log_n % VGA_STALL_LOG)] =
                render_stall_flags(abs_line);
        }
        vga_stall_lines[((vga_stall_log_n++) % VGA_STALL_LOG)] =
            (uint16_t)line; // 環（2026-10-05: 最新の数件を残す）
        if (((++stall_run) == VGA_STALL_RUN_LIMIT)) {
            stall_snapshot(vga_stall_snap_last, line);
            vga_recover_request = 1;
        }
    } else {
        stall_run = 0;
    }
    if ((line == VGA_SNAP_OK_LINE))
        stall_snapshot(vga_snap_ok, line); // 比較用の基準値
    video_line_tick(line); // 開始の期限の判定（強制開始・自動開始）
    // 【2026-12-04】毎ラインの心拍: WFE で待つ所（render.c の取得の待ち・Core 1 の待たせ）が、相手の
    // __sev を取りこぼしても 1 ライン以内に起きて上限の時間を見直せるように。Core 1 の何もしないときの
    // 眠りは WFI なので、これでは起きない
    __sev();
    if ((!(line & 7u)))
        vtrace(VT_LINE, line);
    render_fetch_kick(
        abs_line);          // 取得の処理が止まっていれば起こす（2026-10-18）
    render_kick();          // core0 の描画のループを起こす
    c0task_line_tick_isr(); // Core 0 サブタスク実行中なら描画要求で即退避（2026-11-24）

    if ((line == tm_v_sync_start)) {
        sio_hw->gpio_clr = ((1u << VGA_PIN_VSYNC)); // VSYNC Low
        if (tm_csync)
            hsync_force_low(true); // 複合同期: HSYNC ピンを Low に固定
    } else if ((line == tm_v_sync_end)) {
        sio_hw->gpio_set = ((1u << VGA_PIN_VSYNC)); // VSYNC High
        if (tm_csync)
            hsync_force_low(false); // 固定を外す（いま HSYNC は Low の最中）
    } else if ((line == tm_v_last)) {
        // この時点でデータchは最終ラインを保持中で、制御chは待機している。
        // 次にデータchが完了したとき先頭ラインから読み直すよう、制御chの読み出し位置を戻す。
        dma_hw->ch[dma_ctrl].read_addr = (uint32_t)(&line_table[0]);
    }
}

// 記述子からライン表を作り直す（表示ラインはリング、それ以外は黒）
static void build_line_table(const vga_timing_t *t) {
    const uint16_t v_active = vga_timing_v_active(t);
    const uint16_t v_total = vga_timing_v_total(t);
    const uint16_t top = t->v_margin_top;
    const uint16_t bottom = (uint16_t)(v_active - t->v_margin_bottom);
    const uint16_t mask = (uint16_t)(t->ring_lines - 1u);
    for (uint i = 0; (i < v_total); (i++)) {
        // 上下の余白は黒。映像の部分だけリングを指す
        const bool visible = (((i >= top) && (i < bottom)));
        // 【重要】スロットの索引は**記述子の `ring_lines`**で取ること。
        // コンパイル時の VGA_RING_LINES(32) で索引すると、描画側（`rg_mask`）と食い違い、
        // 書かれていないスロットを表示することになる（15kHz で「1ラインおきに動かない」症状が出た）
        line_table[i] =
            (const uint32_t *)(visible ? VGA_RING((i & mask)) : black_line);
    }
    // 表の残り（この周波数では使わない範囲）も黒にしておく。
    // 切り替えで短い表から長い表へ戻ったときに、古いアドレスが残らないようにするため
    for (uint i = v_total; (i < VGA_V_TOTAL); (i++))
        line_table[i] = (const uint32_t *)black_line;
}

// ---- 表示の消灯（画面モード0・T5）----
//
// 【方針】**PIO・分周・同期のタイミング・制御chの進み方には一切触らない。**
// ライン表の「表示ライン」の欄を黒1ラインへ向け直すだけにする。
// モニタから見て信号のタイミングが変わらないので、**同期の取り直しが起きない**。
//
// 表の書き換えは動いたまま行ってよい。制御chが同時に読んでも、
// 新旧どちらも正しいアドレスなので壊れない（最悪その1ラインだけ前の内容が出る）。
static bool vga_blank_on;

bool vga_blanked(void) {
    return vga_blank_on;
}

void vga_set_blank(bool on) {
    if ((on == vga_blank_on))
        return;
    vga_blank_on = on;
    const vga_timing_t *t = vga_timing_current();
    const uint16_t v_active = vga_timing_v_active(t);
    const uint16_t top = t->v_margin_top;
    const uint16_t bottom = (uint16_t)(v_active - t->v_margin_bottom);
    const uint16_t mask = (uint16_t)(t->ring_lines - 1u);
    for (uint i = top; (i < bottom); (i++))
        line_table[i] =
            (const uint32_t *)(on ? black_line : VGA_RING((i & mask)));
}

static void setup_pin(uint pin) {
    gpio_set_drive_strength(pin, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_slew_rate(pin, GPIO_SLEW_RATE_FAST);
}

void vga_init(void) {
    ring_setup();
    // ---- アドレス表（記述子から作る。表示ラインはリング、余白とブランキングは黒）----
    build_line_table(vga_timing_current());

    // ---- PIO ----
#if PICO_PIO_USE_GPIO_BASE
    pio_set_gpio_base(VGA_PIO, 0); // VGA は PIO0（GPIOBASE=0）に収める
#endif
    pio_sm_claim(VGA_PIO, SM_HSYNC);
    pio_sm_claim(VGA_PIO, SM_RGB);
    // ---- PIO プログラムを載せる（記述子から組み立てる。T6）----
    {
        const char *e = load_pio_programs(vga_timing_current());
        if (e) {
            printf("[vga] ERROR: could not build the PIO programs: %s\n", e);
            return;
        }
    }

    // ---- GPIO（PIO 出力の値が設定済みになってから機能を切り替える）----
    for (uint p = VGA_PIN_RGB_BASE;
         (p < (VGA_PIN_RGB_BASE + VGA_PIN_RGB_COUNT)); (p++)) {
        setup_pin(p);
        pio_gpio_init(VGA_PIO, p);
    }
    setup_pin(VGA_PIN_HSYNC);
    pio_gpio_init(VGA_PIO, VGA_PIN_HSYNC);

    gpio_init(VGA_PIN_VSYNC); // VSYNC は SIO（CPU が直接操作）
    gpio_put(VGA_PIN_VSYNC, 1);
    gpio_set_dir(VGA_PIN_VSYNC, GPIO_OUT);
    setup_pin(VGA_PIN_VSYNC);

    // ---- DMA ----
    dma_data = dma_claim_unused_channel(true);
    dma_ctrl = dma_claim_unused_channel(true);

    dma_channel_config cd = dma_channel_get_default_config(dma_data);
    channel_config_set_transfer_data_size((&cd), DMA_SIZE_32);
    channel_config_set_read_increment((&cd), true);
    channel_config_set_write_increment((&cd), false);
    channel_config_set_dreq((&cd), pio_get_dreq(VGA_PIO, SM_RGB, true));
    channel_config_set_chain_to((&cd), dma_ctrl);
    channel_config_set_high_priority((&cd), true);
    dma_channel_configure(dma_data, (&cd), (&VGA_PIO->txf[SM_RGB]),
                          line_table[0], words_per_line, false);

    // 制御ch: 1回の起動でアドレス表を1エントリ読み、データchの READ_ADDR_TRIG へ書く（=データch起動）。
    // 読み出し位置は起動ごとに進む。チェーン先は自分自身（=チェーンなし）。
    dma_channel_config cc = dma_channel_get_default_config(dma_ctrl);
    channel_config_set_transfer_data_size((&cc), DMA_SIZE_32);
    channel_config_set_read_increment((&cc), true);
    channel_config_set_write_increment((&cc), false);
    channel_config_set_chain_to((&cc), dma_ctrl);
    dma_channel_configure(dma_ctrl, (&cc),
                          (&dma_hw->ch[dma_data].al3_read_addr_trig),
                          (&line_table[1]), 1, false);

    // 取得ch（2本）・描画用の予備IRQ・core1 を用意する
    render_init();

    // DMA のバス優先度を上げる（フラッシュ実行等との競合でFIFO枯渇しないように）
    busctrl_hw->priority =
        ((BUSCTRL_BUS_PRIORITY_DMA_R_BITS | BUSCTRL_BUS_PRIORITY_DMA_W_BITS));

    // ---- 割り込み（PIO0_IRQ_0、最高優先度、ハンドラは SRAM 配置）----
    pio_set_irq0_source_enabled(VGA_PIO, pis_interrupt0, true);
    irq_set_exclusive_handler(PIO0_IRQ_0, vga_line_isr);
    irq_set_priority(PIO0_IRQ_0, 0);
}

void vga_set_framebuffer(const void *fb) {
    render_set_framebuffer(fb);
}

vga_mode_t vga_get_mode(void) {
    return fb_mode;
}

volatile uint32_t vga_stop_count, vga_stop_hsync_low;
static volatile bool
    display_running; // 表示経路が動いている（ライン割り込みの有効は core0 の NVIC にしか無いので、こちらで見る）   // 表示経路を止めた回数と、そのとき HSYNC が Low（同期の最中）だった回数（2026-10-17）
static void
display_start_c0(void); // 前方宣言（定義は下）。core0 で走らせる本体
static void display_stop_c0(void);

// ---- core1 から core0 へ頼む（2026-10-17）----
// 表示経路の作り直しはライン割り込みの有効・無効（NVIC はコアごと）を伴うので、ライン割り込みのある core0 で走らせる。
// core1（M33BEATOS のアプリ）から呼ばれたら頼んで終わるのを待つ。core0 は描画のループのペアとペアの間で受ける（vga_core0_service）
static void (*volatile c0_req)(void);
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
bool __not_in_flash_func(vga_has_core0_req)(void) {
    return ((c0_req != NULL));
}
static void core0_exec(void (*fn)(void)) {
    if ((get_core_num() == 0u)) {
        fn();
        return;
    }
    c0_req = fn;
    __dmb();
    c0task_kick(); // Core 0 サブタスク中なら即プリエンプト、WFE 中なら起床
    const uint32_t t = time_us_32();
    while ((c0_req && ((time_us_32() - t) < 200000u)))
        tight_loop_contents(); // 作り直しは数 ms。上限 0.2 秒
    if (c0_req) {
        vga_start_timeout++;
        c0_req = NULL;
    }
}
/** @sram SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(vga_core0_service)(void) {
    void (*fn)(void) = c0_req;
    if ((!fn))
        return;
    fn();
    __dmb();
    c0_req = NULL;
}
static void display_start(void) {
    core0_exec(display_start_c0);
}
static void display_stop(void) {
    core0_exec(display_stop_c0);
}

// ---- PIO プログラムを載せ直す（T6 の第4段）----
// **周波数を変えるには両方のプログラムを作り直す必要がある**（1ラインの長さも画素周期も変わる）。
// PIO0 の命令メモリは 32 語しかないので、常駐させずに毎回入れ替える。
// 呼ぶのは表示を止めている間だけ。
static const char *load_pio_programs(const vga_timing_t *t) {
    if (pio_progs_loaded) {
        pio_remove_program(VGA_PIO, (&hsync_prog), pio_off_hsync);
        pio_remove_program(VGA_PIO, (&rgb_prog), pio_off_rgb);
        pio_progs_loaded = false;
    }
    vga_pio_build_hsync(t, (32u - 8u), (&hsync_gen)); // RGB 用に 8 語残す
    if ((!hsync_gen.n))
        return hsync_gen.err;
    vga_pio_build_rgb(t, (32u - hsync_gen.n), (&rgb_gen));
    if ((!rgb_gen.n))
        return rgb_gen.err;

    hsync_prog.instructions = hsync_gen.instr;
    hsync_prog.length = (uint8_t)hsync_gen.n;
    hsync_prog.origin = -1;
    rgb_prog.instructions = rgb_gen.instr;
    rgb_prog.length = (uint8_t)rgb_gen.n;
    rgb_prog.origin = -1;

    pio_off_hsync = pio_add_program(VGA_PIO, (&hsync_prog));
    pio_off_rgb = pio_add_program(VGA_PIO, (&rgb_prog));
    pio_progs_loaded = true;

    // ---- SM を組み直す ----
    pio_sm_config c_hs = pio_get_default_sm_config();
    sm_config_set_wrap((&c_hs), pio_off_hsync,
                       ((pio_off_hsync + hsync_gen.n) - 1u));
    sm_config_set_sideset((&c_hs), 1, false, false);
    sm_config_set_sideset_pins((&c_hs), VGA_PIN_HSYNC);
    sm_config_set_clkdiv_int_frac((&c_hs), 1, 0);
    pio_sm_init(VGA_PIO, SM_HSYNC, pio_off_hsync, (&c_hs));
    pio_sm_set_consecutive_pindirs(VGA_PIO, SM_HSYNC, VGA_PIN_HSYNC, 1, true);

    pio_sm_config c_rgb = pio_get_default_sm_config();
    sm_config_set_wrap((&c_rgb), pio_off_rgb, ((pio_off_rgb + rgb_gen.n) - 1u));
    sm_config_set_out_pins((&c_rgb), VGA_PIN_RGB_BASE, 15);
    sm_config_set_out_shift((&c_rgb), true, true, 32);
    sm_config_set_fifo_join((&c_rgb), PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv_int_frac((&c_rgb), 1, 0);
    pio_sm_init(VGA_PIO, SM_RGB, pio_off_rgb, (&c_rgb));
    pio_sm_set_consecutive_pindirs(VGA_PIO, SM_RGB, VGA_PIN_RGB_BASE,
                                   VGA_PIN_RGB_COUNT, true);

    // ループ回数 - 1 を y に入れる
    pio_sm_put(VGA_PIO, SM_RGB, rgb_gen.y_init);
    pio_sm_exec(VGA_PIO, SM_RGB, pio_encode_pull(false, true));
    pio_sm_exec(VGA_PIO, SM_RGB, pio_encode_out(pio_y, 32));
    return NULL;
}

// タイミングを差し替える。成功なら NULL、駄目なら理由を返して**元のまま**にする
const char *vga_set_timing(const vga_timing_t *t) {
    const char *e = vga_timing_check_pio(t);
    if (e)
        return e;
    // ローレゾ専用のタイミングではフレームバッファを出せない（CLUT 展開は 640 幅で作る）。
    // 黙って半分だけ出すことになるので断る。画面モード側が先に NONE へ落とすこと
    if ((vga_timing_is_native_lowres(t) && (fb_mode != VGA_MODE_NONE)))
        return "a framebuffer cannot be shown at a lowres-only timing (choose screen mode 6 first)";
    const vga_timing_t *old = vga_timing_current();
    const bool running = display_running;
    if (running)
        display_stop();
    vga_timing_set_current(t);
    e = load_pio_programs(t);
    if (e) { // 作れなかったら元へ戻す
        vga_timing_set_current(old);
        load_pio_programs(old);
    }
    if (running)
        display_start();
    return e;
}

void vga_set_mode(vga_mode_t mode) {
    if (((mode != VGA_MODE_NONE) &&
         vga_timing_is_native_lowres(vga_timing_current()))) {
        printf("[vga] a framebuffer cannot be shown at %s\n",
               vga_timing_current()->name);
        return;
    }
#if !SGNANO_PSRAM_FB
    // フレームバッファを組み込んでいないビルドでは NONE 以外を受け付けない。
    // 黙って別のモードになると「切り替えたのに何も変わらない」ことになるので、言って断る。
    if ((mode != VGA_MODE_NONE)) {
        printf(
            "[vga] this build has no framebuffer (rebuild with -DSGNANO_PSRAM_FB=ON)\n");
        return;
    }
#endif
    const bool running = display_running;
    if (running)
        display_stop(); // 表示経路をいったん完全に止める（中途半端な差し替えを避ける）

    fb_mode = mode;
    render_set_mode(mode);

    if (running)
        display_start(); // 初期状態から作り直す
}

void vga_set_palette(unsigned index, uint16_t native_color) {
    render_set_palette(index, native_color);
}

void vga_set_palette_all(const uint16_t *native_colors, unsigned count) {
    render_set_palette_all(native_colors, count);
}

void vga_set_backdrop(uint16_t native_color) {
    render_set_backdrop(native_color);
}
uint16_t vga_get_backdrop(void) {
    return render_get_backdrop();
}

// ---- ラスタオペレーションリスト（2026-10-28）----
// 表示ラインごとの背景色・ローレゾ BG の CLUT/スクロール。アプリ時間にだけ書き換える。
bool vga_raster_ensure(void) {
    if (vga_raster)
        return true;
    vga_raster_t *t = vmem_alloc((sizeof(vga_raster_t) * VGA_V_ACTIVE), 4,
                                 VMEM_PLANE_HIGH, "raster ops");
    if ((!t))
        return false;
    memset(t, 0, (sizeof(vga_raster_t) * VGA_V_ACTIVE));
    __dmb(); // 中身を 0 にしてから描画に見せる
    vga_raster = t;
    return true;
}
// BG2・BG3 の表（2026-11-29、α3）。本の表と同じく上の端から、使い始めたときに取る（変数の本体は lowres.c、vga_raster と同じ）
bool vga_raster_ext_ensure(void) {
    if ((!vga_raster_ensure()))
        return false;
    if (vga_raster_ext)
        return true;
    vga_raster_ext_t *t = vmem_alloc((sizeof(vga_raster_ext_t) * VGA_V_ACTIVE),
                                     4, VMEM_PLANE_HIGH, "raster ops bg2-3");
    if ((!t))
        return false;
    memset(t, 0, (sizeof(vga_raster_ext_t) * VGA_V_ACTIVE));
    __dmb();
    vga_raster_ext = t;
    return true;
}
void vga_raster_reset(void) {
    vga_raster_t *t = vga_raster;
    if (t)
        memset(t, 0, (sizeof(vga_raster_t) * VGA_V_ACTIVE));
    vga_raster_ext_t *e = vga_raster_ext;
    if (e)
        memset(e, 0, (sizeof(vga_raster_ext_t) * VGA_V_ACTIVE));
}
void vga_raster_clear(void) {
    vga_raster_ext_t *e = vga_raster_ext;
    if (e) {
        vga_raster_ext = NULL;
        __dmb();
        vmem_free(e);
    }
    vga_raster_t *t = vga_raster;
    if ((!t))
        return;
    vga_raster = NULL; // 先に描画から外す（返すのはアプリ時間 = 描画の合間）
    __dmb();
    vmem_free(t);
}
void vga_raster_set_backdrop(unsigned y, uint16_t native_color) {
    if (((y >= VGA_V_ACTIVE) || (!vga_raster_ensure())))
        return;
    vga_raster[y].backdrop = native_color;
    vga_raster[y].flags |= VGA_RASTER_BACKDROP;
}
void vga_raster_set_lowres(unsigned y, unsigned plane, unsigned clut, int sx,
                           int sy) {
    if (((y >= VGA_V_ACTIVE) || (plane >= LR_MAX_PLANES)))
        return;
    if ((plane >= 2u)) { // BG2・BG3 は別の表（2026-11-29）
        if ((!vga_raster_ext_ensure()))
            return;
        vga_raster_ext[y].clut[(plane - 2u)] = (uint8_t)clut;
        vga_raster_ext[y].sx[(plane - 2u)] = (int16_t)sx;
        vga_raster_ext[y].sy[(plane - 2u)] = (int16_t)sy;
        vga_raster_ext[y].flags |=
            (((plane == 2u) ? VGA_RASTER_LR2 : VGA_RASTER_LR3));
        return;
    }
    if ((!vga_raster_ensure()))
        return;
    vga_raster[y].clut[plane] = (uint8_t)clut;
    vga_raster[y].sx[plane] = (int16_t)sx;
    vga_raster[y].sy[plane] = (int16_t)sy;
    vga_raster[y].flags |= ((plane ? VGA_RASTER_LR1 : VGA_RASTER_LR0));
}
void vga_set_fb_visible(bool on) {
    render_set_fb_hidden((!on));
}
bool vga_fb_visible(void) {
    return (!render_fb_hidden());
}

// 表示経路（SM + データ/制御ch + リング）を初期状態から動かす。vga_start() と復帰処理で共用する。core0 で走らせる（display_start）
static void display_start_c0(void) {
    // ---- タイミング記述子を反映する（T3）----
    // 表示経路を作り直すここが唯一の反映点。動いている最中に書き換えない
    const vga_timing_t *tm = vga_timing_current();
    tm_v_sync_start = vga_timing_v_sync_start(tm);
    tm_v_sync_end = vga_timing_v_sync_end(tm);
    tm_v_last = (uint16_t)(vga_timing_v_total(tm) - 1);
    tm_v_active = vga_timing_v_active(tm);
    tm_ring_mask = (uint16_t)(tm->ring_lines - 1u);
    tm_csync = ((tm->csync && csync_on));
    hsync_force_low(false);
    // 1ラインの語数は「PIO が出す画素数 / 2」。ローレゾの倍化もここに合わせる
    words_per_line = ((rgb_gen.pixels / 2u));
    // ローレゾの横の幾何（倍化・表示幅・余白）は render_start() が記述子から決める
    build_line_table(tm);
    if (vga_blank_on) {       // 作り直しのあとも消灯を保つ
        vga_blank_on = false; // set_blank が差分で見るので一度戻す
        vga_set_blank(true);
    }

    const uint32_t vtot = vga_timing_v_total(tm);
    vga_line_index = ((vtot - 1u)); // 最初のライン割り込みで 0 になる
    vga_abs_line = ((vtot - 1u));
    // 次に表示するフレームのライン0 の絶対番号は VGA_V_TOTAL。
    // リングの先頭を core0 単独で作ってから、両コアの描画を動かす。
    video_reset(); // フレーム0 の開始が出ている状態にする
    render_start(vtot);

    // 【重要・T6】1ラインの語数はタイミングで変わる（640幅なら320、320幅なら160）。
    // **ここで設定し直さないと、SM が取る画素数と DMA が送る語数が食い違う。**
    // 実際 15kHz（160語）で 320語のまま送っており、余った160語が次のラインへ回って
    // 「奇数ラインだけスロットの使っていない右半分を表示する」状態になった（2026-09-27）。
    dma_channel_set_trans_count(dma_data, words_per_line, false);

    // 制御chの読み出し位置を表の先頭へ戻し、表示ライン0 のデータを先行して TX FIFO へ満たしておく
    dma_hw->ch[dma_ctrl].read_addr = (uint32_t)(&line_table[1]);
    dma_channel_set_read_addr(dma_data, line_table[0], true);
    // TX FIFO が満ちるのを待つ。**上限を設ける**（プロジェクトの決まり）。
    // ここはライン割り込みを止めた状態で回るので、無限に待つと表示が止まったまま戻らない。
    // 実際に、ここで止まって vga_frame_count が進まなくなる状態に陥った（2026-09-24）。
    {
        uint32_t guard = 100000;
        while (((!pio_sm_is_tx_fifo_full(VGA_PIO, SM_RGB)) && guard)) {
            guard--;
            tight_loop_contents();
        }
        if ((!guard))
            vga_start_timeout++;
    }

    pio0_hw->fdebug = ((
        1u << (PIO_FDEBUG_TXSTALL_LSB + SM_RGB))); // 起動前の枯渇フラグをクリア
    irq_set_enabled(PIO0_IRQ_0, true);
    display_running = true;
    // 2つのSMを同時に起動（HSYNC用SMの最初の命令 = t=0）
    pio_enable_sm_mask_in_sync(VGA_PIO, ((1u << SM_HSYNC) | (1u << SM_RGB)));
}

// 表示経路を完全に止める。SM も DMA も初期状態に戻すので、display_start() で作り直せる。
static void display_stop_c0(void) {
    irq_set_enabled(PIO0_IRQ_0, false);
    display_running = false;
    hsync_force_low(false); // 複合同期の固定を外す（VSYNC の最中に止めた場合）
    sio_hw->gpio_set = ((1u << VGA_PIN_VSYNC));
    render_stop(); // core1 を待機させ、core0 の描画IRQを止める
    pio_set_sm_mask_enabled(VGA_PIO, ((1u << SM_HSYNC) | (1u << SM_RGB)),
                            false);
    // 【2026-10-17】止めたままのピンを「同期なし・黒」にする。SM はその場で止まるので、HSYNC のパルスの最中（Low、1 ラインの約 12%）に
    // 止めると、作り直しの間ずっと Low が続き、モニタには長い同期のパルスに見える。RGB も止めた画素の色のまま残る。
    // 止めた位置しだいで、モニタがモードを測り直して見誤り、絵の幅が半分になることがあった（モードの切り替えのときに、たまに。ユーザー報告）
    vga_stop_count++;
    if ((!(sio_hw->gpio_in & (1u << VGA_PIN_HSYNC))))
        vga_stop_hsync_low++;
    pio_sm_exec(
        VGA_PIO, SM_HSYNC,
        (pio_encode_nop() |
         pio_encode_sideset(1, 1))); // side 1 = High（負論理なので同期なし）
    pio_sm_exec(VGA_PIO, SM_RGB, pio_encode_mov(pio_pins, pio_null)); // 黒

    // RP2350 の errata E5 の対策どおり、中止の前に該当チャンネルの enable ビットを落とす
    const uint32_t mask =
        ((((1u << dma_data) | (1u << dma_ctrl)) | render_dma_mask()));
    for (uint ch = 0; (ch < NUM_DMA_CHANNELS); (ch++))
        if ((mask & (1u << ch)))
            hw_clear_bits((&dma_hw->ch[ch].al1_ctrl),
                          DMA_CH0_CTRL_TRIG_EN_BITS);
    dma_hw->abort = mask;
    for (uint32_t guard = 1000000; ((dma_hw->abort & mask) && guard); (guard--))
        tight_loop_contents();
    for (uint ch = 0; (ch < NUM_DMA_CHANNELS); (ch++))
        if ((mask & (1u << ch)))
            hw_set_bits((&dma_hw->ch[ch].al1_ctrl), DMA_CH0_CTRL_TRIG_EN_BITS);

    // SM を初期状態へ。y（1ラインの2ピクセル組数-1）は restart で消える可能性があるので入れ直す
    pio_sm_clear_fifos(VGA_PIO, SM_RGB);
    pio_sm_restart(VGA_PIO, SM_RGB);
    pio_sm_restart(VGA_PIO, SM_HSYNC);
    pio_sm_exec(VGA_PIO, SM_RGB, pio_encode_jmp(pio_off_rgb));
    pio_sm_exec(VGA_PIO, SM_HSYNC, pio_encode_jmp(pio_off_hsync));
    // 【T6 で見つけた不具合】ここは 640幅の「2画素組数 - 1」(319) を固定で入れていた。
    // 生成した RGB プログラムは 1画素ループのこともあり、回数はタイミングで変わる
    // （15kHz の 320幅はたまたま 319 で一致していたが、256幅なら 255 が正しい）。
    pio_sm_put(VGA_PIO, SM_RGB, rgb_gen.y_init);
    pio_sm_exec(VGA_PIO, SM_RGB, pio_encode_pull(false, true));
    pio_sm_exec(VGA_PIO, SM_RGB, pio_encode_out(pio_y, 32));
    pio0_hw->irq = 0xffu; // 取りこぼした IRQ フラグを全部消す
}

// 複合同期の切り替え。タイミングの反映点は display_start() だけなので、作り直して反映する。
// （vga_recover() は使わない。`recover` は「表示経路が死んだ」回数の指標なので混ぜない）
void vga_set_csync(bool on) {
    if ((on == csync_on))
        return;
    csync_on = on;
    if (display_running) {
        display_stop();
        display_start();
    }
}

void vga_start(void) {
    display_start();
}

// 表示経路を止める（vga_start() で再開）。PSRAM へ大量に書く前に呼ぶと、
// 表示用の取得 DMA と QMI を奪い合わずに済む。
void vga_stop(void) {
    if (display_running)
        display_stop();
}
bool vga_running(void) {
    return display_running;
}

// 表示経路を作り直す。ライン同期を失って TX FIFO が毎ライン枯渇するような状態からの復帰用。
// 再同期のあいだ（数ライン）画面が乱れる。core0 のメインループから呼ぶこと。
void vga_recover(void) {
    display_stop();
    display_start();
    stall_run = 0;
    vga_recover_request = 0;
    vga_stall_log_n = 0;
    for (unsigned i = 0; (i < VGA_STALL_SNAP_N); (i++))
        vga_stall_snap_last[i] = 0;
    vga_recover_count++;
}

void vga_print_state(void) {
    unsigned valid = 0;
    for (unsigned i = 0; (i < VGA_RING_LINES); (i++))
        if ((render_slot_ready[i] != 0xFFFFFFFFu))
            valid++;
    // 表示側（リング -> PIO）の状態。ctrl_idx はアドレス表のどこを指しているか（0..524 が正常）
    const uint32_t ctrl_idx =
        (((dma_hw->ch[dma_ctrl].read_addr - (uint32_t)line_table) / 4));
    const uint32_t draddr = dma_hw->ch[dma_data].read_addr;
    uint32_t rslot =
        0xFFFF; // 表示の DMA が読んでいるスロット（番地の表から探す。2026-10-31 からリングは 2 つ）
    for (unsigned i = 0; (i < VGA_RING_LINES); (i++))
        if (((draddr >= (uint32_t)vga_ring_slot[i]) &&
             (draddr < ((uint32_t)vga_ring_slot[i] + (VGA_H_ACTIVE * 2u))))) {
            rslot = i;
            break;
        }
    printf(
        "[vga] disp : ctrl_idx=%u(busy=%d) data_cnt=%u(busy=%d) data_slot=%u rgb_pc=%u(base=%u) txlevel=%u\n",
        (unsigned)ctrl_idx, (int)dma_channel_is_busy(dma_ctrl),
        (unsigned)dma_hw->ch[dma_data].transfer_count,
        (int)dma_channel_is_busy(dma_data), (unsigned)rslot,
        (unsigned)VGA_PIO->sm[SM_RGB].addr, (unsigned)pio_off_rgb,
        (unsigned)pio_sm_get_tx_fifo_level(VGA_PIO, SM_RGB));
    printf(
        "[vga] state: line=%u abs=%u ring_valid=%u/%u irq_en=%d start_timeout=%u\n",
        (unsigned)vga_line_index, (unsigned)vga_abs_line, valid,
        (unsigned)VGA_RING_LINES, (int)display_running,
        (unsigned)vga_start_timeout);
    {
        const volatile uint32_t *k = vga_snap_ok;
        printf(
            "[vga] snap ok (line%u): ctrl_idx=%u (line+%d) data_cnt=%u txlevel=%u rgb_pc=%u\n",
            (unsigned)VGA_SNAP_OK_LINE, (unsigned)k[1], (int)(k[1] - k[0]),
            (unsigned)k[2], (unsigned)k[3], (unsigned)k[4]);
    }
    if (vga_stall_log_n) {
        printf("[vga] stall lines:");
        const unsigned n = vga_stall_log_n,
                       k0 = (((n > VGA_STALL_LOG) ? (n - VGA_STALL_LOG) : 0u));
        for (unsigned i = k0; (i < n); (i++))
            printf(" %u", (unsigned)vga_stall_lines[(i % VGA_STALL_LOG)]);
        printf("\n");
        const volatile uint32_t *f = vga_stall_snap_first,
                                *l = vga_stall_snap_last;
        printf(
            "[vga] stall snap first: line=%u ctrl_idx=%u (line+%d) data_cnt=%u txlevel=%u rgb_pc=%u rendering=%u\n",
            (unsigned)f[0], (unsigned)f[1], (int)(f[1] - f[0]), (unsigned)f[2],
            (unsigned)f[3], (unsigned)f[4], (unsigned)f[5]);
        if ((l[0] || l[1]))
            printf(
                "[vga] stall snap 32th : line=%u ctrl_idx=%u (line+%d) data_cnt=%u txlevel=%u rgb_pc=%u rendering=%u\n",
                (unsigned)l[0], (unsigned)l[1], (int)(l[1] - l[0]),
                (unsigned)l[2], (unsigned)l[3], (unsigned)l[4], (unsigned)l[5]);
    }
    render_print_state();
    video_print_state();
}

void vga_print_info(void) {
    // いまのタイミング記述子から出す（固定の 640x480 の定数ではなく）
    const vga_timing_t *ct = vga_timing_current();
    uint32_t sys = clock_get_hz(clk_sys);
    double dot = (((double)sys / ct->clks_per_dot));
    double hf = ((dot / vga_timing_h_total(ct)));
    double vf = ((hf / vga_timing_v_total(ct)));
    enum vreg_voltage v = vreg_get_voltage();

    const char *vs =
        (((v == VREG_VOLTAGE_1_30)
              ? "1.30V"
              : ((v == VREG_VOLTAGE_1_20)
                     ? "1.20V"
                     : ((v == VREG_VOLTAGE_1_15)
                            ? "1.15V"
                            : ((v == VREG_VOLTAGE_1_10) ? "1.10V" : "?")))));
    printf("[vga] core voltage : %s (raw 0x%02x)\n", vs, (unsigned)v);
    printf("[vga] clk_sys      : %.3f MHz\n", (sys / 1e6));
    printf("[vga] timing       : %s%s\n", ct->name,
           (tm_csync ? " (composite sync on HSYNC)" : ""));
    printf("[vga] RGB DAC      : %s\n",
           (SGNANO_RGB_MSB_FIRST
                ? "old board (GP1 = R0 = MSB, SGNANO_RGB_MSB_FIRST=ON)"
                : "new board (GP1 = R4 = LSB)"));
    printf("[vga] dot clock    : %.3f MHz (%u sysclk/dot)\n", (dot / 1e6),
           (unsigned)ct->clks_per_dot);
    printf("[vga] horizontal   : %.3f kHz (total %u dots)\n", (hf / 1e3),
           (unsigned)vga_timing_h_total(ct));
    printf("[vga] vertical     : %.3f Hz (total %u lines)\n", vf,
           (unsigned)vga_timing_v_total(ct));
    // 組み立てた HSYNC プログラムの中身（T6）。記述子どおりか一目で分かるように出す
    printf(
        "[vga] hsync built  : %u words, line %u clk, sync %u clk, irq4 @%u clk\n",
        hsync_gen.n, (unsigned)hsync_gen.cycles_total,
        (unsigned)hsync_gen.cycles_sync, (unsigned)hsync_gen.irq4_at);
    printf(
        "[vga] rgb built    : %u words, %u px x %u clk = %u clk (%u px/loop, y=%u)\n",
        rgb_gen.n, (unsigned)rgb_gen.pixels, (unsigned)rgb_gen.cycles_per_px,
        (unsigned)(rgb_gen.pixels * rgb_gen.cycles_per_px),
        (unsigned)rgb_gen.px_per_loop, (unsigned)rgb_gen.y_init);
    printf("[vga] PIO0 program : hsync @%u (SM%d), rgb @%u (SM%d)\n",
           pio_off_hsync, SM_HSYNC, pio_off_rgb, SM_RGB);
    printf("[vga] DMA channel  : data=%u ctrl=%u\n", dma_data, dma_ctrl);
    {
        const vga_timing_t *t = vga_timing_current();
        printf(
            "[vga] ring         : %u lines, lead %u (allocated %u), %u words/line, v_repeat %u\n",
            t->ring_lines, t->ring_lead, (unsigned)VGA_RING_LINES,
            (unsigned)words_per_line, t->v_repeat);
    }
    const char *mn =
        (((fb_mode == VGA_MODE_RGB555)
              ? "RGB555 (16bpp)"
              : ((fb_mode == VGA_MODE_CLUT8)
                     ? "CLUT8 (8bpp, 256 colors)"
                     : ((fb_mode == VGA_MODE_CLUT4)
                            ? "CLUT4 (4bpp, 16 colors)"
                            : "NONE (backdrop only, no PSRAM fetch)"))));
    printf("[vga] framebuffer  : %s, %u B/line, %u KB total\n", mn,
           (unsigned)vga_mode_stride(fb_mode),
           (unsigned)((vga_mode_stride(fb_mode) * VGA_V_ACTIVE) / 1024));
    render_print_info();
}
