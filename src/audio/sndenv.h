// エンベロープの計算（2026-10-18、SPEC_sound.md）。発音マネージャ（sndmgr.c、core0）とホストの試し（scripts/host_sound/）で共有する。
//
// 形は SID（MOS 6581）に合わせる: アタックは直線で 0 -> 255、ディケイ・リリースは SID の「区切りごとに遅くなる」近似の指数カーブ
// （レベル 93・54・26・14・6 を下回るたびに 1 段の時間が 2・4・8・16・30 倍）、サステインはレベルの割合。時間の表も SID の値
// （アタック 2ms〜8s、ディケイ・リリース 6ms〜24s の 16 段）。ただし**各パラメタは MIDI の解像度（0〜127）**で受け取り、
// SID の 16 段の間を対数で補間する（0 = SID の 0 段、127 = SID の 15 段）。サステインも 0〜127（127 = 255）。
//
// レベルは Q16（0..255<<16）。1 回の更新（SND_TICK_US ごと）で、アタックは att_inc を足し、ディケイ・リリースは
// unit / 区切りの倍率 を引く。unit は「倍率 1 の区間で 1 回に下げる量」で、255 -> 0 を通して下りる時間が表の時間になるように決める
// （区切りの倍率をかけた長さの合計は 162x1 + 39x2 + 28x4 + 12x8 + 8x16 + 7x30 = 786 レベル分）。
#ifndef SGNANO_AUDIO_SNDENV_H
#define SGNANO_AUDIO_SNDENV_H

#include <stdint.h>

#define SND_TICK_US 500u // エンベロープの更新の間隔（2kHz）
#define SND_LEVEL_MAX (255u << 16)
#define SND_DECAY_UNITS                                                        \
    786u // ディケイ・リリースの 255 -> 0 を倍率 1 の長さに直した合計

// SID の時間の表（ms）: アタック 2, 8, 16, 24, 38, 56, 68, 80, 100, 250, 500, 800, 1000, 3000, 5000, 8000、
// ディケイ・リリース 6, 24, 48, 72, 114, 168, 204, 240, 300, 750, 1500, 2400, 3000, 9000, 15000, 24000

// SID のディケイ・リリースの区切り（レベルがこれ以下になると 1 段の時間が倍になる）
static inline uint32_t snd_decay_div(uint32_t level8) {
    if ((level8 > 93u))
        return 1u;
    if ((level8 > 54u))
        return 2u;
    if ((level8 > 26u))
        return 4u;
    if ((level8 > 14u))
        return 8u;
    if ((level8 > 6u))
        return 16u;
    return 30u;
}

// MIDI の値（0..127）ごとの時間（µs）。SID の 16 段の間を対数で補間した値を前もって計算した表（scripts/host_sound/gen_env.py の式。
// 0 = SID の 0 段、127 = SID の 15 段）。その場で浮動小数点・libm を使わないため
static const uint32_t snd_attack_us_tab[128] = {
    2000,    2356,    2775,    3269,    3850,    4535,    5342,    6292,
    7411,    8357,    9070,    9844,    10684,   11595,   12584,   13658,
    14823,   16051,   16839,   17665,   18531,   19440,   20394,   21394,
    22444,   23545,   24794,   26177,   27637,   29179,   30806,   32525,
    34339,   36254,   38233,   40025,   41900,   43864,   45919,   48071,
    50324,   52683,   55152,   56863,   58182,   59531,   60912,   62325,
    63771,   65250,   66764,   68262,   69585,   70933,   72308,   73709,
    75138,   76594,   78078,   79592,   81561,   83739,   85976,   88272,
    90629,   93050,   95534,   98086,   102928,  114692,  127801,  142408,
    158685,  176822,  197033,  219553,  244647,  266922,  289693,  314408,
    341231,  370342,  401936,  436227,  473442,  509338,  538412,  569146,
    601634,  635976,  672279,  710654,  751219,  794101,  818483,  840342,
    862784,  885825,  909482,  933771,  958708,  984311,  1053274, 1199207,
    1365359, 1554533, 1769917, 2015142, 2294344, 2612230, 2974160, 3173781,
    3371162, 3580818, 3803512, 4040057, 4291312, 4558193, 4841671, 5131221,
    5424121, 5733740, 6061034, 6407009, 6772734, 7159335, 7568004, 8000000,
};
static const uint32_t snd_decay_us_tab[128] = {
    6000,     7067,     8325,     9806,     11550,    13605,    16025,
    18876,    22234,    25071,    27210,    29531,    32051,    34785,
    37753,    40973,    44469,    48153,    50516,    52994,    55593,
    58320,    61181,    64183,    67331,    70634,    74383,    78532,
    82912,    87537,    92419,    97574,    103016,   108762,   114698,
    120074,   125701,   131591,   137758,   144214,   150973,   158048,
    165455,   170588,   174545,   178594,   182737,   186976,   191313,
    195751,   200292,   204785,   208754,   212799,   216923,   221128,
    225413,   229782,   234235,   238775,   244684,   251218,   257927,
    264815,   271888,   279149,   286603,   294257,   308784,   344077,
    383404,   427225,   476056,   530467,   591098,   658659,   733941,
    800765,   869080,   943223,   1023692,  1111025,  1205809,  1308680,
    1420326,  1528015,  1615237,  1707437,  1804901,  1907929,  2016837,
    2131962,  2253658,  2382302,  2455450,  2521025,  2588352,  2657476,
    2728446,  2801312,  2876124,  2952933,  3159821,  3597620,  4096078,
    4663598,  5309750,  6045426,  6883033,  7836691,  8922481,  9521344,
    10113486, 10742454, 11410537, 12120170, 12873935, 13674578, 14525013,
    15393663, 16272363, 17201221, 18183101, 19221028, 20318202, 21478004,
    22704011, 24000000,
};
static inline uint32_t snd_midi_to_us(const uint32_t *tab, uint32_t v) {
    return tab[((v > 127u) ? 127u : v)];
}

