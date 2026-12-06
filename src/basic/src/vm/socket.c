/*
 * socket.c - the built-in Socket class
 *
 * Socket wraps the TCP/TLS ABI.  Each BASIC object owns one native
 * connection, so several sockets can be open at the same time.  The target
 * sees only opaque handles; this file carries the per-object state (timeout,
 * last status, peer address and last error).
 */
#include "sgbasic/vm.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SOCKET_NAME "SOCKET"
#define SOCKET_MAX_CA (1024u * 1024u)
#define SOCKET_WAIT_FOREVER 0xFFFFFFFFu

typedef struct {
    void *handle;
    bool tls;
    int status;
    uint32_t timeout_ms;
    char error[160];
    char peer_ip[32];
    uint16_t peer_port;
} SocketState;

static bool name_is(const char *name, const char *want) {
    for (;;) {
        while (((*name) == '_'))
            name++;
        while (((*want) == '_'))
            want++;
        if (((!(*name)) || (!(*want))))
            return (((!(*name)) && (!(*want))));
        if ((toupper((unsigned char)(*name)) !=
             toupper((unsigned char)(*want))))
            return false;
        name++;
        want++;
    }
}

bool vm_is_socket(const VM *vm, int type_id) {
    if ((((!vm->code) || (type_id < 0)) || (type_id >= vm->code->ntypes)))
        return false;
    return (!strcmp(vm->code->types[type_id].name, SOCKET_NAME));
}

static SocketState *socket_state(SgObject *obj) {
    if ((!obj))
        return NULL;
    SocketState *st = obj->native;
    if ((!st)) {
        st = calloc(1, sizeof(*st));
        if ((!st))
            return NULL;
        st->timeout_ms = 10000;
        obj->native = st;
    }
    return st;
}

static void socket_error(SocketState *st, const char *msg) {
    if (st)
        snprintf(st->error, sizeof(st->error), "%s", (msg ? msg : ""));
}

static const char *target_error(VM *vm, void *handle) {
    SgTarget *t = vm->target;
    if ((t && t->sock_error)) {
        const char *e = t->sock_error(t->ctx, handle);
        if ((e && (*e)))
            return e;
    }
    return "socket error";
}

void vm_socket_native_free(VM *vm, SgObject *obj) {
    if (((!obj) || (!obj->native)))
        return;
    SocketState *st = obj->native;
    if (((st->handle && vm->target) && vm->target->sock_close))
        vm->target->sock_close(vm->target->ctx, st->handle);
    free(st);
    obj->native = NULL;
}

static void socket_close_handle(VM *vm, SocketState *st) {
    if ((!st))
        return;
    if (((st->handle && vm->target) && vm->target->sock_close))
        vm->target->sock_close(vm->target->ctx, st->handle);
    st->handle = NULL;
    st->tls = false;
}

static void socket_update_peer(VM *vm, SocketState *st) {
    SgTarget *t = vm->target;
    st->peer_ip[0] = 0;
    st->peer_port = 0;
    if ((((!st->handle) || (!t)) || (!t->sock_peer)))
        return;
    char ip[32];
    uint16_t port = 0;
    if (t->sock_peer(t->ctx, st->handle, ip, sizeof(ip), (&port))) {
        snprintf(st->peer_ip, sizeof(st->peer_ip), "%s", ip);
        st->peer_port = port;
    }
}

