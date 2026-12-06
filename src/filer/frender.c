// ファイラー: VGM/VGZ を 96kHz/24bit WAV に書き出す（2026-11-09、ユーザー指示: Alt+F8）。
// music_render_wav は曲の長さの 1〜3 倍かかるので、ファイラーのタスクでは待たず、専用のタスク（PSRAM のスタック）で回す。
// 窓は fjob と同じ形。ESC で止める（止めたファイルは消す）。終わったら何かキーで閉じ、ファイラーが一覧を読み直す。
#include "filer/frender.h"
#include "filer/filer.h"
#include "filer/fstr.h"
#include "filer/fview.h"
#include "audio/music/music.h"
#include "mem/appmem.h"
#include "pico/stdlib.h"
#include "psram/psram.h"
#include "rtos/m33beatos.h"
#include "ruby/rbfs.h"
#include "video/text.h"

#include <stdio.h>
#include <string.h>
#include "app/strclip.h" // 切れてよい snprintf（2026-11-28、-Wformat-truncation）

#define STACK_BYTES (16u * 1024u)

#define C_BOX TATTR(15, 1)
#define C_BAR_ON TATTR(0, 13)
#define C_BAR_OFF TATTR(7, 0)
#define C_WARN TATTR(15, 4)
#define BOX_X 4u
#define BOX_Y 9u
#define BOX_W 72u
#define BOX_H 10u

typedef struct {
    mb_task_t tcb;
    uint8_t *stack_nc; // app_alloc_psram_high が返した所（返すときに使う）
    uint32_t *stack;   // キャッシュの窓
    char in[256], out[256];
    volatile bool done, canceled;
    bool finished, dirty;
    unsigned last_pct, last_sec;
    uint64_t start_us, end_us;
    int rc;
} frender_t;

static frender_t *FR;
static bool closed_once;
static char last_summary[160];

static void render_task(void *arg) {
    (void)arg;
    FR->rc = music_render_wav(FR->in, FR->out);
    FR->end_us = time_us_64();
    if ((FR->rc && FR->canceled))
        (void)rbfs_delete(FR->out); // 途中で止めた: 半端なファイルを残さない
    FR->done = true;
}

static void fmt_elapsed(char *out, unsigned n, uint64_t seconds) {
    const unsigned h = (unsigned)(seconds / 3600u),
                   m = (unsigned)((seconds / 60u) % 60u),
                   s = (unsigned)(seconds % 60u);
    if (h)
        snprintf(out, n, "%u:%02u:%02u", h, m, s);
    else
        snprintf(out, n, "%u:%02u", m, s);
}

static uint64_t elapsed_us(void) {
    if ((!FR))
        return 0;
    const uint64_t end =
        (((FR->done && FR->end_us) ? FR->end_us : time_us_64()));
    return (((end > FR->start_us) ? (end - FR->start_us) : 0));
}

bool frender_start(const char *in_path, const char *out_path,
                   const char **why) {
    *why = NULL;
    if (FR) {
        *why = "a WAV render is already running";
        return false;
    }
    if (((((!in_path) || (!out_path)) || (!in_path[0])) || (!out_path[0]))) {
        *why = "no path";
        return false;
    }
    if (((strlen(in_path) >= sizeof FR->in) ||
         (strlen(out_path) >= sizeof FR->out))) {
        *why = "the path is too long";
        return false;
    }
    FR = app_alloc_high(sizeof *FR, 4, "render job");
    if ((!FR)) {
        *why = "no memory";
        return false;
    }
    memset(FR, 0, sizeof *FR);
    snprintf(FR->in, sizeof FR->in, "%s", in_path);
    snprintf(FR->out, sizeof FR->out, "%s", out_path);
    FR->start_us = time_us_64();
    last_summary[0] = 0;
    FR->stack_nc = app_alloc_psram_high(STACK_BYTES, 8, "render stack");
    if ((!FR->stack_nc)) {
        app_free(FR);
        FR = NULL;
        *why = "no PSRAM for the render stack";
        return false;
    }
    FR->stack = (uint32_t *)(((uintptr_t)FR->stack_nc - PSRAM_NOCACHE_BASE) +
                             PSRAM_CACHED_BASE);
    const int rc = mb_task_create((&FR->tcb), "wavout", render_task, NULL,
                                  FR->stack, STACK_BYTES, 20);
    if ((rc != MB_OK)) {
        app_free_psram(FR->stack_nc);
        app_free(FR);
        FR = NULL;
        *why = "could not start the render task";
        return false;
    }
    printf("[filer] render: %s -> %s\n", FR->in, FR->out);
    return true;
}

