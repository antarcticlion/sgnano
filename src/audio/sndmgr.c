// 発音マネージャ（2026-10-18、SPEC_sound.md）。説明は sndmgr.h
//
// 分担: 口（snd_*）は core1 で、MIDI の値を「段（Q8）」「Hz」「エンベロープの増分（Q16）」に直して命令にする（浮動小数点・表はここで。
// 表はフラッシュ）。core0 のタイマーの割り込み（tick）は命令を受けて、整数だけでエンベロープを進め、音量の段を audio_set_voice で切り替える。
// 待ち行列は core1 の書き手どうし（アプリとシーケンサーのタスク）をハードウェアのスピンロックで排他し、core0 の読み手とは
// 頭と尾の数だけでやり取りする（1 対 1）。
#include "audio/sndmgr.h"
#include "audio/sndenv.h"
#include "audio/audio.h"
#include "audio/sndmgr_layout.h"

#include <stddef.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/timer.h"

#ifndef __in_flash // 解析の道具（cppcheck）が pico-sdk の定義を広げないとき（timing.c と同じ）
#define __in_flash(group)
#endif
#include "audio/sndtabs.h"

// snd_tick_isr を M33 のアセンブラ（sndmgr_tick.S）で実装するか。2026-11-19、fix/audioasm。
// ファームのビルドは CMake が 1 にする。ホストの試し（scripts/host_audioasm）は 0 で C 版を動かす。
#ifndef SGNANO_AUDIO_ASM
#define SGNANO_AUDIO_ASM 0
#endif

#define Q_N 64u // 待ち行列（2 のべき乗）
#define TICK_ALARM                                                             \
    2u // timer0 のアラーム 2（SDK の既定のアラームの溜めはアラーム 3）
#define TICK_IRQ TIMER0_IRQ_2
#define TICK_PRIO 0x80 // core0: ライン 0・取得の DMA 0x40 より低い

enum {
    C_NOTE_ON = 1,
    C_NOTE_OFF,
    C_ATTEN,
    C_ATT_DEC,
    C_REL_SUS,
    C_WAVE,
    C_MODE,
    C_FREQ,
    C_ALL_OFF,
    C_ENABLE,
    C_MASTER,
    C_PAN,
    C_PCM
};

typedef struct {
    uint8_t op, ch, a, b;
    uint32_t x, y;
} cmd_t;

static cmd_t q[Q_N];
static volatile uint32_t q_head,
    q_tail; // 書き手が head を、読み手（core0）が tail を進める
static spin_lock_t *q_lock;

typedef snd_chan_t chan_t; // 並びは audio/sndmgr_layout.h（asm と共有）

// asm（sndmgr_tick.S）が読む番地。sndmgr_layout.h と実際の struct のずれを見張る。
_Static_assert(((offsetof(chan_t, env) + offsetof(snd_env_t, level)) ==
                SND_CH_ENV_LEVEL),
               "layout");
_Static_assert(((offsetof(chan_t, env) + offsetof(snd_env_t, att_inc)) ==
                SND_CH_ENV_ATT_INC),
               "layout");
_Static_assert(((offsetof(chan_t, env) + offsetof(snd_env_t, dec_unit)) ==
                SND_CH_ENV_DEC_UNIT),
               "layout");
_Static_assert(((offsetof(chan_t, env) + offsetof(snd_env_t, rel_unit)) ==
                SND_CH_ENV_REL_UNIT),
               "layout");
_Static_assert(((offsetof(chan_t, env) + offsetof(snd_env_t, sus_level)) ==
                SND_CH_ENV_SUS_LEVEL),
               "layout");
_Static_assert(((offsetof(chan_t, env) + offsetof(snd_env_t, phase)) ==
                SND_CH_ENV_PHASE),
               "layout");