static bool socket_property_get(VM *vm, SgObject *obj, const char *name,
                                Value *out) {
    SocketState *st = socket_state(obj);
    if ((!st))
        return false;
    SgTarget *t = vm->target;
    if ((name_is(name, "CONNECTED") || name_is(name, "ISOPEN"))) {
        bool open =
            (((st->handle != NULL) && (((!t) || (!t->sock_closed)) ||
                                       (!t->sock_closed(t->ctx, st->handle)))));
        *out = value_int((open ? -1 : 0));
    } else if (name_is(name, "CLOSED")) {
        bool closed =
            (((st->handle == NULL) ||
              ((t && t->sock_closed) && t->sock_closed(t->ctx, st->handle))));
        *out = value_int((closed ? -1 : 0));
    } else if (name_is(name, "STATUS")) {
        *out = value_int(st->status);
    } else if (name_is(name, "ERROR")) {
        *out = value_str_cstr(st->error);
    } else if (name_is(name, "AVAILABLE")) {
        *out = value_num((((st->handle && t) && t->sock_available)
                              ? t->sock_available(t->ctx, st->handle)
                              : 0));
    } else if (name_is(name, "PEERIP")) {
        socket_update_peer(vm, st);
        *out = value_str_cstr(st->peer_ip);
    } else if (name_is(name, "PEERPORT")) {
        socket_update_peer(vm, st);
        *out = value_int(st->peer_port);
    } else if (name_is(name, "TLS")) {
        *out = value_int((st->tls ? -1 : 0));
    } else if (name_is(name, "TIMEOUT")) {
        *out = value_num(st->timeout_ms);
    } else {
        return false;
    }
    return true;
}

static const Value *arg_at(VM *vm, const CallSpec *spec, const ExecCtx *cx,
                           int index) {
    if ((((!spec) || (index < 0)) || (index >= spec->nargs)))
        return NULL;
    const CallArg *ca = (&vm->code->callargs[(spec->arg_start + index)]);
    if ((ca->kind == 1)) {
        const LValue *lv = (&vm->code->lvalues[ca->lv]);
        vm->arg_tmp = vm_lvalue_read(
            vm, lv,
            cx->base); /* not static: the sgnano firmware build keeps static data in scarce SRAM */
        return (&vm->arg_tmp);
    }
    return (&vm->regs[(cx->base + ca->reg)]);
}

static int32_t arg_int(VM *vm, const Value *args, int argc, int index,
                       int32_t def) {
    if (((index < 0) || (index >= argc)))
        return def;
    const Value *v = (&args[index]);
    if ((((v->type == VT_STRING) || (v->type == VT_OBJECT)) ||
         (v->type == VT_NULL)))
        vm_error(vm, ERR_TM);
    if ((v->type == VT_EMPTY))
        return 0;
    double d = trunc(v->num);
    if (((d < -2147483648.0) || (d > 2147483647.0)))
        vm_error(vm, ERR_FC);
    return (int32_t)d;
}

static uint32_t arg_u32(VM *vm, const Value *args, int argc, int index,
                        uint32_t def) {
    if (((index < 0) || (index >= argc)))
        return def;
    const Value *v = (&args[index]);
    if ((((v->type == VT_STRING) || (v->type == VT_OBJECT)) ||
         (v->type == VT_NULL)))
        vm_error(vm, ERR_TM);
    if ((v->type == VT_EMPTY))
        return 0;
    double d = trunc(v->num);
    if ((d < 0.0))
        return SOCKET_WAIT_FOREVER;
    if ((d == 0.0))
        return 0;
    if ((d >= 4294967295.0))
        return SOCKET_WAIT_FOREVER;
    return (uint32_t)d;
}

static const char *arg_str(VM *vm, const Value *args, int argc, int index) {
    if (((index < 0) || (index >= argc)))
        return "";
    const Value *v = (&args[index]);
    if ((v->type == VT_EMPTY))
        return "";
    if ((v->type != VT_STRING))
        vm_error(vm, ERR_TM);
    return v->s;
}

static Value out_bool(bool b) {
    return value_int((b ? -1 : 0));
}

static char *load_text_file(VM *vm, const char *path, long *len) {
    SgTarget *t = vm->target;
    *len = 0;
    if (((!path) || (!(*path))))
        return NULL;
    if ((((((!t) || (!t->file_open)) || (!t->file_size)) || (!t->file_read)) ||
         (!t->file_close)))
        return NULL;
    SgFile *f = t->file_open(t->ctx, path, "rb");
    if ((!f))
        return NULL;
    long size = t->file_size(t->ctx, f);
    if (((size <= 0) || ((unsigned long)size > SOCKET_MAX_CA))) {
        t->file_close(t->ctx, f);
        return NULL;
    }
    char *buf = malloc(((size_t)size + 1));
    if ((!buf)) {
        t->file_close(t->ctx, f);
        return NULL;
    }
    size_t got = t->file_read(t->ctx, f, buf, (size_t)size);
    t->file_close(t->ctx, f);
    if ((got != (size_t)size)) {
        free(buf);
        return NULL;
    }
    buf[got] = 0;
    *len = (long)got;
    return buf;
}

