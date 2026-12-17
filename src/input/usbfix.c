// TinyUSB のホスト（マスター、2026-11-30〜）の回避と見張り。SDK と TinyUSB は変えず、リンカの `--wrap` で包む。
// 【2026-12-04 整理】0.18.0 用の回避（EP0 の開き直し・epx の裏読み・空のデータ段の出し直し・RX_TIMEOUT の受け口・
// 割り込みの枠の後始末）は、マスターでは働かないので消した。いま働いているもの:
//   - `hcd_edpt_open` … 使わない割り込み OUT を開かない（端点プールの枠を食わない）
//   - `hcd_setup_send` … 制御転送の最中の印と、最後の SETUP の控え（見張り・SET_ADDRESS の救済・ハブの張り直しが見る）
//   - `tuh_control_xfer` … ハブ記述子の要求に種別（0x29）を入れる・GET_DESCRIPTOR の受け場を 0 で埋める
//   - `hcd_event_handler` … 同じポートの古い機器を外す・1a40:0101 のハブの待ち・SET_ADDRESS の救済・最中の印を下ろす
//   - `hcd_device_close` … 止まった場所の印（crumb）
// ほかに、列挙の assert の後始末（usblog_assert_hook）とハブの見張りの張り直し、USB の出来事の記録。

#include <stdio.h>
#include <string.h>
#include "tusb.h"
#include "host/hcd.h"
#include "host/hub.h"
#include "host/usbh_pvt.h" // usbh_edpt_busy（ハブの見張りの張り直し、2026-10-23）
#include "class/hid/hid_host.h" // tuh_hid_interface_protocol（STALL した HID の種類を見る。2026-11-05）
#include "pico/time.h"
#include "hardware/sync.h"
#include "hardware/irq.h"
#include "hardware/structs/usb.h"
#include "hardware/structs/usb_dpram.h"
#include "input/usblog.h"
#include "input/usbkbd.h"

// ---- USB の出来事の記録（2026-10-24、切り分け用）----
// "ep 80 was already available" の panic の手前で何があったかを見るため、直近 64 件の出来事を再起動をまたいで残る RAM に書く。
// 次の起動で usbtrace_prev に写す（SWD で読む: scripts は build/tmp/utrace.py）。1 件 12 バイト
typedef struct {
    uint32_t us;
    uint8_t kind, addr, ep, flags;
    uint16_t len, extra;
} usbtrace_ent_t;
#define USBTRACE_N 64u
typedef struct {
    uint32_t magic, n;
    usbtrace_ent_t e[USBTRACE_N];
} usbtrace_t;
static usbtrace_t __uninitialized_ram(usbtrace_keep);
usbtrace_t usbtrace_prev;
// 【2026-12-04、監査・低】usbtrace_stale（割り込みの枠の AVAILABLE の残りの写し）は、
// マスターで書き手が無くなったので消した（約 776 B の BSS）
usbtrace_t
    usbtrace_enum; // 列挙を打ち切ったときの写し（最初の 1 回。2026-10-24、列挙の失敗の切り分け）
static void ut(uint8_t kind, uint8_t addr, uint8_t ep, uint16_t len,
               uint16_t extra);
void usbtrace_boot(void) {
    if ((usbtrace_keep.magic == 0x55545243u))
        usbtrace_prev = usbtrace_keep;
    else
        memset((&usbtrace_prev), 0, sizeof usbtrace_prev);
    memset((&usbtrace_keep), 0, sizeof usbtrace_keep);
    usbtrace_keep.magic = 0x55545243u;
}

// 制御転送の最中（下の「制御転送の最中」の節、2026-10-24）
volatile bool usbfix_ctrl_busy;

// 【SIE 共有ハンドシェイクラッチ（issue #3533）】0.18.0 では制御転送の間だけ割り込み EP の
// ポーリングを止めていた。0.21.0 は epx_save_context / epx_switch_ep / HAS_STOP_EPX_ON_NAK で
// この競合を自前で処理するので、止める必要が無い。何もしない（2026-12-01 に空の関数も消した）。

void usbfix_ctrl_done(void) {
    usbfix_ctrl_busy = false;
}
void usbfix_trace(uint8_t kind, uint8_t addr, uint8_t ep, uint16_t len,
                  uint16_t extra);
static void ut(uint8_t kind, uint8_t addr, uint8_t ep, uint16_t len,
               uint16_t extra) {
    if ((usbtrace_keep.magic != 0x55545243u))
        return;
    const uint32_t irq = save_and_disable_interrupts();
    usbtrace_ent_t *e = (&usbtrace_keep.e[((usbtrace_keep.n++) % USBTRACE_N)]);
    e->us = time_us_32();
    e->kind = kind;
    e->addr = addr;
    e->ep = ep;
    e->len = len;
    e->extra = extra;
    e->flags = (uint8_t)(((usbfix_ctrl_busy ? 2u : 0u) |
                          (get_core_num() ? 0x10u : 0u)) |
                         ((__get_current_exception() != 0) ? 0x20u : 0u));
    restore_interrupts(irq);
}
void usbfix_trace(uint8_t kind, uint8_t addr, uint8_t ep, uint16_t len,
                  uint16_t extra) {
    ut(kind, addr, ep, len, extra);
} // ほかのファイルから（0x30 打ち切り）

#ifndef CFG_TUH_DEVICE_MAX
#define CFG_TUH_DEVICE_MAX 4
#endif
#ifndef CFG_TUH_HUB
#define CFG_TUH_HUB 0
#endif


bool __real_hcd_edpt_open(uint8_t rhport, uint8_t dev_addr,
                          tusb_desc_endpoint_t const *ep_desc);
bool __real_hcd_setup_send(uint8_t rhport, uint8_t dev_addr,
                           uint8_t const setup_packet[8]);

