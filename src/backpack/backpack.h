// バックパック（2026-12-01、予定）の I2C の土台。
//
// F ボード: I2C1、SDA = GP46 / SCL = GP47。
// C ボード: I2C0、SDA = GP32 / SCL = GP33（KEY の GP30/31 の隣の 2 本）。
// どちらもファームが予約し、ユーザーの GPIO には開けない。バックパックの実物は
// まだ無いので、アドレス・レジスタ・割り込みの口は決めていない。ここでは
// バスを初期化し、将来のドライバが使う読み書きだけを置く。
//
// 詳しいピン・速度・決めごとは docs/backpack.md。
#ifndef SGNANO_BACKPACK_BACKPACK_H
#define SGNANO_BACKPACK_BACKPACK_H

#include <stdbool.h>
#include <stdint.h>

#define BACKPACK_I2C_HZ 100000u // まず 100kHz（実物に合わせて上げられる）

// 起動時に 1 回。ボードに合わせて I2C を初期化し、ピンを I2C にする。
void backpack_init(void);
bool backpack_ready(void);
unsigned backpack_sda_pin(void);
unsigned backpack_scl_pin(void);

// 7 ビットのアドレスで読み書きする。戻り値は書けた・読めたバイト数、
// 失敗は PICO_ERROR_GENERIC / PICO_ERROR_TIMEOUT（負）。
// まだドライバが無いので、呼ぶのはバックパックの実物が来てから。
int backpack_i2c_write(uint8_t addr7, const uint8_t *data, unsigned len);
int backpack_i2c_read(uint8_t addr7, uint8_t *data, unsigned len);
// 書き込みのあと、STOP を出さずに続けて読む（レジスタ読みの形）。
int backpack_i2c_write_read(uint8_t addr7, const uint8_t *w, unsigned wlen,
                            uint8_t *r, unsigned rlen);

#endif
