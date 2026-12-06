// ファイラーの SMF / SGT プレイヤー（2026-10-18、SGT は 2026-10-29）。一覧で .mid / .smf / .sgt を Enter で選ぶと、窓を出して鳴らす。
//
// 段取り: ファイルを PSRAM へ読み込む（fload、ビュアーと同じ）-> シーケンサー（sndseq_play、曲データを自分の置き場へ写す）に渡し、
// 読み込みの置き場はすぐ返す -> 鳴っている間は経過を出す。q / ESC で止めて閉じる、Space で一時停止・再開。
// 終わったら「終了しました」と出し、何かキーで閉じる。音を開く・閉じる（消音を解く・戻す）のもここ（Ruby の Sound と同じ snd_open / snd_close）。
// 画面とキーだけでフラッシュ・アプリ時間（読み込みの受け口は fload.c、SRAM）。
// **開いている間は FB を隠す**（閉じたら元へ）: シーケンサーのタスク（core1）はアプリ時間の外で PSRAM の曲データを読み、フラッシュのコードを走らせるので、
// FB を表示したままだと表示の取得と QMI を取り合って同期が乱れた（2026-10-18 ユーザー報告。Ruby の Sound は取得の間 core1 を待たせる仕組みで防いでいる）
#include "filer/fstr.h"
#include "filer/fview.h"
#include "filer/filer_int.h"
#include "filer/filer.h"
#include "audio/audio.h"
#include "audio/sndmgr.h"
#include "audio/sndseq.h"
#include "input/keycode.h"
#include "midi/midi.h"
#include "video/text.h"
#include "video/vga.h"
#include "video/video.h"

#include <stdio.h>
#include <string.h>

#define SMF_MAX                                                                \
    (1024u * 1024u) // 読み込む大きさの上限（SMF / SGT はふつう数十 KB）
#define C_BOX TATTR(15, 1)
#define C_BAR_ON TATTR(0, 13)
#define C_BAR_OFF TATTR(7, 0)
#define C_WARN TATTR(14, 1)
#define C_END TATTR(0, 10)
#define BOX_X 10u
#define BOX_Y 10u
#define BOX_W 60u
#define BOX_H 8u
#define BAR_W 52u
#define REDRAW_FRAMES 10u // 鳴っている間は 6 回 / 秒

enum { S_OFF, S_LOAD, S_PLAY, S_END };

static struct {
    uint8_t st;
    bool dirty, closed, ok;
    bool
        release; // 閉じたあとも、読み込みの置き場を返し終えるまで fload_close を呼ぶ
    bool fb_was; // 開く前に FB を表示していた（閉じたら戻す）
    unsigned tick;
    uint8_t
        midi_mode; // 0 = 内部シンセ, 1 = MIDI OUT へも送る, 2 = MIDI OUT だけ
    uint32_t len_ms;
    char name[64];
    char why[64];
} P;

static void fmt_time(uint32_t ms, char *out, unsigned n) {
    const uint32_t s = ((ms / 1000u));
    snprintf(out, n, "%2lu:%02lu", (unsigned long)(s / 60u),
             (unsigned long)(s % 60u));
}

static void sound_on(void) {
    audio_log_quiet =
        true; // アプリ時間の中で printf しない（消音を解いたときのログ）
    snd_open();
}
static void sound_off(void) {
    sndseq_end_all();
    snd_close();
    audio_log_quiet = false;
}

static void finish(bool ok, const char *why) {
    P.st = S_END;
    P.ok = ok;
    P.dirty = true;
    snprintf(P.why, sizeof P.why, "%s", (why ? why : ""));
    sndseq_midi_out(false);
    if (snd_is_open())
        snd_master(100);
    sound_off();
    char m[160];
    snprintf(m, sizeof m, "[filer] SONG: %s %s%s%s", P.name,
             (ok ? "done" : "stopped"), ((why && why[0]) ? " -- " : ""),
             (why ? why : ""));
    fio_log(m);
}

