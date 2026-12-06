// USB のペンタブレット: ワコムの Graphire 系（Graphire4 = 日本で Bamboo の名でも売られた CTE-440 / 640 など、2026-10-23）。
// Linux の drivers/hid/wacom_wac.c（wacom_graphire_irq）・wacom_sys.c（_wacom_query_tablet_data）に倣う。
//
// つないだ直後はふつうのマウス（ブートのマウスの形）として話す。HID のマウントでタブレットとして引き受け、少しおいてから
//   (1) レポートのプロトコルへ（SET_PROTOCOL）、(2) フィーチャーレポート 2 に {2, 2}（SET_REPORT）
// で「タブレットの形」に切り替える。以後はレポート 2（8 バイト）が来る:
//   [1] bit7 近づき、bit5..6 道具（0 ペン・1 消しゴム・2 / 3 マウス）、bit0 ペン先（マウスなら左）、bit1 / bit2 ペンのボタン 1 / 2
//   [2..3] X、[4..5] Y（リトルエンディアン）、[6] + [7] の下位 2 ビット 筆圧（ペン・消しゴム）
//   [7] の上位（Graphire4）: 0x40 / 0x80 板のボタン、0x18 / 0x20 ホイール（奥 / 手前。1 レポートを ±1 にそろえる）
// TinyUSB の受け口の中で動く（USB のタスク）。マウスの受け手（usbmouse.c）はこの機器を扱わない。
// 【ハブ越しのロースピード】Graphire4 はロースピードの機器で、ハブの先では割り込み転送が 1〜数レポートで止まる（この HCD の既知の問題。
// usbmouse.c の注）。割り込みのレポートは usbhost.c の hid_rearm_check が要求し直す。
// 【2026-10-23 外した】はじめは制御転送の GET_REPORT（入力、レポート 2）で 8ms ごとに読もうとしたが、Graphire4 は GET_REPORT を持たず、
// しかもほかの機器の列挙の最中に 8ms ごとの制御転送を出し続けて、USB メモリの最初のコマンドと重なり TinyUSB が
// "Can't continue xfer on inactive ep 81" で panic した（起動のバナーの途中で再起動を繰り返した）。
// 切り替えの要求も、機器がつながってから 3 秒（列挙の最中）は出さない
#include "input/usbtablet.h"
#include "tusb.h"
#include "input/usbkbd.h"
#include "input/usblog.h"
#include "pico/stdlib.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    uint16_t pid;
    uint16_t x_max, y_max;
    bool g4;
    const char *name;
} tab_model_t;
static const tab_model_t MODELS[] = {
    // wacom_wac.c の wacom_features_0x10..0x16（筆圧はどれも 511）
    {0x0010, 10206, 7422, false, "Graphire"},
    {0x0011, 10206, 7422, false, "Graphire2 4x5"},
    {0x0012, 13918, 10206, false, "Graphire2 5x7"},
    {0x0013, 10208, 7424, false, "Graphire3"},
    {0x0014, 16704, 12064, false, "Graphire3 6x8"},
    {0x0015, 10208, 7424, true, "Graphire4 4x5"},
    {0x0016, 16704, 12064, true, "Graphire4 6x8"},
};
#define WACOM_VID 0x056Au
#define SETUP_DELAY_MS                                                         \
    300u // マウントの直後は要求を出さない（列挙と重ねない。docs/notes/usb.md の教訓）

static usbtab_state_t T;
static uint8_t t_daddr = 0xFF, t_inst;
static const tab_model_t *t_model;
static uint8_t
    t_step; // 0 = 何もしない、1 = SET_PROTOCOL を出す、2 = 待つ、3 = SET_REPORT を出す、4 = 待つ、5 = 済み
static uint32_t t_at_ms;     // この時刻になったら次を出す
static uint8_t t_feature[2]; // SET_REPORT の中身（転送が終わるまで残す）
#define POLL_MS 8u
#define POLL_TIMEOUT_MS 200u
#define POLL_FAIL_MAX 20u
static uint8_t t_poll_buf[8], t_last[8];
static bool t_poll_busy, t_have_last;
static uint32_t t_poll_at, t_poll_started;
static bool t_lsbh; // ハブ越しのロースピード（切り替えの段取りの判断に使う）
#define ENUM_GUARD_MS                                                          \
    3000u // 機器がつながってからこの間は要求を出さない（列挙の最中）

