// sgnano 起動処理とアプリのループ
// 【2026-10-17】core0 はベアメタル（ライン割り込み・描画・音）、core1 は M33BEATOS（src/rtos/、SPEC_m33beatos.md）。
//   core0: クロック/電圧設定 -> stdio -> PSRAM -> 映像・テキスト -> 音源・DDC・マウスカーソル -> core1 を起こす -> 描画のループ
//   core1: M33BEATOS -> 描画の手伝いのタスク（優先度 0）とアプリのタスク。アプリのタスクが USB の初期化（割り込みはこのコアにつながる）
//          -> 表示の開始（core0 に頼む）-> 画面モード -> ウォッチドッグ -> アプリのループ
// ラインバッファの生成は core0 と core1 の手伝いがペア単位で分担する（src/video/render.c）。
//
// 【2026-10-02 のリファクタリング】キー処理・ステータス行・報告・診断ループは src/app/ へ移した。
// ここに残すのは「起動の順序」と「アプリのループの段取り」だけ。
// ループの段取りは SPEC_lowres_2core.md §3.3 の決まりどおり:
//   描画終了を待つ -> [アプリ時間] 表示資源を書き換える -> 開始 -> [開始後] 自分の変数だけを触る

#include <stdio.h>
#include "gfx/gfx_sys.h"
#include "pico/stdlib.h"
#if LIB_PICO_STDIO_USB
#include "pico/stdio_usb.h"
#endif
#include "hardware/vreg.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"
#include "video/vga.h"
#include "video/screen.h"
#include "video/video.h"
#include "fs/fsvol.h"
#include "video/testpattern.h"
#include "video/font.h"
#include "video/text.h"
#include "video/ddc.h"
#include "backpack/backpack.h"
#include "board/board.h"
#include "midi/midi.h"
#include "psram/psram.h"
#include "audio/audio.h"
#include "audio/sndmgr.h"
#include "audio/sndseq.h"
#include "input/usbkbd.h"
#include "input/msc512.h"
#include "input/usbpart.h"
#include "input/usbufi.h"
#include "input/usbfat.h"
#include "mem/appmem.h"
#include "ruby/rbfs.h"
#include "sgx/sgx_store.h"
#include "input/usblog.h"
#include "input/usbfix.h"
#include "input/ansikey.h"
#include "input/keycode.h"
#include "input/sgremote.h"
#include "input/uartcon.h"
#include "app/crumb.h"
#include "app/crash.h"
#include "sgx/sgx.h"
#include "hardware/ticks.h"
#include "hardware/structs/ticks.h"
#include "input/uartraw.h"
#include "app/app.h"
#include "app/banner.h"
#include "app/banner_job.h"
#include "release.h"
#include "storage/sysdisk.h"
#include "storage/vimg.h"
#include "app/rtcsave.h"
#include "net/ecm.h"
#include "video/mcursor.h"
#include "mem/vmem.h"
#include "filer/filer.h"
#include "filer/fview.h"
#include "filer/fstartup.h"
#include "filer/ime.h"
#include "filer/fcdviz.h"
#include "audio/music/music.h"
#include "video/lowres.h"
#include "video/render.h"
#include "core0/c0task.h"
#include "pico/multicore.h"
#include "m33beatos.h"
#include "mb_port.h"
#include "mod/dynload.h"

// 302.4MHz = 12MHz x 126 (VCO 1512MHz) / 5 / 1
#ifndef SGNANO_CORE_VOLTAGE
#define SGNANO_CORE_VOLTAGE VREG_VOLTAGE_1_30 // 診断用に CMake から上書き可能
#endif
#ifndef SGNANO_AUDIO_VOICES
#define SGNANO_AUDIO_VOICES                                                    \
    6 // 接続している PT8211 の数（1..6）。CMake で上書き可能
#endif
// ---- ウォッチドッグ（既定値は app/app.h）----
// アプリのループが回らなくなったらチップをリセットする。
// USB の列挙（特にハブ経由）が TinyUSB の中で止まると、表示は割り込みとDMAで動き続けるのに
// アプリだけが永久に止まる、という分かりにくい状態になるため。
// 0 で無効。`pause_on_debug` は true にしてあるので、デバッガで止めている間は作動しない。

#ifndef SGNANO_KBD_LAYOUT
#define SGNANO_KBD_LAYOUT                                                      \
    USBKBD_LAYOUT_US // CMake の -DSGNANO_KBD=JIS で変えられる
#endif
#ifndef SGNANO_VIDEO_MODE
// 起動時のフレームバッファ形式。
// 【2026-10-05 から RGB555 が既定】起動直後のアプリはファイラー（モード2 = テキスト + RGB555、FB は黒）。
// テスト用アプリ（F10）は従来どおりモード5（NONE）で始める（CD の再生は PSRAM を使うので、FB を表示しないモードで）。
#define SGNANO_VIDEO_MODE VGA_MODE_RGB555
#endif
#if !SGNANO_PSRAM_FB
#undef SGNANO_VIDEO_MODE
#define SGNANO_VIDEO_MODE VGA_MODE_NONE // FB 無しのビルドでは NONE しかない
#endif
#define SYS_VCO_HZ (1512u * MHZ)
#define SYS_POSTDIV1 5
#define SYS_POSTDIV2 1

#ifndef SGNANO_DIAG_NO_OVERCLOCK
static void clocks_setup(void) {
    // 1.30V は VREG_VOLTAGE_MAX と同値のため、電圧リミット解除は不要
    vreg_set_voltage(SGNANO_CORE_VOLTAGE);
    sleep_ms(10); // 電圧安定待ち
    set_sys_clock_pll(SYS_VCO_HZ, SYS_POSTDIV1, SYS_POSTDIV2);
    // clk_peri は clk_sys から切り離し、USB PLL の 48MHz に固定する
    clock_configure(clk_peri, 0,
                    CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLKSRC_PLL_USB,
                    (48 * MHZ), (48 * MHZ));
}
#endif

// テキスト面のデモは app/status.c

void
    *app_fb; // 書き込みページ（PSRAM 非キャッシュ窓）。CPU の描画も同じ窓で行う

