// mruby の Socket 用の TCP クライアント（2026-10-30）。lwIP の raw TCP の上に、
// 接続・送信・受信の待ちをまとめた小さな口。呼ぶのは Ruby のタスク（アプリ時間）。
#ifndef SGNANO_NET_NETSOCK_H
#define SGNANO_NET_NETSOCK_H

#include <stdbool.h>
#include <stdint.h>

typedef struct netsock netsock_t;

// 接続する。host は名前か IPv4 の文字列。失敗なら NULL で *why に理由
netsock_t *netsock_open(const char *host, uint16_t port, uint32_t timeout_ms,
                        const char **why);
// 全部送る（timeout_ms）。送れたバイト数、失敗なら -1
int netsock_write(netsock_t *s, const void *buf, unsigned n,
                  uint32_t timeout_ms);
// 読む。>0 = バイト数、0 = 相手が閉じた、-1 = 時間切れ、-2 = エラー
int netsock_read(netsock_t *s, void *buf, unsigned n, uint32_t timeout_ms);
// いま読めるバイト数（0 なら待つ）
unsigned netsock_available(const netsock_t *s);
bool netsock_closed(const netsock_t *s);
const char *netsock_error(netsock_t *s);
void netsock_close(netsock_t *s);
// 相手の "a.b.c.d" とポート
void netsock_peer(netsock_t *s, char *buf, unsigned n, uint16_t *port);

#endif
