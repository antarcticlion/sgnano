// USB MIDI ホスト（2026-11-11）。説明は midi_usb_host.h。
// TinyUSB の app driver として usbufi.c の app_drivers[] に並べる、最小の MIDI クラスドライバ。
#include <stdio.h>
#include "midi/midi_usb_host.h"
#include <string.h>

#include "tusb.h"
#include "host/usbh.h"
#include "host/usbh_pvt.h"
#include "common/tusb_private.h"
#include "class/audio/audio.h"
#include "class/midi/midi.h"
#include "midi/midi.h"
#include "input/usbkbd.h"

#if SGNANO_MIDI_USB_HOST

#ifndef CFG_TUH_MIDI_RX_BUFSIZE
#define CFG_TUH_MIDI_RX_BUFSIZE 128
#endif
#ifndef CFG_TUH_MIDI_TX_BUFSIZE
#define CFG_TUH_MIDI_TX_BUFSIZE 128
#endif

typedef struct {
    uint8_t daddr, itf_num;
    bool mounted, rx_open, tx_open;
    tu_edpt_stream_t rx, tx;
} midi_usb_state_t;

static midi_usb_state_t H;
// 切り分け用の数（2026-11-15、遠隔コマンド MIDISTAT）: 受けの完了・届いたバイト・受けの出し直し・受けの失敗
static volatile uint32_t st_rx_cb, st_rx_bytes, st_rearm, st_rx_err,
    st_pkt_zero, st_pkt_msg;
static uint8_t st_last[4][4]; // 先頭が 0 でない最後の 4 つの小包
static uint8_t rx_ff[CFG_TUH_MIDI_RX_BUFSIZE], tx_ff[CFG_TUH_MIDI_TX_BUFSIZE];
static uint8_t rx_epbuf[64], tx_epbuf[64];

// 書き手（シーケンサー・言語・SGX のタスク）が作った 4 バイトパケットを、USB のタスクが送る。TinyUSB には USB の
// タスクからだけ触る。書き手は複数あり、どれも入れ替わりうるので、環は usb_lock の中で触る（2026-11-13 精査:
// 2 つのタスクが同時に tx_head を進めて 1 つのパケットを潰すことがあった）。1 回の midi_usb_host_write は鍵を持ったまま
// 入れるので、SysEx の小包がほかの書き手のものと混ざらない
#define USB_PKT_RING 64u
static volatile uint8_t tx_pkt[USB_PKT_RING][4];
static volatile unsigned tx_head, tx_tail;
static volatile bool usb_tx_ready;

static bool tx_push(const uint8_t pkt[4]) { // 鍵の中で呼ぶ
    const unsigned next = (((tx_head + 1u) % USB_PKT_RING));
    if ((next == tx_tail))
        return false;
    tx_pkt[tx_head][0] = pkt[0];
    tx_pkt[tx_head][1] = pkt[1];
    tx_pkt[tx_head][2] = pkt[2];
    tx_pkt[tx_head][3] = pkt[3];
    __dmb();
    tx_head = next;
    return true;
}

bool midih_init(void) {
    memset((&H), 0, sizeof H);
    tx_head = ((tx_tail = 0));
    usb_tx_ready = false;
    (void)tu_edpt_stream_init((&H.rx), true, false, false, rx_ff, sizeof rx_ff,
                              rx_epbuf);
    (void)tu_edpt_stream_init((&H.tx), true, true, false, tx_ff, sizeof tx_ff,
                              tx_epbuf);
    return true;
}

bool midih_deinit(void) {
    tu_edpt_stream_deinit((&H.rx));
    tu_edpt_stream_deinit((&H.tx));
    return true;
}

// 【2026-11-13 精査】以前は最後に memset(&H, 0, ...) していて、ストリームの FIFO と受け場の指しも消えた。
// 次の機器で tu_edpt_stream_open が中身の無いストリームを開き、受けた所で NULL へ書いていた。ストリームは閉じて
// 中身を空にするだけにし、機器の印だけを戻す
void midih_close(uint8_t daddr) {
    if ((H.daddr != daddr))
        return;
    tu_edpt_stream_close((&H.rx));
    tu_edpt_stream_close((&H.tx));
    (void)tu_edpt_stream_clear((&H.rx));
    (void)tu_edpt_stream_clear((&H.tx));
    usb_tx_ready = false;
    tx_head = ((tx_tail = 0)); // 抜けた機器への残りを次の機器へ送らない
    if (H.mounted)
        printf("[midi] USB MIDI closed: addr=%u\n", (unsigned)daddr);
    H.daddr = 0;
    H.itf_num = 0;
    H.mounted = ((H.rx_open = ((H.tx_open = false))));
}
uint8_t midi_usb_daddr(void) {
    return ((H.mounted ? H.daddr : 0u));
} // 引き受けている機器（F10 の一覧、2026-11-15）

