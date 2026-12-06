// USB の LAN アダプタ（CDC-ECM）の、TinyUSB から呼ばれる部分（2026-10-10）。USB の処理の中で動くので SRAM に置き、小さく保つ。
// 手順（構成の切り替え・MAC・エンドポイント）と IP の処理はアプリ時間の ecm.c（フラッシュ）。
//
// RTL8153 は構成 1 が Realtek 独自の方式（クラス FFh。TinyUSB に無い）、ほかの構成に CDC-ECM を持つ。TinyUSB は構成 1 しか選ばない
// （usbh.c の CONFIG_NUM）ので、構成 1 の独自方式の口をここで引き受け、列挙が終わってから ecm.c が SET_CONFIGURATION で ECM へ切り替える。
// 引き受けた口のエンドポイント（81 / 02 / 83）は TinyUSB がこのドライバに結び付けるので、ECM の構成でも同じ番号なら完了がここへ来る
#include "net/ecm_int.h"
#include "net/ecm.h"
#include "host/usbh_pvt.h"
#include "pico/stdlib.h"
#include <string.h>

ecm_drv_t ecm_d;

// ECM へ切り替えて使う機器（構成 1 が独自方式のもの）
static bool switchable(uint16_t vid, uint16_t pid) {
    return (((vid == 0x0BDA) &&
             (((pid == 0x8152) || (pid == 0x8153)) || (pid == 0x8156))));
}
// ASIX AX88179 / AX88178A（2026-10-23）。独自方式の口をそのまま使う（ecm.c がベンダーの制御転送で初期化）
static bool ax88179(uint16_t vid, uint16_t pid) {
    return (((vid == 0x0B95) && ((pid == 0x1790) || (pid == 0x178A))));
}

void ecm_ctl_done(tuh_xfer_t *xfer) {
    ecm_d.ctl_result = (uint8_t)xfer->result;
    ecm_d.ctl_len = (uint16_t)xfer->actual_len;
    ecm_d.ctl_pending = false;
}

bool ecmdrv_init(void) {
    return true;
}
bool ecmdrv_deinit(void) {
    return true;
}

// このインタフェースの記述子の塊の長さ。0.21.0 のクラスドライバの open は「消費した長さ」を返す（2026-11-30）。
static uint16_t interface_block_len(const tusb_desc_interface_t *itf,
                                    uint16_t max_len) {
    const uint8_t *start = (const uint8_t *)itf;
    const uint8_t *end = ((start + max_len));
    const uint8_t num = itf->bInterfaceNumber;
    const uint8_t *p = ((start + (itf->bLength ? itf->bLength : 9u)));
    while ((((p + 2) <= end) && (p[0] >= 2u))) {
        if ((p[1] == TUSB_DESC_INTERFACE)) {
            const tusb_desc_interface_t *i2 = (const tusb_desc_interface_t *)p;
            if ((i2->bInterfaceNumber != num))
                break;
        }
        p += p[0];
    }
    return (uint16_t)(p - start);
}

uint16_t ecmdrv_open(uint8_t rhport, uint8_t daddr,
                     tusb_desc_interface_t const *itf, uint16_t max_len) {
    (void)rhport;
    if ((ecm_d.claimed || ecm_d.gone))
        return 0; // 1 台だけ（片付けが済むまで次は受けない）
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(daddr, (&vid), (&pid));
    if ((itf->bInterfaceClass != 0xFF))
        return 0;
    if (switchable(vid, pid))
        ecm_d.kind = LAN_KIND_RTL_ECM;
    else if (ax88179(vid, pid)) {
        // 口の後ろのエンドポイント記述子を控える（開くのはアプリ時間。TinyUSB はこの口のエンドポイントをこのドライバに結び付ける）
        memset(ecm_d.ax_ep, 0, sizeof ecm_d.ax_ep);
        const uint8_t *p = (((const uint8_t *)itf + itf->bLength)),
                      *end = (((const uint8_t *)itf + max_len));
        while (((((p + 2) <= end) && (p[0] >= 2u)) &&
                (p[1] != TUSB_DESC_INTERFACE))) {
            if (((p[1] == TUSB_DESC_ENDPOINT) && (p[0] >= 7u))) {
                const uint8_t type = ((p[3] & 3u)), in = ((p[2] & 0x80u));
                const int k =
                    ((((type == TUSB_XFER_INTERRUPT) && in)
                          ? 0
                          : ((type == TUSB_XFER_BULK) ? (in ? 1 : 2) : -1)));
                if (((k >= 0) && (!ecm_d.ax_ep[k][0])))
                    memcpy(ecm_d.ax_ep[k], p, 7);
            }
            p += p[0];
        }
        if (((!ecm_d.ax_ep[1][0]) || (!ecm_d.ax_ep[2][0])))
            return 0;
        ecm_d.kind = LAN_KIND_AX88179;
    } else
        return 0;
    ecm_d.daddr = daddr;
    ecm_d.vid = vid;
    ecm_d.pid = pid;
    ecm_d.ep_in = ((ecm_d.ep_out = ((ecm_d.ep_int = 0))));
    ecm_d.rx_armed =
        ((ecm_d.rx_done =
              ((ecm_d.tx_busy =
                    ((ecm_d.int_armed = ((ecm_d.int_done = false))))))));
    ecm_d.rx_retry_ms = ((ecm_d.int_retry_ms = 0));
    ecm_d.ctl_pending = false;
    ecm_d.claimed_ms = to_ms_since_boot(get_absolute_time());
    ecm_d.claimed = true;
    return interface_block_len(itf, max_len);
}

