// キーの表の振り分けと、映像・試験のキー（2026-10-02 のリファクタリングで main.c から移した）
#include "video/ddc.h"
#include "app/app.h"
#include "app/keys.h"

#include <stdio.h>
#include "pico/stdlib.h"
#include "video/vga.h"
#include "video/timing.h"
#include "video/screen.h"
#include "video/text.h"
#include "video/lowres.h"
#include "video/lrdemo.h"
#include "audio/audiotest.h"
#include "mem/vmem.h"
#include "mem/appmem.h"

// ============================ 映像 ============================

// 画面モードを巡回で切り替える（T5）。
// 0 表示なし / 1 テキスト / 2 +RGB555 / 3 +ローレゾ+CLUT8 / 4 +CLUT4 / 5 +ローレゾ / 6 ローレゾのみ
static bool k_screen_next(int arg) {
    (void)arg;
    const char *e = screen_next_mode();
    if (e)
        printf("[scr] %s\n", e);
    else
        screen_print();
    return true;
}

// 表示タイミングを巡回で切り替える（T6）。画面モードも合わせる。
// （D は以前「開始の期限」を手で動かす切り分け用だった。期限は記述子から来るようになったので役目を変えた）
static bool k_timing_next(int arg) {
    (void)arg;
    const vga_timing_t *next =
        vga_timing_next_implemented(vga_timing_current());
    if ((!next)) {
        printf("[tm] no other timing is implemented yet\n");
        return false;
    }
    const char *e = screen_set_timing(next);
    if (e) {
        printf("[tm] %s -- %s\n", next->name, e);
        return false;
    }
    vga_timing_print(vga_timing_current());
    screen_print();
    return true;
}

// 複合同期（CSYNC）の切り替え（T6、Ctrl-D）
static bool k_csync(int arg) {
    (void)arg;
    vga_set_csync((!vga_csync_enabled()));
    printf(
        "[vga] csync %s (%s at %s)\n", (vga_csync_enabled() ? "on" : "off"),
        (vga_csync_active() ? "composite sync on HSYNC" : "separate H/V sync"),
        vga_timing_current()->name);
    return true;
}

// テキスト面を全面敷き詰める（合成の最悪条件）
static bool k_text_fill(int arg) {
    (void)arg;
    static bool filled;
    filled = (!filled);
    if (filled) {
        for (unsigned r = 0; (r < TEXT_ROWS); (r++))
            for (unsigned c = 0; (c < TEXT_COLS); (c++))
                text_put(c, r, 'W', TATTR(15, 1)); // 文字色・背景色とも不透過
    } else {
        app_text_demo();
    }
    printf("[text] fill %s (worst case for text compositing)\n",
           (filled ? "on" : "off"));
    return false;
}

// ローレゾの実機自己検証（SIMD版 vs 素朴版）。素朴版は1ラインに数百us かかるので、表示を止めてから行う
static bool k_lr_selfcheck(int arg) {
    (void)arg;
    if ((!lr_is_open())) {
        printf("[lr] the lowres plane is not open\n");
        return false;
    }
    vga_stop();
    unsigned line = 0, x = 0;
    const uint32_t t0 = time_us_32();
    const unsigned bad = lr_selfcheck((&line), (&x));
    const uint32_t us = ((time_us_32() - t0));
    vga_start();
    if ((bad == LR_SELFCHECK_NO_MEMORY)) {
        printf("[lr] selfcheck: no memory for the 1 KB check buffer (PSRAM)\n");
        return true;
    }
    printf(
        "[lr] selfcheck: %s, %u mismatched pixels of %u (240 lines x 320 px), %u ms\n",
        (bad ? "NG" : "OK"), bad, (unsigned)(LR_H * LR_W),
        (unsigned)(us / 1000u));
    if (bad)
        printf("[lr] first mismatch at line %u, x %u\n", line, x);
    return true;
}

// VGA_MODE_NONE の背景色を巡回
static bool k_backdrop(int arg) {
    (void)arg;
    const uint16_t cand[] = {RGB(0, 0, 8), RGB(0, 8, 0), RGB(8, 0, 0),
                             RGB(10, 10, 10), RGB(0, 0, 0)};
    static unsigned i;
    i = (((i + 1) % count_of(cand)));
    vga_set_backdrop(cand[i]);
    printf("[vga] backdrop -> 0x%04x\n", (unsigned)cand[i]);
    return false;
}

