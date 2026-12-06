// MicroPython の socket モジュール（2026-10-30、sgnano）。TCP と TLS 1.2。
// 使い方: socket.tcp(host, port, timeout=5000) / socket.tls(host, port, verify=False, ca=None, timeout=10000)
// 返った Socket の send / recv / close / closed / available / peer。
#include "py/runtime.h"
#include "py/obj.h"
#include "py/objtuple.h"
#include "py/misc.h"
#include "sgnano_py.h"
#include <string.h>

typedef struct {
    mp_obj_base_t base;
    sgnano_py_socket_t *s;
} py_socket_obj_t;

static void socket_close_self(py_socket_obj_t *o) {
    if (o->s) {
        sgnano_py_sock_close(o->s);
        o->s = NULL;
    }
}

static mp_obj_t socket_close(mp_obj_t self_in) {
    socket_close_self(MP_OBJ_TO_PTR(self_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(socket_close_obj, socket_close);

static mp_obj_t socket_send(mp_obj_t self_in, mp_obj_t data) {
    py_socket_obj_t *o = MP_OBJ_TO_PTR(self_in);
    size_t n = 0;
    const char *p = mp_obj_str_get_data(data, (&n));
    const int w = sgnano_py_sock_write(o->s, p, (uint32_t)n, 10000u);
    if ((w < 0))
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          sgnano_py_sock_error(o->s));
    return mp_obj_new_int(w);
}
static MP_DEFINE_CONST_FUN_OBJ_2(socket_send_obj, socket_send);

static mp_obj_t socket_recv(size_t n_args, const mp_obj_t *args) {
    py_socket_obj_t *o = MP_OBJ_TO_PTR(args[0]);
    const int n = mp_obj_get_int(args[1]);
    const int timeout = (((n_args > 2) ? mp_obj_get_int(args[2]) : 10000));
    if ((n <= 0))
        return mp_obj_new_bytes((const byte *)"", 0);
    byte *buf = m_malloc((size_t)n);
    const int r = sgnano_py_sock_read(o->s, buf, (uint32_t)n,
                                      ((timeout < 0) ? 0u : (uint32_t)timeout));
    if ((r < 0)) {
        m_free(buf);
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          sgnano_py_sock_error(o->s));
    }
    if ((r == 0)) {
        m_free(buf);
        return mp_const_none;
    }
    mp_obj_t v = mp_obj_new_bytes(buf, (size_t)r);
    m_free(buf);
    return v;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(socket_recv_obj, 2, 3, socket_recv);

static mp_obj_t socket_closed(mp_obj_t self_in) {
    py_socket_obj_t *o = MP_OBJ_TO_PTR(self_in);
    return mp_obj_new_bool(sgnano_py_sock_closed(o->s));
}
static MP_DEFINE_CONST_FUN_OBJ_1(socket_closed_obj, socket_closed);

static mp_obj_t socket_available(mp_obj_t self_in) {
    py_socket_obj_t *o = MP_OBJ_TO_PTR(self_in);
    return mp_obj_new_int_from_uint(sgnano_py_sock_available(o->s));
}
static MP_DEFINE_CONST_FUN_OBJ_1(socket_available_obj, socket_available);

static mp_obj_t socket_peer(mp_obj_t self_in) {
    py_socket_obj_t *o = MP_OBJ_TO_PTR(self_in);
    char ip[32];
    uint16_t port = 0;
    if ((!sgnano_py_sock_peer(o->s, ip, sizeof ip, (&port))))
        return mp_const_none;
    mp_obj_t a[2] = {mp_obj_new_str(ip, strlen(ip)), mp_obj_new_int(port)};
    return mp_obj_new_tuple(2, a);
}
static MP_DEFINE_CONST_FUN_OBJ_1(socket_peer_obj, socket_peer);

static mp_obj_t socket_del(mp_obj_t self_in) {
    socket_close_self(MP_OBJ_TO_PTR(self_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(socket_del_obj, socket_del);

static const mp_rom_map_elem_t socket_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR_send), MP_ROM_PTR((&socket_send_obj))},
    {MP_ROM_QSTR(MP_QSTR_recv), MP_ROM_PTR((&socket_recv_obj))},
    {MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR((&socket_close_obj))},
    {MP_ROM_QSTR(MP_QSTR_closed), MP_ROM_PTR((&socket_closed_obj))},
    {MP_ROM_QSTR(MP_QSTR_available), MP_ROM_PTR((&socket_available_obj))},
    {MP_ROM_QSTR(MP_QSTR_peer), MP_ROM_PTR((&socket_peer_obj))},
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR((&socket_del_obj))},
};
static MP_DEFINE_CONST_DICT(socket_locals_dict, socket_locals_dict_table);

static MP_DEFINE_CONST_OBJ_TYPE(py_socket_type, MP_QSTR_Socket,
                                MP_TYPE_FLAG_NONE, locals_dict,
                                &socket_locals_dict);

static mp_obj_t make_socket(const char *host, int port, bool tls, bool verify,
                            const char *ca, int timeout_ms) {
    sgnano_py_socket_t *s =
        sgnano_py_sock_open(host, (uint16_t)port, tls, verify, ca,
                            ((timeout_ms < 0) ? 0u : (uint32_t)timeout_ms));
    if ((!s))
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          sgnano_py_sock_error(NULL));
    py_socket_obj_t *o =
        mp_obj_malloc_with_finaliser(py_socket_obj_t, (&py_socket_type));
    o->s = s;
    return MP_OBJ_FROM_PTR(o);
}

static mp_obj_t socket_tcp(size_t n_args, const mp_obj_t *args) {
    const char *host = mp_obj_str_get_str(args[0]);
    const int port = mp_obj_get_int(args[1]);
    const int timeout = (((n_args > 2) ? mp_obj_get_int(args[2]) : 5000));
    return make_socket(host, port, false, false, NULL, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(socket_tcp_obj, 2, 3, socket_tcp);

static mp_obj_t socket_tls(size_t n_args, const mp_obj_t *args) {
    const char *host = mp_obj_str_get_str(args[0]);
    const int port = mp_obj_get_int(args[1]);
    const bool verify = (((n_args > 2) && mp_obj_is_true(args[2])));
    const char *ca = ((((n_args > 3) && (args[3] != mp_const_none))
                           ? mp_obj_str_get_str(args[3])
                           : NULL));
    const int timeout = (((n_args > 4) ? mp_obj_get_int(args[4]) : 10000));
    return make_socket(host, port, true, verify, ca, timeout);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(socket_tls_obj, 2, 5, socket_tls);

static const mp_rom_map_elem_t socket_module_globals_table[] = {
    {MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_socket)},
    {MP_ROM_QSTR(MP_QSTR_tcp), MP_ROM_PTR((&socket_tcp_obj))},
    {MP_ROM_QSTR(MP_QSTR_tls), MP_ROM_PTR((&socket_tls_obj))},
    {MP_ROM_QSTR(MP_QSTR_Socket), MP_ROM_PTR((&py_socket_type))},
    {MP_ROM_QSTR(MP_QSTR_AF_INET), MP_ROM_INT(2)},
    {MP_ROM_QSTR(MP_QSTR_SOCK_STREAM), MP_ROM_INT(1)},
};
static MP_DEFINE_CONST_DICT(socket_module_globals, socket_module_globals_table);

const mp_obj_module_t mp_module_socket = {
    .base = {(&mp_type_module)},
    .globals = (mp_obj_dict_t *)(&socket_module_globals),
};

MP_REGISTER_MODULE(MP_QSTR_socket, mp_module_socket);
