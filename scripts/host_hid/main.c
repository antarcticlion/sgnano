// HID レポートのフィールド読み取り（src/input/hid_report.h）のホスト試験。
// マウス・ゲームパッドで共通に使う、符号の伸ばし方と範囲外の扱いを確かめる。
#include "input/hid_report.h"

#include <stdint.h>
#include <stdio.h>

static int failures;

static void check(const char *name, int32_t got, int32_t want) {
    if (got == want) {
        printf("  OK  %s\n", name);
    } else {
        printf("  NG  %s: got %ld, want %ld\n", name, (long)got, (long)want);
        failures++;
    }
}

int main(void) {
    static const uint8_t two[2] = { 0x34, 0x12 };
    static const uint8_t minus2[2] = { 0xFE, 0xFF };
    static const uint8_t high[1] = { 0x80 };
    static const uint8_t all[1] = { 0xFF };
    static const uint8_t one[1] = { 0x01 };
    static const uint8_t zero[1] = { 0x00 };
    static const uint8_t twelve[2] = { 0xF0, 0xFF };
    static const uint8_t five[2] = { 0xA8, 0x01 };
    static const uint8_t bit31[4] = { 0x00, 0x00, 0x00, 0x40 };
    static const uint8_t bit32[4] = { 0x00, 0x00, 0x00, 0x80 };

    check("16-bit little endian", hid_field(two, 2, 0, 16, false), 0x1234);
    check("16-bit signed -2", hid_field(minus2, 2, 0, 16, true), -2);
    check("8-bit unsigned 0x80", hid_field(high, 1, 0, 8, false), 128);
    check("8-bit signed -128", hid_field(high, 1, 0, 8, true), -128);
    check("8-bit signed -1", hid_field(all, 1, 0, 8, true), -1);
    check("1-bit signed -1", hid_field(one, 1, 0, 1, true), -1);
    check("1-bit unsigned 1", hid_field(one, 1, 0, 1, false), 1);
    check("1-bit signed 0", hid_field(zero, 1, 0, 1, true), 0);

    check("12-bit signed -1 at bit 4", hid_field(twelve, 2, 4, 12, true), -1);
    check("5-bit unsigned at bit 3", hid_field(five, 2, 3, 5, false), 21);

    check("31-bit signed at bit 0", hid_field(bit31, 4, 0, 31, true), -1073741824);
    check("32-bit signed at bit 0", hid_field(bit32, 4, 0, 32, true), (int32_t)(-2147483647 - 1));

    check("out of range: start past the report", hid_field(two, 1, 8, 8, false), 0);
    check("out of range: end past the report", hid_field(two, 1, 4, 8, false), 0);
    check("size 0", hid_field(two, 2, 0, 0, false), 0);
    check("size 33", hid_field(two, 2, 0, 33, false), 0);
    check("empty report", hid_field(two, 0, 0, 1, false), 0);

    printf(failures ? "hid_report: NG\n" : "hid_report: all ok\n");
    return failures ? 1 : 0;
}
