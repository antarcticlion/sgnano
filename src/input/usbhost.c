// USB ホストの中核（2026-10-03 のリファクタリングで usbkbd.c から分けた）
//
// 初期化とタスク、TinyUSB からの呼び出しの振り分け（キーボード・マウス・パッド）、
// HID レポートの再要求、止まる機器のための割り込み EP の張り直し、シーケンスエラーと割り込みの計数。
// ホストの見張りと作り直しは usbwatch.c、診断の道具は usbhw.c / usbdiag.c。

#include "input/usbtablet.h"
#include "input/usblog.h"
#include "input/usbkbd.h"
#include "input/usbhost_internal.h"
#include "app/crumb.h"
#include "input/usbfix.h"
#include "input/usbmouse.h"
#include "input/usbpad.h"
#include "input/usbfat.h"
#include "midi/midi_usb_host.h"
#include "input/usbufi.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#include "hardware/irq.h"
#include "tusb.h"
#include "hardware/structs/usb.h"
#include "class/hid/hid.h"
#include "host/hcd.h"
#include "rtos/m33beatos.h"

volatile uint32_t usbkbd_reports;

// 【重要】デバイスが既に刺さっている状態で tusb_init() すると、TinyUSB が気づかない。
// RP2040/RP2350 のホストドライバ（hcd_rp2040.c）は **接続の「変化」割り込み**
// （USB_INTS_HOST_CONN_DIS）でしかデバイスの接続を検出しないため、初期化の時点で
// 既に刺さっていると変化が起きず、いつまでもマウントされない。
// そこで初期化の少しあとに一度だけ、こちらから接続イベントを起こす。
//
// **一度だけにすること。** 列挙の途中でもう一度 hcd_event_device_attach() を呼ぶと
// usbh の状態が壊れ、約1秒後にシステムごと止まる（2026-09-24、毎回きっかり
// 572フレーム＝9.5秒で停止するのを確認）。抜き差しすれば本物の割り込みで復帰する。
// 【2026-09-24 の実測】TinyUSB は自力で接続を検出できていた。
// ログを出して見たところ、接続の割り込みはちゃんと来ていて列挙も始まっており、
//   [0:] USBH Device Attach / Full Speed / Open EP0 / Get 8 byte of Device Descriptor
// まで進んだところへ、こちらの「自力の接続イベント」が割り込んで列挙を止めていた。
// そのため **既定では何もしない**。必要になったら -DSGNANO_USB_ATTACH_FIX=1 で有効にする。
#ifndef SGNANO_USB_ATTACH_FIX
#define SGNANO_USB_ATTACH_FIX 0
#endif
#define ATTACH_FIRST_MS 300u
static uint32_t attach_at_ms;
static bool attach_armed;

// ---- 状態 ----
unsigned usbhost_mounted_n;
uint8_t usbhost_hid_daddr
    [CFG_TUH_HID]; // HID インタフェースごとの機器アドレス（0 = 未使用）
uint32_t usbhost_hid_last_ms[CFG_TUH_HID]; // 最後にレポートが来た時刻

// ---- HID レポートの流れが途切れたときの再要求（2026-09-25） ----
//
// 【実測】ロースピードのマウスをハブ経由でつないだら、**3レポートで止まった**
// （`reports=3` のまま増えない。画面の移動量も止まる）。
// HID は「1レポート受け取るたびに次を要求する」作りなので、要求が1回でも途切れると
// **そのインタフェースは永久に黙る**。
//
// 【重要】「一定時間レポートが来ない」で判定してはいけない。動かしていないマウスは
// 転送を出したまま NAK で待っている（= 正常）ので、時間で見ると毎回誤検出する。
// 実際それで `receive_report failed` が出続けた（claim できないのは「もう出ている」の意味）。
// **`tuh_hid_receive_ready()`（= エンドポイントが空いている）で見るのが正しい。**
// 受け取ったら必ず次を出すので、空いているなら流れが途切れている。
volatile uint32_t usbkbd_hid_rearm; // 要求し直した回数
volatile uint32_t
    usbkbd_hid_rearm_fail; // 要求そのものが受け付けられなかった回数

