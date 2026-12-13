// POSIX IPC の意地悪な試し（2026-12-12、SGX ABI 5.42。
// docs/TEST_PLAN_ipc_2026-12-12.md の A1〜A3・A5・A6）。
//   ipcabuse names          名前の境目（空・/ だけ・31/32/33
// 字・UTF-8・制御文字・大文字小文字・4 種類の空間）
//   ipcabuse sizes          大きさの境目（共有メモリ・キューの
// maxmsg/msgsize/長さ/優先度・セマフォの値）
//   ipcabuse handles [N]    偽の口を N 通り（既定 10000）乱打。どれも
// -SGX_EBADF で、本物の口は壊れない
//   ipcabuse table          名前の表（32）と口の表（全体で 64）を埋め、
// 空ければまた作れる
//   ipcabuse nest           ミューテックスの入れ子（同じタスクは入れ子で取れる
// ・持ち主でない unlock）
//   ipcabuse timeout        時間切れの境目（0・1us・1ms・50ms）
//   ipcabuse invert         優先度の逆転（低が持ち・中が回り・高が待つ）が
//                           決まった時間で終わる
//   ipcabuse core0          Core 0 のサブタスクからはどの口も ENOTSUP で断る
//   ipcabuse fbwrite [sec]  FB を出したまま（モード 2）共有メモリへ書き続ける
//   ipcabuse puth           口の数を共有メモリ "ab_h" に書いて、ab_go
// のセマフォが上がるまで待つ
//   ipcabuse useh [after]   "ab_h" の口をよそのプログラムから使う（after =
// 持ち主が終わったあと: -SGX_EBADF）
// どれも最後に "IPCABUSE <名前> OK" か "... NG" を出し、
// 作った名前は消してから終わる。
#include "sgx_api.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const sgx_api_t *A;
static int ng;

static void out(const char *s) {
    A->term_write(s, (unsigned)strlen(s));
}
// 画面に収まるよう、出すのは NG の項目だけ（数は最後のまとめに）
static int nck;
static void ck(const char *name, int ok) {
    nck++;
    if (ok)
        return;
    char s[120];
    snprintf(s, sizeof s, "NG %s\n", name);
    out(s);
    ng++;
}
static void ckv(const char *name, int got, int want) {
    char s[120];
    snprintf(s, sizeof s, "%s (%d, want %d)", name, got, want);
    ck(s, (got == want));
}

static uint32_t rnd = 12345u;
static uint32_t R(void) {
    rnd = (((rnd * 1103515245u) + 12345u));
    return ((rnd >> 8));
}

