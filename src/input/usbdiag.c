// USB ホストの診断の表示: 機器の素性（クラス）・一覧・状態、制御転送の生存確認
// （2026-10-03 のリファクタリングで usbkbd.c から分けた）

#include "midi/midi.h"
#include "input/usbkbd.h"
#include "input/usbhost_internal.h"
#include "input/usbmouse.h"
#include "input/usbpad.h"
#include "input/usbfix.h"
#include "input/usbufi.h"

#include <stdio.h>
#include "pico/stdlib.h"
#include "tusb.h"
#include "host/hcd.h"
#include "host/hub.h"
#include "host/usbh.h"
#include "host/usbh_pvt.h"
#include "hardware/structs/usb.h"
#include "class/hid/hid.h"

// USB の線の状態を出す。キーボードが認識されないときの切り分け用。
//   VBUS   … 5V が来ているか（ホストとして使うには外部から供給が要る。RP2350 は供給しない）
//   SPEED  … 1=Low Speed, 2=Full Speed, 0=何もつながっていない
//   LINE   … D+/D- の状態（0=SE0, 1=J, 2=K, 3=SE1）
// つながっている機器を一覧で出す。
// **TinyUSB はハブに対しては tuh_mount_cb を呼ばない**（usbh.c: is_hub_addr() なら
// ログに出すだけ）ので、着脱のログだけ見ていると「ハブが見えない」ことになる。
// ここでは全アドレス（1..CFG_TUH_DEVICE_MAX + CFG_TUH_HUB）を走査して実際の構成を見る。
// アドレスが CFG_TUH_DEVICE_MAX より大きいものがハブ。
// ---- 機器が名乗っているクラスを読む（2026-09-26） ----
//
// 「列挙は通るのに、どのドライバも引き受けない」機器の正体を調べるための道具。
// 設定記述子を取り、インタフェース記述子のクラス/サブクラス/プロトコルを並べる。
// 例: USB フロッピーは Mass Storage(08) でも**サブクラス UFI(04) + CBI**のことがあり、
// TinyUSB の MSC ドライバは **SCSI(06) + BOT(50)** しか受け付けない。
CFG_TUH_MEM_SECTION static uint8_t cfg_buf[256] CFG_TUH_MEM_ALIGN;
static uint8_t cfg_daddr;

static const char *class_name(uint8_t c) {
    switch (c) {
    case 0x01:
        return "audio";
    case 0x03:
        return "HID";
    case 0x07:
        return "printer";
    case 0x08:
        return "mass storage";
    case 0x09:
        return "hub";
    case 0x0A:
        return "CDC data";
    case 0x0B:
        return "smart card";
    case 0x0E:
        return "video";
    case 0xFF:
        return "vendor";
    default:
        return "other";
    }
}

static const char *msc_subclass_name(uint8_t sc) {
    switch (sc) {
    case 0x01:
        return "RBC";
    case 0x02:
        return "MMC-5 (ATAPI)";
    case 0x04:
        return "UFI (floppy)";
    case 0x06:
        return "SCSI transparent";
    default:
        return "?";
    }
}

static const char *msc_protocol_name(uint8_t pr) {
    switch (pr) {
    case 0x00:
        return "CBI with interrupt";
    case 0x01:
        return "CBI without interrupt";
    case 0x50:
        return "Bulk-Only Transport";
    default:
        return "?";
    }
}

