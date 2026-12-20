// POSIX IPC に倣う共有メモリ・メッセージキュー・名前つきセマフォ・ミューテック
// ス（α4、2026-12-12）
// 使い方と決まりは ipc.h。
//
// 作り:
// - 名前の表（O、IPC_NAMES 個）と口の表（H、IPC_HANDLES 個）は PSRAM
// に一度だけ取る。
//   表に触るのは短い排他（ipc_port_lock）の中だけで、
// その中では待たない・取らない・写さない。
// - 待ちはカーネルのセマフォ（SRAM、1 つのものに 2 つ）。キュー: a =
// たまっている通・b = 空き、
//   セマフォ: a = 値、ミューテックス: a = 空き（0 か 1）。
// - ミューテックスをカーネルの mb_mutex にしないのは、
// 持ったまま終わるタスクを終わらせられない
//   ため（カーネルは持っている間タスクを終わらせない）。
// 持ち主（タスクとプログラム）を自分で控え、
//   プログラムの終わりに返す。優先度の貸し出しは無い。
// - 待っている間に口を閉じられても中身を消さないよう、待っている数（users）が
// 0 になるまで残す。
#include "ipc/ipc.h"
#include "ipc/ipc_port.h"
#include "sgx_api.h"
#include <string.h>

#define SLICE_US 20000u // 待つ間、この間隔で止める頼みを見る

typedef struct {
    ipc_psem_t a, b;
} sync_t;

// キューの 1 通の頭
typedef struct {
    uint32_t len, seq;
    // state: 0 = 空き、1 = 書いている、2 = たまっている、3 = 読んでいる
    uint8_t prio, state;
    uint16_t pad;
} msg_t;
#define MS_FREE 0u
#define MS_WRITING 1u
#define MS_READY 2u
#define MS_READING 3u

typedef struct {
    uint8_t kind; // 0 = 空き
    bool unlinked, anon;
    uint16_t refs, users;
    char name[IPC_NAME_MAX + 1];
    uint32_t size, maxmsg, curmsgs, seq, stride;
    uint8_t *mem;
    sync_t *sy;
    void *holder; // ミューテックスを持っているタスク
    const void *holder_owner;
    uint32_t depth;
} obj_t;

typedef struct {
    int8_t obj; // -1 = 空き
    uint16_t gen;
    const void *owner;
} hnd_t;

static obj_t *O;
static hnd_t *H;
static uint16_t gen_ctr;

// 排他の外で返すもの
typedef struct {
    void *data[IPC_NAMES];
    void *sync[IPC_NAMES];
    unsigned n;
} frees_t;

static void do_frees(frees_t *f) {
    for (unsigned i = 0; (i < f->n); (i++)) {
        if (f->data[i])
            ipc_port_data_free(f->data[i]);
        if (f->sync[i])
            ipc_port_sync_free(f->sync[i]);
    }
    f->n = 0;
}

// 排他の中で。表が無ければ取る（一度だけ）
static bool tables(void) {
    if ((O && H))
        return true;
    if ((!O))
        O = ipc_port_table_alloc((sizeof(obj_t) * IPC_NAMES));
    if ((!H)) {
        H = ipc_port_table_alloc((sizeof(hnd_t) * IPC_HANDLES));
        if (H)
            for (unsigned i = 0; (i < IPC_HANDLES); (i++))
                H[i].obj = -1;
    }
    return ((O && H));
}

// 名前を確かめて頭の '/' を除く。"" と NULL は名前なし（anon_ok のときだけ）
static int norm_name(const char *in, char *out, bool anon_ok) {
    out[0] = 0;
    if (((!in) || (!in[0])))
        return ((anon_ok ? 0 : (-SGX_EINVAL)));
    if ((in[0] == '/'))
        in++;
    const size_t n = strlen(in);
    if (((n == 0u) || (n > IPC_NAME_MAX)))
        return -SGX_EINVAL;
    for (size_t i = 0; (i < n); (i++))
        if ((((unsigned char)in[i] <= 0x20u) ||
             (((unsigned char)in[i] >= 0x7Fu) || (in[i] == '/'))))
            return -SGX_EINVAL;
    memcpy(out, in, (n + 1u));
    return 0;
}