bool fsmf_open(const char *path, const char *name, uint32_t size,
               const char **why) {
    if ((P.st != S_OFF)) {
        *why = "already open";
        return false;
    }
    if ((!size)) {
        *why = "the file is empty";
        return false;
    }
    if ((size > SMF_MAX)) {
        *why = "too large for a song (1MB at most)";
        return false;
    }
    if ((!fload_open(path, size, why)))
        return false;
    memset((&P), 0, sizeof P);
    P.midi_mode = 0;
    sndseq_midi_out(false);
    P.fb_was = vga_fb_visible();
    vga_set_fb_visible(false);
    snprintf(P.name, sizeof P.name, "%s", name);
    P.st = S_LOAD;
    P.dirty = true;
    char m[120];
    snprintf(m, sizeof m, "[filer] SONG: open %s (%lu bytes)", name,
             (unsigned long)size);
    fio_log(m);
    return true;
}

bool fsmf_active(void) {
    return ((P.st != S_OFF));
}

bool fsmf_closed(void) {
    const bool c = P.closed;
    P.closed = false;
    return c;
}

bool fsmf_take_dirty(void) {
    const bool d = P.dirty;
    P.dirty = false;
    return d;
}

static void close_now(void) {
    sndseq_midi_out(false);
    if (snd_is_open())
        snd_master(100);
    if ((P.st == S_PLAY))
        sound_off();
    P.release =
        (!fload_close()); // 取りやめた読み込みが止まっていなければ、止まるまで fsmf_app_time が返す
    P.st = S_OFF;
    P.closed = true;
    if (P.fb_was)
        vga_set_fb_visible(true);
}

bool fsmf_key(int key) {
    if ((P.st == S_OFF))
        return false;
    if (((key == 'm') ||
         (key == 'M'))) { // MIDI OUT: 内部のみ -> 両方 -> 外部のみ
        P.midi_mode = (uint8_t)((P.midi_mode + 1u) % 3u);
        sndseq_midi_out((P.midi_mode != 0));
        if (snd_is_open())
            snd_master(((P.midi_mode == 2u) ? 0u : 100u));
        P.dirty = true;
        return true;
    }
    switch (P.st) {
    case S_END:
        close_now();
        return true; // 終わったら何かキーで閉じる
    case S_LOAD:
        if ((((key == KEY_ESC) || (key == 'q')) || (key == 'Q'))) {
            fload_abort();
            finish(false, "cancelled");
        }
        return true;
    default:
        if ((((key == KEY_ESC) || (key == 'q')) ||
             (key == 'Q'))) { // 強制終了: 止めて閉じる
            fio_log("[filer] SONG: stopped by the key");
            close_now();
        } else if ((key == ' ')) {
            sndseq_pause((!sndseq_paused()));
            P.dirty = true;
        }
        return true;
    }
}

void fsmf_app_time(void) {
    switch (P.st) {
    case S_LOAD:
        fload_app_time(NULL, NULL);
        if (fload_active())
            return;
        if ((fload_failed() || (fload_loaded() < fload_size()))) {
            fload_close();
            finish(false, "could not read the file");
            return;
        }
        if ((video_app_us_left() < 1000u))
            return; // 渡すのは次のフレームで（写すのと長さを数えるのに少しかかる）
        {
            const char *why = "";
            sound_on();
            snd_master(((P.midi_mode == 2u) ? 0u : 100u));
            const bool ok =
                sndseq_play(fload_data(), fload_loaded(), false, (&why));
            fload_close(); // シーケンサーが写したので、読み込みの置き場は返す
            if ((!ok)) {
                finish(false, why);
                return;
            }
            P.len_ms = sndseq_length_ms();
            P.st = S_PLAY;
            P.dirty = true;
            char m[120];
            snprintf(m, sizeof m, "[filer] SONG: playing %s (%lu.%03lu s)",
                     P.name, (unsigned long)(P.len_ms / 1000u),
                     (unsigned long)(P.len_ms % 1000u));
            fio_log(m);
        }
        return;
    case S_PLAY:
        if ((!sndseq_playing())) {
            finish(true, NULL);
            return;
        }
        if (((++P.tick) >= REDRAW_FRAMES)) {
            P.tick = 0;
            P.dirty = true;
        }
        return;
    case S_END:
        fload_close(); // 取りやめた読み込みが止まったら返す（何度呼んでもよい）
        return;
    default:
        if (P.release)
            P.release = (!fload_close());
        return;
    }
}

