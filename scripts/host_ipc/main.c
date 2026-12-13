// src/ipc/ipc.c をホストで確かめる（2026-12-12）。下回りは pthread。
// タスクは pthread のスレッド、持ち主（プログラム）は好きなポインタ。
#include "ipc/ipc.h"
#include "ipc/ipc_port.h"
#include "sgx_api.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// 下回りは ipc_port_host.c
extern long n_data, n_sync;

// ---- 試し ----
static int fails;
#define CHECK(c)                                                               \
    do {                                                                       \
        if (!(c)) {                                                            \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                 \
            fails++;                                                           \
        }                                                                      \
    } while (0)
static void ok(const char *s) {
    printf("ok   %s\n", s);
}
static int A, B, C; // 持ち主（プログラム）

static void t_shm(void) {
    int h1 = ipc_shm_open(&A, "/buf", IPC_CREAT, 1000);
    CHECK(h1 > 0);
    int h2 = ipc_shm_open(&B, "buf", 0, 0);
    CHECK(h2 > 0);
    uint32_t s1, s2;
    char *p1 = ipc_shm_addr(h1, &s1), *p2 = ipc_shm_addr(h2, &s2);
    CHECK(p1 && p1 == p2 && s1 == 1000 && s2 == 1000);
    CHECK(p1[0] == 0 && p1[999] == 0);
    strcpy(p1, "hello");
    CHECK(!strcmp(p2, "hello"));
    CHECK(ipc_shm_open(&C, "buf", IPC_CREAT | IPC_EXCL, 10) == -SGX_EEXIST);
    CHECK(ipc_shm_open(&C, "nothing", 0, 0) == -SGX_ENOENT);
    CHECK(ipc_shm_open(&C, "a/b", IPC_CREAT, 10) == -SGX_EINVAL);
    CHECK(ipc_shm_open(&C, "", IPC_CREAT, 10) == -SGX_EINVAL);
    CHECK(ipc_shm_open(&C, "x", IPC_CREAT, 0) == -SGX_EINVAL);
    CHECK(ipc_shm_open(&C, "x", IPC_CREAT, IPC_SHM_MAX + 1) == -SGX_EINVAL);
    CHECK(ipc_shm_open(&C, "0123456789012345678901234567890123", IPC_CREAT,
                       4) == -SGX_EINVAL);
    // 種類ごとの名前: 同じ名前のキューは別もの
    int q = ipc_mq_open(&C, "buf", IPC_CREAT | IPC_EXCL, 2, 8);
    CHECK(q > 0);
    CHECK(ipc_unlink(IPC_MQ, "buf") == 0);
    CHECK(ipc_close(q) == 0);
    // unlink のあとも開いている口は使え、閉じたら消える
    CHECK(ipc_unlink(IPC_SHM, "/buf") == 0);
    CHECK(ipc_shm_open(&C, "buf", 0, 0) == -SGX_ENOENT);
    CHECK(!strcmp(p2, "hello"));
    CHECK(ipc_close(h1) == 0);
    CHECK(n_data == 1);
    CHECK(ipc_close(h2) == 0);
    CHECK(n_data == 0 && n_sync == 0);
    CHECK(ipc_close(h2) == -SGX_EBADF);
    CHECK(ipc_shm_addr(h2, NULL) == NULL);
    // 名前の付いたものは誰も開いていなくても残る
    int h = ipc_shm_open(&A, "keep", IPC_CREAT, 16);
    strcpy(ipc_shm_addr(h, NULL), "kept");
    ipc_close(h);
    h = ipc_shm_open(&B, "keep", 0, 0);
    CHECK(h > 0 && !strcmp(ipc_shm_addr(h, NULL), "kept"));
    ipc_close(h);
    CHECK(ipc_unlink(0, "keep") == 0);
    CHECK(ipc_unlink(0, "keep") == -SGX_ENOENT);
    CHECK(n_data == 0);
    ok("shared memory");
}

