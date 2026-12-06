#ifndef SGNANO_HOST_AUDIOASM_HARDWARE_TIMER_H
#define SGNANO_HOST_AUDIOASM_HARDWARE_TIMER_H
#include "pico/stdlib.h"
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    volatile uint32_t timehw, timelw, timehr, timelr;
    volatile uint32_t alarm[4];
    volatile uint32_t armed;
    volatile uint32_t timerawh, timerawl;
    volatile uint32_t dbgpause, pause, locked, source;
    volatile uint32_t intr, inte, intf, ints;
    volatile uint32_t intr_force;
} timer_hw_t;

#define TIMER0_BASE 0x400b0000u
#define timer0_hw ((timer_hw_t *)TIMER0_BASE)

enum { TIMER0_IRQ_0 = 0, TIMER0_IRQ_1 = 1, TIMER0_IRQ_2 = 2, TIMER0_IRQ_3 = 3 };
void timer_hardware_alarm_claim(timer_hw_t *timer, uint alarm_num);
#endif
