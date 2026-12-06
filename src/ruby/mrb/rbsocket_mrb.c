// mruby の Socket / TCPSocket（2026-10-30）。下回りは net/netsock.c（lwIP の raw TCP）。
// まだ TLS は無い（SSLSocket は次の段）。待つ間は netsock が 1ms ずつ眠り、アプリのループへ譲る。
#include "net/netsock.h"
#include "net/tlsclient.h"
#include "rbvm_internal.h"
#include <mruby.h>
#include <mruby/array.h>
#include <mruby/class.h>
#include <mruby/compile.h>
#include <mruby/data.h>
#include <mruby/string.h>
#include <mruby/variable.h>
#include <stdio.h>
#include <string.h>

#define cls_sockerr (rb_vm_ctx(mrb)->cls_sockerr)
#define cls_ssl (rb_vm_ctx(mrb)->cls_ssl)

static void sock_free(mrb_state *mrb, void *p) {
    (void)mrb;
    if (p)
        netsock_close((netsock_t *)p);
}
static const struct mrb_data_type sock_type = {"TCPSocket", sock_free};

static netsock_t *sock_ptr(mrb_state *mrb, mrb_value self) {
    netsock_t *s = (netsock_t *)mrb_data_get_ptr(mrb, self, (&sock_type));
    if ((!s))
        mrb_raise(mrb, cls_sockerr, "closed socket");
    return s;
}
static void sock_raise(mrb_state *mrb, netsock_t *s, const char *what) {
    mrb_raisef(mrb, cls_sockerr, "%s: %s", what,
               (s ? netsock_error(s) : "no socket"));
}