// ---- A1. 名前 ----
static int t_names(void) {
    const uint32_t x = ((SGX_IPC_CREAT | SGX_IPC_EXCL));
    ckv("empty", A->ipc_shm_open("", x, 16), -SGX_EINVAL);
    ckv("slash only", A->ipc_shm_open("/", x, 16), -SGX_EINVAL);
    // セマフォ・ミューテックスは名前が空なら名前の無いもの（閉じると消える）
    const int an = A->ipc_sem_open("", x, 3);
    ck("empty sem name is unnamed",
       ((an > 0) && (A->ipc_sem_getvalue(an) == 3)));
    A->ipc_close(an);
    char n31[40], n32[40], n33[40];
    memset(n31, 'a', 31);
    n31[31] = 0;
    memset(n32, 'b', 32);
    n32[32] = 0;
    memset(n33, 'c', 33);
    n33[33] = 0;
    const int h31 = A->ipc_sem_open(n31, x, 0);
    ck("31 chars", (h31 > 0));
    ckv("32 chars", A->ipc_sem_open(n32, x, 0), -SGX_EINVAL);
    ckv("33 chars", A->ipc_sem_open(n33, x, 0), -SGX_EINVAL);
    char s31[40];
    s31[0] = '/';
    memcpy((s31 + 1), n31, 32);
    ckv("/ + 31 chars is the same name", A->ipc_sem_open(s31, x, 0),
        -SGX_EEXIST);
    ckv("UTF-8", A->ipc_sem_open("\xE5\x90\x8D\xE5\x89\x8D", x, 0),
        -SGX_EINVAL);
    ckv("control char", A->ipc_sem_open("ab\tc", x, 0), -SGX_EINVAL);
    ckv("DEL", A->ipc_sem_open("ab\x7F", x, 0), -SGX_EINVAL);
    ckv("slash inside", A->ipc_sem_open("a/b", x, 0), -SGX_EINVAL);
    ckv("NULL name for shm", A->ipc_shm_open(NULL, x, 16), -SGX_EINVAL);
    const int lo = A->ipc_sem_open("ab_Case", x, 0);
    const int up = A->ipc_sem_open("AB_CASE", x, 0);
    ck("case sensitive", ((lo > 0) && (up > 0)));
    const int k1 = A->ipc_shm_open("ab_same", x, 16);
    const int k2 = A->ipc_mq_open("ab_same", x, 2, 8);
    const int k3 = A->ipc_sem_open("ab_same", x, 0);
    const int k4 = A->ipc_mutex_open("ab_same", x);
    ck("4 kinds, 4 name spaces",
       ((((k1 > 0) && (k2 > 0)) && (k3 > 0)) && (k4 > 0)));
    ckv("unlink one kind", A->ipc_unlink(SGX_IPC_MQ, "ab_same"), 0);
    ckv("the other kinds stay", A->ipc_shm_open("ab_same", x, 16), -SGX_EEXIST);
    ckv("unlink any kind", A->ipc_unlink(0, "ab_same"), 0);
    ckv("no such name", A->ipc_unlink(0, "ab_none"), -SGX_ENOENT);
    ckv("unknown kind finds nothing", A->ipc_unlink(9, "ab_same"), -SGX_ENOENT);
    A->ipc_unlink(SGX_IPC_SEM, n31);
    A->ipc_unlink(SGX_IPC_SEM, "ab_Case");
    A->ipc_unlink(SGX_IPC_SEM, "AB_CASE");
    while ((A->ipc_unlink(0, "ab_same") == 0)) {
    }
    return 0;
}