_Static_assert((offsetof(chan_t, atten_q8) == SND_CH_ATTEN_Q8), "layout");
_Static_assert((offsetof(chan_t, pan_l) == SND_CH_PAN_L), "layout");
_Static_assert((offsetof(chan_t, pan_r) == SND_CH_PAN_R), "layout");
_Static_assert((offsetof(chan_t, mode) == SND_CH_MODE), "layout");
_Static_assert((offsetof(chan_t, wave) == SND_CH_WAVE), "layout");
_Static_assert((offsetof(chan_t, cur_wave) == SND_CH_CUR_WAVE), "layout");
_Static_assert((offsetof(chan_t, pan) == SND_CH_PAN), "layout");
_Static_assert((offsetof(chan_t, cur_pan) == SND_CH_CUR_PAN), "layout");
_Static_assert((offsetof(chan_t, cur_gain) == SND_CH_CUR_GAIN), "layout");
_Static_assert((sizeof(chan_t) == SND_CH_SIZE), "layout");
_Static_assert((TIMER0_BASE == SND_TIMER0_BASE), "layout");
_Static_assert((offsetof(timer_hw_t, alarm[2]) == SND_TIMER_ALARM2), "layout");
_Static_assert((offsetof(timer_hw_t, timerawl) == SND_TIMER_TIMERAWL),
               "layout");
_Static_assert((offsetof(timer_hw_t, intr) == SND_TIMER_INTR), "layout");

// asm（sndmgr_tick.S）から見える名前。C の静的変数のままだと別の .o から引けないので、
// この 5 つだけは外部リンケージにして snd_ を付ける（2026-11-19、fix/audioasm）。
chan_t snd_ch[AUDIO_MAX_VOICES];
static int8_t pcm_stage
    [AUDIO_MAX_VOICES]
    [AUDIO_PCM_SAMPLES]; // core1 が書き、tick が audio へ写す（2026-10-30）
int16_t snd_master_q8;
volatile bool snd_enabled;
static volatile uint32_t
    done_seq; // tick が処理し終えた命令の数（snd_close が待つ）
uint32_t snd_tick_next;
unsigned snd_n_ch;
volatile uint32_t snd_ticks, snd_switches, snd_queue_full;

// レベル→Q8 の表の先頭（asm の gain_now）。表そのものは sndtabs.h（SRAM）。
const int16_t *const snd_lvl_steps_q8 __attribute__((used)) = lvl_steps_q8;

// ---- core0: tick ----
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
__attribute__((
    noinline)) // 命令のさばきは cold。tick の本体へ展開しない（サイズ優先。2026-11-19）
static void __not_in_flash_func(snd_apply)(const cmd_t *c) {
    if ((c->op == C_ENABLE)) {
        snd_enabled = ((c->a != 0u));
        for (unsigned i = 0; (i < snd_n_ch); (i++)) {
            chan_t *s = (&snd_ch[i]);
            s->env.phase = SND_PH_IDLE;
            s->env.level = 0;
            s->cur_gain = -1;
            if (((s->mode == SND_MODE_WT) || (s->mode == SND_MODE_NOISE)))
                audio_set_voice(
                    i,
                    ((s->mode == SND_MODE_NOISE) ? AUDIO_WAVE_NOISE : s->wave),
                    0);
        }
        return;
    }
    if ((c->op == C_ALL_OFF)) {
        for (unsigned i = 0; (i < snd_n_ch); (i++))
            snd_env_gate_off((&snd_ch[i].env));
        return;
    }
    if ((c->op == C_MASTER)) {
        snd_master_q8 = (int16_t)c->x;
        return;
    }
    if ((c->ch >= snd_n_ch))
        return;
    chan_t *s = (&snd_ch[c->ch]);
    switch (c->op) {
    case C_NOTE_ON: {
        float hz;
        memcpy((&hz), (&c->x), 4);
        if ((hz > 0.0f))
            audio_set_freq(c->ch, hz);
        s->atten_q8 = (int16_t)c->y;
        snd_env_gate_on((&s->env));
        break;
    }
    case C_NOTE_OFF:
        snd_env_gate_off((&s->env));
        break;
    case C_ATTEN:
        s->atten_q8 = (int16_t)c->x;
        break;
    case C_ATT_DEC:
        s->env.att_inc = c->x;
        s->env.dec_unit = c->y;
        break;
    case C_REL_SUS:
        s->env.rel_unit = c->x;
        s->env.sus_level = c->y;
        break;
    case C_WAVE:
        s->wave = c->a;
        break;
    case C_MODE:
        s->mode = c->a;
        if ((s->mode == SND_MODE_STREAM)) {
            s->env.phase = SND_PH_IDLE;
            s->env.level = 0;
        }
        s->cur_gain = -1;
        break;
    case C_PAN:
        s->pan = c->a;
        s->pan_l = (int16_t)c->x;
        s->pan_r = (int16_t)c->y;
        break;
    case C_PCM:
        audio_set_pcm_data(c->ch, (const int8_t *)(uintptr_t)c->x, c->a);
        s->cur_gain = -1;
        break;
    case C_FREQ: {
        float hz;
        memcpy((&hz), (&c->x), 4);
        if ((hz > 0.0f))
            audio_set_freq(c->ch, hz);
        break;
    }
    default:
        break;
    }
}

