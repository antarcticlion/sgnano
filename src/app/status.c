// テキスト面のデモ・打鍵のエコー・毎フレームのステータス行（2026-10-02 のリファクタリングで main.c から移した）
#include "app/app.h"

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include "input/keycode.h"
#include "pico/stdlib.h"
#include "video/vga.h"
#include "video/video.h"
#include "video/text.h"
#include "input/usbkbd.h"
#include "input/usbmouse.h"
#include "input/usbpad.h"
#include "input/usbmsc.h"
#include "input/usbufi.h"
#include "video/render.h"
#include "video/screen.h"
#include "video/timing.h"
#include "mem/vmem.h"
#if SGNANO_AUDIO_ENABLE
#include "audio/audio.h"
#include "audio/audiotest.h"
#endif

// テキスト面のデモ（2026-10-03 に2行へ縮めた。残りの行はステータスに使う）。
// 0 行目: 半角・全角・半角カナの字形、1 行目: PC-98 の16色とキーの一覧
void app_text_demo(void) {
    text_clear(TATTR_CLEAR); // 全面を透過（グラフィックがそのまま見える）
    text_puts(2, 0, "sgnano  ABCabc012  ｱｲｳｴｵ  あいう漢字ＡＢＣ",
              (TATTR(15, 0) | TATTR_BG_TRANS));
    for (unsigned i = 0; (i < 16); (i++))
        text_put((2 + i), 1, 0x0020,
                 TATTR(0, i)); // 空白セルの背景色で16色を見せる
    text_puts(19, 1, "v=mode D=timing B=backdrop V=recover t=text U=usb 7=solo",
              (TATTR(7, 0) | TATTR_BG_TRANS));
}

// USB キーボードから来た文字を、テキスト面の下と UART の両方に出す（第6段階の確認用）
#define KBD_ECHO_LEN 60u
static char kbd_echo[KBD_ECHO_LEN + 1];
static unsigned kbd_echo_n, kbd_echo_count;

void app_kbd_echo(int c) {
    kbd_echo_count++;
    const char *nm = key_name(c);
    if (nm)
        printf("[kbd] key 0x%02x %s\n", (unsigned)c, nm);
    else
        printf("[kbd] key 0x%02x '%c'\n", (unsigned)c, (isprint(c) ? c : '.'));
    if ((kbd_echo_n >= KBD_ECHO_LEN)) { // いっぱいになったら左へ詰める
        memmove(kbd_echo, (kbd_echo + 1), (KBD_ECHO_LEN - 1));
        kbd_echo_n = ((KBD_ECHO_LEN - 1));
    }
    kbd_echo[(kbd_echo_n++)] = ((isprint(c) ? (char)c : '.'));
    kbd_echo[kbd_echo_n] = 0;
}

// マウスの累計移動量は際限なく伸びるので、表示の幅が変わらないよう頭打ちにする
static int32_t clamp_travel(int32_t v) {
    return (((v > 999999) ? 999999 : ((v < -999999) ? -999999 : v)));
}

// 1行を書き、右側の残りを空白で埋める（前のフレームの文字が残らないように）
static void put_row(unsigned row, const char *buf, uint16_t attr) {
    text_puts(2, row, buf, attr);
    for (unsigned c = (2 + strlen(buf)); (c < 76); (c++))
        text_put(c, row, ' ', attr);
}

// ---- ステータスの行の割り当て（2026-10-03 に組み直した）----
// 24kHz（80x25）では 25 行目以降が見えないので、0..19 行に収める
enum {
    ROW_VIDEO = 3,
    ROW_FRAME,
    ROW_SYS,
    ROW_USB,
    ROW_DRIVE2,
    ROW_KBD = 8,
    ROW_KBD_ECHO,
    ROW_MOUSE = 10,
    ROW_MOUSE_XY,
    ROW_DRIVE = 12,
    ROW_MSC = 13, // 13..15（USB メモリ3台まで）
    ROW_PAD = 16, // 16..19（パッド4台まで）
};
#define MSC_ROWS 3u
#define PAD_ROWS 4u

// 3 行目: タイミング・画面モード・FB 形式・周波数
static void status_video(void) {
    char buf[128];
    const vga_timing_t *tm = vga_timing_current();
    const uint32_t fhz = video_frame_hz_q16();
    const uint32_t lhz = (uint32_t)(((uint64_t)fhz * vga_timing_v_total(tm)) >>
                                    16); // ライン周波数(Hz)
    snprintf(buf, sizeof buf, "%-22s mode %-16s fb %-6s %u.%03ukHz %u.%02uHz",
             tm->name, screen_mode_name(screen_get_mode()),
             vga_mode_name(vga_get_mode()), (unsigned)(lhz / 1000u),
             (unsigned)(lhz % 1000u), (unsigned)(fhz >> 16),
             (unsigned)(((fhz & 0xFFFFu) * 100u) >> 16));
    put_row(ROW_VIDEO, buf, (TATTR(11, 0) | TATTR_BG_TRANS));
}