void fsmf_draw(void) {
    if ((P.st == S_OFF))
        return;
    for (unsigned r = 0; (r < BOX_H); (r++))
        for (unsigned k = 0; (k < BOX_W); (k++))
            text_put((BOX_X + k), (BOX_Y + r), ' ', C_BOX);
    char l[TEXT_COLS * 3], a[12], b[12];
    snprintf(l, sizeof l, L(" SMF / SGT プレイヤー   %s"), P.name);
    text_puts_clip((BOX_X + 1u), BOX_Y, l, (BOX_W - 2u), (C_BOX | TATTR_BOLD));
    uint32_t pos = 0, len = P.len_ms;
    if ((P.st == S_PLAY))
        pos = sndseq_position_ms();
    if (((P.st == S_END) && P.ok))
        pos = len;
    if ((pos > len))
        pos = len;
    unsigned fill = ((len ? (unsigned)(((uint64_t)pos * BAR_W) / len) : 0u));
    if ((P.st == S_LOAD)) {
        const uint32_t sz = fload_size();
        fill =
            ((sz ? (unsigned)(((uint64_t)fload_loaded() * BAR_W) / sz) : 0u));
    }
    const unsigned bx = ((BOX_X + ((BOX_W - BAR_W) / 2u)));
    for (unsigned k = 0; (k < BAR_W); (k++))
        text_put((bx + k), (BOX_Y + 2u), ' ',
                 ((k < fill) ? C_BAR_ON : C_BAR_OFF));
    if ((P.st == S_END)) { // 終わったら、バーの上に「終了しました」
        const char *t = ((P.ok ? L("終了しました") : L("止まりました")));
        text_puts((bx + ((BAR_W - 12u) / 2u)), (BOX_Y + 2u), t,
                  (P.ok ? C_END : TATTR(15, 2)));
    }
    fmt_time(pos, a, sizeof a);
    fmt_time(len, b, sizeof b);
    switch (P.st) {
    case S_LOAD:
        snprintf(l, sizeof l, L(" 読み込んでいます... %lu / %lu バイト"),
                 (unsigned long)fload_loaded(), (unsigned long)fload_size());
        break;
    case S_PLAY:
        snprintf(l, sizeof l, L(" %s / %s   %s   ポート %u"), a, b,
                 (sndseq_paused() ? L("一時停止") : L("再生中")),
                 snd_port_count());
        break;
    default:
        snprintf(l, sizeof l, " %s / %s", a, b);
        break;
    }
    text_puts_clip((BOX_X + 1u), (BOX_Y + 4u), l, (BOX_W - 2u), C_BOX);
    if ((((P.st == S_END) && (!P.ok)) && P.why[0])) {
        snprintf(l, sizeof l, " %s", P.why);
        text_puts_clip((BOX_X + 1u), (BOX_Y + 5u), l, (BOX_W - 2u), C_WARN);
    }
    const char *g =
        (((P.st == S_END)
              ? L(" 何かキーを押すと閉じます")
              : ((P.st == S_PLAY)
                     ? L(" Space: 一時停止  m: MIDI OUT  q / ESC: 止める")
                     : L(" q / ESC: やめる"))));
    text_puts_clip((BOX_X + 1u), (BOX_Y + 6u), g, (BOX_W - 2u), C_BOX);
    if ((midi_available() || midi_usb_available())) {
        const unsigned r = midi_output_route();
        const char *route = ((((r & MIDI_ROUTE_DIN) && (r & MIDI_ROUTE_USB))
                                  ? "DIN+USB"
                                  : ((r & MIDI_ROUTE_USB) ? "USB" : "DIN")));
        snprintf(l, sizeof l, L(" MIDI: %s   out %s%s"),
                 ((P.midi_mode == 0u)
                      ? L("OFF")
                      : ((P.midi_mode == 1u) ? L("OUT") : L("ONLY"))),
                 route, (midi_usb_available() ? L(" (USB MIDI)") : ""));
    } else
        snprintf(l, sizeof l, L(" MIDI: -- (no MIDI OUT)"));
    text_puts_clip((BOX_X + 1u), (BOX_Y + 7u), l, (BOX_W - 2u), C_BOX);
    filer_frame(BOX_X, BOX_Y, BOX_W, BOX_H);
}
