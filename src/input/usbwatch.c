// USB ホストの見張りと作り直し（2026-10-03 のリファクタリングで usbkbd.c から分けた）
//
// 列挙が黙って失敗した / 機器が減ったまま戻らない / 入力が途絶えた / 制御転送が詰まった、を見張り、
// 必要ならホストスタックを作り直す。どれも実機で踏んだ事象への手当て（docs/notes/usb.md）。

#include "input/usbkbd.h"
#include "input/usbfix.h"
#include "input/usblog.h"
#include "input/usbhost_internal.h"
#include "input/usbmouse.h"
#include "input/usbpad.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"
#include "host/hcd.h"
#include "host/hub.h"
#include "hardware/structs/usb.h"
#include "hardware/structs/usb_dpram.h"
#include "hardware/sync.h"

static bool
is_hid_addr(uint8_t daddr); // このアドレスが入力機器か（下で定義。2026-11-05）

static unsigned
    hid_peak; // これまでに同時にマウントされた入力機器（HID）の最大数
static bool
    reset_pending; // HID 以外が消えた: そのハブのポートだけを作り直す（2026-10-28）
static uint8_t reset_hub, reset_port, reset_tries;
static uint32_t reset_due_ms, reset_retry_ms;
static bool
    reset_is_hid; // 予約した相手が入力機器だった（2026-11-05、積み残し 51）
static uint32_t
    reset_attach_ms; // 予約したときの「最後の接続」の時刻。新しい接続が来たら待ち直す
static uint8_t
    reset_start_fails; // ポートリセットを始められなかった回数（制御パイプが塞がっている。2026-11-18）
// リセットを始められないまま、これだけ続いたらあきらめる（200ms ごとに試すので約 5 秒。2026-12-04、監査 H4）
#define USB_RESET_START_FAILS_MAX 25u
static uint32_t
    reset_vp; // 予約のきっかけになった機器の VID:PID（別のポートに戻ったのを見分ける。2026-11-18）
// ポートリセットの最中・直後（2026-11-05、積み残し 51 の実機）。
// リセットで機器が外れると、その unmount が新しい「機器が消えた」として届き、
// 同じポートをもう一度リセットする連鎖になる。リセット中の unmount は予約しない。
static bool port_reset_in_flight;
static uint32_t port_reset_done_ms;
// [addr] その機器の上流でいちばん外側のハブと、そのハブのポート（マウント時に覚える）。
// 光学ドライブは中にハブを持つので、抜くと親の内蔵ハブごと消える。抜けた時点では親をたどれないため、
// 生きているうちに「外側のハブのポート」を覚えておく（2026-10-28）。
// HID はもう1組、**いちばん近いハブのポート**も覚える（2026-11-05、積み残し 51）。同じ内側のハブに
// タブレットとキーボードが並んでいるとき、外側のポートをリセットすると内側のハブごと落ちて、
// もう片方まで消えるため。近いハブが消えているときは外側へ落ちる。
static uint8_t dev_reset_hub[CFG_TUH_DEVICE_MAX + 1];
static uint8_t dev_reset_port[CFG_TUH_DEVICE_MAX + 1];
static uint8_t dev_local_hub[CFG_TUH_DEVICE_MAX + 1];
static uint8_t dev_local_port[CFG_TUH_DEVICE_MAX + 1];
static bool
    dev_low_speed[CFG_TUH_DEVICE_MAX +
                  1]; // ハブ越しの Low Speed（タブレット等。2026-11-05）
volatile bool
    usbwatch_hold_drop; // 立っている間は「機器が減った」で作り直さない（Doom の間。2026-10-24）
static uint32_t drop_due_ms;  // 減ったまま戻らないときの作り直しの期限
static uint8_t stuck_buf[18]; // 制御転送が詰まっていないか試すための読み出し先
static uint32_t stuck_next_ms, stuck_started_ms;
static bool stuck_pending;
static unsigned stuck_count; // マウントされている機器の数（ハブ自身も含む）

// ---- 列挙が黙って失敗したときの作り直し（2026-09-24） ----
//
// 【実測】ハブを2段はさむと、14回に2回ほど「接続イベントは3回来るのに何もマウントされない」
// 状態になる。RAM に貯めた TinyUSB のログで原因を特定した:
//   - `process_enumeration 1496: ASSERT FAILED`
//     = 設定記述子の wTotalLength が CFG_TUH_ENUMERATION_BUFSIZE を超えた（読めた値が壊れている）
//   - `process_set_config 566: ASSERT FAILED`（hid_host.c）
//     = HID の設定中の制御転送が成功以外で返った
// どちらも**ハブ経由の制御転送が1回こけただけ**で、TinyUSB は assert で打ち切り、
// **そのまま再試行しない**。機器は `connected=1` のまま残るので、抜き差しするまで直らない。
// アプリのループは止まらない（ウォッチドッグでは救えない）。
// → ここで気づいて、ホストスタックごと作り直す。
// ハブも含めて、マウントされているアドレスがあるか。
// 【重要・2026-10-03】TinyUSB はハブについて tuh_mount_cb を呼ばないので、usbhost_mounted_n にハブは入らない。
// 光学ドライブ（1132:4511）は中にハブを持つ複合機で、まずハブが、続いてハブの先の機器が1台ずつ列挙される。
// 1台あたり 0.5 秒以上かかるので、ハブ以外の最初の機器がマウントされるまでに 3 秒を越える。
// ハブを数えずに「何もマウントされていない」と判定すると、**列挙の最中にホストを作り直し**、
// アドレスが回収されないまま重なって尽き（enum_request_set_addr の assert）、アプリのループが
// TinyUSB のイベント処理から抜けなくなってウォッチドッグで再起動していた（docs/notes/usb.md）。
static bool anything_mounted(void) {
    if (usbhost_mounted_n)
        return true;
    for (uint8_t a = 1; (a <= (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB)); (a++))
        if (tuh_mounted(a))
            return true; // ハブ（列挙が進んでいる）
    return false;
}

// クラスドライバの無い機器（Billboard の 2109:8888 など）は、TinyUSB の SET_CONFIGURATION まで
// 通っていても `tuh_mount_cb` が来ないことがある。その場合 `usbhost_mounted_n` は 0 のままで、
// 「ハブしかいない」と誤判定してホストを作り直し続けた（2026-10-23、積み残し 53）。
// 設定の済んだ機器（ハブを除く）が1台でもいれば、その先の列挙は進んでいるものとして扱う。
static bool configured_device_present(void) {
    for (uint8_t a = 1; (a <= CFG_TUH_DEVICE_MAX); (a++))
        if (tuh_mounted(a))
            return true;
    return false;
}

#ifndef SGNANO_USB_REINIT_MS
#define SGNANO_USB_REINIT_MS                                                   \
    3000 // 何もマウントされないまま、これだけ経ったら作り直す
#endif
// ハブだけがマウントされていて、その先の機器が1台も載らないまま、これだけ経ったら作り直す。
// 【2026-10-03】ハブの先の列挙が `process_enumeration` の assert（ハブ越しの制御転送が1回こけて
// 設定記述子の長さが壊れて読める）で黙って失敗すると、TinyUSB は再試行しない。制御転送そのものは
// 詰まっていないので stuck_check にも掛からない。ハブの先の機器は実測で3〜5秒で載るので、
// 10秒なら列挙の途中には割り込まない（3秒で割り込むとアドレスが尽きて再起動の連鎖になった）。
#ifndef SGNANO_USB_REINIT_HUB_MS
#define SGNANO_USB_REINIT_HUB_MS 10000
#endif
#ifndef SGNANO_USB_REINIT_MAX
#define SGNANO_USB_REINIT_MAX                                                  \
    5 // 作り直す回数の上限（機器が無いときに延々やらないため）