// TCPSocket.new(host, port, timeout = 10)
static mrb_value tcp_initialize(mrb_state *mrb, mrb_value self) {
    const char *host;
    mrb_int port, timeout = 10;
    mrb_get_args(mrb, "zi|i", (&host), (&port), (&timeout));
    if (((port < 0) || (port > 65535)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "port is out of range");
    if ((timeout < 0))
        timeout = 0;
    const char *why = NULL;
    netsock_t *s =
        netsock_open(host, (uint16_t)port, ((uint32_t)timeout * 1000u), (&why));
    if ((!s))
        mrb_raise(mrb, cls_sockerr, (why ? why : "could not connect"));
    if (DATA_PTR(self))
        netsock_close((netsock_t *)DATA_PTR(self));
    mrb_data_init(self, s, (&sock_type));
    return self;
}

static mrb_value tcp_write(mrb_state *mrb, mrb_value self) {
    netsock_t *s = sock_ptr(mrb, self);
    const char *p;
    mrb_int n;
    mrb_get_args(mrb, "s", (&p), (&n));
    if ((n <= 0))
        return mrb_fixnum_value(0);
    const int w = netsock_write(s, p, (unsigned)n, 10000u);
    if ((w < 0))
        sock_raise(mrb, s, "write failed");
    return mrb_fixnum_value(w);
}

static mrb_value tcp_read(mrb_state *mrb, mrb_value self) {
    netsock_t *s = sock_ptr(mrb, self);
    mrb_int n = -1, timeout = 10;
    mrb_get_args(mrb, "|ii", (&n), (&timeout));
    if ((timeout < 0))
        timeout = 0;
    const uint32_t to = (((uint32_t)timeout * 1000u));
    if ((n >= 0)) {
        if ((n == 0))
            return mrb_str_new_lit(mrb, "");
        char *buf = (char *)mrb_malloc(mrb, (size_t)n);
        mrb_int got = 0;
        while ((got < n)) {
            const int r = netsock_read(s, (buf + got), (unsigned)(n - got), to);
            if ((r == 0))
                break;
            if ((r == -1)) {
                mrb_free(mrb, buf);
                mrb_raise(mrb, cls_sockerr, "read timed out");
            }
            if ((r < 0)) {
                mrb_free(mrb, buf);
                sock_raise(mrb, s, "read failed");
            }
            got += r;
        }
        if ((got == 0)) {
            mrb_free(mrb, buf);
            return mrb_nil_value();
        }
        mrb_value v = mrb_str_new(mrb, buf, got);
        mrb_free(mrb, buf);
        return v;
    }
    // 引数なし: 相手が閉じるまで全部
    mrb_value v = mrb_str_new_capa(mrb, 4096);
    char buf[1024];
    for (;;) {
        const int r = netsock_read(s, buf, sizeof buf, to);
        if ((r == 0))
            break;
        if ((r == -1))
            mrb_raise(mrb, cls_sockerr, "read timed out");
        if ((r < 0))
            sock_raise(mrb, s, "read failed");
        mrb_str_cat(mrb, v, buf, r);
    }
    return v;
}

static mrb_value tcp_readpartial(mrb_state *mrb, mrb_value self) {
    netsock_t *s = sock_ptr(mrb, self);
    mrb_int n, timeout = 10;
    mrb_get_args(mrb, "i|i", (&n), (&timeout));
    if ((n <= 0))
        return mrb_str_new_lit(mrb, "");
    if ((timeout < 0))
        timeout = 0;
    char *buf = (char *)mrb_malloc(mrb, (size_t)n);
    const int r =
        netsock_read(s, buf, (unsigned)n, ((uint32_t)timeout * 1000u));
    if ((r == 0)) {
        mrb_free(mrb, buf);
        mrb_raise(mrb, cls_sockerr, "end of file");
    }
    if ((r == -1)) {
        mrb_free(mrb, buf);
        mrb_raise(mrb, cls_sockerr, "read timed out");
    }
    if ((r < 0)) {
        mrb_free(mrb, buf);
        sock_raise(mrb, s, "read failed");
    }
    mrb_value v = mrb_str_new(mrb, buf, r);
    mrb_free(mrb, buf);
    return v;
}

static mrb_value tcp_gets(mrb_state *mrb, mrb_value self) {
    netsock_t *s = sock_ptr(mrb, self);
    const char *sep = "\n";
    mrb_int seplen = 1, timeout = 10;
    mrb_get_args(mrb, "|si", (&sep), (&seplen), (&timeout));
    if ((seplen <= 0))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "separator is empty");
    if ((timeout < 0))
        timeout = 0;
    mrb_value v = mrb_str_new_capa(mrb, 256);
    char c;
    for (;;) {
        const int r = netsock_read(s, (&c), 1, ((uint32_t)timeout * 1000u));
        if ((r == 0)) {
            if ((RSTRING_LEN(v) == 0))
                return mrb_nil_value();
            break;
        }
        if ((r == -1))
            mrb_raise(mrb, cls_sockerr, "read timed out");
        if ((r < 0))
            sock_raise(mrb, s, "read failed");
        mrb_str_cat(mrb, v, (&c), 1);
        if (((RSTRING_LEN(v) >= seplen) &&
             (!memcmp(((RSTRING_PTR(v) + RSTRING_LEN(v)) - seplen), sep,
                      (size_t)seplen))))
            break;
    }
    return v;
}

static mrb_value tcp_close(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    netsock_t *s = (netsock_t *)DATA_PTR(self);
    if (s) {
        netsock_close(s);
        DATA_PTR(self) = NULL;
    }
    return mrb_nil_value();
}
static mrb_value tcp_closed(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    const netsock_t *s = (const netsock_t *)DATA_PTR(self);
    return mrb_bool_value(((!s) || netsock_closed(s)));
}
static mrb_value tcp_peeraddr(mrb_state *mrb, mrb_value self) {
    netsock_t *s = sock_ptr(mrb, self);
    char ip[24];
    uint16_t port = 0;
    netsock_peer(s, ip, sizeof ip, (&port));
    mrb_value a[2] = {mrb_str_new_cstr(mrb, ip), mrb_fixnum_value(port)};
    return mrb_ary_new_from_values(mrb, 2, a);
}
static mrb_value tcp_available(mrb_state *mrb, mrb_value self) {
    const netsock_t *s = sock_ptr(mrb, self);
    return mrb_fixnum_value((mrb_int)netsock_available(s));
}