static void hid_request(uint8_t daddr, uint8_t inst, const char *why) {
    if (tuh_hid_receive_report(daddr, inst))
        return;
    usbkbd_hid_rearm_fail++;
    if ((usbkbd_hid_rearm_fail <= 8)) // 出しすぎないよう最初の数回だけ
        printf("[hid] receive_report failed (addr=%u inst=%u, %s)\n", daddr,
               inst, why);
}

static void hid_rearm_check(void) {
    for (uint8_t i = 0; (i < CFG_TUH_HID); (i++)) {
        if ((!usbhost_hid_daddr[i]))
            continue;
        if ((!tuh_hid_receive_ready(usbhost_hid_daddr[i], i)))
            continue; // 転送中 = 正常
        usbkbd_hid_rearm++;
        if ((usbkbd_hid_rearm <= 8))
            printf(
                "[hid] report stream stopped -- asking again (addr=%u inst=%u, total=%u)\n",
                usbhost_hid_daddr[i], i, (unsigned)usbkbd_hid_rearm);
        hid_request(usbhost_hid_daddr[i], i, "rearm");
    }
}

// 【重要・2026-09-25】`ERROR_DATA_SEQ` 割り込みを止める。
//
// `hcd_rp2040.c` はデータシーケンスエラーを受けると **`panic("Data Seq Error")`** で
// 止まってしまう（実機で再起動した。ウォッチドッグが拾ったので出直せたが、映像も一瞬壊れる）。
// ハブ越しロースピードの張り直し（PID 反転）をすると、どうしても時々これが起きる。
// PID が合わないパケットはハードウェアが捨てるだけなので、**無視して次の張り直しで直せばよい**。
// 本物のホストも同じで、シーケンスエラーは再送で回復する事象であって停止する理由ではない。
// 起きた回数は `usbkbd_seq_err` に数えて `U` で見られるようにする。
volatile uint32_t usbkbd_seq_err;

// USB 割り込みがまだ発報しているかを数える（バスが死んだときの切り分け用）。
// SDK の `hcd_rp2040_irq` とは別に、共有ハンドラとして数えるだけのものを足す。
// これが止まっていればハードウェア/SIE 側、回っているのにレポートが来なければ
// ドライバの状態（イベントの取りこぼし等）を疑う。
volatile uint32_t usbkbd_usb_irqs;
// ---- USB のタスク（2026-10-23、M33BEATOS の優先度 7）----
// usbkbd_task（tuh_task と見張り）を回す。TinyUSB とその上の層（usbfat・usbmsc・usbufi・fs・ファイラーの受け口）は usb_lock で守る。
// アプリのタスクはループの 1 周の間 usb_lock を持ち、描画の終わりを待つ間だけ手放す（main.c）。USB のタスクはその間と、アプリが
// 長い仕事で待っている間に進む。完了の受け口がファイラーや FAT のコードと同時に走らないので、いままでの「1 本の流れ」の前提を保てる
static mb_mutex_t usb_mtx;
static mb_sem_t usb_kick;
static mb_task_t usb_tcb;
static uint32_t usb_stack[512] __attribute__((aligned(
    8))); // 2KB（2026-10-23 の実測の最高は 792 B: ハブ 3 段の列挙・LAN・ZMODEM・Ruby のファイル操作のあと。4KB だと LAN をつないだとき PNG の解読の 64KB がアリーナから取れなかった）
static bool usb_task_on;
volatile uint32_t
    usbtask_runs; // USB のタスクが usbkbd_task を回した数（切り分け用）

