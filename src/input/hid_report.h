// USB HID のレポートから、ビットで表されたフィールドを読む（2026-10-28）。
// マウス（usbmouse.c）とゲームパッド（usbpad.c）が同じ読み方をするので、
// 符号の伸ばし方・範囲外の扱いをここ 1 か所にまとめる。
//   rep  = レポートの先頭
//   len  = レポートのバイト数
//   bit  = レポート先頭からのビット位置
//   size = フィールドのビット数（1〜32）
//   sign = true なら符号つき（最上位ビットで符号を伸ばす）
#ifndef SGNANO_INPUT_HID_REPORT_H
#define SGNANO_INPUT_HID_REPORT_H

#include <stdbool.h>
#include <stdint.h>

static inline int32_t hid_field(const uint8_t *rep, uint16_t len, uint16_t bit,
                                uint8_t size, bool sign) {
    if (((!size) || (size > 32)))
        return 0;
    uint32_t v = 0;
    for (uint8_t i = 0; (i < size); (i++)) {
        const uint16_t b = (uint16_t)(bit + i);
        if (((b >> 3) >= len))
            return 0;
        if ((rep[(b >> 3)] & (1u << (b & 7))))
            v |= ((1u << i));
    }
    if (((sign && (size < 32)) && (v & (1u << (size - 1)))))
        v |= (~((1u << size) - 1u));
    return (int32_t)v;
}

#endif