// ---- FB のページ（2026-11-24 動的確保化）: 最大 4 ページ（各 600KB）。PSRAM の低位先頭（VMEM_PLANE）から確保し、解放可能 ----
// 表示ページの差し替えは描画の取り出し元を変えるだけ（render.c はラインごとに読む）。アプリ時間に呼ぶので、次のフレームの頭から変わる
#define FB_PAGES APP_FB_MAX_PAGES
#define FB_PAGE_BYTES ((size_t)VGA_H_ACTIVE * VGA_V_ACTIVE * 2u)
static void *fb_page[FB_PAGES];
static unsigned fb_npages, fb_disp_i, fb_write_i;
static size_t fb_page_bytes; // 1 ページの大きさ（600/300/150KB）
static bool psram_ready;
bool app_fb_needs_wallpaper;
unsigned app_fb_pages(void) {
    return fb_npages;
}
size_t app_fb_page_bytes(void) {
    return fb_page_bytes;
}
unsigned app_fb_disp(void) {
    return fb_disp_i;
}
unsigned app_fb_write(void) {
    return fb_write_i;
}
bool app_fb_is_allocated(void) {
    return ((fb_npages > 0));
}
void *app_fb_page(unsigned p) {
    return (((p < fb_npages) ? fb_page[p] : NULL));
}
void app_fb_set_disp(unsigned p) {
    if (((p < fb_npages) && fb_page[p])) {
        fb_disp_i = p;
        vga_set_framebuffer(fb_page[p]);
    } else if ((!fb_npages)) {
        fb_disp_i = 0;
        vga_set_framebuffer(NULL);
    }
}
void app_fb_set_write(unsigned p) {
    if (((p < fb_npages) && fb_page[p])) {
        fb_write_i = p;
        app_fb = fb_page[p];
    } else if ((!fb_npages)) {
        fb_write_i = 0;
        app_fb = NULL;
    }
}

// 【2026-12-05、監査 M2-13】FB の取り直し・返しは 1 度に 1 つのタスクだけ（アプリ・ファイラー・
// PNG の表示など、いくつものタスクから呼ばれ、ページの表と数を同時に書き換えうる）。
// RTOS が動く前（起動の途中）と割り込みの中では取らない
#include "rtos/m33beatos.h"
#include "rtos/mb_port.h"
static mb_mutex_t fb_mx;
static volatile bool fb_mx_ready;
static bool fb_lock(void) {
    if ((((get_core_num() != 1u) || (!mb_self())) || mb_port_in_isr()))
        return false; // RTOS のタスクは core1 だけ
    if ((!fb_mx_ready)) {
        const uint32_t irq = save_and_disable_interrupts();
        if ((!fb_mx_ready)) {
            mb_mutex_init((&fb_mx), "fb pages");
            fb_mx_ready = true;
        }
        restore_interrupts(irq);
    }
    mb_mutex_lock_always((&fb_mx));
    return true;
}
static void fb_unlock(bool held) {
    if (held)
        (void)mb_mutex_unlock((&fb_mx));
}
static bool app_fb_alloc_locked(unsigned want_pages, size_t page_bytes);
static bool app_fb_free_locked(void);
bool app_fb_alloc(unsigned want_pages, size_t page_bytes) {
    const bool held = fb_lock();
    const bool ok = app_fb_alloc_locked(want_pages, page_bytes);
    fb_unlock(held);
    return ok;
}
bool app_fb_free(void) {
    const bool held = fb_lock();
    const bool ok = app_fb_free_locked();
    fb_unlock(held);
    return ok;
}

static bool app_fb_alloc_locked(unsigned want_pages, size_t page_bytes) {
#if !SGNANO_PSRAM_FB
    (void)want_pages;
    (void)page_bytes;
    return false;
#else
    if ((!psram_ready))
        return false;
    if ((page_bytes == 0u))
        page_bytes = FB_PAGE_BYTES; // 既定は RGB555 の 1 ページ
    if (((want_pages == 0u) || (want_pages > FB_PAGES)))
        want_pages = FB_PAGES;
    if (((fb_npages > 0u) && (fb_page_bytes != page_bytes)))
        return false; // 大きさが違うときは先に app_fb_free する
    if ((fb_npages >= want_pages))
        return true;
    static const char *const page_name[FB_PAGES] = {
        "framebuffer 0", "framebuffer 1", "framebuffer 2", "framebuffer 3"};
    const unsigned prev = fb_npages;
    while ((fb_npages < want_pages)) {
        void *p =
            pmem_alloc(page_bytes, 32, VMEM_PLANE, page_name[fb_npages]);
        if ((!p))
            break;
        // 新規確保ページを黒クリア（表示 DMA 停止中または未使用ページのため競合しない）
        uint32_t *w = (uint32_t *)p;
        const size_t words = (page_bytes / 4u);
        for (size_t i = 0; (i < words); (i++))
            w[i] = 0u;
#if SGNANO_WATCHDOG_MS
        watchdog_update();
#endif
        fb_page[(fb_npages++)] = p;
    }
    if ((fb_npages == 0u))
        return false;
    fb_page_bytes = page_bytes;
    if ((prev == 0u)) {
        fb_disp_i = 0u;
        fb_write_i = 0u;
        app_fb = fb_page[0];
        vga_set_framebuffer(app_fb);
        app_fb_needs_wallpaper = true;
    }
    printf("[fb] allocated %u page(s) (%lu KB) at 0x%08lx\n", fb_npages,
           (unsigned long)(((size_t)fb_npages * page_bytes) / 1024u),
           (unsigned long)(uintptr_t)fb_page[0]);
    return true;
#endif
}

static bool app_fb_free_locked(void) {
#if !SGNANO_PSRAM_FB
    return true;
#else
    if ((fb_npages == 0u))
        return true;
    // 表示中・DMA 取得中・借用中・PNG 書き込み中は解放を拒否する
    if (((vga_get_mode() != VGA_MODE_NONE) || vga_fb_visible()))
        return false;
    if ((sgx_fb_borrowed() || fpng_active()))
        return false;
    vga_set_framebuffer(NULL);
    __dmb();
    app_fb = NULL;
    for (unsigned i = 0; (i < fb_npages); (i++)) {
        if (fb_page[i]) {
            pmem_free(fb_page[i]);
            fb_page[i] = NULL;
        }
    }
    fb_npages = 0u;
    fb_page_bytes = 0u;
    fb_disp_i = 0u;
    fb_write_i = 0u;
    app_fb_needs_wallpaper = false;
    printf("[fb] released framebuffer (PSRAM free %lu KB, largest %lu KB)\n",
           (unsigned long)(pmem_free_total() / 1024u),
           (unsigned long)(pmem_free_largest() / 1024u));
    return true;
#endif
}