// 4 行目: フレーム番号・表示経路のカウンタ・描画の時間
static void status_frame(void) {
    char buf[80];
    snprintf(buf, sizeof buf,
             "f%-8u ur%-5u st%-5u rc%-3u lt%u/%u  pair %u/%uus",
             (unsigned)video_frame_count(), (unsigned)vga_underrun_count,
             (unsigned)vga_fifo_stall_count, (unsigned)vga_recover_count,
             (unsigned)video_late_start, (unsigned)video_late_render,
             (unsigned)render_pair_max_us[0], (unsigned)render_pair_max_us[1]);
    put_row(ROW_FRAME, buf, (TATTR(11, 0) | TATTR_BG_TRANS));
}

// 5 行目: 起動からの時間・表示用メモリの空き・音源
static void status_sys(void) {
    char buf[128], au[32];
#if SGNANO_AUDIO_ENABLE
    audiotest_describe(au, sizeof au);
    const unsigned voices = audio_voice_count();
#else
    snprintf(au, sizeof au, "off");
    const unsigned voices = 0;
#endif
    snprintf(buf, sizeof buf, "up %lus  mem free %uK (max %uK)  audio %uv %s",
             (unsigned long)(to_ms_since_boot(get_absolute_time()) / 1000u),
             (unsigned)(vmem_free_total() / 1024u),
             (unsigned)(vmem_free_largest() / 1024u), voices, au);
    put_row(ROW_SYS, buf, (TATTR(10, 0) | TATTR_BG_TRANS));
}

// 6 行目: USB の全体（機器の数・ハブの数・作り直しの回数）
static void status_usb(void) {
    char buf[80];
    snprintf(buf, sizeof buf,
             "usb dev %u hub %u  pad %u  reinit %u wedged %u seq %u",
             usbkbd_device_count(), usbkbd_hub_count(), usbpad_count(),
             (unsigned)usbkbd_reinit_count, (unsigned)usbkbd_stuck_restarts,
             (unsigned)usbkbd_seq_err);
    put_row(ROW_USB, buf, (TATTR(10, 0) | TATTR_BG_TRANS));
}

// 7 / 12 行目: 光学ドライブ / FDD（2台まで、2026-10-04）
static void status_drive(unsigned idx) {
    char buf[80];
    usbufi_describe(idx, buf, sizeof buf);
    put_row((idx ? ROW_DRIVE2 : ROW_DRIVE), buf,
            (TATTR(10, 0) | TATTR_BG_TRANS));
}

// 8/9 行目: USB キーボードの状態と、打たれた文字
static void status_kbd(void) {
    char buf[64];
    const uint8_t led = usbkbd_leds();
    snprintf(buf, sizeof buf, "kbd %s %04X:%04X n=%-5u led %c%c%c",
             (usbkbd_connected() ? "ok " : "-- "), usbkbd_vid(), usbkbd_pid(),
             kbd_echo_count, ((led & 1u) ? 'N' : '-'), ((led & 2u) ? 'C' : '-'),
             ((led & 4u) ? 'S' : '-'));
    put_row(ROW_KBD, buf, (TATTR(14, 0) | TATTR_BG_TRANS));
    text_puts(2, ROW_KBD_ECHO, kbd_echo, (TATTR(15, 0) | TATTR_BG_TRANS));
    for (unsigned c = (2 + kbd_echo_n); (c < (2 + KBD_ECHO_LEN)); (c++))
        text_put(c, ROW_KBD_ECHO, ' ', (TATTR(15, 0) | TATTR_BG_TRANS));
}

// 10/11 行目: USB マウス。移動量とボタンだけ出す。
// 桁数を固定して書くので、数が小さくなっても前の文字が残らない
// （累計は表示の幅に収まるよう ±999999 で頭打ちにする）。
static void status_mouse(void) {
    char buf[64];
    const usbmouse_state_t *ms = usbmouse_state();
    snprintf(buf, sizeof buf, "mouse %s  btn %c%c%c",
             (ms->connected ? "ok" : "--"),
             ((ms->buttons & USBMOUSE_BTN_LEFT) ? 'L' : '-'),
             ((ms->buttons & USBMOUSE_BTN_MIDDLE) ? 'M' : '-'),
             ((ms->buttons & USBMOUSE_BTN_RIGHT) ? 'R' : '-'));
    put_row(ROW_MOUSE, buf, (TATTR(14, 0) | TATTR_BG_TRANS));
    snprintf(buf, sizeof buf, "x %+7ld  y %+7ld  wheel %+5ld   last %+4d %+4d",
             (long)clamp_travel(ms->x), (long)clamp_travel(ms->y),
             (long)clamp_travel(ms->wheel), ms->last_dx, ms->last_dy);
    put_row(ROW_MOUSE_XY, buf, (TATTR(15, 0) | TATTR_BG_TRANS));
}

