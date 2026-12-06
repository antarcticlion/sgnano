// ペンタブレットの試しの C 版（外部実行ファイル、2026-10-25）。samples/ruby/tablet.rb をそのまま写した。
// ワコムの Graphire4 / Bamboo: ペンで描き、筆圧で太さが変わる。消しゴム（ペンの後ろ）で消す。板のボタン 1 で消去、ボタン 2 で色を替える、
// ホイールで大きさを替える。ペンのボタンでも色を選ぶ（1 = 赤、2 = 青）。q で終わる（ESC でも止まる）
#include "sgx_api.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx; // sgx_crt0.c

enum {
    TOOL_PEN = 1,
    TOOL_ERASER = 2,
    TOOL_MOUSE = 3
}; // sgx_tablet_t の tool（Ruby の :pen / :eraser / :mouse）

static void say(const char *fmt, ...) {
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    int n = sgx->vsnprintf(b, (sizeof b - 1u), fmt, ap);
    va_end(ap);
    if ((n < 0))
        return;
    if ((n > ((int)sizeof b - 2)))
        n = (((int)sizeof b - 2));
    b[(n++)] = '\n';
    sgx->term_write(b, (unsigned)n);
}
static void line0(const char *s,
                  unsigned fg) { // 0 行目に 79 桁まで（後ろは空白で埋める）
    char b[80];
    snprintf(b, sizeof b, "%-79.79s", s);
    sgx->text_puts(0, 0, b, SGX_T_FG(fg));
}
static int iabs(int v) {
    return (((v < 0) ? (-v) : v));
}
static int imax(int a, int b) {
    return (((a > b) ? a : b));
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    const char *e = api->set_mode(SGX_MODE_TEXT_FB);
    if (e) {
        say("tablet: %s", e);
        return 1;
    }
    api->fb_clear(0);
    const uint32_t colors[5] = {api->rgb(255, 255, 255), api->rgb(255, 80, 80),
                                api->rgb(80, 160, 255), api->rgb(120, 255, 120),
                                api->rgb(255, 220, 60)};
    unsigned ci = 0;
    int size = 6;
    bool have_last = false;
    int lx = 0, ly = 0;
    unsigned pad_was = 0;
    api->text_clear(SGX_T_BG_TRANS);
    for (;;) {
        const int k = api->key(false);
        if (((k >= 0) && ((k & 0xFFFF) == 'q')))
            break;
        api->wait_frames(1);
        sgx_tablet_t t;
        api->tablet((&t));
        if ((!t.connected)) {
            line0("no tablet -- plug a Wacom Graphire / Bamboo in", 14);
            continue;
        }
        const unsigned pad = t.pad;
        if (((pad & 1u) && (!(pad_was & 1u)))) {
            api->fb_clear(0);
            have_last = false;
        } // 板のボタン 1: 消す
        if (((pad & 2u) && (!(pad_was & 2u))))
            ci = (((ci + 1u) % 5u)); // 板のボタン 2: 色を替える
        pad_was = pad;
        size = ((6 + t.wheel));
        if ((size < 1))
            size = 1;
        if ((size > 30))
            size = 30;
        const int x = ((t.x_max ? (((int)t.x * 640) / (int)t.x_max) : 0));
        const int y = ((t.y_max ? (((int)t.y * 480) / (int)t.y_max) : 0));
        if ((t.proximity && t.tip)) {
            int r =
                ((1 + (t.pressure_max
                           ? ((size * (int)t.pressure) / (int)t.pressure_max)
                           : 0)));
            const uint32_t color =
                (((t.tool == TOOL_ERASER)
                      ? 0u
                      : (t.button1 ? colors[1]
                                   : (t.button2 ? colors[2] : colors[ci]))));
            if ((t.tool == TOOL_ERASER))
                r = ((size * 2));
            if (have_last) { // 前の点からいまの点まで、間を埋める
                int n = ((imax(imax(iabs((x - lx)), iabs((y - ly))), 1) /
                          imax((r / 2), 1)));
                if ((n < 1))
                    n = 1;
                for (int j = 0; (j < n); (j++)) {
                    const int px = ((lx + (((x - lx) * (j + 1)) / n))),
                              py = ((ly + (((y - ly) * (j + 1)) / n)));
                    api->fb_fill_rect((px - (r / 2)), (py - (r / 2)), r, r,
                                      color);
                }
            } else
                api->fb_fill_rect((x - (r / 2)), (y - (r / 2)), r, r, color);
            lx = x;
            ly = y;
            have_last = true;
        } else
            have_last = false;
        static const char *const tools[4] = {"-", "pen", "eraser", "mouse"};
        const char *tool =
            ((((t.proximity && (t.tool >= 1)) && (t.tool <= 3)) ? tools[t.tool]
                                                                : "-"));
        char l[160];
        snprintf(
            l, sizeof l,
            "%s %s  tool %-6s x %5u y %5u  pressure %3u  tip %d b1 %d b2 %d  pad %u  wheel %+ld  size %d",
            (t.name ? t.name : ""), (t.ready ? "ready" : "(switching)"), tool,
            t.x, t.y, t.pressure, (t.tip ? 1 : 0), (t.button1 ? 1 : 0),
            (t.button2 ? 1 : 0), pad, (long)t.wheel, size);
        line0(l, 15);
    }
    api->text_clear(SGX_T_BG_TRANS);
    say("TABLET done");
    return 0;
}
