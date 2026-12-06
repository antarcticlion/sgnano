// audio.c の中だけの約束（2026-11-19、fix/audioasm）。
// audio_poll.c（C 版の FIFO の見張り）と asm 版が同じデータを見るためのもの。
#ifndef SGNANO_AUDIO_AUDIO_INTERNAL_H
#define SGNANO_AUDIO_AUDIO_INTERNAL_H

#include "audio/audio.h"
#include "hardware/pio.h"

extern unsigned audio_voice_count_value;
extern volatile uint32_t audio_fifo_stalls[AUDIO_MAX_VOICES]; // 切り分け用

static inline PIO voice_pio(unsigned v) {
    return (((v < 4) ? pio1 : pio2));
}
static inline uint voice_sm(unsigned v) {
    return ((v & 3u));
}

#endif