// 画面モードの切り替えで、表示を止めている間に呼ばれる（screen.c から）。
// フレームバッファを使うモードへ移るときにテストパターンを描く
bool
    app_fb_keep; // true の間は、FB の形式を切り替えてもテストパターンを描かない（PNG を表示するとき）
static void fb_prepare_pattern(vga_mode_t m) {
    if ((app_fb && (!app_fb_keep)))
        testpattern_render(app_fb, m);
}

// ============================ 起動 ============================

static void boot(void) {
    vmem_init_default(); // 表示用メモリのアリーナ（.bss の終わり〜SRAM の末尾）
    app_boot_reason_capture(); // バナーでも出すので取っておく
    printf("[boot] start%s\n", app_boot_reason_text());
    board_detect(); // C / F の GP30/31 KEY 判定（PSRAM・VGA・音声より前。2026-11-10）
    backpack_init(); // バックパックの I2C（F: GP46/47、C: GP32/33。2026-12-01）
    midi_init();     // C ボードの UART1 GP42/43 MIDI（2026-11-11）
    usblog_boot(((watchdog_hw->reason & WATCHDOG_REASON_TIMER_BITS) !=
                 0));       // 止まった起動の USB の経過を出す
    app_boot_crumb_print(); // 止まった起動がどの段階にいたか
    crash_boot_print(); // panic・HardFault で止まったなら、その記録（app/crash.c、2026-10-24）
    usbtrace_boot(); // 前の起動の USB の出来事の記録を usbtrace_prev へ（usbfix.c、2026-10-24）
    // PSRAM のアリーナ（P6、2026-10-04）。FB は起動時に PSRAM 先頭から動的確保（VMEM_PLANE、2026-11-24）
    if (psram_init()) {
        pmem_init_default();
        psram_ready = true;
        printf("[boot] psram ok\n");
#if SGNANO_PSRAM_FB
        (void)app_fb_alloc(FB_PAGES, 0u);
        printf("[boot] framebuffer: %u pages (at 0x%08lx)\n", fb_npages,
               (unsigned long)(uintptr_t)fb_page[0]);
#endif
    } else {
        printf("[boot] psram FAILED -- no framebuffer, no CD playback\n");
    }
    vga_init();
    vga_set_mode(SGNANO_VIDEO_MODE);
    vga_set_framebuffer(app_fb);
    sysdisk_init(); // システムのドライブ S:（2026-10-24）。表示を始める前に確かめ、だめならフォーマット（core1 はまだ）
    rtcsave_boot(); // S: に残した時刻から時計を合わせる（2026-11-16、RTC が無いので）

    // テキストプレーン（80x30、8x16セル）。フォントはフラッシュ末尾4MBの EmbFont16 ROM
    vga_set_backdrop(RGB(0, 0, 8)); // VGA_MODE_NONE の背景色（濃い青）

    font_init();
    text_init();
    text_clear(TATTR_CLEAR);
    filer_init();
    filer_hold(
        true); // 起動時のバナー（8 秒）の間はファイラーを描かない（2026-10-10）
    text_refresh(0); // 全セルを一括展開（表示開始前なので競合しない）

    printf("[boot] text ok\n");
    printf(
        "[boot] %s\n",
        SGNANO_RELEASE_NAME); // S: のログが落ち着いてから出す（A2、2026-11-17）
    printf("[boot] build %s, SGX ABI %u.%u\n", SGNANO_BUILD_ID,
           (unsigned)SGX_ABI_MAJOR, (unsigned)SGX_ABI_MINOR);
    // ローレゾ面はテスト用アプリ（F10）に入ったときに開く（ファイラーは使わない。約185KB をアリーナに残す）
    // USB はアプリのタスク（core1）で始める（boot_core1）

#if !SGNANO_DIAG_USB_ONLY
#if SGNANO_AUDIO_ENABLE
    // 音源（PT8211）。PSRAM は使わず SRAM 上の波形テーブルのみ参照する。
    // 【2026-10-09】映像を始める前に（audio_init はフラッシュに置いた。FB を表示してから走らせると表示が乱れた: 起動直後に underrun 371）
    // 【2026-11-02】DDC はハード I2C1 へ移したが、音源はユーザー判断で 4CH のまま（PIO2 は空いたまま）
    // 【2026-12-01】F ボードは PT8211 を載せない。音を始めず、GP18〜29 も触らない。
    // sndmgr は声 0 で初期化して、Sound / Music の口が固まらないようにする。
    if (board_has_audio()) {
        audio_init(SGNANO_AUDIO_VOICES);
        audio_mute_all(
            true); // 起動直後は鳴らさない（試験のメロディはテスト用アプリに入ったときに）
    }
    sndmgr_init(); // 発音マネージャ（2026-10-18、core0 のタイマーの割り込み。Ruby の Sound が使う）
#endif

    // EDID/DDC は新基板のハンダ確認までオフ（2026-11-02 ユーザー指示）。コードは src/video/ddc.c に残す。
    // ddc_wiring_test(); if (ddc_init()) ddc_report();
    if (board_has_ddc())
        ddc_park_pins(); // P ボード用。F / C は GP30/31 を DDC に使わない（2026-12-01）
    mcursor_init(); // マウスカーソル（2026-10-10。マウスがつながったら出す）。映像を始める前に
    // （始めた直後に置くと、起動のたびに underrun が約 400 出た）
#endif
}

// 描画の終わりを待つ間（video.c の idle hook）: 眠ってほかのタスク（USB・Ruby・UART）に譲る（2026-10-23）
static void app_wait_idle(void) {
    (void)mb_sleep_us(100);
}