uint16_t midih_open(uint8_t rhport, uint8_t daddr,
                    const tusb_desc_interface_t *itf_desc, uint16_t max_len) {
    (void)rhport;
    if ((itf_desc->bInterfaceClass != TUSB_CLASS_AUDIO))
        return 0;
    // 1 台だけ扱う。もう引き受けている機器があれば、ほかの AUDIO の口（同じ機器の 2 つ目を含む）は断る
    // （2026-11-13 精査: 以前はどの AUDIO の口でも H を書き直し、使っている MIDI の機器の状態を壊した）
    if ((H.daddr != 0u))
        return 0;
    const uint8_t *start = (const uint8_t *)itf_desc;
    const uint8_t *p = start;
    const uint8_t *end = ((start + max_len));
    const uint8_t *midi_end = NULL;
    bool in_midi = false, found = false;
    uint8_t itf_num = 0;
    H.itf_num = 0;
    H.rx_open = ((H.tx_open = false));
    H.mounted = false;
    while (((p + 2u) <= end)) {
        const uint8_t len = p[0], type = p[1];
        if ((!len))
            break;
        if (((type == TUSB_DESC_INTERFACE) &&
             ((p + sizeof(tusb_desc_interface_t)) <= end))) {
            const tusb_desc_interface_t *itf = (const tusb_desc_interface_t *)p;
            const bool midi_itf =
                (((itf->bInterfaceClass == TUSB_CLASS_AUDIO) &&
                  (itf->bInterfaceSubClass == AUDIO_SUBCLASS_MIDI_STREAMING)));
            if ((in_midi && (!midi_itf))) {
                midi_end = p;
                break;
            } // 次の口が始まった: ここまでが MIDI の塊
            in_midi = midi_itf;
            if (in_midi) {
                itf_num = itf->bInterfaceNumber;
                found = true;
            }
        } else if ((((type == TUSB_DESC_ENDPOINT) && in_midi) &&
                    ((p + sizeof(tusb_desc_endpoint_t)) <= end))) {
            const tusb_desc_endpoint_t *ep = (const tusb_desc_endpoint_t *)p;
            if (((ep->bmAttributes.xfer == TUSB_XFER_BULK) &&
                 tuh_edpt_open(daddr, ep))) {
                if ((tu_edpt_dir(ep->bEndpointAddress) == TUSB_DIR_IN)) {
                    tu_edpt_stream_open((&H.rx), daddr, ep,
                                        tu_edpt_packet_size(ep));
                    H.rx_open = true;
                } else {
                    tu_edpt_stream_open((&H.tx), daddr, ep,
                                        tu_edpt_packet_size(ep));
                    H.tx_open = true;
                }
            }
        }
        if (((p + len) > end))
            break;
        p += len;
    }
    if ((!midi_end))
        midi_end = (((p <= end) ? p : end));
    if (((!found) || ((!H.rx_open) && (!H.tx_open)))) {
        if (H.rx_open)
            tu_edpt_stream_close((&H.rx));
        if (H.tx_open)
            tu_edpt_stream_close((&H.tx));
        H.rx_open = ((H.tx_open = false));
        return 0;
    }
    H.itf_num = itf_num;
    H.daddr = daddr;
    return (
        uint16_t)(midi_end -
                  start); // 消費した記述子の長さ（0.21.0 のクラスドライバの約束）
}

bool midih_set_config(uint8_t daddr, uint8_t itf_num) {
    if ((H.daddr != daddr))
        return false;
    if ((!H.mounted)) {
        H.mounted = true;
        printf("[midi] USB MIDI mounted: addr=%u itf=%u in=%d out=%d\n",
               (unsigned)daddr, (unsigned)itf_num, H.rx_open, H.tx_open);
        usb_tx_ready = H.tx_open;
        if (H.rx_open)
            (void)tu_edpt_stream_read_xfer((&H.rx));
    }
    usbh_driver_set_config_complete(daddr, itf_num);
    return true;
}

