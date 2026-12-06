// 基板の種類（2026-11-10、C ボード対応。2026-12-01 に P ボードを F ボードへ）。
// F ボード: P ボードの後継。DDC と VGA の 5V 制御、PT8211 の音声出力、音声 ADC、MIDI を省き、
//           GP18〜43 をユーザーに開放する。GP44/45 はコンソール UART0、GP46/47 は
//           バックパックの I2C（いまはユーザーに開放しない）。
// C ボード: GP30/31 は基板判別の KEY（直結）、GP32/33 は RESERVED、GP34〜41 は GPIO A0〜A7、
//           ADC L/R は GP46/47、MIDI は UART1 GP42/43。DDC は無い。
// 判定は boot() の早い段階（PSRAM・VGA・音声・DDC を触る前）に 1 回だけ行う。
// -DSGNANO_BOARD_FORCE=F/C で自動判定を上書きできる。
#ifndef SGNANO_BOARD_BOARD_H
#define SGNANO_BOARD_BOARD_H

#include <stdbool.h>

typedef enum { BOARD_F = 0, BOARD_C = 1 } board_type_t;

void board_detect(void);      // 起動時に 1 回。GP30/31 を短時間だけ駆動する
const char *board_name(void); // "F" / "C"
bool board_is_f(void);
bool board_is_c(void);
bool board_has_audio(void); // C だけ（F は PT8211 を載せない）
bool board_has_ddc(void);   // いまはどの基板も false（P ボードは無くなった）
bool board_has_midi(void);  // C だけ（F は GP42/43 をユーザーに開放）
unsigned board_adc_left_pin(void);  // F: 40, C: 46
unsigned board_adc_right_pin(void); // F: 41, C: 47
int board_audio_format(void);       // C は PT8211_FORMAT_DEFAULT（LSJ）。F は 0

#endif
