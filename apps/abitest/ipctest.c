// POSIX IPC の試し（2026-12-12、SGX ABI 5.42）。samples/ipc の
// Ruby・Python・BASIC と組んで、
// 言語を混ぜた意地悪な場面を作る（scripts/ipc_device.md の手順）。
//   ipctest self                1
// つのプログラムの中で口を確かめる（上限・誤り・消して作り直す）
//   ipctest counter N           共有メモリ "cnt" の数を、ミューテックス
// "cntlock" で守って N 回足す。
//                               終わったらセマフォ "done" を上げる
//   ipctest send N              キュー "q" へ "sgx <i>" を優先度 i % 3 で N
// 個、最後に "sgx end"（優先度 0）
//   ipctest recv SENDERS        キュー "q"
// から受ける（ほかの受け手と同時でよい）。合計は共有メモリ
//                               "tot"（0: 受けた数、4: end の数）に "totlock"
// で守って足す
//   ipctest hold SEC            "cntlock" を取ったまま SEC 秒眠り、
// 外さずに終わる（終わりで返るか）
//   ipctest wait                キュー "q"
// で待ち続ける（止められても口が残らないか）
#include "sgx_api.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const sgx_api_t *A;
static int ng;

static void out(const char *s) {
    A->term_write(s, (unsigned)strlen(s));
}
static void outf(const char *fmt, int a, int b, int c) {
    char s[160];
    // 書式は呼び手ごとに 1〜3 個しか使わない（余る引数は無視される）
    // cppcheck-suppress wrongPrintfScanfArgNum
    snprintf(s, sizeof s, fmt, a, b, c);
    out(s);
}
static void ck(const char *name, int ok) {
    char s[96];
    snprintf(s, sizeof s, "%s %s\n", (ok ? "ok" : "NG"), name);
    out(s);
    if ((!ok))
        ng++;
}
static uint32_t get32(const uint8_t *p) {
    return ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) |
            (((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24))));
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

// docs/sgx_abi.md §5.54 の例を、書いてあるとおりに走らせて確かめる（R12、
// 2026-12-13。文書の例が古くなっていないこと）
static void t_doc(void) {
    int s = A->ipc_shm_open("/frame", SGX_IPC_CREAT, 4096);
    uint32_t n;
    const uint8_t *p = A->ipc_shm_addr(s, (&n)); // 誰が開いても同じ番地
    int q = A->ipc_mq_open("jobs", SGX_IPC_CREAT, 16, 64);
    A->ipc_mq_send(q, "hello", 5, 3, SGX_WAIT_FOREVER); // 優先度 3
    char b[64];
    unsigned pr;
    int len = A->ipc_mq_receive(q, b, sizeof b, (&pr), 100000); // 0.1 秒まで
    int m = A->ipc_mutex_open("lock", SGX_IPC_CREAT);
    A->ipc_mutex_lock(m, SGX_WAIT_FOREVER); /* ... */
    A->ipc_mutex_unlock(m);
    // 例のあとの確かめ: 頭の / は付けても同じ名前、ほかの口でも同じ番地
    uint32_t n2;
    const int s2 = A->ipc_shm_open("frame", 0, 0);
    ck("doc: shm", (((p != NULL) && (n == 4096u)) &&
                    (A->ipc_shm_addr(s2, (&n2)) == p)));
    ck("doc: mq", (((len == 5) && (pr == 3u)) && (!memcmp(b, "hello", 5))));
    ck("doc: mutex", (A->ipc_mutex_unlock(m) == -SGX_EPERM));
    A->ipc_unlink(SGX_IPC_SHM, "/frame");
    A->ipc_unlink(SGX_IPC_MQ, "jobs");
    A->ipc_unlink(SGX_IPC_MUTEX, "lock");
    A->ipc_close(s);
    A->ipc_close(s2);
    A->ipc_close(q);
    A->ipc_close(m);
}

