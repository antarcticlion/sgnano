// C 版と asm 版の snd_tick_isr / audio_poll_fifo を同じ入力で走らせ、
// 32bit ワードの列（状態と音声側の呼び出し）を出す（scripts/test_audioasm.py）。
//
// ホスト（C 版）と qemu-arm（asm 版）で同じこのファイルを組み、出力を cmp する。
// 擬似ハードウェアは timer0（0x400b0000）と PIO1/PIO2（0x50300000/0x50400000）に
// mmap で置く。どちらのビルドでもまったく同じ番地を使う。
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "audio/audio.h"
#include "audio/sndenv.h"
#include "audio/sndmgr.h"
#include "audio/sndmgr_layout.h"

#include "hardware/pio.h"
#include "hardware/timer.h"

#ifdef SGNANO_ASM_TEST_ARM
#else
#include <stdio.h>
#include <sys/mman.h>
#endif

// ---- 供給側（sndmgr.c / audio.c）----
extern snd_chan_t snd_ch[AUDIO_MAX_VOICES];
extern int16_t snd_master_q8;
extern volatile bool snd_enabled;
extern uint32_t snd_tick_next;
extern unsigned snd_n_ch;
extern volatile uint32_t snd_ticks, snd_switches, snd_queue_full;
extern const int16_t *const snd_lvl_steps_q8;

void snd_test_tick(void);
void snd_test_queue_push(uint8_t op, uint8_t ch, uint8_t a, uint8_t b, uint32_t x, uint32_t y);

// ---- 試験の都合で用意するもの（asm 版では audio.c を組まない）----
unsigned audio_voice_count_value;
volatile uint32_t audio_fifo_stalls[AUDIO_MAX_VOICES];

extern unsigned asm_test_stream_active;
extern unsigned asm_test_stream_mask;
void asm_test_reset_calls(void);

// ---- 出力 ----
void asm_test_emit(uint32_t word);

#ifdef SGNANO_ASM_TEST_ARM
static void out_word(uint32_t w);
static long sys3(long n, long a, long b, long c);
static long sys6(long n, long a, long b, long c, long d, long e, long f);