bool midih_xfer_cb(uint8_t daddr, uint8_t ep_addr, xfer_result_t result,
                   uint32_t xferred_bytes) {
    if ((H.daddr != daddr))
        return false;
    if ((result != XFER_RESULT_SUCCESS)) {
        if (((ep_addr == H.rx.ep_addr) && H.rx_open)) {
            st_rx_err++;
            (void)tu_edpt_stream_read_xfer((&H.rx));
        }
        return true;
    }
    if ((H.rx_open && (ep_addr == H.rx.ep_addr))) {
        st_rx_cb++;
        st_rx_bytes += xferred_bytes;
        tu_edpt_stream_read_xfer_complete((&H.rx), xferred_bytes);
        uint8_t pkt[4];
        while ((tu_edpt_stream_read_available((&H.rx)) >= 4)) {
            if ((tu_edpt_stream_read((&H.rx), pkt, 4) != 4))
                break;
            if (((((pkt[0] == 0) && (pkt[1] == 0)) && (pkt[2] == 0)) &&
                 (pkt[3] == 0)))
                st_pkt_zero++;
            else {
                st_pkt_msg++;
                memmove(st_last[1], st_last[0], 12);
                memcpy(st_last[0], pkt, 4);
            }
            const uint8_t cin = ((pkt[0] & 0x0F));
            unsigned n = 0;
            switch (cin) {
            case 0x04:
            case 0x07:
            case 0x08:
            case 0x09:
            case 0x0A:
            case 0x0B:
            case 0x0E:
                n = 3;
                break;
            case 0x06:
            case 0x0C:
            case 0x0D:
                n = 2;
                break;
            case 0x05:
            case 0x0F:
                n = 1;
                break;
            default:
                n = 0;
                break;
            }
            for (unsigned i = 0; (i < n); (i++))
                midi_usb_rx_byte(pkt[(1 + i)]);
        }
        (void)tu_edpt_stream_read_xfer((&H.rx));
    } else if ((H.tx_open && (ep_addr == H.tx.ep_addr))) {
        if ((0 == tu_edpt_stream_write_xfer((&H.tx))))
            (void)tu_edpt_stream_write_zlp_if_needed((&H.tx), xferred_bytes);
    }
    return true;
}

bool midi_usb_host_mounted(void) {
    return H.mounted;
}

void midi_usb_host_task(void) {
    // 受けの転送が出ていなければ出し直す（2026-11-15）: つながったときの 1 回目は、USB メモリの裏読みと重なると「塞がっている」で
    // 断られ（当時の usbfix の __wrap_hcd_edpt_xfer。【訂正 2026-12-04】マスターでは包みは外した）、そのまま受けの口が閉じていた。断られた端点は TinyUSB が印を下ろすので出し直せる
    if (((H.mounted && H.rx_open) &&
         (!usbh_edpt_busy(H.daddr, H.rx.ep_addr)))) {
        st_rearm++;
        (void)tu_edpt_stream_read_xfer((&H.rx));
    }
    if (((!H.mounted) || (!H.tx_open)))
        return;
    for (;;) {
        uint8_t pkt[4];
        const bool any = ((tx_tail != tx_head));
        if (any) {
            pkt[0] = tx_pkt[tx_tail][0];
            pkt[1] = tx_pkt[tx_tail][1];
            pkt[2] = tx_pkt[tx_tail][2];
            pkt[3] = tx_pkt[tx_tail][3];
        }
        if ((!any))
            break;
        if ((tu_edpt_stream_write((&H.tx), pkt, 4) != 4))
            break; // TinyUSB は鍵の外で（USB のタスクだけ）
        (void)tu_edpt_stream_write_xfer((&H.tx));
        if ((tx_tail != tx_head))
            tx_tail = (((tx_tail + 1u) %
                        USB_PKT_RING)); // close が空にしていれば進めない
    }
}

static unsigned host_write_locked(const uint8_t *buf, unsigned len);
unsigned midi_usb_host_write(const uint8_t *buf, unsigned len) {
    if ((((!buf) || (!len)) || (!usb_tx_ready)))
        return 0;
    // 環は USB のタスク（アプリのループが usb_lock を持っている）が読む。書き手も同じ鍵を持つ。
    // スピンロックは空きが無いので（No spinlocks are available）、usb_lock で排他する。
    usb_lock();
    const unsigned n = ((usb_tx_ready ? host_write_locked(buf, len) : 0u));
    usb_unlock();
    return n;
}