void usb_lock_init(void) {
    mb_mutex_init((&usb_mtx), "usb");
    mb_sem_init((&usb_kick), 0, 1);
}
// 1 秒取れなければ、持ち主の名前・状態・スタックの頭の語をログへ出して待ち続ける（2026-11-07: POV-Ray を描いている間に
// アプリのループがここで 2 秒止まり、ウォッチドッグで再起動した。持ち主を突き止めるため。番地は fw / .sgx の nm と比べる）
void usb_lock(void) {
    for (unsigned tries = 0;; (tries++)) {
        if ((mb_mutex_lock((&usb_mtx), 1000000) == MB_OK))
            return;
        const mb_task_t *o = usb_mtx.owner;
        if (((tries < 3u) && o)) {
            const uint32_t *sp = o->sp;
            printf(
                "[usb] %s waited 1 s for usb_lock: held by %s (state %u, count %lu, waitq %p, want %p) sp %p:",
                (mb_self()->name ? mb_self()->name : "?"),
                (o->name ? o->name : "?"), (unsigned)o->state,
                (unsigned long)usb_mtx.count, (void *)o->waitq, (void *)o->want,
                (void *)sp);
            for (unsigned i = 0; (sp && (i < 16u)); (i++))
                printf(" %08lx", (unsigned long)sp[i]);
            printf("\n[usb]   return addresses on the holder's stack:");
            // 1KB の中から、コードの番地らしい語（奇数で SRAM のコードかフラッシュ）を拾う。nm で関数に直す
            for (unsigned i = 0, k = 0; ((sp && (i < 256u)) && (k < 32u));
                 (i++)) {
                const uint32_t w = sp[i];
                if (((w & 1u) && (((w >= 0x20000000u) && (w < 0x20042000u)) ||
                                  ((w >= 0x10000000u) && (w < 0x10800000u))))) {
                    printf(" %08lx", (unsigned long)w);
                    k++;
                }
            }
            printf("\n");
        }
    }
}
void usb_unlock(void) {
    (void)mb_mutex_unlock((&usb_mtx));
}
// 自分が持っている段数をすべて返し、その数を返す（持っていなければ 0）。待つ間に使う（2026-10-23。rbfs の口が中で別の口を呼ぶと
// 2 段に重なり、1 段だけ返して眠ると持ったまま眠って、アプリ・USB のタスクが止まった）
unsigned usb_unlock_all(void) {
    if ((usb_mtx.owner != mb_self()))
        return 0;
    const unsigned n = usb_mtx.count;
    for (unsigned i = 0; (i < n); (i++))
        (void)mb_mutex_unlock((&usb_mtx));
    return n;
}
void usb_relock(unsigned n) {
    for (unsigned i = 0; (i < n); (i++))
        usb_lock();
}

static void __not_in_flash_func(count_usb_irq)(void) {
    usbkbd_usb_irqs++;
    if (usb_task_on)
        (void)mb_sem_give_isr((
            &usb_kick)); // USB のタスクを起こす（TinyUSB の受け口のあとに呼ばれる）
}

static void usb_task(void *arg) {
    (void)arg;
    for (;;) {
        (void)mb_sem_take(
            (&usb_kick),
            1000); // 割り込みか 1ms ごと（見張り・時間切れ・裏読みの時間切れを見る）
        usb_lock();
        usbtask_runs++;
        mb_prof_count();
        usbkbd_task();
        usb_unlock();
        // 【2026-12-04】0.18.0 では tuh_task を時間で抜けさせたとき、ここで 2ms 眠って低いタスクに
        // 順番を回していた。マスターの tuh_task は待たずに戻るので、その仕組みは外した
    }
}

bool usbtask_running(void) {
    return usb_task_on;
}

void usbtask_start(void) {
    if (usb_task_on)
        return;
    usb_task_on = true;
    mb_task_create((&usb_tcb), "usb", usb_task, NULL, usb_stack,
                   sizeof usb_stack, 14); // 優先度 14（2026-11-20 まで 7）
}

static void install_irq_counter(void) {
#if SGNANO_USB_MINIMAL
    return;
#endif
    static bool done;
    if (done)
        return;
    done = true;
    irq_add_shared_handler(USBCTRL_IRQ, count_usb_irq,
                           PICO_SHARED_IRQ_HANDLER_LOWEST_ORDER_PRIORITY);
}

// 【訂正 2026-12-14】TinyUSB master の hcd_rp2040.c は ERROR_DATA_SEQ で panic せず、
// USB 2.0 §8.6.4 に従い割り込み内で最大 3 回再送（epx_save_context + epx_switch_ep）する。
// ここで割り込みを止めると TinyUSB 側の自動回復が動かないため無効化しない。
static void disable_seq_error_panic(void) {
    // TinyUSB master では hcd_rp2040.c が ERROR_DATA_SEQ を安全に処理するため無効化しない
}

// たまった「シーケンスエラー」の印を読んで消す（割り込みが止められている場合のみ）
static void poll_seq_error(void) {
#if SGNANO_USB_MINIMAL
    return;
#endif
    if ((usb_hw->inte & USB_INTE_ERROR_DATA_SEQ_BITS))
        return; // hcd_rp2040_irq が割り込み内で処理するため横取りクリアしない
    if ((usb_hw->sie_status & USB_SIE_STATUS_DATA_SEQ_ERROR_BITS)) {
        hw_clear_alias(usb_hw)->sie_status = USB_SIE_STATUS_DATA_SEQ_ERROR_BITS;
        usbkbd_seq_err++;
    }
}