// ---- 使わない割り込み OUT を開かない（2026-09-26） ----
//
// 【実測】RP2350 のホストは**割り込みエンドポイントを8本しか持てない**
// （`usb_hw->int_ep_addr_ctrl[8]`）。ハブが1本ずつ使い、OUT を持つ HID は1台で2本使う。
// パッド3台 + ハブ2段で**ちょうど 8/8 を使い切った**。しかもそのうち2本は、
// **一度も使わない OUT**（DualShock 3 と F310）だった。
//
// 出力レポートに割り込み OUT が本当に要るのは **Switch Pro のハンドシェイクだけ**。
// DualShock 3 は制御転送（SET_REPORT）で送っているし、F310 は出力を持たない。
// キーボードの LED も制御転送。
// → **Switch 以外の割り込み OUT は開かない**。これで2本空き、
//   目標構成（キーボード + マウス + パッド2 + USBメモリ2）に近づく。
//
// 開かずに true を返すので、TinyUSB は「開けた」と思って進む。
// その EP へ転送しようとすると `hcd_edpt_xfer()` がハードウェアの枠を見つけられず
// false を返すだけで、こちらの送信処理はどれも false を扱えるようにしてある。
#ifndef SGNANO_SKIP_UNUSED_INT_OUT
#define SGNANO_SKIP_UNUSED_INT_OUT 1
#endif

#define SW_VID 0x057E // Nintendo
#define SW_PID_PRO 0x2009
#define SW_PID_JOY_L 0x2006
#define SW_PID_JOY_R 0x2007

// この機器は割り込み OUT を本当に使うか
static bool needs_int_out(uint8_t dev_addr) {
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(dev_addr, (&vid), (&pid));
    if (((!vid) && (!pid)))
        return true; // まだ分からないときは開いておく（安全側）
    return (
        ((vid == SW_VID) && (((pid == SW_PID_PRO) || (pid == SW_PID_JOY_L)) ||
                             (pid == SW_PID_JOY_R))));
}

// 統計（`U` キーで見られる）
volatile uint32_t usbfix_int_out_skipped;
volatile uint32_t
    usbfix_setaddr_ignored; // SET_ADDRESS の状態の段が返らず、新しいアドレスで続けた回数（2026-11-30）

// ---- 開かれた端点の追跡（2026-11-30 に廃止）----
// 一覧は HCD の端点プールを直接読む（usbdiag.c の usbdiag_int_ep_line）。ここで別に持つと、
// 機器が外れたときの消し忘れ・EP0 の枠が見えない、の 2 つが残るため。

bool __wrap_hcd_edpt_open(uint8_t rhport, uint8_t dev_addr,
                          tusb_desc_endpoint_t const *ep_desc) {
#if SGNANO_SKIP_UNUSED_INT_OUT
    if (((((ep_desc && (ep_desc->bmAttributes.xfer == TUSB_XFER_INTERRUPT)) &&
           (!(ep_desc->bEndpointAddress & TUSB_DIR_IN_MASK))) // OUT
          && (tu_edpt_number(ep_desc->bEndpointAddress) != 0)) &&
         (!needs_int_out(dev_addr)))) {
        uint16_t vid = 0, pid = 0;
        tuh_vid_pid_get(dev_addr, (&vid), (&pid));
        printf(
            "[usbfix] addr=%u ep=%02x: interrupt OUT not opened (VID=%04X PID=%04X)\n",
            dev_addr, ep_desc->bEndpointAddress, vid, pid);
        usbfix_int_out_skipped++;
        return true; // 開かずに「開けた」と返す
    }
#endif
    const bool ok = __real_hcd_edpt_open(rhport, dev_addr, ep_desc);
    return ok;
}

volatile uint32_t usbfix_setup_at_us, usbfix_setups;
volatile uint8_t usbfix_setup_last_addr;
uint8_t usbfix_setup_last
    [8]; // 最後に出した SETUP（詰まったときにログへ。2026-10-10）
// SETUP を出す: 制御転送の最中の印を立て、宛先と中身を控える（見張りの詰まりの判定、
// SET_ADDRESS の救済、ハブの張り直しの宛先が見る）。印は状態の段の完了で下ろす（下の受け口）
bool __wrap_hcd_setup_send(uint8_t rhport, uint8_t dev_addr,
                           uint8_t const setup_packet[8]) {
    usbfix_setup_at_us = time_us_32();
    usbfix_ctrl_busy = true;
    ut(2, dev_addr, 0, (uint16_t)(setup_packet[6] | (setup_packet[7] << 8)),
       (uint16_t)(setup_packet[0] | (setup_packet[1] << 8)));
    usbfix_setups++;
    usbfix_setup_last_addr = dev_addr;
    memcpy(usbfix_setup_last, setup_packet, 8);
    const bool ok = __real_hcd_setup_send(rhport, dev_addr, setup_packet);
    if ((!ok))
        usbfix_ctrl_done(); // 出せなかった: 最中の印を残さない（監査 M13）
    return ok;
}

void usbfix_reset(void) {
    usbfix_ctrl_done();
}

// ---- ハブ記述子の要求に種別を入れる（2026-09-25） ----
//
// 【実測】あるセルフパワーの複合ハブで、列挙が
// `config_set_port_power 286: ASSERT FAILED`（= ハブ記述子の取得が失敗）で止まり、
// **ハブ自身がマウントされない**。ほかのハブでは同じコードで通る。
//
// TinyUSB の `hub.c` はハブ記述子を要求するとき **`wValue = 0`** を送る。
// USB 2.0 の仕様では wValue の上位バイトが**記述子の種別**で、ハブ記述子は **0x29**。
// Linux は必ず `USB_DT_HUB << 8` を入れている。寛容なハブは 0 でも答えるが、
// 厳密なハブは STALL する。**種別を入れてやれば通る。**
//
// SDK は触らず、`tuh_control_xfer()` を `--wrap` で横取りして wValue だけ差し替える。
// 対象は「クラス要求・宛先はデバイス・IN・GET_DESCRIPTOR・wValue=0・wIndex=0」に限る。
#define USBFIX_HUB_DESC_TYPE 0x29