// レベルと減衰から Q15 ゲインへ。音量段の間は audio_gain_q15() が補間する（2026-11-04）。
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
static inline int32_t __not_in_flash_func(gain_now)(const chan_t *s) {
    uint32_t l8 = ((s->env.level >> 16));
    if ((l8 > SND_LVL_MAX))
        l8 = SND_LVL_MAX; // 表は 256 段。異常値でも外を読まない（2026-11-19）
    if ((((!l8) || (s->atten_q8 <= -32768)) || (snd_master_q8 <= -32768)))
        return 0;
    const int32_t q8 =
        ((((int32_t)lvl_steps_q8[l8] + s->atten_q8) + snd_master_q8));
    return audio_gain_q15(q8);
}

// 待ち行列を 1 回に全部さばく（cold。ふだんは空）。asm 版の snd_tick_isr からも呼ぶ。
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
void __not_in_flash_func(snd_tick_drain)(void) {
    for (unsigned k = 0; ((k < Q_N) && (q_tail != q_head)); (k++)) {
        __dmb();
        snd_apply((&q[(q_tail & (Q_N - 1u))]));
        __dmb();
        q_tail++;
        done_seq++;
    }
}

#if SGNANO_AUDIO_ASM
// 実装は sndmgr_tick.S（.time_critical.snd_tick_isr）。C 版は下（ホストの試し用）。
void snd_tick_isr(void);
#else
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
static void __not_in_flash_func(snd_tick_isr)(void) {
    timer0_hw->intr = ((1u << TICK_ALARM));
    const uint32_t now = timer0_hw->timerawl;
    snd_tick_next += SND_TICK_US;
    if (((int32_t)(snd_tick_next - now) < 20))
        snd_tick_next = ((now + SND_TICK_US)); // 遅れたら追いかけない
    timer0_hw->alarm[TICK_ALARM] = snd_tick_next;
    snd_ticks++;
    audio_poll_fifo(); // 音声 PIO の FIFO 枯渇（切り分け用、2026-11-03）
    snd_tick_drain();  // 命令（1 回に全部）
    if (((!snd_enabled) || audio_stream_active()))
        return; // 旧 API（CD・ADC）は排他。ストリームの間は全ボイスに触らない
    for (unsigned i = 0; (i < snd_n_ch); (i++)) {
        chan_t *s = (&snd_ch[i]);
        if (audio_stream_active_voice(i))
            continue; // 新しい per-voice ストリーム中のボイスだけを飛ばす
        if ((((s->mode != SND_MODE_WT) && (s->mode != SND_MODE_NOISE)) &&
             (s->mode != SND_MODE_PCM)))
            continue;
        snd_env_step((&s->env));
        const int32_t g = gain_now(s);
        if ((s->mode == SND_MODE_PCM)) {
            if (((g != s->cur_gain) || (s->pan != s->cur_pan))) {
                const int32_t d = ((g - s->cur_gain));
                if ((((((s->cur_gain < 0) || (g == 0)) || (d >= 16)) ||
                      (d <= -16)) ||
                     (s->pan != s->cur_pan))) {
                    // 切り替えられなかったら（DMA の窓が取れない、2026-11-07）印を進めず、次の tick で頼み直す
                    if (audio_set_pcm_voice_gain(i, g, s->pan_l, s->pan_r)) {
                        s->cur_gain = g;
                        s->cur_pan = s->pan;
                        snd_switches++;
                    }
                }
            }
            continue;
        }
        const unsigned wave =
            (((s->mode == SND_MODE_NOISE) ? AUDIO_WAVE_NOISE : s->wave));
        if ((((g != s->cur_gain) || (wave != s->cur_wave)) ||
             (s->pan != s->cur_pan))) {
            const int32_t d = ((g - s->cur_gain));
            if (((((((s->cur_gain < 0) || (g == 0)) || (d >= 16)) ||
                   (d <= -16)) ||
                  (wave != s->cur_wave)) ||
                 (s->pan != s->cur_pan))) {
                const bool ok =
                    ((((s->pan_l == 32767) && (s->pan_r == 32767))
                          ? audio_set_voice_gain(i, wave, g) // 中央は速い方
                          : audio_set_voice_lr_gain(i, wave, g, s->pan_l,
                                                    s->pan_r)));
                if (ok) { // だめなら次の tick で頼み直す（2026-11-07）
                    s->cur_gain = g;
                    s->cur_wave = (uint8_t)wave;
                    s->cur_pan = s->pan;
                    snd_switches++;
                }
            }
        }
    }
}
#endif

