// PIO の TX FIFO が空で SM が止まったかを見る（FDEBUG の TXSTALL は 1 回書くと消える）。
// 500µs ごとに snd_tick_isr から呼ぶので、同じ止まりを二重に数えない。
//
// 2026-11-19（fix/audioasm）: audio.c から分けた。C 版（このファイル）と
// アセンブラ版（audio_poll.S）を同じ試験（scripts/test_audioasm.py）で比べられるようにするため。
// ファームのビルドは SGNANO_AUDIO_ASM=1 でこの C 版を外し、audio_poll.S を使う。
#include "audio/audio_internal.h"
#include "audio/sndmgr_layout.h"
#include "pico/stdlib.h"

// asm 版（audio_poll.S）が使う番地・ビット位置と、SDK の定義が合っているか。
_Static_assert((PIO_FDEBUG_TXSTALL_LSB == SND_PIO_FDEBUG_TXSTALL_LSB),
               "layout");
_Static_assert((PIO1_BASE == SND_PIO1_BASE), "layout");
_Static_assert((PIO2_BASE == SND_PIO2_BASE), "layout");

#ifndef SGNANO_AUDIO_ASM
#define SGNANO_AUDIO_ASM 0
#endif

#if !SGNANO_AUDIO_ASM
void __not_in_flash_func(audio_poll_fifo)(void) {
    unsigned v = 0;
    while ((v < audio_voice_count_value)) {
        PIO pio = voice_pio(v);
        const uint32_t bit = ((1u << (PIO_FDEBUG_TXSTALL_LSB + voice_sm(v))));
        if ((pio->fdebug & bit)) {
            audio_fifo_stalls[v] += 1u;
            pio->fdebug = bit;
        }
        v += 1u;
    }
}
#endif