static void cfg_done(tuh_xfer_t *xfer) {
    if ((xfer->result != XFER_RESULT_SUCCESS)) {
        printf("[dev] addr=%u: could not read the configuration descriptor\n",
               cfg_daddr);
        return;
    }
    const uint16_t len = (uint16_t)xfer->actual_len;
    printf("[dev] addr=%u: configuration descriptor, %u bytes\n", cfg_daddr,
           (unsigned)len);
    for (uint16_t i = 0; ((i + 1) < len);) {
        const uint8_t bl = cfg_buf[i], bt = cfg_buf[(i + 1)];
        if ((bl < 2))
            break;
        if (((bt == TUSB_DESC_INTERFACE) && ((i + 8) < len))) {
            const uint8_t num = cfg_buf[(i + 2)], cls = cfg_buf[(i + 5)];
            const uint8_t sub = cfg_buf[(i + 6)], pro = cfg_buf[(i + 7)];
            printf(
                "[dev]  interface %u: class %02x (%s) subclass %02x protocol %02x",
                num, cls, class_name(cls), sub, pro);
            if ((cls == 0x08))
                printf("  = %s + %s", msc_subclass_name(sub),
                       msc_protocol_name(pro));
            printf("\n");
        } else if (((bt == TUSB_DESC_ENDPOINT) && ((i + 6) < len))) {
            const uint8_t addr = cfg_buf[(i + 2)], attr = cfg_buf[(i + 3)];
            static const char *xfer_name[4] = {"control", "isochronous", "bulk",
                                               "interrupt"};
            printf("[dev]   endpoint %02x %s %s, %u bytes, interval %u\n", addr,
                   ((addr & 0x80) ? "IN " : "OUT"), xfer_name[(attr & 3)],
                   (unsigned)(cfg_buf[(i + 4)] | (cfg_buf[(i + 5)] << 8)),
                   cfg_buf[(i + 6)]);
        }
        i = (uint16_t)(i + bl);
    }
}

// つながっている機器のうち、HID でもハブでもないものの素性を出す
void usbkbd_dump_interfaces(uint8_t daddr) {
    if ((!daddr)) {
        // 0 なら「引き受け手のいない機器」を順に見ていく（押すたびに次へ回る）。
        // 複合機は1本のプラグで何台も現れるので、1台目だけ見ても足りない。
        static uint8_t next = 1;
        const uint8_t total = ((CFG_TUH_DEVICE_MAX + CFG_TUH_HUB));
        for (uint8_t k = 0; (k < total); (k++)) {
            const uint8_t a = (uint8_t)((((next - 1) + k) % total) + 1);
            if ((!tuh_mounted(a)))
                continue;
            bool claimed = false;
            for (uint8_t i = 0; (i < CFG_TUH_HID); (i++))
                if ((usbhost_hid_daddr[i] == a))
                    claimed = true;
#if CFG_TUH_MSC
            if (((a <= CFG_TUH_DEVICE_MAX) && tuh_msc_mounted(a)))
                claimed = true;
#endif
            if (claimed)
                continue;
            daddr = a;
            next = (uint8_t)(a + 1);
            break;
        }
    }
    if ((!daddr)) {
        printf("[dev] nothing to look at\n");
        return;
    }
    cfg_daddr = daddr;
    printf("[dev] addr=%u: asking for the configuration descriptor\n", daddr);
    if ((!tuh_descriptor_get_configuration(daddr, 0, cfg_buf, sizeof cfg_buf,
                                           cfg_done, 0)))
        printf("[dev] addr=%u: could not start (control busy)\n", daddr);
}

void usbkbd_print_devices(void) {
    unsigned n = 0;
    for (uint8_t a = 1; (a <= (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB)); (a++)) {
        if ((!tuh_mounted(a)))
            continue;
        uint16_t vid = 0, pid = 0;
        tuh_vid_pid_get(a, (&vid), (&pid));
        const tusb_speed_t sp = tuh_speed_get(a);
        hcd_devtree_info_t
            ti; // どのハブのどのポートにいるか（0 = ルートポート）
        hcd_devtree_get_info(a, (&ti));
        printf(
            "[usb]  addr=%u VID=%04X PID=%04X speed=%s on hub %u port %u%s\n",
            a, vid, pid,
            ((sp == TUSB_SPEED_LOW) ? "Low"
                                    : ((sp == TUSB_SPEED_FULL) ? "Full" : "?")),
            ti.hub_addr, ti.hub_port,
            ((a > CFG_TUH_DEVICE_MAX) ? "  [HUB]" : ""));
        n++;
    }
    printf("[usb] %u device(s) on the bus (hub slots %u..%u)\n", n,
           ((unsigned)CFG_TUH_DEVICE_MAX + 1u),
           (unsigned)(CFG_TUH_DEVICE_MAX + CFG_TUH_HUB));
}

