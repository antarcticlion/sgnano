// ps.sgx（2026-11-02）: M33BEATOS のタスクの一覧。S:/sbin/ps から PATH で呼ぶ。
// 名前・状態・優先度・スタック・走った時間・切り替えの回数を出す。* はいま走っているタスク。
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define MAX_TASKS 64

static void out(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}

static char state_letter(uint8_t s) {
    switch (s) {
    case SGX_TASK_READY:
        return 'R';
    case SGX_TASK_BLOCKED:
        return 'B';
    case SGX_TASK_SLEEP:
        return 'S';
    case SGX_TASK_DEAD:
        return 'D';
    default:
        return '?';
    }
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    sgx_task_info_t t[MAX_TASKS];
    const unsigned total = api->task_info(t, MAX_TASKS);
    const unsigned n = (((total < MAX_TASKS) ? total : MAX_TASKS));
    char b[192];

    out("TASKS\n");
    out("   c  state   prio    stack(B)    free(B)   run(ms)  switches  name\n");
    for (unsigned i = 0; (i < n); (i++)) {
        const sgx_task_info_t *x = (&t[i]);
        snprintf(b, sizeof b,
                 "%c C%u %c %-7s %2lu/%-2lu %10lu %10lu %9lu %9lu  %s%s\n",
                 (x->current ? '*' : ' '), (unsigned)x->core,
                 state_letter(x->state),
                 ((x->state == SGX_TASK_READY)
                      ? "ready"
                      : ((x->state == SGX_TASK_BLOCKED)
                             ? "blocked"
                             : ((x->state == SGX_TASK_SLEEP)
                                    ? "sleep"
                                    : ((x->state == SGX_TASK_DEAD) ? "dead"
                                                                   : "?")))),
                 (unsigned long)x->prio, (unsigned long)x->base_prio,
                 (unsigned long)x->stack_size, (unsigned long)x->stack_unused,
                 (unsigned long)(x->run_us / 1000u), (unsigned long)x->switches,
                 x->name, (x->suspended ? " (suspended)" : ""));
        out(b);
    }
    snprintf(b, sizeof b, "%lu task%s\n", (unsigned long)total,
             ((total == 1) ? "" : "s"));
    out(b);
    if ((api->run_context && (api->run_context() == SGX_RUN_FILER))) {
        out("\n-- press any key to return --");
        (void)api->key(true);
    }
    return 0;
}