volatile uint32_t usbfix_hub_desc_fixes;

bool __real_tuh_control_xfer(tuh_xfer_t *xfer);

bool __wrap_tuh_control_xfer(tuh_xfer_t *xfer) {
    if ((xfer && xfer->setup)) {
        const tusb_control_request_t *r = xfer->setup;
        /*
         * 【2026-11-29】GET_DESCRIPTOR（制御 IN）の前に、受け場を 0 で埋める。
         * デバイスが答えないまま打ち切られると、前の転送の古い値を VID などに
         * 読んでしまう（実機: 02FC:0001 / 0909:0000 / 0000:0000 の化け）。埋めておけば、
         * 答えが無いときは 0 のままになり、`tuh_vid_pid_get()` の `vid != 0` を満たさず、
         * 化けた VID でマウントしない。
         *
         * 【対象を GET_DESCRIPTOR に限る理由】GET_REPORT にも 0 クリアを広げると、
         * `usbpad_get_report_once()`（PADGET）が「0xAA で埋めて未書き込みを判定する」仕組みを
         * 壊す。化けるのは記述子読みなので、ここだけにする。
         */
        if ((((r->bmRequestType & TUSB_DIR_IN_MASK) &&
              (r->bRequest == TUSB_REQ_GET_DESCRIPTOR)) &&
             xfer->buffer)) {
            const uint16_t len = (uint16_t)tu_le16toh(r->wLength);
            if (len)
                memset(xfer->buffer, 0, len);
        }
        if (((((r->bmRequestType == 0xA0) // IN | クラス | 宛先=デバイス
               && (r->bRequest == TUSB_REQ_GET_DESCRIPTOR)) &&
              (r->wValue == 0)) &&
             (r->wIndex == 0))) {
            // 制御転送は同時に1本しか走らないので、静的な1個で足りる
            static tusb_control_request_t fixed;
            fixed = (*r);
            fixed.wValue = (uint16_t)(USBFIX_HUB_DESC_TYPE << 8);
            xfer->setup = (&fixed);
            usbfix_hub_desc_fixes++;
        }
    }
    return __real_tuh_control_xfer(xfer);
}

#if SGNANO_USB_EVTRACE
// ---- 【切り分け用】ホストのイベントを printf なしで RAM の環に記録する（2026-10-03、積み残し 5c）----
// printf のログを出すとタイミングが変わって再現しない現象を、止まったあと SWD で読み出して見る。
// 1件16バイト: 時刻(us) / 種別 / アドレス / EP / 結果 / 長さ
typedef struct {
    uint32_t us;
    uint8_t id, addr, ep, result;
    uint32_t len;
    uint32_t seq;
} usbfix_ev_t;
volatile usbfix_ev_t usbfix_evtrace[64];
volatile uint32_t usbfix_evtrace_n;
static void evtrace_put(hcd_event_t const *event) {
    const uint32_t n = (usbfix_evtrace_n++);
    volatile usbfix_ev_t *e = (&usbfix_evtrace[(n & 63u)]);
    e->us = time_us_32();
    e->id = event->event_id;
    e->addr = event->dev_addr;
    e->ep = event->xfer_complete.ep_addr;
    e->result = event->xfer_complete.result;
    e->len = event->xfer_complete.len;
    e->seq = n;
}
// 転送を出した側も記録する（id = 0x80）
bool __real_usbh_edpt_xfer_with_callback(uint8_t, uint8_t, uint8_t *, uint16_t,
                                         tuh_xfer_cb_t, uintptr_t);
bool __wrap_usbh_edpt_xfer_with_callback(uint8_t dev_addr, uint8_t ep_addr,
                                         uint8_t *buffer, uint16_t total,
                                         tuh_xfer_cb_t cb, uintptr_t ud) {
    const uint32_t n = (usbfix_evtrace_n++);
    volatile usbfix_ev_t *e = (&usbfix_evtrace[(n & 63u)]);
    e->us = time_us_32();
    e->id = 0x80;
    e->addr = dev_addr;
    e->ep = ep_addr;
    e->result = 0;
    e->len = total;
    e->seq = n;
    const bool ok = __real_usbh_edpt_xfer_with_callback(dev_addr, ep_addr,
                                                        buffer, total, cb, ud);
    if ((!ok))
        e->result = 0xEE;
    return ok;
}
#endif

// ---- 制御転送の最中（2026-10-24）----
// SETUP を出してから状態の段（長さ 0 の転送）が終わるまでを「最中」とする。epx の裏読み・その場の読み出し（usbhw.c）は、最中なら epx を借りない。
// 以前は「SETUP を出してから 200ms」だけで見ていた。M33BEATOS では USB のタスクが遅れて、SETUP の完了を処理して次の段（データ・状態）を出すのが
// 200ms より後になることがあり、その間に裏読みが epx を借りて制御転送の完了の印を消した。HCD は epx を使っているままと思い、次の制御転送で
// "ep 80 was already available" の panic（Doom を遊んでいる間に再起動、止まったときの記録 app/crash.c で分かった）
volatile uint32_t
    usbfix_stale_removals; // attach のときに同じポートの古い機器を外した回数（2026-11-05、積み残し 51）
volatile uint32_t
    usbfix_slow_reset_waits; // 1a40:0101 ハブでリセット後に 100ms 待った回数（2026-11-20）