// core1 のアプリのタスクの始め（2026-10-17）。割り込みを使うものはここで（割り込みは呼んだコアの NVIC につながる）
static void boot_core1(void) {
    // USB HID キーボード（ホスト）。OTG ケーブルでキーボードを直結する
    usbkbd_init(SGNANO_KBD_LAYOUT);
    // 【2026-10-23】描画の終わりを待つ間の USB の処理は、USB のタスク（優先度 7）が受け持つ。待つ間は usb_lock を手放して眠る
    usbtask_start();
    usb_delay_unlock =
        true; // 起動バナーの間は TinyUSB の待ちで usb_lock を手放す（banner_end が下ろす。2026-11-16）
    ecm_task_start(); // LAN のタスク（2026-10-23）
    // 数える役（2026-10-23）: 1 秒ごとに各タスクの走り出した回数・数えた回数・走った時間を 100 秒分の環へ（mb_prof）。
    // 優先度 1 = 描画の手伝いの次。ほかのタスクが固まっても時間で起きて書けるので、止まる直前まで残る
    static uint32_t prof_stack[256] __attribute__((aligned(8)));
    (void)mb_prof_start(
        1000000u, 2u, prof_stack,
        sizeof prof_stack); // 優先度 2（2026-11-20 に 10 までを 2 倍にした。間の奇数は後から入れるタスク用）
    video_set_idle_hook(app_wait_idle);
    printf("[boot] usb ok\n");
#if SGNANO_DIAG_USB_ONLY
    // 切り分け用: 映像を起動しない（ライン割り込みも描画も走らない）。
    // 「映像が同時に動いていること」が USB の不調の原因かを見分けるため。
    printf("[boot] VGA NOT started (SGNANO_DIAG_USB_ONLY)\n");
#else
    vga_start(); // core0 に頼む（ライン割り込みは core0）
    printf("[boot] vga started\n");
    // 画面モードの合成層（T5）。【2026-10-10】起動時はバナー（8 秒）のあいだモード1（テキストのみ。ユーザーの指定）。
    // 終わったらファイラーの「テキスト + RGB555」= モード2 にする（banner_end）
    screen_set_fb_prepare(fb_prepare_pattern);
    {
        // 【2026-11-16】バナーの間はモード 5（テキスト + ローレゾ）でオブジェクトの星を出す（HANDOFF_banner_2026-11-16.md）。
        // 【2026-12-04 ユーザー指示】モード 8（テキスト + ローレゾ + M7）
        // にし、星はオブジェクトの回転で回す。絵が 1 枚になったのでパターン
        // は 32KB。モード 8 は BG が 1 面以上要るので 1 面で開く（BG は
        // 出さない）。モード 8 にできなければモード 5。
        // ローレゾ面は自分で開く（screen_set_mode に任せると 128KB から試す）。
        // 取れなければモード 1 のまま星なしで続ける。
        // 【訂正 2026-12-04】以前ここに書いた「64KB・BG 0 面」は 11/27 の
        // モード 5 のときのもの（いまは下の 32KB・BG 1 面・BJOB_PALETTES 本）
        const lr_config_t lc = {
            ((32u * 1024u)), 1u,
            BJOB_PALETTES}; // パレットは星の色の数（2026-11-16: パステルの 7 色 + 元の色）
        const char *le = lr_open((&lc));
        // 【2026-11-27】ローレゾ面（連続した約 83KB。VGM の合成の貸せる区画とつながった空きに入る）を開いたらすぐ、バナーが使う行の
        // グリフ（1 行 1,280 B）を取っておく。描くときに取りに行くと、そのころには LAN などが SRAM を取っていて足りず（空き 1.9KB）、
        // 11 行で止まって免責の後ろの行が出なかった（ユーザー報告）。先に取ると空きが細切れになり、ローレゾ面が取れなかった。
        // ファイラーの一覧（11KB）はバナーのあとに読む（filer.c の request_list）。行: 2〜4（題字）・6〜9・11・13〜21・27・29
        const unsigned kept = text_keep_rows(BANNER_TEXT_ROWS);
        printf("[banner] kept %u of 19 glyph rows for the banner\n", kept);
        if (le)
            printf("[banner] no lowres plane for the stars: %s\n", le);
        const bool stars = (((!le) && bjob_start()));
        const char *e =
            screen_set_mode((stars ? SCREEN_TEXT_LR_M7 : SCREEN_TEXT));
        if ((e && stars)) {
            printf("[banner] mode 8: %s -- mode 5 instead\n", e);
            e = screen_set_mode(SCREEN_TEXT_LR);
        }
        if (e)
            printf("[scr] %s\n", e);
        else
            screen_print();
        if ((stars && (!e))) {
            lr_ctrl.bg_enable[0] = ((
                lr_ctrl.bg_enable[1] =
                    false)); // マップは 0 = 星の絵の先頭を指すので、BG を出すとゴミが敷き詰められる
            lr_ctrl.obj_enable = true;
            lr_ctrl.sx[0] =
                ((lr_ctrl.sy[0] = ((lr_ctrl.sx[1] = ((lr_ctrl.sy[1] = 0))))));
        } else if ((!le)) {
            bjob_stop();
            (void)lr_close();
        }
    }
#endif

#if SGNANO_WATCHDOG_MS
    watchdog_enable(SGNANO_WATCHDOG_MS,
                    true); // アプリのループが止まったらリセットする
    printf("[boot] watchdog enabled: %u ms\n", (unsigned)SGNANO_WATCHDOG_MS);
#endif
}

// 【2026-10-17】テスト用アプリ（F10、モード5・ローレゾのデモ・試験のメロディ・診断キー）は外した（ユーザー指示）。試しは mruby で行う
// （samples/ruby/testapp/）。アプリはファイラーだけ

// ============================ アプリのループ ============================

// 【2026-10-23】負の値はどれも「キーが無い」（PICO_ERROR_TIMEOUT は -2、uartcon・ansikey は -1 を返す。-1 を「ある」と数えていて、
// 前のキーの修飾つきの形のまま毎周ファイラーへ渡し、F5 1 回で区画の読み直しが毎フレーム走った）
static int pending_key = PICO_ERROR_TIMEOUT;
bool
    app_key_from_uart; // いまのキーは UART から来た（2026-10-24。Doom は USB キーボードの押下を直に見るので、UART の分だけを受ける）
static int
    pending_rich; // 同じキーの修飾キーつきの形（keycode.h の KEY_MOD_*。ファイラーの一覧が見る。2026-10-18）
static uint32_t loop_t0,
    loop_max_us; // アプリのループ1周の時間（ウォッチドッグの余裕を見るため）
static uint32_t app_us_max; // アプリ時間の長さ（描画終了 -> 開始）の最大値

static void loop_timing(void) {
    const uint32_t now = time_us_32();
    const uint32_t dt = ((now - loop_t0));
    loop_t0 = now;
    if ((dt > loop_max_us))
        loop_max_us = dt;
    if ((dt > 200000))
        printf("[wdt] slow loop: %u us\n", (unsigned)dt);
}

// ---- 起動時のバナー（2026-10-10）: テキスト面に 8 秒（2026-10-18 に 20 秒から）出してからファイラーへ。キーを押せばすぐ切り替える ----
static bool banner_on = true;
static uint32_t banner_t0;
static unsigned banner_shown =
    (~0u); // 出している残り秒（~0 = まだ描いていない）
