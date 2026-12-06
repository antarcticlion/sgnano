// ファイラーの VGM / VGZ プレイヤー（2026-11-09、ユーザー指示: ファームにビルトイン）。
// 外部の VGMPLAY.SGX と同じファームの音楽の口（music_play）を使い、一覧の上に窓を出す。
// 鳴らす間は FB を隠す（SMF プレイヤーと同じ理由: 音を作るタスクと表示の取得が QMI を取り合わないように）。
// Space: 一時停止、+ / -: 音量、m: Music.cfg を読み直す、ESC / q: 止めて閉じる。終わったら何かキーで閉じる。
//
// 【2026-11-09 重要】music_play は VGM を丸ごと読んで音楽のタスクを起こすので、ファイラーのフレームの中で
// 同期に呼ぶと、ファイラー（優先度 5）がアプリ（8）より上で 2 秒以上走り、ウォッチドッグ（2 秒）で再起動した。
// 読み込みは優先度 10 の専用タスク（PSRAM 16KB スタック）で行い、窓は「読み込んでいます...」を出す。
#include "filer/fvgm.h"
#include "filer/filer.h"
#include "filer/filer_int.h"
#include "filer/fstr.h"
#include "filer/fcdviz.h"
#include "app/app.h"
#include "audio/music/music.h"
#include "audio/music/music_cfg.h"
#include "audio/music/vgm_engine.h"
#include "input/keycode.h"
#include "mem/appmem.h"
#include "psram/psram.h"
#include "rtos/m33beatos.h"
#include "video/bitmap8.h"
#include "video/screen.h"
#include "video/text.h"
#include "video/vga.h"

#include <stdio.h>
#include <string.h>
#include "app/strclip.h" // 切れてよい snprintf（2026-11-28、-Wformat-truncation）

#define VX 4u
#define VY 8u
#define VW 72u
#define VH 12u
#define BAR_W (VW - 4u)
#define LOAD_STACK (16u * 1024u)

#define C_BOX TATTR(15, 1)
#define C_BAR_ON TATTR(0, 13)
#define C_BAR_OFF TATTR(7, 0)
#define C_WARN TATTR(15, 4)
#define C_END TATTR(0, 10)
// モード 7 の上 3 行・下 2 行（CD と同じ透過の文字）
#define C_VGM_FG (TATTR(15, 0) | TATTR_BG_TRANS)
#define C_VGM_DIM (TATTR(7, 0) | TATTR_BG_TRANS)
#define C_VGM_ACC (TATTR(10, 0) | TATTR_BG_TRANS)

enum {
    V_OFF,
    V_LOAD,
    V_PLAY,
    V_END,
    V_STOP
}; // V_STOP: ページで引く再生を別のタスクで止めている（2026-11-16）

static struct {
    uint8_t st;
    bool dirty, closed, ok, paused, fb_was;
    bool mode7, viz; // モード 7 のスペクトログラム中（2026-11-10）
    bool text_small_was,
        bm8_was; // モード 7 へ入る前のテキスト面・ビットマップ面（2026-11-10）
    screen_mode_t prev_mode;
    uint8_t vol, tick;
    char name[128], path[520], why[96], note[128];
    music_info_t info;
    uint32_t voice_chip[VGM_MAX_OUT];
    volatile bool load_done, stop_done;
    volatile int load_rc;
    mb_task_t tcb;
    uint8_t *stack_nc;
    uint32_t *stack;
} P;

static void fmt_time(uint32_t ms, char *o, unsigned n) {
    const uint32_t s = ((ms / 1000u));
    snprintf(o, n, "%lu:%02lu", (unsigned long)(s / 60u),
             (unsigned long)(s % 60u));
}

static void add_txt(char *o, unsigned n, const char *s) {
    const unsigned l = (unsigned)strlen(o);
    if ((l >= (n - 1u)))
        return;
    const unsigned sp = ((l ? 1u : 0u));
    if (((l + sp) >= (n - 1u)))
        return;
    if (sp)
        o[l] = ' ';
    snprintf_clip(((o + l) + sp), ((n - l) - sp), "%s", s);
}