static void t_mq_order(void) {
    int q = ipc_mq_open(&A, "q", IPC_CREAT, 8, 16);
    CHECK(q > 0);
    ipc_mq_attr_t at;
    CHECK(ipc_mq_getattr(q, &at) == 0 && at.maxmsg == 8 && at.msgsize == 16 &&
          at.curmsgs == 0);
    const char *m[] = {"a1", "b5", "c1", "d9", "e5", "f0"};
    const unsigned pr[] = {1, 5, 1, 9, 5, 0};
    for (int i = 0; i < 6; i++)
        CHECK(ipc_mq_send(q, m[i], 3, pr[i], 0, NULL) == 0);
    CHECK(ipc_mq_getattr(q, &at) == 0 && at.curmsgs == 6);
    const char *want = "d9b5e5a1c1f0";
    char got[64] = "", b[16];
    unsigned p;
    for (int i = 0; i < 6; i++) {
        int n = ipc_mq_receive(q, b, sizeof b, &p, 0, NULL);
        CHECK(n == 3);
        strcat(got, b);
    }
    CHECK(!strcmp(got, want));
    CHECK(ipc_mq_receive(q, b, sizeof b, &p, 0, NULL) == -SGX_ETIMEDOUT);
    CHECK(ipc_mq_receive(q, b, 15, &p, 0, NULL) == -SGX_EMSGSIZE);
    CHECK(ipc_mq_send(q, b, 17, 0, 0, NULL) == -SGX_EMSGSIZE);
    CHECK(ipc_mq_send(q, b, 1, 32, 0, NULL) == -SGX_EINVAL);
    for (int i = 0; i < 8; i++)
        CHECK(ipc_mq_send(q, "x", 1, 0, 0, NULL) == 0);
    CHECK(ipc_mq_send(q, "x", 1, 0, 0, NULL) == -SGX_ETIMEDOUT);
    CHECK(ipc_mq_send(q, "x", 1, 0, 30000, NULL) == -SGX_ETIMEDOUT);
    CHECK(ipc_mq_send(q, "", 0, 0, 0, NULL) == -SGX_ETIMEDOUT);
    for (int i = 0; i < 8; i++)
        CHECK(ipc_mq_receive(q, b, sizeof b, NULL, 0, NULL) == 1);
    CHECK(ipc_mq_send(q, "", 0, 0, 0, NULL) == 0);
    CHECK(ipc_mq_receive(q, b, sizeof b, NULL, 0, NULL) == 0);
    CHECK(ipc_mq_open(&A, "big", IPC_CREAT, 257, 4) == -SGX_EINVAL);
    CHECK(ipc_mq_open(&A, "big", IPC_CREAT, 64, 8192) == -SGX_EINVAL);
    CHECK(ipc_sem_post(q) == -SGX_EBADF);
    ipc_close(q);
    ipc_unlink(IPC_MQ, "q");
    CHECK(n_data == 0 && n_sync == 0);
    ok("message queue: priority order, full, sizes");
}

#define NMSG 20000
#define NPROD 3
static void *producer(void *arg) {
    int id = (int)(long)arg;
    int q = ipc_mq_open(&B, "pc", 0, 0, 0);
    for (int i = 0; i < NMSG; i++) {
        uint32_t v[2] = {(uint32_t)id, (uint32_t)i};
        if (ipc_mq_send(q, v, sizeof v, (unsigned)(i % 3), IPC_WAIT_FOREVER,
                        NULL))
            fails++;
    }
    ipc_close(q);
    return NULL;
}
static void t_mq_threads(void) {
    int q = ipc_mq_open(&A, "pc", IPC_CREAT, 4, 8);
    pthread_t t[NPROD];
    for (long i = 0; i < NPROD; i++)
        pthread_create(&t[i], NULL, producer, (void *)i);
    // 同じ送り手・同じ優先度の中では順が保たれる。数は全部届く
    long last[NPROD][3], cnt[NPROD] = {0};
    for (int i = 0; i < NPROD; i++)
        for (int j = 0; j < 3; j++)
            last[i][j] = -1;
    int bad = 0;
    for (int k = 0; k < NMSG * NPROD; k++) {
        uint32_t v[2];
        unsigned pr = 0;
        if (ipc_mq_receive(q, v, sizeof v, &pr, IPC_WAIT_FOREVER, NULL) != 8) {
            bad++;
            continue;
        }
        if (v[0] >= NPROD || pr != v[1] % 3 || (long)v[1] <= last[v[0]][pr])
            bad++;
        else {
            last[v[0]][pr] = v[1];
            cnt[v[0]]++;
        }
    }
    for (int i = 0; i < NPROD; i++)
        pthread_join(t[i], NULL);
    CHECK(!bad);
    for (int i = 0; i < NPROD; i++)
        CHECK(cnt[i] == NMSG);
    ipc_close(q);
    ipc_unlink(IPC_MQ, "pc");
    CHECK(n_data == 0 && n_sync == 0);
    ok("message queue: 3 senders x 20000 through 4 slots");
}