// そのハブのポートに、いまマウントされている機器があるか（2026-11-05、積み残し 51）。
static bool port_has_mounted_device(uint8_t hub, uint8_t port) {
    const uint8_t total = ((CFG_TUH_DEVICE_MAX + CFG_TUH_HUB));
    for (uint8_t a = 1; (a <= total); (a++)) {
        if ((!tuh_mounted(a)))
            continue;
        hcd_devtree_info_t ti;
        hcd_devtree_get_info(a, (&ti));
        if (((ti.hub_addr == hub) && (ti.hub_port == port)))
            return true;
    }
    return false;
}
void __real_hcd_event_handler(hcd_event_t const *event, bool in_isr);
static volatile bool setaddr_note; // SET_ADDRESS の救済を出した（ログはタスクで。監査 H2）
static volatile uint8_t setaddr_note_addr;
void __wrap_hcd_event_handler(hcd_event_t const *event, bool in_isr) {
#if SGNANO_USB_EVTRACE
    evtrace_put(event);
#endif
    // 速い抜き差しでは、ハブが切断を知らせずに接続だけを知らせることがある。そのまま
    // 列挙すると、古いアドレスが載ったまま新しい機器が別のアドレスで増え、構成記述子で詰まる
    // （2026-11-05 実機: 古い addr3 + 新しい addr5）。同じポートに載っている機器を先に外す。
    if ((((((!in_isr) && (event->event_id == HCD_EVENT_DEVICE_ATTACH)) &&
           event->connection.hub_addr) &&
          event->connection.hub_port) &&
         port_has_mounted_device(event->connection.hub_addr,
                                 event->connection.hub_port))) {
        hcd_event_t rm = {
            .rhport = event->rhport,
            .event_id = HCD_EVENT_DEVICE_REMOVE,
            .connection = {.hub_addr = event->connection.hub_addr,
                           .hub_port = event->connection.hub_port}};
        usbfix_stale_removals++;
        usbfix_ctrl_done();
        sgnano_usb_log(
            "[fix] attach on hub %u port %u while a device is still there -- removing the stale one first\r\n",
            rm.connection.hub_addr, rm.connection.hub_port);
        __real_hcd_event_handler((&rm), in_isr);
    }
    // Linux の USB_QUIRK_HUB_SLOW_RESET（1a40:0101）: このハブはポートをリセットしたあと
    // 余分に 100ms 待たないと、先の機器がまともに動かない（Windows は High Speed で
    // TT を使うので出ない。Full Speed ホストのこちらだけに出る。2026-11-20）。
    // Windows で F310 がこのハブで動くのに、こちらでは列挙しても reports=0 になる件の対策。
    if ((((!in_isr) && (event->event_id == HCD_EVENT_DEVICE_ATTACH)) &&
         event->connection.hub_addr)) {
        uint16_t hv = 0, hp = 0;
        if (((tuh_vid_pid_get(event->connection.hub_addr, (&hv), (&hp)) &&
              (hv == 0x1A40u)) &&
             (hp == 0x0101u))) {
            sleep_ms(100);
            usbfix_slow_reset_waits++;
            sgnano_usb_log(
                "[fix] 1a40:0101 hub: waited 100 ms after the port reset (%u)\r\n",
                (unsigned)usbfix_slow_reset_waits);
        }
    }
    if ((event->event_id == HCD_EVENT_XFER_COMPLETE))
        ut(0x20, event->dev_addr, event->xfer_complete.ep_addr,
           (uint16_t)event->xfer_complete.len, event->xfer_complete.result);
    else
        ut(((event->event_id == HCD_EVENT_DEVICE_REMOVE) ? 0x21 : 0x22),
           event->dev_addr, 0, 0, event->event_id);
    // 【2026-11-30】SET_ADDRESS の完了だけが返らない機器がいる（Switch Pro 互換パッドを 2 段目の
    // ハブの先につないだとき）。SETUP の ACK が落ちても、パッドは要求を受け取って新しいアドレスへ
    // 移っていることがある（状態の段だけ 16 µs で失敗する場合と、SETUP の段で失敗する場合の両方）。
    // 失敗のまま渡すと TinyUSB は addr 0 に SET_ADDRESS を出し直し、機器はもう 0 に居ないので
    // 永久に戻らない。SET_ADDRESS の失敗は成功に変え、次の GET_DESCRIPTOR を新しいアドレスへ
    // 出させる。そこでも答えなければ列挙は普通に失敗する（usbh がポートをリセットしてやり直す）。
    hcd_event_t ok;
    if (((((((((event->event_id == HCD_EVENT_XFER_COMPLETE) &&
               (!event->dev_addr)) &&
              ((event->xfer_complete.ep_addr == 0x80u) ||
               (event->xfer_complete.ep_addr == 0x00u))) &&
             (event->xfer_complete.result == XFER_RESULT_FAILED)) &&
            (!event->xfer_complete.len)) &&
           (usbfix_setup_last_addr == 0)) &&
          (usbfix_setup_last[1] == 0x05)) &&
         (usbfix_setup_last[0] == 0x00))) {
        const uint8_t new_addr = usbfix_setup_last[2];
        ok = (*event);
        ok.xfer_complete.result = XFER_RESULT_SUCCESS;
        usbfix_setaddr_ignored++;
        // ここは HCD の割り込みの中のことがある（in_isr）。printf（stdio の排他）と sgnano_usb_log（排他なし）は
        // 呼ばず、控えて USB のタスク（usbfix_hub_rearm_poll）で出す（2026-12-04、監査 H2）
        setaddr_note_addr = new_addr;
        __dmb();
        setaddr_note = true;
        usbfix_ctrl_done();
        event = (&ok);
    }
    // 制御転送の最中の印を下ろす: EP0 の失敗か、長さ 0 の完了（状態の段）で。
    // 【2026-12-04】以前は 0.18.0 の転送の包みが立てる「状態の段を出した」印を見ていた。マスターでは
    // それを立てる人がいなくなり、成功した制御転送のあと印が立ったままで、静かなハブの見張りの
    // 張り直し（usbfix_hub_rearm_poll）が 12/01 から働いていなかった。データ段が長さ 0 で返った
    // ときは状態の段の間だけ早く下ろすことになるが、見張りが 1 回ずれるだけで害は無い
    if (((event->event_id == HCD_EVENT_XFER_COMPLETE) &&
         (!(event->xfer_complete.ep_addr & 0x0Fu)))) {
        if (((event->xfer_complete.result != XFER_RESULT_SUCCESS) ||
             (!event->xfer_complete.len)))
            usbfix_ctrl_done();
    } else if ((event->event_id == HCD_EVENT_DEVICE_REMOVE))
        usbfix_ctrl_done();
    __real_hcd_event_handler(event, in_isr);
}