void usbhost_disable_seq_error_panic(void) {
    disable_seq_error_panic();
}

// ---- TinyUSB からの呼び出し ----
// 機器そのものの着脱（ハブ自身もここに来る）
// マウントの通知が来たアドレス。tuh_mounted() は SET_CONFIGURATION が通った時点で真になるが、
// その先のクラスドライバの設定が失敗すると通知だけが来ない（列挙が途中で止まった印。usbwatch.c）
bool usbhost_mount_seen[CFG_TUH_DEVICE_MAX + CFG_TUH_HUB + 1];

volatile uint32_t
    usbhost_last_mount_ms; // 最後に機器がマウントされた時刻（2026-10-17。usbpart が列挙の続く間は読み出しを始めない）
void tuh_mount_cb(uint8_t daddr) {
    usbhost_last_mount_ms = to_ms_since_boot(get_absolute_time());
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(daddr, (&vid), (&pid));
    if ((daddr < sizeof usbhost_mount_seen))
        usbhost_mount_seen[daddr] = true;
    usbwatch_on_mount((((uint32_t)vid << 16) | pid));
    usbwatch_on_dev_mount(
        daddr); // HID 以外のポートの作り直しを取りやめる（2026-10-28）
    usbhost_mounted_n++;
    usbkbd_reinit_count =
        0; // つながったので、次の失敗にはまた上限いっぱい使える
    printf("[usb] device mounted: addr=%u VID=%04X PID=%04X%s (devices=%u)\n",
           daddr, vid, pid, ((daddr > CFG_TUH_DEVICE_MAX) ? " [HUB]" : ""),
           usbhost_mounted_n);
}

void tuh_umount_cb(uint8_t daddr) {
    // 【重要・2026-10-10】TinyUSB は**マウントされる前に外れた機器にも**これを呼ぶ（usbh.c の process_removing_device は
    // 列挙の途中の機器も区別しない）。数から引くと「機器が減った」と誤って判断し、ホストを作り直していた
    // （ドックの VL817 の中の機器 2109:8817 が列挙の途中で外れるたびに、キーボードまで数秒外れた）。マウントを知らせた機器だけ引く
    const bool was_mounted =
        (((daddr < sizeof usbhost_mount_seen) && usbhost_mount_seen[daddr]));
    if ((daddr < sizeof usbhost_mount_seen))
        usbhost_mount_seen[daddr] = false;
    usbwatch_on_umount(daddr);
    if ((!was_mounted)) {
        printf("[usb] device removed before it was mounted: addr=%u\n", daddr);
        return;
    }
    if (usbhost_mounted_n)
        usbhost_mounted_n--;
    if ((!usbhost_mounted_n)) { // 全部抜けた -> 次の1回を用意する
        attach_armed = true;
        attach_at_ms =
            ((to_ms_since_boot(get_absolute_time()) + ATTACH_FIRST_MS));
    }
    printf("[usb] device unmounted: addr=%u (devices=%u)\n", daddr,
           usbhost_mounted_n);
}

// 【重要・2026-09-25 実測】ロースピード機器をハブ越しにつなぐと、列挙は通るのに
// インタラプト転送が数レポートで永久に止まる（ハードは avail=1 のまま polling し続け、
// データが返らない。U キーの [hw] 行で確認できる）。同じハブ経路でもフルスピードの
// キーボードは正常。直結なら毎秒100レポートで途切れない。
// エンドポイント単位で立て直す手段がない（hcd_edpt_abort_xfer は未実装、
// hcd_edpt_clear_stall は panic）ので、**気づけるように印を出すことしかできない**。
// 機器はロースピードだが根元はそうでない = ハブの先にぶら下がっている
static bool low_speed_behind_hub(uint8_t dev_addr) {
    const uint32_t root_speed =
        (((usb_hw->sie_status & USB_SIE_STATUS_SPEED_BITS) >>
          USB_SIE_STATUS_SPEED_LSB)); // 1=Low, 2=Full
    return (((tuh_speed_get(dev_addr) == TUSB_SPEED_LOW) && (root_speed != 1)));
}

