// MicroPython の POSIX IPC（2026-12-12、α4。src/ipc/ipc.h。Ruby・SG BASIC・SGX
// ABI 5.42 と同じ層）
//   machine.SharedMemory(name, size=0, flags=None)  # flags 省略: size > 0
// なら CREAT
//     .size() .address() .read(off=0, n=None) -> bytes .write(off, data)
// .close()
//   machine.MessageQueue(name, maxmsg=0, msgsize=0, flags=None)  # flags 省略:
// CREAT
//     .send(data, prio=0, timeout=None) -> bool  .receive(timeout=None) ->
// (bytes, prio) / None
//     .attr() -> dict
//   machine.Semaphore(name=None, value=0, flags=None)  .wait(timeout=None) ->
// bool .post() .value()
//   machine.Mutex(name=None, flags=None)  .lock(timeout=None) -> bool
// .unlock()  with m: ...
//   machine.IPC.list() / machine.IPC.unlink(name, kind=0)、定数 SHM MQ SEM
// MUTEX CREAT EXCL
//   どの型にも .unlink(name)（staticmethod）
// timeout は秒（None = いつまでも、0 = 待たない）。ESC で待ちが止まる。誤りは
// OSError。
// 口は Python が終わると閉じる（ipc_close_owner）。
#include "ipc/ipc.h"
#include "py/objstr.h"
#include "py/runtime.h"
#include "sgnano_py.h"
#include "sgx_api.h"
#include <string.h>

typedef struct {
    mp_obj_base_t base;
    int h;
} ipc_obj_t;

static bool stop(void) {
    return sgnano_py_stop_requested();
}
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
static void ck(const char *what, int rc) {
    if ((rc < 0))
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s: %s"), what,
                          why(rc));
}
static int hnd(mp_obj_t self) {
    const ipc_obj_t *o = MP_OBJ_TO_PTR(self);
    if ((o->h <= 0))
        mp_raise_msg((&mp_type_OSError), MP_ERROR_TEXT("IPC: closed"));
    return o->h;
}
// 0〜0xFFFFFFFF の数。mp_int_t は 64 ビットなので、そのまま uint32_t に切ると
// 2**32 + 16 が 16 として通る（意地悪な試し、2026-12-12）
static uint32_t u32_arg(mp_obj_t v, const char *what) {
    const mp_int_t x = mp_obj_get_int(v);
    if (((x < 0) || (x > (mp_int_t)0xFFFFFFFFu)))
        mp_raise_msg_varg((&mp_type_ValueError),
                          MP_ERROR_TEXT("%s out of range"), what);
    return (uint32_t)x;
}
static uint32_t flags_or(size_t n, const mp_obj_t *a, size_t i, uint32_t def) {
    if (((n <= i) || (a[i] == mp_const_none)))
        return def;
    return u32_arg(a[i], "flags");
}
static uint32_t tmo(mp_obj_t v) {
    if ((v == mp_const_none))
        return IPC_WAIT_FOREVER;
    const mp_float_t s = mp_obj_get_float(v);
    if ((!(s > 0))) // NaN も待たない（NaN を整数に直すのは未定義）
        return 0;
    if ((s >= 4000))
        return ((IPC_WAIT_FOREVER - 1u));
    return (uint32_t)((s * 1000000));
}
static bool waited(const char *what, int rc) {
    if (((rc == -SGX_ETIMEDOUT) || (rc == -SGX_ECANCELED)))
        return false;
    ck(what, rc);
    return true;
}
static mp_obj_t new_obj(const mp_obj_type_t *t, int h) {
    ipc_obj_t *o = mp_obj_malloc(ipc_obj_t, t);
    o->h = h;
    return MP_OBJ_FROM_PTR(o);
}
static const char *opt_name(size_t n, const mp_obj_t *a, size_t i) {
    return ((((n > i) && (a[i] != mp_const_none)) ? mp_obj_str_get_str(a[i])
                                                 : NULL));
}

static mp_obj_t m_close(mp_obj_t self) {
    ipc_obj_t *o = MP_OBJ_TO_PTR(self);
    if ((o->h > 0))
        (void)ipc_close(o->h);
    o->h = 0;
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_close_obj, m_close);
static mp_obj_t unlink_kind(int kind, mp_obj_t name) {
    const int rc = ipc_unlink(kind, mp_obj_str_get_str(name));
    if ((rc == -SGX_ENOENT))
        return mp_const_false;
    ck("IPC.unlink", rc);
    return mp_const_true;
}

