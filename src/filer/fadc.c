// ファイラー: ADC のステレオ入力を取り込んでボイス 0 から鳴らす画面（2026-10-09、Shift+F9 で入り q / ESC で抜ける）。
// 取り込みと鳴らすのは adcin.c（割り込みは SRAM）。ここは画面とキーだけで、フラッシュ・アプリ時間。
#include "filer/fview.h"
#include "filer/filer_int.h"
#include "audio/adcin.h"
#include "audio/audio.h"
#include "input/keycode.h"
#include "mem/appmem.h"
#include "video/text.h"
#include "video/video.h"

#include <stdio.h>
#include <string.h>

#define C_HEAD TATTR(15, 1)
#define C_KEY (TATTR(13, 0) | TATTR_BG_TRANS)
#define C_VAL (TATTR(15, 0) | TATTR_BG_TRANS)
#define C_BAR (TATTR(10, 0) | TATTR_BG_TRANS) // 明るい緑
#define C_HOT (TATTR(9, 0) | TATTR_BG_TRANS)  // 明るい赤（-1dBFS 以上）
#define C_DIM (TATTR(8, 0) | TATTR_BG_TRANS)
#define C_ERR (TATTR(10, 0) | TATTR_BG_TRANS)
#define C_GUIDE TATTR(0, 7)

#define BAR_X 8u
#define BAR_CELLS 50u    // -60dBFS .. 0dBFS
#define REDRAW_FRAMES 6u // 約 10 回 / 秒

static struct {
    bool open, full; // full = 全体を描き直す
    unsigned tick;
    uint16_t hold[2]; // 振れ幅のピークの保持（ゆっくり下げる）
    char why[80];
} F;

static void *compose;
static bool compose_psram;

// dBFS x 10（-600 まで）。libm の log10f は SRAM に入ってテスト用アプリの空きを食うので、log2 の近似から求める
// （log2(x) ≒ 最上位ビットの位置 + 残りの比。誤差 0.5dB 程度。メーターには十分）
static int db10(uint16_t peak) {
    if ((!peak))
        return -600;
    const unsigned msb = ((31u - (unsigned)__builtin_clz(peak)));
    const int log2_q8 = (((int)(msb << 8) + (int)(((peak - (1u << msb)) << 8) >>
                                                  msb))); // log2(peak) x 256
    const int d = ((((log2_q8 - (15 * 256)) * 602) /
                    2560)); // 20log10(2) = 6.02 dB / ビット
    return (((d < -600) ? -600 : ((d > 0) ? 0 : d)));
}

static void bar(unsigned y, const char *name, uint16_t peak, uint16_t hold,
                uint16_t dc) {
    char s[96];
    text_puts(1, y, name, C_KEY);
    const int d = db10(peak), h = db10(hold);
    const unsigned cells = (unsigned)(((d + 600) * (int)BAR_CELLS) / 600),
                   hc = (unsigned)(((h + 600) * (int)BAR_CELLS) / 600);
    for (unsigned k = 0; (k < BAR_CELLS); (k++)) {
        const bool on = ((k < cells)), mark = ((hc && (k == (hc - 1u))));
        const uint16_t a = ((
            (k >= (BAR_CELLS - 1u)) ? C_HOT : ((on || mark) ? C_BAR : C_DIM)));
        text_put((BAR_X + k), y, (on ? '#' : (mark ? '|' : '.')),
                 a); // ASCII（ROM のブロック文字 U+25xx は全角で桁がずれる）
    }
    snprintf(s, sizeof s, " %4d.%d dBFS", (d / 10),
             (((d < 0) ? (-d) : d) % 10));
    text_puts((BAR_X + BAR_CELLS), y, s, C_VAL);
    // 直流分: ADC の値 -> ピンの電圧 -> 入力の電圧（1/2 に分圧されている）
    const unsigned mv = ((((unsigned)dc * 3300u) / 4095u));
    snprintf(s, sizeof s, "DC %4u (pin %u.%02u V, input %u.%02u V)", dc,
             (mv / 1000u), ((mv / 10u) % 100u), ((mv * 2u) / 1000u),
             (((mv * 2u) / 10u) % 100u));
    text_puts(BAR_X, (y + 1u), s, C_DIM);
}