static uint32_t
    banner_anim_t; // タイトルの「Ａ」を回した時刻（250ms ごと。2026-10-29）
// 終える: モード1 -> モード2（FB は起動時に黒で消したまま。テストパターンは描かない）。表示経路を作り直したら true
static bool banner_end(bool by_key) {
    banner_on = false;
    usb_delay_unlock =
        false; // TinyUSB の待ちで usb_lock を手放すのはバナーの間だけ（usbhost.c）
    bjob_stop(); // 星を消す（2026-11-16）
    (void)text_keep_rows(
        0); // バナーの行の取り置きをやめる（下の text_trim で返る。2026-11-27）
    text_clear(TATTR_CLEAR);
    filer_hold(false);
    app_fb_keep = true;
    const char *e = screen_set_mode(SCREEN_TEXT_FB);
    app_fb_keep = false;
    if (e)
        printf("[boot] could not switch to mode 2: %s\n", e);
    if (lr_is_open()) { // バナーの星の面を返す（screen_set_mode は使わない面を閉じない。ファイラーの一覧の SRAM のため）
        lr_ctrl.enable = false;
        const char *le = lr_close();
        if (le)
            printf("[banner] lowres close: %s\n", le);
    }
    // 字の無い行の字の形の置き場を返す（2026-11-16）。起動の時点では空きが足りず、星の面が VGM の合成の区画（貸せる区画）を
    // 借りていて、バナーの間に取った字の形もその中に入る。残すと区画が貸せる状態に戻れず、ファイラーの一覧がその空きに入って
    // WAV の書き出し・VGM の再生が「no SRAM for the VGM engine」で断られた。画面は上で消してあるので、返すとまるごと空く
    text_trim();
    filer_release_sram(); // ファイラーの一覧・下書きの置き場も返す（起動のときに区画の中に取られている。読み直すときに別の所へ取り直す）
    fstartup_start(); // バナーが終わってから Startup.cfg を読む（2026-11-07）
    if (by_key)
        fstartup_skip(); // バナー中のキーは自動起動のキャンセル（復旧経路）
    (void)filer_task_start(); // ファイラーを独立タスクで始める（2026-11-03）
    return true;
}
static bool banner_tick(void) {
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if ((!banner_t0))
        banner_t0 = ((now ? now : 1u));
    const uint32_t el = ((now - banner_t0));
    if ((el >= (BANNER_SECONDS * 1000u))) {
        // 【2026-10-10】USB の機器がつながったばかり（列挙の最中）なら少し待つ（最長 +10 秒）。列挙が遅れて起動から 20 秒前後にずれ込むと、
        // モード 2 への作り直しと重なり（tuh_task が 0.46 秒ずつ止まる）、表示が乱れて自動の作り直しが走った（積み残し 25）
        const bool enumerating =
            ((usblog_attach_ms && ((now - usblog_attach_ms) < 3000u)));
        if (((!enumerating) || (el >= ((BANNER_SECONDS + 10u) * 1000u))))
            return banner_end(false);
        return false;
    }
    const unsigned left = ((BANNER_SECONDS - (el / 1000u)));
    bjob_run(); // 星（2026-11-16。OAM はアプリ時間に書く）
    if (((left != banner_shown) && (video_app_us_left() >= 1000u))) {
        const bool full = ((banner_shown == (~0u)));
        banner_draw(left, ((el >= (BANNER_SPEC_SECONDS * 1000u)) ? 1u : 0u),
                    full);
        banner_shown = left;
        if (full)
            banner_anim_t = now;
    }
    // 「Ａ」は前もって描いたセルを写すだけなので、残りの時間の下限は小さくてよい（2026-11-27。以前は 300µs 未満の回を飛ばし、間合いも揺れた）
    if ((((banner_shown != (~0u)) && ((now - banner_anim_t) >= 250u)) &&
         (video_app_us_left() >= 60u))) {
        banner_anim_t = now;
        banner_anim(); // タイトルの「Ａ」を 90 度回す（2026-10-29）
    }
    return false;
}

// アプリ時間: 表示資源（FB・CLUT・テキストVRAM・ローレゾ）を書き換えてよい。最後に「開始」を出す
static void app_time(void) {
    const uint32_t app_t0 = time_us_32(); // キー処理も含めて測る
    if (ime_initializing()) { // IME の作成中はキーと画面を進めない（USB 待ちでウォッチドッグを止めない）
        filer_global_time();
#if !SGNANO_DIAG_USB_ONLY
        video_start_frame();
#endif
        return;
    }
    if (((pending_key >= 0) &&
         banner_on)) { // バナーの間: どのキーでもファイラーへ（キーは使わない）
        pending_key = PICO_ERROR_TIMEOUT;
        if (banner_end(true))
            return; // 表示経路を作り直したフレームは何もしない。自動起動もキャンセル
    }
    if ((pending_key >= 0)) {
        if (filer_task_active()) {
            filer_task_post_key(pending_key,
                                pending_rich); // ファイラータスクへ
        } else {
            const bool rebuilt = filer_key(
                pending_key, pending_rich); // シェル・言語・フォールバック
            if (rebuilt) {
                pending_key = PICO_ERROR_TIMEOUT;
                return;
            }
        }
        pending_key = PICO_ERROR_TIMEOUT;
        // 【2026-11-26】シェル・言語実行中は UART コンソールに溜まったキーを 1 フレームあたり複数文字まとめて汲み上げ、
        // 長いコマンド行の高速送信・ペースト時の文字落ちを防ぐ（1 フレーム 1 文字だと 60 文字/秒が上限だった）
        if (((((!banner_on) && (!filer_task_active())) &&
              filer_language_active()) &&
             (!uartraw_on))) {
            for (unsigned burst = 0; ((burst < 15u) && (!sgremote_poll()));
                 (burst++)) {
                int brich = 0;
                const int bk = ansikey_read2((&brich));
                if ((bk < 0))
                    break;
                app_key_from_uart = true;
                if (key_name(bk))
                    app_kbd_echo(bk);
                if (filer_key(bk, brich))
                    return;
            }
        }
    }
    if ((banner_on && banner_tick()))
        return;             // 表示経路を作り直したフレームは何もしない
    mcursor_follow_mouse(); // マウスカーソル（2026-10-10）
    mb_prof_app_time(); // 数える役の写しを PSRAM の環へ（2026-10-31。表示の外で PSRAM に書くと fifo_stall が出た）
    sysdisk_app_time(); // S: の読み書き（2026-10-24。フラッシュを読むのも消して書くのもアプリ時間に）
    vimg_app_time(); // 仮想ドライブ（FDD / CD-ROM イメージ）の読み書き（2026-12-06）
    dynload_poll(); // 常駐コードの区画を、使う機器の有無で載せる・下ろす（SPEC_dynload.md、2026-11-28。100ms ごと）
    rtcsave_app_time(); // 時刻を S: に残す（15 分ごと・NTP や手で合わせたとき。2026-11-16）
    filer_global_time(); // S:・USB・CD・一覧の取り込み（2026-11-03 に分離）
    // 外部実行ファイル（Doom など）の間は止める（2026-10-24、ユーザー指示: 裏で PSRAM を使うもの。lwIP のヒープは PSRAM）。
    // ただし Socket / TLS を使っている間だけは動かす（DNS・TCP を進める。2026-10-30）
    if (((!sgx_active()) || sgx_net_active()))
        ecm_app_time_task(); // USB の LAN アダプタ（2026-10-23 から LAN のタスクで。アプリ時間の中で起こして終わりを待つ）
    if ((filer_task_active() && filer_language_active()))
        filer_task_stop();
    bool started = false;
    if (filer_task_active()) { // ファイラータスクに 1 フレームぶん渡す
        started = filer_task_app_time(); // 中で USB を離して、終わったら戻す
    } else if (
        filer_language_active()) { // シェル・言語の画面（監督タスクが回す）
        if ((!filer_language_app_time()))
            (void)filer_task_start();
    } else {
        filer_app_time(); // バナーの間・タスクを取れなかったとき
    }
#if !SGNANO_DIAG_USB_ONLY
    if ((!started))
        video_start_frame();
#endif
    const uint32_t app_us = ((time_us_32() - app_t0));
    if ((app_us > app_us_max))
        app_us_max = app_us;
}