static int t_self(void) {
    const int c = SGX_IPC_CREAT, x = ((SGX_IPC_CREAT | SGX_IPC_EXCL));
    // 名前
    ck("bad name: empty", (A->ipc_shm_open("", c, 16) == -SGX_EINVAL));
    ck("bad name: slash", (A->ipc_shm_open("a/b", c, 16) == -SGX_EINVAL));
    ck("bad name: space", (A->ipc_shm_open("a b", c, 16) == -SGX_EINVAL));
    ck("bad name: 32 chars",
       (A->ipc_shm_open("0123456789abcdef0123456789abcdef", c, 16) ==
        -SGX_EINVAL));
    ck("bad size", (A->ipc_shm_open("s_big", c, (3u << 20)) == -SGX_EINVAL));
    ck("no name", (A->ipc_shm_open("s_none", 0, 0) == -SGX_ENOENT));
    // 共有メモリ: 頭の / は同じ名前。EXCL。消したあとも使え、
    // 同じ名前で別のものを作れる
    const int a = A->ipc_shm_open("/s_a", x, 100);
    const int b = A->ipc_shm_open("s_a", 0, 0);
    ck("shm open", ((a > 0) && (b > 0)));
    ck("shm excl", (A->ipc_shm_open("s_a", x, 100) == -SGX_EEXIST));
    uint32_t na = 0, nb = 0;
    uint8_t *pa = A->ipc_shm_addr(a, (&na));
    const uint8_t *pb = A->ipc_shm_addr(b, (&nb));
    ck("shm same", (((pa == pb) && pa) && (na == 100)));
    ck("shm zero", ((pa[0] == 0) && (pa[99] == 0)));
    pa[50] = 0x5A;
    ck("shm unlink", (A->ipc_unlink(SGX_IPC_SHM, "s_a") == 0));
    ck("shm after unlink", (pb[50] == 0x5A));
    const int a2 = A->ipc_shm_open("s_a", x, 8);
    uint32_t n2 = 0;
    ck("shm recreated", (((a2 > 0) && (A->ipc_shm_addr(a2, (&n2)) != pa)) &&
                         (n2 == 8)));
    // 種類ごとに名前が別
    const int qa = A->ipc_mq_open("s_a", x, 2, 8);
    ck("separate namespace", (qa > 0));
    // キュー: 詰まり・大きすぎ・0 バイト・優先度の外
    ck("mq send", ((A->ipc_mq_send(qa, "12345678", 8, 31, 0) == 0) &&
                   (A->ipc_mq_send(qa, "", 0, 0, 0) == 0)));
    ck("mq full", (A->ipc_mq_send(qa, "x", 1, 0, 0) == -SGX_ETIMEDOUT));
    ck("mq too long", (A->ipc_mq_send(qa, "123456789", 9, 0, 0) ==
                       -SGX_EMSGSIZE));
    ck("mq bad prio", (A->ipc_mq_send(qa, "x", 1, 32, 0) == -SGX_EINVAL));
    char buf[8];
    unsigned pr = 99;
    ck("mq small buffer",
       (A->ipc_mq_receive(qa, buf, 4, (&pr), 0) == -SGX_EMSGSIZE));
    ck("mq prio first", ((A->ipc_mq_receive(qa, buf, 8, (&pr), 0) == 8) &&
                         (pr == 31)));
    ck("mq zero length", (A->ipc_mq_receive(qa, buf, 8, (&pr), 0) == 0));
    const uint32_t t0 = A->ms();
    ck("mq timeout", (A->ipc_mq_receive(qa, buf, 8, (&pr), 50000) ==
                      -SGX_ETIMEDOUT));
    const uint32_t dt = ((A->ms() - t0));
    ck("mq timeout length", ((dt >= 45u) && (dt < 500u)));
    // セマフォ・ミューテックス
    const int s = A->ipc_sem_open(NULL, 0, 1);
    const int w1 = A->ipc_sem_wait(s, 0); // 1 つ取れる
    const int w2 = A->ipc_sem_wait(s, 0); // もう無い
    ck("sem unnamed", ((w1 == 0) && (w2 == -SGX_ETIMEDOUT)));
    const int m = A->ipc_mutex_open("s_m", c);
    ck("mutex", ((A->ipc_mutex_lock(m, 0) == 0) &&
                 (A->ipc_mutex_unlock(m) == 0)));
    ck("mutex not owner", (A->ipc_mutex_unlock(m) == -SGX_EPERM));
    // 閉じた口
    A->ipc_close(b);
    ck("stale handle", (A->ipc_shm_addr(b, (&nb)) == NULL));
    ck("stale close", (A->ipc_close(b) == -SGX_EBADF));
    // 名前の表を埋める（ほかのプログラムが持つ名前もあるので、埋まるまで作る）
    int h[40], k = 0, full = 0;
    for (; (k < 40); (k++)) {
        char nm[16];
        snprintf(nm, sizeof nm, "s_fill%d", k);
        h[k] = A->ipc_sem_open(nm, x, 0);
        if ((h[k] < 0)) {
            full = h[k];
            break;
        }
    }
    outf("  (filled %d names)\n", k, 0, 0);
    ck("table full", (full == -SGX_ENOMEM));
    for (int i = 0; (i < k); (i++)) {
        char nm[16];
        snprintf(nm, sizeof nm, "s_fill%d", i);
        A->ipc_unlink(SGX_IPC_SEM, nm);
        A->ipc_close(h[i]);
    }
    ck("table reusable", ((h[0] = A->ipc_sem_open("s_fill0", x, 0)) > 0));
    A->ipc_unlink(SGX_IPC_SEM, "s_fill0");
    A->ipc_unlink(SGX_IPC_SHM, "s_a");
    A->ipc_unlink(SGX_IPC_MQ, "s_a");
    A->ipc_unlink(SGX_IPC_MUTEX, "s_m");
    // 閉じ忘れたもの（a・a2・qa・s・m・h[0]）は終わりで閉じる。ipcs で s_
    // の名前が残らないこと
    t_doc();
    out((ng ? "IPCTEST SELF NG\n" : "IPCTEST SELF OK\n"));
    return ng;
}

