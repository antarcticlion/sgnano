#ifndef SGNANO_HOST_AUDIOASM_HARDWARE_CLOCKS_H
#define SGNANO_HOST_AUDIOASM_HARDWARE_CLOCKS_H
#include <stdint.h>
typedef enum { clk_sys = 0, clk_peri, clk_usb, clk_adc, clk_rtc } clock_index_t;
uint32_t clock_get_hz(clock_index_t index);
#endif