// ---- SharedMemory ----
static mp_obj_t shm_make(const mp_obj_type_t *t, size_t n, size_t nk,
                         const mp_obj_t *a) {
    mp_arg_check_num(n, nk, 1, 3, false);
    const uint32_t size = (((n > 1) ? u32_arg(a[1], "size") : 0u));
    const uint32_t fl = flags_or(n, a, 2, ((size > 0u) ? IPC_CREAT : 0u));
    const int h =
        ipc_shm_open(py_ipc_owner(), mp_obj_str_get_str(a[0]), fl, size);
    ck("SharedMemory", h);
    return new_obj(t, h);
}
static uint8_t *shm_mem(mp_obj_t self, uint32_t *size) {
    uint8_t *m = ipc_shm_addr(hnd(self), size);
    if ((!m))
        mp_raise_msg((&mp_type_OSError), MP_ERROR_TEXT("IPC: closed"));
    return m;
}
static mp_obj_t shm_size(mp_obj_t self) {
    uint32_t n = 0;
    (void)shm_mem(self, (&n));
    return mp_obj_new_int_from_uint(n);
}
static MP_DEFINE_CONST_FUN_OBJ_1(shm_size_obj, shm_size);
static mp_obj_t shm_address(mp_obj_t self) {
    uint32_t n = 0;
    return mp_obj_new_int_from_uint((mp_uint_t)(uintptr_t)shm_mem(self, (&n)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(shm_address_obj, shm_address);
static mp_obj_t shm_read(size_t n_args, const mp_obj_t *a) {
    uint32_t n = 0;
    const uint8_t *m = shm_mem(a[0], (&n));
    const mp_int_t off = (((n_args > 1) ? mp_obj_get_int(a[1]) : 0));
    // mp_int_t は 64 ビット（REPR_D）。32 ビットに切ってから比べると 2**32 + 5
    // が 5 として通る
    if (((off < 0) || (off > (mp_int_t)n)))
        mp_raise_ValueError(MP_ERROR_TEXT("offset out of range"));
    mp_int_t len = (((mp_int_t)n - off));
    if (((n_args > 2) && (a[2] != mp_const_none)))
        len = mp_obj_get_int(a[2]);
    if (((len < 0) || (len > ((mp_int_t)n - off))))
        mp_raise_ValueError(MP_ERROR_TEXT("length out of range"));
    return mp_obj_new_bytes((m + off), (size_t)len);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(shm_read_obj, 1, 3, shm_read);
static mp_obj_t shm_write(mp_obj_t self, mp_obj_t off_in, mp_obj_t data) {
    uint32_t n = 0;
    uint8_t *m = shm_mem(self, (&n));
    mp_buffer_info_t b;
    mp_get_buffer_raise(data, (&b), MP_BUFFER_READ);
    const mp_int_t off = mp_obj_get_int(off_in);
    if ((((off < 0) || (off > (mp_int_t)n)) ||
         (b.len > (size_t)((mp_int_t)n - off))))
        mp_raise_ValueError(MP_ERROR_TEXT("out of range"));
    memcpy((m + off), b.buf, b.len);
    return mp_obj_new_int_from_uint(b.len);
}
static MP_DEFINE_CONST_FUN_OBJ_3(shm_write_obj, shm_write);
static mp_obj_t shm_unlink(mp_obj_t name) {
    return unlink_kind(IPC_SHM, name);
}
static MP_DEFINE_CONST_FUN_OBJ_1(shm_unlink_fun, shm_unlink);
static MP_DEFINE_CONST_STATICMETHOD_OBJ(shm_unlink_obj,
                                        MP_ROM_PTR((&shm_unlink_fun)));
static const mp_rom_map_elem_t shm_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_size), MP_ROM_PTR((&shm_size_obj))},
    {MP_ROM_QSTR(MP_QSTR_address), MP_ROM_PTR((&shm_address_obj))},
    {MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR((&shm_read_obj))},
    {MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR((&shm_write_obj))},
    {MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR((&m_close_obj))},
    {MP_ROM_QSTR(MP_QSTR_unlink), MP_ROM_PTR((&shm_unlink_obj))},
};
static MP_DEFINE_CONST_DICT(shm_locals, shm_locals_table);
MP_DEFINE_CONST_OBJ_TYPE(machine_shm_type, MP_QSTR_SharedMemory,
                         MP_TYPE_FLAG_NONE, make_new, shm_make, locals_dict,
                         (&shm_locals));

// ---- MessageQueue ----
static mp_obj_t mq_make(const mp_obj_type_t *t, size_t n, size_t nk,
                        const mp_obj_t *a) {
    mp_arg_check_num(n, nk, 1, 4, false);
    const uint32_t maxmsg = (((n > 1) ? u32_arg(a[1], "maxmsg") : 0u));
    const uint32_t msgsize = (((n > 2) ? u32_arg(a[2], "msgsize") : 0u));
    const int h = ipc_mq_open(py_ipc_owner(), mp_obj_str_get_str(a[0]),
                              flags_or(n, a, 3, IPC_CREAT), maxmsg, msgsize);
    ck("MessageQueue", h);
    return new_obj(t, h);
}
static mp_obj_t mq_send(size_t n, const mp_obj_t *a) {
    mp_buffer_info_t b;
    mp_get_buffer_raise(a[1], (&b), MP_BUFFER_READ);
    const mp_int_t prio = (((n > 2) ? mp_obj_get_int(a[2]) : 0));
    if (((prio < 0) || (prio >= (mp_int_t)IPC_MQ_PRIO_MAX)))
        mp_raise_ValueError(MP_ERROR_TEXT("priority must be 0..31"));
    const int rc = ipc_mq_send(hnd(a[0]), b.buf, (uint32_t)b.len,
                               (unsigned)prio,
                               tmo(((n > 3) ? a[3] : mp_const_none)), stop);
    return mp_obj_new_bool(waited("MessageQueue.send", rc));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(mq_send_obj, 2, 4, mq_send);
static mp_obj_t mq_receive(size_t n, const mp_obj_t *a) {
    const int h = hnd(a[0]);
    ipc_mq_attr_t at;
    ck("MessageQueue.receive", ipc_mq_getattr(h, (&at)));
    vstr_t v;
    vstr_init_len((&v), at.msgsize);
    unsigned prio = 0;
    const int rc = ipc_mq_receive(h, v.buf, at.msgsize, (&prio),
                                  tmo(((n > 1) ? a[1] : mp_const_none)), stop);
    if ((!waited("MessageQueue.receive", rc))) {
        vstr_clear((&v));
        return mp_const_none;
    }
    v.len = (size_t)rc;
    mp_obj_t t[2] = {mp_obj_new_bytes_from_vstr((&v)),
                     MP_OBJ_NEW_SMALL_INT((mp_int_t)prio)};
    return mp_obj_new_tuple(2, t);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(mq_receive_obj, 1, 2, mq_receive);
static mp_obj_t mq_attr(mp_obj_t self) {
    ipc_mq_attr_t at;
    ck("MessageQueue.attr", ipc_mq_getattr(hnd(self), (&at)));
    mp_obj_t d = mp_obj_new_dict(3);
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_maxmsg),
                      mp_obj_new_int_from_uint(at.maxmsg));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_msgsize),
                      mp_obj_new_int_from_uint(at.msgsize));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_curmsgs),
                      mp_obj_new_int_from_uint(at.curmsgs));
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_1(mq_attr_obj, mq_attr);
static mp_obj_t mq_unlink(mp_obj_t name) {
    return unlink_kind(IPC_MQ, name);
}
static MP_DEFINE_CONST_FUN_OBJ_1(mq_unlink_fun, mq_unlink);
static MP_DEFINE_CONST_STATICMETHOD_OBJ(mq_unlink_obj,
                                        MP_ROM_PTR((&mq_unlink_fun)));