// 13..15 行目: USB メモリ（1台1行）。容量と、読めたパーティション
static void status_msc_row(unsigned k) {
    char buf[64];
    const usbmsc_t *md = usbmsc_get(k);
    if ((md && md->connected)) {
        int n = snprintf(
            buf, sizeof buf, "msc%u %s %s %luMB", k, md->vendor, md->product,
            (unsigned long)(((uint64_t)md->block_count * md->block_size) /
                            (1024 * 1024)));
        // 【重要】snprintf は切り詰めたときも「書けたはずの長さ」を返す。
        // そのまま buf + n を渡すと範囲外になるので、必ず丸める
        if ((n < 0))
            n = 0;
        if ((n > ((int)sizeof buf - 1)))
            n = (((int)sizeof buf - 1));
        if (md->parts)
            snprintf((buf + n), (sizeof buf - (size_t)n), "  part %02x %luMB",
                     md->part[0].type,
                     (unsigned long)(((uint64_t)md->part[0].blocks *
                                      md->block_size) /
                                     (1024 * 1024)));
        else if (md->reads_ok)
            snprintf((buf + n), (sizeof buf - (size_t)n), "  read ok");
    } else {
        snprintf(buf, sizeof buf, "msc%u --", k);
    }
    put_row((ROW_MSC + k), buf, (TATTR(10, 0) | TATTR_BG_TRANS));
}

// 16..19 行目: USB ゲームパッド（1台1行、4台まで）
static void status_pad(unsigned k) {
    char buf[64];
    const usbpad_t *pd = usbpad_get(k);
    if ((pd && pd->connected)) {
        int n = snprintf(buf, sizeof buf, "p%u %04X:%04X h%u", k, pd->vid,
                         pd->pid, ((pd->hat < 8u) ? pd->hat : 8u));
        for (unsigned a = 0;
             ((a < USBPAD_AXES) && (n < ((int)sizeof buf - 40))); (a++))
            if (pd->has_axis[a])
                n += snprintf((buf + n), (sizeof buf - (size_t)n), " %s%+4d",
                              usbpad_axis_name(a), pd->axis[a]);
        if ((pd->buttons_n && (n < ((int)sizeof buf - 24)))) {
            n += snprintf((buf + n), (sizeof buf - (size_t)n), " ");
            for (unsigned b = 0; ((b < pd->buttons_n) && (b < 20)); (b++))
                buf[(n++)] =
                    (((pd->buttons & (1u << b)) ? (char)('1' + (b % 9)) : '.'));
            buf[n] = 0;
        }
    } else {
        snprintf(buf, sizeof buf, "p%u --", k);
    }
    put_row((ROW_PAD + k), buf, (TATTR(14, 0) | TATTR_BG_TRANS));
}

// 毎フレーム書き換えるステータス行（テキスト面）。
// text_put() はフォント ROM（フラッシュ）を読むので、アプリ時間の QMI 利用の試験にもなる。
// アプリ時間にだけ呼ぶ（フラッシュでよい）。関数はフラッシュに置く（2026-10-09、SRAM が足りずテスト用アプリのローレゾ面が開けなくなったため）
__attribute__((section(".text.flashcold.status"), noinline)) void
app_status_update(void) {
    // ゆっくりしか変わらない行は、1フレームに1行ずつ順に書き換える。
    // 【2026-10-03】全部を毎フレーム作ると、snprintf のぶんでアプリ時間が 165 -> 340us に増えた。
    // つながっているパッドとキーボード・マウス・フレームの行だけは毎フレーム（入力の反応を見るため）。
    const unsigned msc_rows =
        (((USBMSC_MAX < MSC_ROWS) ? USBMSC_MAX : MSC_ROWS));
    const unsigned pad_rows =
        (((USBPAD_MAX < PAD_ROWS) ? USBPAD_MAX : PAD_ROWS));
    static unsigned slow;
    const unsigned slots = (((5u + msc_rows) + pad_rows));
    const unsigned k = (((slow++) % slots));
    if ((k == 0))
        status_video();
    else if ((k == 1))
        status_sys();
    else if ((k == 2))
        status_usb();
    else if ((k == 3))
        status_drive(0);
    else if ((k == 4))
        status_drive(1);
    else if ((k < (5u + msc_rows)))
        status_msc_row((k - 5u));
    else {
        const unsigned p = (((k - 5u) - msc_rows));
        const usbpad_t *pd = usbpad_get(p);
        if ((!(pd && pd->connected)))
            status_pad(
                p); // つながっていない行（つながっている行は下で毎フレーム）
    }
    status_frame();
    status_kbd();
    status_mouse();
    for (unsigned p = 0; (p < pad_rows); (p++)) {
        const usbpad_t *pd = usbpad_get(p);
        if ((pd && pd->connected))
            status_pad(p);
    }
}