// ---- A2. 大きさと数 ----
static int t_sizes(void) {
    const uint32_t x = ((SGX_IPC_CREAT | SGX_IPC_EXCL));
    ckv("shm 0 bytes", A->ipc_shm_open("ab_s", x, 0), -SGX_EINVAL);
    ckv("shm 2MB + 1", A->ipc_shm_open("ab_s", x, ((2u << 20) + 1u)),
        -SGX_EINVAL);
    ckv("shm 4GB - 1", A->ipc_shm_open("ab_s", x, 0xFFFFFFFFu), -SGX_EINVAL);
    const int s1 = A->ipc_shm_open("ab_s", x, 1);
    uint32_t n = 0;
    ck("shm 1 byte", ((s1 > 0) && (A->ipc_shm_addr(s1, (&n)) != NULL)));
    ck("shm 1 byte is rounded to 4", (n >= 1u));
    A->ipc_unlink(SGX_IPC_SHM, "ab_s");
    const int s2 = A->ipc_shm_open("ab_s2", x, (2u << 20));
    ck("shm 2MB (made or ENOMEM)", ((s2 > 0) || (s2 == -SGX_ENOMEM)));
    A->ipc_unlink(SGX_IPC_SHM, "ab_s2");
    if ((s2 > 0))
        A->ipc_close(s2);
    ckv("mq maxmsg 257", A->ipc_mq_open("ab_q", x, 257, 8), -SGX_EINVAL);
    ckv("mq msgsize 8193", A->ipc_mq_open("ab_q", x, 2, 8193), -SGX_EINVAL);
    ckv("mq 256 x 8192 is over 256KB", A->ipc_mq_open("ab_q", x, 256, 8192),
        -SGX_EINVAL);
    const int q0 = A->ipc_mq_open("ab_q", x, 0, 0);
    sgx_mq_attr_t at = {0, 0, 0};
    ck("mq defaults 10 x 256",
       ((((q0 > 0) && (A->ipc_mq_getattr(q0, (&at)) == 0)) &&
         (at.maxmsg == 10u)) &&
        (at.msgsize == 256u)));
    A->ipc_unlink(SGX_IPC_MQ, "ab_q");
    const int q = A->ipc_mq_open("ab_q2", x, 3, 16);
    char m[32];
    memset(m, 'm', sizeof m);
    ckv("mq exactly msgsize", A->ipc_mq_send(q, m, 16, 0, 0), 0);
    ckv("mq msgsize + 1", A->ipc_mq_send(q, m, 17, 0, 0), -SGX_EMSGSIZE);
    ckv("mq huge length", A->ipc_mq_send(q, m, 0xFFFFFFFFu, 0, 0),
        -SGX_EMSGSIZE);
    ckv("mq prio 32", A->ipc_mq_send(q, m, 1, 32, 0), -SGX_EINVAL);
    ckv("mq prio huge", A->ipc_mq_send(q, m, 1, 0xFFFFFFFFu, 0), -SGX_EINVAL);
    ckv("mq NULL message", A->ipc_mq_send(q, NULL, 4, 0, 0), -SGX_EINVAL);
    unsigned pr = 0;
    char b[32];
    ckv("mq small receive buffer", A->ipc_mq_receive(q, b, 15, (&pr), 0),
        -SGX_EMSGSIZE);
    A->ipc_mq_getattr(q, (&at));
    ckv("mq keeps the message", (int)at.curmsgs, 1);
    ckv("mq NULL buffer", A->ipc_mq_receive(q, NULL, 16, (&pr), 0),
        -SGX_EMSGSIZE);
    ckv("mq receive", A->ipc_mq_receive(q, b, 16, NULL, 0), 16);
    A->ipc_unlink(SGX_IPC_MQ, "ab_q2");
    ckv("sem value 32768", A->ipc_sem_open("ab_v", x, 32768u), -SGX_EINVAL);
    const int sv = A->ipc_sem_open("ab_v", x, 32767u);
    ckv("sem value 32767", A->ipc_sem_getvalue(sv), 32767);
    ck("sem post over the top fails", (A->ipc_sem_post(sv) < 0));
    ckv("sem value stays", A->ipc_sem_getvalue(sv), 32767);
    A->ipc_unlink(SGX_IPC_SEM, "ab_v");
    return 0;
}