bool app_is_app_task(void); // 下で定義（コンパクションのポンプが使う）

// SRAM コンパクションの待ち時間にファイラーを 1 フレーム進める（2026-11-03）。
// ファイラーのタスクはセマフォで起こす形なので、コンパクションのマネージャ（別タスク）が待つ間、
// アプリのタスクがここで起こして安全点へ来させる。呼び手がファイラー自身なら何もしない。
void vmem_compact_pump(void) {
    // ファイラーを動かせるのはアプリのタスクだけ（filer_task_app_time は 1 本のセマフォを
    // 使うので、言語のタスクからも呼ぶと二重に待ってしまう）。
    if (((app_is_app_task() && filer_task_active()) && (!filer_task_is_self())))
        (void)filer_task_app_time();
}

// 押されたキーをログに出す（以前は status.c。テスト用アプリを外したので、ここに小さく持つ）
void app_kbd_echo(int c) {
    const char *nm = key_name(c);
    if (nm)
        printf("[kbd] key 0x%02x %s\n", (unsigned)c, nm);
    else
        printf("[kbd] key 0x%02x '%c'\n", (unsigned)c,
               (((c >= 0x20) && (c < 0x7f)) ? c : '.'));
}

// コンソールがつながった瞬間にバナーを出す
static bool console_check(bool was_connected) {
#if LIB_PICO_STDIO_USB
    const bool connected =
        stdio_usb_connected(); // USB-CDC は接続されるまで出さない
#else
    const bool connected = true; // UART は相手の有無が分からないので常に出す
#endif
    if ((connected && (!was_connected))) {
        for (unsigned k = 0; (k < 10);
             (k++)) {     // ターミナル側の準備待ち（500ms）。
            sleep_ms(50); // ウォッチドッグより長いので刻んで餌をやる
#if SGNANO_WATCHDOG_MS
            watchdog_update();
#endif
        }
        app_banner();
        // この間アプリは開始を出せないので期限で強制開始され続ける。数えても意味がないので戻す
        video_late_start = ((video_late_render = 0));
    }
    return connected;
}

// USB ホストの処理を進め、次のキーを読む（USB キーボード -> UART コンソールの順）
static void input_task(void) {
#if SGNANO_USB_LOG_RAM
    // 起動から6秒たっても何もマウントされていなければ、列挙の経過を1度だけ吐き出す
    static bool usblog_dumped;
    if (((!usblog_dumped) && (to_ms_since_boot(get_absolute_time()) > 6000))) {
        usblog_dumped = true;
        // 何もマウントされなかったときだけ自動で吐き出す。
        // うまくいったときは**消さずに貯め続ける**（環状なので古い分から落ちる）。
        // そうしないと、あとで止まったときに直前の記録が残らない。
        if ((usbkbd_device_count() == 0))
            usblog_dump("no device mounted 6 s after boot");
    }
#endif
    // USB ホストの処理を進める。【2026-11-16】起動バナーの間は USB のタスクに任せる: ここで回すと、列挙の待ち（450ms）を
    // アプリのループの中で眠って星がガクガクに動いた（banner_on の間は usb_delay_unlock も立てている）
    if ((!(banner_on && usbtask_running())))
        usbkbd_task();
    if ((pending_key < 0)) {
        pending_key = usbkbd_getkey((&pending_rich)); // USB キーボード
        app_key_from_uart = false;
        if ((pending_key >= 0)) {
            kbd_trace_mark(2, (uint8_t)pending_key, 0);
            app_kbd_echo(pending_key);
        } else if (
            (!uartraw_on)) { // ZMODEM の間（2026-10-16）は UART を転送に使うのでキーとして読まない
            if ((!sgremote_poll())) {
                pending_key = ansikey_read2((
                    &pending_rich)); // UART コンソール（エスケープ列はキーのコードに直す）
                app_key_from_uart = ((pending_key >= 0));
                if (((pending_key >= 0) && key_name(pending_key)))
                    app_kbd_echo(pending_key); // 特殊キーは名前を出す
            }
        }
    }
}

// ループの1周。nested = true は長い仕事（filer_work の中の PNG の解読）からの呼び出しで、filer_work を呼ばない
// （【2026-10-05】解読は数秒かかるので、入力を待つ間・出力がたまったときに1フレームぶん回して、表示・USB・キーを進める）
static bool loop_was_connected;
static uint64_t loop_next_report_us;
volatile uint32_t
    core1_beat; // core1 のアプリのループが回っている印（scripts/check_cores.sh が見る。2026-10-17）
