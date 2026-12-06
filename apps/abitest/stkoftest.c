// スタックがあふれたときの試し（2026-11-07）: そのプログラムだけが終わり（番号 139）、本体は止まらない。
//   stkoftest.sgx main  : 入口のタスクで深く呼ぶ
//   stkoftest.sgx task  : 作ったタスク（スタック 8KB）で深く呼ぶ。入口のタスクは待つ
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>
extern const sgx_api_t *sgx;
static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
    sgx->log(s, (unsigned)strlen(s));
}
static volatile unsigned depth;
__attribute__((noinline)) static unsigned deep(unsigned n) {
    volatile char pad[256];
    pad[0] = (char)n;
    depth = n;
    return ((n ? (deep((n + 1u)) + (unsigned)pad[0])
               : 0u)); // 終わらない（あふれるまで）
}
static void worker(void *a) {
    (void)a;
    say("STKOFTEST worker: going deep\n");
    (void)deep(1);
}
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    const char *m = (((argc > 1) ? argv[1] : "main"));
    char b[80];
    snprintf(b, sizeof b, "STKOFTEST %s: start\n", m);
    say(b);
    if ((!strcmp(m, "task"))) {
        const sgx_task_t *t =
            sgx->task_create(worker, NULL, 8192, 0, false, "deep");
        if ((!t)) {
            say("STKOFTEST could not create the task\n");
            return 2;
        }
        for (int i = 0; (i < 100); (i++))
            sgx->sleep_us(100000);
        say("STKOFTEST main: still here after 10 s (NG: the program should have ended)\n");
        return 1;
    }
    (void)deep(1);
    say("STKOFTEST main: returned (NG)\n");
    return 1;
}