// パッドでない「その他の HID」も記述子を出しておく。キーボードの2本目
// （メディアキー等）が何を持っているか、あとから調べられるように。
static void dump_other_hid(uint8_t dev_addr, uint8_t instance,
                           uint8_t const *desc_report, uint16_t desc_len) {
    if ((((!desc_report) || (!desc_len)) || usbpad_is_pad(dev_addr, instance)))
        return;
    static uint8_t dumped; // 出しすぎないよう最初の数本だけ
    if ((dumped >= 2))
        return;
    dumped++;
    printf("[hid] addr=%u inst=%u: other HID, report descriptor (%u bytes):",
           dev_addr, instance, (unsigned)desc_len);
    /* 長いダンプは UART ではなく RAM の USB ログへ */
    for (uint16_t i = 0; (i < desc_len); (i++)) {
        if (((i & 15) == 0))
            sgnano_usb_log("\n[hid]  ");
        sgnano_usb_log(" %02x", desc_report[i]);
    }
    sgnano_usb_log("\n");
}

void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t instance,
                      uint8_t const *desc_report, uint16_t desc_len) {
    const uint8_t proto = tuh_hid_interface_protocol(dev_addr, instance);
    printf("[kbd] HID mounted: addr=%u inst=%u protocol=%s\n", dev_addr,
           instance,
           ((proto == HID_ITF_PROTOCOL_KEYBOARD)
                ? "keyboard"
                : ((proto == HID_ITF_PROTOCOL_MOUSE) ? "mouse" : "none")));
    if ((proto == HID_ITF_PROTOCOL_KEYBOARD))
        kbd_hid_mount(dev_addr, instance);
    usbwatch_on_hid_mount(
        dev_addr); // 入力機器として覚える（戻らなければ作り直す対象）
    const bool low_behind_hub = low_speed_behind_hub(dev_addr);
    if (low_behind_hub) {
        printf(
            "[hid] addr=%u is a LOW SPEED device behind a hub"
            " -- interrupt transfers stop after a few reports on this host\n",
            dev_addr);
    }
    if ((proto == HID_ITF_PROTOCOL_NONE)) {
        dump_other_hid(dev_addr, instance, desc_report,
                       desc_len); // パッドを見る前に（従来の順）
        (void)usbpad_mount(dev_addr, instance, desc_report, desc_len);
    }

    { // ペンタブレット（ワコムの Graphire 系、2026-10-23）: マウスとしては扱わず、タブレットの形に切り替える
        uint16_t vid = 0, pid = 0;
        tuh_vid_pid_get(dev_addr, (&vid), (&pid));
        if (usbtab_match(vid, pid)) {
            usbtab_mount(dev_addr, instance, low_behind_hub);
            if ((instance <
                 CFG_TUH_HID)) { // 流れの見張りが見る控え（下と同じ）
                usbhost_hid_daddr[instance] = dev_addr;
                usbhost_hid_last_ms[instance] =
                    to_ms_since_boot(get_absolute_time());
            }
            hid_request(dev_addr, instance, "mount");
            return;
        }
    }
    if ((((proto == HID_ITF_PROTOCOL_KEYBOARD) && low_behind_hub) &&
         kbd_is_keyboard(dev_addr)))
        kbd_poll_start(
            dev_addr,
            instance); // 割り込み転送が止まるので GET_REPORT で読む（2026-11-16）
    if ((proto == HID_ITF_PROTOCOL_MOUSE))
        usbmouse_mount(dev_addr, instance, desc_report, desc_len,
                       low_behind_hub);

#if SGNANO_HID_MOUSE_ONLY
    // 切り分け用: マウス以外にはレポートを要求しない（= そのエンドポイントは polling されない）。
    // 「ロースピード機器がハブ越しで止まるのは、他のインタラプト転送と同居しているせいか」を
    // 見分けるため。既定 OFF。
    if ((proto != HID_ITF_PROTOCOL_MOUSE)) {
        printf(
            "[hid] addr=%u inst=%u not a mouse -- left idle (SGNANO_HID_MOUSE_ONLY)\n",
            dev_addr, instance);
        return;
    }
#endif

    if ((instance < CFG_TUH_HID)) {
        usbhost_hid_daddr[instance] = dev_addr;
        usbhost_hid_last_ms[instance] = to_ms_since_boot(get_absolute_time());
    }
    hid_request(dev_addr, instance, "mount");
}