static void t_sem(void) {
    int s = ipc_sem_open(&A, "/s", IPC_CREAT, 2);
    CHECK(s > 0 && ipc_sem_getvalue(s) == 2);
    CHECK(ipc_sem_wait(s, 0, NULL) == 0);
    CHECK(ipc_sem_wait(s, 0, NULL) == 0);
    CHECK(ipc_sem_wait(s, 0, NULL) == -SGX_ETIMEDOUT);
    CHECK(ipc_sem_wait(s, 25000, NULL) == -SGX_ETIMEDOUT);
    CHECK(ipc_sem_post(s) == 0 && ipc_sem_getvalue(s) == 1);
    int s2 = ipc_sem_open(&B, "s", 0, 99); // 開くときの値は使わない
    CHECK(ipc_sem_getvalue(s2) == 1);
    CHECK(ipc_sem_open(&A, "v", IPC_CREAT, IPC_SEM_VALUE_MAX + 1) ==
          -SGX_EINVAL);
    int m = ipc_sem_open(&A, "max", IPC_CREAT, IPC_SEM_VALUE_MAX);
    CHECK(ipc_sem_post(m) == -SGX_EINVAL);
    ipc_close(m);
    ipc_unlink(0, "max");
    // 名前の無いもの: 閉じると消える
    int a = ipc_sem_open(&A, NULL, 0, 0);
    CHECK(a > 0 && n_sync == 2);
    ipc_close(a);
    CHECK(n_sync == 1);
    ipc_close(s);
    ipc_close(s2);
    ipc_unlink(IPC_SEM, "s");
    CHECK(n_sync == 0);
    ok("semaphore");
}

static int stop_now;
static bool stop_fn(void) {
    return __atomic_load_n(&stop_now, __ATOMIC_SEQ_CST);
}
static int counter;
static int mtx_h;
static void *locker(void *arg) {
    (void)arg;
    for (int i = 0; i < 20000; i++) {
        if (ipc_mutex_lock(mtx_h, IPC_WAIT_FOREVER, NULL))
            fails++;
        int c = counter;
        counter = c + 1;
        if (ipc_mutex_unlock(mtx_h))
            fails++;
    }
    return NULL;
}
static void *other_unlock(void *arg) {
    *(int *)arg = ipc_mutex_unlock(mtx_h);
    int r = ipc_mutex_lock(mtx_h, 0, NULL);
    ((int *)arg)[1] = r;
    return NULL;
}
static void *lock_and_leave(void *arg) {
    (void)arg;
    int h = ipc_mutex_open(&C, "m", 0);
    if (ipc_mutex_lock(h, IPC_WAIT_FOREVER, NULL))
        fails++;
    return NULL; // 返さずに終わる（プログラムの終わりで ipc_close_owner）
}
static void t_mutex(void) {
    mtx_h = ipc_mutex_open(&A, "m", IPC_CREAT);
    CHECK(mtx_h > 0);
    pthread_t t[4];
    for (int i = 0; i < 4; i++)
        pthread_create(&t[i], NULL, locker, NULL);
    for (int i = 0; i < 4; i++)
        pthread_join(t[i], NULL);
    CHECK(counter == 80000);
    // 入れ子と、持ち主でないタスクの unlock
    CHECK(ipc_mutex_lock(mtx_h, 0, NULL) == 0);
    CHECK(ipc_mutex_lock(mtx_h, 0, NULL) == 0);
    int r[2] = {0, 0};
    pthread_t o;
    pthread_create(&o, NULL, other_unlock, r);
    pthread_join(o, NULL);
    CHECK(r[0] == -SGX_EPERM && r[1] == -SGX_ETIMEDOUT);
    CHECK(ipc_mutex_unlock(mtx_h) == 0);
    CHECK(ipc_mutex_unlock(mtx_h) == 0);
    CHECK(ipc_mutex_unlock(mtx_h) == -SGX_EPERM);
    // 持ったまま終わったプログラムの分は、持ち主の片づけで返す
    pthread_create(&o, NULL, lock_and_leave, NULL);
    pthread_join(o, NULL);
    CHECK(ipc_mutex_lock(mtx_h, 0, NULL) == -SGX_ETIMEDOUT);
    ipc_info_t in[4];
    CHECK(ipc_list(in, 4) == 1 && in[0].value == 1 && in[0].refs == 2);
    ipc_close_owner(&C);
    CHECK(ipc_mutex_lock(mtx_h, 0, NULL) == 0);
    CHECK(ipc_list(in, 4) == 1 && in[0].refs == 1);
    // 持ったまま口を閉じても返る
    CHECK(ipc_close(mtx_h) == 0);
    int h2 = ipc_mutex_open(&B, "m", 0);
    CHECK(ipc_mutex_lock(h2, 0, NULL) == 0);
    CHECK(ipc_mutex_unlock(h2) == 0);
    // 持ったまま閉じても返る（もう 1 度開いて取れる）
    CHECK(ipc_mutex_lock(h2, 0, NULL) == 0);
    CHECK(ipc_close(h2) == 0);
    h2 = ipc_mutex_open(&B, "m", 0);
    CHECK(ipc_mutex_lock(h2, 0, NULL) == 0);
    CHECK(ipc_close(h2) == 0);
    CHECK(ipc_unlink(IPC_MUTEX, "m") == 0);
    CHECK(n_sync == 0);
    ok("mutex: 4 x 20000, nesting, owner only, cleanup at program end");
}

