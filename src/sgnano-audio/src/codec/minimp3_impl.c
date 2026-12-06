// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#include <stdint.h>
#include <stddef.h>
extern void mb_gate_clear_qmi_self(void);
#define MINIMP3_EXTERNAL_SCRATCH
#ifdef SGNANO_MP3_FLASH_FALLBACK
#define mp3dec_init mp3dec_fb_init
#define mp3dec_decode_frame mp3dec_fb_decode_frame
static void *g_mp3_fb_scratch;
void mp3dec_fb_set_scratch(void *p) {
    g_mp3_fb_scratch = p;
}
static inline void *minimp3_scratch_ptr(void) {
    return g_mp3_fb_scratch;
}
static inline void minimp3_sram_phase(const void *dec, const void *mp3,
                                      const void *pcm) {
    (void)dec;
    (void)mp3;
    (void)pcm;
}
#else
extern char __music_mp3_end__[];
static inline void *minimp3_scratch_ptr(void) {
    return (void *)__music_mp3_end__;
}
static inline void minimp3_sram_phase(const void *dec, const void *mp3,
                                      const void *pcm) {
    if ((((((uintptr_t)dec >> 28) == 2u) && (((uintptr_t)mp3 >> 28) == 2u)) &&
         ((!pcm) || (((uintptr_t)pcm >> 28) == 2u))))
        mb_gate_clear_qmi_self();
}
#endif
#endif

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"
