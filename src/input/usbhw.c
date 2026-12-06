// USB ホストの診断の道具（ハードの状態表示・エラーのクリア・NAK の設定）
// （2026-10-03 のリファクタリングで usbkbd.c から分けた）
//
// 【2026-12-01 マスターの HCD に合わせて片づけ】0.21.0 の RP2 ホストは、全端点を
// EPX のラウンドロビンで回し、`int_ep_addr_ctrl` / `int_ep_ctrl` のハードウェア枠を
// 書かない。そのため、枠を探して書き換える診断（張り直し・停止・間隔の変更・
// epx の直操作）は master では no-op だった。ここでは SIE の状態・エラー記録・
// NAK の設定と、TinyUSB の API でできる取り下げだけを残す。

#include "input/usbkbd.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"
#include "hardware/structs/usb.h"

// ホストのハードウェア状態を出す。レポートが止まったときの切り分け用:
//   sie_status の印、エラー記録、NAK の設定、SOF が進んでいるか。
// 割り込み端点の一覧は HCD の端点プールから出す（F8 と同じ `usbdiag_int_ep_line`）。
void usbkbd_print_hw(void) {
    printf(
        "[hw] sie_status=%08x sie_ctrl=%08x inte=%08x ints=%08x buf_status=%08x"
        " int_ep_ctrl=%08x irqs=%u\n",
        (unsigned)usb_hw->sie_status, (unsigned)usb_hw->sie_ctrl,
        (unsigned)usb_hw->inte, (unsigned)usb_hw->ints,
        (unsigned)usb_hw->buf_status, (unsigned)usb_hw->int_ep_ctrl,
        (unsigned)usbkbd_usb_irqs);
    // RP2350 で増えたレジスタ。HCD は触っていないので、記録が残っていれば
    // ハード側で何かが起きた印として見られる。
    printf(
        "[hw] ep_rx_error=%08x ep_tx_error=%08x ep_nak_stall_status=%08x sm_state=%08x\n",
        (unsigned)usb_hw->ep_rx_error, (unsigned)usb_hw->ep_tx_error,
        (unsigned)usb_hw->ep_nak_stall_status, (unsigned)usb_hw->sm_state);
    printf(
        "[hw] nak_poll=%08x (delay_fs=%u delay_ls=%u retry=%u stop_epx_on_nak=%u stopped=%u)\n",
        (unsigned)usb_hw->nak_poll,
        (unsigned)((usb_hw->nak_poll & USB_NAK_POLL_DELAY_FS_BITS) >>
                   USB_NAK_POLL_DELAY_FS_LSB),
        (unsigned)((usb_hw->nak_poll & USB_NAK_POLL_DELAY_LS_BITS) >>
                   USB_NAK_POLL_DELAY_LS_LSB),
        (unsigned)((((usb_hw->nak_poll & USB_NAK_POLL_RETRY_COUNT_HI_BITS) >>
                     USB_NAK_POLL_RETRY_COUNT_HI_LSB)
                    << 6) |
                   ((usb_hw->nak_poll & USB_NAK_POLL_RETRY_COUNT_LO_BITS) >>
                    USB_NAK_POLL_RETRY_COUNT_LO_LSB)),
        (unsigned)((usb_hw->nak_poll & USB_NAK_POLL_STOP_EPX_ON_NAK_BITS) ? 1
                                                                          : 0),
        (unsigned)((usb_hw->nak_poll & USB_NAK_POLL_EPX_STOPPED_ON_NAK_BITS)
                       ? 1
                       : 0));
    // SOF（フレーム番号）が進んでいるか。止まっていれば何も来ないのは当然ということになる。
    const uint32_t sof0 = ((usb_hw->sof_rd & 0x7FF));
    busy_wait_us(3000); // 3ms = 3フレームぶん
    const uint32_t sof1 = ((usb_hw->sof_rd & 0x7FF));
    printf("[hw] sof %u -> %u (%s)\n", (unsigned)sof0, (unsigned)sof1,
           ((sof0 == sof1) ? "STOPPED" : "running"));
    // 0.21.0 の HCD はハードウェアの割り込み枠を使わない。開いている端点は
    // HCD のプール（F8 と同じ並び）から出す。EP0 は出さない。
    for (unsigned i = 0; (i < 16u); (i++)) {
        char line[160];
        usbdiag_int_ep_line(i, line, sizeof line);
        printf("[hw] %s\n", line);
        if ((strstr(line, "(free)") || strstr(line, "not readable")))
            break;
    }
}

// NAK のときの再試行の設定を変える（RP2350 固有の切り分け用）。
// HCD もこのレジスタを使うので、ふだんは触らない。
void usbkbd_set_nak_poll(unsigned retry, unsigned delay_us) {
    const uint32_t v =
        ((((((delay_us & 0x3FF) << USB_NAK_POLL_DELAY_FS_LSB) |
            ((delay_us & 0x3FF) << USB_NAK_POLL_DELAY_LS_LSB)) |
           ((retry & 0x3F) << USB_NAK_POLL_RETRY_COUNT_LO_LSB)) |
          (((retry >> 6) & 0xF) << USB_NAK_POLL_RETRY_COUNT_HI_LSB)));
    printf("[hw] nak_poll %08x -> %08x (retry=%u delay=%uus)\n",
           (unsigned)usb_hw->nak_poll, (unsigned)v, retry, delay_us);
    usb_hw->nak_poll = v;
}

void usbkbd_clear_ep_errors(void) {
    const uint32_t rx = usb_hw->ep_rx_error, tx = usb_hw->ep_tx_error;
    const uint32_t ns = usb_hw->ep_nak_stall_status;
    usb_hw->ep_rx_error = 0xFFFFFFFFu; // 各フィールドに書くとリセットされる
    usb_hw->ep_tx_error = 0xFFFFFFFFu;
    usb_hw->ep_nak_stall_status = 0xFFFFFFFFu;
    printf("[hw] cleared: ep_rx_error %08x -> %08x, ep_tx_error %08x -> %08x,"
           " nak_stall %08x -> %08x\n",
           (unsigned)rx, (unsigned)usb_hw->ep_rx_error, (unsigned)tx,
           (unsigned)usb_hw->ep_tx_error, (unsigned)ns,
           (unsigned)usb_hw->ep_nak_stall_status);
}

// 出したまま返らない転送を TinyUSB から取り下げる。HCD は打ち切りを自前で
// 実装している（EPX の状態機械を持ち、転送中のトランザクションが終わるのを
// 待ってから次へ渡す）。0.18.0 のようにハードウェアを直に止めると、EPX の
// 状態とバッファを HCD の知らないうちに壊すので、触らない。
bool usbkbd_cancel_xfer(uint8_t daddr, uint8_t ep_addr) {
    return tuh_edpt_abort_xfer(daddr, ep_addr);
}