// ---- SSLSocket（2026-10-30）----
static void tls_free(mrb_state *mrb, void *p) {
    (void)mrb;
    if (p)
        tlsclient_close((tlsclient_t *)p);
}
static const struct mrb_data_type tls_type = {"SSLSocket", tls_free};
static tlsclient_t *tls_ptr(mrb_state *mrb, mrb_value self) {
    tlsclient_t *t = (tlsclient_t *)mrb_data_get_ptr(mrb, self, (&tls_type));
    if ((!t))
        mrb_raise(mrb, cls_sockerr, "closed socket");
    return t;
}
static void tls_raise(mrb_state *mrb, const tlsclient_t *t, const char *what) {
    mrb_raisef(mrb, cls_sockerr, "%s: %s", what,
               (t ? tlsclient_error(t) : "no socket"));
}
static const char *ca_or_nil(mrb_state *mrb, mrb_value v) {
    if (mrb_nil_p(v))
        return NULL;
    if ((!mrb_string_p(v)))
        mrb_raise(mrb, E_TYPE_ERROR, "CA certificate must be a String or nil");
    return mrb_str_to_cstr(mrb, v);
}
static mrb_value ssl_initialize(mrb_state *mrb, mrb_value self) {
    const char *host;
    mrb_int port, timeout = 10;
    mrb_bool verify = TRUE;
    mrb_value ca_v = mrb_nil_value();
    mrb_get_args(mrb, "zi|boi", (&host), (&port), (&verify), (&ca_v),
                 (&timeout));
    const char *ca = ca_or_nil(mrb, ca_v);
    if (((port < 0) || (port > 65535)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "port is out of range");
    if ((timeout < 0))
        timeout = 0;
    const char *why = NULL;
    netsock_t *sock =
        netsock_open(host, (uint16_t)port, ((uint32_t)timeout * 1000u), (&why));
    if ((!sock))
        mrb_raise(mrb, cls_sockerr, (why ? why : "could not connect"));
    tlsclient_t *t = tlsclient_open(sock, host, (verify != 0), ca,
                                    ((uint32_t)timeout * 1000u), (&why));
    if ((!t))
        mrb_raise(mrb, cls_sockerr, (why ? why : "TLS could not start"));
    if (DATA_PTR(self))
        tlsclient_close((tlsclient_t *)DATA_PTR(self));
    mrb_data_init(self, t, (&tls_type));
    return self;
}
static mrb_value ssl_write(mrb_state *mrb, mrb_value self) {
    tlsclient_t *t = tls_ptr(mrb, self);
    const char *p;
    mrb_int n;
    mrb_get_args(mrb, "s", (&p), (&n));
    if ((n <= 0))
        return mrb_fixnum_value(0);
    const int w = tlsclient_write(t, p, (unsigned)n, 15000u);
    if ((w < 0))
        tls_raise(mrb, t, "write failed");
    return mrb_fixnum_value(w);
}
static mrb_value ssl_read(mrb_state *mrb, mrb_value self) {
    tlsclient_t *t = tls_ptr(mrb, self);
    mrb_int n = -1, timeout = 10;
    mrb_get_args(mrb, "|ii", (&n), (&timeout));
    if ((timeout < 0))
        timeout = 0;
    const uint32_t to = (((uint32_t)timeout * 1000u));
    if ((n >= 0)) {
        if ((n == 0))
            return mrb_str_new_lit(mrb, "");
        char *buf = (char *)mrb_malloc(mrb, (size_t)n);
        mrb_int got = 0;
        while ((got < n)) {
            const int r =
                tlsclient_read(t, (buf + got), (unsigned)(n - got), to);
            if ((r == 0))
                break;
            if ((r == -1)) {
                mrb_free(mrb, buf);
                mrb_raise(mrb, cls_sockerr, "read timed out");
            }
            if ((r < 0)) {
                mrb_free(mrb, buf);
                tls_raise(mrb, t, "read failed");
            }
            got += r;
        }
        if ((got == 0)) {
            mrb_free(mrb, buf);
            return mrb_nil_value();
        }
        mrb_value v = mrb_str_new(mrb, buf, got);
        mrb_free(mrb, buf);
        return v;
    }
    mrb_value v = mrb_str_new_capa(mrb, 4096);
    char buf[1024];
    for (;;) {
        const int r = tlsclient_read(t, buf, sizeof buf, to);
        if ((r == 0))
            break;
        if ((r == -1))
            mrb_raise(mrb, cls_sockerr, "read timed out");
        if ((r < 0))
            tls_raise(mrb, t, "read failed");
        mrb_str_cat(mrb, v, buf, r);
    }
    return v;
}
static mrb_value ssl_readpartial(mrb_state *mrb, mrb_value self) {
    tlsclient_t *t = tls_ptr(mrb, self);
    mrb_int n, timeout = 10;
    mrb_get_args(mrb, "i|i", (&n), (&timeout));
    if ((n <= 0))
        return mrb_str_new_lit(mrb, "");
    if ((timeout < 0))
        timeout = 0;
    char *buf = (char *)mrb_malloc(mrb, (size_t)n);
    const int r =
        tlsclient_read(t, buf, (unsigned)n, ((uint32_t)timeout * 1000u));
    if ((r == 0)) {
        mrb_free(mrb, buf);
        mrb_raise(mrb, cls_sockerr, "end of file");
    }
    if ((r == -1)) {
        mrb_free(mrb, buf);
        mrb_raise(mrb, cls_sockerr, "read timed out");
    }
    if ((r < 0)) {
        mrb_free(mrb, buf);
        tls_raise(mrb, t, "read failed");
    }
    mrb_value v = mrb_str_new(mrb, buf, r);
    mrb_free(mrb, buf);
    return v;
}
static mrb_value ssl_gets(mrb_state *mrb, mrb_value self) {
    tlsclient_t *t = tls_ptr(mrb, self);
    const char *sep = "\n";
    mrb_int seplen = 1, timeout = 10;
    mrb_get_args(mrb, "|si", (&sep), (&seplen), (&timeout));
    if ((seplen <= 0))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "separator is empty");
    if ((timeout < 0))
        timeout = 0;
    mrb_value v = mrb_str_new_capa(mrb, 256);
    char c;
    for (;;) {
        const int r = tlsclient_read(t, (&c), 1, ((uint32_t)timeout * 1000u));
        if ((r == 0)) {
            if ((RSTRING_LEN(v) == 0))
                return mrb_nil_value();
            break;
        }
        if ((r == -1))
            mrb_raise(mrb, cls_sockerr, "read timed out");
        if ((r < 0))
            tls_raise(mrb, t, "read failed");
        mrb_str_cat(mrb, v, (&c), 1);
        if (((RSTRING_LEN(v) >= seplen) &&
             (!memcmp(((RSTRING_PTR(v) + RSTRING_LEN(v)) - seplen), sep,
                      (size_t)seplen))))
            break;
    }
    return v;
}
static mrb_value ssl_close(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    tlsclient_t *t = (tlsclient_t *)DATA_PTR(self);
    if (t) {
        tlsclient_close(t);
        DATA_PTR(self) = NULL;
    }
    return mrb_nil_value();
}
static mrb_value ssl_closed(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    const tlsclient_t *t = (const tlsclient_t *)DATA_PTR(self);
    return mrb_bool_value(((!t) || tlsclient_closed(t)));
}
static mrb_value ssl_peeraddr(mrb_state *mrb, mrb_value self) {
    const tlsclient_t *t = tls_ptr(mrb, self);
    char ip[24];
    uint16_t port = 0;
    tlsclient_peer(t, ip, sizeof ip, (&port));
    mrb_value a[2] = {mrb_str_new_cstr(mrb, ip), mrb_fixnum_value(port)};
    return mrb_ary_new_from_values(mrb, 2, a);
}
static mrb_value ssl_available(mrb_state *mrb, mrb_value self) {
    const tlsclient_t *t = tls_ptr(mrb, self);
    return mrb_fixnum_value((mrb_int)tlsclient_available(t));
}
static mrb_value tcp_start_tls(mrb_state *mrb, mrb_value self) {
    const char *host = NULL;
    mrb_bool verify = TRUE;
    mrb_value ca_v = mrb_nil_value();
    mrb_int timeout = 10;
    mrb_get_args(mrb, "|zboi", (&host), (&verify), (&ca_v), (&timeout));
    const char *ca = ca_or_nil(mrb, ca_v);
    netsock_t *sock = (netsock_t *)DATA_PTR(self);
    if ((!sock))
        mrb_raise(mrb, cls_sockerr, "closed socket");
    const char *why = NULL;
    tlsclient_t *t = tlsclient_open(
        sock, host, (verify != 0), ca,
        ((uint32_t)((timeout < 0) ? 0 : timeout) * 1000u), (&why));
    if ((!t))
        mrb_raise(mrb, cls_sockerr, (why ? why : "TLS could not start"));
    DATA_PTR(self) = NULL;
    return mrb_obj_value(mrb_data_object_alloc(mrb, cls_ssl, t, (&tls_type)));
}