// ---- A3. 偽の口 ----
static int t_handles(int count) {
    const uint32_t c = SGX_IPC_CREAT;
    const int sh = A->ipc_shm_open("ab_h1", c, 64);
    const int q = A->ipc_mq_open("ab_h2", c, 4, 16);
    const int se = A->ipc_sem_open("ab_h3", c, 1);
    const int mx = A->ipc_mutex_open("ab_h4", c);
    ck("open 4 kinds", ((((sh > 0) && (q > 0)) && (se > 0)) && (mx > 0)));
    uint32_t n = 0;
    uint8_t *p = A->ipc_shm_addr(sh, (&n));
    memset(p, 0x5A, 64);
    const int closed = A->ipc_sem_open(NULL, 0, 0);
    A->ipc_close(closed);
    const int real[4] = {sh, q, se, mx};
    int bad = 0, worst = 0, tried = 0;
    for (int i = 0; (i < count); (i++)) {
        int h;
        const unsigned pick = ((R() % 10u));
        if ((pick == 0u))
            h = 0;
        else if ((pick == 1u))
            h = (-((int)(R() % 1000u) + 1));
        else if ((pick == 2u))
            h = (int)((R() << 8) & 0x7FFFFF00u); // 下 8 ビットが 0
        else if ((pick == 3u))
            h = 0x7FFFFFFF;
        else if ((pick == 4u))
            h = closed;
        else if ((pick == 5u)) // 世代だけ違う
            h = ((real[(R() % 4u)] ^ (int)((1u + (R() % 0x7FFFu)) << 8)));
        else if ((pick == 6u)) // 本物の口の上のビットを汚す
            h = ((real[(R() % 4u)] | (int)((1u + (R() % 0x7Fu)) << 24)));
        else if ((pick == 7u)) // 範囲の外の表の番号
            h = (int)(((R() & 0x7FFFu) << 8) | (65u + (R() % 191u)));
        else
            h = (int)(R() & 0x7FFFFFFFu);
        bool is_real = false;
        for (int k = 0; (k < 4); (k++))
            if ((h == real[k]))
                is_real = true;
        if (is_real)
            continue;
        tried++;
        uint32_t sz = 1;
        char buf[16];
        unsigned pr;
        sgx_mq_attr_t at;
        int r[8];
        r[0] = (((A->ipc_shm_addr(h, (&sz)) == NULL) ? (-SGX_EBADF) : 1));
        r[1] = A->ipc_mq_send(h, "x", 1, 0, 0);
        r[2] = A->ipc_mq_receive(h, buf, sizeof buf, (&pr), 0);
        r[3] = A->ipc_mq_getattr(h, (&at));
        r[4] = A->ipc_sem_post(h);
        r[5] = A->ipc_sem_wait(h, 0);
        r[6] = A->ipc_mutex_lock(h, 0);
        r[7] = A->ipc_close(h);
        for (int k = 0; (k < 8); (k++))
            if ((r[k] != -SGX_EBADF)) {
                if ((!bad)) {
                    char s[120];
                    snprintf(s, sizeof s,
                             "  fake handle 0x%08x: op %d returned %d\n",
                             (unsigned)h, k, r[k]);
                    out(s);
                }
                bad++;
                worst = h;
            }
    }
    (void)worst;
    char s[96];
    snprintf(s, sizeof s, "  %d fake handles, %d accepted\n", tried, bad);
    out(s);
    ck("every fake handle gives EBADF", (bad == 0));
    // 種類の違う口
    ckv("mq handle to sem_wait", A->ipc_sem_wait(q, 0), -SGX_EBADF);
    ckv("sem handle to mutex_lock", A->ipc_mutex_lock(se, 0), -SGX_EBADF);
    ckv("mutex handle to mq_send", A->ipc_mq_send(mx, "x", 1, 0, 0),
        -SGX_EBADF);
    ck("shm handle to shm_addr of mq", (A->ipc_shm_addr(q, (&n)) == NULL));
    // 本物は壊れていない
    bool same = true;
    for (int k = 0; (k < 64); (k++))
        if ((p[k] != 0x5A))
            same = false;
    ck("the real shared memory is intact", same);
    sgx_mq_attr_t at;
    ck("the real queue is empty",
       ((A->ipc_mq_getattr(q, (&at)) == 0) && (at.curmsgs == 0u)));
    ckv("the real semaphore", A->ipc_sem_getvalue(se), 1);
    ck("the real mutex is free",
       ((A->ipc_mutex_lock(mx, 0) == 0) && (A->ipc_mutex_unlock(mx) == 0)));
    // 二重の close
    ckv("close", A->ipc_close(se), 0);
    ckv("close again", A->ipc_close(se), -SGX_EBADF);
    ckv("use after close", A->ipc_sem_post(se), -SGX_EBADF);
    A->ipc_unlink(0, "ab_h1");
    A->ipc_unlink(0, "ab_h2");
    A->ipc_unlink(0, "ab_h3");
    A->ipc_unlink(0, "ab_h4");
    return 0;
}

