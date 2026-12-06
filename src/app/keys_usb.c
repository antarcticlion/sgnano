// USB 入力とストレージのキー（2026-10-02 のリファクタリングで main.c から移した）
//
// ほとんどが診断・切り分け用（docs/notes/usb.md を参照）。
#include "app/app.h"
#include "app/keys.h"

#include <stdio.h>
#include <string.h>
#include "mem/appmem.h"
#include "pico/stdlib.h"
#include "video/vga.h"
#include "video/lowres.h"
#include "video/screen.h"
#include "video/testpattern.h"
#include "input/usbkbd.h"
#include "input/usblog.h"
#include "input/usbmouse.h"
#include "input/usbpad.h"
#include "input/usbmsc.h"
#include "input/usbfat.h"
#include "image/pngview.h"
#include "input/usbufi.h"

// ============================ USB 入力（キーボード・マウス・パッド・ハブ）============================

static bool k_usb_info(int arg) {
    (void)arg;
    usbkbd_print_info();
    return false;
} // U: USB の状態
static bool k_usb_restart(int arg) {
    (void)arg;
    usbkbd_restart();
    return false;
} // R: ホストスタックを作り直す
static bool k_usb_log(int arg) {
    (void)arg;
    usblog_dump("key");
    return false;
} // u: RAM に貯めたログ
static bool k_usb_dump_itf(int arg) {
    (void)arg;
    usbkbd_dump_interfaces(0);
    return false;
} // &: 引き受け手のいない機器
static bool k_ep_errors(int arg) {
    (void)arg;
    usbkbd_clear_ep_errors();
    return false;
} // x: エラー記録のクリア

// Q: 全機器に制御転送を投げて届くか見る。時間がかかるのでフレームを1つ譲る
static bool k_probe_all(int arg) {
    (void)arg;
    usbkbd_probe_all();
    return true;
}

// K: キー配列を US / JIS で切り替える
static bool k_layout(int arg) {
    (void)arg;
    usbkbd_set_layout(((usbkbd_layout() == USBKBD_LAYOUT_JIS)
                           ? USBKBD_LAYOUT_US
                           : USBKBD_LAYOUT_JIS));
    printf("[kbd] layout -> %s\n", usbkbd_layout_name(usbkbd_layout()));
    return false;
}

// E: キーボードの LED を巡回（N, C, S, 全部, 消灯）
static bool k_kbd_leds(int arg) {
    (void)arg;
    static const uint8_t pat[] = {0x01, 0x02, 0x04, 0x07, 0x00};
    static unsigned i;
    usbkbd_set_leds(pat[i]);
    i = (((i + 1u) % count_of(pat)));
    printf("[kbd] leds set to %02x by key\n", usbkbd_leds());
    return false;
}

// P: NAK 再試行の設定を巡回（RP2350 固有）
static bool k_nak_poll(int arg) {
    (void)arg;
    static const struct {
        unsigned retry, delay;
    } pat[] = {{1023, 16}, {1023, 1}, {63, 16}, {0, 16}};
    static unsigned i;
    usbkbd_set_nak_poll(pat[i].retry, pat[i].delay);
    i = (((i + 1u) % count_of(pat)));
    return false;
}

// N: マウスの累計移動量を0に戻す
static bool k_mouse_clear(int arg) {
    (void)arg;
    usbmouse_clear_travel();
    printf("[mouse] travel cleared\n");
    return false;
}

// G: GET_REPORT で現在の状態を1回読む（パッドがあればパッド、無ければマウス）
static bool k_get_report(int arg) {
    (void)arg;
    if (usbpad_count())
        usbpad_get_report_once(0);
    else
        usbmouse_get_report_once();
    return false;
}