#ifdef SGNANO_AUDIO_ASM_TEST
// ホスト/QEMU の比較試験だけが使う（scripts/host_audioasm）。C 版と asm 版の同じ入口。
void snd_test_tick(void) {
    snd_tick_isr();
}
// 命令の待ち行列へ直接積む。
void snd_test_queue_push(uint8_t op, uint8_t ch, uint8_t a, uint8_t b,
                         uint32_t x, uint32_t y) {
    cmd_t *c = (&q[(q_head & (Q_N - 1u))]);
    c->op = op;
    c->ch = ch;
    c->a = a;
    c->b = b;
    c->x = x;
    c->y = y;
    q_head++;
}
#endif

void sndmgr_init(void) {
    snd_n_ch = audio_voice_count();
    q_lock = spin_lock_init(spin_lock_claim_unused(true));
    for (unsigned i = 0; (i < AUDIO_MAX_VOICES); (i++)) {
        chan_t *s = (&snd_ch[i]);
        memset(s, 0, sizeof *s);
        s->mode = SND_MODE_WT;
        s->wave = AUDIO_WAVE_SQUARE;
        s->cur_gain = -1;
        s->pan = 64;
        s->pan_l = ((s->pan_r = 32767));
        s->cur_pan = 0xFFu;
        s->env.att_inc = snd_attack_inc(0);
        s->env.dec_unit = snd_decay_unit(64);
        s->env.rel_unit = snd_decay_unit(40);
        s->env.sus_level = snd_sustain_level(100);
    }
    timer_hardware_alarm_claim(timer0_hw, TICK_ALARM);
    irq_set_exclusive_handler(TICK_IRQ, snd_tick_isr);
    irq_set_priority(TICK_IRQ, TICK_PRIO);
    timer0_hw->inte |= ((1u << TICK_ALARM));
    irq_set_enabled(TICK_IRQ, true);
    snd_tick_next = ((timer0_hw->timerawl + SND_TICK_US));
    timer0_hw->alarm[TICK_ALARM] = snd_tick_next;
}

unsigned snd_port_count(void) {
    return snd_n_ch;
}

// ---- core1: 口 ----
static bool push(uint8_t op, unsigned ch, uint8_t a, uint8_t b, uint32_t x,
                 uint32_t y) {
    const uint32_t t0 = time_us_32();
    for (;;) {
        const uint32_t save = spin_lock_blocking(q_lock);
        if (((q_head - q_tail) < Q_N)) {
            cmd_t *c = (&q[(q_head & (Q_N - 1u))]);
            c->op = op;
            c->ch = (uint8_t)ch;
            c->a = a;
            c->b = b;
            c->x = x;
            c->y = y;
            __dmb();
            q_head++;
            spin_unlock(q_lock, save);
            return true;
        }
        spin_unlock(q_lock, save);
        if (((time_us_32() - t0) > 2000u)) {
            snd_queue_full++;
            return false;
        }
        tight_loop_contents();
    }
}