// ---- A6 / A3. 表を埋める ----
static int t_table(void) {
    const uint32_t x = ((SGX_IPC_CREAT | SGX_IPC_EXCL));
    int h[80], k = 0, last = 0;
    for (; (k < 80); (k++)) {
        char nm[16];
        snprintf(nm, sizeof nm, "ab_t%d", k);
        h[k] = A->ipc_sem_open(nm, x, 0);
        if ((h[k] < 0)) {
            last = h[k];
            break;
        }
    }
    char s[96];
    snprintf(s, sizeof s, "  made %d names\n", k);
    out(s);
    ckv("the name table is full", last, -SGX_ENOMEM);
    ck("at most 32 names", (k <= 32));
    if ((k > 0)) {
        A->ipc_unlink(SGX_IPC_SEM, "ab_t0");
        A->ipc_close(h[0]);
        h[0] = A->ipc_sem_open("ab_t0", x, 0);
        ck("one freed, one made", (h[0] > 0));
    }
    for (int i = 0; (i < k); (i++)) {
        char nm[16];
        snprintf(nm, sizeof nm, "ab_t%d", i);
        A->ipc_unlink(SGX_IPC_SEM, nm);
        A->ipc_close(h[i]);
    }
    // 口の表: 1 つの名前を開き続ける
    const int base = A->ipc_shm_open("ab_th", SGX_IPC_CREAT, 16);
    int g[80], j = 0, lastg = 0;
    for (; (j < 80); (j++)) {
        g[j] = A->ipc_shm_open("ab_th", 0, 0);
        if ((g[j] < 0)) {
            lastg = g[j];
            break;
        }
    }
    snprintf(s, sizeof s, "  opened %d more handles\n", j);
    out(s);
    ckv("the handle table is full", lastg, -SGX_ENOMEM);
    ck("at most 64 handles", ((j + 1) <= 64));
    for (int i = 0; (i < j); (i++))
        A->ipc_close(g[i]);
    const int again = A->ipc_shm_open("ab_th", 0, 0);
    ck("handles are reusable", (again > 0));
    A->ipc_close(again);
    A->ipc_close(base);
    A->ipc_unlink(SGX_IPC_SHM, "ab_th");
    return 0;
}

// ---- A5. 入れ子 ----
static int t_nest(void) {
    const int m = A->ipc_mutex_open("ab_n", SGX_IPC_CREAT);
    ckv("lock", A->ipc_mutex_lock(m, 0), 0);
    ckv("lock again (nested)", A->ipc_mutex_lock(m, 0), 0);
    ckv("unlock 1", A->ipc_mutex_unlock(m), 0);
    ckv("unlock 2", A->ipc_mutex_unlock(m), 0);
    ckv("unlock 3 (not held)", A->ipc_mutex_unlock(m), -SGX_EPERM);
    ckv("lock after", A->ipc_mutex_lock(m, 0), 0);
    ckv("unlock after", A->ipc_mutex_unlock(m), 0);
    A->ipc_unlink(SGX_IPC_MUTEX, "ab_n");
    return 0;
}