static void chips_line(char *o, unsigned n, uint32_t c) {
    o[0] = 0;
    if ((c & VGM_CHIP_YM2203x2))
        add_txt(o, n, "YM2203 x2");
    else if ((c & VGM_CHIP_YM2203))
        add_txt(o, n, "YM2203");
    if ((c & VGM_CHIP_YM2151))
        add_txt(o, n, "YM2151");
    if ((c & VGM_CHIP_YM2149x2))
        add_txt(o, n, "YM2149 x2");
    else if ((c & VGM_CHIP_YM2149))
        add_txt(o, n, "YM2149");
    if ((c & VGM_CHIP_AY8910x2))
        add_txt(o, n, "AY-3-8910 x2");
    else if ((c & VGM_CHIP_AY8910))
        add_txt(o, n, "AY-3-8910");
    if ((c & VGM_CHIP_YM2612x2))
        add_txt(o, n, "YM2612 x2");
    else if ((c & VGM_CHIP_YM2612))
        add_txt(o, n, "YM2612");
    if ((c & VGM_CHIP_YM2610B))
        add_txt(o, n, "YM2610B");
    else if ((c & VGM_CHIP_YM2610))
        add_txt(o, n, "YM2610");
    if ((c & VGM_CHIP_YM2608))
        add_txt(o, n, "YM2608");
    if ((c & VGM_CHIP_YM3812))
        add_txt(o, n, "YM3812");
    if ((c & VGM_CHIP_YM3526))
        add_txt(o, n, "YM3526");
    if ((c & VGM_CHIP_YMF262))
        add_txt(o, n, "YMF262");
    if ((c & VGM_CHIP_C140))
        add_txt(o, n, "C140");
    if ((c & VGM_CHIP_C352))
        add_txt(o, n, "C352");
    if ((c & VGM_CHIP_RF5C68))
        add_txt(o, n, "RF5C68");
    if ((c & VGM_CHIP_RF5C164))
        add_txt(o, n, "RF5C164");
    if ((c & VGM_CHIP_FDS))
        add_txt(o, n, "FDS");
    if ((c & VGM_CHIP_HUC6280))
        add_txt(o, n, "HuC6280");
    if ((c & VGM_CHIP_K051649))
        add_txt(o, n, "K051649");
    if ((c & VGM_CHIP_K054539))
        add_txt(o, n, "K054539");
    if ((c & VGM_CHIP_OKIM6295))
        add_txt(o, n, "OKIM6295");
    if ((c & VGM_CHIP_SN76489x2))
        add_txt(o, n, "SN76489 x2");
    else if ((c & VGM_CHIP_SN76489))
        add_txt(o, n, "SN76489");
    if ((c & VGM_CHIP_NES_APU))
        add_txt(o, n, "NES APU");
    if ((c & VGM_CHIP_MSM5205))
        add_txt(o, n, "MSM5205");
    if ((c & VGM_CHIP_OKIM6258))
        add_txt(o, n, "OKIM6258");
    if ((c & VGM_CHIP_SEGAPCM))
        add_txt(o, n, "SegaPCM");
}

static void voices_line(char *o, unsigned n) {
    o[0] = 0;
    for (unsigned k = 0; ((k < P.info.voices) && (k < VGM_MAX_OUT)); (k++)) {
        char c[160], b[180];
        chips_line(c, sizeof c, P.voice_chip[k]);
        snprintf(b, sizeof b, "%u=%s", k, (c[0] ? c : "?"));
        add_txt(o, n, b);
    }
}

static void log_note(const char *what) {
    char m[200];
    snprintf_clip(m, sizeof m, "[filer] VGM: %s %s", P.name, what);
    fio_log(m);
}