static const tab_model_t *find(uint16_t vid, uint16_t pid) {
    if ((vid != WACOM_VID))
        return NULL;
    for (unsigned i = 0; (i < (sizeof MODELS / sizeof MODELS[0])); (i++))
        if ((MODELS[i].pid == pid))
            return (&MODELS[i]);
    return NULL;
}

bool usbtab_match(uint16_t vid, uint16_t pid) {
    return ((find(vid, pid) != NULL));
}
bool usbtab_is(uint8_t daddr, uint8_t inst) {
    return (((T.connected && (daddr == t_daddr)) && (inst == t_inst)));
}
const usbtab_state_t *usbtab_state(void) {
    return (&T);
}

void usbtab_mount(uint8_t daddr, uint8_t inst, bool low_speed_behind_hub) {
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(daddr, (&vid), (&pid));
    const tab_model_t *m = find(vid, pid);
    if ((!m))
        return;
    memset((&T), 0, sizeof T);
    t_model = m;
    t_daddr = daddr;
    t_inst = inst;
    T.connected = true;
    T.vid = vid;
    T.pid = pid;
    T.name = m->name;
    T.x_max = m->x_max;
    T.y_max = m->y_max;
    T.pressure_max = 511;
    t_step = 1;
    t_at_ms = ((to_ms_since_boot(get_absolute_time()) + SETUP_DELAY_MS));
    t_lsbh = low_speed_behind_hub;
    T.polling = false;
    t_poll_busy = ((t_have_last = false));
    printf(
        "[tab] Wacom %s (addr=%u inst=%u): switching it from the mouse mode to the tablet mode%s\n",
        m->name, daddr, inst,
        (low_speed_behind_hub ? " (low speed behind a hub)" : ""));
}

void usbtab_umount(uint8_t daddr, uint8_t inst) {
    if ((!usbtab_is(daddr, inst)))
        return;
    printf("[tab] Wacom %s removed (%lu reports)\n", T.name,
           (unsigned long)T.reports);
    T.connected = ((T.ready = ((T.proximity = false))));
    t_daddr = 0xFF;
    t_step = 0;
}

// 制御転送で読む（ハブ越しのロースピード）。いまは使わない（上の注。T.polling はいつも false）
static void poll_task(uint32_t now) {
    if (((!T.polling) || (t_step != 5)))
        return;
    if (t_poll_busy) {
        if (((int32_t)(now - t_poll_started) < (int32_t)POLL_TIMEOUT_MS))
            return;
        t_poll_busy = false;
        T.poll_fail++;
    }
    if (((int32_t)(now - t_poll_at) < 0))
        return;
    t_poll_at = ((now + POLL_MS));
    if (((T.poll_fail >= POLL_FAIL_MAX) && (!T.poll_ok))) {
        T.polling = false;
        // GET_REPORT を持たない（Graphire4 がそう）。割り込みのレポートは
        // usbhost.c の hid_rearm_check が、口が空いたときに要求し直す。
        printf("[tab] GET_REPORT does not work on this tablet (%lu failures)\n",
               (unsigned long)T.poll_fail);
        return;
    }
    t_poll_started = now;
    t_poll_busy = true;
    if ((!tuh_hid_get_report(t_daddr, t_inst, 2, HID_REPORT_TYPE_INPUT,
                             t_poll_buf, sizeof t_poll_buf)))
        t_poll_busy = false; // 塞がっていた
}

void usbtab_get_report_done(uint8_t daddr, uint8_t inst, uint16_t len) {
    if (((!usbtab_is(daddr, inst)) || (!t_poll_busy)))
        return;
    t_poll_busy = false;
    if ((len < 8u)) {
        T.poll_fail++;
        return;
    }
    T.poll_ok++;
    if ((t_have_last && (!memcmp(t_last, t_poll_buf, 8))))
        return; // 前と同じ（ホイールを二度足さない）
    usbtab_report(t_poll_buf, len);
}