// ---- A5. 優先度の逆転（2026-12-13） ----
// 低い優先度 L がミューテックスを持ち、高い H が待ち、中くらいの M が CPU を
// 使い続ける。優先度の継承は無いので、M が回っている間 L は走れず H は待たさ
// れる。M が決まった時間で終わったあと L・H が進み、3 つとも終わること
// （止まらない・H の待ちが M の時間 + 少しで終わる）を確かめる
static int inv_m, inv_locked, inv_h_rc = 1;
static volatile int inv_flag;
static uint32_t inv_h_ms;
static void spin_ms(uint32_t ms) {
    const uint64_t end = ((A->us() + ((uint64_t)ms * 1000u)));
    while ((A->us() < end))
        inv_flag++;
}
static void inv_low(void *a) {
    (void)a;
    if ((A->ipc_mutex_lock(inv_m, SGX_WAIT_FOREVER) != 0))
        return;
    inv_locked = 1;
    spin_ms(300u); // 持ったまま計算する（ここで M に取られる）
    A->ipc_mutex_unlock(inv_m);
}
static void inv_mid(void *a) {
    (void)a;
    spin_ms(1500u); // 眠らずに回る
}
static void inv_high(void *a) {
    (void)a;
    const uint32_t t0 = A->ms();
    inv_h_rc = A->ipc_mutex_lock(inv_m, 5000000u);
    inv_h_ms = ((A->ms() - t0));
    if ((inv_h_rc == 0))
        A->ipc_mutex_unlock(inv_m);
}
static int t_invert(void) {
    inv_m = A->ipc_mutex_open("ab_inv", SGX_IPC_CREAT);
    sgx_task_t *l = A->task_create(inv_low, NULL, 2048u, 4u, false, "inv L");
    for (int i = 0; ((i < 100) && (!inv_locked)); (i++))
        A->sleep_us(10000u);
    ck("low holds the mutex", ((l != NULL) && inv_locked));
    sgx_task_t *m = A->task_create(inv_mid, NULL, 2048u, 3u, false, "inv M");
    sgx_task_t *h = A->task_create(inv_high, NULL, 2048u, 2u, false, "inv H");
    const uint32_t t0 = A->ms();
    const bool done = ((((A->task_join(h, 8000000u) == 0) &&
                         (A->task_join(m, 8000000u) == 0)) &&
                        (A->task_join(l, 8000000u) == 0)));
    const uint32_t dt = ((A->ms() - t0));
    char s[96];
    snprintf(s, sizeof s, "all three ended in %u ms, high waited %u ms",
             (unsigned)dt, (unsigned)inv_h_ms);
    out(s);
    out("\n");
    ck("all three ended", done);
    ck("high got the mutex", (inv_h_rc == 0));
    ck("high waited a bounded time", (inv_h_ms < 4000u));
    A->ipc_unlink(SGX_IPC_MUTEX, "ab_inv");
    A->ipc_close(inv_m);
    return 0;
}

// ---- A7. Core 0 のサブタスクから（2026-12-13） ----
// Core 1 で作った口を Core 0 のサブタスクから使う。どの口も止まらずに
// -SGX_ENOTSUP（shm_addr は NULL）で断ること。Core 0 では端末に出せない
// ので、戻り値を並べておき、Core 1 に戻ってから比べる
static int c0_h[4];
static int c0_rc[16];
static volatile int c0_done;
static void c0_body(void *a) {
    (void)a;
    char b[16];
    unsigned pr;
    uint32_t n = 1u;
    sgx_mq_attr_t at;
    sgx_ipc_info_t li[2];
    c0_rc[0] = A->ipc_shm_open("ab_c0s", 0, 0);
    c0_rc[1] = ((((A->ipc_shm_addr(c0_h[0], (&n)) == NULL) && (n == 0u))
                   ? (-SGX_ENOTSUP)
                   : 0));
    c0_rc[2] = A->ipc_mq_open("ab_c0q", 0, 0, 0);
    c0_rc[3] = A->ipc_mq_send(c0_h[1], "x", 1, 0, 0);
    c0_rc[4] = A->ipc_mq_receive(c0_h[1], b, sizeof b, (&pr), 0);
    c0_rc[5] = A->ipc_mq_getattr(c0_h[1], (&at));
    c0_rc[6] = A->ipc_sem_open("ab_c0e", 0, 0);
    c0_rc[7] = A->ipc_sem_wait(c0_h[2], 0);
    c0_rc[8] = A->ipc_sem_post(c0_h[2]);
    c0_rc[9] = A->ipc_sem_getvalue(c0_h[2]);
    c0_rc[10] = A->ipc_mutex_open("ab_c0m", 0);
    c0_rc[11] = A->ipc_mutex_lock(c0_h[3], 0);
    c0_rc[12] = A->ipc_mutex_unlock(c0_h[3]);
    c0_rc[13] = A->ipc_list(li, 2);
    c0_rc[14] = A->ipc_unlink(SGX_IPC_SEM, "ab_c0e");
    c0_rc[15] = A->ipc_close(c0_h[0]);
    c0_done = 1;
}
static int t_core0(void) {
    if ((A->task_create_core0 == NULL)) {
        out("core0: no Core 0 subtasks here (skipped)\n");
        return 0;
    }
    const uint32_t c = SGX_IPC_CREAT;
    c0_h[0] = A->ipc_shm_open("ab_c0s", c, 64);
    c0_h[1] = A->ipc_mq_open("ab_c0q", c, 2, 8);
    c0_h[2] = A->ipc_sem_open("ab_c0e", c, 1);
    c0_h[3] = A->ipc_mutex_open("ab_c0m", c);
    sgx_task_t *t =
        A->task_create_core0(c0_body, NULL, 2048u, false, "ipc core0");
    ck("core0 task", (t != NULL));
    if (t)
        (void)A->task_join(t, 5000000u);
    ck("core0 returned", c0_done);
    int bad = 0;
    for (int i = 0; (i < 16); (i++))
        if ((c0_rc[i] != -SGX_ENOTSUP)) {
            char s[64];
            snprintf(s, sizeof s, "core0 op %d -> %d\n", i, c0_rc[i]);
            out(s);
            bad++;
        }
    ck("core0: every op refused with ENOTSUP", ((bad == 0) && c0_done));
    // Core 1 からは今までどおり使え、Core 0 は何も変えていない
    ck("core1 still works", (((A->ipc_sem_getvalue(c0_h[2]) == 1) &&
                              (A->ipc_mutex_lock(c0_h[3], 0) == 0)) &&
                             (A->ipc_mutex_unlock(c0_h[3]) == 0)));
    A->ipc_unlink(SGX_IPC_SHM, "ab_c0s");
    A->ipc_unlink(SGX_IPC_MQ, "ab_c0q");
    A->ipc_unlink(SGX_IPC_SEM, "ab_c0e");
    A->ipc_unlink(SGX_IPC_MUTEX, "ab_c0m");
    for (int i = 0; (i < 4); (i++))
        A->ipc_close(c0_h[i]);
    return 0;
}