// 読み込みのスタックを返す（タスクが終わってから。動いている間は返さない）
static void free_load_stack(void) {
    if ((!P.stack_nc))
        return;
    if ((P.tcb.state != MB_T_DEAD)) {
        if ((P.st == V_LOAD))
            return; // まだ music_play の中。閉じる側で止めてから
        (void)mb_task_delete((&P.tcb));
    }
    app_free_psram(P.stack_nc);
    P.stack_nc = NULL;
    P.stack = NULL;
}

static void load_task(void *arg) {
    (void)arg;
    (void)music_settings_reload(); // S:/SystemSettings/Music.cfg
    P.load_rc = music_play(P.path, 0);
    P.load_done = true;
}

static void finish(bool ok, const char *why) {
    music_info((&P.info)); // 止める前の位置・長さを残す
    P.st = V_END;
    P.ok = ok;
    P.dirty = true;
    snprintf(P.why, sizeof P.why, "%s", (why ? why : ""));
    music_stop();
    if (P.viz) {
        fcdviz_stop();
        P.viz = false;
    } // 列を止める（ビットマップの最後の絵は残す）
    log_note((ok ? "done" : ((why && why[0]) ? why : "stopped")));
}

// モード 7（CD と同じ全画面）。ビットマップは VGM エンジンの SRAM を守るため PSRAM に置く（2026-11-10）。
static bool mode_uses_fb(screen_mode_t m) {
    return ((((m == SCREEN_TEXT_FB) || (m == SCREEN_TEXT_LR_C8)) ||
             (m == SCREEN_TEXT_LR_C4)));
}

// ファイラーへ戻るとき、FB に残ったテストパターン（カラーバー）を消す。
// 戻り先が FB のモードだと screen_set_mode がテストパターンを描くため、その前に黒で埋める。
static void fb_clear_black(void) {
    const size_t bytes = ((((size_t)VGA_H_ACTIVE * VGA_V_ACTIVE) * 2u));
    if (app_fb)
        memset(app_fb, 0, bytes);
    void *disp = app_fb_page(app_fb_disp());
    if ((disp && (disp != app_fb)))
        memset(disp, 0, bytes);
}

// モード 7 を抜けて、入る前の画面へ戻す。戻り先が同じモード 7 でも、テキスト面の
// 大きさ（25 行の小面 / 30 行の大面）は必ず戻す（2026-11-10。CD の画面や前回の VGM が
// 残したモード 7 から開くと prev_mode が 7 のままになり、小さい面だけが残っていた）。
static void mode7_restore(bool clear_fb) {
    bm8_enable(false);
    const bool fb = mode_uses_fb(P.prev_mode);
    if ((fb && vga_running()))
        vga_stop(); // 消している間は出さない
    if ((fb && clear_fb))
        fb_clear_black();
    screen_text_small =
        P.text_small_was; // 画面モードが同じでも面の大きさは戻す
    app_fb_keep = true;   // 戻り先でカラーバーを描かせない
    const char *e = screen_set_mode(P.prev_mode);
    app_fb_keep = false;
    if ((((!P.bm8_was) && (P.prev_mode != SCREEN_TEXT_BM8)) && bm8_is_open()))
        (void)bm8_close(); // モード 7 のためだけに開いたビットマップを返す
    if (e) {
        printf("[filer] VGM: could not restore mode %u: %s\n",
               (unsigned)P.prev_mode, e);
        if ((!vga_running()))
            vga_start(); // 戻り先を作れなくても、同期は出し続ける
    }
}

static bool mode7_start(void) {
    P.prev_mode = screen_get_mode();
    P.text_small_was = ((text_is_open() && text_is_small()));
    P.bm8_was = bm8_is_open();
    app_fb_keep = true; // 戻り先の FB にテストパターンを描かせない
    bm8_set_prefer_psram(true);
    bm8_set_cached_psram(true);
    screen_text_small = true; // 25 行・グリフ 19 行（VGM の UI は 5 行だけ）
    const char *e = screen_set_mode(SCREEN_TEXT_BM8);
    screen_text_small = false;
    bm8_set_cached_psram(false);
    bm8_set_prefer_psram(false);
    app_fb_keep = false;
    if (e) {
        printf("[filer] VGM: screen mode 7: %s\n", e);
        mode7_restore(false);
        return false;
    }
    bm8_enable(true);
    text_clear(TATTR_CLEAR); // 入るときだけ全行を消す（描画のたびには消さない）
    P.mode7 = true;
    return true;
}