static int t_counter(int n) {
    const int s = A->ipc_shm_open("cnt", SGX_IPC_CREAT, 4);
    const int m = A->ipc_mutex_open("cntlock", SGX_IPC_CREAT);
    const int d = A->ipc_sem_open("done", SGX_IPC_CREAT, 0);
    if ((((s < 0) || (m < 0)) || (d < 0))) {
        outf("sgx: open failed %d %d %d\n", s, m, d);
        return 1;
    }
    uint32_t sz = 0;
    uint8_t *p = A->ipc_shm_addr(s, (&sz));
    for (int i = 0; (i < n); (i++)) {
        A->ipc_mutex_lock(m, SGX_WAIT_FOREVER);
        const uint32_t v = get32(p);
        if (((i & 15) == 0))
            A->sleep_us(0); // 持ったまま譲る（取り合いを起こす）
        put32(p, (v + 1u));
        A->ipc_mutex_unlock(m);
    }
    outf("sgx: added %d, now %d\n", n, (int)get32(p), 0);
    A->ipc_sem_post(d);
    return 0;
}

static int t_send(int n) {
    const int q = A->ipc_mq_open("q", SGX_IPC_CREAT, 0, 0);
    if ((q < 0)) {
        outf("sgx: open failed %d\n", q, 0, 0);
        return 1;
    }
    char b[32];
    for (int i = 0; (i < n); (i++)) {
        const int l = snprintf(b, sizeof b, "sgx %d", i);
        A->ipc_mq_send(q, b, (uint32_t)l, (unsigned)(i % 3), SGX_WAIT_FOREVER);
    }
    A->ipc_mq_send(q, "sgx end", 7, 0, SGX_WAIT_FOREVER);
    outf("sgx: sent %d\n", n, 0, 0);
    return 0;
}

// 送り手の名前 -> 番号（ruby python basic sgx）
static int who_ix(const char *w, int l) {
    static const char *const n[] = {"ruby", "python", "basic", "sgx"};
    for (int i = 0; (i < 4); (i++))
        if ((((int)strlen(n[i]) == l) && (!memcmp(w, n[i], (size_t)l))))
            return i;
    return -1;
}