static void out_word(uint32_t w) {
    long n = sys3(4, 1, (long)&w, 4);       // write(1, &w, 4)
    (void)n;
}
void asm_test_emit(uint32_t word) { out_word(word); }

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
static void *map_fixed(uint32_t addr, uint32_t len) {
    // mmap2(addr, len, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED, -1, 0)
    long r = sys6(192, addr, len, 3, 0x32, -1, 0);
    return (long)r < 0 ? 0 : (void *)(uintptr_t)addr;
}
#else
static void out_word(uint32_t w) { fwrite(&w, sizeof w, 1, stdout); }
void asm_test_emit(uint32_t word) { out_word(word); }
static void *map_fixed(uint32_t addr, uint32_t len) {
    void *p = mmap((void *)(uintptr_t)addr, len, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    return p == MAP_FAILED ? 0 : p;
}
#endif

// ---- 擬似乱数 ----
static uint32_t rng_state;
static uint32_t rnd(void) {
    uint32_t x = rng_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    rng_state = x;
    return x;
}
static uint32_t pick(const uint32_t *a, unsigned n) { return a[rnd() % n]; }

// ---- マーカー ----
#define TICK_MARK 0x10000000u
#define POLL_MARK 0x30000000u
#define BOOT_MARK 0x40000000u
#define END_MARK  0xffffffffu

static timer_hw_t *timer;

static void reset_voice(snd_chan_t *s) {
    memset(s, 0, sizeof *s);
    s->mode = SND_MODE_WT;
    s->wave = AUDIO_WAVE_SQUARE;
    s->pan = 64;
    s->pan_l = s->pan_r = 32767;
    s->cur_pan = 0xFFu;
    s->cur_gain = -1;
    s->env.att_inc = snd_attack_inc(0);
    s->env.dec_unit = snd_decay_unit(64);
    s->env.rel_unit = snd_decay_unit(40);
    s->env.sus_level = snd_sustain_level(100);
}

static void reset_all(void) {
    for (unsigned i = 0; i < AUDIO_MAX_VOICES; i++) reset_voice(&snd_ch[i]);
    snd_enabled = true;
    snd_n_ch = 4;
    snd_master_q8 = 0;
    snd_ticks = 0;
    snd_switches = 0;
    snd_tick_next = 100000u;
    audio_voice_count_value = 4;
    for (unsigned i = 0; i < AUDIO_MAX_VOICES; i++) audio_fifo_stalls[i] = 0;
    asm_test_stream_active = 0;
    asm_test_stream_mask = 0;
    asm_test_reset_calls();
    memset(timer, 0, sizeof *timer);
}

static uint32_t bits_of_float(float f) { uint32_t u; memcpy(&u, &f, sizeof u); return u; }

static void emit_voice(unsigned i) {
    const snd_chan_t *s = &snd_ch[i];
    asm_test_emit(s->env.level);
    asm_test_emit(s->env.att_inc);
    asm_test_emit(s->env.dec_unit);
    asm_test_emit(s->env.rel_unit);
    asm_test_emit(s->env.sus_level);
    asm_test_emit(s->env.phase);
    asm_test_emit((uint16_t)s->atten_q8);
    asm_test_emit((uint16_t)s->pan_l);
    asm_test_emit((uint16_t)s->pan_r);
    asm_test_emit(s->mode);
    asm_test_emit(s->wave);
    asm_test_emit(s->cur_wave);
    asm_test_emit(s->pan);
    asm_test_emit(s->cur_pan);
    asm_test_emit((uint32_t)s->cur_gain);
}

static void emit_state(unsigned tag) {
    asm_test_emit(TICK_MARK | (tag & 0xFFFFu));
    asm_test_emit(snd_ticks);
    asm_test_emit(snd_switches);
    asm_test_emit(snd_tick_next);
    asm_test_emit(timer->intr);
    asm_test_emit(timer->alarm[2]);
    asm_test_emit(timer->timerawl);
    asm_test_emit(snd_enabled);
    asm_test_emit(snd_n_ch);
    asm_test_emit((uint16_t)snd_master_q8);
    for (unsigned i = 0; i < 4; i++) emit_voice(i);
}

static void prepare_tick(unsigned n) {
    // 遅れ・ちょうど・未来を混ぜる。64 tick ごとに 32bit の巻き戻しも踏む。
    if ((n & 63u) == 63u) {
        snd_tick_next = 0xfffffe00u;
        timer->timerawl = 0xfffff800u + (rnd() % 0x600u);
    } else {
        int32_t delta = (int32_t)(rnd() % 1200u) - 600;
        timer->timerawl = (uint32_t)((int32_t)snd_tick_next + delta);
    }
    timer->intr = 0xffffffffu;
    timer->alarm[2] = 0xdeadbeefu;
}

// 境界の値
static const uint32_t level_vals[] = {
    0u, 1u, 2u, 0x0000ffffu, 0x00010000u, 0x0001ffffu, 0x00800000u,
    0x00feffffu, 0x00ff0000u, 0x00fefffeu, 0x00ff0000u, 0x00800001u,
};
static const uint32_t unit_vals[] = {
    0u, 1u, 2u, 29u, 30u, 31u, 255u, 256u, 257u, 0x00ff0000u, 0x7fffffffu, 0xffffffffu,
};
static const uint32_t att_vals[] = {
    (uint32_t)-32768, (uint32_t)-32767, (uint32_t)-20000, (uint32_t)-1,
    0u, 1u, 127u, 255u, 0x7fffu,
};
static const int16_t pan_vals[] = {
    0, 1, 100, 12345, 23456, 32766, 32767,
};
static const int32_t gain_vals[] = {
    -1, 0, 1, 15, 16, 17, -15, -16, -17, 100, 32767, 32768,
};

static void randomize_voice(unsigned i, unsigned n) {
    snd_chan_t *s = &snd_ch[i];
    s->env.level = pick(level_vals, sizeof level_vals / sizeof level_vals[0]);
    if ((n + i) & 1u) s->env.level ^= rnd() & 0xffffu;   // 下位ビットも動かす
    if (s->env.level > 0x00ff0000u) s->env.level = 0x00ff0000u;   // gain_now の表引きの範囲
    s->env.att_inc = pick(unit_vals, sizeof unit_vals / sizeof unit_vals[0]);
    s->env.dec_unit = pick(unit_vals, sizeof unit_vals / sizeof unit_vals[0]);
    s->env.rel_unit = pick(unit_vals, sizeof unit_vals / sizeof unit_vals[0]);
    s->env.sus_level = pick(level_vals, sizeof level_vals / sizeof level_vals[0]);
    s->env.phase = (uint8_t)(rnd() % 5u);
    s->atten_q8 = (int16_t)pick(att_vals, sizeof att_vals / sizeof att_vals[0]);
    s->pan_l = pan_vals[rnd() % (sizeof pan_vals / sizeof pan_vals[0])];
    s->pan_r = pan_vals[rnd() % (sizeof pan_vals / sizeof pan_vals[0])];
    static const uint8_t modes[] = { SND_MODE_WT, SND_MODE_PCM, SND_MODE_NOISE, SND_MODE_STREAM };
    s->mode = modes[rnd() % 4u];
    s->wave = (uint8_t)(rnd() % AUDIO_WAVE_COUNT);
    s->cur_wave = (uint8_t)(rnd() % AUDIO_WAVE_COUNT);
    s->pan = (uint8_t)(rnd() % 128u);
    s->cur_pan = (uint8_t)(rnd() % 128u);
    s->cur_gain = gain_vals[rnd() % (sizeof gain_vals / sizeof gain_vals[0])];
    if ((rnd() & 3u) == 0) s->cur_pan = s->pan;
    if ((rnd() & 3u) == 0) s->cur_wave = s->wave;
}

static void emit_poll(unsigned tag) {
    asm_test_emit(POLL_MARK | (tag & 0xFFFFu));
    asm_test_emit(audio_voice_count_value);
    asm_test_emit(pio1->fdebug);
    asm_test_emit(pio2->fdebug);
    for (unsigned i = 0; i < AUDIO_MAX_VOICES; i++) asm_test_emit(audio_fifo_stalls[i]);
    asm_test_emit(pio1->fdebug);
    asm_test_emit(pio2->fdebug);
}

static void poll_tests(void) {
    static const uint32_t pats[] = {
        0u, 0x01000000u, 0x02000000u, 0x04000000u, 0x08000000u,
        0x0f000000u, 0x05000000u, 0x0a000000u, 0xffffffffu, 0x80000000u,
    };
    unsigned tag = 0;
    for (unsigned vc = 0; vc <= 6; vc++) {
        for (unsigned a = 0; a < sizeof pats / sizeof pats[0]; a++) {
            for (unsigned b = 0; b < sizeof pats / sizeof pats[0]; b++) {
                audio_voice_count_value = vc;
                pio1->fdebug = pats[a];
                pio2->fdebug = pats[b];
                for (unsigned i = 0; i < AUDIO_MAX_VOICES; i++) audio_fifo_stalls[i] = 0;
                audio_poll_fifo();
                emit_poll(tag++);
                audio_poll_fifo();          // 2 回目は何も増えない（TXSTALL は書くと消える）
                emit_poll(tag++);
            }
        }
    }
}

static void push_cmd(uint8_t op, uint8_t ch, uint8_t a, uint8_t b, uint32_t x, uint32_t y) {
    asm_test_emit(0x50000000u | op);
    asm_test_emit(ch); asm_test_emit(a); asm_test_emit(b); asm_test_emit(x); asm_test_emit(y);
    snd_test_queue_push(op, ch, a, b, x, y);
}

static void command_tests(void) {
    // 命令（sndmgr.c の enum）: 1=NOTE_ON, 2=NOTE_OFF, 3=ATTEN, 4=ATT_DEC,
    // 5=REL_SUS, 6=WAVE, 7=MODE, 8=FREQ, 9=ALL_OFF, 10=ENABLE, 11=MASTER, 12=PAN
    static uint8_t buf[AUDIO_PCM_SAMPLES];
    (void)buf;
    for (unsigned n = 0; n < 400; n++) {
        randomize_voice(n % 4u, n);
        const unsigned op = 1u + (rnd() % 12u);
        const unsigned ch = rnd() % 4u;
        // 引数の評価順はコンパイラごとに違う。乱数を引く式を関数呼び出しの
        // 引数の中に複数書かず、この順でローカルへ出してから積む（C と asm の比較のため）。
        uint8_t pa = 0, pb = 0;
        uint32_t px = 0, py = 0;
        switch (op) {
        case 1: {
            const uint32_t f = bits_of_float(440.0f + (float)(rnd() % 100u));
            const uint32_t a = pick(att_vals, sizeof att_vals / sizeof att_vals[0]);
            px = f; py = (uint32_t)(int32_t)(int16_t)a;
            break;
        }
        case 2: break;
        case 3: px = (uint32_t)(int32_t)(int16_t)pick(att_vals, sizeof att_vals / sizeof att_vals[0]); break;
        case 4: {
            const uint32_t x = pick(unit_vals, sizeof unit_vals / sizeof unit_vals[0]);
            const uint32_t y = pick(unit_vals, sizeof unit_vals / sizeof unit_vals[0]);
            px = x; py = y;
            break;
        }
        case 5: {
            const uint32_t x = pick(unit_vals, sizeof unit_vals / sizeof unit_vals[0]);
            const uint32_t y = pick(level_vals, sizeof level_vals / sizeof level_vals[0]);
            px = x; py = y;
            break;
        }
        case 6: pa = (uint8_t)(rnd() % AUDIO_WAVE_COUNT); break;
        case 7: pa = (uint8_t)(rnd() % 4u); break;
        case 8: px = bits_of_float(55.0f + (float)(rnd() % 4000u)); break;
        case 9: push_cmd(9, 0, 0, 0, 0, 0); goto next_cmd;
        case 10: pa = (uint8_t)(rnd() & 1u); break;
        case 11: px = (uint32_t)(int32_t)(int16_t)pick(att_vals, sizeof att_vals / sizeof att_vals[0]); break;
        case 12: {
            const int16_t l = pan_vals[rnd() % (sizeof pan_vals / sizeof pan_vals[0])];
            const int16_t r = pan_vals[rnd() % (sizeof pan_vals / sizeof pan_vals[0])];
            pa = (uint8_t)(rnd() % 128u);
            px = (uint16_t)l; py = (uint16_t)r;
            break;
        }
        default: break;
        }
        push_cmd((uint8_t)op, (uint8_t)ch, pa, pb, px, py);
next_cmd:
        asm_test_stream_active = (rnd() & 15u) == 0u;
        asm_test_stream_mask = (rnd() & 3u) == 0u ? (rnd() & 0xfu) : 0u;
        snd_master_q8 = (int16_t)pick(att_vals, sizeof att_vals / sizeof att_vals[0]);
        prepare_tick(n);
        snd_test_tick();
        emit_state(n);
    }
}

static void envelope_tests(void) {
    unsigned n = 0;
    for (unsigned phase = 0; phase < 5; phase++) {
        for (unsigned li = 0; li < sizeof level_vals / sizeof level_vals[0]; li++) {
            for (unsigned ui = 0; ui < sizeof unit_vals / sizeof unit_vals[0]; ui++) {
                for (unsigned vi = 0; vi < 4; vi++) {
                    snd_chan_t *s = &snd_ch[vi];
                    reset_voice(s);
                    s->env.phase = (uint8_t)phase;
                    s->env.level = level_vals[(li + vi) % (sizeof level_vals / sizeof level_vals[0])];
                    s->env.att_inc = unit_vals[(ui + vi) % (sizeof unit_vals / sizeof unit_vals[0])];
                    s->env.dec_unit = unit_vals[(ui * 3u + vi) % (sizeof unit_vals / sizeof unit_vals[0])];
                    s->env.rel_unit = unit_vals[(ui * 5u + vi) % (sizeof unit_vals / sizeof unit_vals[0])];
                    s->env.sus_level = level_vals[(li * 2u + vi) % (sizeof level_vals / sizeof level_vals[0])];
                    s->atten_q8 = (int16_t)att_vals[(ui + li) % (sizeof att_vals / sizeof att_vals[0])];
                    s->pan_l = pan_vals[(li + ui) % (sizeof pan_vals / sizeof pan_vals[0])];
                    s->pan_r = pan_vals[(li + ui * 2u) % (sizeof pan_vals / sizeof pan_vals[0])];
                    s->mode = (uint8_t)((li + ui + vi) % 4u);
                    s->wave = (uint8_t)((li + vi) % AUDIO_WAVE_COUNT);
                    s->cur_wave = (uint8_t)((ui + vi) % AUDIO_WAVE_COUNT);
                    s->pan = (uint8_t)((li + ui) % 128u);
                    s->cur_pan = (uint8_t)((ui + vi) % 128u);
                    s->cur_gain = gain_vals[(li + ui + vi) % (sizeof gain_vals / sizeof gain_vals[0])];
                }
                snd_master_q8 = (int16_t)att_vals[(li + ui) % (sizeof att_vals / sizeof att_vals[0])];
                prepare_tick(n);
                snd_test_tick();
                emit_state(n);
                n++;
            }
        }
    }
}

static void random_tests(void) {
    for (unsigned n = 0; n < 1500; n++) {
        for (unsigned i = 0; i < 4; i++) randomize_voice(i, n);
        snd_master_q8 = (int16_t)pick(att_vals, sizeof att_vals / sizeof att_vals[0]);
        snd_enabled = (rnd() & 31u) != 0u;
        asm_test_stream_active = (rnd() & 31u) == 0u;
        asm_test_stream_mask = (rnd() & 7u) == 0u ? (rnd() & 0xfu) : 0u;
        prepare_tick(n);
        // tick の入力も出しておく（C と asm で同じ状態から始まったことを確かめる）。
        // 0x60000000 の後: rng_state、voice0 の level/att/dec/rel/sus/phase/atten/pan/…/cur_gain。
        asm_test_emit(0x60000000u);
        asm_test_emit(rng_state);
        {
            const snd_chan_t *s0 = &snd_ch[0];
            asm_test_emit(s0->env.level);
            asm_test_emit(s0->env.att_inc);
            asm_test_emit(s0->env.dec_unit);
            asm_test_emit(s0->env.rel_unit);
            asm_test_emit(s0->env.sus_level);
            asm_test_emit(s0->env.phase);
            asm_test_emit((uint16_t)s0->atten_q8);
            asm_test_emit((uint16_t)s0->pan_l);
            asm_test_emit((uint16_t)s0->pan_r);
            asm_test_emit(s0->mode);
            asm_test_emit(s0->wave);
            asm_test_emit(s0->cur_wave);
            asm_test_emit(s0->pan);
            asm_test_emit(s0->cur_pan);
            asm_test_emit((uint32_t)s0->cur_gain);
        }
        snd_test_tick();
        emit_state(n);
    }
}

static void silence_tests(void) {
    for (unsigned n = 0; n < 100; n++) {
        for (unsigned i = 0; i < 4; i++) {
            snd_chan_t *s = &snd_ch[i];
            reset_voice(s);
            s->env.phase = (uint8_t)(n % 5u);
            s->env.level = 0;
            s->env.att_inc = 0;
            s->env.dec_unit = 0;
            s->env.rel_unit = 0;
            s->env.sus_level = 0;
            s->atten_q8 = -32768;
            s->pan_l = 0;
            s->pan_r = 0;
            s->pan = 0;
            s->cur_pan = 0xffu;
            s->cur_gain = -1;
        }
        snd_master_q8 = -32768;
        prepare_tick(n);
        snd_test_tick();
        emit_state(n);
    }
}

static void fullscale_tests(void) {
    for (unsigned n = 0; n < 200; n++) {
        for (unsigned i = 0; i < 4; i++) {
            snd_chan_t *s = &snd_ch[i];
            reset_voice(s);
            s->env.phase = (uint8_t)((n + i) % 5u);
            s->env.level = 0x00ff0000u;
            s->env.att_inc = 0x00ff0000u;
            s->env.dec_unit = 0xffffffffu;
            s->env.rel_unit = 0xffffffffu;
            s->env.sus_level = 0x00ff0000u;
            s->atten_q8 = 0;
            s->pan_l = s->pan_r = 32767;
            s->pan = 64;
            s->cur_pan = (uint8_t)((n & 1u) ? 64u : 0u);
            s->cur_gain = (int32_t)(n & 1u ? 32768 : -1);
            s->mode = SND_MODE_WT;
            s->wave = AUDIO_WAVE_SINE;
            s->cur_wave = (uint8_t)((n & 1u) ? AUDIO_WAVE_SINE : AUDIO_WAVE_SAW);
        }
        snd_master_q8 = 0;
        prepare_tick(n);
        snd_test_tick();
        emit_state(n);
    }
}

static int run_all(void) {
    timer = (timer_hw_t *)(uintptr_t)SND_TIMER0_BASE;
    if (!map_fixed(SND_TIMER0_BASE, 0x1000u)) return 10;
    if (!map_fixed(SND_PIO1_BASE, 0x1000u)) return 11;
    if (!map_fixed(SND_PIO2_BASE, 0x1000u)) return 12;
    rng_state = 0x13579bdfu;
    asm_test_emit(BOOT_MARK);
    asm_test_emit((uint32_t)sizeof(snd_chan_t));
    asm_test_emit((uint32_t)SND_CH_SIZE);

    reset_all();  envelope_tests();
    reset_all();  random_tests();
    reset_all();  command_tests();
    reset_all();  silence_tests();
    reset_all();  fullscale_tests();
    poll_tests();

    asm_test_emit(END_MARK);
    return 0;
}

#ifdef SGNANO_ASM_TEST_ARM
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

void _start(void) {
    long rc = run_all();
    sys3(1, rc, 0, 0);                  // exit(rc)
    for (;;) { }
}
#else
int main(void) { return run_all(); }
#endif