#endif

volatile uint32_t usbkbd_reinit_count;
volatile uint32_t
    usbwatch_host_restarts; // ホストを作り直した回数（2026-11-05、積み残し 28 の見張り）
static uint32_t reinit_due_ms; // 0 = まだ待ち始めていない
static bool
    reinit_hub_only; // 待ち始めたときハブだけがいたか（期限の長さが違う）

// ホストスタックを作り直す（列挙の失敗からの自動復帰と、R キーの手動実行で共用）
// 【重要・2026-09-25】作り直しには**間隔の下限**を設ける。
// 作り直すと全機器が外れて列挙し直しになるので、その最中に「機器が減った」「詰まった」と
// 判定されると、また作り直す。実測で数秒おきの再列挙が延々と続き、
// パッドの設定（振動・LED）が毎回消えるため何を送っても効かない状態になった。
#define HOST_RESTART_MIN_MS 8000
static uint32_t host_restart_ms; // 直近に作り直した時刻（0 = まだ）

static bool
    in_host_restart; // host_restart() の最中（そのときの「外れた」は利用者の抜き差しではない）
// USB ホストを作り直す（どの見張りもここを通る）。前の作り直しから HOST_RESTART_MIN_MS たっていなければ断る
static bool host_restart(const char *why) {
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if ((host_restart_ms &&
         ((int32_t)(now - host_restart_ms) < HOST_RESTART_MIN_MS))) {
        printf(
            "[usb] not restarting yet (%s) -- the last restart was %u ms ago\n",
            why, (unsigned)(now - host_restart_ms));
        return false;
    }
    host_restart_ms = ((now ? now : 1));
    usbwatch_host_restarts++;
    // 【重要・2026-09-25】機器数の山と催促の予定も戻すこと。戻さないと、作り直した直後の
    // 「まだ1台も戻っていない」状態が『機器が減った』と判定され、また作り直しになる。
    // 手で頼んだときだけ戻していたのが漏れで、これが堂々巡りの一因だった。
    hid_peak = 0;
    drop_due_ms = 0;
    reset_pending = false;
    port_reset_in_flight = false; // リセットの途中で作り直すと、完了が届かず残った（監査 M14）
    usbfix_reset(); // 制御転送の最中の印も下ろす（監査 M13）
    printf("[usb] restarting the USB host stack (%s)\n", why);
    in_host_restart =
        true; // この間の「外れた」は利用者の抜き差しではない（覚えた機器を忘れない）
    tuh_deinit(
        BOARD_TUH_RHPORT); // 中で tuh_umount_cb が呼ばれ、機器の記録も消える
    in_host_restart = false;
    kbd_reset(); // つながり・キーのリング・NKRO（マウントし直しで判定し直す）
    usbmouse_reset();
    usbpad_reset();
    memset(usbhost_hid_daddr, 0, sizeof usbhost_hid_daddr);
    stuck_pending = false;
    stuck_count = 0;
    // tuh_init の新しい形。NULL では役割が決まらないので明示する（2026-12-01）。
    const tusb_rhport_init_t host_init = {
        .role = TUSB_ROLE_HOST,
        .speed = TUH_OPT_HIGH_SPEED ? TUSB_SPEED_HIGH : TUSB_SPEED_FULL,
    };
    tusb_init(BOARD_TUH_RHPORT, (&host_init));
    usbhost_disable_seq_error_panic();
    return true;
}

// ドライバから作り直しを頼む（間隔の下限は守る。断られたら false）。
// 【2026-10-03】光学ドライブが固まり、BOT のリセット要求（制御転送）にも答えないとき、
// 制御転送の詰まりの見張り（stuck_check）が気づくまで 10 秒以上かかっていた。
// 詰まりが確定した側から、その場で頼めるようにする。
bool usbkbd_request_restart(const char *why) {
    return host_restart(why);
}

// 手で頼まれた作り直し（R キー・遠隔コマンド）。間隔の下限を無視する
void usbkbd_restart(void) {
    hid_peak = 0;
    drop_due_ms = 0;
    host_restart_ms = 0; // 手で頼まれたときは間隔の下限を無視する
    host_restart("requested");
}

// ---- 機器が減ったまま戻らないときの作り直し（2026-09-25、2026-10-28 に HID とそれ以外で分けた） ----
//
// 【実測】ハブ経由だと、キーボードが勝手に外れる（ハブがポートの切断を報告する）ことがある。
// 残りの機器がマウントされたままなので `usbhost_mounted_n != 0` で、上の `reinit_check()` は働かない。
// 物理的に挿さっていてもハブが再接続を報告しないことがあり、**抜き差しするまで戻らない**。
// → 最大数より減ったまま一定時間たったら、一度だけ作り直す。
//   本当に抜かれた場合に繰り返さないよう、作り直す前に基準を今の数へ下げる。
// 【2026-10-28】光学ドライブ（中にハブとカードリーダーを持つ複合機）を抜き差しすると、機器が減ったことで
// ホスト全体を作り直し、ほかの機器まで列挙し直していた（ユーザー報告の「列挙しなおし」）。そこで:
//   - それ以外が減った: まず 10 秒待ち、**その機器の上流のハブのポートだけ**を PORT_RESET する（最大 3 回）。
//     戻らなければ最後の手段として 1 回だけホストを作り直す。このハブ（214B:7250）はポートリセットで
//     再接続を知らせないことがあり、実際には最後のホスト作り直しで戻る（2026-10-28 実測）
// 【2026-11-05、積み残し 51】HID も同じく、まず**その機器のハブのポートだけ**をリセットする（2 秒後）。
// ドックのハブの先にタブレットとキーボードを並べたとき、片方が外れるとホスト全体を作り直して
// もう片方まで数秒消えていた。ポートだけのリセットなら、残った機器はそのまま使える。
// 3 回試しても戻らない・親ハブが消えた・ルートポート直結で戻せない、のときだけホストを作り直す。
// 光学・カードリーダー・USB メモリは、利用者が抜いたのか機器側の一時的な切断かを区別できないので、
// いきなりホスト全体は作り直さない。入力機器の見張りは enum_stall_check もある。
#ifndef SGNANO_USB_DROP_MS
#define SGNANO_USB_DROP_MS                                                     \
    5000 // 入力機器（HID）が戻らないとき: ホストを作り直す
#endif
#ifndef SGNANO_USB_PORT_RESET_MS
#define SGNANO_USB_PORT_RESET_MS                                               \
    10000 // HID 以外: まず挿し直しを待ち、そのハブのポートだけをリセットする
#endif
#ifndef SGNANO_USB_HID_PORT_RESET_MS
#define SGNANO_USB_HID_PORT_RESET_MS                                           \
    2000 // HID: 入力が止まるので短く待ち、まずそのポートだけをリセットする（2026-11-05、積み残し 51）
#endif
#ifndef SGNANO_USB_HID_LOW_SPEED_RESET_MS
#define SGNANO_USB_HID_LOW_SPEED_RESET_MS                                      \
    10000 // ハブ越しの Low Speed HID（タブレット）: ポートリセットが再列挙を壊すので長く待つ
#endif
#define USB_PORT_RESET_TRIES 3
#define USB_PORT_RESET_GAP_MS 5000

