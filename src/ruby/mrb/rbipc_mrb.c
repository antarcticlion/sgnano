// Ruby の POSIX IPC（2026-12-12、α4。src/ipc/ipc.h。SGX ABI
// 5.42・MicroPython・SG BASIC と同じ層）
//   Machine::SharedMemory.open(name, size = 0, flags = nil)  # flags 省略:
// size > 0 なら CREAT
//     #size #address #read(off = 0, len = nil) #write(off, str) #close
// .unlink(name)
//   Machine::MessageQueue.open(name, maxmsg = 0, msgsize = 0, flags = CREAT)
//     #send(str, prio = 0, timeout = nil) -> true / false（時間切れ）
//     #receive(timeout = nil) -> [str, prio] / nil（時間切れ）  #attr ->
// {maxmsg:, msgsize:, curmsgs:}
//   Machine::Semaphore.open(name = nil, value = 0, flags = CREAT)
//     #wait(timeout = nil) -> true / false  #post  #value
//   Machine::Mutex.open(name = nil, flags = CREAT)（.new も同じ）
//     #lock(timeout = nil) -> true / false  #unlock  #synchronize { }
//   Machine::IPC.list -> [{kind:, name:, size:, refs:, ...}]
// Machine::IPC.unlink(name, kind = 0)
// timeout は秒（nil = いつまでも、0 = 待たない）。ESC で待ちが止まる。誤りは
// RuntimeError。
// 口は Ruby が終わると閉じる（ipc_close_owner。GC で消えたものも閉じる）。
#include "ipc/ipc.h"
#include "rbvm_internal.h"
#include "sgx_api.h"
#include <mruby.h>
#include <mruby/array.h>
#include <mruby/class.h>
#include <mruby/data.h>
#include <mruby/error.h>
#include <mruby/hash.h>
#include <mruby/string.h>
#include <string.h>

const void *rb_ipc_owner(void); // rbcore_mrb.c
bool rb_stop_requested(void);    // rbrun.c（ESC などで止める頼み）

static bool stop(void) {
    return rb_stop_requested();
}

static void h_free(mrb_state *mrb, void *p) {
    (void)mrb;
    if (p)
        (void)ipc_close((int)(intptr_t)p);
}
static const struct mrb_data_type shm_type = {"Machine::SharedMemory", h_free};
static const struct mrb_data_type mq_type = {"Machine::MessageQueue", h_free};
static const struct mrb_data_type sem_type = {"Machine::Semaphore", h_free};
static const struct mrb_data_type mtx_type = {"Machine::Mutex", h_free};

