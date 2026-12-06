// USB のペンタブレット（ワコムの Graphire 系、2026-10-23）。usbtablet.c を参照。
#ifndef SGNANO_INPUT_USBTABLET_H
#define SGNANO_INPUT_USBTABLET_H

#include <stdbool.h>
#include <stdint.h>

enum {
    USBTAB_TOOL_NONE = 0,
    USBTAB_TOOL_PEN,
    USBTAB_TOOL_ERASER,
    USBTAB_TOOL_MOUSE
};

// Graphire4 の板のホイール（レポート 2 の [7]）。Linux の wacom_graphire_irq は
//   ((data[7] & 0x18) >> 3) - ((data[7] & 0x20) >> 3)
// をそのまま REL_WHEEL にしているが、こちらの実機では 1 刻みが 2〜4 になることがあった。
// 向きは bit5 = 手前、bit3/4 = 奥として、1 レポートを必ず ±1 にそろえる（2026-11-05、積み残し 56）。
static inline int usbtab_wheel_step(uint8_t b7) {
    if ((b7 & 0x20u))
        return -1;
    if ((b7 & 0x18u))
        return +1;
    return 0;
}

typedef struct {
    bool connected;             // タブレットとして引き受けた
    bool ready;                 // タブレットの形（レポート 2）に切り替わった
    bool proximity;             // 道具（ペン・消しゴム）が板の上にある
    uint8_t tool;               // USBTAB_TOOL_*（近づいている間の道具）
    bool tip, button1, button2; // ペン先が触れている・ペンの横のボタン 1 / 2
    uint16_t x, y,
        pressure; // 板の座標（0..x_max / 0..y_max）・筆圧（0..pressure_max）
    uint16_t x_max, y_max, pressure_max;
    uint8_t pad;   // 板のボタン（bit0 = 1 つ目、bit1 = 2 つ目）
    int32_t wheel; // 板のホイールの累計（起動から）
    uint16_t vid, pid;
    const char *name; // 型の名前（例 "Graphire4 6x8"）
    uint32_t reports,
        bad; // 受け取ったタブレットの形のレポート・読めなかったレポート
    bool
        polling; // 制御転送の GET_REPORT で読んでいる（ハブ越しのロースピード）
    uint32_t poll_ok, poll_fail;
} usbtab_state_t;

// usbhost.c から（TinyUSB の受け口の中）
bool usbtab_match(uint16_t vid, uint16_t pid); // 引き受ける型か
void usbtab_mount(uint8_t daddr, uint8_t inst, bool low_speed_behind_hub);
void usbtab_umount(uint8_t daddr, uint8_t inst);
bool usbtab_is(uint8_t daddr, uint8_t inst);
void usbtab_report(const uint8_t *report, uint16_t len);
void usbtab_protocol_done(uint8_t daddr, uint8_t inst, uint8_t protocol);
void usbtab_set_report_done(uint8_t daddr, uint8_t inst, uint16_t len);
void usbtab_get_report_done(uint8_t daddr, uint8_t inst, uint16_t len);
void usbtab_task(void); // usbkbd_task から（切り替えの段取り）

const usbtab_state_t *usbtab_state(void);

#endif
