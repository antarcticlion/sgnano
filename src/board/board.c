// 基板の種類（2026-11-10、C ボード対応。2026-12-01 に P ボードを F ボードへ）。説明は board.h。
// 判定は GP30 / GP31 を短時間だけ駆動し、4 回とも出力が入力へ戻るかを見る。
// C ボードはこの 2 本が直結されている。F ボードは直結されておらず、DDC も無いので戻らない。
// したがって「C でなければ F」で見分けられる（2026-12-01 ユーザー確認）。
#include "board/board.h"
#include "audio/audio.h"
#include "hardware/gpio.h"
#include "pico/stdlib.h"

#include <stdio.h>

static board_type_t type = BOARD_F;

const char *board_name(void) {
    return (((type == BOARD_C) ? "C" : "F"));
}
bool board_is_f(void) {
    return ((type == BOARD_F));
}
bool board_is_c(void) {
    return ((type == BOARD_C));
}
bool board_has_audio(void) {
    return ((type == BOARD_C));
}
bool board_has_ddc(void) {
    return false; // P ボードを解体したので、DDC を使う基板は無い
}
bool board_has_midi(void) {
    return ((type == BOARD_C));
}
// 【2026-12-05、監査・低】既定の L/R（連続取り込み）は C ボードの GP46/47 だけ。F ボードには
// 連続取り込みが無いので 0（無し）を返す（以前は旧 P ボードの 40/41 を返していた）
unsigned board_adc_left_pin(void) {
    return (((type == BOARD_C) ? 46u : 0u));
}
unsigned board_adc_right_pin(void) {
    return (((type == BOARD_C) ? 47u : 0u));
}
int board_audio_format(void) {
    return (((type == BOARD_C) ? PT8211_FORMAT_DEFAULT : 0));
}

// 1 本を Low に引き、もう 1 本（プルアップ）がそれに付いてくるか。
// 【2026-12-05、監査 M2-24】F ボードでは GP30/31 はユーザーの GPIO なので、High を強く出さない
// （外の回路が Low に引いていてもぶつからないよう、出すのは Low だけ。開放ドレインと同じ形）。
// 戻り値: 放したとき High（プルアップ）を読めたら 2、Low に引いたとき Low を読めたら 1。両方なら 3。
static unsigned pair_test(unsigned out, unsigned in, bool *lo_out,
                          bool *hi_out) {
    gpio_init(out);
    gpio_init(in);
    gpio_set_dir(out, GPIO_IN);
    gpio_set_dir(in, GPIO_IN);
    gpio_pull_up(in);
    gpio_pull_up(out);
    sleep_us(20);
    const bool hi = gpio_get(in); // 放したとき: プルアップで High
    gpio_put(out, 0);
    gpio_set_dir(out, GPIO_OUT); // Low だけ出す
    sleep_us(20);
    const bool lo = gpio_get(in); // つながっていれば Low
    gpio_set_dir(out, GPIO_IN);
    gpio_disable_pulls(out);
    gpio_disable_pulls(in);
    *lo_out = lo;
    *hi_out = hi;
    return (((unsigned)(lo ? 0u : 1u) | (unsigned)(hi ? 2u : 0u)));
}

static void pins_c(void) {
    // GP30/31 は KEY。判定後は入力・プルダウンで保持する
    for (unsigned p = 30; (p <= 31); (p++)) {
        gpio_init(p);
        gpio_set_dir(p, GPIO_IN);
        gpio_pull_down(p);
    }
    // GP32/33 は RESERVED。外から何も来ない前提で、入力・プルなし
    for (unsigned p = 32; (p <= 33); (p++)) {
        gpio_init(p);
        gpio_set_dir(p, GPIO_IN);
        gpio_disable_pulls(p);
    }
    // GPIO A0〜A7（GP34〜41）。生ピンなので既定は入力・プルなし
    for (unsigned p = 34; (p <= 41); (p++)) {
        gpio_init(p);
        gpio_set_dir(p, GPIO_IN);
        gpio_disable_pulls(p);
    }
}

static void pins_f(void) {
    // GP18〜43 はユーザーの GPIO。既定は入力・プルなし。
    // GP30/31 も判定が終わればユーザーが使える（DDC は無い）。
    for (unsigned p = 18; (p <= 43); (p++)) {
        gpio_init(p);
        gpio_set_dir(p, GPIO_IN);
        gpio_disable_pulls(p);
    }
    // GP46/47 はバックパックの I2C。ユーザーには開けないが、浮かせない（I2C の休みと同じ High に。
    // 以前はコメントと逆にプルを外して浮かせていた。監査・低。このあと backpack_init が I2C にする）
    for (unsigned p = 46; (p <= 47); (p++)) {
        gpio_init(p);
        gpio_set_dir(p, GPIO_IN);
        gpio_pull_up(p);
    }
}

void board_detect(void) {
#ifdef SGNANO_BOARD_FORCE_TYPE
    type = ((SGNANO_BOARD_FORCE_TYPE ? BOARD_C : BOARD_F));
    if ((type == BOARD_C))
        pins_c();
    else
        pins_f();
    printf("[boot] board %s (forced)\n", board_name());
    return;
#else
    bool lo1 = true, hi1 = false, lo2 = true, hi2 = false;
    const unsigned r1 = pair_test(31, 30, (&lo1), (&hi1)); // GP31 -> GP30
    const unsigned r2 = pair_test(30, 31, (&lo2), (&hi2)); // GP30 -> GP31
    const bool c = (((r1 == 3u) && (r2 == 3u)));
    type = ((c ? BOARD_C : BOARD_F));
    if ((type == BOARD_C))
        pins_c();
    else
        pins_f();
    printf("[boot] board %s (30/31 reads %d%d %d%d)\n", board_name(), (int)lo1,
           (int)hi1, (int)lo2, (int)hi2);
#endif
}