// アタックの 1 回の更新で足す量（Q16）
static inline uint32_t snd_attack_inc(uint32_t a_midi) {
    const uint32_t us = snd_midi_to_us(snd_attack_us_tab, a_midi);
    const uint64_t n = (((uint64_t)us / SND_TICK_US)); // 更新の回数
    return ((n ? (uint32_t)(SND_LEVEL_MAX / n) : SND_LEVEL_MAX));
}
// ディケイ・リリースの unit（Q16。倍率 1 の区間で 1 回に下げる量）
static inline uint32_t snd_decay_unit(uint32_t d_midi) {
    const uint32_t us = snd_midi_to_us(snd_decay_us_tab, d_midi);
    const uint64_t n = (((uint64_t)us / SND_TICK_US));
    const uint64_t u = ((n ? (((uint64_t)SND_DECAY_UNITS << 16) / n)
                           : ((uint64_t)SND_DECAY_UNITS << 16)));
    return (uint32_t)u;
}
static inline uint32_t snd_sustain_level(uint32_t s_midi) {
    if ((s_midi > 127u))
        s_midi = 127u;
    return ((((s_midi * 255u) / 127u) << 16));
}

enum {
    SND_PH_IDLE,
    SND_PH_ATTACK,
    SND_PH_DECAY,
    SND_PH_SUSTAIN,
    SND_PH_RELEASE
};

typedef struct {
    uint32_t level; // Q16
    uint32_t att_inc, dec_unit, rel_unit, sus_level;
    uint8_t phase;
} snd_env_t;

static inline void snd_env_gate_on(snd_env_t *e) {
    e->phase = SND_PH_ATTACK;
} // SID と同じく、いまのレベルから上げる
static inline void snd_env_gate_off(snd_env_t *e) {
    if ((e->phase != SND_PH_IDLE))
        e->phase = SND_PH_RELEASE;
}

// 1 回の更新
static inline void snd_env_step(snd_env_t *e) {
    switch (e->phase) {
    case SND_PH_ATTACK:
        if (((SND_LEVEL_MAX - e->level) <= e->att_inc)) {
            e->level = SND_LEVEL_MAX;
            e->phase = SND_PH_DECAY;
        } else
            e->level += e->att_inc;
        break;
    case SND_PH_DECAY: {
        if ((e->level <= e->sus_level)) {
            e->level = e->sus_level;
            e->phase = SND_PH_SUSTAIN;
            break;
        }
        const uint32_t d = ((e->dec_unit / snd_decay_div((e->level >> 16))));
        if (((e->level - e->sus_level) <= d)) {
            e->level = e->sus_level;
            e->phase = SND_PH_SUSTAIN;
        } else
            e->level -= d;
        break;
    }
    case SND_PH_RELEASE: {
        const uint32_t d = ((e->rel_unit / snd_decay_div((e->level >> 16))));
        if ((e->level <= d)) {
            e->level = 0;
            e->phase = SND_PH_IDLE;
        } else
            e->level -= d;
        break;
    }
    default:
        break; // サステインはそのまま、IDLE は 0
    }
}

#endif