bool ecmdrv_set_config(uint8_t daddr, uint8_t itf_num) {
    // 列挙を先に終わらせる（ここで制御転送を出すと塞がっている。usbufi と同じ）。切り替えは ecm.c がアプリ時間に
    usbh_driver_set_config_complete(daddr, itf_num);
    return true;
}

bool ecmdrv_xfer_cb(uint8_t daddr, uint8_t ep_addr, xfer_result_t result,
                    uint32_t len) {
    if (((!ecm_d.claimed) || (daddr != ecm_d.daddr)))
        return true;
    if (((ep_addr == ecm_d.ep_in) && ecm_d.ep_in)) {
        ecm_d.rx_armed = false;
        if ((result != XFER_RESULT_SUCCESS)) {
            ecm_d.frame_len = 0;
            return true;
        } // 出し直しはアプリ時間から
        if (((!ecm_d.rx_buf) || ecm_d.rx_done))
            return true; // 受け取る所が無い（テスト用アプリの間）・前のフレームを処理中: 捨てる
        if (((ecm_d.frame_len + len) <= ecm_d.rx_cap))
            memcpy((ecm_d.rx_buf + ecm_d.frame_len), ecm_d.pkt, len);
        if (((ecm_d.frame_len + len) <= 0xFFFFu))
            ecm_d.frame_len = (uint16_t)(ecm_d.frame_len + len);
        if ((len <
             sizeof ecm_d
                 .pkt)) { // 短いパケット（0 バイトも）で転送の終わり（AX88179 は複数のパケットがまとめて入る）
            ecm_d.rx_len =
                (((ecm_d.frame_len <= ecm_d.rx_cap) ? ecm_d.frame_len : 0u));
            ecm_d.frame_len = 0;
            ecm_d.rx_result = (uint8_t)result;
            ecm_d.rx_done = true; // 処理はアプリ時間（終わったら出し直す）
            return true;
        }
        ecm_d.rx_armed = true; // フレームの途中: すぐ次のパケットを
        if ((!usbh_edpt_xfer(daddr, ecm_d.ep_in, ecm_d.pkt, sizeof ecm_d.pkt)))
            ecm_d.rx_armed = false;
    } else if (((ep_addr == ecm_d.ep_out) && ecm_d.ep_out)) {
        ecm_d.tx_result = (uint8_t)result;
        ecm_d.tx_busy = false;
    } else if (((ep_addr == ecm_d.ep_int) && ecm_d.ep_int)) {
        const uint8_t b = ecm_d.int_buf;
        ecm_d.int_len[b] = (uint16_t)len;
        // note[b] is already the DMA destination for this completion.
        ecm_d.int_ready = b;
        ecm_d.int_done = true;
        ecm_d.int_buf = (uint8_t)(b ^ 1u);
        // Re-arm immediately; the app consumes the completed slot.  Double buffering
        // keeps the notification pipe from staying idle for a whole video frame.
        ecm_d.int_armed =
            usbh_edpt_xfer(daddr, ecm_d.ep_int, ecm_d.note[ecm_d.int_buf],
                           sizeof ecm_d.note[0]);
        // 失敗したら次のアプリ時間で連続して出し直さない（毎フレーム Failed が溢れて表示を圧迫する。2026-11-05）
        if ((!ecm_d.int_armed))
            ecm_d.int_retry_ms =
                ((to_ms_since_boot(get_absolute_time()) + 1000u));
    }
    return true;
}

void ecmdrv_close(uint8_t daddr) {
    if (((!ecm_d.claimed) || (daddr != ecm_d.daddr)))
        return;
    ecm_d.claimed = false;
    ecm_d.rx_armed = ((ecm_d.int_armed = ((ecm_d.tx_busy = false))));
    ecm_d.ctl_pending = false;
    ecm_d.gone = true;
}