static void loop_once(bool nested) {
    if ((!nested))
        vmem_compact_point(); // SRAM コンパクションの安全点（ここでは一覧のポインタを持っていない）
    core1_beat++;
    mb_prof_count(); // アプリのループの周回（プロファイル、2026-10-23）
    crumb(0, 1);
    crumb(3, (watchdog_hw->scratch[3] + 1u));
    loop_timing();
#if SGNANO_WATCHDOG_MS
    watchdog_update(); // ここまで回っている印
#endif
    // 表示経路が死んだ（TX FIFO が毎ライン枯渇している）なら作り直す。
    // ライン割り込みは復帰できないので、ここで受ける。
    if (vga_recover_request) {
        vga_recover();
        printf("[vga] auto recover: display path rebuilt (count=%u)\n",
               (unsigned)vga_recover_count);
    }
    crumb(0, 2);
#if !SGNANO_DIAG_USB_ONLY
    // 待つ間は USB のタスクが進む（2026-10-23）。【2026-11-07】持っている段をすべて返す: app_yield の入れ子（rbfs_yield が持ったまま
    // ループを回す、例: .sgx を読む ra_fill）では 2 段持っていて、1 段だけ返すと持ったまま眠り、USB のタスクが動けず読み込みが止まった
    // （1 秒の見張り [usb] waited 1 s for usb_lock で app が 1 段持って眠っていた。POV-Ray の起動で 3 秒）
    const unsigned held = usb_unlock_all();
    video_wait_render_done();
    usb_relock((held ? held : 1u));
#else
    usbkbd_task(); // 映像を止めているので、ここで USB を進める
    sleep_ms(1);
#endif
    // ============ アプリ時間 ============
    crumb(0, 3);
    app_time();
    filer_pending_python_app_time(); // 手操作の .py 起動は core0 で（ファイラータスクの読み待ちを避ける。2026-11-04）

    // ============ 開始後: 自分の変数だけを触る（USB・ログ・キー読み取り）============
    crumb(0, 4);
    const bool connected = console_check(loop_was_connected);
    loop_was_connected = connected;
    crumb(0, 5);
    input_task();
    crumb(0, 6);
    filer_log_flush();
    if ((!nested))
        filer_work(); // 長い仕事（PNG の解読など）。SRAM のコード

    const uint64_t now = time_us_64();
    if (((int64_t)(now - loop_next_report_us) < 0))
        return;
    loop_next_report_us += 1000000;
    if ((!connected))
        return;
    app_report(now, loop_max_us, app_us_max);
    loop_max_us = 0;
    app_us_max = 0;
}

// 長い仕事の中から1フレームぶん回す（filer.h）
// IME の作成中は、アプリの画面・キー・ドライブ探索を回さず、USB のタスクとウォッチドッグだけを進める
// （辞書の USB 待ちの間に filer_global_time がドライブを調べ直して、読み出しが進まなくなった。2026-11-03）
// 読み書きだけを進める 1 回（filer.h、2026-12-06）: 画面・キー・遠隔コマンド・プログラムの後片づけは回さない
void app_yield_io(void) {
    const unsigned n = usb_unlock_all();
    sysdisk_app_time();
    vimg_app_time();
    video_wait_render_done();
    fs_poll();
    video_start_frame();
    watchdog_update();
    (void)mb_sleep_us(1000);
    usb_relock(n);
}
void app_yield(void) {
    if (ime_initializing()) {
        const unsigned n = usb_unlock_all();
        sysdisk_app_time(); // S: の学習・ユーザー辞書の読み書きを進める（これが無いと 30 秒で時間切れ）
        vimg_app_time();
        // 【2026-11-15】exFAT・NTFS の辞書: 開く（置き場の一覧）はアプリ時間の fs_poll で進むので、窓を 1 つ取って回す。
        // これが無いと exFAT の G: の辞書が 30 秒で時間切れになり、探す全部のドライブで待って 90 秒止まった。
        // ドライブの調べ直し（filer_global_time）は今までどおり回さない
        video_wait_render_done();
        fs_poll();
        video_start_frame();
        watchdog_update();
        (void)mb_sleep_us(1000);
        usb_relock(n);
        return;
    }
    loop_once(true);
}
static mb_task_t app_tcb;
bool app_is_app_task(void) {
    return ((mb_self() == (&app_tcb)));
}
void *app_task_handle(void) {
    return (&app_tcb);
}
void app_yield_any(void) {
    if ((mb_self() == (&app_tcb)))
        app_yield();
    else
        (void)mb_sleep_us(1000);
}

// 起動の段取り（main・boot）と分けておく（2026-10-17）。main はフラッシュでよいが、ここは戻らずずっと回るので SRAM
static void __attribute__((noreturn, noinline)) app_loop(void) {
    printf("[boot] entering app loop\n");
    loop_next_report_us = ((time_us_64() + 1000000));
    app_report_start();
    loop_t0 = time_us_32();
    while (true)
        loop_once(false);
}

// ---- core1（M33BEATOS）----
// アプリのタスクのスタックは、リンカが core1 のスタックとして取ってある SCRATCH_X（4KB、__StackOneBottom から）。以前のアプリは core0 の
// スタック（4KB）で動いていたので同じ大きさ。core1 の割り込みは別の小さなスタック（core1_msp、MSP）で動く。
// タスクを作るとき M33BEATOS がスタックを 0xA5A5A5A5 で塗るので、最高水位はそれが残っていない所まで（stack_high_water）
extern uint32_t __StackOneBottom, __StackOneTop;
static uint32_t core1_msp[256]
    __attribute__((aligned(8))); // core1 の割り込みのスタック（1KB）
unsigned stack_high_water(void) {
    uintptr_t a = (uintptr_t)(&__StackOneBottom);
    const uintptr_t top = (uintptr_t)(&__StackOneTop);
    while (((a < top) && ((*(const volatile uint32_t *)a) == MB_STACK_FILL)))
        a += 4u;
    return (unsigned)(top - a);
}

static void app_task(void *arg) {
    (void)arg;
    vmem_compact_task_init(); // SRAM コンパクションの通知を受ける（2026-11-03）
    usb_lock_init();
    rbfs_lock_init(); // rbfs の操作を 1 度に 1 つに（2026-11-07）
    sgx_store_lock_init(); // SGX のブロックストアの操作を 1 度に 1 つに（2026-11-07）
    usb_lock(); // アプリのタスクはループの間ずっと持つ（描画の終わりを待つ間だけ手放す。2026-10-23）
    boot_core1();
    app_loop();
}