static const char *why(int e) {
    switch ((-e)) {
    case SGX_ENOENT:
        return "no such name";
    case SGX_EEXIST:
        return "already exists";
    case SGX_EINVAL:
        return "invalid argument";
    case SGX_ENOMEM:
        return "out of memory or table full";
    case SGX_EBADF:
        return "closed";
    case SGX_EMSGSIZE:
        return "message too long";
    case SGX_EPERM:
        return "not the owner";
    case SGX_ENOTSUP:
        return "not available here";
    case SGX_EINTR:
        return "interrupted";
    default:
        return "error";
    }
}
static void ck(mrb_state *mrb, const char *what, int rc) {
    if ((rc < 0))
        mrb_raisef(mrb, E_RUNTIME_ERROR, "%s: %s", what, why(rc));
}
static int hnd(mrb_state *mrb, mrb_value self, const struct mrb_data_type *t) {
    void *p = mrb_data_get_ptr(mrb, self, t);
    if ((!p))
        mrb_raise(mrb, E_RUNTIME_ERROR, "IPC: closed");
    return (int)(intptr_t)p;
}
static void bind(mrb_state *mrb, mrb_value self, int h,
                 const struct mrb_data_type *t) {
    if (DATA_PTR(self))
        (void)ipc_close((int)(intptr_t)DATA_PTR(self));
    mrb_data_init(self, (void *)(intptr_t)h, t);
}
// 0〜0xFFFFFFFF の数。mrb_int は 32 ビットより広いことがあるので、
// 切る前に範囲を見る
// （2**32 + 16 を 16 として通さない。意地悪な試し、2026-12-12）
static uint32_t u32_of(mrb_state *mrb, mrb_int x, const char *what) {
    if (((x < 0) || ((uint64_t)x > 0xFFFFFFFFu)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "%s out of range", what);
    return (uint32_t)x;
}
// 数でない値を mrb_integer で読まない（共用体の別の場所を読む）
static uint32_t flags_or(mrb_state *mrb, mrb_value v, uint32_t def) {
    return ((mrb_nil_p(v) ? def : u32_of(mrb, mrb_as_int(mrb, v), "flags")));
}
// 秒 -> マイクロ秒（nil = いつまでも）
static uint32_t tmo(mrb_state *mrb, mrb_value v) {
    if (mrb_nil_p(v))
        return IPC_WAIT_FOREVER;
    const mrb_float s = mrb_as_float(mrb, v);
    if ((!(s > 0.0))) // NaN も待たない（NaN を整数に直すのは未定義）
        return 0;
    if ((s >= 4000.0))
        return ((IPC_WAIT_FOREVER - 1u));
    return (uint32_t)((s * 1000000.0));
}
// 待ちの結果: true = 取れた、false = 時間切れ・止めた
static bool waited(mrb_state *mrb, const char *what, int rc) {
    if (((rc == -SGX_ETIMEDOUT) || (rc == -SGX_ECANCELED)))
        return false;
    ck(mrb, what, rc);
    return true;
}
static mrb_value do_close(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    if (DATA_PTR(self)) {
        (void)ipc_close((int)(intptr_t)DATA_PTR(self));
        DATA_PTR(self) = NULL;
    }
    return mrb_nil_value();
}
static mrb_value do_closed(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    return mrb_bool_value((DATA_PTR(self) == NULL));
}
static mrb_value unlink_kind(mrb_state *mrb, int kind) {
    const char *name;
    mrb_get_args(mrb, "z", (&name));
    const int rc = ipc_unlink(kind, name);
    if ((rc == -SGX_ENOENT))
        return mrb_false_value();
    ck(mrb, "IPC.unlink", rc);
    return mrb_true_value();
}

// ---- SharedMemory ----
static mrb_value shm_init(mrb_state *mrb, mrb_value self) {
    const char *name;
    mrb_int size = 0;
    mrb_value f = mrb_nil_value();
    mrb_get_args(mrb, "z|io", (&name), (&size), (&f));
    const uint32_t sz = u32_of(mrb, size, "size");
    const int h = ipc_shm_open(rb_ipc_owner(), name,
                               flags_or(mrb, f, ((sz > 0u) ? IPC_CREAT : 0u)),
                               sz);
    ck(mrb, "SharedMemory.open", h);
    bind(mrb, self, h, (&shm_type));
    return self;
}
static uint8_t *shm_mem(mrb_state *mrb, mrb_value self, uint32_t *size) {
    uint8_t *m = ipc_shm_addr(hnd(mrb, self, (&shm_type)), size);
    if ((!m))
        mrb_raise(mrb, E_RUNTIME_ERROR, "SharedMemory: closed");
    return m;
}
static mrb_value shm_size(mrb_state *mrb, mrb_value self) {
    uint32_t n = 0;
    (void)shm_mem(mrb, self, (&n));
    return mrb_int_value(mrb, (mrb_int)n);
}
static mrb_value shm_address(mrb_state *mrb, mrb_value self) {
    uint32_t n = 0;
    return mrb_int_value(mrb, (mrb_int)(uintptr_t)shm_mem(mrb, self, (&n)));
}
static mrb_value shm_read(mrb_state *mrb, mrb_value self) {
    mrb_int off = 0;
    mrb_value lv = mrb_nil_value();
    mrb_get_args(mrb, "|io", (&off), (&lv));
    uint32_t n = 0;
    const uint8_t *m = shm_mem(mrb, self, (&n));
    // mrb_int は 32 ビットより広いことがあるので、幅を落とさずに比べる（2**32
    // + 5 を 5
    // と読まない）。長さは整数に直してから（数でない値を mrb_integer
    // で読まない）
    if (((off < 0) || (off > (mrb_int)n)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "offset out of range");
    mrb_int len = ((mrb_nil_p(lv) ? ((mrb_int)n - off) : mrb_as_int(mrb, lv)));
    if (((len < 0) || (len > ((mrb_int)n - off))))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "length out of range");
    return mrb_str_new(mrb, (const char *)(m + off), len);
}
static mrb_value shm_write(mrb_state *mrb, mrb_value self) {
    mrb_int off;
    mrb_value s;
    mrb_get_args(mrb, "iS", (&off), (&s));
    uint32_t n = 0;
    uint8_t *m = shm_mem(mrb, self, (&n));
    const mrb_int len = RSTRING_LEN(s);
    if ((((off < 0) || (off > (mrb_int)n)) || (len > ((mrb_int)n - off))))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "out of range");
    memcpy((m + off), RSTRING_PTR(s), (size_t)len);
    return mrb_int_value(mrb, len);
}
static mrb_value shm_unlink(mrb_state *mrb, mrb_value self) {
    (void)self;
    return unlink_kind(mrb, IPC_SHM);
}

