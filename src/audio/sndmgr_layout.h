// snd_tick_isr のアセンブラ版（sndmgr_tick.S）が使う数値。2026-11-19、fix/audioasm。
//
// C の構造体・レジスタの番地をここに写している。sndmgr.c の _Static_assert が
// ここと実際の struct のずれを見張る（ずれたらビルドが止まる）。asm からも
// このファイルを #include する（.S はプリプロセッサを通る）。
#ifndef SGNANO_AUDIO_SNDMGR_LAYOUT_H
#define SGNANO_AUDIO_SNDMGR_LAYOUT_H

#ifndef __ASSEMBLER__
#include <stdint.h>
#include "audio/sndenv.h"

// sndmgr.c の chan_t。asm とホストの比較試験（scripts/host_audioasm）が同じ並びを使う。
typedef struct {
    snd_env_t env;
    int16_t atten_q8;
    int16_t pan_l, pan_r;
    uint8_t mode, wave, cur_wave, pan, cur_pan;
    int32_t cur_gain;
} snd_chan_t;
#endif

// chan_t（sndmgr.c）の並び。env は snd_env_t。
#define SND_CH_ENV_LEVEL 0
#define SND_CH_ENV_ATT_INC 4
#define SND_CH_ENV_DEC_UNIT 8
#define SND_CH_ENV_REL_UNIT 12
#define SND_CH_ENV_SUS_LEVEL 16
#define SND_CH_ENV_PHASE 20
#define SND_CH_ATTEN_Q8 24
#define SND_CH_PAN_L 26
#define SND_CH_PAN_R 28
#define SND_CH_MODE 30
#define SND_CH_WAVE 31
#define SND_CH_CUR_WAVE 32
#define SND_CH_PAN 33
#define SND_CH_CUR_PAN 34
#define SND_CH_CUR_GAIN 36
#define SND_CH_SIZE 40
#define SND_LVL_MAX 255 // lvl_steps_q8 の最後の添字（表は 256 段。2026-11-19）

// timer0 のレジスタ（rp2350/hardware_structs/include/hardware/structs/timer.h）。
// alarm[2] = 0x18、timerawl = 0x28、intr = 0x3c。
#define SND_TIMER0_BASE 0x400b0000
#define SND_TIMER_ALARM2 0x18
#define SND_TIMER_TIMERAWL 0x28
#define SND_TIMER_INTR 0x3c

// 定数（sndmgr.c / sndenv.h）
#define SND_TICK_ALARM_BIT 0x00000004
#ifndef SND_TICK_US
#define SND_TICK_US 500
#endif
#define SND_TICK_LATE_US 20
#define SND_LEVEL_MAX_Q16 0x00ff0000

// PIO（audio_poll_fifo のアセンブラ版）。
#define SND_PIO1_BASE 0x50300000
#define SND_PIO2_BASE 0x50400000
#define SND_PIO_FDEBUG 0x8
#define SND_PIO_FDEBUG_TXSTALL_LSB 24
#define SND_PIO_FIFO_TXSTALL_BIT 0x01000000

// sndmgr.h / sndenv.h の列挙（asm の即値と合わせる）
#define SND_PH_IDLE_ 0
#define SND_PH_ATTACK_ 1
#define SND_PH_DECAY_ 2
#define SND_PH_SUSTAIN_ 3
#define SND_PH_RELEASE_ 4
#define SND_MODE_WT_ 0
#define SND_MODE_PCM_ 1
#define SND_MODE_STREAM_ 2
#define SND_MODE_NOISE_ 3
#define AUDIO_WAVE_NOISE_ 6

#endif
