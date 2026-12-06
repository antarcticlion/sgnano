// UART の遠隔コマンドの受け口（input/sgremote.h）。
// uartcon.c が組み立てた 1 行を取り出し、sgremote_work() に渡す。実行はアプリ時間。
// rbfs を使う重いコマンド（LIST/STAT/DEL/REN/MKDIR）は、実行の間だけ FB を隠す
// （フラッシュのコードがアプリ時間の外で走るため）。実行本体は filer/sgremote_work.c。
#include "input/sgremote.h"
#include "input/uartraw.h"
#include "input/uartcon.h"
#include "video/vga.h"

#include <stdbool.h>
#include <stdint.h>
#include "pico/stdlib.h"

#define CMD_MAX 320u

static char cmd[CMD_MAX];
static bool cmd_overflow, cmd_heavy, fb_hidden;
volatile bool sgremote_want;
static volatile bool busy, done, ready;
static uint32_t ping_guard_ms;

bool sgremote_key_blocked(void) {
    return (
        (ping_guard_ms && ((uint32_t)(to_ms_since_boot(get_absolute_time()) -
                                      ping_guard_ms) < 1500u)));
}

static const char *skip_ws(const char *p) {
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    return p;
}

static bool starts_cmd(const char *p, const char *name) {
    p = skip_ws(p);
    while ((*name)) {
        char a = (*(p++));
        if (((a >= 'a') && (a <= 'z')))
            a = (char)(a - 32);
        if ((a != (*(name++))))
            return false;
    }
    return (((((*p) == 0) || ((*p) == ' ')) || ((*p) == '\t')));
}

// 【2026-10-23】行の組み立ては UART のタスク（uartcon.c）に移した。ここは組み上がった行を 1 つ取るだけ。
// true = 遠隔コマンドを扱っている（そのあいだ main.c はキーを読まない。キーは別の環に貯まっているので落ちない）
bool sgremote_poll(void) {
    if (uartraw_on)
        return false;
    if (((sgremote_want || busy) || done))
        return true;
    if ((!uartcon_take_line(cmd, sizeof cmd, (&cmd_overflow))))
        return false;
    if (cmd_overflow) {
        cmd[0] = 0;
        cmd_heavy = false;
        sgremote_want = true;
        ready = true;
        return true;
    }
    if (starts_cmd(cmd, "PING"))
        ping_guard_ms = to_ms_since_boot(get_absolute_time());
    // 下回り（rbfs）を走らせるものは FB を隠す（USB の処理のフラッシュのコードがアプリ時間の外で走るため）
    cmd_heavy = (((((starts_cmd(cmd, "LIST") || starts_cmd(cmd, "STAT")) ||
                    starts_cmd(cmd, "DEL")) ||
                   starts_cmd(cmd, "REN")) ||
                  starts_cmd(cmd, "MKDIR")));
    sgremote_want = true;
    ready = (!cmd_heavy);
    return true;
}

bool sgremote_begin_work(const char **out, bool *overflow) {
    if ((((((!sgremote_want) || (!ready)) || busy) || done) || uartraw_on))
        return false;
    sgremote_want = false;
    busy = true;
    *out = cmd;
    *overflow = cmd_overflow;
    return true;
}

void sgremote_end_work(void) {
    busy = false;
    ready = false;
    done = true;
}

// ZMODEM の終わりに呼ぶ。遠隔コマンドの「処理中・終わった」の印を戻す。
// これをしないと PING などが done のまま捨てられることがある（2026-10-29）
void sgremote_reset(void) {
    sgremote_want = false;
    busy = false;
    ready = false;
    done = false;
    cmd_overflow = false;
    cmd_heavy = false;
    ping_guard_ms = 0;
    if (fb_hidden) {
        vga_set_fb_visible(true);
        fb_hidden = false;
    }
}

void sgremote_app_time(void) {
    if (((sgremote_want && (!busy)) && (!ready))) {
        fb_hidden = ((cmd_heavy && vga_fb_visible()));
        if (fb_hidden)
            vga_set_fb_visible(false);
        ready = true;
    }
    if (done) {
        if (fb_hidden) {
            vga_set_fb_visible(true);
            fb_hidden = false;
        }
        done = false;
        ready = false;
    }
}