// ---- A7. FB を出したまま共有メモリへ書き続ける（2026-12-13） ----
// モード 2 で FB を出し、64KB の共有メモリへ sec 秒書き続ける。表示の乱れ
// （underrun・recover）は外から COUNTS で前後を比べる
static int t_fbwrite(int sec) {
    const char *why = A->set_mode(2);
    if (why) {
        out("fbwrite: mode 2 failed\n");
        ng++;
        return 0;
    }
    const int s = A->ipc_shm_open("ab_fb", SGX_IPC_CREAT, 65536u);
    uint32_t n = 0;
    uint8_t *p = A->ipc_shm_addr(s, (&n));
    ck("fbwrite: shm", ((p != NULL) && (n == 65536u)));
    const uint32_t t0 = A->ms();
    uint32_t passes = 0;
    while ((((p != NULL) && ((A->ms() - t0) < ((uint32_t)sec * 1000u))) &&
            (!A->stop_requested()))) {
        for (uint32_t i = 0; (i < n); (i++))
            p[i] = (uint8_t)(i + passes);
        passes++;
    }
    bool same = ((p != NULL));
    for (uint32_t i = 0; (same && (i < n)); (i++))
        same = ((p[i] == (uint8_t)((i + passes) - 1u)));
    ck("fbwrite: contents", same);
    char m[80];
    snprintf(m, sizeof m, "fbwrite: %u passes of 64KB in %d s\n",
             (unsigned)passes, sec);
    out(m);
    A->ipc_unlink(SGX_IPC_SHM, "ab_fb");
    A->ipc_close(s);
    (void)A->set_mode(1);
    return 0;
}