// マウントされている入力機器の数（同じ機器が HID の口を 2 つ持つことがあるので、アドレスで数える）
static unsigned hid_mounted(void) {
    unsigned n = 0;
    for (uint8_t i = 0; (i < CFG_TUH_HID); (i++)) {
        const uint8_t a = usbhost_hid_daddr[i];
        if ((!a))
            continue;
        bool seen = false;
        for (uint8_t k = 0; (k < i); (k++))
            if ((usbhost_hid_daddr[k] == a)) {
                seen = true;
                break;
            }
        if ((!seen))
            n++;
    }
    return n;
}

// HID 以外が消えたときの、そのハブのポートだけの作り直し（2026-10-28）。
// ホスト全体を作り直すと、ほかの機器（キーボード・USB メモリ）まで列挙し直してしまう。
// 消えた機器の上流のハブとポートを覚えておき、戻らなければ PORT_RESET を数回試す。
// それでも戻らないハブのために、最後に 1 回だけホストを作り直す（呼び出し側）。
static void reset_done(tuh_xfer_t *xfer) {
    const unsigned h = (unsigned)(xfer->user_data >> 8);
    const unsigned p = (unsigned)(xfer->user_data & 0xFFu);
    port_reset_in_flight = false;
    port_reset_done_ms = to_ms_since_boot(get_absolute_time());
    printf("[usb] hub %u port %u reset %s\n", h, p,
           ((xfer->result == XFER_RESULT_SUCCESS) ? "ok" : "failed"));
}

// そのハブのポートに、いまマウントされている機器があるか（2026-11-05、積み残し 51）。
// 抜き差しが速いと、古いアドレスの unmount が新しい機器の mount のあとに届く。そのまま
// 予約したポートリセットを実行すると、**戻ってきた機器**を自分で落としてしまう。
// どのアドレスが載っているかも返す（HID の口の有無を見るため。2026-11-05）。
static uint8_t mounted_device_on_port(uint8_t hub, uint8_t port) {
    if ((!hub))
        return 0;
    // ハブのアドレスも見る（2026-11-18 実機）。CFG_TUH_DEVICE_MAX までだと、
    // **2 段目のハブが戻っているのに「空のポート」と判定**し、その親ポートをリセットして
    // ハブごと落としていた（LAN を抜き挿しすると MIDI も道連れになり、3 回のリセットのあと
    // ホスト全体の作り直しになった）。ハブは DEVICE_MAX+1..+HUB に載る。
    for (uint8_t a = 1; (a <= (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB)); (a++)) {
        if ((!tuh_mounted(a)))
            continue;
        hcd_devtree_info_t ti;
        hcd_devtree_get_info(a, (&ti));
        if (((ti.hub_addr == hub) && (ti.hub_port == port)))
            return a;
    }
    return 0;
}

// そのハブのポートに、マウント済みの機器がいるか

// 予約のきっかけになった機器が、別のハブ・ポートに載っているか（2026-11-18）。
// ハブを別のポートへ挿し直したとき、古いポートは空のままなので、そのポートを 3 回リセットして
// ホスト全体を作り直していた。機器そのものが戻っていれば、古いポートは触らない。
static bool device_mounted_elsewhere(uint32_t vp, uint8_t hub, uint8_t port) {
    if ((!vp))
        return false;
    for (uint8_t a = 1; (a <= CFG_TUH_DEVICE_MAX); (a++)) {
        if ((!tuh_mounted(a)))
            continue;
        uint16_t vid, pid;
        if ((!tuh_vid_pid_get(a, (&vid), (&pid))))
            continue;
        if (((((uint32_t)vid << 16) | pid) != vp))
            continue;
        hcd_devtree_info_t ti;
        hcd_devtree_get_info(a, (&ti));
        if (((ti.hub_addr != hub) || (ti.hub_port != port)))
            return true;
    }
    return false;
}

// 見張り: 機器が減ったまま戻らない。予約したハブのポートだけをリセットし、3 回だめならホストを作り直す（2026-10-28 / 11-05）
void usbwatch_drop_check(void) {
#if SGNANO_USB_MINIMAL
    return;
#endif
    const uint32_t now = to_ms_since_boot(get_absolute_time());

    // 予約したあとに新しい接続があったら、その列挙に時間をやる（2026-11-05、積み残し 51）。
    // ここで待たずにポートをリセットすると、挿し直した機器の列挙を途中で壊す。
    // Low Speed のタブレットは列挙に 5 秒以上かかることがあるので 10 秒待つ。
    if ((reset_pending && (usblog_attach_ms != reset_attach_ms))) {
        reset_attach_ms = usblog_attach_ms;
        reset_due_ms = ((now + 10000));
        printf(
            "[usb] a device was attached -- waiting 10 s before resetting hub %u port %u\n",
            reset_hub, reset_port);
    }

    // まず、HID 以外の消失で予約したハブのポートの作り直しを進める
    if (((reset_pending && ((int32_t)(now - reset_due_ms) >= 0)) &&
         ((!reset_retry_ms) || ((int32_t)(now - reset_retry_ms) >= 0)))) {
        const uint8_t on_port = mounted_device_on_port(reset_hub, reset_port);
        if ((!tuh_mounted(reset_hub))) {
            reset_pending = false;
            printf("[usb] hub %u is gone -- not resetting port %u\n", reset_hub,
                   reset_port);
        } else if ((on_port &&
                    (((!reset_is_hid) || (on_port > CFG_TUH_DEVICE_MAX)) ||
                     is_hid_addr(on_port)))) {
            // 抜き差しが速く、古い unmount が新しい mount のあとに届いた場合。
            // ここでリセットすると、戻ってきた機器を自分で落とす（2026-11-05 実機）。
            // ただし、戻った機器が HID の口を持たない（タブレットが別モードで載った）ときは
            // 取りやめず、下の else でポートをリセットして列挙し直す。
            // **戻っているのがハブなら必ず取りやめる**（2026-11-18 実機）。2 段目のハブが
            // 戻っているのに親ポートをリセットすると、その下の機器ごと落としてしまう。
            reset_pending = false;
            printf(
                "[usb] hub %u port %u already has a device -- not resetting it\n",
                reset_hub, reset_port);
        } else if (device_mounted_elsewhere(reset_vp, reset_hub, reset_port)) {
            // ハブごと別のポートへ挿し直した場合（2026-11-18 実機）。古いポートは空だが、
            // 機器はもう戻っている。ここで古いポートをリセットすると、3 回失敗して
            // ホスト全体の作り直しになる。
            reset_pending = false;
            printf(
                "[usb] the device is back on another port -- not resetting hub %u port %u\n",
                reset_hub, reset_port);
        } else {
            if ((((reset_is_hid && on_port) &&
                  (on_port <= CFG_TUH_DEVICE_MAX)) &&
                 (!is_hid_addr(on_port))))
                printf(
                    "[usb] hub %u port %u has a device without a HID interface -- resetting it to try again\n",
                    reset_hub, reset_port);
            reset_retry_ms = ((now + 200));
            const uintptr_t ud = ((((uintptr_t)reset_hub << 8) | reset_port));
            if (hub_port_reset(reset_hub, reset_port, reset_done, ud)) {
                port_reset_in_flight = true;
                reset_start_fails = 0;
                reset_tries++;
                printf(
                    "[usb] resetting hub %u port %u to bring the device back (try %u/%u)\n",
                    reset_hub, reset_port, reset_tries, USB_PORT_RESET_TRIES);
                reset_retry_ms = 0;
                if ((reset_tries >= USB_PORT_RESET_TRIES)) {
                    // このハブはポートリセットで再接続を知らせないことがある（実測: 214B:7250）。
                    // 最後の手段としてホストを作り直す。ここは 1 回だけ（HID の見張りとは別）。
                    reset_pending = false;
                                    if (reset_is_hid) {
                        // 入力機器（タブレット等）は、抜かれたままでもキーボードを道連れにしない。
                        // ここでホストを作り直すと、無関係なキーボードまで数秒消える（2026-11-05 実機）。
                        // 抜けたままとして受け入れ、挿し直されたら通常の接続として列挙する。
                        hid_peak = hid_mounted();
                        printf(
                            "[usb] the input device did not come back after %u port resets -- leaving it unplugged\n",
                            (unsigned)USB_PORT_RESET_TRIES);
                    } else {
                        printf(
                            "[usb] the device did not come back after %u port resets -- restarting the host\n",
                            (unsigned)USB_PORT_RESET_TRIES);
                        if ((!host_restart("a device did not come back"))) {
                            reset_pending = true;
                            reset_tries = 0;
                            reset_due_ms = ((now + USB_PORT_RESET_GAP_MS));
                        }
                    }
                } else {
                    reset_due_ms = ((
                        now +
                        USB_PORT_RESET_GAP_MS)); // 挿し直しが後だった場合にもう一度
                }
            } else if (((++reset_start_fails) == 5)) {
                // 制御パイプが詰まったままだと、リセットの要求そのものを出せない。
                // この間 usbwatch_stuck_check が止まっていると永久に始まらない（2026-11-18）。
                printf(
                    "[usb] could not start the reset of hub %u port %u -- the control pipe is busy\n",
                    reset_hub, reset_port);
            } else if ((reset_start_fails >= USB_RESET_START_FAILS_MAX)) {
                // 【2026-12-04、監査 H4】マスターでは詰まった制御転送を打ち切れない（ctrl_abort は何もしない）。
                // 予約したまま待ち続けると見張り全体が止まるので、あきらめて予約を下ろす。入力機器は抜けた
                // ままとして受け入れ、それ以外はホストを作り直す（作り直しが断られたら、予約を下ろしたまま
                // 次の見張りに任せる）
                reset_pending = false;
                            reset_start_fails = 0;
                printf(
                    "[usb] gave up resetting hub %u port %u -- the control pipe stayed busy\n",
                    reset_hub, reset_port);
                if (reset_is_hid)
                    hid_peak = hid_mounted();
                else
                    (void)host_restart("the control pipe stayed busy");
            }
        }
    }

    const unsigned hn = hid_mounted();
    // Doom の間（2026-10-24）: 減った数をそのまま受け入れる。作り直すと WAD のドライブも外れ、Doom が WAD を読めずに終わった
    // （使っていない USB メモリをパッドに差し替えたとき）
    if (((hn >= hid_peak) || usbwatch_hold_drop)) {
        hid_peak = hn;
        drop_due_ms = 0;
        return;
    }
    // その機器のハブのポートだけをリセットしている間は、ホスト全体を作り直さない（2026-11-05、積み残し 51）。
    // リセットで戻ればキーボード・タブレットの残りは列挙し直さずに済む。3 回失敗したら reset_pending 側が
    // host_restart() を呼ぶ。親ハブが消えたときは下の従来の判定へ落ちる。
    if (reset_pending) {
        drop_due_ms = 0;
        return;
    }
    if ((!drop_due_ms)) {
        drop_due_ms = ((now + SGNANO_USB_DROP_MS));
        return;
    }
    if (((int32_t)(now - drop_due_ms) < 0))
        return;
    drop_due_ms = 0;
    printf("[usb] an input device disappeared (%u of %u left)\n", hn, hid_peak);
    hid_peak = hn; // 本当に抜かれた場合に繰り返さないため
    host_restart("an input device disappeared");
}