static const mp_rom_map_elem_t mq_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_send), MP_ROM_PTR((&mq_send_obj))},
    {MP_ROM_QSTR(MP_QSTR_receive), MP_ROM_PTR((&mq_receive_obj))},
    {MP_ROM_QSTR(MP_QSTR_attr), MP_ROM_PTR((&mq_attr_obj))},
    {MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR((&m_close_obj))},
    {MP_ROM_QSTR(MP_QSTR_unlink), MP_ROM_PTR((&mq_unlink_obj))},
};
static MP_DEFINE_CONST_DICT(mq_locals, mq_locals_table);
MP_DEFINE_CONST_OBJ_TYPE(machine_mq_type, MP_QSTR_MessageQueue,
                         MP_TYPE_FLAG_NONE, make_new, mq_make, locals_dict,
                         (&mq_locals));

// ---- Semaphore ----
static mp_obj_t sem_make(const mp_obj_type_t *t, size_t n, size_t nk,
                         const mp_obj_t *a) {
    mp_arg_check_num(n, nk, 0, 3, false);
    const uint32_t v = (((n > 1) ? u32_arg(a[1], "value") : 0u));
    const int h = ipc_sem_open(py_ipc_owner(), opt_name(n, a, 0),
                               flags_or(n, a, 2, IPC_CREAT), v);
    ck("Semaphore", h);
    return new_obj(t, h);
}
static mp_obj_t sem_wait(size_t n, const mp_obj_t *a) {
    return mp_obj_new_bool(
        waited("Semaphore.wait",
               ipc_sem_wait(hnd(a[0]), tmo(((n > 1) ? a[1] : mp_const_none)),
                            stop)));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(sem_wait_obj, 1, 2, sem_wait);
static mp_obj_t sem_post(mp_obj_t self) {
    ck("Semaphore.post", ipc_sem_post(hnd(self)));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(sem_post_obj, sem_post);
static mp_obj_t sem_value(mp_obj_t self) {
    const int v = ipc_sem_getvalue(hnd(self));
    ck("Semaphore.value", v);
    return MP_OBJ_NEW_SMALL_INT(v);
}
static MP_DEFINE_CONST_FUN_OBJ_1(sem_value_obj, sem_value);
static mp_obj_t sem_unlink(mp_obj_t name) {
    return unlink_kind(IPC_SEM, name);
}
static MP_DEFINE_CONST_FUN_OBJ_1(sem_unlink_fun, sem_unlink);
static MP_DEFINE_CONST_STATICMETHOD_OBJ(sem_unlink_obj,
                                        MP_ROM_PTR((&sem_unlink_fun)));
static const mp_rom_map_elem_t sem_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_wait), MP_ROM_PTR((&sem_wait_obj))},
    {MP_ROM_QSTR(MP_QSTR_post), MP_ROM_PTR((&sem_post_obj))},
    {MP_ROM_QSTR(MP_QSTR_value), MP_ROM_PTR((&sem_value_obj))},
    {MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR((&m_close_obj))},
    {MP_ROM_QSTR(MP_QSTR_unlink), MP_ROM_PTR((&sem_unlink_obj))},
};
static MP_DEFINE_CONST_DICT(sem_locals, sem_locals_table);
MP_DEFINE_CONST_OBJ_TYPE(machine_sem_type, MP_QSTR_Semaphore,
                         MP_TYPE_FLAG_NONE, make_new, sem_make, locals_dict,
                         (&sem_locals));