static void mode7_stop(void) {
    if ((!P.mode7))
        return;
    if (P.viz) {
        fcdviz_stop();
        P.viz = false;
    }
    mode7_restore(true);
    P.mode7 = false;
}

static void stop_task(void *arg) {
    (void)arg;
    music_stop();
    P.stop_done = true;
}
static void close_rest(void) {
    free_load_stack();
    mode7_stop();
    P.st = V_OFF;
    P.closed = true;
    if (P.fb_was)
        vga_set_fb_visible(true);
}
// 閉じる。ページで引いて鳴らしているときは、止めるのを別のタスクに任せて窓は待つ（2026-11-16: アプリ時間の中で止まるのを待つと、
// アプリのループが止まって exFAT の読み出しが進まず、音楽のタスクも止まれずにウォッチドッグで再起動した）
static void close_now(void) {
    if ((music_is_paged() && (!P.stack_nc))) {
        P.stack_nc = app_alloc_psram_high(LOAD_STACK, 8, "vgm stop stack");
        if (P.stack_nc) {
            P.stack =
                (uint32_t *)(((uintptr_t)P.stack_nc - PSRAM_NOCACHE_BASE) +
                             PSRAM_CACHED_BASE);
            P.stop_done = false;
            if ((mb_task_create((&P.tcb), "vgmstop", stop_task, NULL, P.stack,
                                LOAD_STACK, 20) == MB_OK)) {
                P.st = V_STOP;
                P.dirty = true;
                return;
            }
            app_free_psram(P.stack_nc);
            P.stack_nc = NULL;
            P.stack = NULL;
        }
    }
    music_stop();
    close_rest();
}

bool fvgm_open(const char *path, const char *name, uint32_t size,
               const char **why) {
    if ((P.st != V_OFF)) {
        *why = "already open";
        return false;
    }
    if ((!size)) {
        *why = "the file is empty";
        return false;
    }
    memset((&P), 0, sizeof P);
    snprintf(P.name, sizeof P.name, "%s", (name ? name : "?"));
    snprintf(P.path, sizeof P.path, "%s", path);
    P.fb_was = vga_fb_visible();
    vga_set_fb_visible(false);
    P.st = V_LOAD;
    P.dirty = true;
    if ((!mode7_start()))
        fio_log("[filer] VGM: mode 7 is not available; using the text window");
    P.stack_nc = app_alloc_psram_high(LOAD_STACK, 8, "vgm load stack");
    if ((!P.stack_nc)) {
        mode7_stop();
        if (P.fb_was)
            vga_set_fb_visible(true);
        P.st = V_OFF;
        *why = "no PSRAM for the loader";
        return false;
    }
    P.stack = (uint32_t *)(((uintptr_t)P.stack_nc - PSRAM_NOCACHE_BASE) +
                           PSRAM_CACHED_BASE);
    if ((mb_task_create((&P.tcb), "vgmload", load_task, NULL, P.stack,
                        LOAD_STACK, 20) != MB_OK)) {
        app_free_psram(P.stack_nc);
        P.stack_nc = NULL;
        P.stack = NULL;
        mode7_stop();
        if (P.fb_was)
            vga_set_fb_visible(true);
        P.st = V_OFF;
        *why = "could not start the loader";
        return false;
    }
    char m[220];
    snprintf(m, sizeof m, "[filer] VGM: loading %s (%lu bytes)", path,
             (unsigned long)size);
    fio_log(m);
    return true;
}

bool fvgm_active(void) {
    return ((P.st != V_OFF));
}
bool fvgm_mode7(void) {
    return P.mode7;
}

bool fvgm_take_dirty(void) {
    const bool d = P.dirty;
    P.dirty = false;
    return d;
}