// ---- パッド ----
static bool k_pad_protocol(int arg) {
    (void)arg;
    usbpad_set_protocol_report(0);
    return false;
} // H
static bool k_pad_int_out(int arg) {
    (void)arg;
    usbpad_toggle_int_out();
    return false;
} // ;
static bool k_ds3_init(int arg) {
    (void)arg;
    usbpad_ds3_init();
    return false;
} // J
static bool k_ds3_demo(int arg) {
    (void)arg;
    usbpad_ds3_rumble_demo();
    return false;
} // .
static bool k_pad_ep0(int arg) {
    (void)arg;
    usbpad_reopen_ep0(8);
    return false;
} // r
static bool k_pad_ctrl_in(int arg) {
    (void)arg;
    usbpad_ctrl_in_len();
    return false;
} // e
static bool k_pad_config(int arg) {
    (void)arg;
    usbpad_set_configuration();
    return false;
} // j
static bool k_pad_idle(int arg) {
    (void)arg;
    usbpad_set_idle(0, 32);
    return false;
} // I: 32 = 128ms

// /: DualShock 3 の LED を巡回
static bool k_ds3_leds(int arg) {
    (void)arg;
    static const uint8_t mask[] = {0x04, 0x08, 0x10, 0x1E, 0x02};
    static unsigned i;
    usbpad_ds3_leds(mask[i]);
    i = (((i + 1u) % count_of(mask)));
    return false;
}

// ,: DualShock 3 の振動を巡回
static bool k_ds3_rumble(int arg) {
    (void)arg;
    static const struct {
        uint8_t right, left;
    } rum[] = {{0, 160}, {0, 200}, {0, 254}, {1, 0}, {0, 0}};
    static unsigned i;
    usbpad_ds3_rumble(rum[i].right, rum[i].left);
    i = (((i + 1u) % count_of(rum)));
    return false;
}

static const app_key_t usb_keys[] = {
    {'U', 0, k_usb_info},    {'K', 0, k_layout},     {'E', 0, k_kbd_leds},
    {'Q', 0, k_probe_all},   {'P', 0, k_nak_poll},   {'x', 0, k_ep_errors},
    {'R', 0, k_usb_restart}, {'u', 0, k_usb_log},    {'&', 0, k_usb_dump_itf},
    {'N', 0, k_mouse_clear}, {'G', 0, k_get_report}, {'H', 0, k_pad_protocol},
    {';', 0, k_pad_int_out}, {'J', 0, k_ds3_init},   {'/', 0, k_ds3_leds},
    {'.', 0, k_ds3_demo},    {',', 0, k_ds3_rumble}, {'r', 0, k_pad_ep0},
    {'e', 0, k_pad_ctrl_in}, {'j', 0, k_pad_config}, {'I', 0, k_pad_idle},
};
const app_key_group_t app_keys_usb = {"usb", usb_keys, count_of(usb_keys)};

// ============================ ストレージ（USB メモリ・FDD・CD）============================

