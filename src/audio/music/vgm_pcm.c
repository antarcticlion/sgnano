// VGM の PCM のチップ（2026-11-07、自前で書いた。ymfm に無いので）
//  - OKIM6258: 4 ビットの OKI ADPCM（Dialogic と同じ形）を 10/12 ビットへ。標本の速さ = クロック / 分周（1024・768・512・512）。
//    X68000 の VGM は DAC ストリーム（vgm_engine.c）がデータのレジスタへ 1 バイト（2 標本）ずつ送る。パンは bit1 = 左を消す・bit0 = 右を消す。
//    データは 8 バイトの FIFO を通す（libvgm / XM6 と同じ。2026-11-09: 直に latch を持つと X68000 の曲が歪んだ）
//  - SegaPCM: 16 チャンネルの 8 ビット符号なし PCM。標本の速さ = クロック / 128。チャンネルごとに 8 バイトの窓（音量 左右・ループの番地・
//    終わりの番地の上位・速さ）と 0x80 から先の窓（今の番地・止める / ループしない / バンクの印）。ROM は VGM のデータブロック（型 0x80）
// 状態はつなぎ口（vgm_mem_t）から取る（ファームで組んでも SRAM の .bss を食わない）
#include "vgm_chips.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

// ---------------- OKIM6258 ----------------
static const int8_t oki_index_shift[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
typedef struct {
    int16_t diff[49 * 16];
    bool playing;
    uint32_t clock, rate;
    uint8_t div, pan, clk_byte[4];
    uint8_t data_in, nibble_shift;
    uint8_t data_buf[16], data_in_last, data_buf_pos, data_empty;
    int32_t signal, step;
    uint32_t acc; // 本来の標本の位相（44.1kHz の 1 標本ごとに rate を足す）
    int16_t
        out_mask; // 10 ビットの DAC なら下 2 ビットを落とす（VGM 0x94 の bit3。符号付きで使う）
    int32_t out; // いまの標本（16 ビットに広げたもの）
} oki_t;
static oki_t *oki;

static void oki_update_rate(void) {
    static const uint16_t dv[4] = {1024, 768, 512, 512};
    oki->rate = ((oki->clock / dv[(oki->div & 3u)]));
}

bool vgm_oki_open(uint32_t clock, uint8_t flags) {
    if (((!oki) && (!(oki = vgm_alloc(sizeof *oki)))))
        return false;
    memset(oki, 0, sizeof *oki);
    for (int st = 0; (st < 49);
         (st++)) { // 差の表（MAME の okim6258 / Dialogic と同じ計算）
        const int stepval = (int)floor((16.0 * pow((11.0 / 10.0), (double)st)));
        for (int n = 0; (n < 16); (n++)) {
            int d = ((stepval / 8));
            if ((n & 1))
                d += ((stepval / 4));
            if ((n & 2))
                d += ((stepval / 2));
            if ((n & 4))
                d += stepval;
            oki->diff[((st * 16) + n)] = (int16_t)((n & 8) ? (-d) : d);
        }
    }
    oki->clock = ((clock & 0x3FFFFFFFu));
    oki->div = ((flags & 3u));
    oki->out_mask =
        (((flags & 8u)
              ? (int16_t)0xFFFF
              : (int16_t)0xFFFC)); // bit3 = 12 ビット出力（既定は 10 ビット）
    oki->signal = -2;
    oki->data_empty = 0xFF;
    oki_update_rate();
    return true;
}

void vgm_oki_write(uint8_t reg, uint8_t data) {
    if ((!oki))
        return;
    switch (reg) {
    case 0x00: // 命令: bit0 = 止める、bit1 = 鳴らす、bit2 = 録る（使わない）
        if ((data & 1u)) {
            oki->playing = false;
            break;
        }
        if ((data & 2u)) {
            if ((!oki->playing)) { // libvgm と同じ: 鳴らし始めの 1 バイトも FIFO に入れる
                oki->playing = true;
                oki->signal = -2;
                oki->step = 0;
                oki->nibble_shift = 0;
                oki->data_buf[0] = data;
                oki->data_buf_pos = 0x01;
                oki->data_empty = 0;
            }
            oki->step = 0;
            oki->nibble_shift = 0;
        } else
            oki->playing = false;
        break;
    case 0x01: { // データ（下の 4 ビットから）: 8 バイトの FIFO へ
        if ((oki->data_empty >= 0x04u))
            oki->data_buf_pos = 0x00;
        oki->data_in_last = data;
        oki->data_buf[(oki->data_buf_pos & 0x0Fu)] = data;
        oki->data_buf_pos = (uint8_t)((oki->data_buf_pos + 1u) & 0xF7u);
        if (((oki->data_buf_pos >> 4) == (oki->data_buf_pos & 0x0Fu)))
            oki->data_buf_pos = (uint8_t)((oki->data_buf_pos & 0xF0u) |
                                          ((oki->data_buf_pos - 1u) & 0x07u));
        oki->data_empty = 0;
        break;
    }
    case 0x02:
        oki->pan = data;
        break;
    case 0x08:
    case 0x09:
    case 0x0A:
    case 0x0B: // クロックの書き換え（VGM の拡張）。0x0B で揃う
        oki->clk_byte[(reg & 3u)] = data;
        if ((reg == 0x0B)) {
            oki->clock = (((((uint32_t)oki->clk_byte[0] |
                             ((uint32_t)oki->clk_byte[1] << 8)) |
                            ((uint32_t)oki->clk_byte[2] << 16)) |
                           ((uint32_t)oki->clk_byte[3] << 24)));
            oki_update_rate();
        }
        break;
    case 0x0C:
        oki->div = ((data & 3u));
        oki_update_rate();
        break;
    default:
        break;
    }
}

static void oki_step(void) {
    if ((!oki->playing)) {
        oki->out = 0;
        return;
    }
    if ((!oki->nibble_shift)) { // 1 バイト目: FIFO から取る
        if ((!oki->data_empty)) {
            oki->data_in = oki->data_buf[(oki->data_buf_pos >> 4)];
            oki->data_buf_pos = (uint8_t)((oki->data_buf_pos + 0x10u) & 0x7Fu);
            if (((oki->data_buf_pos >> 4) == (oki->data_buf_pos & 0x0Fu)))
                oki->data_empty++;
        } else if ((oki->data_empty < 0x80u))
            oki->data_empty++;
    }
    const unsigned nib = (((oki->data_in >> oki->nibble_shift) & 0xFu));
    if ((oki->data_empty < 0x02u)) {
        // 1 次のフィルタ（libvgm / XM6 と同じ）。足し込むだけだとすぐ ±2048 に張り付いて歪む
        const int32_t d = oki->diff[((oki->step * 16) + (int)nib)];
        oki->signal = ((((d * 256) + (oki->signal * 245)) >> 8));
        if ((oki->signal > 2047))
            oki->signal = 2047;
        if ((oki->signal < -2048))
            oki->signal = -2048;
        oki->step += oki_index_shift[(nib & 7u)];
        if ((oki->step < 0))
            oki->step = 0;
        if ((oki->step > 48))
            oki->step = 48;
    } else if ((oki->data_empty & 1u))
        oki->signal = (((oki->signal * 15) / 16));
    oki->nibble_shift ^= 4u;
    oki->out = (((oki->signal & oki->out_mask) * 16));
}

void vgm_oki_frame(int32_t *l, int32_t *r) {
    if ((!oki))
        return;
    oki->acc += oki->rate;
    while ((oki->acc >= VGM_RATE)) {
        oki->acc -= VGM_RATE;
        oki_step();
    }
    if ((!(oki->pan & 2u)))
        *l +=
            oki->out; // 0xB7 のパン: bit1 = 左を消す、bit0 = 右を消す（libvgm と同じ）
    if ((!(oki->pan & 1u)))
        *r += oki->out;
}

// ---------------- SegaPCM ----------------
typedef struct {
    uint8_t ram[0x800];
    uint8_t low[16];
    uint8_t *rom;
    uint32_t rom_size;
    bool
        rom_owned; // rom が vgm_alloc のものか（false = VGM のデータブロックを直接指す）
    unsigned bankshift, bankmask;
    uint64_t step, phase; // 本来の速さ -> 44.1kHz（Q32）
    int32_t prev_l, prev_r, cur_l, cur_r;
} spcm_t;
static spcm_t *sp;

bool vgm_spcm_open(uint32_t clock, uint32_t intf_reg) {
    if (((!sp) && (!(sp = vgm_alloc(sizeof *sp)))))
        return false;
    memset(sp, 0, sizeof *sp);
    memset(sp->ram, 0xFF, sizeof sp->ram);
    if ((!intf_reg))
        intf_reg = 0x00F0000Du; // 既定（MAME の BANK_512 相当）
    sp->bankshift = ((intf_reg & 0xFu));
    sp->bankmask = ((0x70u | ((intf_reg >> 16) & 0xFCu)));
    const uint32_t rate = (((clock & 0x3FFFFFFFu) / 128u));
    sp->step = ((((uint64_t)rate << 32) / VGM_RATE));
    return true;
}

// 直接指している ROM を、後から部分ブロックで書き換えるときだけ所有のバッファへ移す
static bool spcm_own_rom(void) {
    if (sp->rom_owned)
        return true;
    uint8_t *p = vgm_alloc(sp->rom_size);
    if ((!p))
        return false;
    if (sp->rom)
        memcpy(p, sp->rom, sp->rom_size);
    else
        memset(p, 0x80, sp->rom_size);
    sp->rom = p;
    sp->rom_owned = true;
    return true;
}

void vgm_spcm_rom(uint32_t rom_size, uint32_t start, const uint8_t *data,
                  uint32_t len) {
    if ((((!sp) || (!rom_size)) || (rom_size > 0x400000u)))
        return;
    if (((start == 0u) && (len >= rom_size))) {
        // 1 つのブロックに ROM 全体が入っているなら、VGM のデータブロックをそのまま読む。
        // 別に rom_size バイトをコピーすると、Ruby の jumps のように mruby のヒープが大きい
        // アプリで PSRAM が足りず、SegaPCM だけ無音になる（2026-11-12）。
        if ((sp->rom && sp->rom_owned))
            vgm_free(sp->rom);
        sp->rom = (uint8_t *)(uintptr_t)data;
        sp->rom_size = rom_size;
        sp->rom_owned = false;
        return;
    }
    if (((!sp->rom) || (sp->rom_size < rom_size))) {
        if ((sp->rom && sp->rom_owned))
            vgm_free(sp->rom);
        sp->rom = vgm_alloc(rom_size);
        if ((!sp->rom)) {
            sp->rom_size = 0;
            sp->rom_owned = false;
            printf("[music] SegaPCM ROM %lu B: no memory\n",
                   (unsigned long)rom_size);
            return;
        }
        memset(sp->rom, 0x80, rom_size);
        sp->rom_size = rom_size;
        sp->rom_owned = true;
    } else if (((!sp->rom_owned) && (!spcm_own_rom()))) {
        sp->rom_size = 0;
        printf("[music] SegaPCM ROM %lu B: no memory (partial block)\n",
               (unsigned long)rom_size);
        return;
    }
    if ((start >= sp->rom_size))
        return;
    if ((len > (sp->rom_size - start)))
        len = ((sp->rom_size - start));
    memcpy((sp->rom + start), data, len);
}

void vgm_spcm_write(uint16_t addr, uint8_t data) {
    if (sp)
        sp->ram[(addr & 0x7FFu)] = data;
}

static void spcm_sample(int32_t *ol, int32_t *orr) {
    int32_t l = 0, r = 0;
    for (unsigned ch = 0; (ch < 16u); (ch++)) {
        uint8_t *regs = ((sp->ram + (8u * ch)));
        if ((regs[0x86] & 1u))
            continue; // 止めている
        const uint32_t offset =
            (((uint32_t)(regs[0x86] & sp->bankmask) << sp->bankshift));
        uint32_t addr =
            (((((uint32_t)regs[0x85] << 16) | ((uint32_t)regs[0x84] << 8)) |
              sp->low[ch]));
        const uint32_t loop =
            ((((uint32_t)regs[0x05] << 16) | ((uint32_t)regs[0x04] << 8)));
        const uint8_t end = (uint8_t)(regs[6] + 1u);
        if (((addr >> 16) == end)) {
            if ((regs[0x86] & 2u)) {
                regs[0x86] |= 1u;
                continue;
            } // ループしない: 止める
            addr = loop;
        }
        int32_t v = 0;
        if (sp->rom_size) {
            uint32_t o = ((offset + (addr >> 8)));
            if ((o >= sp->rom_size))
                o &= ((sp->rom_size -
                       1u)); // ROM は 2 のべき乗の大きさ（鏡写し）
            v = (((o < sp->rom_size) ? ((int32_t)sp->rom[o] - 0x80) : 0));
        }
        l += ((v * (regs[2] & 0x7F)));
        r += ((v * (regs[3] & 0x7F)));
        addr = (((addr + regs[7]) & 0xFFFFFFu));
        regs[0x84] = (uint8_t)(addr >> 8);
        regs[0x85] = (uint8_t)(addr >> 16);
        sp->low[ch] = (uint8_t)addr;
    }
    *ol = l;
    *orr = r; // 大きさはエンジンの倍率（G_SPCM）で合わせる
}

void vgm_spcm_render(int32_t *mix, unsigned frames) {
    if ((!sp))
        return;
    for (unsigned i = 0; (i < frames); (i++)) {
        sp->phase += sp->step;
        while ((sp->phase >= (1ull << 32))) {
            sp->phase -= ((1ull << 32));
            sp->prev_l = sp->cur_l;
            sp->prev_r = sp->cur_r;
            spcm_sample((&sp->cur_l), (&sp->cur_r));
        }
        const int32_t f = (int32_t)(sp->phase >> 16);
        mix[(i * 2u)] +=
            ((sp->prev_l +
              (int32_t)(((int64_t)(sp->cur_l - sp->prev_l) * f) >> 16)));
        mix[((i * 2u) + 1u)] +=
            ((sp->prev_r +
              (int32_t)(((int64_t)(sp->cur_r - sp->prev_r) * f) >> 16)));
    }
}

// ---------------- SN76489 ----------------
// 3 声の矩形波 + ノイズ。VGM の 0x50（1 個目）・0x30（2 個目）・0x4F（Game Gear のステレオ）。
// 音程 = clock / (32 x period)、ノイズはチャンネル 3 の period で LFSR を進める（MAME の sn76496 と同じ形）
typedef struct {
    uint32_t clock;
    uint16_t period[4];
    uint8_t vol[4];
    uint8_t latch, noise_reg, flags;
    uint16_t feedback, lfsr;
    uint8_t width;
    uint8_t square[4];
    uint64_t phase[4], noise_phase;
    uint8_t stereo_l, stereo_r;
} sn_t;
static sn_t *sn[2];
#define SN_PCT_DEFAULT                                                         \
    50 // Music.cfg の sn76489=（Sonic の実曲で DCSG が約 3.5 倍大きかった）
static uint32_t sn_gain = ((((uint32_t)SN_PCT_DEFAULT * 65536u) /
                            100u)); // 16.16 の倍率（100% = 65536）

static uint32_t sn_period(const sn_t *s, unsigned ch) {
    const uint32_t p = ((s->period[ch] & 0x3FFu));
    return ((p ? p : 0x400u));
}

bool vgm_sn_open(unsigned i, uint32_t clock, uint16_t feedback, uint8_t width,
                 uint8_t flags) {
    if ((i >= 2u))
        return false;
    if (((!sn[i]) && (!(sn[i] = vgm_alloc(sizeof *sn[i])))))
        return false;
    sn_t *s = sn[i];
    memset(s, 0, sizeof *s);
    s->clock = clock;
    s->feedback = ((feedback ? feedback : 0x0009u));
    s->width = ((((width == 15u) || (width == 16u)) ? width : 16u));
    s->flags = flags;
    s->lfsr = 1u;
    s->stereo_l = ((s->stereo_r = 0x0Fu));
    for (unsigned c = 0; (c < 4u); (c++)) {
        s->vol[c] = 0x0Fu;
        s->square[c] = 0;
    }
    return true;
}
void vgm_sn_write(unsigned i, uint8_t data) {
    if (((i >= 2u) || (!sn[i])))
        return;
    sn_t *s = sn[i];
    if ((data & 0x80u)) {
        const unsigned reg = (((data >> 4) & 7u));
        s->latch = (uint8_t)reg;
        if ((reg & 1u))
            s->vol[(reg >> 1)] = ((data & 0x0Fu));
        else if (((reg >> 1) == 3u))
            s->noise_reg = ((data & 0x07u));
        else
            s->period[(reg >> 1)] =
                (uint16_t)((s->period[(reg >> 1)] & 0x3F0u) | (data & 0x0Fu));
    } else {
        const unsigned reg = s->latch;
        if ((reg & 1u))
            s->vol[(reg >> 1)] = ((data & 0x0Fu));
        else if (((reg >> 1) == 3u))
            s->noise_reg = ((data & 0x07u));
        else
            s->period[(reg >> 1)] =
                (uint16_t)((s->period[(reg >> 1)] & 0x00Fu) |
                           ((data & 0x3Fu) << 4));
    }
}
void vgm_sn_stereo(unsigned i, uint8_t mask) {
    if (((i >= 2u) || (!sn[i])))
        return;
    sn[i]->stereo_l = ((mask & 0x0Fu));
    sn[i]->stereo_r = (((mask >> 4) & 0x0Fu));
}
static int32_t sn_tone(sn_t *s, unsigned ch) {
    const uint32_t p = sn_period(s, ch);
    // 音程 = clock/(32 p)。矩形波は 1 周期に 2 回切り替わるので、位相は 2 倍で進める
    const uint64_t step =
        ((((uint64_t)s->clock << 32) / ((16ull * p) * VGM_RATE)));
    s->phase[ch] += step;
    while ((s->phase[ch] >= (1ull << 32))) {
        s->phase[ch] -= ((1ull << 32));
        s->square[ch] ^= 1u;
    }
    const int32_t amp = (((15 - s->vol[ch]) * 0x100));
    return ((s->square[ch] ? amp : (-amp)));
}
static int32_t sn_noise(sn_t *s) {
    const uint32_t p = sn_period(s, 3);
    const uint32_t div = ((1u << (s->noise_reg & 3u)));
    const uint64_t step =
        ((((uint64_t)s->clock << 32) / (((16ull * p) * div) * VGM_RATE)));
    s->noise_phase += step;
    while ((s->noise_phase >= (1ull << 32))) {
        s->noise_phase -= ((1ull << 32));
        if ((s->noise_reg & 4u)) { // 白色雑音
            bool fb = ((__builtin_parity((s->lfsr & s->feedback)) != 0));
            if ((s->flags & 0x10u))
                fb = (!fb); // XNOR（NCR8496）
            s->lfsr =
                (uint16_t)((s->lfsr >> 1) | ((uint16_t)fb << (s->width - 1u)));
            s->square[3] = (uint8_t)(s->lfsr & 1u);
        } else
            s->square[3] ^= 1u; // 周期的な雑音
    }
    const int32_t amp = (((15 - s->vol[3]) * 0x100));
    return ((s->square[3] ? amp : (-amp)));
}
void vgm_sn_set_pct(unsigned pct) {
    if ((pct > 200u))
        pct = 200u;
    sn_gain = ((((uint32_t)pct * 65536u) / 100u));
}
unsigned vgm_sn_pct(void) {
    return ((((sn_gain * 100u) + 32768u) >> 16));
}
void vgm_sn_render(unsigned i, int32_t *mix, unsigned frames) {
    if (((i >= 2u) || (!sn[i])))
        return;
    sn_t *s = sn[i];
    for (unsigned n = 0; (n < frames); (n++)) {
        int32_t l = 0, r = 0;
        for (unsigned ch = 0; (ch < 3u); (ch++)) {
            const int32_t v = sn_tone(s, ch);
            if ((s->stereo_l & (1u << ch)))
                l += v;
            if ((s->stereo_r & (1u << ch)))
                r += v;
        }
        const int32_t v = sn_noise(s);
        if ((s->stereo_l & 8u))
            l += v;
        if ((s->stereo_r & 8u))
            r += v;
        l = ((((int32_t)((int64_t)l * sn_gain)) >>
              16)); // 4 声の和は ±15360、200% でも int32 に収まる
        r = ((((int32_t)((int64_t)r * sn_gain)) >> 16));
        mix[(n * 2u)] += l;
        mix[((n * 2u) + 1u)] += r;
    }
}

// ---------------- NES APU ----------------
// 2A03 のパルス 2・三角・ノイズ・DMC。VGM の 0xB4（0x00-0x1F = 0x4000-0x401F、0x40-0x7F = 0x4040-0x407F）。
// 長さ・包絡線は 240Hz のフレームで進める。スイープは省略（音程の滑りだけが欠ける）
typedef struct {
    uint32_t clock;
    struct {
        uint16_t timer;
        uint64_t phase;
        uint8_t duty, vol, env, div, length, halt, cvol, enabled;
    } p[2];
    struct {
        uint16_t timer;
        uint64_t phase;
        uint8_t linear, length, control, enabled;
    } tri;
    struct {
        uint16_t period;
        uint16_t lfsr;
        uint64_t phase;
        uint8_t vol, length, halt, cvol, enabled, mode;
    } noise;
    struct {
        uint8_t enabled, loop, rate, level, bits, shift, bufcnt;
        uint16_t start_addr, cur_addr, length;
        uint64_t phase;
    } dmc;
    uint8_t ram[0x8000]; // 0xC000-0xFFFF（& 0x7FFF）と 0x0000-0x7FFF
    uint32_t frame_phase;
} nes_t;
static nes_t *nes;

static const uint8_t nes_len_table[32] = {
    10, 254, 20, 2,  40, 4,  80, 6,  160, 8,  60, 10, 14, 12, 26, 14,
    12, 16,  24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30};
static const uint8_t nes_duty[4][8] = {{0, 1, 0, 0, 0, 0, 0, 0},
                                       {0, 1, 1, 0, 0, 0, 0, 0},
                                       {0, 1, 1, 1, 1, 0, 0, 0},
                                       {1, 1, 1, 1, 1, 0, 0, 0}};
static const uint16_t nes_noise_period[16] = {
    4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068};
static const uint16_t nes_dmc_rate[16] = {428, 380, 340, 320, 286, 254,
                                          226, 214, 190, 160, 142, 128,
                                          106, 84,  72,  54};

bool vgm_nes_open(uint32_t clock) {
    if (((!nes) && (!(nes = vgm_alloc(sizeof *nes)))))
        return false;
    memset(nes, 0, sizeof *nes);
    nes->clock = clock;
    nes->noise.lfsr = 1u;
    return true;
}
void vgm_nes_write(uint8_t reg, uint8_t data) {
    if ((!nes))
        return;
    reg &= 0x7Fu;
    nes_t *s = nes;
    switch (reg) {
    case 0x00:
    case 0x04: {
        const unsigned ch = ((reg >> 2));
        s->p[ch].duty = (((data >> 6) & 3u));
        s->p[ch].halt = (((data >> 5) & 1u));
        s->p[ch].cvol = (((data >> 4) & 1u));
        s->p[ch].vol = ((data & 0x0Fu));
        if ((!s->p[ch].cvol)) {
            s->p[ch].env = 15;
            s->p[ch].div = s->p[ch].vol;
        }
        break;
    }
    case 0x01:
    case 0x05:
        break; // スイープ（省略）
    case 0x02:
    case 0x06: {
        const unsigned ch = ((reg >> 2));
        s->p[ch].timer = (uint16_t)((s->p[ch].timer & 0x700u) | data);
        break;
    }
    case 0x03:
    case 0x07: {
        const unsigned ch = ((reg >> 2));
        s->p[ch].timer =
            (uint16_t)((s->p[ch].timer & 0x0FFu) | ((data & 7u) << 8));
        s->p[ch].length = nes_len_table[(data >> 3)];
        s->p[ch].enabled = 1u;
        if ((!s->p[ch].cvol)) {
            s->p[ch].env = 15;
            s->p[ch].div = s->p[ch].vol;
        }
        break;
    }
    case 0x08:
        s->tri.linear = ((data & 0x7Fu));
        s->tri.control = ((data >> 7));
        break;
    case 0x0A:
        s->tri.timer = (uint16_t)((s->tri.timer & 0x700u) | data);
        break;
    case 0x0B:
        s->tri.timer = (uint16_t)((s->tri.timer & 0x0FFu) | ((data & 7u) << 8));
        s->tri.length = nes_len_table[(data >> 3)];
        s->tri.enabled = 1u;
        break;
    case 0x0C:
        s->noise.halt = (((data >> 5) & 1u));
        s->noise.cvol = (((data >> 4) & 1u));
        s->noise.vol = ((data & 0x0Fu));
        break;
    case 0x0E:
        s->noise.period = ((data & 0x0Fu));
        s->noise.mode = ((data >> 7));
        break;
    case 0x0F:
        s->noise.length = nes_len_table[(data >> 3)];
        s->noise.enabled = 1u;
        break;
    case 0x10:
        s->dmc.rate = ((data & 0x0Fu));
        s->dmc.loop = (((data >> 6) & 1u));
        break;
    case 0x11:
        s->dmc.level = ((data & 0x7Fu));
        break;
    case 0x12:
        s->dmc.start_addr =
            ((s->dmc.cur_addr = (uint16_t)(0xC000u + ((uint16_t)data * 64u))));
        break;
    case 0x13:
        s->dmc.length = (uint16_t)(((uint16_t)data * 16u) + 1u);
        break;
    case 0x15:
        s->p[0].enabled = ((data & 1u));
        s->p[1].enabled = (((data >> 1) & 1u));
        s->tri.enabled = (((data >> 2) & 1u));
        s->noise.enabled = (((data >> 3) & 1u));
        s->dmc.enabled = (((data >> 4) & 1u));
        if (s->dmc.enabled) {
            s->dmc.bits = 0;
            s->dmc.bufcnt = 0;
        }
        break;
    default:
        break;
    }
}
void vgm_nes_dpcm(const uint8_t *data, uint32_t len) {
    if (((!nes) || (!data)))
        return;
    const uint32_t base = ((0xC000u & 0x7FFFu)); // DMC の標本は 0xC000 から
    if ((len > (sizeof nes->ram - base)))
        len = ((sizeof nes->ram - base));
    memcpy((nes->ram + base), data, len);
}
void vgm_nes_ram(uint32_t addr, const uint8_t *data, uint32_t len) {
    if (((!nes) || (!data)))
        return;
    for (uint32_t i = 0; (i < len); (i++))
        nes->ram[((addr + i) & 0x7FFFu)] = data[i];
}
static void nes_frame(void) {
    nes_t *s = nes;
    for (unsigned ch = 0; (ch < 2u); (ch++)) {
        if ((s->p[ch].length && (!s->p[ch].halt)))
            s->p[ch].length--;
        if ((!s->p[ch].cvol)) {
            if (s->p[ch].div)
                s->p[ch].div--;
            else {
                s->p[ch].div = s->p[ch].vol;
                if (s->p[ch].env)
                    s->p[ch].env--;
            }
        }
    }
    if (s->tri.length)
        s->tri.length--;
    if ((s->noise.length && (!s->noise.halt)))
        s->noise.length--;
}
static int32_t nes_pulse(nes_t *s, unsigned ch) {
    if (((!s->p[ch].enabled) || (!s->p[ch].length)))
        return 0;
    const uint32_t f = ((s->clock / (16u * ((uint32_t)s->p[ch].timer + 1u))));
    s->p[ch].phase += ((((uint64_t)(f * 8u) << 32) / VGM_RATE));
    const unsigned idx = (unsigned)((s->p[ch].phase >> 32) & 7u);
    const uint8_t vol = ((s->p[ch].cvol ? s->p[ch].vol : s->p[ch].env));
    const int32_t amp = (((int32_t)vol * 0x180));
    return ((nes_duty[s->p[ch].duty][idx] ? amp : (-amp)));
}
static int32_t nes_triangle(nes_t *s) {
    if (((!s->tri.enabled) || (!s->tri.length)))
        return 0;
    const uint32_t f = ((s->clock / (32u * ((uint32_t)s->tri.timer + 1u))));
    s->tri.phase += ((((uint64_t)(f * 32u) << 32) / VGM_RATE));
    const unsigned idx = (unsigned)((s->tri.phase >> 32) & 31u);
    const unsigned v = (((idx < 16u) ? idx : (31u - idx)));
    return ((((int32_t)v - 8) * 0x200));
}
static int32_t nes_noise(nes_t *s) {
    if (((!s->noise.enabled) || (!s->noise.length)))
        return 0;
    const uint32_t f =
        ((s->clock / nes_noise_period[(s->noise.period & 0xFu)]));
    s->noise.phase += ((((uint64_t)f << 32) / VGM_RATE));
    while ((s->noise.phase >= (1ull << 32))) {
        s->noise.phase -= ((1ull << 32));
        const uint16_t bit =
            (uint16_t)((s->noise.lfsr ^
                        (s->noise.lfsr >> (s->noise.mode ? 6 : 1))) &
                       1u);
        s->noise.lfsr = (uint16_t)((s->noise.lfsr >> 1) | (bit << 14));
    }
    const int32_t amp = (((int32_t)s->noise.vol * 0x180));
    return (((s->noise.lfsr & 1u) ? amp : (-amp)));
}
static int32_t nes_dmc(nes_t *s) {
    if ((!s->dmc.enabled))
        return 0;
    const uint32_t f = ((s->clock / nes_dmc_rate[(s->dmc.rate & 0xFu)]));
    s->dmc.phase += ((((uint64_t)f << 32) / VGM_RATE));
    while ((s->dmc.phase >= (1ull << 32))) {
        s->dmc.phase -= ((1ull << 32));
        if ((!s->dmc.bufcnt)) {
            if ((!s->dmc.length)) {
                if ((!s->dmc.loop)) {
                    s->dmc.enabled = 0;
                    break;
                }
                s->dmc.cur_addr = s->dmc.start_addr;
                s->dmc.length = 1u;
            } else
                s->dmc.length--;
            s->dmc.shift = s->ram[((s->dmc.cur_addr++) & 0x7FFFu)];
            s->dmc.bufcnt = 8;
        }
        const bool bit = (((s->dmc.shift & 1u) != 0));
        s->dmc.shift >>= 1;
        s->dmc.bufcnt--;
        if (bit) {
            if ((s->dmc.level < 127u))
                s->dmc.level++;
        } else if (s->dmc.level)
            s->dmc.level--;
    }
    return ((((int32_t)s->dmc.level - 64) * 0x100));
}
void vgm_nes_render(int32_t *mix, unsigned frames) {
    if ((!nes))
        return;
    nes_t *s = nes;
    for (unsigned n = 0; (n < frames); (n++)) {
        s->frame_phase += 240u;
        if ((s->frame_phase >= VGM_RATE)) {
            s->frame_phase -= VGM_RATE;
            nes_frame();
        }
        const int32_t v =
            (((((nes_pulse(s, 0) + nes_pulse(s, 1)) + nes_triangle(s)) +
               nes_noise(s)) +
              nes_dmc(s)));
        mix[(n * 2u)] += v;
        mix[((n * 2u) + 1u)] += v;
    }
}

// ---------------- MSM5205 ----------------
// OKI の 4 ビット ADPCM。libvgm の msm5205.c（BSD-3-Clause、Aaron Giles / eito / cam900 / Valley Bell / Mao）を
// 参考にした。ライセンスの文は third_party/libvgm/LICENSE、表示は scripts/make_license_sw.py。
typedef struct {
    int16_t diff[49 * 16];
    uint32_t clock, rate, acc;
    uint8_t prescaler, bits, nibble, reset, vclk;
    int32_t signal, step, out;
    uint8_t fifo[128], head, tail;
} msm_t;
static msm_t *msm;

static void msm_tables(msm_t *m) {
    for (int st = 0; (st < 49); (st++)) {
        const int stepval = (int)floor((16.0 * pow((11.0 / 10.0), (double)st)));
        for (int n = 0; (n < 16); (n++)) {
            int d = ((stepval / 8));
            if ((n & 1))
                d += ((stepval / 4));
            if ((n & 2))
                d += ((stepval / 2));
            if ((n & 4))
                d += stepval;
            m->diff[((st * 16) + n)] = (int16_t)((n & 8) ? (-d) : d);
        }
    }
}
bool vgm_msm_open(uint32_t clock, uint8_t flags) {
    if (((!msm) && (!(msm = vgm_alloc(sizeof *msm)))))
        return false;
    memset(msm, 0, sizeof *msm);
    msm_tables(msm);
    static const uint16_t div[4] = {96, 64, 48, 1};
    msm->clock = clock;
    msm->prescaler = ((flags & 3u));
    msm->bits = (((flags & 4u) ? 4u : 3u));
    msm->rate = (((div[msm->prescaler] > 1u)
                      ? (clock / div[msm->prescaler])
                      : 0u)); // 1 = スレーブ（VCK で進める。いまは止める）
    msm->signal = -1;
    return true;
}
void vgm_msm_write(uint8_t data) {
    if ((!msm))
        return;
    const uint8_t nt = (uint8_t)((msm->tail + 1u) & 127u);
    if ((nt != msm->head)) {
        msm->fifo[msm->tail] = data;
        msm->tail = nt;
    }
}
// VGM 0x32（libvgm の拡張。VGM 1.71 の表には無い）: 上位 4 ビットがレジスタ、下位 4 ビットが値
//   0 = リセット、1 = データ、2 = VCK（スレーブのときだけ。いまは数えるだけ）、4 = 分周、5 = 3/4 ビット
void vgm_msm_reg(uint8_t reg, uint8_t data) {
    if ((!msm))
        return;
    switch ((reg & 7u)) {
    case 0:
        if (((msm->reset ^ data) & 1u)) {
            msm->signal = 0;
            msm->step = 0;
        }
        msm->reset = ((data & 1u));
        break;
    case 1:
        vgm_msm_write(data);
        break;
    case 2:
        msm->vclk = ((data & 1u));
        break;
    case 4:
        msm->prescaler = ((data & 3u));
        {
            static const uint16_t div[4] = {
                96, 64, 48, 1}; // 1 = スレーブ（VCK で進める。いまは止める）
            msm->rate = (((div[msm->prescaler] > 1u)
                              ? (msm->clock / div[msm->prescaler])
                              : 0u));
        }
        break;
    case 5:
        msm->bits = ((data ? 4u : 3u));
        break;
    default:
        break;
    }
}
static void msm_step(void) {
    if (msm->reset) {
        msm->signal = 0;
        msm->step = 0;
        msm->out = 0;
        return;
    }
    if ((msm->head == msm->tail)) {
        msm->signal -= ((msm->signal / 16));
    } else {
        const uint8_t b = msm->fifo[msm->head];
        unsigned nib = ((msm->nibble ? ((b >> 4) & 0x0Fu) : (b & 0x0Fu)));
        if ((msm->bits == 3u))
            nib &= 7u;
        msm->nibble ^= 1u;
        if ((!msm->nibble))
            msm->head = (uint8_t)((msm->head + 1u) & 127u);
        msm->signal += msm->diff[((msm->step * 16) + (int)nib)];
        if ((msm->signal > 2047))
            msm->signal = 2047;
        if ((msm->signal < -2048))
            msm->signal = -2048;
        static const int8_t shift[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
        msm->step += shift[(nib & 7u)];
        if ((msm->step < 0))
            msm->step = 0;
        if ((msm->step > 48))
            msm->step = 48;
    }
    msm->out = ((msm->signal * 16));
}
void vgm_msm_frame(int32_t *l, int32_t *r) {
    if ((!msm))
        return;
    msm->acc += msm->rate;
    while ((msm->acc >= VGM_RATE)) {
        msm->acc -= VGM_RATE;
        msm_step();
    }
    *l += msm->out;
    *r += msm->out;
}

void vgm_pcm_close(void) {
    if (sp) {
        if ((sp->rom && sp->rom_owned))
            vgm_free(sp->rom);
        vgm_free(sp);
        sp = NULL;
    }
    if (oki) {
        vgm_free(oki);
        oki = NULL;
    }
    for (unsigned i = 0; (i < 2u); (i++))
        if (sn[i]) {
            vgm_free(sn[i]);
            sn[i] = NULL;
        }
    if (nes) {
        vgm_free(nes);
        nes = NULL;
    }
    if (msm) {
        vgm_free(msm);
        msm = NULL;
    }
}