bool fvgm_closed(void) {
    const bool c = P.closed;
    P.closed = false;
    return c;
}

bool fvgm_key(int key) {
    if ((P.st == V_OFF))
        return false;
    if ((P.st == V_STOP))
        return true; // 止めている間はキーを取るだけ
    if ((P.st == V_LOAD))
        return true; // 読み込み中はキーを取るだけ（窓は待つ）
    if ((P.st == V_END)) {
        close_now();
        return true;
    } // 終わったら何かキーで閉じる
    if ((((key == KEY_ESC) || (key == 'q')) || (key == 'Q'))) {
        log_note("stopped by the key");
        close_now();
        return true;
    }
    if ((key == ' ')) {
        P.paused = (!P.paused);
        music_pause(P.paused);
        P.dirty = true;
    } else if ((((key == '+') || (key == '=')) || (key == ';'))) {
        P.vol = (uint8_t)(((P.vol + 8u) > MUSIC_VOL_MAX)
                              ? MUSIC_VOL_MAX
                              : (P.vol + 8u)); // 200% まで（2026-11-14）
        music_volume(P.vol);
        P.dirty = true;
    } else if ((key == '-')) {
        P.vol = (uint8_t)((P.vol > 8u) ? (P.vol - 8u) : 0u);
        music_volume(P.vol);
        P.dirty = true;
    } else if ((P.viz && ((key == 'r') || (key == 'R')))) {
        (void)fcdviz_cycle_range();
        P.dirty = true;
    } else if (((key == 'm') || (key == 'M'))) {
        const int rc = music_settings_reload();
        snprintf(P.note, sizeof P.note,
                 L(" mix: YM2203 SSG %u%%  SN76489 %u%%  gain %u%%%s"),
                 music_ssg_pct(), music_sn_pct(), music_cfg_vgm_gain(),
                 (rc ? L(" (read error)") : ""));
        P.dirty = true;
    }
    return true;
}

void fvgm_app_time(void) {
    if ((P.st == V_STOP)) { // 別のタスクが止め終えたら残りを閉じる
        if (P.stop_done)
            close_rest();
        return;
    }
    if ((P.st == V_LOAD)) {
        if ((!P.load_done))
            return;
        free_load_stack(); // 読み込みのタスクは終わった
        if (P.load_rc) {
            music_info((&P.info));
            P.st = V_END;
            P.ok = false;
            P.dirty = true;
            snprintf(P.why, sizeof P.why, "%s",
                     (P.info.error[0] ? P.info.error : "could not play"));
            log_note(P.why);
            return;
        }
        music_info((&P.info));
        for (unsigned k = 0; ((k < P.info.voices) && (k < VGM_MAX_OUT)); (k++))
            P.voice_chip[k] = music_voice_chip(k);
        music_volume(127);
        P.vol = 127;
        P.st = V_PLAY;
        P.dirty = true;
        if (P.mode7) { // 全チップのミックス（voice 0）を CD と同じ FFT へ
            fcdviz_set_tap(music_tap);
            fcdviz_set_max_range(
                4u); // VGM は 1/1, 1/2, 1/4 まで（1/8 以上は負荷で不安定になるため）
            if (fcdviz_start())
                P.viz = true;
            else {
                fio_log(
                    "[filer] VGM: no memory for the spectrum; using the text window");
                mode7_stop(); // 音は止めない。テキストの窓へ戻る
            }
        }
        snprintf(P.note, sizeof P.note,
                 L(" mix: YM2203 SSG %u%%  SN76489 %u%%  gain %u%%"),
                 music_ssg_pct(), music_sn_pct(), music_cfg_vgm_gain());
        char m[220];
        snprintf(m, sizeof m, "[filer] VGM: playing %s (%u voice(s))", P.name,
                 P.info.voices);
        fio_log(m);
        return;
    }
    if ((P.st != V_PLAY))
        return;
    music_info((&P.info));
    if ((P.info.state == MUSIC_ERROR)) {
        finish(false, P.info.error);
        return;
    }
    if (((P.info.state == MUSIC_ENDED) || (P.info.state == MUSIC_IDLE))) {
        finish(true, NULL);
        return;
    }
    P.paused = ((P.info.state == MUSIC_PAUSED));
    for (unsigned k = 0; ((k < P.info.voices) && (k < VGM_MAX_OUT)); (k++))
        P.voice_chip[k] = music_voice_chip(k);
    if (((++P.tick) >= 4u)) {
        P.tick = 0;
        P.dirty = true;
    } // 4 回 / 秒
}