// ---- 入力が完全に途絶えたら作り直す（既定 無効、2026-09-25） ----
//
// 【実測】ハブを2段カスケードすると、数十レポートで**すべての HID が同時に黙る**
// （マウスもキーボードも、ハブのステータス用エンドポイントまで止まる）。
// 単一ハブでは起きない。`R`（ホストの作り直し）だけが効く。
// → この構成を使いたい場合のために、任意で自動化できるようにしておく。
//
// **既定は無効**。有効にすると、触らずに放置しているだけでも作り直してしまうため
// （HID は状態が変わったときだけレポートを送るので、無操作と停止を区別できない）。
// カスケード構成で使うときだけ `-DSGNANO_USB_IDLE_RESTART_MS=<ms>` を付けること。
#ifndef SGNANO_USB_IDLE_RESTART_MS
#define SGNANO_USB_IDLE_RESTART_MS 0
#endif

// 見張り: 入力機器のレポートが長く来ない（SGNANO_USB_IDLE_RESTART_MS。既定は 0 = 使わない）
void usbwatch_idle_check(void) {
#if SGNANO_USB_IDLE_RESTART_MS
    if ((!usbhost_mounted_n))
        return; // 何も無いときは reinit_check の仕事
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    uint32_t newest = 0;
    bool any = false;
    for (uint8_t i = 0; (i < CFG_TUH_HID); (i++)) {
        if ((!usbhost_hid_daddr[i]))
            continue;
        if (((!any) || ((int32_t)(usbhost_hid_last_ms[i] - newest) > 0)))
            newest = usbhost_hid_last_ms[i];
        any = true;
    }
    if ((!any))
        return;
    if (((int32_t)(now - newest) < SGNANO_USB_IDLE_RESTART_MS))
        return;
    printf("[usb] no HID report for %u ms\n",
           (unsigned)SGNANO_USB_IDLE_RESTART_MS);
    host_restart("input went silent");
#endif
}

// ---- 制御転送が詰まったら作り直す（2026-09-25） ----
//
// 【実測・原因】ハブ2段カスケードで一定時間後にバス全体が黙る件の正体は、
// **制御転送（EP0）が1本返ってこなくなり、TinyUSB のホストスタックが詰まること**。
// `tuh_control_xfer()` は「1本ずつ」しか出せず、**非同期の制御転送にはタイムアウトが無い**ので、
// 返ってこないと以後どの制御転送も出せなくなる。すると列挙もハブのポート監視も進まず、
// インタラプト転送の完了処理まで止まる。実測の証拠:
//   - `[probe] addr=7: could not start (control busy)` が全アドレスで出る
//   - パッドとキーボードが `tuh_mounted()` で false（列挙が完了していない）
//   - SOF は動いている（448→451）のに `irqs` が凍結（147 で止まる）
// `R`（`tuh_deinit`+`tusb_init`）で確実に戻るのは、この状態が全部作り直されるから。
//
// 対処: **1秒ごとに制御転送を1本出してみる**。連続して出せない（または返ってこない）なら
// 詰まったと判断してホストを作り直す。機器記述子の読み出しなので副作用は無く、
// 毎秒1本ぶんの帯域しか使わない。**操作の有無に依存しない**のが利点
// （HID のレポートは触らないと来ないので、それでは判定できない）。
#ifndef SGNANO_USB_STUCK_CHECK_MS
#define SGNANO_USB_STUCK_CHECK_MS 1000 // この間隔で制御転送が出せるか試す
#endif
#ifndef SGNANO_USB_STUCK_MAX
#define SGNANO_USB_STUCK_MAX 5 // 連続でこれだけ駄目なら作り直す
#endif
// 200ms 間隔で連続してこれだけ塞がっていたら、1回ぶんの「駄目」として数える（= 約10秒）
#define STUCK_BUSY_MAX 50

volatile uint32_t usbkbd_stuck_restarts;

static uint32_t stuck_busy; // 連続して「塞がっていて出せなかった」回数