// 切り替えの段取り（usbkbd_task から。制御転送は 1 本ずつ）
void usbtab_task(void) {
    const uint32_t now0 = to_ms_since_boot(get_absolute_time());
    if (T.connected)
        poll_task(now0);
    if (((!T.connected) || ((t_step != 1) && (t_step != 3))))
        return;
    const uint32_t now = now0;
    if (((int32_t)(now - t_at_ms) < 0))
        return;
    if ((usblog_attach_ms && ((now - usblog_attach_ms) < ENUM_GUARD_MS)))
        return; // ほかの機器の列挙の最中
    if ((t_step == 1)) {
        if (tuh_hid_set_protocol(t_daddr, t_inst, HID_PROTOCOL_REPORT))
            t_step = 2;
        else
            t_at_ms = ((now + 20u)); // 塞がっていた: 少しあとで
    } else {
        t_feature[0] = 2;
        t_feature[1] =
            2; // レポート 2 = 2（タブレットの形。wacom_sys.c の mode_report / mode_value）
        if (tuh_hid_set_report(t_daddr, t_inst, 2, HID_REPORT_TYPE_FEATURE,
                               t_feature, sizeof t_feature))
            t_step = 4;
        else
            t_at_ms = ((now + 20u));
    }
}

void usbtab_protocol_done(uint8_t daddr, uint8_t inst, uint8_t protocol) {
    if (((!usbtab_is(daddr, inst)) || (t_step != 2)))
        return;
    // 断られても先へ（レポートのプロトコルのまま残る機器もある。来たレポートの番号で見分ける）
    printf("[tab] protocol is now %s\n",
           ((protocol == HID_PROTOCOL_BOOT) ? "boot (refused?)" : "report"));
    t_step = 3;
    t_at_ms = to_ms_since_boot(get_absolute_time());
}

void usbtab_set_report_done(uint8_t daddr, uint8_t inst, uint16_t len) {
    if (((!usbtab_is(daddr, inst)) || (t_step != 4)))
        return;
    t_step = 5;
    printf("[tab] tablet mode requested (%u bytes) -- waiting for report 2\n",
           (unsigned)len);
}

void usbtab_report(const uint8_t *d, uint16_t len) {
    if (((len < 8u) || (d[0] != 2u))) {
        T.bad++;
        return;
    } // マウスの形のレポート（切り替わる前）
    memcpy(t_last, d, 8);
    t_have_last = true;
    if ((!T.ready)) {
        T.ready = true;
        printf("[tab] Wacom %s: tablet reports are coming\n", T.name);
    }
    T.reports++;
    const bool prox = (((d[1] & 0x80u) != 0));
    if (prox) {
        const unsigned kind = (((d[1] >> 5) & 3u));
        T.tool = (((kind == 0) ? USBTAB_TOOL_PEN
                               : ((kind == 1) ? USBTAB_TOOL_ERASER
                                              : USBTAB_TOOL_MOUSE)));
    }
    T.proximity = prox;
    if ((prox || T.tool)) {
        T.x = (uint16_t)(d[2] | (d[3] << 8));
        T.y = (uint16_t)(d[4] | (d[5] << 8));
        if ((T.tool != USBTAB_TOOL_MOUSE)) {
            T.pressure = (uint16_t)(d[6] | ((d[7] & 0x03u) << 8));
            T.tip = (((d[1] & 0x01u) != 0));
            T.button1 = (((d[1] & 0x02u) != 0));
            T.button2 = (((d[1] & 0x04u) != 0));
        } else {
            T.pressure = 0;
            T.tip = (((d[1] & 0x01u) != 0));
            T.button1 = (((d[1] & 0x02u) != 0));
            T.button2 = false;
        }
    }
    if ((!prox)) {
        T.tool = USBTAB_TOOL_NONE;
        T.tip = ((T.button1 = ((T.button2 = false))));
        T.pressure = 0;
    }
    if ((t_model && t_model->g4)) { // 板のボタンとホイール（Graphire4）
        T.pad =
            (uint8_t)(((d[7] & 0x40u) ? 1u : 0u) | ((d[7] & 0x80u) ? 2u : 0u));
        T.wheel += usbtab_wheel_step(
            d[7]); // 1 レポート = 1 刻み（向きは bit5 / bit3-4）
    }
}