// 80 桁ぶん描いて余りを空白で埋める。UTF-8 の途中で切れないよう text_puts_clip を使う（ちらつき対策、2026-11-10 / 11-27）
static void row80(unsigned row, const char *s, uint32_t attr) {
    const unsigned used = text_puts_clip(0, row, s, TEXT_COLS, attr);
    for (unsigned c = used; (c < TEXT_COLS); (c++))
        text_put(c, row, ' ', attr);
}

// モード 7 の画面（CD と同じ、上 3 行・下 2 行だけ文字を重ねる）
static void draw_mode7(void) {
    char l[TEXT_COLS * 3], a[20], b[20], chips[180], voices[180],
        lr[TEXT_COLS + 1];
    const char *title = ((P.info.title[0] ? P.info.title : P.name));
    snprintf(l, sizeof l, L(" VGM PLAYER   %s"), title);
    row80(0, l, (C_VGM_FG | TATTR_BOLD));
    memset(lr, ' ', TEXT_COLS);
    lr[TEXT_COLS] = 0;
    lr[2] = 'L';
    lr[22] = 'R';
    row80(1, lr, C_VGM_ACC);
    if ((P.st == V_LOAD)) {
        row80(2, L(" 読み込んでいます..."), C_VGM_FG);
        row80(4, L(" しばらくお待ちください"), C_VGM_DIM);
        return;
    }
    row80(4, "", C_VGM_DIM); // 読み込み中の行を消す
    if ((P.st == V_END)) {
        row80(2, (P.ok ? L(" 終了しました") : L(" 止まりました")),
              (P.ok ? C_END : C_WARN));
        row80(4, L(" 何かキーを押すと閉じます"), C_VGM_DIM);
    } else {
        row80(
            2,
            L(" Space: 一時停止   +/-: 音量   r: レンジ   m: MIX   ESC: 止めて閉じる"),
            C_VGM_DIM);
    }
    chips_line(chips, sizeof chips, P.info.chips);
    voices_line(voices, sizeof voices);
    snprintf(l, sizeof l, " chips: %s   voices: %s", (chips[0] ? chips : "?"),
             (voices[0] ? voices : "?"));
    row80(23, l, C_VGM_DIM);
    fmt_time(P.info.pos_ms, a, sizeof a);
    fmt_time(P.info.len_ms, b, sizeof b);
    snprintf(l, sizeof l,
             " %s / %s  1/%u  loop %u  vol %u%%  load %u%%  underruns %u  %s",
             a, b, fcdviz_get_range(), P.info.loops,
             (((P.vol * 100u) + 63u) / 127u), P.info.load_pct, P.info.underruns,
             (P.paused ? L("PAUSED") : ""));
    row80(24, l, C_VGM_DIM);
}