// ---- 止まった場所の印（2026-10-04、切り分け用）----
// ウォッチドッグで再起動が続いたとき、core0 は tuh_task() の中で止まっていた（crumb.h の scratch1 = 0x10）。
// tuh_task() の中のどこかを絞り込むため、TinyUSB からハードウェア層（hcd_*）とハブのドライバへの呼び出しを
// 包み、入口で scratch2 に「関数の番号 | 呼んだ回数 << 8」を書き、出口で 0 に戻す。次の起動で出る。
#include "app/crumb.h"
static uint32_t crumb_n;
#define CRUMB_IN(id) crumb(2, (uint32_t)(id) | (++crumb_n << 8))
#define CRUMB_OUT() crumb(2, 0)
void __real_hcd_device_close(uint8_t rhport, uint8_t dev_addr);
// 【2026-12-04】以前はここで、閉じる機器の割り込みの枠（int_ep_addr_ctrl）の残った完了（buf_status）を
// 消していた（0.18.0 の "Can't continue xfer on inactive ep" の panic の対策）。マスターの HCD は割り込みの枠を
// 使わず、EPX 以外の buf_status は自分で消す（hcd_rp2040.c）ので外した
void __wrap_hcd_device_close(uint8_t rhport, uint8_t dev_addr) {
    CRUMB_IN(0x65);
    __real_hcd_device_close(rhport, dev_addr);
    CRUMB_OUT();
}

// ---- 列挙が assert で打ち切られたら、列挙中の印を下ろす（2026-10-04）----
// 【実測】ウォッチドッグの再起動が続いたとき、core0 は tuh_task() の中で回り続けていた。TinyUSB の tuh_task_ext() は、
// 列挙中（_dev0.enumerating）に来たほかのポートの「つながった」を列の後ろへ回す。後回しが2つ以上あると互いに
// 回し合い、列挙が終わるまで抜けない。ところが列挙が TU_ASSERT で打ち切られると _dev0.enumerating が立ったままに
// なり、永久に抜けない（起動時はハブの先の機器がいっせいにつながるので、後回しが2つ以上になりやすい）。
// 打ち切りの例: process_enumeration 1496（構成記述子が CFG_TUH_ENUMERATION_BUFSIZE より長い、と読めた）、
// process_set_config 566（クラスドライバの設定がハブ越しの制御転送の失敗でこけた。積み残し 18 の (a)）。
// SDK は変えない方針なので、assert のメッセージ（usblog.c）を合図に、列挙中の機器のポートについて
// DEVICE_REMOVE を知らせる。hcd_event_handler() はその場で _dev0.enumerating を下ろす（hub.c が切断を見つけた
// ときと同じ経路）。その機器は列挙されないまま残る（ほかの見張りか R で拾う）が、ほかのポートは先へ進む。
// ルートポート直結（hub_addr = 0）のときは何もしない（DEVICE_REMOVE が全機器を外してしまう）
volatile uint32_t usbfix_enum_releases;
// 【2026-11-05、積み残し 28】HID のレポート記述子が STALL したとき、そのインタフェースだけを飛ばす。
// キーボード 258A:0016 は 2 つ目の HID インタフェース（protocol=none）のレポート記述子をときどき STALL し、
// TinyUSB の hid_host.c の process_set_config 566 が assert になって**機器全体の列挙**が打ち切られていた。
// 1 つ目のキーボードのインタフェースは既にマウントできているので、2 つ目を飛ばして先へ進める。
// 実際に進めるのは tuh_task の外（usbfix_config_skip_poll）。
volatile uint32_t usbfix_set_config_skips;
static volatile bool cfg_skip_pending;
static volatile uint8_t cfg_skip_addr, cfg_skip_itf;
static volatile uint32_t
    hub_rearm_at_ms; // ハブの見張りを張り直す時刻（0 = 要らない）。下の usbfix_hub_rearm_poll
static volatile uint8_t
    hub_rearm_daddr; // 張り直すハブ（0 = 分からないので全部）
static volatile uint8_t
    hub_rearm_test_daddr; // 実機の試し: このハブの見張りを取り下げてから張り直す（USB のタスクで行う）
// ハブの見張り（状態の割り込みエンドポイント）を張り直すよう頼む。0 = 見つかったハブ全部。
// 実際に張り直すのは tuh_task の外（usbfix_hub_rearm_poll）。
void usbfix_hub_rearm_request(uint8_t daddr) {
    hub_rearm_daddr = daddr;
    const uint32_t at = ((to_ms_since_boot(get_absolute_time()) + 200u));
    hub_rearm_at_ms = ((at ? at : 1u));
}
// 消えた機器の列挙を解放する（2026-11-05、積み残し 51）。
// タブレットを抜いた直後、そのアドレスへの GET_DESCRIPTOR(configuration) が返らず、
// 打ち切っても TinyUSB が列挙をやり直し続けて、最終的にホスト全体の作り直しになった。
// ポートの切断は届いているので、そのハブ・ポートの DEVICE_REMOVE を知らせて列挙中の印を下ろす。
void usbfix_enum_release_at(uint8_t rhport, uint8_t hub, uint8_t port) {
    if ((!hub))
        return;
    // 意図的な後始末なので usbfix_enum_releases は増やさない（増やすと abort_check が
    // 「列挙を打ち切った」と見て、ホストを作り直してしまう）。
    hcd_event_t ev = {.rhport = rhport,
                      .event_id = HCD_EVENT_DEVICE_REMOVE,
                      .connection = {.hub_addr = hub, .hub_port = port}};
    hcd_event_handler((&ev), false);
    sgnano_usb_log(
        "[fix] enumeration released at hub %u port %u (the device vanished during a control transfer)\r\n",
        hub, port);
}

