// SGX の協調の試し（2026-10-24、docs/sgx_abi.md）: タスク 2 つがミューテックスで数を足す・待ち行列で受け渡す・
// 自分を子のプログラムとして spawn して、子が share に置いた値と終わりの値を親が受け取る
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;
static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}

static sgx_mutex_t *mu;
static volatile int counter;
static sgx_queue_t *q;
static void adder(void *arg) {
    for (int i = 0; (i < 1000); (i++)) {
        sgx->mutex_lock(mu, SGX_WAIT_FOREVER);
        const int v = counter;
        if (((i & 63) == 0))
            sgx->yield(); // 持ったまま譲っても、ほかのタスクは待つ
        counter = ((v + 1));
        sgx->mutex_unlock(mu);
    }
    const int done = (*(const int *)arg); // 番号（sgx_main の id1・id2）
    sgx->queue_send(q, (&done), SGX_WAIT_FOREVER);
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    char b[160];
    if (((argc > 1) &&
         (!strcmp(argv[1],
                  "child")))) { // 子: 自分の番号を share に置いて 7 で終わる
        static int mine;
        mine = ((1000 + api->program_id()));
        api->share_set("child", (&mine));
        snprintf(b, sizeof b, "  child: program %d, argv[2] = %s\n",
                 api->program_id(), ((argc > 2) ? argv[2] : "-"));
        say(b);
        api->sleep_us(200000);
        return 7;
    }
    say("multi: tasks, mutex, queue, spawn, share\n");
    mu = api->mutex_new();
    q = api->queue_new(sizeof(int), 4);
    static int id1 = 1, id2 = 2; // タスクに渡す番号（数を番地にしない）
    sgx_task_t *t1 = api->task_create(adder, (&id1), 4096, 0, false, "add1");
    sgx_task_t *t2 = api->task_create(adder, (&id2), 4096, 1, false, "add2");
    int got[2] = {0, 0};
    for (int i = 0; (i < 2); (i++))
        api->queue_recv(q, (&got[i]), SGX_WAIT_FOREVER);
    api->task_join(t1, SGX_WAIT_FOREVER);
    api->task_join(t2, SGX_WAIT_FOREVER);
    snprintf(
        b, sizeof b,
        "  tasks: counter = %d (want 2000), finished %d and %d, alive %d %d\n",
        counter, got[0], got[1], api->task_alive(t1), api->task_alive(t2));
    say(b);
    const char *av[2] = {"child", "hello"};
    const int id = api->spawn(api->program_path(), 2, av);
    snprintf(b, sizeof b, "  spawn: program %d\n", id);
    say(b);
    int code = -1;
    const int w = (((id >= 0) ? api->program_wait(id, 5000000u, (&code)) : -1));
    const int *shared = api->share_get("child");
    snprintf(b, sizeof b,
             "  child ended: wait %d, code %d (want 7), share %d (want %d)\n",
             w, code, (shared ? (*shared) : -1), (1000 + id));
    say(b);
    const bool ok = (((((counter == 2000) && (code == 7)) && shared) &&
                      ((*shared) == (1000 + id))));
    say((ok ? "multi: all ok -- press a key\n" : "multi: NG -- press a key\n"));
    api->key(true);
    return ((ok ? 0 : 1));
}