// 生存確認の制御転送が返ってきた（成功なら「詰まっていない」に戻す）
static void stuck_done(tuh_xfer_t *xfer) {
    stuck_pending = false;
    if ((xfer->result != XFER_RESULT_SUCCESS))
        return;      // 打ち切った（失敗で返した）ものは「返ってきた」に数えない
    stuck_count = 0; // 出せて返ってきた = 詰まっていない
    stuck_busy = 0;
}

#if SGNANO_USB_STUCK_CHECK_MS
// 生存確認の相手を選ぶ。引き受け手のいる機器が無ければ 0
static uint8_t stuck_target(void) {
    // 【重要・2026-09-26】**ドライバが引き受けている機器**を相手に選ぶこと。
    // 「最初にマウントされた機器」を無条件に選ぶと、**引き受け手のいない機器**
    // （UFI の USB フロッピー等）が相手になり、そこが応答しないと
    // 制御転送が返らないまま**バス全体が止まる**。
    // 実測: FDD(0644:0000) が addr=1 に付くと、10秒ごとに詰まりを検出して
    // 作り直す堂々巡りになり、ほかの機器が一切列挙できなくなった。
    // 【2026-10-17】入力機器（HID）を先に選ぶ。大容量記憶の機器は、HID が無いときだけ。MO（富士通 MCF3064AP + Cypress 04B4:6830）は、
    // 大容量記憶のコマンドの合間でも、中で書き込みの仕上げ（消去・書き込み・確かめ）をしている間は制御転送に答えず、生存確認が返らずに
    // 「詰まった」とホストを作り直していた（fs_compat.rb の書き込みの途中で MO が外れた）
    // 【2026-11-05】HID（キーボード・マウス）は制御端点をプローブしない。
    // 入力は interrupt 端点で来ており、ハブの負荷が高いと EP0 の生存確認が詰まって
    // ホスト全体の作り直しを招く（その結果 LAN や HDD まで落ちた）。HID の停止は
    // hid_rearm_check が見る。ここはストレージの制御端点だけを確かめる。
    for (uint8_t i = 1; (i <= (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB)); (i++)) {
        if ((!tuh_mounted(i)))
            continue;
        bool claimed = false;
#if CFG_TUH_MSC
        // 【重要】**ハブのアドレスでは呼んではいけない。**
        // TinyUSB の MSC は `_msch_itf[dev_addr-1]`（大きさ `CFG_TUH_DEVICE_MAX`）を
        // 引くので、ハブのアドレス（DEVICE_MAX より大きい）を渡すと**配列の外を読む**。
        // 実測: そのゴミで「ハブが MSC」と誤判定し、ハブへ制御転送を投げて詰まった。
        if (((i <= CFG_TUH_DEVICE_MAX) && tuh_msc_mounted(i))) {
            // 【2026-10-17】コマンドの最中の大容量記憶の機器は相手にしない。MO（富士通 MCF3064AP + Cypress 04B4:6830）は、書いたあと
            // 中で消去・書き込み・確かめをする間、次の読み出しのコマンドを抱えたまま制御転送に答えず、生存確認が 5 回返らずに
            // 「詰まった」とホストを作り直していた（320KB を書いて読み返すところで MO が外れた）。コマンドそのものの時間切れは呼び手が見る
            if ((!tuh_msc_ready(i)))
                continue;
            claimed = true;
        }
#endif
        if (claimed)
            return i;
    }
    // 【2026-10-03】引き受け手のいる機器が無ければ**ハブ**を相手にする。ハブはハブのドライバが引き受けているので、
    // 「応答しない機器を相手にして自分で詰まりを作る」心配がない。
    // これが無いと、ハブしかマウントされていない状態（ハブの先の列挙が止まった状態）を誰も見張らなかった。
    for (uint8_t i = (CFG_TUH_DEVICE_MAX + 1u);
         (i <= (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB)); (i++))
        if (tuh_mounted(i))
            return i;
    // 【重要】引き受け手が1台も無いなら**投げない**。
    // 「やむなく先頭」にすると、応答しない機器（UFI の USB フロッピー等）を
    // 相手にしてしまい、**自分で詰まりを作り出して延々と作り直す**。実測でそうなった。
    // 機器が1台もマウントされていない状況は `reinit_check()` の担当。
    return 0;
}

// 【0.21.0/マスター】制御転送の打ち切りは、TinyUSB の usbh が自分で行う
// （`CFG_TUH_CONTROL_TIMEOUT_MS` = 5 秒。HCD の RX_TIMEOUT も効く）。0.18.0 のときは ここで 2 秒で SIE を止めて
// 失敗の完了を差し込んでいた（ctrl_abort）が、マスターの EPX の状態機械と食い違って次の転送まで壊すので、
// 打ち切らない。【2026-12-04、監査 M15】何もしない ctrl_abort と、それに頼って届かなくなっていた分岐
// （生存確認の打ち切り・入力機器のポートの作り直しの予約 reset_force）は消した。

// 生存確認を1本出す。判定（作り直すかどうか）へ進むなら true、まだ何もしないなら false
static bool stuck_probe(uint32_t now) {
    if (((int32_t)(now - stuck_next_ms) < 0))
        return false;
    stuck_next_ms = ((now + SGNANO_USB_STUCK_CHECK_MS));
    const uint8_t a = stuck_target();
    if ((!a))
        return false;
    stuck_started_ms = now;
    stuck_pending = true;
    if (tuh_descriptor_get_device(a, stuck_buf, sizeof stuck_buf, stuck_done,
                                  0)) {
        stuck_busy = 0;
        return true;
    }
    // 【重要・2026-09-25】「塞がっていて出せなかった」を詰まりに数えてはいけない。
    // 他の制御転送が進行中なのは正常な一時状態で、パッドの有効化や LED の指示と
    // 重なるだけで数が貯まり、**存在しない詰まりを報告してホストを作り直していた**
    // （実測。振動の掃引のたびに作り直しが走り、パッドの入力まで巻き込まれた）。
    // DS3 の有効化で一度踏んだのと同じ誤り。**出せたものだけを数える。**
    // ただし「ずっと塞がったまま」は本物の詰まりなので、別枠で長めに見張る。
    stuck_pending = false;
    stuck_next_ms = ((now + 200)); // 短い間隔で出し直す
    // 【重要・2026-09-25】**連続して塞がり続けるのは本物の詰まり**なので、
    // そこで一気に作り直す。一度はここを「1回ぶんの駄目」として数えるだけにしたが、
    // それだと本物の詰まりからの復帰に約50秒かかった（実測）。
    // 一時的に塞がっているだけなら 10 秒も続かない。
    if (((++stuck_busy) >= STUCK_BUSY_MAX)) {
        stuck_busy = 0;
        const uint8_t *q = usbfix_setup_last;
        printf(
            "[usb] the control pipe has been busy for %u s -- really wedged (last SETUP to addr %u, %lu ms ago: %02X %02X %02X%02X %02X%02X %02X%02X)\n",
            (unsigned)((STUCK_BUSY_MAX * 200) / 1000), usbfix_setup_last_addr,
            (unsigned long)((time_us_32() - usbfix_setup_at_us) / 1000u), q[0],
            q[1], q[3], q[2], q[5], q[4], q[7], q[6]);
        stuck_count = SGNANO_USB_STUCK_MAX;
    }
    return true; // 【重要】ここで判定へ進まないと作り直しに届かない
}
#endif

// 大容量記憶のコマンドの最中の機器があるか（2026-10-17）。その間、データは epx の裏転送で送っていて、生存確認の SETUP は
// 預けられて裏転送が終わるまで出ない。MO は 1 回の転送の中で何秒も NAK を返す（中で消去・書き込み・確かめ）ので、
// 生存確認が返らずに「詰まった」とホストを作り直していた（相手がキーボードでも）。コマンドそのものの時間切れは呼び手が見る
static bool msc_in_flight(void) {
#if CFG_TUH_MSC
    for (uint8_t i = 1; (i <= CFG_TUH_DEVICE_MAX); (i++))
        if ((tuh_msc_mounted(i) && (!tuh_msc_ready(i))))
            return true;
#endif
    return false; // 背景 epx は 0.21.0 で使わない（2026-12-01）
}