void usblog_assert_hook(const char *msg) {
    // 【2026-10-23】ハブのポートの状態の読み出しが失敗すると（答えない制御転送の打ち切りに巻き込まれるなど）、TinyUSB のハブの処理は
    // そこで止まり、そのハブの状態の見張り（割り込みのエンドポイント）を張り直さない。その先のポートの知らせを処理しないまま、
    // 機器が列挙されなかった（CD ドライブのハブの先のドック）。合図だけ残して、あとで張り直す（ここは TinyUSB の受け口の中）
    if (((((!strncmp(msg, "hub_port_get_status_complete", 28)) ||
           (!strncmp(msg, "hub_get_status_complete", 23))) ||
          (!strncmp(msg, "connection_", 11))) ||
         (!strncmp(msg, "hub_clear_feature_complete_stub", 31)))) {
        // どのハブで失敗したかは、直前に出した制御転送の宛先で分かる（usbfix_setup_last_addr）。
        // 分かればそのハブだけを張り直す。ほかのハブの正常な見張りを触らない（2026-11-05、積み残し 55）。
        const uint8_t a = usbfix_setup_last_addr;
        hub_rearm_daddr = ((((a > CFG_TUH_DEVICE_MAX) &&
                             (a <= (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB)))
                                ? a
                                : 0));
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        hub_rearm_at_ms = (((now + 200u) ? (now + 200u) : 1u));
        return;
    }
    // 【2026-11-05、積み残し 28】HID のレポート記述子の STALL で機器全体をあきらめない。
    // 実測（キーボード 258A:0016）: 1 つ目のキーボードのインタフェースはマウントできたあと、
    // 2 つ目（protocol=none）の 227 バイトのレポート記述子が STALL し、process_set_config 566 の
    // assert で列挙が打ち切られた。STALL したのがレポート記述子なら、そのインタフェースだけを
    // 設定済みにして次へ進める（キーボードはそのまま使える）。
    if ((!strncmp(msg, "process_set_config", 18))) {
        const uint8_t *q = usbfix_setup_last;
        if ((((q[0] == 0x81) && (q[1] == TUSB_REQ_GET_DESCRIPTOR)) &&
             (q[3] == 0x22))) {
            // キーボード・マウスのブートインタフェースは飛ばさない。ここを飛ばすと
            // キーボードが使えなくなる（2026-11-05 実機: 1 つ目のレポート記述子が STALL した
            // 起動で inst=0 keyboard が載らず、inst=1 none だけが載った）。その場合は
            // 従来どおり列挙を打ち切って、見張りにホストを作り直させる。
            const uint8_t idx =
                tuh_hid_itf_get_index(usbfix_setup_last_addr, q[4]);
            if (((idx < CFG_TUH_HID) &&
                 (tuh_hid_interface_protocol(usbfix_setup_last_addr, idx) ==
                  HID_ITF_PROTOCOL_NONE))) {
                cfg_skip_addr = usbfix_setup_last_addr;
                cfg_skip_itf = q[4];
                cfg_skip_pending = true;
                usbfix_set_config_skips++;
                sgnano_usb_log(
                    "[fix] unused HID report descriptor stalled at addr %u itf %u -- skipping that interface\r\n",
                    cfg_skip_addr, cfg_skip_itf);
                return;
            }
        }
    }
    if (((strncmp(msg, "process_enumeration", 19) &&
          strncmp(msg, "enum_", 5)) &&
         strncmp(msg, "process_set_config", 18)))
        return;
    hcd_devtree_info_t d0;
    hcd_devtree_get_info(0, (&d0)); // dev_addr 0 = いま列挙している機器
    if ((!d0.hub_addr))
        return;
    if ((!usbtrace_enum.magic)) {
        ut(0x40, d0.hub_addr, d0.hub_port, 0, 0);
        usbtrace_enum = usbtrace_keep;
    } // 手前の出来事を残す
    usbfix_enum_releases++;
    hcd_event_t ev = {
        .rhport = d0.rhport,
        .event_id = HCD_EVENT_DEVICE_REMOVE,
        .connection = {.hub_addr = d0.hub_addr, .hub_port = d0.hub_port}};
    hcd_event_handler((&ev), false);
    sgnano_usb_log(
        "[fix] enumeration aborted at hub %u port %u -- released so that the other ports can go on\r\n",
        d0.hub_addr, d0.hub_port);
}


