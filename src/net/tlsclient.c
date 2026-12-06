// mruby の SSLSocket 用の TLS 1.2 クライアント（2026-10-30）。説明は tlsclient.h。
#include "net/tlsclient.h"
#ifndef MBEDTLS_CONFIG_FILE
#define MBEDTLS_CONFIG_FILE "net/mbedtls_sgnano_config.h"
#endif
#include "net/netsock.h"
#include "mem/vmem.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "mbedtls/platform.h"
#include "mbedtls/net_sockets.h"
#include "pico/rand.h"
#include "pico/stdlib.h"
#include <stdio.h>
#include <string.h>

void sgnano_mbedtls_platform_init(void);

struct tlsclient {
    netsock_t *sock;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt ca;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    bool ready;
    char err[128];
};

static void *tls_calloc(size_t n, size_t size) {
    size_t bytes = ((n * size));
    if ((!bytes))
        bytes = 1;
    void *p = pmem_alloc(bytes, 8, VMEM_PLANE, "tls");
    if (p)
        memset(p, 0, bytes);
    return p;
}
static void tls_free(void *p) {
    if (p)
        pmem_free(p);
}

static int entropy_source(void *data, unsigned char *out, size_t len,
                          size_t *olen) {
    (void)data;
    for (size_t i = 0; (i < len); (i++))
        out[i] = (unsigned char)(get_rand_32() >> 24);
    *olen = len;
    return 0;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    netsock_t *s = ctx;
    const int w = netsock_write(s, buf, (unsigned)len, 15000u);
    return (((w < 0) ? MBEDTLS_ERR_NET_SEND_FAILED : w));
}
static int bio_recv(void *ctx, unsigned char *buf, size_t len) {
    netsock_t *s = ctx;
    const int r = netsock_read(s, buf, (unsigned)len, 15000u);
    if ((r == 0))
        return 0; // 相手が閉じた
    if ((r == -1))
        return MBEDTLS_ERR_SSL_TIMEOUT;
    if ((r < 0))
        return MBEDTLS_ERR_NET_RECV_FAILED;
    return r;
}

static void set_err(tlsclient_t *t, int ret, const char *what) {
    char b[80] = "";
    if (ret)
        mbedtls_strerror(ret, b, sizeof b);
    snprintf(t->err, sizeof t->err, "%s%s%s (%d)", what, (b[0] ? ": " : ""), b,
             ret);
}