static int find(int kind, const char *name) {
    for (int i = 0; (i < IPC_NAMES); (i++))
        if ((((O[i].kind == (uint8_t)kind) && (!O[i].unlinked)) &&
             ((!O[i].anon) && (!strcmp(O[i].name, name)))))
            return i;
    return -1;
}

// 排他の中で。もう使われていなければ表から外し、返すものを f に積む
static void maybe_free(int i, frees_t *f) {
    obj_t *o = (&O[i]);
    if ((((!o->kind) || o->refs) || o->users))
        return;
    if (((!o->unlinked) && (!o->anon)))
        return;
    f->data[f->n] = o->mem;
    f->sync[f->n] = o->sy;
    f->n++;
    memset(o, 0, sizeof *o);
}

static int new_handle(int obj, const void *owner) {
    for (int i = 0; (i < IPC_HANDLES); (i++))
        if ((H[i].obj < 0)) {
            gen_ctr = (uint16_t)(((gen_ctr + 1u) & 0x7FFFu));
            if ((!gen_ctr))
                gen_ctr = 1;
            H[i].obj = (int8_t)obj;
            H[i].gen = gen_ctr;
            H[i].owner = owner;
            O[obj].refs++;
            return (int)((((uint32_t)gen_ctr << 8) | (uint32_t)(i + 1)));
        }
    return -SGX_ENOMEM;
}

// 排他の中で。口から表の番号を引く（kind 0 = どの種類でも）
static int lookup(int h, int kind, int *hi) {
    if (((h <= 0) || (!H)))
        return -SGX_EBADF;
    // 下 8 ビットが表の番号 + 1（0 は口ではない）
    const unsigned lo = (((uint32_t)h & 0xFFu));
    if (((lo == 0u) || (lo > (unsigned)IPC_HANDLES)))
        return -SGX_EBADF;
    const int i = (((int)lo - 1));
    // 世代は 15 ビット（8〜22 ビット目）。上の 9 ビットも比べる（16
    // ビットに切って
    // 比べると、上のビットを汚した数が本物の口として通った。ipcabuse
    // で見つけた）
    if (((H[i].obj < 0) || ((uint32_t)H[i].gen != ((uint32_t)h >> 8))))
        return -SGX_EBADF;
    const int oi = H[i].obj;
    if (((kind != 0) && (O[oi].kind != (uint8_t)kind)))
        return -SGX_EBADF;
    if (hi)
        *hi = i;
    return oi;
}

typedef struct {
    uint32_t size, maxmsg, value;
} params_t;

// 新しく作るものの中身を排他の外で用意する
static int prepare(int kind, const params_t *p, uint8_t **mem, sync_t **sy,
                   uint32_t *stride) {
    *mem = NULL;
    *stride = 0;
    *sy = ipc_port_sync_alloc(sizeof(sync_t));
    if ((!(*sy)))
        return -SGX_ENOMEM;
    if ((kind == IPC_SHM)) {
        *mem = ipc_port_data_alloc(p->size);
        if ((!(*mem))) {
            ipc_port_sync_free((*sy));
            return -SGX_ENOMEM;
        }
        memset((*mem), 0, p->size);
    } else if ((kind == IPC_MQ)) {
        *stride = (uint32_t)((sizeof(msg_t) + ((p->size + 3u) & (~3u))));
        *mem = ipc_port_data_alloc(((*stride) * p->maxmsg));
        if ((!(*mem))) {
            ipc_port_sync_free((*sy));
            return -SGX_ENOMEM;
        }
        for (uint32_t k = 0; (k < p->maxmsg); (k++))
            ((msg_t *)(void *)(*mem + (k * *stride)))->state = MS_FREE;
        ipc_port_sem_init((&(*sy)->a), 0, p->maxmsg);
        ipc_port_sem_init((&(*sy)->b), p->maxmsg, p->maxmsg);
    }
    if ((kind == IPC_SEM))
        ipc_port_sem_init((&(*sy)->a), p->value, IPC_SEM_VALUE_MAX);
    if ((kind == IPC_MUTEX))
        ipc_port_sem_init((&(*sy)->a), 1, 1);
    return 0;
}

