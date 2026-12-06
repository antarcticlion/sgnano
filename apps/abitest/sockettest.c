// SGX の Socket / TLS ABI の試し（2026-10-30、ABI 1.7 で追加。2026-10-31 から ABI 2.0）。A:/ などに置いて Enter で走らせる。
// TCP・TLS（verify なし）・TLS（CA で verify）・TCP からの start_tls・名前が引けない場合を順に試す。
// 画面はテキスト。終わると SGX_F_WAIT_KEY でキーを待つ（FLAGS 4）。
#include "sgx_api.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

// Let's Encrypt の ISRG Root X1（www.debian.org の証明書の確認に使う）
static const char CA_PEM[] =
    "-----BEGIN CERTIFICATE-----\n"
    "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\n"
    "-----END CERTIFICATE-----\n"
    "";

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void sayf(const char *fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n > 0))
        say(b);
}

static bool http_get(sgx_socket_t *s, const char *host) {
    char req[256];
    const int k = snprintf(
        req, sizeof req,
        "GET / HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", host);
    if (((k <= 0) || (sgx->sock_write(s, req, (uint32_t)k, 5000) != k))) {
        sayf("  write failed: %s\n", sgx->sock_error(s));
        return false;
    }
    char buf[768];
    const int r = sgx->sock_read(s, buf, (sizeof buf - 1u), 10000);
    if ((r <= 0)) {
        sayf("  read failed: %d (%s)\n", r, sgx->sock_error(s));
        return false;
    }
    buf[r] = 0;
    char *nl = strchr(buf, '\n');
    if (nl)
        *nl = 0;
    sayf("  %s\n", buf);
    return true;
}

static bool tcp_test(void) {
    say("[1] TCP example.com:80\n");
    sgx_socket_t *s = sgx->sock_open("example.com", 80, 5000);
    if ((!s)) {
        sayf("  open failed: %s\n", sgx->sock_error(NULL));
        return false;
    }
    char ip[32];
    uint16_t port = 0;
    if (sgx->sock_peer(s, ip, sizeof ip, (&port)))
        sayf("  peer %s:%u\n", ip, (unsigned)port);
    const bool ok = http_get(s, "example.com");
    sgx->sock_close(s);
    return ok;
}

static bool tls_test(bool verify, bool upgrade) {
    const char *host = "www.debian.org";
    sayf("[%s] TLS %s verify=%s\n", (upgrade ? "4" : (verify ? "3" : "2")),
         host, (verify ? "on" : "off"));
    sgx_socket_t *s =
        ((upgrade ? sgx->sock_open(host, 443, 5000)
                  : sgx->sock_open_tls(host, 443, verify,
                                       (verify ? CA_PEM : NULL), 10000)));
    if ((!s)) {
        sayf("  open failed: %s\n", sgx->sock_error(NULL));
        return false;
    }
    if ((upgrade && sgx->sock_start_tls(s, host, verify,
                                        (verify ? CA_PEM : NULL), 10000))) {
        sayf("  start_tls failed: %s\n", sgx->sock_error(s));
        sgx->sock_close(s);
        return false;
    }
    const bool ok = http_get(s, host);
    sgx->sock_close(s);
    return ok;
}

static bool bad_host_test(void) {
    say("[5] bad host (must fail)\n");
    sgx_socket_t *s = sgx->sock_open("no-such-host.invalid", 80, 2000);
    if (s) {
        sgx->sock_close(s);
        say("  unexpectedly connected\n");
        return false;
    }
    sayf("  error: %s\n", sgx->sock_error(NULL));
    return true;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    const char *why = api->set_mode(SGX_MODE_TEXT);
    if (why) {
        sayf("set_mode: %s\n", why);
        return 1;
    }
    sayf("socket ABI test (ABI %u.%u, table %lu)\n", api->abi_major,
         api->abi_minor, (unsigned long)api->size);
    bool ok = true;
    ok &= tcp_test();
    ok &= tls_test(false, false);
    ok &= tls_test(true, false);
    ok &= tls_test(true, true);
    ok &= bad_host_test();
    say((ok ? "socket: all ok\n" : "socket: NG\n"));
    return ((ok ? 0 : 1));
}
