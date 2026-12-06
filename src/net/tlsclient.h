// mruby の SSLSocket 用の TLS 1.2 クライアント（2026-10-30）。mbedTLS 3.6.2。
// 下回りは netsock（lwIP の TCP）。証明書の確認は verify=true のときだけ（CA の PEM が要る）。
#ifndef SGNANO_NET_TLSCLIENT_H
#define SGNANO_NET_TLSCLIENT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct tlsclient tlsclient_t;

// sock の持ち主はこのオブジェクトへ移る（tlsclient_close が netsock_close も呼ぶ）。
// host は SNI と証明書の名前。verify のとき ca_pem が要る。失敗なら NULL で *why。
tlsclient_t *tlsclient_open(void *sock, const char *host, bool verify,
                            const char *ca_pem, uint32_t timeout_ms,
                            const char **why);
int tlsclient_write(tlsclient_t *t, const void *buf, unsigned n,
                    uint32_t timeout_ms);
int tlsclient_read(tlsclient_t *t, void *buf, unsigned n, uint32_t timeout_ms);
void tlsclient_close(tlsclient_t *t);
bool tlsclient_closed(const tlsclient_t *t);
const char *tlsclient_error(const tlsclient_t *t);
void tlsclient_peer(const tlsclient_t *t, char *buf, unsigned n,
                    uint16_t *port);
unsigned tlsclient_available(const tlsclient_t *t);

#endif