void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t instance) {
    printf("[kbd] HID unmounted: addr=%u inst=%u\n", dev_addr, instance);
    kbd_poll_stop(dev_addr, instance);
    kbd_hid_umount(dev_addr, instance);
    usbtab_umount(dev_addr, instance);
    usbmouse_umount(dev_addr, instance);
    usbpad_umount(dev_addr, instance);
    if (((instance < CFG_TUH_HID) &&
         (usbhost_hid_daddr[instance] == dev_addr)))
        usbhost_hid_daddr[instance] = 0;
}

void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance,
                                uint8_t const *report, uint16_t len) {
    usbkbd_reports++;
    if ((instance < CFG_TUH_HID))
        usbhost_hid_last_ms[instance] = to_ms_since_boot(get_absolute_time());
    const uint8_t proto = tuh_hid_interface_protocol(dev_addr, instance);
    if (usbtab_is(dev_addr, instance)) {
        usbtab_report(report,
                      len); // ペンタブレット（マウスの受け手には渡さない）
    } else if (((proto == HID_ITF_PROTOCOL_KEYBOARD) &&
                (len >= sizeof(hid_keyboard_report_t)))) {
        kbd_trace_int(report, len);
        if ((!kbd_polling(dev_addr, instance)))
            kbd_boot_report(
                report, len); // GET_REPORT で読めている間は捨てる（2026-11-16）
    } else if ((proto == HID_ITF_PROTOCOL_MOUSE)) {
        // 二重登録されていることがあるので、実際に喋っているほうへ乗り換える
        (void)usbmouse_rebind(dev_addr, instance);
        usbmouse_report(report, len);
    } else if (((kbd_is_keyboard(dev_addr) && (len >= 2)) &&
                (report[0] == NKRO_REPORT_ID))) {
        kbd_nkro_report(instance, report, len); // 切り替えの判定も本体で行う
    } else {
        usbpad_report(dev_addr, instance, report, len); // パッドなら引き受ける
    }
    // 次のレポートを受け取る（要求しないと止まる）
    hid_request(dev_addr, instance, "next");
}

// ---- API ----
void usbkbd_init(usbkbd_layout_t layout) {
    kbd_init(layout);
    usbmouse_reset();
    usbpad_reset();
    memset(usbhost_hid_daddr, 0, sizeof usbhost_hid_daddr);
    printf("[kbd] tusb_init(rhport=%d) ...\n", BOARD_TUH_RHPORT);
    // 0.21.0 の tuh_init は非推奨。同じ中身を tusb_init へ渡す。
    // NULL を渡すと、CFG_TUSB_RHPORT0_MODE を定義していないこの構成では
    // 役割が決まらず rh_init を NULL のまま参照してしまう（2026-12-01 実機で USB が
    // 列挙しなくなった）。役割と速さを明示する。
    const tusb_rhport_init_t host_init = {
        .role = TUSB_ROLE_HOST,
        .speed = TUH_OPT_HIGH_SPEED ? TUSB_SPEED_HIGH : TUSB_SPEED_FULL,
    };
    tusb_init(BOARD_TUH_RHPORT, (&host_init));
    disable_seq_error_panic();
    install_irq_counter();
    printf("[kbd] tusb_init done\n");
    attach_at_ms = ((to_ms_since_boot(get_absolute_time()) + ATTACH_FIRST_MS));
    attach_armed = true;
    printf(
        "[kbd] USB host started (rhport %d, full speed, hubs %d), layout=%s\n",
        BOARD_TUH_RHPORT, CFG_TUH_HUB, usbkbd_layout_name(layout));
}

// 【重要】デバイスが既に刺さっている状態で tusb_init() すると、TinyUSB が気づかないことがある。
// RP2040/RP2350 のホストドライバ（hcd_rp2040.c）は **接続の「変化」割り込み**
// （USB_INTS_HOST_CONN_DIS）でしかデバイスの接続を検出しない。初期化の時点で既に
// 刺さっていると変化が起きないので、いつまでもマウントされない。
// ポートが接続を検出しているのに誰もマウントされていなければ、こちらから接続イベントを起こす。
volatile uint32_t usbkbd_task_max_us;