// どの入口も、M33BEATOS の Core 1 のタスクからだけ受ける（ipc_port_task_ok）。
// 【2026-12-13】以前は開く・待つ口だけが確かめ、post・unlock・close・unlink・
// list などは Core 0 のサブタスクからでも ipc_port_lock（Core 1 のカーネルの
// セマフォ）へ進んでいた（文書は「Core 0 からは使えない」）
static int open_common(const void *owner, int kind, const char *name_in,
                       uint32_t flags, const params_t *p, bool anon_ok) {
    if ((!ipc_port_task_ok()))
        return -SGX_ENOTSUP;
    char name[IPC_NAME_MAX + 1];
    int rc = norm_name(name_in, name, anon_ok);
    if ((rc < 0))
        return rc;
    const bool anon = (!name[0]);
    ipc_port_lock();
    if ((!tables())) {
        ipc_port_unlock();
        return -SGX_ENOMEM;
    }
    if ((!anon)) {
        const int i = find(kind, name);
        if ((i >= 0)) {
            rc = (((((flags & IPC_CREAT) && (flags & IPC_EXCL)))
                      ? (-SGX_EEXIST)
                      : new_handle(i, owner)));
            ipc_port_unlock();
            return rc;
        }
        if ((!(flags & IPC_CREAT))) {
            ipc_port_unlock();
            return -SGX_ENOENT;
        }
    }
    ipc_port_unlock();

    uint8_t *mem = NULL;
    sync_t *sy = NULL;
    uint32_t stride = 0;
    rc = prepare(kind, p, (&mem), (&sy), (&stride));
    if ((rc < 0))
        return rc;

    frees_t f;
    f.n = 0;
    ipc_port_lock();
    int slot = -1;
    if ((!anon)) { // 用意している間にほかが作った
        const int i = find(kind, name);
        if ((i >= 0)) {
            rc = (((((flags & IPC_CREAT) && (flags & IPC_EXCL)))
                      ? (-SGX_EEXIST)
                      : new_handle(i, owner)));
            ipc_port_unlock();
            if (mem)
                ipc_port_data_free(mem);
            ipc_port_sync_free(sy);
            return rc;
        }
    }
    for (int i = 0; (i < IPC_NAMES); (i++))
        if ((!O[i].kind)) {
            slot = i;
            break;
        }
    bool hfree = false;
    for (int i = 0; (i < IPC_HANDLES); (i++))
        if ((H[i].obj < 0)) {
            hfree = true;
            break;
        }
    if (((slot < 0) || (!hfree))) {
        ipc_port_unlock();
        if (mem)
            ipc_port_data_free(mem);
        ipc_port_sync_free(sy);
        return -SGX_ENOMEM;
    }
    obj_t *o = (&O[slot]);
    memset(o, 0, sizeof *o);
    o->kind = (uint8_t)kind;
    o->anon = anon;
    memcpy(o->name, name, sizeof o->name);
    o->size = p->size;
    o->maxmsg = p->maxmsg;
    o->stride = stride;
    o->mem = mem;
    o->sy = sy;
    rc = new_handle(slot, owner);
    maybe_free(slot, (&f)); // 口が取れなかったとき（起きないはず）
    ipc_port_unlock();
    do_frees((&f));
    return rc;
}

// 待つ操作の始め: 口を確かめ、待っている数を足す
static int begin(int h, int kind, int *hi) {
    if ((!ipc_port_task_ok()))
        return -SGX_ENOTSUP;
    ipc_port_lock();
    const int oi = lookup(h, kind, hi);
    if ((oi >= 0))
        O[oi].users++;
    ipc_port_unlock();
    return oi;
}
static void end(int oi) {
    frees_t f;
    f.n = 0;
    ipc_port_lock();
    O[oi].users--;
    maybe_free(oi, (&f));
    ipc_port_unlock();
    do_frees((&f));
}