static unsigned host_write_locked(const uint8_t *buf, unsigned len) {
    unsigned i = 0, sent = 0;
    while ((i < len)) {
        const uint8_t st = buf[i];
        if ((!(st & 0x80u))) {
            i++;
            continue;
        } // 最初のバイトはステータスだけ扱う
        const uint8_t hi = ((st & 0xF0u));
        if (((hi >= 0x80u) && (hi <= 0xE0u))) {
            const unsigned n = ((((hi == 0xC0u) || (hi == 0xD0u)) ? 2u : 3u));
            if (((i + n) > len))
                break;
            const uint8_t pkt[4] = {(uint8_t)(hi >> 4), st, buf[(i + 1)],
                                    (((n > 2u) ? buf[(i + 2)] : 0u))};
            if ((!tx_push(pkt)))
                break;
            i += n;
            sent += n;
        } else if ((st == 0xF0u)) {
            // SysEx は F7 までを 3 バイトずつに分ける（終端だけ 1〜3 バイト、CIN 5/6/7）。
            unsigned j = ((i + 1u));
            while (((j < len) && (buf[j] != 0xF7u)))
                j++;
            const bool complete = ((j < len));
            const unsigned end = ((complete ? (j + 1u) : len));
            bool ok = true;
            unsigned p = i;
            while ((p < end)) {
                const unsigned chunk = ((((end - p) >= 3u) ? 3u : (end - p)));
                const uint8_t cin = (((complete && ((p + chunk) == end))
                                          ? (uint8_t)(0x04u + chunk)
                                          : 0x04u));
                const uint8_t pkt[4] = {cin, buf[p],
                                        (((chunk > 1u) ? buf[(p + 1)] : 0u)),
                                        (((chunk > 2u) ? buf[(p + 2)] : 0u))};
                if ((!tx_push(pkt))) {
                    ok = false;
                    break;
                }
                p += chunk;
            }
            sent += ((p - i));
            if ((!ok))
                break;
            i = end;
        } else {
            // System common は決められた長さ、real-time は 1 バイトで送る。
            unsigned n = 1;
            uint8_t cin = 0x0Fu;
            if ((st == 0xF1u)) {
                n = 2;
                cin = 0x02u;
            } else if ((st == 0xF2u)) {
                n = 3;
                cin = 0x03u;
            } else if ((st == 0xF3u)) {
                n = 2;
                cin = 0x02u;
            } else if ((st == 0xF6u))
                cin = 0x05u;
            else if ((st == 0xF7u))
                cin = 0x05u;
            if (((i + n) > len))
                break;
            const uint8_t pkt[4] = {cin, st, (((n > 1u) ? buf[(i + 1)] : 0u)),
                                    (((n > 2u) ? buf[(i + 2)] : 0u))};
            if ((!tx_push(pkt)))
                break;
            i += n;
            sent += n;
        }
    }
    return sent;
}

// このドライバは usbufi.c の app_drivers[] から登録する（2026-11-18）。
// ここで usbh_app_driver_get_cb を定義すると、usbufi.c の UFI / ECM と同じ弱い記号になり、
// リンカが片方だけを採る。MIDI を足したとき、ECM（LAN）と UFI が登録されなくなった。

#else
bool midi_usb_host_mounted(void) {
    return false;
}
unsigned midi_usb_host_write(const uint8_t *buf, unsigned len) {
    (void)buf;
    (void)len;
    return 0;
}
void midi_usb_host_task(void) {
}
uint8_t midi_usb_daddr(void) {
    return 0u;
}
void midi_usb_host_stat(char *buf, unsigned n) {
    if (n)
        buf[0] = 0;
}
#endif

#if SGNANO_MIDI_USB_HOST
// 切り分け用（遠隔コマンド MIDISTAT、2026-11-15）
void midi_usb_host_stat(char *buf, unsigned n) {
    const int k = snprintf(
        buf, n,
        "mounted=%d addr=%u in=%d out=%d rx_cb=%lu rx_bytes=%lu rearm=%lu rx_err=%lu busy=%d zero=%lu msg=%lu last=",
        H.mounted, (unsigned)H.daddr, H.rx_open, H.tx_open,
        (unsigned long)st_rx_cb, (unsigned long)st_rx_bytes,
        (unsigned long)st_rearm, (unsigned long)st_rx_err,
        ((H.mounted && H.rx_open) ? (int)usbh_edpt_busy(H.daddr, H.rx.ep_addr)
                                  : -1),
        (unsigned long)st_pkt_zero, (unsigned long)st_pkt_msg);
    for (unsigned i = 0;
         (((i < 4) && (k > 0)) && (((unsigned)k + (12u * (i + 1u))) < n));
         (i++))
        snprintf(((buf + k) + (12 * i)), ((n - (unsigned)k) - (12u * i)),
                 "%02X%02X%02X%02X ", st_last[i][0], st_last[i][1],
                 st_last[i][2], st_last[i][3]);
}
#endif
