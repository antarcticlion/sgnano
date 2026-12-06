// Host/QEMU test stub for pico/stdlib.h (scripts/test_audioasm.py).
// Only the declarations used by src/audio/audio.c and src/audio/sndmgr.c.
#ifndef SGNANO_HOST_AUDIOASM_PICO_STDLIB_H
#define SGNANO_HOST_AUDIOASM_PICO_STDLIB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef unsigned int uint;
typedef volatile uint32_t io_rw_32;
typedef volatile uint32_t io_ro_32;
typedef volatile uint32_t io_wo_32;

#define __not_in_flash_func(f) f
#define __in_flash(group)
#define __time_critical_func(f) f

static inline uint32_t time_us_32(void) { return 0u; }
static inline void tight_loop_contents(void) { }
static inline void __dmb(void) { }
static inline void __dsb(void) { }
static inline void __isb(void) { }

#endif
