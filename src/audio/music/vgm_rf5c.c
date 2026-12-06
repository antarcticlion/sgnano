// VGM の RF5C68 / RF5C164（2026-11-13、ユーザー報告: Moonwalker（セガ System 18）が鳴らない）。
// RF5C68（System 18・FM TOWNS）と RF5C164（メガ CD）は同じ形: 8 声、64KB の波形の RAM、標本の速さ = クロック / 384。
// 動きは MAME の rf5c68.cpp に倣った: 標本は符号と大きさの 8 ビット（bit7 = 正）、0xFF はループの印（loopst へ戻る）、
// 左右の音量はパンの 4 ビット x エンベロープ（8 ビット）、出力は 16 ビットで切って下位 6 ビットを落とす（10 ビットの DAC）。
// 44.1kHz へは SegaPCM と同じく線形に補間する。状態（RAM 込みで約 64KB）は vgm_alloc（ファームは PSRAM）
#include "vgm_chips.h"

#include <string.h>

typedef struct {
    uint8_t enable, env, pan, start;
    uint16_t step, loopst;
    uint32_t addr; // 位置（11 ビットの小数つき）
} rf5c_ch_t;

typedef struct {
    uint8_t ram[0x10000];
    rf5c_ch_t ch[8];
    uint8_t enable, cbank;
    uint16_t wbank;       // 書き込みの窓（4KB 単位）
    uint64_t step, phase; // 本来の速さ -> 44.1kHz（Q32）
    int32_t prev_l, prev_r, cur_l, cur_r;
} rf5c_t;

static rf5c_t *rf[2]; // 0 = RF5C68、1 = RF5C164

bool vgm_rf5c_open(unsigned i, uint32_t clock) {
    if ((i >= 2u))
        return false;
    if (((!rf[i]) && (!(rf[i] = vgm_alloc(sizeof *rf[i])))))
        return false;
    rf5c_t *c = rf[i];
    memset(c, 0, sizeof *c);
    memset(c->ram, 0xFF,
           sizeof c->ram); // 何も書いていない所はループの印（鳴らない）
    const uint32_t rate = (((clock & 0x3FFFFFFFu) / 384u));
    c->step = ((((uint64_t)rate << 32) / VGM_RATE));
    return ((rate != 0u));
}

void vgm_rf5c_write(unsigned i, uint8_t reg, uint8_t data) {
    if (((i >= 2u) || (!rf[i])))
        return;
    rf5c_t *c = rf[i];
    rf5c_ch_t *ch = (&c->ch[(c->cbank & 7u)]);
    switch (reg) {
    case 0x00:
        ch->env = data;
        break;
    case 0x01:
        ch->pan = data;
        break;
    case 0x02:
        ch->step = (uint16_t)((ch->step & 0xFF00u) | data);
        break;
    case 0x03:
        ch->step = (uint16_t)((ch->step & 0x00FFu) | ((uint16_t)data << 8));
        break;
    case 0x04:
        ch->loopst = (uint16_t)((ch->loopst & 0xFF00u) | data);
        break;
    case 0x05:
        ch->loopst = (uint16_t)((ch->loopst & 0x00FFu) | ((uint16_t)data << 8));
        break;
    case 0x06:
        ch->start = data;
        if ((!ch->enable))
            ch->addr = (((uint32_t)ch->start << (8 + 11)));
        break;
    case 0x07: // bit7 = 全体を鳴らす、bit6 = 1 なら声を選ぶ / 0 なら書き込みの窓
        c->enable = (((data >> 7) & 1u));
        if ((data & 0x40u))
            c->cbank = ((data & 7u));
        else
            c->wbank = (uint16_t)((data & 0x0Fu) << 12);
        break;
    case 0x08: // 声ごとの止める印（0 = 鳴らす）
        for (unsigned k = 0; (k < 8u); (k++)) {
            c->ch[k].enable = (uint8_t)(((~data) >> k) & 1u);
            if ((!c->ch[k].enable))
                c->ch[k].addr = (((uint32_t)c->ch[k].start << (8 + 11)));
        }
        break;
    default:
        break;
    }
}

// VGM 0xC1 / 0xC2: 書き込みの窓（4KB）の中の offset に書く
void vgm_rf5c_mem(unsigned i, uint16_t offset, uint8_t data) {
    if (((i >= 2u) || (!rf[i])))
        return;
    rf[i]->ram[(uint16_t)(rf[i]->wbank + (offset & 0x0FFFu))] = data;
}

// VGM 0x68（PCM の RAM へ写す）・データブロック 0xC0 / 0xC1: RAM の番地へそのまま書く（64KB で巡る）
void vgm_rf5c_ram(unsigned i, uint32_t addr, const uint8_t *data,
                  uint32_t len) {
    if ((((i >= 2u) || (!rf[i])) || (!data)))
        return;
    for (uint32_t k = 0; (k < len); (k++))
        rf[i]->ram[((addr + k) & 0xFFFFu)] = data[k];
}

static void rf5c_native(rf5c_t *c, int32_t *ol, int32_t *orr) {
    int32_t l = 0, r = 0;
    if (c->enable) {
        for (unsigned k = 0; (k < 8u); (k++)) {
            rf5c_ch_t *ch = (&c->ch[k]);
            if ((!ch->enable))
                continue;
            const int32_t lv = (((int32_t)(ch->pan & 0x0Fu) * ch->env));
            const int32_t rv = (((int32_t)((ch->pan >> 4) & 0x0Fu) * ch->env));
            uint8_t s = c->ram[((ch->addr >> 11) & 0xFFFFu)];
            if ((s ==
                 0xFFu)) { // ループの印: loopst へ戻る（そこも印なら鳴らさない）
                ch->addr = (((uint32_t)ch->loopst << 11));
                s = c->ram[((ch->addr >> 11) & 0xFFFFu)];
                if ((s == 0xFFu))
                    continue;
            }
            ch->addr += ch->step;
            if ((s & 0x80u)) {
                s &= 0x7Fu;
                l += (((s * lv) >> 5));
                r += (((s * rv) >> 5));
            } else {
                l -= (((s * lv) >> 5));
                r -= (((s * rv) >> 5));
            }
        }
    }
    if ((l > 32767))
        l = 32767;
    else if ((l < -32768))
        l = -32768;
    if ((r > 32767))
        r = 32767;
    else if ((r < -32768))
        r = -32768;
    *ol = ((l & (~0x3F)));
    *orr = ((r & (~0x3F))); // 10 ビットの DAC
}

void vgm_rf5c_render(unsigned i, int32_t *mix, unsigned frames) {
    if (((i >= 2u) || (!rf[i])))
        return;
    rf5c_t *c = rf[i];
    for (unsigned n = 0; (n < frames); (n++)) {
        c->phase += c->step;
        while ((c->phase >= (1ull << 32))) {
            c->phase -= ((1ull << 32));
            c->prev_l = c->cur_l;
            c->prev_r = c->cur_r;
            rf5c_native(c, (&c->cur_l), (&c->cur_r));
        }
        const int32_t f = (int32_t)(c->phase >> 16);
        mix[(n * 2u)] +=
            ((c->prev_l +
              (int32_t)(((int64_t)(c->cur_l - c->prev_l) * f) >> 16)));
        mix[((n * 2u) + 1u)] +=
            ((c->prev_r +
              (int32_t)(((int64_t)(c->cur_r - c->prev_r) * f) >> 16)));
    }
}

void vgm_rf5c_close(void) {
    for (unsigned i = 0; (i < 2u); (i++))
        if (rf[i]) {
            vgm_free(rf[i]);
            rf[i] = NULL;
        }
}