// ハブの見張りの張り直し（上の usblog_assert_hook が合図を残す、2026-10-23）。usbkbd_task から tuh_task の外で（usb_lock の中）。
// 張られているハブへ重ねて張ると「動いているエンドポイントに新しい転送」で TinyUSB が止まるので、エンドポイントが 1 本も
// 動いていないハブだけ（ハブの割り込みのエンドポイントは 1 本）。合図から 200ms 待つのは、ハブの処理の続き（数 ms）を終わらせるため
volatile uint32_t usbfix_hub_rearms;
bool hub_edpt_status_xfer(uint8_t dev_addr);
// HID のレポート記述子が STALL したインタフェースを「設定済み」にして、次のインタフェースへ進める
// （USB のタスクから。usblog_assert_hook が合図を残す。2026-11-05、積み残し 28）
void usbfix_config_skip_poll(void) {
    if ((!cfg_skip_pending))
        return;
    cfg_skip_pending = false;
    usbh_driver_set_config_complete(cfg_skip_addr, cfg_skip_itf);
}
// 【2026-11-29】TinyUSB の hub.c は hub_port_clear_feature() / hub_port_reset() が EP0 busy で
// false を返したとき戻り値を見ず、完了コールバックも hub_edpt_status_xfer() も呼ばれないため、
// assert を出さずにハブのステータス監視 EP が停止したままになることがある（2 段目ハブで再現）。
// ただし TinyUSB は別機器の列挙中（_dev0.enumerating）も意図的にハブの監視 EP を止めるため、
// 短い時間で再 arm すると列挙中の addr=0 と衝突してディスクリプタ化けを起こす。
// 接続イベント・制御転送が完全に静かになってから 10 秒以上アイドルが続くハブだけ自動で張り直す。
#define HUB_IDLE_REARM_MS 10000u
#define HUB_ATTACH_GUARD_MS 10000u
static uint32_t hub_idle_since[CFG_TUH_HUB];
static uint32_t hub_idle_poll_ms;

// ---- ハブの放置ポート自動救済（2026-12-14）----
// 1A40:0101 等のハブで、複数ポートの接続変化が重なった際に後続ポート（port 3/4 等）が
// CONNECTED=1, ENABLED=0, change=0001 のまま割り込み端点で再通知されず放置されることがある。
// 列挙が落ち着いた後に GET_PORT_STATUS で 1 ポートずつ確認し、CONNECTED && !ENABLED の
// ポートを自動的にポートリセット + DEVICE_ATTACH で救済する（各ポート最大 2 回まで）。
#define HUB_SWEEP_PORTS 4u
#define HUB_SWEEP_MAX_TRIES 2u
#define HUB_SWEEP_ATTACH_QUIET_MS 2500u
#define HUB_SWEEP_STEP_MS 400u

static hub_port_status_response_t hub_sweep_buf;
static bool hub_sweep_busy;
static uint32_t hub_sweep_busy_ms;
static uint8_t hub_sweep_hub;
static uint8_t hub_sweep_port;
static uint8_t hub_sweep_next_idx;
static uint8_t hub_sweep_next_port = 1u;
static uint32_t hub_sweep_at_ms;
static uint8_t hub_sweep_tries[CFG_TUH_HUB][HUB_SWEEP_PORTS];

static void hub_sweep_reset_done(tuh_xfer_t *xfer) {
    const uint8_t h = hub_sweep_hub;
    const uint8_t p = hub_sweep_port;
    hub_sweep_busy = false;
    if ((xfer->result != XFER_RESULT_SUCCESS)) {
        printf("[fix] hub %u port %u: auto-reset failed (%u)\n", h, p,
               (unsigned)xfer->result);
        return;
    }
    hcd_event_t ev = {
        .rhport = usbh_get_rhport(xfer->daddr),
        .event_id = HCD_EVENT_DEVICE_ATTACH,
        .connection = {.hub_addr = xfer->daddr, .hub_port = p},
    };
    printf("[fix] hub %u port %u: auto-reset OK -- submitting DEVICE_ATTACH\n",
           h, p);
    hcd_event_handler((&ev), false);
}

static void hub_sweep_status_done(tuh_xfer_t *xfer) {
    const uint8_t h = hub_sweep_hub;
    const uint8_t p = hub_sweep_port;
    if (((xfer->result != XFER_RESULT_SUCCESS) || (xfer->actual_len < 4u))) {
        hub_sweep_busy = false;
        return;
    }
    const hub_port_status_response_t st = hub_sweep_buf;
    if ((((st.status.value & 0x0001u) != 0u) &&
         ((st.status.value & 0x0002u) == 0u))) {
        const uint8_t hidx = (uint8_t)(h - (CFG_TUH_DEVICE_MAX + 1u));
        if (((hidx < CFG_TUH_HUB) && ((p >= 1u) && (p <= HUB_SWEEP_PORTS))) &&
            (hub_sweep_tries[hidx][(p - 1u)] < HUB_SWEEP_MAX_TRIES)) {
            hub_sweep_tries[hidx][(p - 1u)]++;
            printf(
                "[fix] hub %u port %u: connected but disabled (status=%04x change=%04x) -- auto-resetting (%u/%u)\n",
                h, p, (unsigned)st.status.value, (unsigned)st.change.value,
                (unsigned)hub_sweep_tries[hidx][(p - 1u)],
                (unsigned)HUB_SWEEP_MAX_TRIES);
            if (hub_port_reset(h, p, hub_sweep_reset_done, 0))
                return;
        }
    }
    hub_sweep_busy = false;
}

