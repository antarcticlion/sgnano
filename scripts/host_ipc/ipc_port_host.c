// src/ipc/ipc.c のホストの下回り（2026-12-12）。pthread で。
// scripts/host_ipc/main.c（ipc の試し）と scripts/host_mruby（Ruby の Machine::SharedMemory など）が使う。
#include "ipc/ipc.h"
#include "ipc/ipc_port.h"
#include "sgx_api.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>

// ---- 下回り ----
static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
long n_data, n_sync; // 取っているものの数（返し忘れの確かめ。main.c が見る）
void ipc_port_lock(void) {
    pthread_mutex_lock(&lk);
}
void ipc_port_unlock(void) {
    pthread_mutex_unlock(&lk);
}
void *ipc_port_table_alloc(uint32_t n) {
    return calloc(1, n);
}
void *ipc_port_sync_alloc(uint32_t n) {
    __atomic_add_fetch(&n_sync, 1, __ATOMIC_SEQ_CST);
    return calloc(1, n);
}
void ipc_port_sync_free(void *p) {
    __atomic_sub_fetch(&n_sync, 1, __ATOMIC_SEQ_CST);
    ipc_psem_t *s = p;
    pthread_mutex_destroy(&s[0].m);
    pthread_cond_destroy(&s[0].c);
    free(p);
}
void *ipc_port_data_alloc(uint32_t n) {
    __atomic_add_fetch(&n_data, 1, __ATOMIC_SEQ_CST);
    return malloc(n);
}
void ipc_port_data_free(void *p) {
    __atomic_sub_fetch(&n_data, 1, __ATOMIC_SEQ_CST);
    free(p);
}
void ipc_port_sem_init(ipc_psem_t *s, uint32_t count, uint32_t max) {
    pthread_mutex_init(&s->m, NULL);
    pthread_cond_init(&s->c, NULL);
    s->count = count;
    s->max = max;
}
int ipc_port_sem_take(ipc_psem_t *s, uint32_t us) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += (long)(us % 1000000u) * 1000L;
    ts.tv_sec += us / 1000000u + ts.tv_nsec / 1000000000L;
    ts.tv_nsec %= 1000000000L;
    pthread_mutex_lock(&s->m);
    while (!s->count) {
        if (!us || pthread_cond_timedwait(&s->c, &s->m, &ts) == ETIMEDOUT) {
            if (s->count)
                break;
            pthread_mutex_unlock(&s->m);
            return -SGX_ETIMEDOUT;
        }
    }
    s->count--;
    pthread_mutex_unlock(&s->m);
    return 0;
}
bool ipc_port_sem_give(ipc_psem_t *s) {
    pthread_mutex_lock(&s->m);
    bool ok = s->count < s->max;
    if (ok) {
        s->count++;
        pthread_cond_signal(&s->c);
    }
    pthread_mutex_unlock(&s->m);
    return ok;
}
uint32_t ipc_port_sem_count(const ipc_psem_t *s) {
    return s->count;
}
static __thread int self_tag;
void *ipc_port_self(void) {
    return &self_tag;
}
bool ipc_port_task_ok(void) {
    return true;
}

