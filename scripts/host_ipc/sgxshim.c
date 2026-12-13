// SGX のプログラム（apps/abitest/ipcabuse.c など）を、ファームの ipc.c
// の上でホストで走らせる台（2026-12-12）。
// sgx_api_t の ipc_* を src/sgx/sgx.c と同じ形で ipc.c へつなぎ、term_write
// は標準出力、ms は時計。
// 持ち主は 1 つのプログラム。終わったら ipc_close_owner で片づけ、
// 名前が残らないことを見る。
#include "ipc/ipc.h"
#include "sgx_api.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int sgx_main(const sgx_api_t *api, int argc, char **argv);

static char own;
static void w_term_write(const char *s, unsigned n) {
    fwrite(s, 1, n, stdout);
}
static uint32_t w_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, (&t));
    return (uint32_t)((t.tv_sec * 1000) + (t.tv_nsec / 1000000));
}
static uint64_t w_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, (&t));
    return (((uint64_t)t.tv_sec * 1000000u) + ((uint64_t)t.tv_nsec / 1000u));
}
static void w_sleep_us(uint32_t us) {
    usleep(us);
}
// タスク（2026-12-13、ipcabuse invert）: pthread で。優先度はホストでは
// 効かない（ここでは「止まらずに終わる」ことだけを見る）
typedef struct {
    pthread_t th;
    void (*fn)(void *);
    void *arg;
} shim_task_t;
static void *task_tramp(void *p) {
    shim_task_t *s = p;
    s->fn(s->arg);
    return NULL;
}
static sgx_task_t *w_task_create(void (*fn)(void *), void *arg, uint32_t st,
                                 unsigned prio, bool sram, const char *name) {
    (void)st;
    (void)prio;
    (void)sram;
    (void)name;
    shim_task_t *s = calloc(1, sizeof *s);
    s->fn = fn;
    s->arg = arg;
    if (pthread_create(&s->th, NULL, task_tramp, s)) {
        free(s);
        return NULL;
    }
    return (sgx_task_t *)(void *)s;
}
static int w_task_join(sgx_task_t *t, uint32_t timeout_us) {
    (void)timeout_us;
    shim_task_t *s = (shim_task_t *)(void *)t;
    if (!s)
        return -1;
    pthread_join(s->th, NULL);
    free(s);
    return 0;
}
static int w_shm_open(const char *n, uint32_t f, uint32_t s) {
    return ipc_shm_open((&own), n, f, s);
}
static int w_mq_open(const char *n, uint32_t f, uint32_t m, uint32_t s) {
    return ipc_mq_open((&own), n, f, m, s);
}
static int w_mq_send(int h, const void *m, uint32_t l, unsigned p, uint32_t t) {
    return ipc_mq_send(h, m, l, p, t, NULL);
}
static int w_mq_receive(int h, void *b, uint32_t s, unsigned *p, uint32_t t) {
    return ipc_mq_receive(h, b, s, p, t, NULL);
}
static int w_mq_getattr(int h, sgx_mq_attr_t *a) {
    return ipc_mq_getattr(h, (ipc_mq_attr_t *)(void *)a);
}
static int w_sem_open(const char *n, uint32_t f, uint32_t v) {
    return ipc_sem_open((&own), n, f, v);
}
static int w_sem_wait(int h, uint32_t t) {
    return ipc_sem_wait(h, t, NULL);
}
static int w_mutex_open(const char *n, uint32_t f) {
    return ipc_mutex_open((&own), n, f);
}
static int w_mutex_lock(int h, uint32_t t) {
    return ipc_mutex_lock(h, t, NULL);
}
static int w_list(sgx_ipc_info_t *o, unsigned m) {
    return ipc_list((ipc_info_t *)(void *)o, m);
}

int main(int argc, char **argv) {
    static sgx_api_t api;
    api.term_write = w_term_write;
    api.ms = w_ms;
    api.us = w_us;
    api.sleep_us = w_sleep_us;
    api.task_create = w_task_create;
    api.task_join = w_task_join;
    api.ipc_shm_open = w_shm_open;
    api.ipc_shm_addr = ipc_shm_addr;
    api.ipc_mq_open = w_mq_open;
    api.ipc_mq_send = w_mq_send;
    api.ipc_mq_receive = w_mq_receive;
    api.ipc_mq_getattr = w_mq_getattr;
    api.ipc_sem_open = w_sem_open;
    api.ipc_sem_wait = w_sem_wait;
    api.ipc_sem_post = ipc_sem_post;
    api.ipc_sem_getvalue = ipc_sem_getvalue;
    api.ipc_mutex_open = w_mutex_open;
    api.ipc_mutex_lock = w_mutex_lock;
    api.ipc_mutex_unlock = ipc_mutex_unlock;
    api.ipc_close = ipc_close;
    api.ipc_unlink = ipc_unlink;
    api.ipc_list = w_list;
    const int rc = sgx_main((&api), argc, argv);
    ipc_close_owner((&own));
    sgx_ipc_info_t l[40];
    const int n = ipc_list(NULL, 0);
    (void)l;
    printf("SHIM names left %d\n", n);
    return (((rc || n) ? 1 : 0));
}