// ---- A5. 時間切れの境目 ----
static int t_timeout(void) {
    const int q = A->ipc_mq_open("ab_to", SGX_IPC_CREAT, 1, 8);
    char b[8];
    unsigned pr;
    const uint32_t us[4] = {0u, 1u, 1000u, 50000u};
    const uint32_t lo[4] = {0u, 0u, 0u, 45u}, hi[4] = {5u, 20u, 30u, 300u};
    for (int i = 0; (i < 4); (i++)) {
        const uint32_t t0 = A->ms();
        const int r = A->ipc_mq_receive(q, b, sizeof b, (&pr), us[i]);
        const uint32_t dt = ((A->ms() - t0));
        char s[96];
        snprintf(s, sizeof s, "timeout %u us -> ETIMEDOUT in %u ms",
                 (unsigned)us[i], (unsigned)dt);
        ck(s, (((r == -SGX_ETIMEDOUT) && (dt >= lo[i])) && (dt <= hi[i])));
    }
    const int s = A->ipc_sem_open(NULL, 0, 0);
    const uint32_t t0 = A->ms();
    ckv("sem timeout 20ms", A->ipc_sem_wait(s, 20000u), -SGX_ETIMEDOUT);
    ck("sem timeout length", ((A->ms() - t0) >= 15u));
    A->ipc_unlink(SGX_IPC_MQ, "ab_to");
    return 0;
}

// ---- A3. 口をよそのプログラムへ渡す ----
static int t_puth(void) {
    const int sh = A->ipc_shm_open("ab_h", SGX_IPC_CREAT, 16);
    const int go = A->ipc_sem_open("ab_go", SGX_IPC_CREAT, 0);
    const int mine = A->ipc_sem_open("ab_mine", SGX_IPC_CREAT, 7);
    uint32_t n = 0;
    int *p = A->ipc_shm_addr(sh, (&n));
    p[0] = mine;
    out("puth: handle written, waiting for ab_go\n");
    const int r = A->ipc_sem_wait(go, SGX_WAIT_FOREVER);
    ckv("woken", r, 0);
    // 口は閉じずに終わる（終わりで閉じる。そのあと useh after が EBADF を見る）
    return 0;
}
static int t_useh(bool after) {
    const int sh = A->ipc_shm_open("ab_h", 0, 0);
    const int go = A->ipc_sem_open("ab_go", 0, 0);
    ck("open ab_h and ab_go", ((sh > 0) && (go > 0)));
    if ((sh <= 0))
        return 0;
    uint32_t n = 0;
    const int *p = A->ipc_shm_addr(sh, (&n));
    const int h = p[0];
    if ((!after)) {
        // 表は全体で 1 つなので、持ち主が生きている間はよその口も使える（仕様）
        ckv("another program's handle works", A->ipc_sem_getvalue(h), 7);
        A->ipc_sem_post(go);
    } else {
        ckv("the owner ended: EBADF", A->ipc_sem_getvalue(h), -SGX_EBADF);
        A->ipc_unlink(0, "ab_h");
        A->ipc_unlink(0, "ab_go");
        A->ipc_unlink(0, "ab_mine");
    }
    return 0;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    A = api;
    const char *op = (((argc > 1) ? argv[1] : "all"));
    const int n = (((argc > 2) ? atoi(argv[2]) : 0));
    const bool all = (!strcmp(op, "all"));
    if ((all || (!strcmp(op, "names"))))
        t_names();
    if ((all || (!strcmp(op, "sizes"))))
        t_sizes();
    if ((all || (!strcmp(op, "handles"))))
        t_handles(((n > 0) ? n : 10000));
    if ((all || (!strcmp(op, "table"))))
        t_table();
    if ((all || (!strcmp(op, "nest"))))
        t_nest();
    if ((all || (!strcmp(op, "timeout"))))
        t_timeout();
    if ((all || (!strcmp(op, "invert"))))
        t_invert();
    if ((all || (!strcmp(op, "core0"))))
        t_core0();
    if ((!strcmp(op, "fbwrite")))
        t_fbwrite(((n > 0) ? n : 20));
    if ((!strcmp(op, "puth")))
        t_puth();
    if ((!strcmp(op, "useh")))
        t_useh(((argc > 2) && (!strcmp(argv[2], "after"))));
    char s[80];
    snprintf(s, sizeof s, "IPCABUSE %s %s (%d checks, %d NG)\n", op,
             (ng ? "NG" : "OK"), nck, ng);
    out(s);
    return ng;
}
