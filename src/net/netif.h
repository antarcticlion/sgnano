// ネットワークの層の口（2026-10-10）: リンク層（USB の LAN アダプタ、ecm.c）と IP 処理（netstack_*）の間。
// どちらもアプリ時間（フラッシュ）に動く。IP 処理は lwIP（netstack_lwip.c、SGNANO_NET_LWIP）か、小さな自前の処理（net.c）
#ifndef SGNANO_NET_NETIF_H
#define SGNANO_NET_NETIF_H

#include <stdbool.h>
#include <stdint.h>

#define LINK_FRAME_MAX 1514u // 送れるイーサネットのフレームの長さ（FCS を除く）

// ---- リンク層（ecm.c）が出す ----
bool link_up(void); // フレームを送受信できる
const uint8_t *link_mac(void);
uint8_t *link_tx_buf(
    void); // 送るフレームを組む場所（LINK_FRAME_MAX バイト）。送信中・リンクが無ければ NULL
bool link_send(
    unsigned
        len); // link_tx_buf に組んだ len バイトを送る（送れなければ false）

// ---- IP 処理が出す（リンク層が呼ぶ）----
void netstack_link(bool up); // リンクが上がった / 下がった
void netstack_input(const uint8_t *frame,
                    unsigned len); // 受け取ったフレーム（呼び出しの間だけ有効）
void netstack_tick(void); // 毎フレーム（時間で動くもの: DHCP・TCP の再送など）
void netstack_describe(
    char *buf, unsigned n); // 状態を短く（例 "192.168.1.23/24 gw 192.168.1.1"）
void netstack_ntp_describe(
    char *buf, unsigned n); // NTP の状態（サーバーと届くか。2026-10-10）
bool netstack_ntp_sync(
    void); // NTP をすぐ合わせ直す（始まっていなければ false）

#endif