static void hub_sweep_poll(uint32_t now) {
    for (uint8_t idx = 0; (idx < CFG_TUH_HUB); (idx++)) {
        const uint8_t a = (uint8_t)((CFG_TUH_DEVICE_MAX + 1u) + idx);
        if ((!tuh_mounted(a)))
            memset(hub_sweep_tries[idx], 0, sizeof hub_sweep_tries[idx]);
    }
    if (hub_sweep_busy) {
        if (((uint32_t)(now - hub_sweep_busy_ms) < 3000u))
            return;
        hub_sweep_busy = false;
    }
    if ((usblog_attach_ms &&
         ((uint32_t)(now - usblog_attach_ms) < HUB_SWEEP_ATTACH_QUIET_MS)))
        return;
    if (((int32_t)(now - hub_sweep_at_ms) < 0))
        return;

    for (unsigned step = 0; (step < (CFG_TUH_HUB * HUB_SWEEP_PORTS));
         (step++)) {
        const uint8_t idx = hub_sweep_next_idx;
        const uint8_t port = hub_sweep_next_port;
        if ((++hub_sweep_next_port > HUB_SWEEP_PORTS)) {
            hub_sweep_next_port = 1u;
            if ((++hub_sweep_next_idx >= CFG_TUH_HUB))
                hub_sweep_next_idx = 0;
        }
        const uint8_t a = (uint8_t)((CFG_TUH_DEVICE_MAX + 1u) + idx);
        if ((!tuh_mounted(a)))
            continue;
        if ((hub_sweep_tries[idx][(port - 1u)] >= HUB_SWEEP_MAX_TRIES))
            continue;
        hub_sweep_hub = a;
        hub_sweep_port = port;
        hub_sweep_busy = true;
        hub_sweep_busy_ms = now;
        hub_sweep_at_ms = (now + HUB_SWEEP_STEP_MS);
        if ((!hub_port_get_status(a, port, (&hub_sweep_buf),
                                  hub_sweep_status_done, 0))) {
            hub_sweep_busy = false;
        }
        return;
    }
    hub_sweep_at_ms = (now + 2000u);
}

void usbfix_hub_rearm_poll(void) {
    if (setaddr_note) { // 割り込みの中で控えた SET_ADDRESS の救済をここで出す（監査 H2）
        setaddr_note = false;
        const uint8_t a = setaddr_note_addr;
        printf(
            "[usbfix] SET_ADDRESS did not complete -- trying the new address %u\n",
            a);
        sgnano_usb_log(
            "[fix] SET_ADDRESS did not complete; trying the new address %u\r\n",
            a);
    }
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    const uint32_t at = hub_rearm_at_ms;
    if ((at && ((int32_t)(now - at) >= 0))) {
        const uint8_t test = hub_rearm_test_daddr;
        hub_rearm_test_daddr = 0;
        if (test)
            (void)usbkbd_cancel_xfer(
                test,
                0x81); // 見張りを取り下げる（USB のタスクの中。usb_lock を持っている）
        const uint8_t only = ((test ? test : hub_rearm_daddr));
        hub_rearm_at_ms = 0;
        hub_rearm_daddr = 0;
        for (uint8_t a = (CFG_TUH_DEVICE_MAX + 1u);
             (a <= (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB)); (a++)) {
            if ((only && (a != only)))
                continue;
            if ((!tuh_mounted(a)))
                continue;
            bool busy = false;
            for (uint8_t ep = 0x81; ((ep <= 0x8F) && (!busy)); (ep++))
                busy = usbh_edpt_busy(a, ep);
            if (busy)
                continue;
            if (hub_edpt_status_xfer(a)) {
                usbfix_hub_rearms++;
                hub_idle_since[(a - (CFG_TUH_DEVICE_MAX + 1u))] = 0;
                if (only)
                    printf(
                        "[fix] hub %u: re-armed the status endpoint (test)\n",
                        a);
                sgnano_usb_log(
                    "[fix] hub %u: re-armed the status endpoint after a failed port status read\r\n",
                    a);
            } else if (only) {
                printf(
                    "[fix] hub %u: re-arm failed (the endpoint is still busy?)\n",
                    a);
            }
        }
    }
    hub_sweep_poll(now);
    if (((int32_t)(now - hub_idle_poll_ms) < 0))
        return;
    hub_idle_poll_ms = ((now + 500u));
    if ((usbfix_ctrl_busy ||
         (usblog_attach_ms &&
          ((uint32_t)(now - usblog_attach_ms) < HUB_ATTACH_GUARD_MS)))) {
        memset(hub_idle_since, 0, sizeof hub_idle_since);
        return;
    }
    for (uint8_t idx = 0; (idx < CFG_TUH_HUB); (idx++)) {
        const uint8_t a = (uint8_t)((CFG_TUH_DEVICE_MAX + 1u) + idx);
        if ((!tuh_mounted(a))) {
            hub_idle_since[idx] = 0;
            continue;
        }
        bool busy = false;
        for (uint8_t ep = 0x81; ((ep <= 0x8F) && (!busy)); (ep++))
            busy = usbh_edpt_busy(a, ep);
        if (busy) {
            hub_idle_since[idx] = 0;
            continue;
        }
        if ((!hub_idle_since[idx])) {
            hub_idle_since[idx] = ((now ? now : 1u));
            continue;
        }
        if (((uint32_t)(now - hub_idle_since[idx]) < HUB_IDLE_REARM_MS))
            continue;
        hub_idle_since[idx] = 0;
        if (hub_edpt_status_xfer(a)) {
            usbfix_hub_rearms++;
            printf("[fix] hub %u: re-armed idle status endpoint\n", a);
            sgnano_usb_log("[fix] hub %u: re-armed idle status endpoint\r\n",
                           a);
        }
    }
}

// 実機でハブの見張りの張り直しを確かめるための入口（2026-11-05、積み残し 55）。
// 見張りを1本取り下げてから、通常の張り直しの道を 200ms 後に通す。ログに
// `[fix] hub N: re-armed ...` が出て、次のポートの知らせが届けば成功。
// 通常の運用では呼ばない（リモートの USBHUBREARMTEST からだけ）。
bool usbfix_hub_rearm_test(uint8_t daddr) {
    if ((!daddr)) {
        for (uint8_t a = (CFG_TUH_DEVICE_MAX + 1u);
             (a <= (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB)); (a++))
            if (tuh_mounted(a)) {
                daddr = a;
                break;
            }
    }
    if (((daddr <= CFG_TUH_DEVICE_MAX) ||
         (daddr > (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB))))
        return false;
    if ((!tuh_mounted(daddr)))
        return false;
    hub_rearm_test_daddr =
        daddr; // 実際の取り下げは USB のタスク（usb_lock の中）で
    usbfix_hub_rearm_request(daddr);
    return true;
}