// TinyUSB の「決まった時間だけ待つ」処理を差し替える（本体では weak 定義）。
//
// 【重要】TinyUSB の列挙は OPT_OS_NONE だと内部でここに入って待ち続ける。
// 実測（2026-09-24）: 1回の `tuh_task()` が **500ms**（ENUM_DEBOUNCING_DELAY_MS 450
// + ENUM_RESET_DELAY_MS 50）、アプリのループ1周では **1.03秒**ブロックした。
// 既定の実装のまま放っておくと、この待ちだけでウォッチドッグ（500ms）が作動してしまう。
// 待ち時間は機器の状態ではなく時計で決まっているので、ここで餌をやっても
// 「本当に止まったときに復帰しない」ことにはならない。
// 【2026-10-09】ただし、1回の tuh_task() の中で待ちが合計 5 秒を超えたら餌をやらない。ハブ・HDD が不安定なとき、列挙の
// やり直しが続いて tuh_task() から戻らず、ここで餌をやり続けたのでウォッチドッグも働かず、アプリのループが黙って止まった
// （UART が止まり、core0 の PC はこの待ちの中）。再起動すれば戻り、止まった場所の印も残る
#define TUH_TASK_WAIT_MAX_US 5000000u
static uint32_t
    tuh_task_t0; // いまの tuh_task() を始めた時刻（usbkbd_task が入れる）
// 【2026-11-16】起動バナーの間（main.c が立てる）: USB のタスクが TinyUSB の待ち（列挙の 450ms など）に入ったら、その間だけ usb_lock を
// 手放す。持ったまま眠ると、アプリのループが usb_lock を待って 0.45 秒ずつ止まり、バナーの星がガクガクに動いた。バナーの間は
// ほかに USB を使うタスク（ファイラー・LAN・言語）が動いていないので、待ちの間に別の転送が割り込んで列挙とぶつかる心配が無い
volatile bool usb_delay_unlock;
void tusb_time_delay_ms_api(uint32_t ms) {
    const absolute_time_t end = make_timeout_time_ms(ms);
    crumb(2, (0x40u | (ms << 8))); // 0x40 = TinyUSB の待ち（上位に ms）
    // 【2026-10-23】タスクの中なら眠って待つ（列挙の 450ms の間、Ruby・UART などほかのタスクが走れる）。usb_lock は持ったまま
    uint32_t primask, ipsr;
    __asm volatile("mrs %0, primask" : "=r"(primask));
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    const bool task =
        (((((get_core_num() == 1u) && (mb_self() != NULL)) &&
           (!(primask & 1u))) &&
          (!(ipsr & 0x1FFu)))); // 割り込みの中・止めた中では眠らない
    const unsigned held =
        ((((task && usb_delay_unlock) && (mb_self() == (&usb_tcb)))
              ? usb_unlock_all()
              : 0u));
    while ((!time_reached(end))) {
#if SGNANO_WATCHDOG_MS
        if (((time_us_32() - tuh_task_t0) < TUH_TASK_WAIT_MAX_US))
            watchdog_update();
#endif
        if (task)
            (void)mb_sleep_us(500);
        else
            tight_loop_contents();
    }
    if (held)
        usb_relock(held);
    crumb(2, 0);
}