static inline bool ch_ok(unsigned ch) {
    return ((snd_enabled && (ch < snd_n_ch)));
}
static uint8_t vol_s[AUDIO_MAX_VOICES] = {100, 100, 100, 100, 100, 100},
               expr_s[AUDIO_MAX_VOICES] = {127, 127, 127, 127, 127, 127};
static uint8_t vel_s[AUDIO_MAX_VOICES] = {100, 100, 100, 100, 100, 100},
               note_s[AUDIO_MAX_VOICES] = {69, 69, 69, 69, 69, 69};
static int16_t bend_s[AUDIO_MAX_VOICES];
static uint8_t range_s[AUDIO_MAX_VOICES] = {2, 2, 2, 2, 2, 2};

static int32_t atten_of(unsigned ch) {
    const int32_t a = midi_steps_q8[vel_s[ch]], b = midi_steps_q8[vol_s[ch]],
                  c = midi_steps_q8[expr_s[ch]];
    if ((((a <= -32768) || (b <= -32768)) || (c <= -32768)))
        return -32768;
    const int32_t t = (((a + b) + c));
    return (((t < -32767) ? -32767 : t));
}
static float hz_of(unsigned ch) {
    int32_t cents =
        ((((int32_t)note_s[ch] * 100) +
          ((((int32_t)bend_s[ch] * (int32_t)range_s[ch]) * 100) / 8192)));
    if ((cents < 0))
        cents = 0;
    if ((cents > ((127 * 100) + 99)))
        cents = (((127 * 100) + 99));
    const unsigned n = (((unsigned)cents / 100u));
    float hz = ((note_hz[n] * cent_ratio[(cents % 100)]));
    return hz;
}
static uint32_t f2u(float f) {
    uint32_t u;
    memcpy((&u), (&f), 4);
    return u;
}

bool snd_is_open(void) {
    return snd_enabled;
}

void snd_open(void) {
    if (snd_enabled)
        return;
    for (unsigned i = 0; (i < AUDIO_MAX_VOICES); (i++)) {
        vol_s[i] = 100;
        expr_s[i] = 127;
        bend_s[i] = 0;
        range_s[i] = 2;
    }
    audio_mute_all(false);
    push(C_MASTER, 0, 0, 0, 0, 0);
    for (unsigned i = 0; (i < snd_n_ch); (i++)) {
        push(C_MODE, i, SND_MODE_WT, 0, 0, 0);
        push(C_PAN, i, 64, 0, 32767, 32767); // 中央（2026-10-30）
    }
    push(C_ENABLE, 0, 1, 0, 0, 0);
    for (uint32_t t = time_us_32();
         ((!snd_enabled) && ((time_us_32() - t) < 20000u));)
        tight_loop_contents();
}

void snd_close(void) {
    if ((!snd_enabled))
        return;
    push(C_ENABLE, 0, 0, 0, 0, 0);
    for (uint32_t t = time_us_32(); ((snd_enabled || (q_tail != q_head)) &&
                                     ((time_us_32() - t) < 20000u));)
        tight_loop_contents();
    audio_mute_all(true);
}

bool snd_set_mode(unsigned ch, unsigned mode) {
    if (((!ch_ok(ch)) || (mode > SND_MODE_NOISE)))
        return false;
    return push(C_MODE, ch, (uint8_t)mode, 0, 0, 0);
}
unsigned snd_mode(unsigned ch) {
    return (((ch < snd_n_ch) ? snd_ch[ch].mode : 0u));
}