extern void mb_port_rp2350_init(void);
static void core1_entry(void) {
    mb_port_rp2350_init(); // 例外の表の写し（VTOR）・アラーム
    mb_init();
    render_core1_init(); // 描画の手伝い（優先度 0）と doorbell の割り込み
    sndseq_task_init(); // シーケンサー（優先度 4、2026-10-18。Ruby の Sound が使う）
    uartcon_task_init(); // UART の受け取り（優先度 6、2026-10-23。遠隔コマンドの行とキーを分ける。取りこぼさないよう割り込みで受ける）
    fcdviz_task_init();  // CD のスペクトログラム（優先度 3、2026-10-30）
    music_init(); // 音楽の口（MP3 / OGG / WAV / VGM、タスクは鳴らす間だけ。2026-11-07）
    gfx_sys_init(); // FB のプリミティブ描画（確保は PSRAM のキャッシュの窓。2026-11-13）
    // アプリのタスクのスタック（2026-11-19）。SCRATCH_X の 4KB では、NTFS の書き込み（nw_insert が 1,800B）で
    // UsageFault / STKOF になった（D: へ 256KB を COPY）。2026-11-18 に PSRAM のキャッシュの窓へ 16KB 移したが、
    // LAN + HDD でアプリのループが 450〜550ms に遅くなり、約 40 秒ごとにウォッチドッグ再起動した。
    // NTFS のローカル配列を nw_t の作業場へ移して書き込み経路を 152B にしたので、4KB の SRAM に戻した。
    // SGNANO_APP_STACK_PSRAM=1 で従来の PSRAM 16KB も試せる（比較用）。
#ifndef SGNANO_APP_STACK_PSRAM
#define SGNANO_APP_STACK_PSRAM 0
#endif
    void *app_stack = (&__StackOneBottom);
    uint32_t app_stack_bytes = (uint32_t)((uintptr_t)(&__StackOneTop) -
                                          (uintptr_t)(&__StackOneBottom));
#if SGNANO_APP_STACK_PSRAM
    void *app_stack_nc =
        app_alloc_psram_high((16u * 1024u), 8, "app task stack");
    if (app_stack_nc) {
        app_stack = (void *)(((uintptr_t)app_stack_nc - PSRAM_NOCACHE_BASE) +
                             PSRAM_CACHED_BASE);
        app_stack_bytes = ((16u * 1024u));
        printf("[boot] app task stack: PSRAM %u B\n",
               (unsigned)app_stack_bytes);
    } else {
        printf("[boot] app task stack: no PSRAM -- using the 4KB SRAM stack\n");
    }
#else
    printf("[boot] app task stack: SRAM %u B\n", (unsigned)app_stack_bytes);
#endif
    mb_task_create((&app_tcb), "app", app_task, NULL, app_stack,
                   app_stack_bytes, 16); // 優先度 16（2026-11-20 まで 8）
    mb_start();                          // 戻らない
}

// tick の生成（タイマー・ウォッチドッグなどの 1µs）の分周を確かめる（2026-10-17）。デバッガのリセットの直後に、分周が 0 のまま
// 動いていたことがある（10 回中 2 回。0 は 512 として働くので、時計が 12MHz / 512 = 約 1/43 の速さになる）。sleep・TinyUSB の
// 待ちが 43 倍に延び、ウォッチドッグも 43 倍遅れて働かず、起動の途中（最初の機器の列挙の待ち）で黙って止まって見えた。
// SDK の起動時の処理（runtime_init_clocks）は 12 を書くはずで、0 になった仕組みは未特定。ここで正しい値に戻し、起動のログに出す
static uint32_t ticks_bad; // 戻したときの元の分周 + 1（0 = 正しかった）
static void ticks_check(void) {
    const uint32_t want = ((clock_get_hz(clk_ref) / MHZ));
    for (unsigned i = 0; (i < (unsigned)TICK_COUNT); (i++)) {
        const uint32_t now =
            ((ticks_hw->ticks[i].cycles & TICKS_WATCHDOG_CYCLES_BITS));
        if ((want && (now != want))) {
            if ((!ticks_bad))
                ticks_bad = ((now + 1u));
            tick_start((tick_gen_num_t)i, want);
        }
    }
}

int main(void) {
    ticks_check(); // 時計の設定（中で sleep_ms を使う）より先に
#ifndef SGNANO_DIAG_NO_OVERCLOCK
    clocks_setup();
#endif
    stdio_init_all();
    if (ticks_bad)
        printf(
            "[boot] ** tick generators had cycles=%u (want %u) -- restarted **\n",
            (unsigned)(ticks_bad - 1u),
            (unsigned)(clock_get_hz(clk_ref) / MHZ));
#ifdef SGNANO_DIAG_PSRAM
    app_diag_psram_loop();
#endif
#ifdef SGNANO_DIAG_NO_VGA
    app_diag_no_vga_loop();
#endif
    boot();
    msc512_reserve(); // USB の受け場 4KB を先に取る（一覧・fs の作業場より先。2026-11-09）
    // 【2026-11-13】ストレージが SRAM でなければならない作業場もここで取っておく（#78、ユーザー指示: ほかが SRAM を限界まで使っても
    // ストレージが使えること）。FAT の名前・一覧 4KB、区画の走査 512 B、S: の書き溜め 4KB。上の端から
    // 【訂正 2026-11-28 ユーザー決定】CD・フロッピーの受け場 4KB（usbufi_reserve）は、光学・FDD がつながったときに取る形にした
    // （SPEC_dynload.md §6.3。取れなければ 1 セクタぶんで区切って遅く動く）
    usbfat_reserve();
    usbpart_reserve();
    sysdisk_reserve();
    fs_reserve(); // exFAT / NTFS の 1 台目のボリューム構造体をテキスト面より上へ（2026-11-24）
    // 【訂正 2026-11-28 ユーザー指示】LAN の送受信の受け場（10.3KB）は起動時に取り置かない（ecm_reserve をやめた）。LAN アダプタを
    // 引き受けたあとアプリ時間に get_bufs が取り（SRAM が無ければ PSRAM のキャッシュの窓）、外れたら free_bufs が返す
    multicore_launch_core1_with_stack(core1_entry, core1_msp, sizeof core1_msp);
    c0task_core0_init(); // Core 0 サブタスク用の独立 VTOR・PendSV/SVC/UsageFault・doorbell
    render_core0_loop(); // 描画のループ（戻らない）
}