tlsclient_t *tlsclient_open(void *sock, const char *host, bool verify,
                            const char *ca_pem, uint32_t timeout_ms,
                            const char **why) {
    *why = NULL;
    static bool plat;
    if ((!plat)) {
        plat = true;
        sgnano_mbedtls_platform_init();
        (void)mbedtls_platform_set_calloc_free(tls_calloc, tls_free);
    }
    tlsclient_t *t = pmem_alloc(sizeof *t, 8, VMEM_PLANE, "tls client");
    if ((!t)) {
        *why = "no PSRAM";
        return NULL;
    }
    memset(t, 0, sizeof *t);
    t->sock = sock;
    mbedtls_ssl_init((&t->ssl));
    mbedtls_ssl_config_init((&t->conf));
    mbedtls_x509_crt_init((&t->ca));
    mbedtls_entropy_init((&t->entropy));
    mbedtls_ctr_drbg_init((&t->drbg));
    int ret = mbedtls_entropy_add_source((&t->entropy), entropy_source, NULL,
                                         32, MBEDTLS_ENTROPY_SOURCE_STRONG);
    if ((!ret))
        ret = mbedtls_ctr_drbg_seed((&t->drbg), mbedtls_entropy_func,
                                    (&t->entropy),
                                    (const unsigned char *)"sgnano", 6);
    if ((!ret))
        ret = mbedtls_ssl_config_defaults((&t->conf), MBEDTLS_SSL_IS_CLIENT,
                                          MBEDTLS_SSL_TRANSPORT_STREAM,
                                          MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret) {
        set_err(t, ret, "TLS setup failed");
        *why = t->err;
        goto fail;
    }
    mbedtls_ssl_conf_min_tls_version((&t->conf), MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version((&t->conf), MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_rng((&t->conf), mbedtls_ctr_drbg_random, (&t->drbg));
    // ALPN を出さないと example.com / Google / howsmyssl などは握手のあと何も返さず閉じる（2026-10-30）
    static const char *alpn[] = {"http/1.1", "http/1.0", NULL};
    mbedtls_ssl_conf_alpn_protocols((&t->conf), alpn);
    if (verify) {
        if (((!ca_pem) || (!(*ca_pem)))) {
            snprintf(t->err, sizeof t->err,
                     "verification needs a CA certificate");
            *why = t->err;
            goto fail;
        }
        ret = mbedtls_x509_crt_parse((&t->ca), (const unsigned char *)ca_pem,
                                     (strlen(ca_pem) + 1u));
        if (ret) {
            set_err(t, ret, "could not parse the CA certificate");
            *why = t->err;
            goto fail;
        }
        mbedtls_ssl_conf_authmode((&t->conf), MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain((&t->conf), (&t->ca), NULL);
    } else {
        mbedtls_ssl_conf_authmode((&t->conf), MBEDTLS_SSL_VERIFY_NONE);
    }
    ret = mbedtls_ssl_setup((&t->ssl), (&t->conf));
    if (ret) {
        set_err(t, ret, "TLS setup failed");
        *why = t->err;
        goto fail;
    }
    if ((host && (*host))) {
        ret = mbedtls_ssl_set_hostname((&t->ssl), host);
        if (ret) {
            set_err(t, ret, "could not set the host name");
            *why = t->err;
            goto fail;
        }
    }
    mbedtls_ssl_set_bio((&t->ssl), t->sock, bio_send, bio_recv, NULL);
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    while (((ret = mbedtls_ssl_handshake((&t->ssl))) != 0)) {
        if (((ret == MBEDTLS_ERR_SSL_WANT_READ) ||
             (ret == MBEDTLS_ERR_SSL_WANT_WRITE)))
            continue;
        if (((to_ms_since_boot(get_absolute_time()) - t0) >= timeout_ms)) {
            snprintf(t->err, sizeof t->err, "TLS handshake timed out");
            *why = t->err;
            goto fail;
        }
        set_err(t, ret, "TLS handshake failed");
        *why = t->err;
        goto fail;
    }
    t->ready = true;
    return t;
fail:
    tlsclient_close(t);
    return NULL;
}

int tlsclient_write(tlsclient_t *t, const void *buf, unsigned n,
                    uint32_t timeout_ms) {
    if (((!t) || (!t->ready)))
        return -1;
    const unsigned char *p = buf;
    unsigned left = n;
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    while (left) {
        const int w = mbedtls_ssl_write((&t->ssl), p, left);
        if ((w > 0)) {
            p += w;
            left -= (unsigned)w;
            continue;
        }
        if (((w == MBEDTLS_ERR_SSL_WANT_READ) ||
             (w == MBEDTLS_ERR_SSL_WANT_WRITE))) {
            if (((to_ms_since_boot(get_absolute_time()) - t0) >= timeout_ms))
                return -1;
            (void)sleep_ms(1);
            continue;
        }
        set_err(t, w, "TLS write failed");
        return -1;
    }
    return (int)n;
}

int tlsclient_read(tlsclient_t *t, void *buf, unsigned n, uint32_t timeout_ms) {
    if (((!t) || (!t->ready)))
        return -2;
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    for (;;) {
        const int r = mbedtls_ssl_read((&t->ssl), buf, n);
        if ((r > 0))
            return r;
        if (((r == 0) || (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)))
            return 0;
        if (((r == MBEDTLS_ERR_SSL_WANT_READ) ||
             (r == MBEDTLS_ERR_SSL_WANT_WRITE))) {
            if (((to_ms_since_boot(get_absolute_time()) - t0) >= timeout_ms))
                return -1;
            (void)sleep_ms(1);
            continue;
        }
        set_err(t, r, "TLS read failed");
        return -2;
    }
}

bool tlsclient_closed(const tlsclient_t *t) {
    return ((((!t) || (!t->ready)) || netsock_closed(t->sock)));
}
const char *tlsclient_error(const tlsclient_t *t) {
    return (((t && t->err[0]) ? t->err : "TLS error"));
}
void tlsclient_peer(const tlsclient_t *t, char *buf, unsigned n,
                    uint16_t *port) {
    if (t)
        netsock_peer(t->sock, buf, n, port);
}
unsigned tlsclient_available(const tlsclient_t *t) {
    return ((t ? netsock_available(t->sock) : 0));
}

void tlsclient_close(tlsclient_t *t) {
    if ((!t))
        return;
    if (t->ready) {
        (void)mbedtls_ssl_close_notify((&t->ssl));
        t->ready = false;
    }
    mbedtls_ssl_free((&t->ssl));
    mbedtls_ssl_config_free((&t->conf));
    mbedtls_x509_crt_free((&t->ca));
    mbedtls_ctr_drbg_free((&t->drbg));
    mbedtls_entropy_free((&t->entropy));
    if (t->sock)
        netsock_close(t->sock);
    pmem_free(t);
}