static int wait_h, wait_rc;
static void *waiter(void *arg) {
    (void)arg;
    char b[8];
    wait_rc = ipc_mq_receive(wait_h, b, sizeof b, NULL, IPC_WAIT_FOREVER,
                             stop_fn);
    return NULL;
}
static void t_close_while_waiting(void) {
    stop_now = 0;
    wait_h = ipc_mq_open(&A, "w", IPC_CREAT, 2, 8);
    ipc_unlink(IPC_MQ, "w");
    pthread_t t;
    pthread_create(&t, NULL, waiter, NULL);
    struct timespec d = {0, 50 * 1000000L};
    nanosleep(&d, NULL);
    ipc_close_owner(&A); // 待っている間に口が閉じる
    CHECK(__atomic_load_n(&n_data, __ATOMIC_SEQ_CST) == 1); // 待っている間は消えない
    __atomic_store_n(&stop_now, 1, __ATOMIC_SEQ_CST);
    pthread_join(t, NULL);
    CHECK(wait_rc == -SGX_ECANCELED);
    CHECK(n_data == 0 && n_sync == 0);
    stop_now = 0;
    ok("close while another task waits; stop request");
}

static void t_limits(void) {
    int h[IPC_NAMES + 1];
    char nm[16];
    int n = 0;
    for (int i = 0; i < IPC_NAMES + 1; i++) {
        snprintf(nm, sizeof nm, "s%d", i);
        h[i] = ipc_sem_open(&A, nm, IPC_CREAT, 0);
        if (h[i] > 0)
            n++;
    }
    CHECK(n == IPC_NAMES && h[IPC_NAMES] == -SGX_ENOMEM);
    CHECK(ipc_list(NULL, 0) == IPC_NAMES);
    // 口の数の上限
    int extra[IPC_HANDLES];
    int m = 0;
    for (int i = 0; i < IPC_HANDLES; i++) {
        extra[i] = ipc_sem_open(&B, "s0", 0, 0);
        if (extra[i] > 0)
            m++;
    }
    CHECK(m == IPC_HANDLES - IPC_NAMES);
    ipc_close_owner(&B);
    ipc_close_owner(&A);
    for (int i = 0; i < IPC_NAMES; i++) {
        snprintf(nm, sizeof nm, "s%d", i);
        ipc_unlink(0, nm);
    }
    CHECK(ipc_list(NULL, 0) == 0 && n_sync == 0);
    // 古い口の番号は使えない
    int a = ipc_sem_open(&A, NULL, 0, 1);
    ipc_close(a);
    int b = ipc_sem_open(&A, NULL, 0, 1);
    CHECK(a != b && ipc_sem_getvalue(a) == -SGX_EBADF);
    CHECK(ipc_kind(b) == IPC_SEM && ipc_kind(0) == -SGX_EBADF &&
          ipc_kind(-5) == -SGX_EBADF);
    ipc_close(b);
    ok("limits: 32 names, 64 handles, stale handles");
}

int main(void) {
    t_shm();
    t_mq_order();
    t_mq_threads();
    t_sem();
    t_mutex();
    t_close_while_waiting();
    t_limits();
    if (fails) {
        printf("%d failures\n", fails);
        return 1;
    }
    return 0;
}