static bool k_msc_fat(int arg) {
    (void)arg;
    usbmsc_fat_open(0xFFu);
    return false;
} // %: 押すたびに次のドライブへ
static bool k_msc_read0(int arg) {
    (void)arg;
    usbmsc_read_sector(0);
    return false;
} // #
static bool k_msc_info(int arg) {
    (void)arg;
    usbmsc_print_info();
    return false;
} // $
static bool k_ufi_fat(int arg) {
    (void)arg;
    usbufi_fat_open();
    return false;
} // "
static bool k_ufi_iso(int arg) {
    (void)arg;
    usbufi_iso_open();
    return false;
} // ]
static bool k_ufi_sense(int arg) {
    (void)arg;
    usbufi_mode_sense();
    return false;
} // ~
static bool k_ufi_info(int arg) {
    (void)arg;
    usbufi_print_info();
    return false;
} // (
static bool k_ufi_read0(int arg) {
    (void)arg;
    usbufi_read_sector(0);
    return false;
} // )
static bool k_ufi_probe(int arg) {
    (void)arg;
    usbufi_probe();
    return false;
} // =
// Ctrl-C: つながっている FDD・光学ドライブを全部いっせいに読み直す（受け場を 1 つにまとめた確かめ、2026-10-11）。
// 読み直しは準備の確認・容量・TOC を受け場（全機器で 1 つ）へ読むので、2 台だと取り合いになる
static bool k_ufi_reprobe_all(int arg) {
    (void)arg;
    for (unsigned i = 0; (i < 4); (i++))
        if (usbufi_reprobe(i))
            printf("[ufi] re-probing drive %u\n", i);
    return false;
}
static bool k_msc_bench(int arg) {
    (void)arg;
    usbmsc_bench();
    return false;
} // Ctrl-G
// USB メモリのファイルを読む（Ctrl-F）。【2026-10-04、ユーザー指示】読むときは画面をモード1（テキストのみ）にして
// ローレゾ面を閉じ、空いたメモリ（約 200KB）でまとめ読みの単位を大きく取る（usbfat.c は 32KB まで）。
// 読み終わっても戻さない（完了は USB の処理の中で来るので、そこからは表示資源を書き換えられない）。`v` で戻す
// ---- ファイルの書き込みの試験（Ctrl-X、2026-10-04）----
// SGNANO.TXT（行番号つきの文、約 200KB）を USB メモリのルートに書き（同じ名前があれば置き換え）、名前で読み返して
// CRC32 を比べる。PC でも開いて確かめられる。ファイルの操作はモード1 で（ユーザー指示）: FB を表示していないので
// PSRAM へ自由に書け、ローレゾ面を閉じると SRAM が空く。データは PSRAM に置く。
// 完了の知らせは USB の処理の中から来る（このファイルはフラッシュにあるが、モード1 なので取り合わない）
// 【2026-10-05】フォルダ SGNANO を作り（あればそのまま）、その中に書く（サブディレクトリの書き込みの試験を兼ねる）
// 【2026-10-05】長い名前（日本語を含む）で作る。名前は printf の書式に入れず %s で出す（書式の文字列は ASCII だけ）
#define WT_DIR "sgnano files"
#define WT_FILE                                                                \
    "Long name test \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E.txt" // "Long name test 日本語.txt"
#define WT_NAME WT_DIR "/" WT_FILE
#define WT_LINES 4000u
#define WT_LINES_FLOPPY 400u // フロッピー（Ctrl-Z）は遅いので約 20KB
static uint8_t *wt_data;
static uint32_t wt_size, wt_crc, wt_t0;
static uint32_t wt_crc32(const uint8_t *p, uint32_t n) {
    uint32_t c = (~0u);
    while ((n--)) {
        c ^= (*(p++));
        for (unsigned k = 0; (k < 8); (k++))
            c = (((c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)))));
    }
    return (~c);
}
static uint8_t *wt_alloc(uint32_t size) {
    return app_alloc_psram(size, 32, "write test readback");
}
static void wt_read_done(bool ok, uint8_t *data, uint32_t size,
                         const char *name) {
    (void)name;
    usbfat_use_floppy(false); // 次の読み書きは USB メモリに戻す
    if ((!ok))
        printf("[fatwr] test: reading %s back FAILED\n", WT_NAME);
    else {
        const uint32_t c = wt_crc32(data, size);
        printf(
            "[fatwr] test: read back %lu bytes, CRC32 %08lx -- %s (written %lu bytes, CRC32 %08lx), %lu ms in all\n",
            (unsigned long)size, (unsigned long)c,
            (((c == wt_crc) && (size == wt_size)) ? "MATCH" : "MISMATCH"),
            (unsigned long)wt_size, (unsigned long)wt_crc,
            (unsigned long)((time_us_32() - wt_t0) / 1000u));
    }
    if (data)
        app_free_psram(data);
}
static void wt_write_done(bool ok, const char *why) {
    app_free_psram(wt_data);
    wt_data = NULL;
    if ((!ok)) {
        printf("[fatwr] test: writing FAILED (%s)\n", (why ? why : "?"));
        usbfat_use_floppy(false);
        return;
    }
    if ((!usbfat_load_name(WT_NAME, wt_alloc, wt_read_done)))
        usbfat_use_floppy(false);
}
// 引数 1（Ctrl-Z）: フロッピー（FAT12）に書く
static void wt_mkdir_done(bool ok, const char *why) {
    if ((!ok)) {
        printf("[fatwr] test: making the directory %s FAILED (%s)\n", WT_DIR,
               (why ? why : "?"));
        app_free_psram(wt_data);
        wt_data = NULL;
        usbfat_use_floppy(false);
        return;
    }
    if ((!usbfat_write_file(WT_NAME, wt_data, wt_size, wt_write_done))) {
        app_free_psram(wt_data);
        wt_data = NULL;
        usbfat_use_floppy(false);
    }
}
static bool k_fat_write_test(int arg) {
    if ((usbfat_busy() || wt_data)) {
        printf("[fatwr] busy\n");
        return false;
    }
    bool rebuilt = false;
    if ((screen_get_mode() != SCREEN_TEXT)) { // ファイルの操作はモード1 で
        const char *e = screen_set_mode(SCREEN_TEXT);
        if (e) {
            printf("[fatwr] could not switch to mode 1: %s\n", e);
            return false;
        }
        rebuilt = true;
    }
    if (lr_is_open())
        lr_close();
    const unsigned lines = ((arg ? WT_LINES_FLOPPY : WT_LINES));
    wt_data = app_alloc_psram((lines * 64u), 32, "write test data");
    if ((!wt_data)) {
        printf("[fatwr] no room in PSRAM\n");
        return rebuilt;
    }
    static unsigned run;
    run++;
    uint32_t n = 0;
    for (unsigned i = 1; (i <= lines); (i++)) {
        char line[64];
        const int len =
            snprintf(line, sizeof line,
                     "sgnano FAT write test, run %u, line %05u of %u\r\n", run,
                     i, lines);
        memcpy((wt_data + n), line, (size_t)len);
        n += (uint32_t)len;
    }
    wt_size = n;
    wt_crc = wt_crc32(wt_data, n);
    wt_t0 = time_us_32();
    printf("[fatwr] test: writing %s (%lu bytes, CRC32 %08lx)\n", WT_NAME,
           (unsigned long)n, (unsigned long)wt_crc);
    usbfat_use_floppy((arg != 0));
    if ((!usbfat_mkdir(WT_DIR, wt_mkdir_done))) {
        app_free_psram(wt_data);
        wt_data = NULL;
        usbfat_use_floppy(false);
    }
    return rebuilt;
}