static int wait_on(ipc_psem_t *s, uint32_t t, ipc_stop_fn stop) {
    if ((t == 0u))
        return ipc_port_sem_take(s, 0);
    for (;;) {
        if ((stop && stop()))
            return -SGX_ECANCELED;
        const uint32_t n =
            ((((t == IPC_WAIT_FOREVER) || (t > SLICE_US)) ? SLICE_US : t));
        const int rc = ipc_port_sem_take(s, n);
        if ((rc != -SGX_ETIMEDOUT))
            return rc;
        if ((t != IPC_WAIT_FOREVER)) {
            if ((t <= SLICE_US))
                return -SGX_ETIMEDOUT;
            t -= SLICE_US;
        }
    }
}

// ---- 共有メモリ ----
int ipc_shm_open(const void *owner, const char *name, uint32_t flags,
                 uint32_t size) {
    if (((flags & IPC_CREAT) && ((size == 0u) || (size > IPC_SHM_MAX))))
        return -SGX_EINVAL;
    params_t p = {(((size + 3u) & (~3u))), 0, 0};
    return open_common(owner, IPC_SHM, name, flags, (&p), false);
}
void *ipc_shm_addr(int h, uint32_t *size) {
    if ((!ipc_port_task_ok())) { // Core 0 などから（2026-12-13）
        if (size)
            *size = 0u;
        return NULL;
    }
    ipc_port_lock();
    const int oi = lookup(h, IPC_SHM, NULL);
    void *m = (((oi >= 0) ? O[oi].mem : NULL));
    if (size)
        *size = (((oi >= 0) ? O[oi].size : 0u));
    ipc_port_unlock();
    return m;
}

// ---- メッセージキュー ----
int ipc_mq_open(const void *owner, const char *name, uint32_t flags,
                uint32_t maxmsg, uint32_t msgsize) {
    if ((!maxmsg))
        maxmsg = 10;
    if ((!msgsize))
        msgsize = 256;
    if ((((maxmsg > IPC_MQ_MAXMSG) || (msgsize > IPC_MQ_MSGSIZE)) ||
         ((maxmsg * msgsize) > IPC_MQ_BYTES)))
        return -SGX_EINVAL;
    params_t p = {msgsize, maxmsg, 0};
    return open_common(owner, IPC_MQ, name, flags, (&p), false);
}
int ipc_mq_send(int h, const void *msg, uint32_t len, unsigned prio,
                uint32_t timeout_us, ipc_stop_fn stop) {
    if (((prio >= IPC_MQ_PRIO_MAX) || ((!msg) && len)))
        return -SGX_EINVAL;
    const int oi = begin(h, IPC_MQ, NULL);
    if ((oi < 0))
        return oi;
    obj_t *o = (&O[oi]);
    int rc = (((len > o->size) ? (-SGX_EMSGSIZE) : 0));
    if ((rc == 0))
        rc = wait_on((&o->sy->b), timeout_us, stop);
    if ((rc == 0)) {
        ipc_port_lock();
        msg_t *m = NULL;
        for (uint32_t k = 0; (k < o->maxmsg); (k++)) {
            msg_t *c = (msg_t *)(void *)(o->mem + (k * o->stride));
            if ((c->state == MS_FREE)) {
                m = c;
                break;
            }
        }
        if (m)
            m->state = MS_WRITING; // 空きの数を取ったので必ずある
        ipc_port_unlock();
        if (m) {
            if (len)
                memcpy((m + 1), msg, len);
            ipc_port_lock();
            m->len = len;
            m->prio = (uint8_t)prio;
            m->seq = (o->seq++);
            m->state = MS_READY;
            o->curmsgs++;
            (void)ipc_port_sem_give((&o->sy->a));
            ipc_port_unlock();
        } else {
            rc = -SGX_EIO;
        }
    }
    end(oi);
    return rc;
}
int ipc_mq_receive(int h, void *buf, uint32_t size, unsigned *prio,
                   uint32_t timeout_us, ipc_stop_fn stop) {
    const int oi = begin(h, IPC_MQ, NULL);
    if ((oi < 0))
        return oi;
    obj_t *o = (&O[oi]);
    int rc = ((((size < o->size) || (!buf)) ? (-SGX_EMSGSIZE) : 0));
    if ((rc == 0))
        rc = wait_on((&o->sy->a), timeout_us, stop);
    if ((rc == 0)) {
        ipc_port_lock();
        msg_t *best = NULL; // 優先度の高い順、同じなら先に来た順
        for (uint32_t k = 0; (k < o->maxmsg); (k++)) {
            msg_t *c = (msg_t *)(void *)(o->mem + (k * o->stride));
            if ((c->state != MS_READY))
                continue;
            if (((!best) || ((c->prio > best->prio) ||
                             ((c->prio == best->prio) &&
                              ((int32_t)(c->seq - best->seq) < 0)))))
                best = c;
        }
        if (best) {
            best->state = MS_READING;
            o->curmsgs--;
        }
        ipc_port_unlock();
        if (best) {
            const uint32_t len = best->len;
            if (len)
                memcpy(buf, (best + 1), len);
            if (prio)
                *prio = best->prio;
            ipc_port_lock();
            best->state = MS_FREE;
            (void)ipc_port_sem_give((&o->sy->b));
            ipc_port_unlock();
            rc = (int)len;
        } else {
            rc = -SGX_EIO;
        }
    }
    end(oi);
    return rc;
}
int ipc_mq_getattr(int h, ipc_mq_attr_t *a) {
    if ((!ipc_port_task_ok())) // Core 0 などから（2026-12-13）
        return -SGX_ENOTSUP;
    ipc_port_lock();
    const int oi = lookup(h, IPC_MQ, NULL);
    if (((oi >= 0) && a)) {
        a->maxmsg = O[oi].maxmsg;
        a->msgsize = O[oi].size;
        a->curmsgs = O[oi].curmsgs;
    }
    ipc_port_unlock();
    return (((oi < 0) ? oi : 0));
}

