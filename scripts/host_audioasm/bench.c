// snd_tick_isr の速さ比べ用の小さいループ（scripts/bench_audioasm.py）。
// 画面も UART も出さず、同じ状態で N 回 tick を呼ぶだけ。qemu-arm-static の
// -singlestep -d exec でゲストの命令数を数え、C 版と asm 版の差を見る。
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "audio/audio.h"
#include "audio/sndenv.h"
#include "audio/sndmgr.h"
#include "audio/sndmgr_layout.h"
#include "hardware/pio.h"
#include "hardware/timer.h"

#ifndef BENCH_N
#define BENCH_N 2000
#endif
#ifndef BENCH_SWITCH
#define BENCH_SWITCH 0
#endif
#ifndef BENCH_POLL
#define BENCH_POLL 4
#endif
#ifndef BENCH_VOICES
#define BENCH_VOICES 4
#endif

extern snd_chan_t snd_ch[AUDIO_MAX_VOICES];
extern int16_t snd_master_q8;
extern volatile bool snd_enabled;
extern uint32_t snd_tick_next;
extern unsigned snd_n_ch;
extern volatile uint32_t snd_ticks, snd_switches, snd_queue_full;
extern const int16_t *const snd_lvl_steps_q8;

void snd_test_tick(void);
int32_t audio_gain_q15(int32_t q8);

unsigned audio_voice_count_value;
volatile uint32_t audio_fifo_stalls[AUDIO_MAX_VOICES];
extern unsigned asm_test_stream_active;
extern unsigned asm_test_stream_mask;
void asm_test_reset_calls(void);

void asm_test_emit(uint32_t word) { (void)word; }   // 試験の出力は要らない

#ifdef SGNANO_ASM_TEST_ARM
static long sys3(long n, long a, long b, long c) {
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}
static long sys6(long n, long a, long b, long c, long d, long e, long f) {
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("push {r4, r5}\n\tsvc #0\n\tpop {r4, r5}"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}
void *memset(void *d, int c, size_t n) {
    unsigned char *p = (unsigned char *)d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}
void *memcpy(void *d, const void *s, size_t n) {
    unsigned char *p = (unsigned char *)d;
    const unsigned char *q = (const unsigned char *)s;
    while (n--) *p++ = *q++;
    return d;
}
void *__aeabi_memset(void *d, size_t n, int c) { return memset(d, c, n); }
void *__aeabi_memclr(void *d, size_t n) { return memset(d, 0, n); }
void *__aeabi_memclr4(void *d, size_t n) { return memset(d, 0, n); }
void *__aeabi_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
void *__aeabi_memcpy4(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
static void *map_fixed(uint32_t addr, uint32_t len) {
    long r = sys6(192, addr, len, 3, 0x32, -1, 0);
    return (long)r < 0 ? 0 : (void *)(uintptr_t)addr;
}
#else
#include <stdio.h>
#include <sys/mman.h>
static void *map_fixed(uint32_t addr, uint32_t len) {
    void *p = mmap((void *)(uintptr_t)addr, len, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    return p == MAP_FAILED ? 0 : p;
}
#endif

static timer_hw_t *timer;

static void setup(void) {
    timer = (timer_hw_t *)(uintptr_t)SND_TIMER0_BASE;
    if (!map_fixed(SND_TIMER0_BASE, 0x1000)) return;
    if (!map_fixed(SND_PIO1_BASE, 0x1000)) return;
    if (!map_fixed(SND_PIO2_BASE, 0x1000)) return;
    memset(timer, 0, sizeof *timer);
    for (unsigned i = 0; i < AUDIO_MAX_VOICES; i++) {
        snd_chan_t *s = &snd_ch[i];
        memset(s, 0, sizeof *s);
        s->mode = SND_MODE_WT;
        s->wave = AUDIO_WAVE_SINE;
        s->cur_wave = AUDIO_WAVE_SINE;
        s->pan = 64;
        s->pan_l = s->pan_r = 32767;
        s->cur_pan = 64;
        s->env.phase = SND_PH_SUSTAIN;
        s->env.level = 0x00800000u;
        s->env.att_inc = snd_attack_inc(0);
        s->env.dec_unit = snd_decay_unit(64);
        s->env.rel_unit = snd_decay_unit(40);
        s->env.sus_level = snd_sustain_level(100);
        s->atten_q8 = 0;
        s->cur_gain = audio_gain_q15((int32_t)snd_lvl_steps_q8[0x80] + 0 + 0);
    }
    snd_enabled = true;
    snd_n_ch = BENCH_VOICES;
    snd_master_q8 = 0;
    snd_ticks = 0;
    snd_switches = 0;
    snd_tick_next = 100000u;
    audio_voice_count_value = BENCH_POLL;
    for (unsigned i = 0; i < AUDIO_MAX_VOICES; i++) audio_fifo_stalls[i] = 0;
    asm_test_stream_active = 0;
    asm_test_stream_mask = 0;
    asm_test_reset_calls();
}

static void run(void) {
    setup();
#ifdef BENCH_POLL_ONLY
    for (unsigned n = 0; n < BENCH_N; n++) audio_poll_fifo();
    return;
#endif
    for (unsigned n = 0; n < BENCH_N; n++) {
        timer->timerawl = snd_tick_next + 100u;
        timer->intr = 0xffffffffu;
#if BENCH_SWITCH == 1
        for (unsigned i = 0; i < 4; i++) snd_ch[i].cur_gain = -1;   // 中央の audio_set_voice_gain を毎回
        for (unsigned i = 0; i < 4; i++) snd_ch[i].pan_l = snd_ch[i].pan_r = 32767;
#elif BENCH_SWITCH == 2
        for (unsigned i = 0; i < 4; i++) snd_ch[i].cur_gain = -1;   // 左右別の audio_set_voice_lr_gain を毎回
        for (unsigned i = 0; i < 4; i++) { snd_ch[i].pan_l = 10000; snd_ch[i].pan_r = 20000; }
#endif
        snd_test_tick();
    }
}

#ifdef SGNANO_ASM_TEST_ARM
void _start(void) {
    run();
    sys3(1, 0, 0, 0);
    for (;;) { }
}
#else
int main(void) { run(); return 0; }
#endif