// ---- MessageQueue ----
static mrb_value mq_init(mrb_state *mrb, mrb_value self) {
    const char *name;
    mrb_int maxmsg = 0, msgsize = 0;
    mrb_value f = mrb_nil_value();
    mrb_get_args(mrb, "z|iio", (&name), (&maxmsg), (&msgsize), (&f));
    const uint32_t mm = u32_of(mrb, maxmsg, "maxmsg");
    const uint32_t ms = u32_of(mrb, msgsize, "msgsize");
    const int h =
        ipc_mq_open(rb_ipc_owner(), name, flags_or(mrb, f, IPC_CREAT), mm, ms);
    ck(mrb, "MessageQueue.open", h);
    bind(mrb, self, h, (&mq_type));
    return self;
}
static mrb_value mq_send(mrb_state *mrb, mrb_value self) {
    mrb_value s, t = mrb_nil_value();
    mrb_int prio = 0;
    mrb_get_args(mrb, "S|io", (&s), (&prio), (&t));
    if (((prio < 0) || (prio >= (mrb_int)IPC_MQ_PRIO_MAX)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "priority must be 0..31");
    const int rc = ipc_mq_send(hnd(mrb, self, (&mq_type)), RSTRING_PTR(s),
                               (uint32_t)RSTRING_LEN(s), (unsigned)prio,
                               tmo(mrb, t), stop);
    return mrb_bool_value(waited(mrb, "MessageQueue#send", rc));
}
static mrb_value mq_receive(mrb_state *mrb, mrb_value self) {
    mrb_value t = mrb_nil_value();
    mrb_get_args(mrb, "|o", (&t));
    const int h = hnd(mrb, self, (&mq_type));
    ipc_mq_attr_t a;
    ck(mrb, "MessageQueue#receive", ipc_mq_getattr(h, (&a)));
    mrb_value s = mrb_str_new(mrb, NULL, (mrb_int)a.msgsize);
    unsigned prio = 0;
    const int rc = ipc_mq_receive(h, RSTRING_PTR(s), a.msgsize, (&prio),
                                  tmo(mrb, t), stop);
    if ((!waited(mrb, "MessageQueue#receive", rc)))
        return mrb_nil_value();
    mrb_str_resize(mrb, s, (mrb_int)rc);
    mrb_value r = mrb_ary_new_capa(mrb, 2);
    mrb_ary_push(mrb, r, s);
    mrb_ary_push(mrb, r, mrb_fixnum_value((mrb_int)prio));
    return r;
}
static void hset(mrb_state *mrb, mrb_value h, const char *k, mrb_value v) {
    mrb_hash_set(mrb, h, mrb_symbol_value(mrb_intern_cstr(mrb, k)), v);
}
static mrb_value mq_attr(mrb_state *mrb, mrb_value self) {
    ipc_mq_attr_t a;
    ck(mrb, "MessageQueue#attr",
       ipc_mq_getattr(hnd(mrb, self, (&mq_type)), (&a)));
    mrb_value h = mrb_hash_new(mrb);
    hset(mrb, h, "maxmsg", mrb_fixnum_value((mrb_int)a.maxmsg));
    hset(mrb, h, "msgsize", mrb_fixnum_value((mrb_int)a.msgsize));
    hset(mrb, h, "curmsgs", mrb_fixnum_value((mrb_int)a.curmsgs));
    return h;
}
static mrb_value mq_unlink(mrb_state *mrb, mrb_value self) {
    (void)self;
    return unlink_kind(mrb, IPC_MQ);
}

// ---- Semaphore ----
static mrb_value sem_init(mrb_state *mrb, mrb_value self) {
    mrb_value nm = mrb_nil_value(), f = mrb_nil_value();
    mrb_int value = 0;
    mrb_get_args(mrb, "|oio", (&nm), (&value), (&f));
    const uint32_t v = u32_of(mrb, value, "value");
    const char *name =
        ((mrb_nil_p(nm) ? NULL : mrb_string_value_cstr(mrb, (&nm))));
    const int h =
        ipc_sem_open(rb_ipc_owner(), name, flags_or(mrb, f, IPC_CREAT), v);
    ck(mrb, "Semaphore.open", h);
    bind(mrb, self, h, (&sem_type));
    return self;
}
static mrb_value sem_wait(mrb_state *mrb, mrb_value self) {
    mrb_value t = mrb_nil_value();
    mrb_get_args(mrb, "|o", (&t));
    return mrb_bool_value(
        waited(mrb, "Semaphore#wait",
               ipc_sem_wait(hnd(mrb, self, (&sem_type)), tmo(mrb, t), stop)));
}
static mrb_value sem_post(mrb_state *mrb, mrb_value self) {
    ck(mrb, "Semaphore#post", ipc_sem_post(hnd(mrb, self, (&sem_type))));
    return mrb_nil_value();
}
static mrb_value sem_value(mrb_state *mrb, mrb_value self) {
    const int v = ipc_sem_getvalue(hnd(mrb, self, (&sem_type)));
    ck(mrb, "Semaphore#value", v);
    return mrb_fixnum_value(v);
}
static mrb_value sem_unlink(mrb_state *mrb, mrb_value self) {
    (void)self;
    return unlink_kind(mrb, IPC_SEM);
}

// ---- Mutex ----
static mrb_value mtx_init(mrb_state *mrb, mrb_value self) {
    mrb_value nm = mrb_nil_value(), f = mrb_nil_value();
    mrb_get_args(mrb, "|oo", (&nm), (&f));
    const char *name =
        ((mrb_nil_p(nm) ? NULL : mrb_string_value_cstr(mrb, (&nm))));
    const int h =
        ipc_mutex_open(rb_ipc_owner(), name, flags_or(mrb, f, IPC_CREAT));
    ck(mrb, "Mutex.open", h);
    bind(mrb, self, h, (&mtx_type));
    return self;
}
static mrb_value mtx_lock(mrb_state *mrb, mrb_value self) {
    mrb_value t = mrb_nil_value();
    mrb_get_args(mrb, "|o", (&t));
    return mrb_bool_value(waited(
        mrb, "Mutex#lock",
        ipc_mutex_lock(hnd(mrb, self, (&mtx_type)), tmo(mrb, t), stop)));
}
static mrb_value mtx_unlock(mrb_state *mrb, mrb_value self) {
    ck(mrb, "Mutex#unlock", ipc_mutex_unlock(hnd(mrb, self, (&mtx_type))));
    return mrb_nil_value();
}
static mrb_value mtx_unlink(mrb_state *mrb, mrb_value self) {
    (void)self;
    return unlink_kind(mrb, IPC_MUTEX);
}

static mrb_value sync_body(mrb_state *mrb, mrb_value blk) {
    return mrb_yield_argv(mrb, blk, 0, NULL);
}
static mrb_value sync_ensure(mrb_state *mrb, mrb_value self) {
    (void)ipc_mutex_unlock(hnd(mrb, self, (&mtx_type)));
    return mrb_nil_value();
}
// 取ってブロックを走らせ、例外でも返す
static mrb_value mtx_synchronize(mrb_state *mrb, mrb_value self) {
    mrb_value blk = mrb_nil_value();
    mrb_get_args(mrb, "&!", (&blk));
    const int rc =
        ipc_mutex_lock(hnd(mrb, self, (&mtx_type)), IPC_WAIT_FOREVER, stop);
    if ((rc == -SGX_ECANCELED))
        return mrb_nil_value();
    ck(mrb, "Mutex#synchronize", rc);
    return mrb_ensure(mrb, sync_body, blk, sync_ensure, self);
}
// X.open(...) は X.new(...) と同じ
static mrb_value cls_open(mrb_state *mrb, mrb_value self) {
    const mrb_value *argv;
    mrb_int argc;
    mrb_get_args(mrb, "*", (&argv), (&argc));
    return mrb_obj_new(mrb, mrb_class_ptr(self), argc, argv);
}

// ---- IPC ----
static mrb_value ipc_list_m(mrb_state *mrb, mrb_value self) {
    (void)self;
    ipc_info_t *in = mrb_malloc(mrb, (sizeof(ipc_info_t) * IPC_NAMES));
    const int n = ipc_list(in, IPC_NAMES);
    static const char *const kinds[] = {"", "shm", "mq", "sem", "mutex"};
    mrb_value r = mrb_ary_new(mrb);
    for (int i = 0; ((i < n) && (i < IPC_NAMES)); (i++)) {
        mrb_value h = mrb_hash_new(mrb);
        hset(mrb, h, "kind",
             mrb_symbol_value(mrb_intern_cstr(mrb, kinds[(in[i].kind % 5u)])));
        hset(mrb, h, "name", mrb_str_new_cstr(mrb, in[i].name));
        hset(mrb, h, "refs", mrb_fixnum_value(in[i].refs));
        hset(mrb, h, "unlinked", mrb_bool_value(in[i].unlinked));
        hset(mrb, h, "size", mrb_int_value(mrb, (mrb_int)in[i].size));
        hset(mrb, h, "maxmsg", mrb_fixnum_value((mrb_int)in[i].maxmsg));
        hset(mrb, h, "curmsgs", mrb_fixnum_value((mrb_int)in[i].curmsgs));
        hset(mrb, h, "value", mrb_fixnum_value(in[i].value));
        mrb_ary_push(mrb, r, h);
    }
    mrb_free(mrb, in);
    return r;
}
static mrb_value ipc_unlink_m(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *name;
    mrb_int kind = 0;
    mrb_get_args(mrb, "z|i", (&name), (&kind));
    const int rc = ipc_unlink((int)kind, name);
    if ((rc == -SGX_ENOENT))
        return mrb_false_value();
    ck(mrb, "IPC.unlink", rc);
    return mrb_true_value();
}

static struct RClass *def(mrb_state *mrb, struct RClass *machine,
                          const char *name, mrb_func_t init, mrb_aspec spec,
                          mrb_func_t unl) {
    struct RClass *c = mrb_define_class_under(mrb, machine, name,
                                              mrb->object_class);
    MRB_SET_INSTANCE_TT(c, MRB_TT_DATA);
    mrb_define_method(mrb, c, "initialize", init, spec);
    mrb_define_method(mrb, c, "close", do_close, MRB_ARGS_NONE());
    mrb_define_method(mrb, c, "closed?", do_closed, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "unlink", unl, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, c, "open", cls_open, MRB_ARGS_ANY());
    return c;
}

bool rbipc_mrb_init(mrb_state *mrb) {
    struct RClass *machine = mrb_class_get(mrb, "Machine");
    struct RClass *ipc = mrb_define_module_under(mrb, machine, "IPC");
    mrb_define_const(mrb, ipc, "SHM", mrb_fixnum_value(IPC_SHM));
    mrb_define_const(mrb, ipc, "MQ", mrb_fixnum_value(IPC_MQ));
    mrb_define_const(mrb, ipc, "SEM", mrb_fixnum_value(IPC_SEM));
    mrb_define_const(mrb, ipc, "MUTEX", mrb_fixnum_value(IPC_MUTEX));
    mrb_define_const(mrb, ipc, "CREAT", mrb_fixnum_value(IPC_CREAT));
    mrb_define_const(mrb, ipc, "EXCL", mrb_fixnum_value(IPC_EXCL));
    mrb_define_module_function(mrb, ipc, "list", ipc_list_m, MRB_ARGS_NONE());
    mrb_define_module_function(mrb, ipc, "unlink", ipc_unlink_m,
                               MRB_ARGS_ARG(1, 1));

    struct RClass *c = def(mrb, machine, "SharedMemory", shm_init,
                           MRB_ARGS_ARG(1, 2), shm_unlink);
    mrb_define_method(mrb, c, "size", shm_size, MRB_ARGS_NONE());
    mrb_define_method(mrb, c, "address", shm_address, MRB_ARGS_NONE());
    mrb_define_method(mrb, c, "read", shm_read, MRB_ARGS_OPT(2));
    mrb_define_method(mrb, c, "write", shm_write, MRB_ARGS_REQ(2));

    c = def(mrb, machine, "MessageQueue", mq_init, MRB_ARGS_ARG(1, 3),
            mq_unlink);
    mrb_define_method(mrb, c, "send", mq_send, MRB_ARGS_ARG(1, 2));
    mrb_define_method(mrb, c, "receive", mq_receive, MRB_ARGS_OPT(1));
    mrb_define_method(mrb, c, "attr", mq_attr, MRB_ARGS_NONE());

    c = def(mrb, machine, "Semaphore", sem_init, MRB_ARGS_OPT(3), sem_unlink);
    mrb_define_method(mrb, c, "wait", sem_wait, MRB_ARGS_OPT(1));
    mrb_define_method(mrb, c, "post", sem_post, MRB_ARGS_NONE());
    mrb_define_method(mrb, c, "value", sem_value, MRB_ARGS_NONE());

    c = def(mrb, machine, "Mutex", mtx_init, MRB_ARGS_OPT(2), mtx_unlink);
    mrb_define_method(mrb, c, "lock", mtx_lock, MRB_ARGS_OPT(1));
    mrb_define_method(mrb, c, "unlock", mtx_unlock, MRB_ARGS_NONE());
    mrb_define_method(mrb, c, "synchronize", mtx_synchronize,
                      MRB_ARGS_BLOCK());
    return true;
}