// つながっている全機器に制御転送（GET_DESCRIPTOR）を1本ずつ投げて、届くか確かめる。
// インタラプト転送が黙っているとき、機器まで届いていないのか、
// 割り込みEPの仕組みだけが死んでいるのかを見分けるため。
static uint8_t probe_buf[18];
static void probe_done(tuh_xfer_t *xfer) {
    printf(
        "[probe] addr=%u: %s (%u bytes)\n", xfer->daddr,
        ((xfer->result == XFER_RESULT_SUCCESS)
             ? "OK"
             : ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED")),
        (unsigned)xfer->actual_len);
}

void usbkbd_probe_all(void) {
    for (uint8_t a = 1; (a <= (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB)); (a++)) {
        if ((!tuh_mounted(a)))
            continue;
        if ((!tuh_descriptor_get_device(a, probe_buf, sizeof probe_buf,
                                        probe_done, 0))) {
            printf("[probe] addr=%u: could not start (control busy)\n", a);
            continue;
        }
        // 制御転送は1本ずつしか出せないので、終わるまで少し進める
        for (unsigned i = 0; (i < 2000); (i++)) {
            tuh_task();
            busy_wait_us(100);
        }
    }
    printf("[probe] done\n");
}

void usbkbd_print_usb_state(void) {
    const uint32_t st = usb_hw->sie_status;
    printf(
        "[kbd] usb: devices=%u reinit=%u host_restart=%u rearm=%u/%u seq_err=%u wedged=%u enum_stall=%u enum_released=%u stale=%u slowreset=%u cfg_skip=%lu hub_rearm=%u leds=%c%c%c(%u/%u) sie_status=%08x VBUS=%d CONNECTED=%d SPEED=%u LINE=%u  main_ctrl=%08x int_out_skipped=%u setaddr_ignored=%u\n",
        usbhost_mounted_n, (unsigned)usbkbd_reinit_count,
        (unsigned)usbwatch_host_restarts, (unsigned)usbkbd_hid_rearm,
        (unsigned)usbkbd_hid_rearm_fail, (unsigned)usbkbd_seq_err,
        (unsigned)usbkbd_stuck_restarts, (unsigned)usbkbd_enum_stall_restarts,
        (unsigned)usbfix_enum_releases, (unsigned)usbfix_stale_removals,
        (unsigned)usbfix_slow_reset_waits,
        (unsigned long)usbfix_set_config_skips, (unsigned)usbfix_hub_rearms,
        ((usbkbd_leds() & KEYBOARD_LED_NUMLOCK) ? 'N' : '-'),
        ((usbkbd_leds() & KEYBOARD_LED_CAPSLOCK) ? 'C' : '-'),
        ((usbkbd_leds() & KEYBOARD_LED_SCROLLLOCK) ? 'S' : '-'),
        (unsigned)usbkbd_led_sets, (unsigned)usbkbd_led_fails, (unsigned)st,
        ((st & USB_SIE_STATUS_VBUS_DETECTED_BITS) ? 1 : 0),
        ((st & USB_SIE_STATUS_CONNECTED_BITS) ? 1 : 0),
        (unsigned)((st & USB_SIE_STATUS_SPEED_BITS) >>
                   USB_SIE_STATUS_SPEED_LSB),
        (unsigned)((st & USB_SIE_STATUS_LINE_STATE_BITS) >>
                   USB_SIE_STATUS_LINE_STATE_LSB),
        (unsigned)usb_hw->main_ctrl, (unsigned)usbfix_int_out_skipped, (unsigned)usbfix_setaddr_ignored);
}

void usbkbd_print_info(void) {
    kbd_print_info(); // つながり・配列・NKRO
    usbkbd_print_usb_state();
    usbkbd_print_devices();
    usbmouse_print_info();
    usbpad_print_info();

    // HID インタフェースごとの様子。止まったときにどちらの壊れ方か見分けるため:
    //   xfer=busy  … 転送を出して待っている（動かしていないだけなら正常）
    //   xfer=FREE  … 転送が1本も出ていない = レポートの流れが途切れている
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    for (uint8_t i = 0; (i < CFG_TUH_HID); (i++)) {
        if ((!usbhost_hid_daddr[i]))
            continue;
        const uint8_t pr = tuh_hid_interface_protocol(usbhost_hid_daddr[i], i);
        printf(
            "[hid]  addr=%u inst=%u %-8s xfer=%s  last report %lu ms ago\n",
            usbhost_hid_daddr[i], i,
            ((pr == HID_ITF_PROTOCOL_KEYBOARD)
                 ? "keyboard"
                 : ((pr == HID_ITF_PROTOCOL_MOUSE) ? "mouse" : "none")),
            (tuh_hid_receive_ready(usbhost_hid_daddr[i], i) ? "FREE" : "busy"),
            (unsigned long)(now - usbhost_hid_last_ms[i]));
    }
    usbkbd_print_hw();
}

// ---- 端点の一覧（ファイラーの F8、2026-10-10。2026-12-01 に HCD のプールへ） ----
//
// 0.21.0 の RP2 ホストは、EP0 を含む全端点を EPX のラウンドロビンで回し、
// `int_ep_addr_ctrl` のハードウェア枠を使わない。開いている端点は HCD の
// 端点プール（`ep_pool`）から読み、開いた順に 1 行ずつ書く。

// 機器の種類を短く（HID はインスタンスごとに並べる）
static void dev_kind(uint8_t a, char *buf, unsigned n) {
    if ((a > CFG_TUH_DEVICE_MAX)) {
        snprintf(buf, n, "hub");
        return;
    }
    for (unsigned i = 0; (i < 2); (i++)) {
        usbufi_drive_t d;
        if ((usbufi_drive(i, (&d)) && (d.daddr == a))) {
            snprintf(buf, n,
                     (d.optical ? "CD/DVD (ATAPI)" : "floppy (UFI/CBI)"));
            return;
        }
    }
    if (tuh_msc_mounted(a)) {
        snprintf(buf, n, "storage (BOT)");
        return;
    }
    if ((midi_usb_daddr() == a)) {
        snprintf(buf, n, "MIDI");
        return;
    } // USB MIDI（2026-11-15）
    // HID のインスタンスの番号は全体で通し（TinyUSB 0.18）。機器の中の何番目かではないので、全部を見てこの機器のものを拾う
    int k = 0;
    for (uint8_t i = 0; ((i < CFG_TUH_HID) && (k < ((int)n - 12))); (i++)) {
        if ((!tuh_hid_mounted(a, i)))
            continue;
        const uint8_t p = tuh_hid_interface_protocol(a, i);
        const char *s =
            (((p == HID_ITF_PROTOCOL_KEYBOARD)
                  ? "keyboard"
                  : ((p == HID_ITF_PROTOCOL_MOUSE)
                         ? "mouse"
                         : (usbpad_is_pad(a, i) ? "gamepad" : "HID"))));
        k += snprintf((buf + k), (n - (unsigned)k), "%s%s", (k ? "+" : ""), s);
    }
    if ((!k)) {
        snprintf(buf, n, "(no class mounted)");
        return;
    } // 例: 媒体の無いカードリーダー、LAN アダプタ
}

// sgnano: TinyUSB マスターの端点プール（外部チェックアウトの hcd_rp2040.c が公開）。
// 素の TinyUSB（この 2 つが無い）でもリンクできるよう weak にし、無いときは一覧を「読めない」と出す。
extern unsigned hcd_rp2040_ep_pool_size(void) __attribute__((weak));
extern bool hcd_rp2040_ep_info(unsigned slot, uint8_t *dev_addr,
                               uint8_t *ep_addr, uint8_t *xfer,
                               uint8_t *interval, uint16_t *mps)
    __attribute__((weak));

void usbdiag_int_ep_line(unsigned i, char *buf, unsigned n) {
    // 【0.21.0/マスターで書き直し】マスターの RP2 ホストは、割り込み端点も含め**全端点を EPX のラウンドロビンで
    // ポーリング**し、`int_ep_addr_ctrl`/`int_ep_ctrl` のハードウェア枠へは書かない。代わりに、HCD の端点プール
    // （`ep_pool`、`hcd_rp2040_ep_info` で読む）から**制御以外の端点**を開いた順に並べ、以前と同じ並び
    // （種類・向き・addr/ep・間隔・機器）で 1 端点 1 行ずつ出す。EP0 は出さない（以前の一覧も出していない）。
    // 機器が外れればプールから消えるので、行も自動で消える。
    const unsigned pool =
        ((hcd_rp2040_ep_pool_size ? hcd_rp2040_ep_pool_size() : 0));
    if (((!hcd_rp2040_ep_info) || (!pool))) {
        snprintf(buf, n, "EP%-2u  (EP pool not readable)", (i + 1u));
        return;
    }
    uint8_t da = 0, ea = 0, xf = 0, iv = 0;
    uint16_t mps = 0;
    unsigned seen = 0;
    bool found = false;
    for (unsigned slot = 0; (slot < pool); (slot++)) {
        if ((!hcd_rp2040_ep_info(slot, (&da), (&ea), (&xf), (&iv), (&mps))))
            continue;
        if ((tu_edpt_number(ea) == 0))
            continue; // 制御（EP0）は出さない
        if (((seen++) == i)) {
            found = true;
            break;
        }
    }
    if ((!found)) {
        snprintf(buf, n, "EP%-2u  (free)", (i + 1u));
        return;
    }
    static const char *const type[4] = {"ctrl", "iso", "bulk", "int"};
    uint16_t vid = 0, pid = 0;
    char kind[40] = "(not mounted)";
    char where[24] = "";
    const uint8_t a = da;
    bool mounted = ((tuh_mounted(a) || (a > CFG_TUH_DEVICE_MAX)));
    if (mounted) {
        tuh_vid_pid_get(a, (&vid), (&pid));
        dev_kind(a, kind, sizeof kind);
        hcd_devtree_info_t ti;
        hcd_devtree_get_info(a, (&ti));
        if (ti.hub_addr)
            snprintf(where, sizeof where, "hub %u-%u", ti.hub_addr,
                     ti.hub_port);
        else
            snprintf(where, sizeof where, "root port");
    }
    snprintf(
        buf, n, "EP%-2u %-4s %-3s %s %3u / %-2u %3u ms %s %04X:%04X %-19s %s",
        (i + 1u), type[(xf & 3u)], ((ea & TUSB_DIR_IN_MASK) ? "IN" : "OUT"),
        (mounted ? "on " : "off"), a, (unsigned)tu_edpt_number(ea),
        (unsigned)iv,
        ((mounted && (tuh_speed_get(a) == TUSB_SPEED_LOW)) ? "LS" : "  "), vid,
        pid, kind, where);
    (void)mps;
}

// ---- ハブのポート状態を番号で直接読む（診断・2026-11-29）----
// パッドが列挙されないとき、ハブがそのポートを「接続なし」「過電流」「給電なし」の
// どれと見ているかを読む。`HUBSTAT <hub> <port>` から呼ぶ。挙動は変えない。
static hub_port_status_response_t hubstat_st;
// 遠隔コマンドから来たハブ・ポートの番号を確かめる（2026-12-04、監査 H3）。ハブ用の番地の範囲にあって載っている
// ハブ・ポート 1〜15 だけを TinyUSB へ渡す（範囲外を渡すと hub.c の中で配列の外を触る・assert になる）。
// uint8_t に潰す前の値で見る（256 以上が下の 8 ビットで別のハブにならないように）
static bool hub_arg_ok(unsigned hub, unsigned port) {
    if (((hub <= CFG_TUH_DEVICE_MAX) || (hub > (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB))))
        return false;
    if (((port < 1u) || (port > 15u)))
        return false;
    return tuh_mounted((uint8_t)hub);
}
static uint8_t hubstat_hub, hubstat_port;
static void hubstat_done(tuh_xfer_t *xfer) {
    if ((xfer->result != XFER_RESULT_SUCCESS)) {
        printf("[hub] %u port %u: status %s\n", hubstat_hub, hubstat_port,
               ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED"));
        return;
    }
    // 【0.21.0/マスター】hub_port_get_status は hub_port != 0 のとき resp を無視して共有バッファに書く。
    // 実際の値は hub_port_get_status_local で取る。
    if ((!hub_port_get_status_local(hubstat_hub, hubstat_port,
                                    (&hubstat_st)))) {
        printf("[hub] %u port %u: no local status\n", hubstat_hub,
               hubstat_port);
        return;
    }
    const hub_port_status_response_t *st = (&hubstat_st);
    printf(
        "[hub] %u port %u: status=%04x change=%04x%s%s%s%s%s%s power=%u low=%u high=%u\n",
        hubstat_hub, hubstat_port, st->status.value, st->change.value,
        (st->status.connection ? " CONNECTED" : ""),
        (st->status.port_enable ? " ENABLED" : ""),
        (st->status.suspend ? " SUSPENDED" : ""),
        (st->status.over_current ? " OVER_CURRENT" : ""),
        (st->status.reset ? " RESET" : ""),
        (st->change.over_current ? " C_OVER_CURRENT" : ""),
        st->status.port_power, st->status.low_speed, st->status.high_speed);
}
bool usbhub_port_status(unsigned hub, unsigned port) {
    if ((!hub_arg_ok(hub, port)))
        return false;
    hubstat_hub = (uint8_t)hub;
    hubstat_port = (uint8_t)port;
    printf("[hub] %u port %u: asking for the port status\n", hub, port);
    return hub_port_get_status((uint8_t)hub, (uint8_t)port, (&hubstat_st),
                               hubstat_done, 0);
}

// ---- ハブのポートをリセットして列挙をやり直す（診断・2026-11-29）----
// ハブは「接続済み・enable」なのに機器表に居ないとき、ポートをリセットして
// DEVICE_ATTACH からやり直す。他のポートには触らない。
static uint8_t hubreset_hub, hubreset_port;
static void hubreset_done(tuh_xfer_t *xfer) {
    const bool ok = ((xfer->result == XFER_RESULT_SUCCESS));
    printf(
        "[hub] %u port %u reset: %s\n", hubreset_hub, hubreset_port,
        (ok ? "OK"
            : ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED")));
    if ((!ok))
        return;
    /*
     * hub.c の connection_port_reset_complete() と同じことをする。
     * hub_port_reset() を自前のコールバックで呼ぶと、この DEVICE_ATTACH が
     * 抜けるため、ポートが enable になっても列挙が始まらない（2026-11-29 実機）。
     */
    hcd_event_t event = {
        .rhport = usbh_get_rhport(xfer->daddr),
        .event_id = HCD_EVENT_DEVICE_ATTACH,
        .connection = {.hub_addr = xfer->daddr, .hub_port = hubreset_port},
    };
    printf("[hub] %u port %u: submitting DEVICE_ATTACH\n", hubreset_hub,
           hubreset_port);
    hcd_event_handler((&event), false);
}
bool usbhub_port_reset(unsigned hub, unsigned port) {
    if ((!hub_arg_ok(hub, port)))
        return false;
    hubreset_hub = (uint8_t)hub;
    hubreset_port = (uint8_t)port;
    printf("[hub] %u port %u: reset (re-enumerate)\n", hub, port);
    return hub_port_reset((uint8_t)hub, (uint8_t)port, hubreset_done, 0);
}

// ---- ハブのポートの電源を入れ直す（診断・2026-11-30）----
// ポートのリセットでは戻らない機器（2 段目のハブの先の Switch Pro 互換パッド）を、
// 一度 PORT_POWER を落として入れ直す。USB の仕様では、機器はバスパワーが切れると
// アドレスも状態も忘れて 0 からやり直す。他のポートには触らない。
static uint8_t hubpwr_hub, hubpwr_port, hubpwr_step;
static uint32_t hubpwr_at_ms;
static uint32_t now_ms_(void) {
    return to_ms_since_boot(get_absolute_time());
}

static void hubpwr_on_done(tuh_xfer_t *xfer) {
    if ((xfer->result != XFER_RESULT_SUCCESS)) {
        printf("[hub] %u port %u: power on %s\n", hubpwr_hub, hubpwr_port,
               ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED"));
        hubpwr_step = 0;
        return;
    }
    printf("[hub] %u port %u: power on\n", hubpwr_hub, hubpwr_port);
    hubpwr_step = 3;
    hubpwr_at_ms = ((now_ms_() + 300u)); // 機器が起動するのを待ってからリセット
}
static void hubpwr_off_done(tuh_xfer_t *xfer) {
    if ((xfer->result != XFER_RESULT_SUCCESS)) {
        printf("[hub] %u port %u: power off %s\n", hubpwr_hub, hubpwr_port,
               ((xfer->result == XFER_RESULT_STALLED) ? "STALLED" : "FAILED"));
        hubpwr_step = 0;
        return;
    }
    printf("[hub] %u port %u: power off (waiting 500 ms)\n", hubpwr_hub,
           hubpwr_port);
    hubpwr_step = 2;
    hubpwr_at_ms = ((now_ms_() + 500u));
}
bool usbhub_port_power_cycle(unsigned hub, unsigned port) {
    if ((!hub_arg_ok(hub, port)))
        return false;
    if (hubpwr_step)
        return false; // 前の入れ直しがまだ終わっていない（上書きしない。監査 M16）
    hubpwr_hub = (uint8_t)hub;
    hubpwr_port = (uint8_t)port;
    hubpwr_step = 1;
    printf("[hub] %u port %u: power cycle\n", hub, port);
    if ((!hub_port_clear_feature((uint8_t)hub, (uint8_t)port,
                                 HUB_FEATURE_PORT_POWER, hubpwr_off_done, 0))) {
        hubpwr_step = 0; // 断られた: 段を戻す（監査 M16）
        return false;
    }
    return true;
}
// USB のタスクから定期的に呼ぶ（待ちをコールバックの中でしない）
void usbdiag_poll(void) {
    if ((!hubpwr_step))
        return;
    if (((int32_t)(now_ms_() - hubpwr_at_ms) < 0))
        return;
    if ((hubpwr_step == 2)) {
        hubpwr_step = 4;
        if ((!hub_port_set_feature(hubpwr_hub, hubpwr_port,
                                   HUB_FEATURE_PORT_POWER, hubpwr_on_done,
                                   0))) {
            printf("[hub] %u port %u: could not power on\n", hubpwr_hub,
                   hubpwr_port);
            hubpwr_step = 0;
        }
    } else if ((hubpwr_step == 3)) {
        hubpwr_step = 0;
        (void)usbhub_port_reset(hubpwr_hub, hubpwr_port);
    }
}