// ---- 列挙を打ち切った機器を拾い直す（2026-10-24） ----
// ハブの先の機器の列挙が assert で打ち切られると（usbfix.c の usblog_assert_hook）、その機器は列挙されないまま残る。
// 「一度マウントされた入力機器が戻らない」の見張りは、起動してから一度も載らなかった機器には働かないので、起動のときに打ち切られた
// キーボード・パッドはずっと使えなかった（ユーザー報告「キーボードがききません」。ログは process_enumeration 1496 = 構成記述子の長さが
// 256 を越える。9 バイトの記述子の答えが前の中身のままだった。大容量記憶の読み書きと列挙が重なったと見ている）。
// 打ち切りのあと、接続の処理と大容量記憶の読み書きが 5 秒止んだら、ホストを作り直して全部を列挙し直す。1 回の起動で 2 回まで。
// Doom の間（usbwatch_hold_drop）は終わるまで待つ
void usbwatch_abort_check(void) {
    static uint32_t seen, retries;
    const uint32_t n = usbfix_enum_releases;
    if ((((n == seen) || (retries >= 2u)) || usbwatch_hold_drop))
        return;
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if ((usblog_attach_ms && ((now - usblog_attach_ms) < 5000u)))
        return; // まだほかの機器を列挙している
    static uint32_t quiet_since;
    if (msc_in_flight()) {
        quiet_since = 0;
        return;
    }
    if ((!quiet_since)) {
        quiet_since = ((now ? now : 1u));
        return;
    }
    if (((now - quiet_since) < 5000u))
        return;
    quiet_since = 0;
    // ほかの見張りが直前に作り直したばかりなら、その再列挙に任せる（2026-11-05、積み残し 28）。
    // 以前は host_restart_ms を 0 にして間隔の下限を無視していたため、「ハブだけ」の作り直しの直後に
    // もう一度作り直し、2 回続けて機器が消えることがあった。
    if ((!host_restart("enumeration aborted"))) {
        quiet_since = ((now ? now : 1u));
        return;
    }
    seen = n;
    retries++;
    printf(
        "[usb] %lu enumeration(s) were aborted -- restarted the host to enumerate again (%lu of 2)\n",
        (unsigned long)n, (unsigned long)retries);
}

// 見張り: 制御転送が詰まった（1 秒ごとの生存確認が続けて返らない）
void usbwatch_stuck_check(void) {
#if SGNANO_USB_STUCK_CHECK_MS
    if ((!anything_mounted()))
        return; // 何も無いときは reinit_check の仕事（ハブがいれば見張る）
    // そのハブのポートをリセットして直している間は、ほかの制御転送（生存確認）を出さない
    // （2026-11-05、積み残し 51）。列挙が詰まった直後は制御パイプがまだ危なく、キーボードへの
    // 生存確認が詰まると「10 秒 busy」でホスト全体の作り直しになり、キーボードまで外れる。
    if (reset_pending) {
        stuck_pending = false;
        stuck_count = 0;
        stuck_busy = 0;
        // ポートリセットを予約している間は、ほかの生存確認を出さない。制御転送が詰まっていれば
        // TinyUSB が 5 秒で打ち切る。それでも始められないときは、ポートリセットの側が 25 回（約 5 秒）で
        // あきらめる（usbwatch_drop_check、監査 H4）
        return;
    }
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    static uint32_t
        msc_busy_since; // 途切れずに読み書きの最中が続いている始め（0 = 最中でない）
    const bool msc_busy = msc_in_flight();
    if ((!msc_busy))
        msc_busy_since = 0;
    else if ((!msc_busy_since))
        msc_busy_since = ((now ? now : 1u));
    if ((msc_busy &&
         ((now - msc_busy_since) <
          60000u))) { // 大容量記憶の読み書きの最中: 見張りを止め、終わってから測り直す（60 秒続けば本物の詰まりとして見張る）
        if (stuck_pending)
            stuck_started_ms = now;
        else
            stuck_next_ms = ((now + SGNANO_USB_STUCK_CHECK_MS));
        stuck_busy = 0;
        return;
    }

    if (stuck_pending) {
        // TinyUSB が制御転送を自分で打ち切る（5 秒）までは、生存確認の返事を待つ（2026-12-04、監査 M15。
        // 以前の 2 秒では TinyUSB がまだ待っている間に「返らなかった」と数えていた）
        if (((int32_t)(now - stuck_started_ms) < 6000))
            return; // まだ待つ
        stuck_pending = false;
        stuck_count++; // 出せたのに返ってこない = 本物の兆候
        printf("[usb] control probe did not return (%u/%u)\n",
               (unsigned)stuck_count, (unsigned)SGNANO_USB_STUCK_MAX);
    } else if ((!stuck_probe(now))) {
        return;
    }

    if ((stuck_count >= SGNANO_USB_STUCK_MAX)) {
        stuck_count = 0;
        usbkbd_stuck_restarts++;
        printf("[usb] control transfers stuck (%u tries)\n",
               (unsigned)SGNANO_USB_STUCK_MAX);
        host_restart("control transfer wedged");
    }
#endif
}

// 見張り: 何もマウントされない・ハブだけのまま。クラスドライバの無い「設定済み」の機器も数える（積み残し 53）
void usbwatch_reinit_check(void) {
#if SGNANO_USB_MINIMAL
    return;
#endif
    if ((usbkbd_reinit_count >= SGNANO_USB_REINIT_MAX))
        return;
    // 機器がつながっている。クラスドライバの無い機器は mount_cb が来ないことがあるので、
    // TinyUSB の「設定済み」も見る（積み残し 53）。
    if ((usbhost_mounted_n || configured_device_present())) {
        static bool noted;
        if (((!usbhost_mounted_n) && (!noted))) {
            noted = true;
            printf(
                "[usb] a configured device has no class driver -- waiting instead of restarting the host\n");
        }
        reinit_due_ms = 0;
        reinit_hub_only = false;
        return;
    }
    const bool hubs =
        anything_mounted(); // ハブだけはいる（その先の列挙が進んでいるか、黙って失敗したか）

    const uint32_t now = to_ms_since_boot(get_absolute_time());
    // 状態が変わったら（何も無い <-> ハブだけ）期限を測り直す
    if (((reinit_due_ms == 0) || (hubs != reinit_hub_only))) {
        reinit_hub_only = hubs;
        reinit_due_ms =
            ((now + (hubs ? SGNANO_USB_REINIT_HUB_MS : SGNANO_USB_REINIT_MS)));
        return;
    }
    if (((int32_t)(now - reinit_due_ms) < 0))
        return;

    // 【重要・2026-09-25】間隔の下限で断られたときは**試行回数を消費しないこと**。
    // 数えてしまうと、一度も作り直さないまま上限5回を使い切る（実測で発生した）。
    usbkbd_reinit_count++;
    char why[48];
    snprintf(why, sizeof why, "%s, try %u/%u",
             (reinit_hub_only ? "only hubs mounted" : "nothing mounted"),
             (unsigned)usbkbd_reinit_count, (unsigned)SGNANO_USB_REINIT_MAX);
    if ((!host_restart(why)))
        usbkbd_reinit_count--; // 断られたぶんは数えない
    reinit_due_ms = 0;
}