// ---- セマフォ ----
int ipc_sem_open(const void *owner, const char *name, uint32_t flags,
                 uint32_t value) {
    if ((value > IPC_SEM_VALUE_MAX))
        return -SGX_EINVAL;
    params_t p = {0, 0, value};
    return open_common(owner, IPC_SEM, name, flags, (&p), true);
}
int ipc_sem_wait(int h, uint32_t timeout_us, ipc_stop_fn stop) {
    const int oi = begin(h, IPC_SEM, NULL);
    if ((oi < 0))
        return oi;
    const int rc = wait_on((&O[oi].sy->a), timeout_us, stop);
    end(oi);
    return rc;
}
int ipc_sem_post(int h) {
    if ((!ipc_port_task_ok())) // Core 0 などから（2026-12-13）
        return -SGX_ENOTSUP;
    ipc_port_lock();
    const int oi = lookup(h, IPC_SEM, NULL);
    int rc = oi;
    if ((oi >= 0))
        rc = ((ipc_port_sem_give((&O[oi].sy->a)) ? 0 : (-SGX_EINVAL)));
    ipc_port_unlock();
    return rc;
}
int ipc_sem_getvalue(int h) {
    if ((!ipc_port_task_ok())) // Core 0 などから（2026-12-13）
        return -SGX_ENOTSUP;
    ipc_port_lock();
    const int oi = lookup(h, IPC_SEM, NULL);
    const int rc =
        (((oi < 0) ? oi : (int)ipc_port_sem_count((&O[oi].sy->a))));
    ipc_port_unlock();
    return rc;
}