// テキスト面の表示/非表示
static bool k_text_toggle(int arg) {
    (void)arg;
    if (((!text_enabled()) &&
         (!text_is_open()))) { // 閉じていれば開いてから出す
        const char *e = text_open();
        if (e) {
            printf("[text] %s\n", e);
            return false;
        }
        app_text_demo();
    }
    text_enable((!text_enabled()));
    printf("[text] plane %s\n", (text_enabled() ? "on" : "off"));
    return false;
}

// 詳細表示の常時オン/オフ
static bool k_state_always(int arg) {
    (void)arg;
    app_vga_state_always = (!app_vga_state_always);
    printf("[vga] state print: %s\n",
           (app_vga_state_always ? "always" : "on change only"));
    return false;
}

// 表示経路を作り直す（ライン同期を失ったときの復帰）
static bool k_recover(int arg) {
    (void)arg;
    vga_recover();
    printf("[vga] recover: display path rebuilt (count=%u)\n",
           (unsigned)vga_recover_count);
    return true;
}

// テキスト面の開閉（試験用、Ctrl-T）。閉じると中身は消え、約50KB がアリーナに戻る
static bool k_text_plane(int arg) {
    (void)arg;
    const char *e = ((text_is_open() ? text_close() : text_open()));
    if (e)
        printf("[text] %s\n", e);
    else
        printf("[text] plane %s, arena free %u B\n",
               (text_is_open() ? "opened" : "closed"),
               (unsigned)vmem_free_total());
    return false;
}

static const app_key_t video_keys[] = {
    {0x14, 0, k_text_plane}, // Ctrl-T
    {'v', 0, k_screen_next},  {'D', 0, k_timing_next},
    {0x04, 0, k_csync}, // Ctrl-D（印字できるキーはすべて埋まっている）
    {'T', 0, k_text_fill},    {'c', 0, k_lr_selfcheck},
    {'B', 0, k_backdrop},     {'t', 0, k_text_toggle},
    {'s', 0, k_state_always}, {'V', 0, k_recover},
};
const app_key_group_t app_keys_video = {"video", video_keys,
                                        count_of(video_keys)};

// ============================ 試験 ============================

// わざとアプリのループを止める（ウォッチドッグの確認用）。餌をやらないので、ここで計画停止される
static bool __attribute__((noreturn)) k_hang(int arg) {
    (void)arg;
    printf("[wdt] hanging on purpose -- the watchdog should reset in %u ms\n",
           (unsigned)SGNANO_WATCHDOG_MS);
    for (;;)
        tight_loop_contents();
}

// アプリ時間の PSRAM 書き込み試験の量を巡回（0 -> 16 -> 64 -> 256 KB）
static bool k_psram_test(int arg) {
    (void)arg;
    app_psram_test_kb = (((app_psram_test_kb == 0)
                              ? 16
                              : ((app_psram_test_kb == 16)
                                     ? 64
                                     : ((app_psram_test_kb == 64) ? 256 : 0))));
    printf("[test] psram write during app time: %u KB/frame\n",
           app_psram_test_kb);
    return false;
}

// 開始をわざと遅らせる（late_start の確認）
static bool k_app_delay(int arg) {
    (void)arg;
    app_delay_us =
        (((app_delay_us == 0)
              ? 500
              : ((app_delay_us == 500)
                     ? 1000
                     : ((app_delay_us == 1000)
                            ? 2000
                            : ((app_delay_us == 2000) ? 5000 : 0)))));
    printf("[test] app delay before start: %u us\n", (unsigned)app_delay_us);
    return false;
}