// ---- 覚えた機器が戻らなければ作り直す（2026-10-04、積み残し 18）----
// 【実測】ホストを作り直したあと、使えていたキーボードが戻らないことがあった。形は2つ:
//   (a) アドレスまで割り当てられ（VID/PID は読める）、マウントの通知が来ない。列挙の途中でハブ越しの制御転送が
//       1回こけると TinyUSB は assert で打ち切り再試行しない（実測は HID の設定 `process_set_config 566`）
//   (b) キーボードがつながったハブそのものが列挙に失敗し（`process_enumeration 1496`）、先の機器がまとめていない
// FDD などほかの機器は載っているので、ほかの見張り（何もない / ハブだけ / 機器が減った）はどれも働かなかった。
// → **この起動のあいだにマウントされたことのある機器**（VID/PID で覚える）が、いない、または列挙が止まったまま
//    SGNANO_USB_ENUM_STALL_MS たったら作り直す。
// - **対象は入力機器（HID: キーボード・マウス・パッド）だけ**。HID がマウントされたときに覚える。
//   ほかの機器も対象にすると、この構成では作り直しのたびにどれか（LAN・カードリーダー・光学）が3割ほどの確率で
//   戻らず、そのための作り直しで全体の上限を使い切って、肝心のキーボードを救えなかった（実測、10回中3回）。
//   一度も載ったことのない機器（毎回列挙に失敗する 14CD:1212）にも反応しない
// - **利用者が抜いた機器は忘れる**（こちらの作り直しで外れたときは忘れない。host_restart() の最中かで見分ける）
// - 同じ機器のために ENUM_STALL_GIVE_UP 回作り直しても戻らなければ、その機器はあきらめる。全体の上限もある
// 【注意】tuh_mounted() は SET_CONFIGURATION が通った時点で真になり、その先のクラスドライバの設定が失敗しても
// 真のままなので、(a) の判定には使えない。マウントの通知（usbhost_mount_seen）で見る。
#ifndef SGNANO_USB_ENUM_STALL_MS
#define SGNANO_USB_ENUM_STALL_MS 12000
#endif
#ifndef SGNANO_USB_ENUM_STALL_MAX
#define SGNANO_USB_ENUM_STALL_MAX 6
#endif
#define ENUM_KNOWN_MAX 8
#define ENUM_STALL_GIVE_UP 3
static uint32_t
    enum_known[ENUM_KNOWN_MAX]; // 見張る入力機器（VID << 16 | PID、0 = 空き）
static uint8_t enum_tries[ENUM_KNOWN_MAX]; // その機器のために作り直した回数
static uint8_t enum_known_hub
    [ENUM_KNOWN_MAX]; // 最後に載っていたハブ・ポート（2026-11-05、積み残し 51）
static uint8_t enum_known_port[ENUM_KNOWN_MAX];
static uint32_t
    enum_addr_vp[CFG_TUH_DEVICE_MAX +
                 1]; // [addr] いまマウントされている機器（抜かれたときに引く）
static uint32_t
    enum_missing_since; // 覚えた機器が戻っていないと気づいた時刻（0 = 揃っている）
static uint8_t enum_restarts; // 続けて作り直した回数
static uint32_t enum_quiet_since;
volatile uint32_t usbkbd_enum_stall_restarts;

// HID がマウントされた: VID:PID と、つながっているハブ・ポートを覚える（外れたときにそのポートだけを直すため）
void usbwatch_on_hid_mount(uint8_t daddr) {
    uint16_t vid, pid;
    if ((!tuh_vid_pid_get(daddr, (&vid), (&pid))))
        return;
    const uint32_t vp = ((((uint32_t)vid << 16) | pid));
    int slot = -1;
    for (unsigned i = 0; (i < ENUM_KNOWN_MAX); (i++))
        if ((enum_known[i] == vp)) {
            slot = (int)i;
            break;
        }
    if ((slot < 0))
        for (unsigned i = 0; (i < ENUM_KNOWN_MAX); (i++))
            if ((!enum_known[i])) {
                slot = (int)i;
                break;
            }
    if ((slot < 0))
        return;
    enum_known[slot] = vp;
    enum_tries[slot] = 0;
    hcd_devtree_info_t ti; // どのハブのポートに載ったか（挿し替えを見分ける）
    hcd_devtree_get_info(daddr, (&ti));
    enum_known_hub[slot] = ti.hub_addr;
    enum_known_port[slot] = ti.hub_port;
}

// 機器がマウントされた: その VID:PID の「戻らない」の数を 0 に戻す
void usbwatch_on_mount(uint32_t vp) {
    for (unsigned i = 0; (i < ENUM_KNOWN_MAX); (i++))
        if ((enum_known[i] == vp))
            enum_tries[i] = 0; // 戻った
    for (uint8_t a = 1; (a <= CFG_TUH_DEVICE_MAX); (a++)) {
        uint16_t vid, pid;
        if (((tuh_vid_pid_get(a, (&vid), (&pid)) &&
              ((((uint32_t)vid << 16) | pid) == vp)) &&
             usbhost_mount_seen[a]))
            enum_addr_vp[a] = vp;
    }
}

// このアドレスが入力機器（HID の口）か。tuh_umount_cb は HID の口を閉じる前に呼ばれるので、ここで分かる
static bool is_hid_addr(uint8_t daddr) {
    for (uint8_t i = 0; (i < CFG_TUH_HID); (i++))
        if ((usbhost_hid_daddr[i] == daddr))
            return true;
    return false;
}

// 機器が外れた: こちらの作り直しで外れたのでなければ、ハブのポートのリセットを予約する（HID はいちばん近いハブ）
void usbwatch_on_umount(uint8_t daddr) {
    if ((daddr > CFG_TUH_DEVICE_MAX))
        return;
    const uint32_t vp = enum_addr_vp[daddr];
    enum_addr_vp[daddr] = 0;
    if (((!vp) || in_host_restart))
        return; // こちらの作り直しで外れた -> 覚えたまま
    const uint8_t outer_h = dev_reset_hub[daddr],
                  outer_p = dev_reset_port[daddr];
    const uint8_t local_h = dev_local_hub[daddr],
                  local_p = dev_local_port[daddr];
    // ここでは消さない: このあと制御転送を打ち切ったとき、usbfix_enum_release_at に
    // ハブ・ポートを渡すため（2026-11-05、積み残し 51）。次の mount で上書きされる。
    const bool hid = is_hid_addr(daddr);
    const bool low_hub_hid =
        (((hid && local_h) &&
          dev_low_speed[daddr])); // タブレット等（2026-11-05）
    const uint32_t reset_ms =
        ((hid ? (low_hub_hid ? SGNANO_USB_HID_LOW_SPEED_RESET_MS
                             : SGNANO_USB_HID_PORT_RESET_MS)
              : SGNANO_USB_PORT_RESET_MS));
    const uint8_t rh =
        (((hid && local_h)
              ? local_h
              : outer_h)); // HID は近いハブのポートだけをリセットする
    const uint8_t rp = (((hid && local_h) ? local_p : outer_p));
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    const bool on_reset_port =
        (((rh && (rh == reset_hub)) && (rp == reset_port)));
    const bool just_reset =
        ((port_reset_in_flight ||
          (port_reset_done_ms &&
           ((uint32_t)(now - port_reset_done_ms) < 1500u))));
    if (((rh && on_reset_port) && just_reset)) {
        // 自分で起こしたポートリセットで外れたぶん。ここでまた予約すると、
        // 同じポートをリセットし続けてしまう（2026-11-05 実機）。
        printf(
            "[usb] %04X:%04X left during the hub %u port %u reset -- waiting for it to come back\n",
            (unsigned)(vp >> 16), (unsigned)(vp & 0xFFFFu), reset_hub,
            reset_port);
    } else if (
        rh) { // 覚えておいた上流のハブのポート（2026-10-28、HID も 2026-11-05）
        reset_hub = rh;
        reset_port = rp;
        reset_is_hid = hid;
            reset_attach_ms = usblog_attach_ms;
        reset_due_ms = ((now + reset_ms));
        reset_retry_ms = 0;
        reset_tries = 0;
        reset_start_fails = 0;
        reset_vp = vp;
        reset_pending = true;
        printf(
            "[usb] %04X:%04X left; will reset hub %u port %u in %u ms if it does not come back\n",
            (unsigned)(vp >> 16), (unsigned)(vp & 0xFFFFu), reset_hub,
            reset_port, (unsigned)reset_ms);
    }
    for (unsigned i = 0; (i < ENUM_KNOWN_MAX); (i++))
        if ((enum_known[i] == vp)) { // 利用者が抜いた -> 忘れる
            enum_known[i] = 0;
            enum_tries[i] = 0;
            enum_known_hub[i] = 0;
            enum_known_port[i] = 0;
        }
}

