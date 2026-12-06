#ifndef HOST_TIMER_H
#define HOST_TIMER_H
#include <stdint.h>
static struct { uint32_t timerawl; } timer_hw_inst;
#define timer_hw (&timer_hw_inst)
#endif