static bool socket_open_common(VM *vm, SocketState *st, const char *host,
                               int port, bool tls, bool verify,
                               const char *ca_pem, uint32_t timeout) {
    SgTarget *t = vm->target;
    socket_close_handle(vm, st);
    socket_error(st, "");
    if (((!t) || ((!t->sock_open) && (!t->sock_open_tls)))) {
        socket_error(st, "network is not supported");
        return false;
    }
    if (tls) {
        if ((!t->sock_open_tls)) {
            socket_error(st, "TLS is not supported");
            return false;
        }
        st->handle = t->sock_open_tls(t->ctx, host, (uint16_t)port, verify,
                                      ca_pem, timeout);
    } else {
        if ((!t->sock_open)) {
            socket_error(st, "TCP is not supported");
            return false;
        }
        st->handle = t->sock_open(t->ctx, host, (uint16_t)port, timeout);
    }
    if ((!st->handle)) {
        socket_error(st, target_error(vm, NULL));
        st->status = -1;
        return false;
    }
    st->tls = tls;
    st->status = 0;
    socket_error(st, "");
    socket_update_peer(vm, st);
    return true;
}

static bool socket_start_tls_common(VM *vm, SocketState *st, const char *host,
                                    bool verify, const char *ca_pem,
                                    uint32_t timeout) {
    SgTarget *t = vm->target;
    if ((!st->handle)) {
        socket_error(st, "socket is not connected");
        return false;
    }
    if (((!t) || (!t->sock_start_tls))) {
        socket_error(st, "TLS is not supported");
        return false;
    }
    if ((t->sock_start_tls(t->ctx, st->handle, host, verify, ca_pem, timeout) !=
         0)) {
        const char *why =
            ((t->sock_error ? t->sock_error(t->ctx, NULL) : NULL));
        socket_error(st, ((why && (*why)) ? why : "TLS handshake failed"));
        st->status = -1;
        /* The ABI closes the socket when the upgrade fails. */
        st->handle = NULL;
        st->tls = false;
        return false;
    }
    st->tls = true;
    st->status = 0;
    socket_error(st, "");
    return true;
}

static bool socket_read_common(VM *vm, SocketState *st, uint8_t *buf,
                               uint32_t n, uint32_t timeout, int *status) {
    SgTarget *t = vm->target;
    if ((((!st->handle) || (!t)) || (!t->sock_read))) {
        socket_error(st, "socket is not connected");
        st->status = -1;
        if (status)
            *status = -1;
        return false;
    }
    int r = t->sock_read(t->ctx, st->handle, buf, n, timeout);
    st->status = r;
    if (status)
        *status = r;
    if ((r == 0)) {
        socket_error(st, "peer closed the connection");
        if (t->sock_close)
            t->sock_close(t->ctx, st->handle);
        st->handle = NULL;
        st->tls = false;
    } else if ((r == -1)) {
        socket_error(st, "read timeout");
    } else if ((r < 0)) {
        socket_error(st, target_error(vm, st->handle));
    } else {
        socket_error(st, "");
    }
    return ((r > 0));
}