// ---- 名前の変更と削除の試験（Ctrl-R: USB メモリ / Ctrl-Q: フロッピー、2026-10-05）----
// Ctrl-X / Ctrl-Z で作った SGNANO/TEST.TXT を、名前を変えて（RENAMED.TXT）読み、消し、空になった SGNANO も消す
#define RT_OLD WT_NAME
#define RT_NEWNAME "Renamed with a long name.txt"
#define RT_NEW WT_DIR "/" RT_NEWNAME
#define RT_NEW_READ                                                            \
    "SGNANO FILES/renamed WITH A LONG NAME.TXT" // 読むときは大文字小文字を変えて（区別しないこと）
static void rt_end(bool ok, const char *what) {
    printf("[fatwr] test: %s\n", (ok ? "rename and delete OK" : what));
    usbfat_use_floppy(false);
}
static void rt_dir_done(bool ok, const char *why) {
    (void)why;
    rt_end(ok, "deleting the directory FAILED");
}
static void rt_del_done(bool ok, const char *why) {
    (void)why;
    if ((!ok)) {
        rt_end(false, "deleting the renamed file FAILED");
        return;
    }
    if ((!usbfat_delete(WT_DIR, rt_dir_done)))
        rt_end(false, "could not start deleting the directory");
}
static void rt_read_done(bool ok, uint8_t *data, uint32_t size,
                         const char *name) {
    (void)name;
    if (data) {
        printf("[fatwr] test: read %s back: %lu bytes, CRC32 %08lx\n",
               RT_NEW_READ, (unsigned long)size,
               (unsigned long)wt_crc32(data, size));
        app_free_psram(data);
    }
    if ((!ok)) {
        rt_end(false, "reading the renamed file FAILED");
        return;
    }
    if ((!usbfat_delete(RT_NEW, rt_del_done)))
        rt_end(false, "could not start deleting the renamed file");
}
static void rt_ren_done(bool ok, const char *why) {
    (void)why;
    if ((!ok)) {
        rt_end(false, "renaming FAILED (run Ctrl-X / Ctrl-Z first?)");
        return;
    }
    if ((!usbfat_load_name(RT_NEW_READ, wt_alloc, rt_read_done)))
        rt_end(false, "could not start reading the renamed file");
}
// 引数 1（Ctrl-Q）: フロッピー
static bool k_fat_rename_test(int arg) {
    if ((usbfat_busy() || wt_data)) {
        printf("[fatwr] busy\n");
        return false;
    }
    bool rebuilt = false;
    if ((screen_get_mode() != SCREEN_TEXT)) { // ファイルの操作はモード1 で
        const char *e = screen_set_mode(SCREEN_TEXT);
        if (e) {
            printf("[fatwr] could not switch to mode 1: %s\n", e);
            return false;
        }
        rebuilt = true;
    }
    if (lr_is_open())
        lr_close();
    usbfat_use_floppy((arg != 0));
    printf("[fatwr] test: renaming %s to %s, reading it, deleting it and %s\n",
           RT_OLD, RT_NEWNAME, WT_DIR);
    if ((!usbfat_rename(RT_OLD, RT_NEWNAME, rt_ren_done)))
        usbfat_use_floppy(false);
    return rebuilt;
}