static const char socket_prelude[] =
    "class Socket\n"
    "  def self.tcp(host, port, timeout: 10)\n"
    "    s = TCPSocket.new(host, port, timeout)\n"
    "    return s unless block_given?\n"
    "    begin\n"
    "      yield s\n"
    "    ensure\n"
    "      s.close unless s.closed?\n"
    "    end\n"
    "  end\n"
    "end\n";

bool rbsocket_mrb_init(mrb_state *mrb) {
    struct RClass *sock = mrb_define_class(mrb, "Socket", mrb->object_class);
    cls_sockerr = mrb_define_class(mrb, "SocketError", E_STANDARD_ERROR);
    struct RClass *tcp = mrb_define_class(mrb, "TCPSocket", mrb->object_class);
    MRB_SET_INSTANCE_TT(tcp, MRB_TT_DATA);
    mrb_define_const(mrb, sock, "TCPSocket", mrb_obj_value(tcp));
    mrb_define_method(mrb, tcp, "initialize", tcp_initialize,
                      MRB_ARGS_ARG(2, 1));
    mrb_define_method(mrb, tcp, "write", tcp_write, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, tcp, "read", tcp_read, MRB_ARGS_OPT(2));
    mrb_define_method(mrb, tcp, "readpartial", tcp_readpartial,
                      MRB_ARGS_ARG(1, 1));
    mrb_define_method(mrb, tcp, "gets", tcp_gets, MRB_ARGS_OPT(2));
    mrb_define_method(mrb, tcp, "close", tcp_close, MRB_ARGS_NONE());
    mrb_define_method(mrb, tcp, "closed?", tcp_closed, MRB_ARGS_NONE());
    mrb_define_method(mrb, tcp, "peeraddr", tcp_peeraddr, MRB_ARGS_NONE());
    mrb_define_method(mrb, tcp, "available", tcp_available, MRB_ARGS_NONE());
    mrb_define_method(mrb, tcp, "start_tls", tcp_start_tls, MRB_ARGS_OPT(3));
    cls_ssl = mrb_define_class(mrb, "SSLSocket", mrb->object_class);
    MRB_SET_INSTANCE_TT(cls_ssl, MRB_TT_DATA);
    mrb_define_const(mrb, sock, "SSLSocket", mrb_obj_value(cls_ssl));
    mrb_define_method(mrb, cls_ssl, "initialize", ssl_initialize,
                      MRB_ARGS_ARG(2, 3));
    mrb_define_method(mrb, cls_ssl, "write", ssl_write, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, cls_ssl, "read", ssl_read, MRB_ARGS_OPT(2));
    mrb_define_method(mrb, cls_ssl, "readpartial", ssl_readpartial,
                      MRB_ARGS_ARG(1, 1));
    mrb_define_method(mrb, cls_ssl, "gets", ssl_gets, MRB_ARGS_OPT(2));
    mrb_define_method(mrb, cls_ssl, "close", ssl_close, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_ssl, "closed?", ssl_closed, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_ssl, "peeraddr", ssl_peeraddr, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_ssl, "available", ssl_available,
                      MRB_ARGS_NONE());
    mrb_load_string(mrb, socket_prelude);
    return ((mrb->exc == NULL));
}