bool snd_note_on(unsigned ch, unsigned note, unsigned velocity) {
    if (((!ch_ok(ch)) || (note > 127u)))
        return false;
    if ((velocity > 127u))
        velocity = 127u;
    if ((!velocity))
        return snd_note_off(ch);
    note_s[ch] = (uint8_t)note;
    vel_s[ch] = (uint8_t)velocity;
    return push(C_NOTE_ON, ch, 0, 0, f2u(hz_of(ch)), (uint32_t)atten_of(ch));
}
bool snd_note_off(unsigned ch) {
    return ((ch_ok(ch) && push(C_NOTE_OFF, ch, 0, 0, 0, 0)));
}
bool snd_volume(unsigned ch, unsigned v) {
    if ((!ch_ok(ch)))
        return false;
    vol_s[ch] = (uint8_t)((v > 127u) ? 127u : v);
    return push(C_ATTEN, ch, 0, 0, (uint32_t)atten_of(ch), 0);
}
bool snd_expression(unsigned ch, unsigned v) {
    if ((!ch_ok(ch)))
        return false;
    expr_s[ch] = (uint8_t)((v > 127u) ? 127u : v);
    return push(C_ATTEN, ch, 0, 0, (uint32_t)atten_of(ch), 0);
}
// パン（2026-10-30）: 中央は両方そのまま、端では反対側を 0 にする（バランス。全体の音量は中央で下げない）
static void pan_gains(unsigned pan, int16_t *l, int16_t *r) {
    if ((pan > 127u))
        pan = 127u;
    if ((pan < 64u)) {
        *l = 32767;
        *r = (int16_t)((pan * 32767u) / 64u);
    } else if ((pan > 64u)) {
        *l = (int16_t)(((127u - pan) * 32767u) / 63u);
        *r = 32767;
    } else {
        *l = (((*r) = 32767));
    }
}
bool snd_pan(unsigned ch, unsigned pan) {
    if ((!ch_ok(ch)))
        return false;
    int16_t l, r;
    pan_gains(pan, (&l), (&r));
    return push(C_PAN, ch, (uint8_t)((pan > 127u) ? 127u : pan), 0, (uint16_t)l,
                (uint16_t)r);
}
bool snd_pcm(unsigned ch, const int8_t *data, unsigned n) {
    if (((((!ch_ok(ch)) || (!data)) || (!n)) || (n > AUDIO_PCM_SAMPLES)))
        return false;
    memcpy(pcm_stage[ch], data, n);
    return push(C_PCM, ch, (uint8_t)n, 0, (uint32_t)(uintptr_t)pcm_stage[ch],
                0);
}
bool snd_adsr(unsigned ch, unsigned a, unsigned d, unsigned s, unsigned r) {
    if ((!ch_ok(ch)))
        return false;
    return (
        (push(C_ATT_DEC, ch, 0, 0, snd_attack_inc(a), snd_decay_unit(d)) &&
         push(C_REL_SUS, ch, 0, 0, snd_decay_unit(r), snd_sustain_level(s))));
}
bool snd_wave(unsigned ch, unsigned w) {
    return (((ch_ok(ch) && (w < AUDIO_WAVE_COUNT)) &&
             push(C_WAVE, ch, (uint8_t)w, 0, 0, 0)));
}
bool snd_bend(unsigned ch, int bend, unsigned range) {
    if ((!ch_ok(ch)))
        return false;
    if ((bend < -8192))
        bend = -8192;
    if ((bend > 8191))
        bend = 8191;
    bend_s[ch] = (int16_t)bend;
    range_s[ch] = (uint8_t)((range > 24u) ? 24u : range);
    return push(C_FREQ, ch, 0, 0, f2u(hz_of(ch)), 0);
}
bool snd_freq(unsigned ch, float hz) {
    return (((ch_ok(ch) && (hz > 0.0f)) && push(C_FREQ, ch, 0, 0, f2u(hz), 0)));
}
float snd_note_hz(unsigned note) {
    return (((note < 128u) ? note_hz[note] : 0.0f));
}
bool snd_all_off(void) {
    return ((snd_enabled && push(C_ALL_OFF, 0, 0, 0, 0, 0)));
}
bool snd_master(unsigned v) {
    if ((!snd_enabled))
        return false;
    const int32_t st = midi_steps_q8[((v > 127u) ? 127u : v)];
    return push(C_MASTER, 0, 0, 0, (uint32_t)((st < -32767) ? -32768 : st), 0);
}
unsigned snd_level(unsigned ch) {
    return (((ch < snd_n_ch) ? (snd_ch[ch].env.level >> 16) : 0u));
}
unsigned snd_phase(unsigned ch) {
    return (((ch < snd_n_ch) ? snd_ch[ch].env.phase : 0u));
}