// USB メモリの PNG を縮めて（広げて）モード2 で表示する（Ctrl-V。押すたびに次の PNG）
// 引数 1（Ctrl-N）: 画面を黒（モード0）にし、FB を黒で消してから次の PNG を読み込む。
// モードの切り替えはここ（RAM のコード）で先に行う。pngview はフラッシュにあり、FB を表示したまま
// （モード2 のまま）呼ぶと、切り替えるまでの間フラッシュの読み出しが FB の取得と取り合うため
static bool k_png_view(int arg) {
    const screen_mode_t m = ((arg ? SCREEN_OFF : SCREEN_TEXT));
    bool rebuilt = false;
    if ((screen_get_mode() != m)) {
        const char *e = screen_set_mode(m);
        if (e) {
            printf("[png] could not switch to mode %u: %s\n", (unsigned)m, e);
            return false;
        }
        rebuilt = true;
    }
    return ((pngview_next((arg != 0)) || rebuilt));
}

static bool k_fat_read(int arg) {
    (void)arg;
    if (usbfat_busy()) {
        printf("[fatrd] already running\n");
        return false;
    }
    bool rebuilt = false;
    if ((screen_get_mode() != SCREEN_TEXT)) {
        const char *e = screen_set_mode(SCREEN_TEXT);
        if (e)
            printf("[fatrd] could not switch to mode 1: %s\n", e);
        else {
            printf(
                "[fatrd] screen mode 1 (text only) while reading -- press v to change it again\n");
            rebuilt = true;
        }
    }
    if (lr_is_open()) {
        const char *e = lr_close();
        if (e)
            printf("[fatrd] could not close the lowres plane: %s\n", e);
        else
            printf("[fatrd] lowres plane closed to make room\n");
    }
    usbfat_read_largest();
    return rebuilt;
}

// FDD/光学の個別コマンド（usbufi_force の番号を表の引数で渡す）
static bool k_ufi_force(int arg) {
    usbufi_force((uint8_t)arg, 0);
    return false;
}

// !: 光学の音声セクタを読む（押すたびに1秒 = 75セクタ進む）
static bool k_cd_read_audio(int arg) {
    (void)arg;
    static uint32_t lba = 0;
    usbufi_force(12, lba);
    lba += 75;
    return false;
}

// |: FDD の書式を指定する（押すたび巡回）
static bool k_ufi_format(int arg) {
    (void)arg;
    static uint8_t kind;
    usbufi_force_format(kind);
    kind = (uint8_t)((kind + 1) & 3);
    return false;
}

// ---- CD 再生（' / `）----
// 【重要】先読みバッファは PSRAM に置くので、640x480 のフレームバッファを
// 表示したままだと QMI を奪い合う。再生の間は VGA_MODE_NONE にし、止めたら戻す。
static vga_mode_t cd_saved_mode;
static bool cd_mode_saved;