bool frender_active(void) {
    return ((FR != NULL));
}

static void free_job(void) {
    if ((FR->tcb.state != MB_T_DEAD))
        (void)mb_task_delete((&FR->tcb));
    if (FR->stack_nc)
        app_free_psram(FR->stack_nc);
    char t[24];
    fmt_elapsed(t, sizeof t, (elapsed_us() / 1000000u));
    const char *base = strrchr(FR->in, '/');
    base = ((base ? (base + 1) : FR->in));
    const char *fmt =
        ((FR->canceled ? L("WAV 書き出し: %s 中止（%s）")
                       : (FR->rc ? L("WAV 書き出し: %s 失敗（%s）")
                                 : L("WAV 書き出し: %s 合計 %s"))));
    snprintf(last_summary, sizeof last_summary, fmt, base, t);
    app_free(FR);
    FR = NULL;
}

bool frender_result(char *out, unsigned n) {
    if ((((!last_summary[0]) || (!out)) || (!n)))
        return false;
    snprintf(out, n, "%s", last_summary);
    last_summary[0] = 0;
    return true;
}

bool frender_take_dirty(void) {
    if (((!FR) || (!FR->dirty)))
        return false;
    FR->dirty = false;
    return true;
}

void frender_app_time(void) {
    if ((!FR))
        return;
    if (FR->done) {
        if ((!FR->finished)) {
            FR->finished = true;
            FR->dirty = true; // 「終了しました」を出す
            printf("[filer] render %s (%d)\n", (FR->rc ? "failed" : "done"),
                   FR->rc);
        }
        return;
    }
    const unsigned pct =
        music_render_progress(); // 進みが変わったら窓を描き直す（2026-11-09）
    if ((pct != FR->last_pct)) {
        FR->last_pct = pct;
        FR->dirty = true;
    }
    const unsigned sec =
        (unsigned)(elapsed_us() / 1000000u); // 経過時間は 1 秒ごと
    if ((sec != FR->last_sec)) {
        FR->last_sec = sec;
        FR->dirty = true;
    }
}

// UTF-8 の文を幅 w 桁で折り返して lines 行まで置く（理由が長いとき用。2026-11-09）
static void put_wrapped(unsigned x, unsigned y, unsigned w, unsigned lines,
                        const char *s, uint32_t attr) {
    unsigned cx = x, cy = y;
    while (((*s) && lines)) {
        const uint8_t c = (uint8_t)(*s);
        unsigned nb =
            (((c < 0x80) ? 1u
                         : (((c & 0xE0) == 0xC0)
                                ? 2u
                                : (((c & 0xF0) == 0xE0)
                                       ? 3u
                                       : (((c & 0xF8) == 0xF0) ? 4u : 1u)))));
        uint32_t cp = ((
            (nb == 1u)
                ? c
                : (uint32_t)(c & ((nb == 2u) ? 0x1Fu
                                             : ((nb == 3u) ? 0x0Fu : 0x07u)))));
        for (unsigned k = 1; (k < nb); (k++)) {
            if ((((uint8_t)s[k] & 0xC0) != 0x80)) {
                nb = k;
                break;
            }
            cp = (((cp << 6) | ((uint8_t)s[k] & 0x3Fu)));
        }
        const unsigned cw = (((cp < 0x80u) ? 1u : text_cell_width(cp)));
        if ((cw > w))
            break;
        if (((cx + cw) > (x + w))) {
            cx = x;
            cy++;
            if (((--lines) == 0u))
                break;
        }
        text_put(cx, cy, cp, attr);
        cx += cw;
        s += nb;
    }
}