static bool socket_call(VM *vm, SgObject *obj, const char *name,
                        const Value *args, int argc, Value *out) {
    SocketState *st = socket_state(obj);
    SgTarget *t = vm->target;
    if ((!st))
        vm_error(vm, ERR_OM);
    if (((argc == 0) && socket_property_get(vm, obj, name, out)))
        return true;

    if ((name_is(name, "CONNECT") || name_is(name, "OPEN"))) {
        const char *host = arg_str(vm, args, argc, 0);
        int port = arg_int(vm, args, argc, 1, 0);
        if (((port < 0) || (port > 65535)))
            vm_error(vm, ERR_FC);
        uint32_t timeout = arg_u32(vm, args, argc, 2, st->timeout_ms);
        *out = out_bool(socket_open_common(vm, st, host, port, false, false,
                                           NULL, timeout));
    } else if ((name_is(name, "CONNECTTLS") || name_is(name, "OPENTLS"))) {
        const char *host = arg_str(vm, args, argc, 0);
        int port = arg_int(vm, args, argc, 1, 443);
        if (((port < 0) || (port > 65535)))
            vm_error(vm, ERR_FC);
        bool verify = (((argc > 2) && value_truth((&args[2]))));
        const char *ca = (((argc > 3) ? arg_str(vm, args, argc, 3) : NULL));
        uint32_t timeout = arg_u32(vm, args, argc, 4, st->timeout_ms);
        *out =
            out_bool(socket_open_common(vm, st, host, port, true, verify,
                                        ((ca && (*ca)) ? ca : NULL), timeout));
    } else if (name_is(name, "STARTTLS")) {
        const char *host = arg_str(vm, args, argc, 0);
        bool verify = (((argc > 1) && value_truth((&args[1]))));
        const char *ca = (((argc > 2) ? arg_str(vm, args, argc, 2) : NULL));
        uint32_t timeout = arg_u32(vm, args, argc, 3, st->timeout_ms);
        *out = out_bool(socket_start_tls_common(
            vm, st, host, verify, ((ca && (*ca)) ? ca : NULL), timeout));
    } else if (name_is(name, "CONNECTTLSFILE")) {
        const char *host = arg_str(vm, args, argc, 0);
        int port = arg_int(vm, args, argc, 1, 443);
        const char *path = arg_str(vm, args, argc, 2);
        uint32_t timeout = arg_u32(vm, args, argc, 3, st->timeout_ms);
        long len = 0;
        char *ca = load_text_file(vm, path, (&len));
        if ((!ca)) {
            socket_error(st, "cannot read CA file");
            *out = value_int(0);
            return true;
        }
        *out = out_bool(
            socket_open_common(vm, st, host, port, true, true, ca, timeout));
        free(ca);
    } else if (name_is(name, "STARTTLSFILE")) {
        const char *host = arg_str(vm, args, argc, 0);
        const char *path = arg_str(vm, args, argc, 1);
        uint32_t timeout = arg_u32(vm, args, argc, 2, st->timeout_ms);
        long len = 0;
        char *ca = load_text_file(vm, path, (&len));
        if ((!ca)) {
            socket_error(st, "cannot read CA file");
            *out = value_int(0);
            return true;
        }
        *out =
            out_bool(socket_start_tls_common(vm, st, host, true, ca, timeout));
        free(ca);
    } else if ((name_is(name, "WRITE") || name_is(name, "SEND"))) {
        const char *data = arg_str(vm, args, argc, 0);
        uint32_t timeout = arg_u32(vm, args, argc, 1, st->timeout_ms);
        if ((((!st->handle) || (!t)) || (!t->sock_write))) {
            socket_error(st, "socket is not connected");
            st->status = -1;
            *out = value_int(-1);
        } else {
            int w = t->sock_write(t->ctx, st->handle, data,
                                  (uint32_t)strlen(data), timeout);
            st->status = w;
            if ((w < 0)) {
                socket_error(st, target_error(vm, st->handle));
            } else {
                socket_error(st, "");
            }
            *out = value_int(w);
        }
    } else if (name_is(name, "WRITELINE")) {
        const char *data = arg_str(vm, args, argc, 0);
        uint32_t timeout = arg_u32(vm, args, argc, 1, st->timeout_ms);
        size_t n = strlen(data);
        char *buf = malloc((n + 2));
        if ((!buf))
            vm_error(vm, ERR_OM);
        memcpy(buf, data, n);
        buf[(n++)] = '\n';
        int w = -1;
        if (((st->handle && t) && t->sock_write)) {
            w = t->sock_write(t->ctx, st->handle, buf, (uint32_t)n, timeout);
            st->status = w;
            if ((w < 0))
                socket_error(st, target_error(vm, st->handle));
            else
                socket_error(st, "");
        } else {
            socket_error(st, "socket is not connected");
            st->status = -1;
        }
        free(buf);
        *out = value_int(w);
    } else if ((name_is(name, "READ") || name_is(name, "RECV"))) {
        int n = arg_int(vm, args, argc, 0, 255);
        if ((n < 1))
            n = 1;
        if ((n > 255))
            n = 255;
        uint32_t timeout = arg_u32(vm, args, argc, 1, st->timeout_ms);
        uint8_t buf[256];
        int status = 0;
        if (socket_read_common(vm, st, buf, (uint32_t)n, timeout, (&status)))
            *out = value_str((const char *)buf, status);
        else
            *out = value_str("", 0);
    } else if (name_is(name, "READLINE")) {
        int max = arg_int(vm, args, argc, 0, 255);
        if ((max < 1))
            max = 1;
        if ((max > 255))
            max = 255;
        uint32_t timeout = arg_u32(vm, args, argc, 1, st->timeout_ms);
        char buf[256] = {0};
        int n = 0;
        int status = 0;
        while ((n < max)) {
            uint8_t ch;
            if ((!socket_read_common(vm, st, (&ch), 1, timeout, (&status))))
                break;
            if ((ch == '\n'))
                break;
            buf[(n++)] = (char)ch;
        }
        if (((n > 0) && (buf[(n - 1)] == '\r')))
            n--;
        st->status = status;
        *out = value_str(buf, n);
    } else if (name_is(name, "READALL")) {
        int max = arg_int(vm, args, argc, 0, 255);
        if ((max < 1))
            max = 1;
        if ((max > 255))
            max = 255;
        uint32_t timeout = arg_u32(vm, args, argc, 1, st->timeout_ms);
        char buf[256] = {0};
        int n = 0;
        int status = 0;
        while ((n < max)) {
            uint8_t ch;
            if ((!socket_read_common(vm, st, (&ch), 1, timeout, (&status))))
                break;
            buf[(n++)] = (char)ch;
            if ((((st->handle && t) && t->sock_available) &&
                 (t->sock_available(t->ctx, st->handle) == 0)))
                break;
        }
        st->status = status;
        *out = value_str(buf, n);
    } else if (name_is(name, "CLOSE")) {
        socket_close_handle(vm, st);
        st->status = 0;
        socket_error(st, "");
        *out = value_empty();
    } else if (name_is(name, "FLUSH")) {
        *out = value_empty();
    } else {
        return false;
    }
    return true;
}