// 機器が戻った（マウントの通知）。予約したポートの作り直しが要らなければ取りやめる。
// あわせて、この機器の上流でいちばん外側のハブとポートを覚える（抜けたときは親ハブも消えていることがある）
void usbwatch_on_dev_mount(uint8_t daddr) {
    if ((daddr <= CFG_TUH_DEVICE_MAX)) {
        dev_low_speed[daddr] = ((tuh_speed_get(daddr) == TUSB_SPEED_LOW));
        uint8_t rh = 0, rp = 0, child = daddr;
        for (unsigned depth = 0; (depth < 4); (depth++)) {
            hcd_devtree_info_t ti;
            hcd_devtree_get_info(child, (&ti));
            if ((!ti.hub_addr))
                break; // ルートポートまで来た
            if ((depth == 0)) {
                dev_local_hub[daddr] = ti.hub_addr;
                dev_local_port[daddr] = ti.hub_port;
            }
            rh = ti.hub_addr;
            rp = ti.hub_port;
            child = ti.hub_addr;
        }
        dev_reset_hub[daddr] = rh;
        dev_reset_port[daddr] = rp;
        if ((!rh)) {
            dev_local_hub[daddr] = 0;
            dev_local_port[daddr] = 0;
        }
    }
    if ((!reset_pending))
        return;
    hcd_devtree_info_t ti;
    hcd_devtree_get_info(daddr, (&ti));
    if (((ti.hub_addr == reset_hub) && (ti.hub_port == reset_port))) {
        // デバイスは戻ったが、入力機器の HID の口が載っていないことがある（速い抜き差し。
        // 2026-11-05 実機）。ここで予約を取りやめると、5 秒後に「入力機器が減った」で
        // ホスト全体を作り直してキーボードまで外れる。ポートリセットで列挙し直す。
        if ((reset_is_hid && (!is_hid_addr(daddr)))) {
            printf(
                "[usb] hub %u port %u: the device is back but its HID interface is not -- keeping the port reset\n",
                reset_hub, reset_port);
            return;
        }
        reset_pending = false;
            printf("[usb] the device came back on hub %u port %u -- no reset\n",
               reset_hub, reset_port);
    }
}

// 覚えた機器がいま「マウントされて」いるか
static bool known_mounted(uint32_t vp) {
    for (uint8_t a = 1; (a <= CFG_TUH_DEVICE_MAX); (a++))
        if (((enum_addr_vp[a] == vp) && usbhost_mount_seen[a]))
            return true;
    return false;
}

// そのハブ・ポートに、覚えている機器とは別の機器が載っているか（2026-11-05、積み残し 51）。
// 速い抜き差しでタブレットが別の VID/PID（例: 0964:0004 のマウスモード）で載ると、
// 古い 056A:0016 を戻そうとしてホストの作り直しが連鎖する。挿し替えとみなして忘れる。
static bool other_device_on_port(uint8_t hub, uint8_t port, uint32_t vp) {
    if (((!hub) || (!port)))
        return false;
    for (uint8_t a = 1; (a <= CFG_TUH_DEVICE_MAX); (a++)) {
        if ((!tuh_mounted(a)))
            continue;
        hcd_devtree_info_t ti;
        hcd_devtree_get_info(a, (&ti));
        if (((ti.hub_addr != hub) || (ti.hub_port != port)))
            continue;
        uint16_t vid, pid;
        if (((!tuh_vid_pid_get(a, (&vid), (&pid))) ||
             ((((uint32_t)vid << 16) | pid) != vp)))
            return true;
    }
    return false;
}

// 見張り: 一度マウントされた入力機器が戻らない（12 秒）
void usbwatch_enum_stall_check(void) {
#if SGNANO_USB_MINIMAL
    return;
#endif
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    int missing = -1; // 戻っていない機器（あきらめていないもの）
    for (unsigned i = 0; (i < ENUM_KNOWN_MAX); (i++)) {
        if ((((!enum_known[i]) || (enum_tries[i] >= ENUM_STALL_GIVE_UP)) ||
             known_mounted(enum_known[i])))
            continue;
        if (other_device_on_port(enum_known_hub[i], enum_known_port[i],
                                 enum_known[i])) {
            // 同じポートに別の VID/PID が載った = 挿し替え（または別モード）。古い方は忘れる。
            printf(
                "[usb] %04X:%04X was replaced on hub %u port %u -- forgetting it\n",
                (unsigned)(enum_known[i] >> 16),
                (unsigned)(enum_known[i] & 0xFFFFu), enum_known_hub[i],
                enum_known_port[i]);
            enum_known[i] = 0;
            enum_tries[i] = 0;
            enum_known_hub[i] = 0;
            enum_known_port[i] = 0;
            continue;
        }
        missing = (int)i;
        break;
    }
    if ((missing < 0)) {
        enum_missing_since = 0;
        if ((!enum_quiet_since))
            enum_quiet_since = ((now ? now : 1));
        else if (((int32_t)(now - enum_quiet_since) >= 60000))
            enum_restarts = 0; // 揃った状態が続いた
        return;
    }
    enum_quiet_since = 0;
    if ((!enum_missing_since)) {
        enum_missing_since = ((now ? now : 1));
        return;
    }
    if (((int32_t)(now - enum_missing_since) < SGNANO_USB_ENUM_STALL_MS))
        return;
    if ((enum_restarts >= SGNANO_USB_ENUM_STALL_MAX))
        return; // もう諦めた（R で手動）
    const uint32_t vp = enum_known[missing];
    char why[64];
    snprintf(why, sizeof why, "%04X:%04X did not come back, try %u/%u",
             (unsigned)(vp >> 16), (unsigned)(vp & 0xFFFFu),
             ((unsigned)enum_tries[missing] + 1u),
             (unsigned)ENUM_STALL_GIVE_UP);
    if ((!host_restart(
            why))) { // 間隔の下限で断られた: もう一度待ってから頼む（すぐ頼み直すとログが溢れる）
        enum_missing_since = ((now ? now : 1));
        return;
    }
    {
        enum_tries[missing]++;
        enum_restarts++;
        usbkbd_enum_stall_restarts++;
        enum_missing_since = 0;
        if ((enum_tries[missing] >= ENUM_STALL_GIVE_UP))
            printf(
                "[usb] giving up on %04X:%04X (R restarts the USB host by hand)\n",
                (unsigned)(vp >> 16), (unsigned)(vp & 0xFFFFu));
    }
}