// ---- ミューテックス ----
int ipc_mutex_open(const void *owner, const char *name, uint32_t flags) {
    params_t p = {0, 0, 0};
    return open_common(owner, IPC_MUTEX, name, flags, (&p), true);
}
int ipc_mutex_lock(int h, uint32_t timeout_us, ipc_stop_fn stop) {
    if ((!ipc_port_task_ok()))
        return -SGX_ENOTSUP;
    int hi = -1;
    void *self = ipc_port_self();
    ipc_port_lock();
    const int oi = lookup(h, IPC_MUTEX, (&hi));
    if ((oi < 0)) {
        ipc_port_unlock();
        return oi;
    }
    obj_t *o = (&O[oi]);
    o->users++;
    const bool mine = (((o->holder == self) && (o->depth > 0u)));
    if (mine)
        o->depth++;
    const void *owner = H[hi].owner;
    ipc_port_unlock();
    int rc = 0;
    if ((!mine)) {
        rc = wait_on((&o->sy->a), timeout_us, stop);
        if ((rc == 0)) {
            ipc_port_lock();
            o->holder = self;
            o->holder_owner = owner;
            o->depth = 1;
            ipc_port_unlock();
        }
    }
    end(oi);
    return rc;
}
// 排他の中で。持ち主を消して空ける
static void mutex_release(obj_t *o) {
    o->holder = NULL;
    o->holder_owner = NULL;
    o->depth = 0;
    (void)ipc_port_sem_give((&o->sy->a));
}
int ipc_mutex_unlock(int h) {
    if ((!ipc_port_task_ok())) // Core 0 などから（2026-12-13）
        return -SGX_ENOTSUP;
    ipc_port_lock();
    const int oi = lookup(h, IPC_MUTEX, NULL);
    int rc = oi;
    if ((oi >= 0)) {
        obj_t *o = (&O[oi]);
        if (((o->holder != ipc_port_self()) || (o->depth == 0u))) {
            rc = -SGX_EPERM;
        } else {
            rc = 0;
            o->depth--;
            if ((o->depth == 0u))
                mutex_release(o);
        }
    }
    ipc_port_unlock();
    return rc;
}

// ---- 共通 ----
// 排他の中で。口を閉じる。その持ち主が持っていたミューテックスは返す
static void close_locked(int hi, frees_t *f) {
    const int oi = H[hi].obj;
    obj_t *o = (&O[oi]);
    const void *owner = H[hi].owner;
    H[hi].obj = -1;
    H[hi].owner = NULL;
    o->refs--;
    if ((((o->kind == IPC_MUTEX) && o->depth) && (o->holder_owner == owner))) {
        bool other = false; // 同じ持ち主のほかの口がまだ開いていれば返さない
        for (int i = 0; (i < IPC_HANDLES); (i++))
            if (((H[i].obj == oi) && (H[i].owner == owner)))
                other = true;
        if ((!other))
            mutex_release(o);
    }
    maybe_free(oi, f);
}
int ipc_close(int h) {
    if ((!ipc_port_task_ok())) // Core 0 などから（2026-12-13）
        return -SGX_ENOTSUP;
    frees_t f;
    f.n = 0;
    ipc_port_lock();
    int hi = -1;
    const int oi = lookup(h, 0, (&hi));
    if ((oi >= 0))
        close_locked(hi, (&f));
    ipc_port_unlock();
    do_frees((&f));
    return (((oi < 0) ? oi : 0));
}
int ipc_kind(int h) {
    if ((!ipc_port_task_ok())) // Core 0 などから（2026-12-13）
        return -SGX_ENOTSUP;
    ipc_port_lock();
    const int oi = lookup(h, 0, NULL);
    const int k = (((oi < 0) ? oi : (int)O[oi].kind));
    ipc_port_unlock();
    return k;
}
int ipc_unlink(int kind, const char *name_in) {
    if ((!ipc_port_task_ok())) // Core 0 などから（2026-12-13）
        return -SGX_ENOTSUP;
    char name[IPC_NAME_MAX + 1];
    int rc = norm_name(name_in, name, false);
    if ((rc < 0))
        return rc;
    frees_t f;
    f.n = 0;
    unsigned n = 0;
    ipc_port_lock();
    if (O)
        for (int i = 0; (i < IPC_NAMES); (i++)) {
            obj_t *o = (&O[i]);
            if (((((!o->kind) || o->anon) || o->unlinked) ||
                 strcmp(o->name, name)))
                continue;
            if (((kind != 0) && (o->kind != (uint8_t)kind)))
                continue;
            o->unlinked = true;
            n++;
            maybe_free(i, (&f));
        }
    ipc_port_unlock();
    do_frees((&f));
    return ((n ? 0 : (-SGX_ENOENT)));
}
int ipc_list(ipc_info_t *out, unsigned max) {
    if ((!ipc_port_task_ok())) // Core 0 などから（2026-12-13）
        return -SGX_ENOTSUP;
    unsigned n = 0;
    ipc_port_lock();
    if (O)
        for (int i = 0; (i < IPC_NAMES); (i++)) {
            const obj_t *o = (&O[i]);
            if ((!o->kind))
                continue;
            if ((out && (n < max))) {
                ipc_info_t *x = (&out[n]);
                memset(x, 0, sizeof *x);
                x->kind = o->kind;
                x->unlinked = o->unlinked;
                x->refs = o->refs;
                memcpy(x->name, o->name, sizeof x->name);
                x->size = o->size;
                x->maxmsg = o->maxmsg;
                x->curmsgs = o->curmsgs;
                if ((o->kind == IPC_SEM))
                    x->value = (int32_t)ipc_port_sem_count((&o->sy->a));
                if ((o->kind == IPC_MUTEX))
                    x->value = (int32_t)o->depth;
            }
            n++;
        }
    ipc_port_unlock();
    return (int)n;
}
void ipc_close_owner(const void *owner) {
    if (((!owner) || (!ipc_port_task_ok())))
        return;
    frees_t f;
    f.n = 0;
    ipc_port_lock();
    if (H)
        for (int i = 0; (i < IPC_HANDLES); (i++))
            if (((H[i].obj >= 0) && (H[i].owner == owner)))
                close_locked(i, (&f));
    // 口を別の持ち主のものにして持ったミューテックスも返す（口は残す）
    if (O)
        for (int i = 0; (i < IPC_NAMES); (i++))
            if ((((O[i].kind == IPC_MUTEX) && O[i].depth) &&
                 (O[i].holder_owner == owner)))
                mutex_release((&O[i]));
    ipc_port_unlock();
    do_frees((&f));
}