void frender_draw(void) {
    if ((!FR))
        return;
    for (unsigned r = 0; (r < BOX_H); (r++))
        for (unsigned k = 0; (k < BOX_W); (k++))
            text_put((BOX_X + k), (BOX_Y + r), ' ', C_BOX);
    char l[TEXT_COLS * 3];
    const char *base = strrchr(FR->in, '/');
    snprintf(l, sizeof l, L(" WAV 書き出し（96kHz / 24bit）: %s"),
             (base ? (base + 1) : FR->in));
    text_puts_clip((BOX_X + 1u), BOX_Y, l, (BOX_W - 2u), C_BOX);
    snprintf_clip(l, sizeof l, " %s", FR->out);
    text_puts_clip((BOX_X + 1u), (BOX_Y + 1u), l, (BOX_W - 2u), C_BOX);

    unsigned pct = music_render_progress();
    if ((FR->done && (FR->rc == 0)))
        pct = 100;
    const unsigned bar_w = ((BOX_W - 4u));
    const unsigned fill = (((pct > 100u) ? 100u : pct));
    const unsigned bx = ((BOX_X + 2u));
    for (unsigned k = 0; (k < bar_w); (k++))
        text_put((bx + k), (BOX_Y + 3u), ' ',
                 ((((k * 100u) / bar_w) < fill) ? C_BAR_ON : C_BAR_OFF));
    char et[24];
    fmt_elapsed(et, sizeof et, (elapsed_us() / 1000000u));
    if (FR->done) {
        const char *t =
            ((FR->rc ? (FR->canceled ? L("中止しました") : L("失敗しました"))
                     : L("終了しました")));
        unsigned tw = 0;
        for (const char *q = t; (*q); (q++))
            if ((((uint8_t)(*q) & 0xC0u) != 0x80u))
                tw += ((((uint8_t)(*q) < 0x80u) ? 1u : 2u));
        text_puts((bx + ((bar_w > tw) ? ((bar_w - tw) / 2u) : 0u)),
                  (BOX_Y + 3u), t, (FR->rc ? TATTR(15, 2) : C_BAR_ON));
        if ((!FR->rc)) {
            snprintf(l, sizeof l, L(" 合計 %s"), et);
            text_puts_clip((BOX_X + 1u), (BOX_Y + 4u), l, (BOX_W - 2u), C_BOX);
            text_puts_clip((BOX_X + 1u), (BOX_Y + 5u), L(" 何かキーを押すと閉じます"), (BOX_W - 2u), C_BOX);
        } else if (FR->canceled) {
            snprintf(l, sizeof l,
                     L(" 中止しました（%s。半端なファイルは消しました）"), et);
            text_puts_clip((BOX_X + 1u), (BOX_Y + 4u), l, (BOX_W - 2u), C_BOX);
            text_puts_clip((BOX_X + 1u), (BOX_Y + 8u), L(" 何かキーを押すと閉じます"), (BOX_W - 2u), C_BOX);
        } else {
            snprintf(l, sizeof l, L(" 書き出せませんでした（%s）。理由:"), et);
            text_puts_clip((BOX_X + 1u), (BOX_Y + 4u), l, (BOX_W - 2u), C_WARN);
            const char *why = music_render_error();
            if ((why && why[0]))
                put_wrapped((BOX_X + 2u), (BOX_Y + 5u), (BOX_W - 4u), 3u, why,
                            C_BOX);
            else
                text_puts_clip((BOX_X + 1u), (BOX_Y + 5u),
                               L(" （理由は分かりません）"), (BOX_W - 2u), C_BOX);
            text_puts_clip((BOX_X + 1u), (BOX_Y + 8u), L(" 何かキーを押すと閉じます"), (BOX_W - 2u), C_BOX);
        }
    } else {
        snprintf(l, sizeof l, L(" %u%%   経過 %s%s"), fill, et,
                 (FR->canceled ? L("（止めています）") : ""));
        text_puts_clip((BOX_X + 1u), (BOX_Y + 4u), l, (BOX_W - 2u), C_BOX);
        text_puts_clip((BOX_X + 1u), (BOX_Y + 5u),
                       L(" ESC: 止める（半端なファイルは消します）"), (BOX_W - 2u),
                       C_BOX);
    }
    filer_frame(BOX_X, BOX_Y, BOX_W, BOX_H);
}

bool frender_key(int key) {
    if ((!FR))
        return false;
    if ((!FR->done)) {
        if ((key == 0x1B)) {
            FR->canceled = true;
            music_render_cancel();
        }
        return true;
    }
    (void)key;
    free_job();
    closed_once = true;
    return true;
}

bool frender_closed(void) {
    const bool r = closed_once;
    closed_once = false;
    return r;
}