bool vm_socket_get(VM *vm, SgObject *obj, const char *name, Value *out) {
    if (socket_property_get(vm, obj, name, out))
        return true;
    return socket_call(vm, obj, name, NULL, 0, out);
}

bool vm_socket_set(VM *vm, SgObject *obj, const char *name, const Value *v) {
    SocketState *st = socket_state(obj);
    if ((!st))
        return false;
    if ((((v->type == VT_STRING) || (v->type == VT_OBJECT)) ||
         (v->type == VT_NULL)))
        vm_error(vm, ERR_TM);
    if (name_is(name, "TIMEOUT")) {
        double d = trunc(v->num);
        if ((d < 0.0))
            st->timeout_ms = SOCKET_WAIT_FOREVER;
        else if ((d == 0.0))
            st->timeout_ms = 0;
        else if ((d >= 4294967295.0))
            st->timeout_ms = SOCKET_WAIT_FOREVER;
        else
            st->timeout_ms = (uint32_t)d;
        return true;
    }
    return false;
}

bool vm_socket_call(VM *vm, SgObject *obj, const char *name,
                    const CallSpec *spec, const ExecCtx *cx, Value *out) {
    Value args[16];
    int argc = ((spec ? spec->nargs : 0));
    if ((argc < 0))
        argc = 0;
    if ((argc > 16))
        argc = 16;
    for (int i = 0; (i < argc); (i++)) {
        const Value *v = arg_at(vm, spec, cx, i);
        args[i] = ((v ? (*v) : value_empty()));
    }
    if ((!out)) {
        Value tmp;
        return socket_call(vm, obj, name, args, argc, (&tmp));
    }
    return socket_call(vm, obj, name, args, argc, out);
}
