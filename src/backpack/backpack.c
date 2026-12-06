// バックパック（2026-12-01、予定）の I2C。説明は backpack.h と docs/backpack.md。
#include "backpack/backpack.h"
#include "board/board.h"

#include <stddef.h>
#include <stdio.h>
#include "hardware/gpio.h"
#include "hardware/i2c.h"

static i2c_inst_t *bus;
static unsigned sda_pin, scl_pin;
static bool inited;

void backpack_init(void) {
    if (board_is_c()) {
        bus = i2c0;
        sda_pin = 32;
        scl_pin = 33;
    } else {
        bus = i2c1;
        sda_pin = 46;
        scl_pin = 47;
    }
    i2c_init(bus, BACKPACK_I2C_HZ);
    gpio_set_function(sda_pin, GPIO_FUNC_I2C);
    gpio_set_function(scl_pin, GPIO_FUNC_I2C);
    // 実物が来るまでは、浮かせないために内部のプルアップも入れておく。
    // バックパック側に外部のプルアップがあれば、並列になっても 100kHz では問題ない。
    gpio_pull_up(sda_pin);
    gpio_pull_up(scl_pin);
    inited = true;
    printf("[backpack] I2C%d SDA=GP%u SCL=GP%u %u Hz (no device yet)\n",
           (bus == i2c0) ? 0 : 1, sda_pin, scl_pin, (unsigned)BACKPACK_I2C_HZ);
}

bool backpack_ready(void) {
    return inited;
}
unsigned backpack_sda_pin(void) {
    return sda_pin;
}
unsigned backpack_scl_pin(void) {
    return scl_pin;
}

// I2C の予約された番地（0x00〜0x07 と 0x78〜0x7F）は相手の番地として断る（監査・低）
static bool addr_ok(uint8_t addr7) {
    return (((addr7 >= 0x08u) && (addr7 <= 0x77u)));
}
static bool args_ok(uint8_t addr7, const void *data, unsigned len) {
    return (((inited && addr_ok(addr7)) && (data != NULL)) && (len != 0u));
}

// 【2026-12-04、監査 H2-16】待ちには上限を付ける（相手の故障・SCL の引き伸ばしのまま・配線の
// 短絡で、呼んだタスクが止まったままになりウォッチドッグで再起動していた）。上限は 1 バイト
// （9 クロック、100kHz で 90µs）の 4 倍に 2ms を足したもの。時間切れのあとはバスを立て直す。
// いまは呼び手が無い（実物待ち）。呼び手を足すときは 1 度に 1 つのタスクから呼ぶこと
// （複数から呼ぶなら呼び手の側で排他する。ここは割り込みからも呼べるよう眠らない）。
static uint32_t budget_us(unsigned len) {
    return ((2000u + (len * 360u)));
}

// SCL を 9 回動かして、途中で止まった相手に残りのビットを吐かせ、STOP を出して作り直す
static void bus_recover(void) {
    gpio_set_function(sda_pin, GPIO_FUNC_SIO);
    gpio_set_function(scl_pin, GPIO_FUNC_SIO);
    gpio_set_dir(sda_pin, GPIO_IN);
    gpio_put(scl_pin, 1);
    gpio_set_dir(scl_pin, GPIO_OUT);
    for (unsigned i = 0; (i < 9u); (i++)) {
        gpio_put(scl_pin, 0);
        busy_wait_us_32(5);
        gpio_put(scl_pin, 1);
        busy_wait_us_32(5);
        if (gpio_get(sda_pin))
            break; // 相手が SDA を放した
    }
    // STOP: SCL High のまま SDA を Low -> High
    gpio_put(sda_pin, 0);
    gpio_set_dir(sda_pin, GPIO_OUT);
    busy_wait_us_32(5);
    gpio_put(sda_pin, 1);
    busy_wait_us_32(5);
    gpio_set_dir(sda_pin, GPIO_IN);
    gpio_set_dir(scl_pin, GPIO_IN);
    i2c_init(bus, BACKPACK_I2C_HZ);
    gpio_set_function(sda_pin, GPIO_FUNC_I2C);
    gpio_set_function(scl_pin, GPIO_FUNC_I2C);
}

static int finish(int n) {
    if ((n == PICO_ERROR_TIMEOUT))
        bus_recover();
    return n;
}

int backpack_i2c_write(uint8_t addr7, const uint8_t *data, unsigned len) {
    if ((!args_ok(addr7, data, len)))
        return PICO_ERROR_GENERIC;
    return finish(i2c_write_timeout_us(bus, addr7, data, len, false,
                                       budget_us(len)));
}

int backpack_i2c_read(uint8_t addr7, uint8_t *data, unsigned len) {
    if ((!args_ok(addr7, data, len)))
        return PICO_ERROR_GENERIC;
    return finish(i2c_read_timeout_us(bus, addr7, data, len, false,
                                      budget_us(len)));
}

int backpack_i2c_write_read(uint8_t addr7, const uint8_t *w, unsigned wlen,
                            uint8_t *r, unsigned rlen) {
    if (((!inited) || (!addr_ok(addr7))))
        return PICO_ERROR_GENERIC;
    // 【2026-12-05、監査 M2-24】長さがあるのに置き場が無いのは誤り（別の操作に化けていた）
    if (((wlen && (!w)) || (rlen && (!r))))
        return PICO_ERROR_GENERIC;
    if ((!wlen))
        return backpack_i2c_read(addr7, r, rlen);
    if ((!rlen))
        return backpack_i2c_write(addr7, w, wlen);
    const int n = finish(
        i2c_write_timeout_us(bus, addr7, w, wlen, true, budget_us(wlen)));
    if ((n < 0))
        return n;
    if (((unsigned)n != wlen)) // 途中までしか書けなかった（読みへ進まない）
        return PICO_ERROR_GENERIC;
    return finish(
        i2c_read_timeout_us(bus, addr7, r, rlen, false, budget_us(rlen)));
}