static bool k_cd_play(int arg) {
    (void)arg;
    if ((vga_get_mode() != VGA_MODE_NONE)) {
        cd_saved_mode = vga_get_mode();
        cd_mode_saved = true;
        vga_stop();
        vga_set_mode(VGA_MODE_NONE);
        vga_start();
        printf("[cd] framebuffer off while playing (was %s)\n",
               vga_mode_name(cd_saved_mode));
    }
    // epx で読めるなら等速を上回るので、ディスクの終わりまで。従来の経路（64 KB/s）では貯めきれる30秒ぶん
    usbufi_play(0, (75 * 30));
    return true;
}

static bool k_cd_stop(int arg) {
    (void)arg;
    usbufi_play_stop();
    if ((!cd_mode_saved))
        return false;
    cd_mode_saved = false;
    vga_stop();
    testpattern_render(app_fb, cd_saved_mode);
    vga_set_mode(cd_saved_mode);
    vga_start();
    printf("[cd] framebuffer back to %s\n", vga_mode_name(cd_saved_mode));
    return true;
}

static const app_key_t storage_keys[] = {
    // USB メモリ
    {'%', 0, k_msc_fat},
    {'#', 0, k_msc_read0},
    {'$', 0, k_msc_info},
    // 光学
    {'\'', 0, k_cd_play},
    {'`', 0, k_cd_stop},
    {'!', 0, k_cd_read_audio},
    {'\\', 11, k_ufi_force}, // トラック一覧（TOC）
    {']', 0, k_ufi_iso},
    {':', 10, k_ufi_force}, // ISO9660 の入口（LBA 16）
    // FDD
    {'"', 0, k_ufi_fat},
    {'{', 8, k_ufi_force}, // メディアをロックして読む
    {'}', 9, k_ufi_force}, // ロックを解除
    {'^', 7, k_ufi_force}, // READ を連打（モーターの音を聞く）
    {'*', 6, k_ufi_force}, // 畳みかけて読む（モーターが止まる前に）
    {'+', 4, k_ufi_force}, // モーターを回す
    {'_', 5, k_ufi_force}, // モーターを止める
    {0x0A, 13,
     k_ufi_force},         // Ctrl-J: 媒体を取り出す（START STOP UNIT の LoEj）
    {'<', 0, k_ufi_force}, // ヘッドを0トラックへ戻す
    {'>', 1, k_ufi_force}, // セクタ0へシーク
    {'?', 2, k_ufi_force}, // セクタ0を読めるか確かめる
    {'@', 3, k_ufi_force}, // 判定を無視してセクタ0を読む
    {'~', 0, k_ufi_sense},
    {'|', 0, k_ufi_format},
    {'(', 0, k_ufi_info},
    {')', 0, k_ufi_read0},
    {'=', 0, k_ufi_probe},
    {0x03, 0,
     k_ufi_reprobe_all},    // Ctrl-C: FDD・光学ドライブを全部いっせいに読み直す
    {0x07, 0, k_msc_bench}, // Ctrl-G: USB メモリの読み出しの速さを測る
    {0x06, 0,
     k_fat_read}, // Ctrl-F: USB メモリのルートでいちばん大きいファイルを読む
    {0x16, 0,
     k_png_view}, // Ctrl-V: USB メモリの PNG を表示する（押すたびに次へ）
    {0x0E, 1,
     k_png_view}, // Ctrl-N: 画面を黒にし、FB を黒で消して次の PNG を表示する
    {0x18, 0,
     k_fat_write_test}, // Ctrl-X: フォルダ「sgnano files」に長い名前のファイルを書いて読み返す
    {0x1A, 1, k_fat_write_test}, // Ctrl-Z: 同じことをフロッピー（FAT12）で
    {0x12, 0,
     k_fat_rename_test}, // Ctrl-R: そのファイルを長い名前に変えて読み、消し、フォルダも消す
    {0x11, 1, k_fat_rename_test}, // Ctrl-Q: 同じことをフロッピーで
};
const app_key_group_t app_keys_storage = {"storage", storage_keys,
                                          count_of(storage_keys)};