// アプリの作業領域（appmem）の試験（Ctrl-W）。SRAM と PSRAM から1つずつ取り、書いて読み返し、一覧を出して全部返す。
// PSRAM へ書くのは NONE のモードのときだけ（FB を表示中に CPU が PSRAM へ書くと乱れるため）
static bool k_appmem(int arg) {
    (void)arg;
    uint32_t *s = app_alloc(8192, 32, "appmem test (SRAM)");
    uint32_t *p =
        app_alloc_psram_high((64u * 1024u), 32, "appmem test (PSRAM)");
    unsigned bad = 0;
    if (s) {
        for (unsigned i = 0; (i < 2048); (i++))
            s[i] = ((0x5A000000u ^ i));
        for (unsigned i = 0; (i < 2048); (i++))
            bad += ((s[i] != (0x5A000000u ^ i)));
    }
    const bool write_psram = ((p && (vga_get_mode() == VGA_MODE_NONE)));
    if (write_psram) {
        for (unsigned i = 0; (i < 16384); (i++))
            p[i] = ((0xA5000000u ^ i));
        for (unsigned i = 0; (i < 16384); (i++))
            bad += ((p[i] != (0xA5000000u ^ i)));
    }
    app_mem_print();
    printf("[app] test: SRAM %s, PSRAM %s, %u mismatches\n",
           (s ? "ok" : "FAILED"),
           ((!p) ? "FAILED"
                 : (write_psram ? "ok"
                                : "ok (not written: a framebuffer is shown)")),
           bad);
    printf("[app] freed %u blocks, arena free SRAM %u B / PSRAM %u B\n",
           app_free_all(), (unsigned)vmem_free_total(),
           (unsigned)pmem_free_total());
    return false;
}

// 表示用メモリ（アリーナ）の一覧と見張りの語の確認（Ctrl-A）
static bool k_vmem(int arg) {
    (void)arg;
    vmem_print();
    printf("[mem] guards %s\n", (vmem_check() ? "OK" : "BROKEN"));
    pmem_print();    // PSRAM 側（P6）
    app_mem_print(); // アプリが取ったもの（appmem）
    return false;
}

// Ctrl-S: モニタの EDID を DDC で読み直す（2026-10-09。テスト用アプリは FB を表示しないので、フラッシュのコードで待ってよい）
static bool k_ddc(int arg) {
    (void)arg;
    // EDID/DDC は新基板のハンダ確認までオフ（2026-11-02 ユーザー指示）
    printf("[ddc] EDID is off until the video board is checked\n");
    return false;
}

static const app_key_t test_keys[] = {
    {0x01, 0, k_vmem},   // Ctrl-A
    {0x13, 0, k_ddc},    // Ctrl-S
    {0x17, 0, k_appmem}, // Ctrl-W
    {'W', 0, k_hang},    {'p', 0, k_psram_test}, {'L', 0, k_app_delay},
};
const app_key_group_t app_keys_test = {"test", test_keys, count_of(test_keys)};

// ============================ 振り分け ============================

static const app_key_group_t *const groups[] = {
    (&app_keys_video),
    (&app_keys_test),
    (&app_keys_usb),
    (&app_keys_storage),
};

bool app_handle_key(int key) {
    for (unsigned g = 0; (g < count_of(groups)); (g++)) {
        const app_key_group_t *gr = groups[g];
        for (unsigned i = 0; (i < gr->n); (i++))
            if ((gr->keys[i].key == key))
                return gr->keys[i].fn(gr->keys[i].arg);
    }
    // 表に無いキーは、ローレゾのデモ -> 音源の試験 の順に渡す（従来どおり）
    if (lrdemo_key(key))
        return false;
#if SGNANO_AUDIO_ENABLE
    audiotest_key(key);
#endif
    return false;
}

unsigned app_keys_check(void) {
    unsigned dup = 0, total = 0;
    for (unsigned g = 0; (g < count_of(groups)); (g++))
        for (unsigned i = 0; (i < groups[g]->n); (i++)) {
            total++;
            const int k = groups[g]->keys[i].key;
            // 自分より後ろに同じキーがあれば重複（後ろのものは決して呼ばれない）
            for (unsigned h = g; (h < count_of(groups)); (h++))
                for (unsigned j = ((h == g) ? (i + 1) : 0); (j < groups[h]->n);
                     (j++))
                    if ((groups[h]->keys[j].key == k)) {
                        printf(
                            "[key] DUPLICATE: 0x%02x '%c' in %s and %s (the latter is never called)\n",
                            (unsigned)k,
                            (((k >= 0x20) && (k < 0x7F)) ? k : '.'),
                            groups[g]->name, groups[h]->name);
                        dup++;
                    }
        }
    printf("[key] %u keys in %u groups, %u duplicates\n", total,
           (unsigned)count_of(groups), dup);
    return dup;
}
