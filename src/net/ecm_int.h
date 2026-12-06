// USB の LAN アダプタ（CDC-ECM）の内部（2026-10-10）。ecm_drv.c（SRAM、TinyUSB からの呼び出し）と ecm.c（フラッシュ、アプリ時間）で共有する
#ifndef SGNANO_NET_ECM_INT_H
#define SGNANO_NET_ECM_INT_H

#include <stdbool.h>
#include <stdint.h>
#include "tusb.h"

#define ECM_FRAME_MAX                                                          \
    1536u // 受信・送信のバッファ（イーサネットのフレーム 1514 バイト + 余裕）
#define AX_RX_MAX                                                              \
    4096u // AX88179 の受信のバッファ（1 回の転送にパケットがまとめて入る。まとめる大きさを 1KB に絞る）

// 機種（2026-10-23）
enum {
    LAN_KIND_RTL_ECM = 0, // RTL8153 など: 構成を CDC-ECM へ切り替えて使う
    LAN_KIND_AX88179 = 1
}; // ASIX AX88179 / 178A: 独自方式のまま（ベンダーの制御転送でレジスタ、受信・送信に独自の頭）

typedef struct {
    volatile bool
        claimed; // 構成 1 の独自方式の口を引き受けた（列挙が終わったら ECM の構成へ切り替える）
    volatile bool gone; // 外れた（ecm.c が片付ける）
    uint8_t daddr;
    uint8_t kind; // LAN_KIND_*
    uint16_t vid, pid;
    uint8_t ax_ep
        [3]
        [7]; // AX88179: 引き受けた口のエンドポイント記述子（割り込み IN・bulk IN・bulk OUT。開くのはアプリ時間）
    uint16_t rx_cap; // rx_buf の大きさ
    uint32_t claimed_ms;
    // ECM の構成で開いたエンドポイント
    uint8_t ep_in, ep_out, ep_int;
    // 制御転送（ecm.c が出す。完了は ecm_ctl_done）
    volatile bool ctl_pending;
    volatile uint8_t ctl_result;
    volatile uint16_t ctl_len;
    // 受信・送信・通知。受信は 64 バイトの固定の受け場（pkt）に 1 パケットずつ受け、フレームのバッファ（rx_buf）へ写す。
    // 受け場がいつでも有効なので、テスト用アプリへ移るときに転送を取り下げなくてよい（RP2350 の HCD は取り下げを実装しておらず、
    // ハードの転送を止めてから出し直すと受信が戻らなかった）。rx_buf が無い間に届いたパケットは捨てる
    uint8_t pkt[64];
    uint16_t frame_len;
    uint8_t *rx_buf, *tx_buf;
    bool rx_psram; // rx_buf を PSRAM（キャッシュの窓）から取った（2026-11-19）
    volatile bool rx_armed, rx_done, tx_busy, int_armed, int_done;
    volatile uint8_t rx_result, tx_result;
    volatile uint16_t rx_len, int_len[2];
    uint32_t rx_retry_ms,
        int_retry_ms; // 再要求が失敗したときの次の再試行（2026-11-05、ASIX で Failed が溢れる対策）
    uint8_t note[2][16]; // 通知（NETWORK_CONNECTION・CONNECTION_SPEED_CHANGE）
    volatile uint8_t int_buf,
        int_ready; // callback writes int_buf, app consumes int_ready
} ecm_drv_t;

extern ecm_drv_t ecm_d;
void ecm_ctl_done(tuh_xfer_t *xfer); // 制御転送の完了（SRAM）
// TinyUSB のクラスドライバ（usbufi.c の usbh_app_driver_get_cb が並べる）
bool ecmdrv_init(void);
bool ecmdrv_deinit(void);
uint16_t ecmdrv_open(uint8_t rhport, uint8_t daddr,
                     tusb_desc_interface_t const *itf, uint16_t max_len);
bool ecmdrv_set_config(uint8_t daddr, uint8_t itf_num);
bool ecmdrv_xfer_cb(uint8_t daddr, uint8_t ep_addr, xfer_result_t result,
                    uint32_t len);
void ecmdrv_close(uint8_t daddr);

#endif