void fvgm_draw(void) {
    if ((P.st == V_OFF))
        return;
    if (P.mode7) {
        draw_mode7();
        return;
    }
    for (unsigned r = 0; (r < VH); (r++))
        for (unsigned k = 0; (k < VW); (k++))
            text_put((VX + k), (VY + r), ' ', C_BOX);
    char l[TEXT_COLS * 3], a[20], b[20], chips[160], voices[160];

    snprintf(l, sizeof l, L(" VGM プレイヤー   %s"), P.name);
    text_puts_clip((VX + 1u), VY, l, (VW - 2u), (C_BOX | TATTR_BOLD));
    if ((P.st == V_LOAD)) {
        text_puts_clip((VX + 1u), (VY + 2u), L(" 読み込んでいます..."), (VW - 2u), C_BOX);
        text_puts_clip((VX + 1u), (VY + 8u), L(" しばらくお待ちください"), (VW - 2u), C_BOX);
        filer_frame(VX, VY, VW, VH);
        return;
    }
    text_puts_clip((VX + 1u), (VY + 1u), (P.info.title[0] ? P.info.title : P.name), (VW - 2u),
                   C_BOX);
    if (((P.info.game[0] || P.info.system[0]) || P.info.author[0])) {
        snprintf(l, sizeof l, "%s%s%s%s%s", P.info.game,
                 (P.info.system[0] ? " / " : ""), P.info.system,
                 (P.info.author[0] ? " / " : ""), P.info.author);
        text_puts_clip((VX + 1u), (VY + 2u), l, (VW - 2u), C_BOX);
    }
    chips_line(chips, sizeof chips, P.info.chips);
    voices_line(voices, sizeof voices);
    snprintf(l, sizeof l, " chips: %s", (chips[0] ? chips : "?"));
    text_puts_clip((VX + 1u), (VY + 3u), l, (VW - 2u), C_BOX);
    snprintf(l, sizeof l, " voices: %s", (voices[0] ? voices : "?"));
    text_puts_clip((VX + 1u), (VY + 4u), l, (VW - 2u), C_BOX);

    const uint32_t len = P.info.len_ms;
    uint32_t pos = P.info.pos_ms;
    if (((P.st == V_END) && P.ok))
        pos = len;
    if ((pos > len))
        pos = len;
    const unsigned fill =
        ((len ? (unsigned)(((uint64_t)pos * BAR_W) / len) : 0u));
    const unsigned bx = ((VX + 2u));
    for (unsigned k = 0; (k < BAR_W); (k++))
        text_put((bx + k), (VY + 6u), ' ', ((k < fill) ? C_BAR_ON : C_BAR_OFF));
    if ((P.st == V_END)) {
        const char *t = ((P.ok ? L("終了しました") : L("止まりました")));
        unsigned tw = 0;
        for (const char *q = t; (*q); (q++))
            if ((((uint8_t)(*q) & 0xC0u) != 0x80u))
                tw += ((((uint8_t)(*q) < 0x80u) ? 1u : 2u));
        text_puts((bx + ((BAR_W > tw) ? ((BAR_W - tw) / 2u) : 0u)), (VY + 6u),
                  t, (P.ok ? C_END : TATTR(15, 2)));
    }
    fmt_time(pos, a, sizeof a);
    fmt_time(len, b, sizeof b);
    snprintf(
        l, sizeof l,
        L(" %s / %s   loop %u   voices %u   vol %u%%   load %u%%   underruns %u   %s"),
        a, b, P.info.loops, P.info.voices, (((P.vol * 100u) + 63u) / 127u),
        P.info.load_pct, P.info.underruns, (P.paused ? L("PAUSED") : ""));
    text_puts_clip((VX + 1u), (VY + 7u), l, (VW - 2u), C_BOX);
    if ((P.st == V_END))
        text_puts_clip((VX + 1u), (VY + 8u), L(" 何かキーを押すと閉じます"), (VW - 2u),
                       C_BOX);
    if ((P.st == V_STOP))
        text_puts_clip((VX + 1u), (VY + 8u), L(" 止めています..."), (VW - 2u), C_BOX);
    else
        text_puts_clip((VX + 1u), (VY + 8u),
            L(" Space: 一時停止   +/-: 音量   m: MIX   ESC: 止めて閉じる"), (VW - 2u),
            C_BOX);
    if ((((P.st == V_END) && (!P.ok)) && P.why[0]))
        text_puts_clip((VX + 1u), (VY + 9u), P.why, (VW - 2u), C_WARN);
    else if (P.note[0])
        text_puts_clip((VX + 1u), (VY + 9u), P.note, (VW - 2u), C_BOX);
    filer_frame(VX, VY, VW, VH);
}