// ---- Mutex ----
static mp_obj_t mtx_make(const mp_obj_type_t *t, size_t n, size_t nk,
                         const mp_obj_t *a) {
    mp_arg_check_num(n, nk, 0, 2, false);
    const int h = ipc_mutex_open(py_ipc_owner(), opt_name(n, a, 0),
                                 flags_or(n, a, 1, IPC_CREAT));
    ck("Mutex", h);
    return new_obj(t, h);
}
static mp_obj_t mtx_lock(size_t n, const mp_obj_t *a) {
    return mp_obj_new_bool(waited(
        "Mutex.lock",
        ipc_mutex_lock(hnd(a[0]), tmo(((n > 1) ? a[1] : mp_const_none)),
                       stop)));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(mtx_lock_obj, 1, 2, mtx_lock);
static mp_obj_t mtx_unlock(mp_obj_t self) {
    ck("Mutex.unlock", ipc_mutex_unlock(hnd(self)));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(mtx_unlock_obj, mtx_unlock);
static mp_obj_t mtx_enter(mp_obj_t self) {
    const int rc = ipc_mutex_lock(hnd(self), IPC_WAIT_FOREVER, stop);
    if ((rc == -SGX_ECANCELED))
        mp_raise_type((&mp_type_KeyboardInterrupt));
    ck("Mutex", rc);
    return self;
}
static MP_DEFINE_CONST_FUN_OBJ_1(mtx_enter_obj, mtx_enter);
static mp_obj_t mtx_exit(size_t n, const mp_obj_t *a) {
    (void)n;
    (void)ipc_mutex_unlock(hnd(a[0]));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(mtx_exit_obj, 4, 4, mtx_exit);
static mp_obj_t mtx_unlink(mp_obj_t name) {
    return unlink_kind(IPC_MUTEX, name);
}
static MP_DEFINE_CONST_FUN_OBJ_1(mtx_unlink_fun, mtx_unlink);
static MP_DEFINE_CONST_STATICMETHOD_OBJ(mtx_unlink_obj,
                                        MP_ROM_PTR((&mtx_unlink_fun)));
static const mp_rom_map_elem_t mtx_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_lock), MP_ROM_PTR((&mtx_lock_obj))},
    {MP_ROM_QSTR(MP_QSTR_unlock), MP_ROM_PTR((&mtx_unlock_obj))},
    {MP_ROM_QSTR(MP_QSTR___enter__), MP_ROM_PTR((&mtx_enter_obj))},
    {MP_ROM_QSTR(MP_QSTR___exit__), MP_ROM_PTR((&mtx_exit_obj))},
    {MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR((&m_close_obj))},
    {MP_ROM_QSTR(MP_QSTR_unlink), MP_ROM_PTR((&mtx_unlink_obj))},
};
static MP_DEFINE_CONST_DICT(mtx_locals, mtx_locals_table);
MP_DEFINE_CONST_OBJ_TYPE(machine_mutex_type, MP_QSTR_Mutex, MP_TYPE_FLAG_NONE,
                         make_new, mtx_make, locals_dict, (&mtx_locals));