void usbkbd_task(void) {
    // 【2026-10-09】USB メモリの裏読みの間は、時間切れを見るだけ。TinyUSB と見張りは止める（その場で待つ版と同じく、
    // TinyUSB には何も起きていない時間に見える。割り込み EP のポーリングも止めている）
    // 【2026-11-30】起動から約 4 秒後に、USB の木（addr・VID/PID・hub/port）を 1 回だけログへ出す。
    // 深さの切り分け（パッドがどの hub のどの port にいるか）を、F10 の画面を見なくてもコンソールで早く確かめるため。
    {
        static uint32_t topo_due_ms;
        static bool topo_done;
        const uint32_t now_ms = to_ms_since_boot(get_absolute_time());
        if ((!topo_done)) {
            if ((!topo_due_ms))
                topo_due_ms = ((now_ms + 4000u));
            else if (((int32_t)(now_ms - topo_due_ms) >= 0)) {
                topo_done = true;
                usbkbd_print_devices();
            }
        }
    }
    // 止まった場所の印（crumb.h。次の起動で出す）
    const uint32_t t0 = time_us_32();
    crumb(1, 0x10);
    tuh_task_t0 = time_us_32();
    tuh_task();
    midi_usb_host_task(); // USB MIDI の送信リングを流す（core0、2026-11-11）
    usbfix_hub_rearm_poll();
    usbdiag_poll(); // ハブのポートの電源の入れ直しの待ち（2026-11-30）
    usbfix_config_skip_poll();
    const uint32_t us = ((time_us_32() - t0));
    if ((us > usbkbd_task_max_us))
        usbkbd_task_max_us = us;
    crumb(1, 0x11);
    kbd_task(); // リピートと LED
    crumb(1, 0x12);
    poll_seq_error();
    crumb(1, 0x13);
    usbwatch_drop_check();
    usbwatch_abort_check();
    crumb(1, 0x14);
    usbwatch_stuck_check();
    crumb(1, 0x15);
    usbwatch_idle_check();
    crumb(1, 0x16);
    usbmouse_task();
    kbd_poll_task(); // ハブ越しのロースピードのキーボード（2026-11-16）
    usbtab_task(); // ペンタブレットの切り替えの段取り（2026-10-23）                // ハブ越しロースピードのときの制御転送での読み取り
    crumb(1, 0x17);
    usbpad_task(); // DualShock 3 の有効化
    crumb(1, 0x18);
    usbufi_task(); // USB フロッピーの問い合わせ
    usbfat_poll(); // USB ストレージへの FAT のコマンドの時間切れ（2026-10-09）
    crumb(1, 0x19);
    crumb(1, 0x1a);
    crumb(1, 0x1b);
    hid_rearm_check();
    crumb(1, 0x1c);
    usbwatch_reinit_check();
    crumb(1, 0x1d);
    usbwatch_enum_stall_check();

    crumb(1, 0);
#if !SGNANO_USB_ATTACH_FIX
    return; // 既定では何もしない（下の注を参照）
#endif
    if ((!attach_armed))
        return;
    if ((!hcd_port_connect_status(BOARD_TUH_RHPORT)))
        return; // 何も刺さっていない
    if (usbhost_mounted_n) {
        attach_armed = false;
        return;
    } // もうマウントされた
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (((int32_t)(now - attach_at_ms) < 0))
        return;

    attach_armed = false; // 撃つのは一度だけ
    printf(
        "[kbd] device was already attached at init -> signalling attach once\n");
    hcd_event_device_attach(BOARD_TUH_RHPORT, false);
}

unsigned usbkbd_device_count(void) {
    return usbhost_mounted_n;
}

// ハブの数（TinyUSB はハブに tuh_mount_cb を呼ばないので、ハブ用のアドレスを走査して数える）
unsigned usbkbd_hub_count(void) {
    unsigned n = 0;
    for (uint8_t a = (CFG_TUH_DEVICE_MAX + 1);
         (a <= (CFG_TUH_DEVICE_MAX + CFG_TUH_HUB)); (a++))
        if (tuh_mounted(a))
            n++;
    return n;
}

// HID の GET_REPORT の完了。マウスとパッドへ振り分ける（weak 実装は1つしか置けないため）
void tuh_hid_get_report_complete_cb(uint8_t daddr, uint8_t idx,
                                    uint8_t report_id, uint8_t report_type,
                                    uint16_t len) {
    kbd_get_report_done(
        daddr, idx, len); // ハブ越しのロースピードのキーボード（2026-11-16）
    usbmouse_get_report_done(daddr, idx, report_id, report_type, len);
    usbtab_get_report_done(
        daddr, idx, len); // ペンタブレット（ハブ越しのロースピードで読むとき）
    usbpad_get_report_done(daddr, idx, len);
}

// SET_REPORT の完了。パッドとキーボード（LED）へ振り分ける（weak 実装は1つしか置けないため）
void tuh_hid_set_report_complete_cb(uint8_t daddr, uint8_t idx,
                                    uint8_t report_id, uint8_t report_type,
                                    uint16_t len) {
    (void)report_id;
    (void)report_type;
    usbpad_set_report_done(daddr, idx, len); // パッド側にも渡す
    kbd_set_report_done(daddr, idx, len);
    usbtab_set_report_done(daddr, idx, len);
}