static void draw(void) {
    if ((!compose)) {
        compose = app_alloc_psram(
            TEXT_COMPOSE_BYTES, 4,
            "adc compose"); // 2026-11-03: PSRAM を先に（SRAM を残す）
        compose_psram = ((compose != NULL));
        if ((!compose))
            compose = app_alloc(TEXT_COMPOSE_BYTES, 4, "adc compose");
    }
    if (compose)
        text_compose_begin(compose);
    text_clear(TATTR_CLEAR);
    for (unsigned k = 0; (k < TEXT_COLS); (k++))
        text_put(k, 0, ' ', C_HEAD);
    text_puts(0, 0, " ADC stereo in -> voice 0   96 kHz", C_HEAD);
    if ((!adcin_active())) {
        text_puts(1, 2, "Could not start:", C_ERR);
        text_puts_clip(1, 3, F.why, (TEXT_COLS - 2u), C_VAL);
    } else {
        adcin_stats_t st;
        adcin_stats((&st));
        for (
            unsigned c = 0; (c < 2);
            (c++)) { // 保持: 上がったら追い、下がるときは少しずつ（約 2 秒で 1/10）
            if ((st.peak[c] > F.hold[c]))
                F.hold[c] = st.peak[c];
            else
                F.hold[c] = (uint16_t)(F.hold[c] - (F.hold[c] / 16u));
        }
        bar(3, "L GP40", st.peak[0], F.hold[0], st.dc[0]);
        bar(6, "R GP41", st.peak[1], F.hold[1], st.dc[1]);
        char s[120];
        snprintf(
            s, sizeof s,
            "%lu frames (%lu s)   dropped %lu   playback underruns %lu   ADC FIFO overflows %lu",
            (unsigned long)st.frames,
            (unsigned long)(st.frames / ADCIN_RATE_HZ),
            (unsigned long)st.dropped, (unsigned long)st.underruns,
            (unsigned long)st.fifo_over);
        text_puts_clip(1, 10, s, (TEXT_COLS - 2u), C_VAL);
        text_puts_clip(
            1, 12,
            "The inputs are divided by 2 (10k + 10k). Audio swings around the DC level above;",
            (TEXT_COLS - 2u), C_DIM);
        text_puts_clip(
            1, 13,
            "with no bias the lower half is clipped at 0 V. The DC is removed (high-pass about 4 Hz).",
            (TEXT_COLS - 2u), C_DIM);
    }
    for (unsigned k = 0; (k < TEXT_COLS); (k++))
        text_put(k, (TEXT_ROWS - 1u), ' ', C_GUIDE);
    text_puts(1, (TEXT_ROWS - 1u), "q ESC  back to the list (stops the input)",
              C_GUIDE);
    if (compose)
        text_compose_end();
}

bool fadc_open(const char **why) {
    if (F.open) {
        *why = "already open";
        return false;
    }
    memset((&F), 0, sizeof F);
    audio_log_quiet = true; // アプリ時間の中で printf しない
    const char *e = adcin_start();
    if (e) {
        audio_log_quiet = false;
        *why = e;
        return false;
    }
    audio_mute_all(
        false); // ファイラーは無音にしているので、この画面の間だけ解く
    F.open = true;
    F.full = true;
    fio_log("[filer] ADC in: GP40 (L) / GP41 (R) at 96000 Hz -> voice 0");
    return true;
}

static void close_now(void) {
    adcin_stats_t st;
    adcin_stop();
    adcin_stats((&st));
    audio_mute_all(true);
    audio_log_quiet = false;
    if (compose) {
        text_compose_drop(compose);
        if (compose_psram)
            app_free_psram(compose);
        else
            app_free(compose);
        compose = NULL;
        compose_psram = false;
    }
    F.open = false;
    char m[200];
    snprintf(
        m, sizeof m,
        "[filer] ADC in stopped: %lu frames (%lu s), dropped %lu, playback underruns %lu, ADC FIFO overflows %lu, DC L %u R %u",
        (unsigned long)st.frames, (unsigned long)(st.frames / ADCIN_RATE_HZ),
        (unsigned long)st.dropped, (unsigned long)st.underruns,
        (unsigned long)st.fifo_over, st.dc[0], st.dc[1]);
    fio_log(m);
}

void fadc_close(void) {
    if (F.open)
        close_now();
}
bool fadc_active(void) {
    return F.open;
}

bool fadc_key(int key) {
    if ((!F.open))
        return false;
    if ((((key == 'q') || (key == 'Q')) || (key == KEY_ESC))) {
        close_now();
        return true;
    }
    return false;
}

bool fadc_app_time(void) {
    if ((!F.open))
        return false;
    if ((F.full || ((++F.tick) >= REDRAW_FRAMES))) {
        if ((video_app_us_left() < 1000u))
            return true; // 次のフレームへ
        F.tick = 0;
        F.full = false;
        draw();
    }
    return true;
}