// ---- machine.IPC（型ではなく 1 つのインスタンス。machine.Music と同じ理由）
// ----
static mp_obj_t ipc_list_m(mp_obj_t self) {
    (void)self;
    ipc_info_t *in = m_new(ipc_info_t, IPC_NAMES); // スタックに置かない
    const int n = ipc_list(in, IPC_NAMES);
    static const qstr kinds[] = {MP_QSTR_, MP_QSTR_shm, MP_QSTR_mq, MP_QSTR_sem,
                                 MP_QSTR_mutex};
    mp_obj_t r = mp_obj_new_list(0, NULL);
    for (int i = 0; ((i < n) && (i < IPC_NAMES)); (i++)) {
        mp_obj_t d = mp_obj_new_dict(8);
        mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_kind),
                          MP_OBJ_NEW_QSTR(kinds[(in[i].kind % 5u)]));
        mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_name),
                          mp_obj_new_str(in[i].name, strlen(in[i].name)));
        mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_refs),
                          MP_OBJ_NEW_SMALL_INT(in[i].refs));
        mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_unlinked),
                          mp_obj_new_bool(in[i].unlinked));
        mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_size),
                          mp_obj_new_int_from_uint(in[i].size));
        mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_maxmsg),
                          mp_obj_new_int_from_uint(in[i].maxmsg));
        mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_curmsgs),
                          mp_obj_new_int_from_uint(in[i].curmsgs));
        mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_value),
                          MP_OBJ_NEW_SMALL_INT(in[i].value));
        mp_obj_list_append(r, d);
    }
    m_del(ipc_info_t, in, IPC_NAMES);
    return r;
}
static MP_DEFINE_CONST_FUN_OBJ_1(ipc_list_obj, ipc_list_m);
static mp_obj_t ipc_unlink_m(size_t n, const mp_obj_t *a) {
    return unlink_kind(((n > 2) ? (int)mp_obj_get_int(a[2]) : 0), a[1]);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(ipc_unlink_obj, 2, 3, ipc_unlink_m);
static const mp_rom_map_elem_t ipc_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_list), MP_ROM_PTR((&ipc_list_obj))},
    {MP_ROM_QSTR(MP_QSTR_unlink), MP_ROM_PTR((&ipc_unlink_obj))},
    {MP_ROM_QSTR(MP_QSTR_SHM), MP_ROM_INT(IPC_SHM)},
    {MP_ROM_QSTR(MP_QSTR_MQ), MP_ROM_INT(IPC_MQ)},
    {MP_ROM_QSTR(MP_QSTR_SEM), MP_ROM_INT(IPC_SEM)},
    {MP_ROM_QSTR(MP_QSTR_MUTEX), MP_ROM_INT(IPC_MUTEX)},
    {MP_ROM_QSTR(MP_QSTR_CREAT), MP_ROM_INT(IPC_CREAT)},
    {MP_ROM_QSTR(MP_QSTR_EXCL), MP_ROM_INT(IPC_EXCL)},
};
static MP_DEFINE_CONST_DICT(ipc_locals, ipc_locals_table);
static MP_DEFINE_CONST_OBJ_TYPE(machine_ipc_ns_type, MP_QSTR_IPC,
                                MP_TYPE_FLAG_NONE, locals_dict, &ipc_locals);
const mp_obj_base_t machine_ipc_obj = {(&machine_ipc_ns_type)};