static int t_recv(int senders) {
    const int q = A->ipc_mq_open("q", SGX_IPC_CREAT, 0, 0);
    const int t = A->ipc_shm_open("tot", SGX_IPC_CREAT, 8);
    const int m = A->ipc_mutex_open("totlock", SGX_IPC_CREAT);
    if ((((q < 0) || (t < 0)) || (m < 0))) {
        outf("sgx: open failed %d %d %d\n", q, t, m);
        return 1;
    }
    uint32_t sz = 0;
    uint8_t *tp = A->ipc_shm_addr(t, (&sz));
    sgx_mq_attr_t at;
    A->ipc_mq_getattr(q, (&at));
    char *b = malloc((at.msgsize + 1u));
    int last[4][3], got = 0, bad = 0;
    for (int i = 0; (i < 4); (i++))
        for (int j = 0; (j < 3); (j++))
            last[i][j] = -1;
    for (;;) {
        unsigned pr = 0;
        const int n = A->ipc_mq_receive(q, b, at.msgsize, (&pr), 200000);
        if ((n == -SGX_ETIMEDOUT)) {
            // 全部の end が届き、キューが空なら終わり
            A->ipc_mutex_lock(m, SGX_WAIT_FOREVER);
            const int ends = (int)get32((tp + 4));
            A->ipc_mutex_unlock(m);
            A->ipc_mq_getattr(q, (&at));
            if (((ends >= senders) && (at.curmsgs == 0u)))
                break;
            continue;
        }
        if ((n < 0)) {
            outf("sgx: receive error %d\n", n, 0, 0);
            bad++;
            break;
        }
        b[n] = 0;
        const char *sp = strchr(b, ' ');
        const int w = ((sp ? who_ix(b, (int)(sp - b)) : -1));
        if (((w < 0) || (pr > 2u))) {
            bad++;
            continue;
        }
        A->ipc_mutex_lock(m, SGX_WAIT_FOREVER);
        if ((!strcmp((sp + 1), "end")))
            put32((tp + 4), (get32((tp + 4)) + 1u));
        else
            put32(tp, (get32(tp) + 1u));
        A->ipc_mutex_unlock(m);
        if ((!strcmp((sp + 1), "end")))
            continue;
        const int v = atoi((sp + 1));
        if ((((int)(unsigned)(v % 3) != (int)pr) || (v <= last[w][pr])))
            bad++;
        last[w][pr] = v;
        got++;
    }
    free(b);
    outf("sgx: received %d, out of order %d\n", got, bad, 0);
    out((bad ? "IPC RECV NG\n" : "IPC RECV OK\n"));
    return ((bad ? 1 : 0));
}

static int t_hold(int sec) {
    const int m = A->ipc_mutex_open("cntlock", SGX_IPC_CREAT);
    if (((m < 0) || A->ipc_mutex_lock(m, SGX_WAIT_FOREVER))) {
        out("sgx: could not lock\n");
        return 1;
    }
    outf("sgx: holding cntlock for %d s (not unlocking)\n", sec, 0, 0);
    for (int i = 0; ((i < (sec * 10)) && (!A->stop_requested())); (i++))
        A->sleep_us(100000);
    return 0; // 外さずに終わる -> ファームが返す
}

static int t_wait(void) {
    const int q = A->ipc_mq_open("q", SGX_IPC_CREAT, 0, 0);
    char b[256];
    unsigned pr;
    out("sgx: waiting on q\n");
    const int n = A->ipc_mq_receive(q, b, sizeof b, (&pr), SGX_WAIT_FOREVER);
    outf("sgx: wait returned %d\n", n, 0, 0);
    return 0;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    A = api;
    if (((api->abi_minor < 42u) && (api->abi_major == SGX_ABI_MAJOR))) {
        out("ipctest: needs SGX ABI 5.42\n");
        return 1;
    }
    const char *op = (((argc > 1) ? argv[1] : "self"));
    const int n = (((argc > 2) ? atoi(argv[2]) : 0));
    if ((!strcmp(op, "self")))
        return t_self();
    if ((!strcmp(op, "counter")))
        return t_counter(((n > 0) ? n : 300));
    if ((!strcmp(op, "send")))
        return t_send(((n > 0) ? n : 100));
    if ((!strcmp(op, "recv")))
        return t_recv(((n > 0) ? n : 1));
    if ((!strcmp(op, "hold")))
        return t_hold(((n > 0) ? n : 3));
    if ((!strcmp(op, "wait")))
        return t_wait();
    out("usage: ipctest self | counter N | send N | recv SENDERS | hold SEC "
        "| wait\n");
    return 1;
}