#ifndef IPC_HOST
// ---- ファームの下回り（M33BEATOS）----
#include "input/usbkbd.h"
#include "mem/vmem.h"
#include "pico.h"
#include "rtos/mb_port.h"

static mb_sem_t lk;
static volatile bool lk_ready;

void ipc_port_lock(void) {
    if ((!lk_ready)) {
        const uint32_t s = mb_port_irq_save();
        if ((!lk_ready)) {
            mb_sem_init((&lk), 1, 1);
            lk_ready = true;
        }
        mb_port_irq_restore(s);
    }
    while ((mb_sem_take((&lk), MB_FOREVER) != MB_OK)) {
    } // シグナルで起きても取るまで
}
void ipc_port_unlock(void) {
    (void)mb_sem_give((&lk));
}
void *ipc_port_table_alloc(uint32_t n) {
    usb_lock();
    void *p = pmem_alloc(n, 8, VMEM_PLANE_HIGH, "ipc table");
    usb_unlock();
    if (p)
        memset(p, 0, n);
    return p;
}
void *ipc_port_sync_alloc(uint32_t n) {
    usb_lock();
    void *p = vmem_alloc(n, 8, VMEM_PLANE_HIGH, "ipc sync");
    usb_unlock();
    if (p)
        memset(p, 0, n);
    return p;
}
void ipc_port_sync_free(void *p) {
    usb_lock();
    vmem_free(p);
    usb_unlock();
}
void *ipc_port_data_alloc(uint32_t n) {
    usb_lock();
    void *p = pmem_alloc(n, 8, VMEM_PLANE_HIGH, "ipc data");
    usb_unlock();
    return p;
}
void ipc_port_data_free(void *p) {
    usb_lock();
    pmem_free(p);
    usb_unlock();
}
void ipc_port_sem_init(ipc_psem_t *s, uint32_t count, uint32_t max) {
    mb_sem_init(s, count, max);
}
int ipc_port_sem_take(ipc_psem_t *s, uint32_t us) {
    const int rc = mb_sem_take(s, (int64_t)us);
    if ((rc == MB_OK))
        return 0;
    return (((rc == MB_ERR_INTR) ? (-SGX_EINTR) : (-SGX_ETIMEDOUT)));
}
bool ipc_port_sem_give(ipc_psem_t *s) {
    return ((mb_sem_give(s) == MB_OK));
}
uint32_t ipc_port_sem_count(const ipc_psem_t *s) {
    return s->count;
}
void *ipc_port_self(void) {
    return mb_self();
}
bool ipc_port_task_ok(void) {
#ifdef SGNANO_SGCORE // 両コアとも RTOS のタスク
    return (mb_self() != NULL);
#else
    return (((get_core_num() == 1u) && (mb_self() != NULL)));
#endif
}
#endif
