// VGM の ymfm に無い PCM チップ（2026-11-13、ユーザー指示）: OKIM6295 / K054539 / C352。
// libvgm（BSD-3-Clause）の emu/cores の okim6295.c・k054539.c・c352.c を、44.1kHz の標本を作る形に写した。
// 元の著作権: OKIM6295 = Mirko Buffoni / Aaron Giles、K054539 = Olivier Galibert、C352 = R. Belmont / superctr。
// ライセンスは third_party/libvgm/LICENSE。ROM は VGM のデータブロック（OKIM6295 = 0x8B、K054539 = 0x8C、C352 = 0x92）を
// 丸ごと入っていれば直接読み、部分ブロックなら写す。
#include "vgm_chips.h"

#ifndef SGNANO_PCM2_MOD
#include <math.h>
#endif
#include <stdlib.h>
#include <string.h>

#ifdef SGNANO_PCM2_FLASH_FALLBACK
#define vgm_oki6295_open vgm_pcm2_fb_oki6295_open
#define vgm_oki6295_rom vgm_pcm2_fb_oki6295_rom
#define vgm_oki6295_write vgm_pcm2_fb_oki6295_write
#define vgm_oki6295_render vgm_pcm2_fb_oki6295_render
#define vgm_k054539_open vgm_pcm2_fb_k054539_open
#define vgm_k054539_rom vgm_pcm2_fb_k054539_rom
#define vgm_k054539_write vgm_pcm2_fb_k054539_write
#define vgm_k054539_render vgm_pcm2_fb_k054539_render
#define vgm_c352_open vgm_pcm2_fb_c352_open
#define vgm_c352_rom vgm_pcm2_fb_c352_rom
#define vgm_c352_write vgm_pcm2_fb_c352_write
#define vgm_c352_render vgm_pcm2_fb_c352_render
#define vgm_extra2_close vgm_pcm2_fb_close
#endif

#if (defined(PICO_ON_DEVICE) && PICO_ON_DEVICE) || defined(SGNANO_PCM2_MOD)
extern void mb_gate_clear_qmi_self(void);
static inline void c352_sram_phase(const void *c) {
    if ((((uintptr_t)c >> 28) == 2u))
        mb_gate_clear_qmi_self();
}
#else
static inline void c352_sram_phase(const void *c) {
    (void)c;
}
#endif

#define VGM_PI 3.14159265358979323846

// ---------------- ROM の置き場（3 チップで同じ形） ----------------
// 宣言された ROM の大きさは 16MB でも、VGM のデータブロックは数 10KB のことが多い。
// データブロックをそのまま指す断片を並べ、番地で引く（vgm_alloc は使わない）。
static uint32_t vgm_pow2_mask(uint32_t size) {
    if ((!size))
        return 0;
    uint32_t m = 1;
    while ((m < size))
        m <<= 1;
    return ((m - 1u));
}

bool vgm_rom_set(vgm_rom_t *r, uint32_t size, uint32_t start,
                 const uint8_t *data, uint32_t len) {
    if (((!size) || (size > 0x4000000u)))
        return false;
    r->size = size;
    r->mask = vgm_pow2_mask(size);
    if (((start >= size) || (!len)))
        return true; // 大きさだけを宣言するブロック
    if ((len > (size - start)))
        len = ((size - start));
    for (unsigned i = 0; (i < r->nseg);
         (i++)) // ループで同じブロックをもう一度読んだとき
        if ((((r->seg[i].start == start) && (r->seg[i].len == len)) &&
             (r->seg[i].data == data))) {
            r->last = i;
            return true;
        }
    if ((r->nseg >= VGM_ROM_SEGS))
        return false;
    r->seg[r->nseg].start = start;
    r->seg[r->nseg].len = len;
    r->seg[r->nseg].data = data;
    r->nseg++;
    r->last = ((r->nseg - 1));
    return true;
}

uint8_t vgm_rom_read(vgm_rom_t *r, uint32_t addr) {
    // 後から来たブロックが優先（重なったとき）。ふだんは最後のブロックが当たる。
    if (((r->last + 1u) == r->nseg)) {
        const uint32_t off = ((addr - r->seg[r->last].start));
        if ((off < r->seg[r->last].len)) {
            const uint8_t *d = r->seg[r->last].data;
            return ((VGM_IS_VPTR(d)
                         ? vgm_page_byte(
                               ((uint32_t)((uintptr_t)d - VGM_VPTR_BASE) + off))
                         : d[off]));
        }
    }
    for (unsigned i = r->nseg; ((i--) > 0);) {
        const uint32_t off = ((addr - r->seg[i].start));
        if ((off < r->seg[i].len)) {
            r->last = i;
            const uint8_t *d = r->seg[i].data;
            return ((VGM_IS_VPTR(d)
                         ? vgm_page_byte(
                               ((uint32_t)((uintptr_t)d - VGM_VPTR_BASE) + off))
                         : d[off])); // 書き出し: ページから
        }
    }
    return 0xFF;
}

void vgm_rom_free(vgm_rom_t *r) {
    r->nseg = ((r->last = 0));
    r->size = ((r->mask = 0));
}

// ---------------- OKIM6295（OKI の ADPCM 4 声） ----------------
typedef struct {
    int16_t signal, step;
    bool playing;
    uint32_t base_offset, sample, count;
    int32_t volume;
    uint64_t phase, step_fp; // 本来の速さ -> 44.1kHz（Q32）
    int16_t prev, cur;
} oki6295_voice_t;

typedef struct {
    vgm_rom_t rom;
    oki6295_voice_t voice[4];
    int16_t command;
    uint32_t bank_offs;
    uint8_t pin7, nmk_mode, nmk_bank[4], clk_byte[4];
    uint32_t clock, rate;
} oki6295_t;

static oki6295_t *oki6295;
static int16_t oki6295_diff[49 * 16];
static bool oki6295_tables_done;

static const int8_t oki6295_index_shift[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static void oki6295_make_tables(void) {
    if (oki6295_tables_done)
        return;
    oki6295_tables_done = true;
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
            oki6295_diff[((st * 16) + n)] = (int16_t)((n & 8) ? (-d) : d);
        }
    }
}

static int16_t oki6295_clock(oki6295_voice_t *v, uint8_t nibble) {
    v->signal =
        (int16_t)(v->signal + oki6295_diff[((v->step * 16) + (nibble & 15))]);
    if ((v->signal > 2047))
        v->signal = 2047;
    else if ((v->signal < -2048))
        v->signal = -2048;
    v->step = (int16_t)(v->step + oki6295_index_shift[(nibble & 7)]);
    if ((v->step > 48))
        v->step = 48;
    else if ((v->step < 0))
        v->step = 0;
    return v->signal;
}

static uint8_t oki6295_mem_read(uint32_t offset) {
    if (((!oki6295) || (!oki6295->rom.size)))
        return 0;
    uint32_t o;
    if ((!oki6295->nmk_mode))
        o = ((oki6295->bank_offs | offset));
    else {
        uint8_t bank;
        if (((offset < 0x400u) && (oki6295->nmk_mode & 0x80u))) {
            bank = (uint8_t)(offset >> 8);
            o = ((offset & 0x3FFu));
        } else {
            bank = (uint8_t)(offset >> 16);
            o = ((offset & 0xFFFFu));
        }
        o |= (((uint32_t)oki6295->nmk_bank[(bank & 3u)] << 16));
    }
    return (((o < oki6295->rom.size) ? vgm_rom_read((&oki6295->rom), o) : 0));
}

static void oki6295_update_rate(void) {
    if ((!oki6295))
        return;
    oki6295->rate = ((oki6295->clock / (oki6295->pin7 ? 132u : 165u)));
    oki6295->voice[0].step_fp = ((((uint64_t)oki6295->rate << 32) / VGM_RATE));
    for (unsigned i = 0; (i < 4u); (i++))
        oki6295->voice[i].step_fp = oki6295->voice[0].step_fp;
}

bool vgm_oki6295_open(uint32_t clock, bool pin7) {
    if (((!oki6295) && (!(oki6295 = vgm_alloc(sizeof *oki6295)))))
        return false;
    memset(oki6295, 0, sizeof *oki6295);
    oki6295_make_tables();
    oki6295->clock = ((clock & 0x3FFFFFFFu));
    oki6295->pin7 = ((pin7 ? 1u : 0u));
    oki6295_update_rate();
    return true;
}

void vgm_oki6295_rom(uint32_t rom_size, uint32_t start, const uint8_t *data,
                     uint32_t len) {
    if (oki6295)
        (void)vgm_rom_set((&oki6295->rom), rom_size, start, data, len);
}

static void oki6295_write_command(uint8_t data) {
    oki6295_t *c = oki6295;
    if ((c->command != -1)) {
        uint8_t voicemask = ((data >> 4));
        for (unsigned i = 0; (i < 4u); (i++), (voicemask >>= 1)) {
            if ((!(voicemask & 1u)))
                continue;
            oki6295_voice_t *v = (&c->voice[i]);
            if (v->playing)
                continue;
            const uint32_t base = (((uint32_t)(uint8_t)c->command * 8u));
            uint32_t start =
                (((((uint32_t)oki6295_mem_read((base + 0u)) << 16) |
                   ((uint32_t)oki6295_mem_read((base + 1u)) << 8)) |
                  (uint32_t)oki6295_mem_read((base + 2u))));
            uint32_t stop = (((((uint32_t)oki6295_mem_read((base + 3u)) << 16) |
                               ((uint32_t)oki6295_mem_read((base + 4u)) << 8)) |
                              (uint32_t)oki6295_mem_read((base + 5u))));
            start &= 0x3FFFFu;
            stop &= 0x3FFFFu;
            if ((start < stop)) {
                static const int32_t volume_table[16] = {
                    0x20, 0x16, 0x10, 0x0B, 0x08, 0x06, 0x04, 0x03,
                    0x02, 0,    0,    0,    0,    0,    0,    0};
                v->playing = true;
                v->base_offset = start;
                v->sample = 0;
                v->count = ((2u * ((stop - start) + 1u)));
                v->signal = -2;
                v->step = 0;
                v->volume = volume_table[(data & 0x0Fu)];
                v->phase = 0;
                v->prev = ((v->cur = 0));
            }
        }
        c->command = -1;
    } else if ((data & 0x80u))
        c->command = (int16_t)(data & 0x7Fu);
    else {
        uint8_t voicemask = ((data >> 3));
        for (unsigned i = 0; (i < 4u); (i++), (voicemask >>= 1))
            if ((voicemask & 1u))
                c->voice[i].playing = false;
    }
}

void vgm_oki6295_write(uint8_t reg, uint8_t data) {
    if ((!oki6295))
        return;
    oki6295_t *c = oki6295;
    switch (reg) {
    case 0x00:
        oki6295_write_command(data);
        break;
    case 0x08:
    case 0x09:
    case 0x0A:
        c->clk_byte[(reg & 3u)] = data;
        break;
    case 0x0B:
        c->clk_byte[(reg & 3u)] = data;
        c->clock =
            (((((uint32_t)c->clk_byte[0] | ((uint32_t)c->clk_byte[1] << 8)) |
               ((uint32_t)c->clk_byte[2] << 16)) |
              ((uint32_t)c->clk_byte[3] << 24)));
        oki6295_update_rate();
        break;
    case 0x0C:
        c->pin7 = ((data & 1u));
        oki6295_update_rate();
        break;
    case 0x0E:
        c->nmk_mode = data;
        break;
    case 0x0F:
        c->bank_offs = (((uint32_t)data << 18));
        break;
    case 0x10:
    case 0x11:
    case 0x12:
    case 0x13:
        c->nmk_bank[(reg & 3u)] = data;
        break;
    default:
        break;
    }
}

void vgm_oki6295_render(int32_t *mix, unsigned frames) {
    if (((!oki6295) || (!oki6295->rom.nseg)))
        return;
    oki6295_t *c = oki6295;
    for (unsigned i = 0; (i < frames); (i++)) {
        int32_t l = 0, r = 0;
        for (unsigned k = 0; (k < 4u); (k++)) {
            oki6295_voice_t *v = (&c->voice[k]);
            if (((!v->playing) || (!v->step_fp)))
                continue;
            v->phase += v->step_fp;
            while ((v->phase >= (1ull << 32))) {
                v->phase -= ((1ull << 32));
                v->prev = v->cur;
                const uint8_t b =
                    oki6295_mem_read((v->base_offset + (v->sample / 2u)));
                const uint8_t nib =
                    (uint8_t)(b >> (((v->sample & 1u) << 2) ^ 4u));
                const int16_t s = oki6295_clock(v, nib);
                v->cur = (int16_t)(((int32_t)s * v->volume) / 2);
                if (((++v->sample) >= v->count)) {
                    v->playing = false;
                    v->cur = 0;
                    break;
                }
            }
            const int32_t frac = (int32_t)(v->phase >> 16);
            l += ((v->prev +
                   (int32_t)(((int64_t)(v->cur - v->prev) * frac) >> 16)));
            r += ((v->prev +
                   (int32_t)(((int64_t)(v->cur - v->prev) * frac) >> 16)));
        }
        mix[(i * 2u)] += l;
        mix[((i * 2u) + 1u)] += r;
    }
}

// ---------------- K054539（コナミの PCM 8 声） ----------------
#define K054539_UPDATE_AT_KEYON 0x04
#define K054539_DISABLE_REVERB 0x02

typedef struct {
    uint32_t pos, pfrac;
    int32_t val, pval;
} k054539_voice_t;

typedef struct {
    // 音量の表は float（2026-11-13: double だと M33 では標本ごと・声ごとに DCP の倍精度になり、沙羅曼蛇２で load が 100% を越えた。
    // 表そのものは double で作ってから丸める）
    float voltab[256], pantab[0xf];
    float gain[8];
    uint8_t posreg_latch[8][3], flags;
    uint8_t regs[0x230];
    uint8_t *ram; // 0x8000（リバーブと 0x22d の読み書き）
    uint16_t reverb_pos;
    uint32_t cur_ptr, rom_addr;
    vgm_rom_t rom;
    k054539_voice_t voice[8];
    uint32_t clock, rate;
    uint64_t phase, step_fp;
    int32_t prev_l, prev_r, cur_l, cur_r;
} k054539_t;

static k054539_t *k054539;

static int k054539_regupdate(const k054539_t *c) {
    return (!(c->regs[0x22f] & 0x80u));
}
static void k054539_keyon(k054539_t *c, unsigned ch) {
    if (k054539_regupdate(c))
        c->regs[0x22c] |= (uint8_t)(1u << ch);
}
static void k054539_keyoff(k054539_t *c, unsigned ch) {
    if (k054539_regupdate(c))
        c->regs[0x22c] &= (uint8_t)(~(1u << ch));
}

static void k054539_native_sample(int32_t *out_l, int32_t *out_r) {
    k054539_t *c = k054539;
    static const int16_t dpcm[16] = {
        ((0 * 0x100)),  ((1 * 0x100)),   ((2 * 0x100)),   ((4 * 0x100)),
        ((8 * 0x100)),  ((16 * 0x100)),  ((32 * 0x100)),  ((64 * 0x100)),
        ((0 * 0x100)),  ((-64 * 0x100)), ((-32 * 0x100)), ((-16 * 0x100)),
        ((-8 * 0x100)), ((-4 * 0x100)),  ((-2 * 0x100)),  ((-1 * 0x100))};
    int16_t *rbase = (int16_t *)(void *)c->ram;
    float lval, rval;
    if ((!(c->flags & K054539_DISABLE_REVERB))) {
        lval = ((rval = rbase[c->reverb_pos]));
    } else
        lval = ((rval = 0));
    rbase[c->reverb_pos] = 0;

    for (unsigned ch = 0; (ch < 8u); (ch++)) {
        if ((!(c->regs[0x22c] & (1u << ch))))
            continue;
        // cppcheck-suppress constVariablePointer   // 0x0C..0x0E に現在位置を書き戻す
        uint8_t *base1 = ((c->regs + (0x20u * ch)));
        const uint8_t *base2 = (((c->regs + 0x200u) + (2u * ch)));
        k054539_voice_t *v = (&c->voice[ch]);

        int delta =
            (((base1[0x00] | (base1[0x01] << 8)) | (base1[0x02] << 16)));
        int vol = base1[0x03];
        int bval = ((vol + base1[0x04]));
        if ((bval > 255))
            bval = 255;
        int pan = base1[0x05];
        if (((pan >= 0x81) && (pan <= 0x8F)))
            pan -= 0x81;
        else if (((pan >= 0x11) && (pan <= 0x1F)))
            pan -= 0x11;
        else
            pan = ((0x18 - 0x11));

        const float cur_gain = c->gain[ch];
        float lvol = (((c->voltab[vol] * c->pantab[pan]) * cur_gain));
        if ((lvol > 1.80f))
            lvol = 1.80f;
        float rvol = (((c->voltab[vol] * c->pantab[(0xE - pan)]) * cur_gain));
        if ((rvol > 1.80f))
            rvol = 1.80f;
        float rbvol = (((c->voltab[bval] * cur_gain) * 0.5f));
        if ((rbvol > 1.80f))
            rbvol = 1.80f;

        int rdelta = (((base1[6] | (base1[7] << 8)) >> 3));
        rdelta = (((rdelta + c->reverb_pos) & 0x3FFF));
        uint32_t cur_pos = (((base1[0x0C] | ((uint32_t)base1[0x0D] << 8)) |
                             ((uint32_t)base1[0x0E] << 16)));

        int fdelta, pdelta;
        if ((base2[0] & 0x20u)) {
            delta = (-delta);
            fdelta = +0x10000;
            pdelta = -1;
        } else {
            fdelta = -0x10000;
            pdelta = +1;
        }

        int cur_pfrac, cur_val, cur_pval;
        if ((cur_pos != v->pos)) {
            v->pos = cur_pos;
            cur_pfrac = 0;
            cur_val = 0;
            cur_pval = 0;
        } else {
            cur_pfrac = (int)v->pfrac;
            cur_val = v->val;
            cur_pval = v->pval;
        }

        switch ((base2[0] & 0x0Cu)) {
        case 0x0: { // 8 ビット PCM
            cur_pfrac += delta;
            while ((cur_pfrac & (~0xFFFF))) {
                cur_pfrac += fdelta;
                cur_pos = (uint32_t)((int32_t)cur_pos + pdelta);
                cur_pval = cur_val;
                cur_val =
                    (int16_t)(vgm_rom_read((&c->rom), (cur_pos & c->rom.mask))
                              << 8);
                if (((cur_val == (int16_t)0x8000) && (base2[1] & 1u))) {
                    cur_pos = (((base1[0x08] | ((uint32_t)base1[0x09] << 8)) |
                                ((uint32_t)base1[0x0A] << 16)));
                    cur_val = (int16_t)(vgm_rom_read((&c->rom),
                                                     (cur_pos & c->rom.mask))
                                        << 8);
                }
                if ((cur_val == (int16_t)0x8000)) {
                    k054539_keyoff(c, ch);
                    cur_val = 0;
                    break;
                }
            }
            break;
        }
        case 0x4: { // 16 ビット PCM（下位が先）
            pdelta <<= 1;
            cur_pfrac += delta;
            while ((cur_pfrac & (~0xFFFF))) {
                cur_pfrac += fdelta;
                cur_pos = (uint32_t)((int32_t)cur_pos + pdelta);
                cur_pval = cur_val;
                cur_val =
                    (int16_t)(vgm_rom_read((&c->rom), (cur_pos & c->rom.mask)) |
                              ((uint16_t)vgm_rom_read(
                                   (&c->rom), ((cur_pos + 1u) & c->rom.mask))
                               << 8));
                if (((cur_val == (int16_t)0x8000) && (base2[1] & 1u))) {
                    cur_pos = (((base1[0x08] | ((uint32_t)base1[0x09] << 8)) |
                                ((uint32_t)base1[0x0A] << 16)));
                    cur_val = (int16_t)(vgm_rom_read((&c->rom),
                                                     (cur_pos & c->rom.mask)) |
                                        ((uint16_t)vgm_rom_read(
                                             (&c->rom),
                                             ((cur_pos + 1u) & c->rom.mask))
                                         << 8));
                }
                if ((cur_val == (int16_t)0x8000)) {
                    k054539_keyoff(c, ch);
                    cur_val = 0;
                    break;
                }
            }
            break;
        }
        case 0x8: { // 4 ビット DPCM
            cur_pos <<= 1;
            cur_pfrac <<= 1;
            if ((cur_pfrac & 0x10000)) {
                cur_pfrac &= 0xFFFF;
                cur_pos |= 1u;
            }
            cur_pfrac += delta;
            while ((cur_pfrac & (~0xFFFF))) {
                cur_pfrac += fdelta;
                cur_pos = (uint32_t)((int32_t)cur_pos + pdelta);
                cur_pval = cur_val;
                cur_val =
                    vgm_rom_read((&c->rom), ((cur_pos >> 1) & c->rom.mask));
                if (((cur_val == 0x88) && (base2[1] & 1u))) {
                    cur_pos = ((((base1[0x08] | ((uint32_t)base1[0x09] << 8)) |
                                 ((uint32_t)base1[0x0A] << 16))
                                << 1));
                    cur_val =
                        vgm_rom_read((&c->rom), ((cur_pos >> 1) & c->rom.mask));
                }
                if ((cur_val == 0x88)) {
                    k054539_keyoff(c, ch);
                    cur_val = 0;
                    break;
                }
                cur_val = (((cur_pos & 1u) ? (cur_val >> 4) : (cur_val & 15)));
                cur_val = ((cur_pval + dpcm[cur_val]));
                if ((cur_val < -32768))
                    cur_val = -32768;
                else if ((cur_val > 32767))
                    cur_val = 32767;
            }
            cur_pfrac >>= 1;
            if ((cur_pos & 1u))
                cur_pfrac |= 0x8000;
            cur_pos >>= 1;
            break;
        }
        default:
            k054539_keyoff(c, ch);
            break;
        }

        lval += (((float)cur_val * lvol));
        rval += (((float)cur_val * rvol));
        rbase[((rdelta + c->reverb_pos) & 0x1FFF)] +=
            (int16_t)((float)cur_val * rbvol);
        v->pos = cur_pos;
        v->pfrac = (uint32_t)cur_pfrac;
        v->pval = cur_pval;
        v->val = cur_val;
        if (k054539_regupdate(c)) {
            base1[0x0C] = (uint8_t)(cur_pos & 0xFF);
            base1[0x0D] = (uint8_t)((cur_pos >> 8) & 0xFF);
            base1[0x0E] = (uint8_t)((cur_pos >> 16) & 0xFF);
        }
    }
    c->reverb_pos = (uint16_t)((c->reverb_pos + 1u) & 0x1FFFu);
    *out_l = (int32_t)lval;
    *out_r = (int32_t)rval;
}

bool vgm_k054539_open(uint32_t clock, uint8_t flags) {
    if (((!k054539) && (!(k054539 = vgm_alloc(sizeof *k054539)))))
        return false;
    memset(k054539, 0, sizeof *k054539);
    clock &= 0x3FFFFFFFu;
    if ((clock < 1000000u))
        clock *= 384u;
    k054539->clock = clock;
    k054539->rate = ((clock / 384u));
    k054539->step_fp = ((((uint64_t)k054539->rate << 32) / VGM_RATE));
    k054539->flags = (uint8_t)(flags | K054539_UPDATE_AT_KEYON);
    k054539->ram = vgm_alloc(0x8000);
    if ((!k054539->ram)) {
        vgm_free(k054539);
        k054539 = NULL;
        return false;
    }
    memset(k054539->ram, 0, 0x8000);
    for (unsigned i = 0; (i < 8u); (i++))
        k054539->gain[i] = 1.0f;
    for (unsigned i = 0; (i < 256u); (i++))
        k054539->voltab[i] =
            (float)(pow(10.0, (((-36.0 * (double)i) / 64.0) / 20.0)) / 4.0);
    for (unsigned i = 0; (i < 0xFu); (i++))
        k054539->pantab[i] = (float)(sqrt((double)i) / sqrt((double)0xE));
    return true;
}

void vgm_k054539_rom(uint32_t rom_size, uint32_t start, const uint8_t *data,
                     uint32_t len) {
    if (k054539)
        (void)vgm_rom_set((&k054539->rom), rom_size, start, data, len);
}

void vgm_k054539_write(uint16_t offset, uint8_t data) {
    if (((!k054539) || (offset >= 0x230u)))
        return;
    k054539_t *c = k054539;
    const bool latch =
        (((c->flags & K054539_UPDATE_AT_KEYON) && (c->regs[0x22f] & 1u)));
    if ((latch && (offset < 0x100u))) {
        const int offs = (((offset & 0x1F) - 0xC));
        const unsigned ch = ((offset >> 5));
        if (((offs >= 0) && (offs <= 2))) {
            c->posreg_latch[ch][offs] = data;
            return;
        }
    } else {
        switch (offset) {
        case 0x13F:
            break; // アナログ入力のパン（使わない）
        case 0x214:
            for (unsigned ch = 0; (ch < 8u); (ch++)) {
                if ((!(data & (1u << ch))))
                    continue;
                if (latch) {
                    uint8_t *dst = (((c->regs + (ch << 5)) + 0xC));
                    dst[0] = c->posreg_latch[ch][0];
                    dst[1] = c->posreg_latch[ch][1];
                    dst[2] = c->posreg_latch[ch][2];
                }
                k054539_keyon(c, ch);
            }
            break;
        case 0x215:
            for (unsigned ch = 0; (ch < 8u); (ch++))
                if ((data & (1u << ch)))
                    k054539_keyoff(c, ch);
            break;
        case 0x227:
            break;
        case 0x22D:
            if ((c->rom_addr == 0x80u)) {
                const uint32_t addr =
                    (((c->cur_ptr & 0x3FFFu) | ((c->cur_ptr & 0x10000u) >> 2)));
                c->ram[addr] = data;
            }
            c->cur_ptr = (((c->cur_ptr + 1u) & 0x1FFFFu));
            break;
        case 0x22E:
            c->rom_addr = data;
            c->cur_ptr = 0;
            break;
        case 0x22F:
            break;
        default:
            break;
        }
    }
    c->regs[offset] = data;
}

void vgm_k054539_render(int32_t *mix, unsigned frames) {
    if (((!k054539) || (!k054539->rom.nseg)))
        return;
    k054539_t *c = k054539;
    for (unsigned i = 0; (i < frames); (i++)) {
        c->phase += c->step_fp;
        while ((c->phase >= (1ull << 32))) {
            c->phase -= ((1ull << 32));
            c->prev_l = c->cur_l;
            c->prev_r = c->cur_r;
            k054539_native_sample((&c->cur_l), (&c->cur_r));
        }
        const int32_t f = (int32_t)(c->phase >> 16);
        mix[(i * 2u)] +=
            ((c->prev_l +
              (int32_t)(((int64_t)(c->cur_l - c->prev_l) * f) >> 16)));
        mix[((i * 2u) + 1u)] +=
            ((c->prev_r +
              (int32_t)(((int64_t)(c->cur_r - c->prev_r) * f) >> 16)));
    }
}

// ---------------- C352（Namco の PCM 32 声） ----------------
enum {
    C352_FLG_BUSY = 0x8000,
    C352_FLG_KEYON = 0x4000,
    C352_FLG_KEYOFF = 0x2000,
    C352_FLG_LOOPTRG = 0x1000,
    C352_FLG_LOOPHIST = 0x0800,
    C352_FLG_FM = 0x0400,
    C352_FLG_PHASERL = 0x0200,
    C352_FLG_PHASEFL = 0x0100,
    C352_FLG_PHASEFR = 0x0080,
    C352_FLG_LDIR = 0x0040,
    C352_FLG_LINK = 0x0020,
    C352_FLG_NOISE = 0x0010,
    C352_FLG_MULAW = 0x0008,
    C352_FLG_FILTER = 0x0004,
    C352_FLG_REVLOOP = 0x0003,
    C352_FLG_LOOP = 0x0002,
    C352_FLG_REVERSE = 0x0001
};

typedef struct {
    uint32_t pos, counter;
    int16_t sample, last_sample;
    uint16_t vol_f, vol_r, freq, flags;
    uint16_t wave_bank, wave_start, wave_end, wave_loop;
    uint8_t curr_vol[4];
    uint8_t mute;
    const uint8_t *
        sd; // いま読んでいる ROM の断片（2026-11-14: 毎回 vgm_rom_read で断片を探していた）
    uint32_t ss, sl; // その断片の頭の番地と長さ
} c352_voice_t;

typedef struct {
    uint32_t clock, rate;
    uint64_t native_pos, out_pos;
    uint16_t random, control;
    vgm_rom_t rom;
    uint8_t mute_rear;
    int16_t mulaw[256];
    c352_voice_t v[32];
    int32_t cur_l, cur_r;
    unsigned seen_nseg; // 断片の数が変わったら声の控えを捨てる
    bool
        rom_overlap; // 断片が重なっている（後の断片が勝つので、控えを使わず vgm_rom_read）
} c352_t;

static c352_t *c352;

static void c352_fetch_sample(c352_t *c, c352_voice_t *v) {
    v->last_sample = v->sample;
    if ((v->flags & C352_FLG_NOISE)) {
        c->random =
            (uint16_t)((c->random >> 1) ^ ((-(c->random & 1u)) & 0xFFF6u));
        v->sample = (int16_t)c->random;
        return;
    }
    const uint32_t addr = ((v->pos & c->rom.mask));
    int8_t s;
    const uint32_t off = ((addr - v->ss));
    if ((v->sd && (off < v->sl)))
        s = (int8_t)v->sd[off];
    else if (c->rom_overlap)
        s = (int8_t)vgm_rom_read((&c->rom), addr);
    else { // 断片を探して控える（重なりが無いので、当たった断片がそのまま答え）
        s = (int8_t)0xFF;
        v->sd = NULL;
        for (unsigned i = 0; (i < c->rom.nseg); (i++)) {
            const uint32_t o = ((addr - c->rom.seg[i].start));
            if ((o < c->rom.seg[i].len)) {
                v->sd = c->rom.seg[i].data;
                v->ss = c->rom.seg[i].start;
                v->sl = c->rom.seg[i].len;
                s = (int8_t)v->sd[o];
                break;
            }
        }
    }
    v->sample = (((v->flags & C352_FLG_MULAW) ? c->mulaw[(s & 0xFF)]
                                              : (int16_t)(s * 256)));
    const uint16_t pos = (uint16_t)(v->pos & 0xFFFFu);
    if (((v->flags & C352_FLG_LOOP) && (v->flags & C352_FLG_REVERSE))) {
        if (((v->flags & C352_FLG_LDIR) && (pos == v->wave_loop)))
            v->flags &= (uint16_t)(~C352_FLG_LDIR);
        else if (((!(v->flags & C352_FLG_LDIR)) && (pos == v->wave_end)))
            v->flags |= C352_FLG_LDIR;
        v->pos =
            (uint32_t)((int32_t)v->pos + ((v->flags & C352_FLG_LDIR) ? -1 : 1));
    } else if ((pos == v->wave_end)) {
        if (((v->flags & C352_FLG_LINK) && (v->flags & C352_FLG_LOOP))) {
            v->pos = ((((uint32_t)v->wave_start << 16) | v->wave_loop));
            v->flags |= C352_FLG_LOOPHIST;
        } else if ((v->flags & C352_FLG_LOOP)) {
            v->pos = (((v->pos & 0xFF0000u) | v->wave_loop));
            v->flags |= C352_FLG_LOOPHIST;
        } else {
            v->flags |= C352_FLG_KEYOFF;
            v->flags &= (uint16_t)(~C352_FLG_BUSY);
            v->sample = 0;
        }
    } else {
        v->pos = (uint32_t)((int32_t)v->pos +
                            ((v->flags & C352_FLG_REVERSE) ? -1 : 1));
    }
}

static void c352_ramp_volume(c352_voice_t *v, unsigned ch, uint8_t val) {
    const int16_t d = (int16_t)(v->curr_vol[ch] - val);
    if ((d != 0))
        v->curr_vol[ch] = (uint8_t)(v->curr_vol[ch] + ((d > 0) ? -1 : 1));
}

static void c352_native_sample(int32_t *out_l, int32_t *out_r) {
    c352_t *c = c352;
    int32_t out[4] = {0, 0, 0, 0};
    for (unsigned j = 0; (j < 32u); (j++)) {
        c352_voice_t *v = (&c->v[j]);
        int32_t s = 0;
        if ((!(v->flags & C352_FLG_BUSY)))
            continue; // 鳴っていない声は 0（足しても変わらない。2026-11-13: 32 声を毎回掛けていた）
        {
            const uint32_t next_counter = ((v->counter + v->freq));
            if ((next_counter & 0x10000u))
                c352_fetch_sample(c, v);
            if (((next_counter ^ v->counter) & 0x18000u)) {
                c352_ramp_volume(v, 0, (uint8_t)(v->vol_f >> 8));
                c352_ramp_volume(v, 1, (uint8_t)(v->vol_f & 0xFF));
                c352_ramp_volume(v, 2, (uint8_t)(v->vol_r >> 8));
                c352_ramp_volume(v, 3, (uint8_t)(v->vol_r & 0xFF));
            }
            v->counter = ((next_counter & 0xFFFFu));
            if (((v->flags & C352_FLG_FILTER) == 0))
                s = ((v->last_sample +
                      (int32_t)(((int64_t)v->counter *
                                 (v->sample - v->last_sample)) >>
                                16)));
            else
                s = v->sample;
        }
        if ((!v->mute)) {
            out[0] += ((
                (((v->flags & C352_FLG_PHASEFL) ? (-s) : s) * v->curr_vol[0]) >>
                8));
            out[2] += ((
                (((v->flags & C352_FLG_PHASERL) ? (-s) : s) * v->curr_vol[2]) >>
                8));
            out[1] += ((
                (((v->flags & C352_FLG_PHASEFR) ? (-s) : s) * v->curr_vol[1]) >>
                8));
            out[3] += ((
                (((v->flags & C352_FLG_PHASEFR) ? (-s) : s) * v->curr_vol[3]) >>
                8));
        }
    }
    *out_l = ((out[0] + (c->mute_rear ? 0 : out[2])));
    *out_r = ((out[1] + (c->mute_rear ? 0 : out[3])));
}

bool vgm_c352_open(uint32_t clock, bool mute_rear) {
    // 状態（約 2.8KB）は速い置き場（SRAM）に: 32 声ぶんを毎標本読み書きする（PSRAM のままだと SC0111S8 で負荷 88%。2026-11-14）
    if (((!c352) && (!(c352 = vgm_alloc_fast(sizeof *c352)))))
        return false;
    memset(c352, 0, sizeof *c352);
    c352->clock = ((clock & 0x3FFFFFFFu));
    c352->rate = ((c352->clock / 288u));
    c352->mute_rear = ((mute_rear ? 1u : 0u));
    c352->random = 0x1234;
    int16_t j = 0;
    for (unsigned i = 0; (i < 128u); (i++)) {
        c352->mulaw[i] = (int16_t)(j << 5);
        if ((i < 16u))
            j += 1;
        else if ((i < 24u))
            j += 2;
        else if ((i < 48u))
            j += 4;
        else if ((i < 100u))
            j += 8;
        else
            j += 16;
    }
    for (unsigned i = 128u; (i < 256u); (i++))
        c352->mulaw[i] = (int16_t)((~c352->mulaw[(i - 128u)]) & (~0x1Fu));
    return true;
}

void vgm_c352_rom(uint32_t rom_size, uint32_t start, const uint8_t *data,
                  uint32_t len) {
    if (c352)
        (void)vgm_rom_set((&c352->rom), rom_size, start, data, len);
}

void vgm_c352_write(uint16_t address, uint16_t val) {
    if ((!c352))
        return;
    c352_t *c = c352;
    if ((address < 0x100u)) {
        c352_voice_t *v = (&c->v[(address / 8u)]);
        switch ((address % 8u)) {
        case 0:
            v->vol_f = val;
            break;
        case 1:
            v->vol_r = val;
            break;
        case 2:
            v->freq = val;
            break;
        case 3:
            v->flags = val;
            break;
        case 4:
            v->wave_bank = val;
            break;
        case 5:
            v->wave_start = val;
            break;
        case 6:
            v->wave_end = val;
            break;
        case 7:
            v->wave_loop = val;
            break;
        default:
            break;
        }
    } else if ((address == 0x200u))
        c->control = val;
    else if ((address == 0x202u)) {
        for (unsigned i = 0; (i < 32u); (i++)) {
            c352_voice_t *v = (&c->v[i]);
            if ((v->flags & C352_FLG_KEYON)) {
                v->pos = ((((uint32_t)v->wave_bank << 16) | v->wave_start));
                v->sample = 0;
                v->last_sample = 0;
                v->counter = 0xFFFFu;
                v->flags |= C352_FLG_BUSY;
                v->flags &= (uint16_t)(~(C352_FLG_KEYON | C352_FLG_LOOPHIST));
                for (unsigned k = 0; (k < 4u); (k++))
                    v->curr_vol[k] = 0;
            } else if ((v->flags & C352_FLG_KEYOFF)) {
                v->flags &= (uint16_t)(~(C352_FLG_BUSY | C352_FLG_KEYOFF));
                v->counter = 0xFFFFu;
            }
        }
    }
}

// 断片の数が変わったら（データブロックが来たら）、声の控えを捨て、重なりを調べ直す
static void c352_rom_check(c352_t *c) {
    if ((c->seen_nseg == c->rom.nseg))
        return;
    c->seen_nseg = c->rom.nseg;
    for (unsigned j = 0; (j < 32u); (j++))
        c->v[j].sd = NULL;
    bool ov = false;
    for (unsigned i = 0; ((i < c->rom.nseg) && (!ov)); (i++))
        if (VGM_IS_VPTR(c->rom.seg[i].data))
            ov =
                true; // 書き出し（仮のポインタ）: 速い道を使わず vgm_rom_read で
    for (unsigned i = 0; ((i < c->rom.nseg) && (!ov)); (i++))
        for (unsigned k = (i + 1u); (k < c->rom.nseg); (k++)) {
            const uint32_t a0 = c->rom.seg[i].start,
                           a1 = ((a0 + c->rom.seg[i].len)),
                           b0 = c->rom.seg[k].start,
                           b1 = ((b0 + c->rom.seg[k].len));
            if (((a0 < b1) && (b0 < a1))) {
                ov = true;
                break;
            }
        }
    c->rom_overlap = ov;
}

// 1 つの声を、塊の全部の本来の速さの標本ぶん進め、出力のフレームごとの和（sl / sr）へ足す（2026-11-14）。
// c352_native_sample を 32 声ぶん毎標本まわすのと同じ結果（声どうしは独立。ノイズの声は乱数を共有するので呼ばない）。
// 声の状態はすべて局所の変数に持つ（構造体のまま回すと、curr_vol が uint8_t なので sl への書き込みのたびに読み直していた）。
// 塊の中で変わるのは pos・counter・sample・flags の LDIR / LOOPHIST / KEYOFF / BUSY と curr_vol だけ
// [i0, i1) のフレームだけを進める（frames は塊の全体。最後の標本の控え last_l / last_r のため）
static void c352_voice_block(c352_t *c, c352_voice_t *v, const uint8_t *cnt,
                             unsigned i0, unsigned i1, unsigned frames,
                             int32_t *sl, int32_t *sr, int32_t *last_l,
                             int32_t *last_r) {
    uint32_t counter = v->counter, pos = v->pos;
    int32_t sample = v->sample, last = v->last_sample;
    uint16_t flags = v->flags;
    const uint32_t freq = v->freq, mask = c->rom.mask;
    const uint16_t w_end = v->wave_end, w_loop = v->wave_loop,
                   w_start = v->wave_start;
    const bool rear = (!c->mute_rear), mute = ((v->mute != 0)),
               filter = (((flags & C352_FLG_FILTER) != 0)),
               mulaw = (((flags & C352_FLG_MULAW) != 0));
    const bool overlap = c->rom_overlap;
    const uint8_t tgt[4] = {
        (uint8_t)(v->vol_f >> 8), (uint8_t)(v->vol_f & 0xFF),
        (uint8_t)(v->vol_r >> 8), (uint8_t)(v->vol_r & 0xFF)};
    uint8_t cv[4] = {v->curr_vol[0], v->curr_vol[1], v->curr_vol[2],
                     v->curr_vol[3]};
    bool settled =
        (((((cv[0] == tgt[0]) && (cv[1] == tgt[1])) && (cv[2] == tgt[2])) &&
          (cv[3] == tgt[3])));
    const int32_t sg0 = (((flags & C352_FLG_PHASEFL) ? -1 : 1)),
                  sg1 = (((flags & C352_FLG_PHASEFR) ? -1 : 1)),
                  sg2 = (((flags & C352_FLG_PHASERL) ? -1 : 1));
    int32_t m0 = ((sg0 * cv[0])), m1 = ((sg1 * cv[1])), m2 = ((sg2 * cv[2])),
            m3 = ((sg1 * cv[3])); // 4 つ目は元のとおり PHASEFR
    const uint8_t *sd = v->sd;
    uint32_t ss = v->ss, slen = v->sl;
    for (unsigned i = i0; (i < i1); (i++)) {
        const unsigned n = cnt[i];
        int32_t al = 0, ar = 0;
        for (unsigned k = 0; (k < n); (k++)) {
            if ((!(flags & C352_FLG_BUSY))) {
                sl[i] += al;
                sr[i] += ar;
                goto done;
            } // 鳴り終えた（この先は 0）
            const uint32_t next_counter = ((counter + freq));
            if ((next_counter &
                 0x10000u)) { // c352_fetch_sample と同じ（ノイズは除く）
                last = sample;
                const uint32_t addr = ((pos & mask));
                int8_t b;
                const uint32_t off = ((addr - ss));
                if ((sd && (off < slen)))
                    b = (int8_t)sd[off];
                else if (overlap)
                    b = (int8_t)vgm_rom_read((&c->rom), addr);
                else {
                    b = (int8_t)0xFF;
                    sd = NULL;
                    for (unsigned q = 0; (q < c->rom.nseg); (q++)) {
                        const uint32_t o = ((addr - c->rom.seg[q].start));
                        if ((o < c->rom.seg[q].len)) {
                            sd = c->rom.seg[q].data;
                            ss = c->rom.seg[q].start;
                            slen = c->rom.seg[q].len;
                            b = (int8_t)sd[o];
                            break;
                        }
                    }
                }
                sample = ((mulaw ? c->mulaw[(b & 0xFF)] : ((int32_t)b * 256)));
                const uint16_t p16 = (uint16_t)(pos & 0xFFFFu);
                if (((flags & C352_FLG_LOOP) && (flags & C352_FLG_REVERSE))) {
                    if (((flags & C352_FLG_LDIR) && (p16 == w_loop)))
                        flags &= (uint16_t)(~C352_FLG_LDIR);
                    else if (((!(flags & C352_FLG_LDIR)) && (p16 == w_end)))
                        flags |= C352_FLG_LDIR;
                    pos = (uint32_t)((int32_t)pos +
                                     ((flags & C352_FLG_LDIR) ? -1 : 1));
                } else if ((p16 == w_end)) {
                    if (((flags & C352_FLG_LINK) && (flags & C352_FLG_LOOP))) {
                        pos = ((((uint32_t)w_start << 16) | w_loop));
                        flags |= C352_FLG_LOOPHIST;
                    } else if ((flags & C352_FLG_LOOP)) {
                        pos = (((pos & 0xFF0000u) | w_loop));
                        flags |= C352_FLG_LOOPHIST;
                    } else {
                        flags |= C352_FLG_KEYOFF;
                        flags &= (uint16_t)(~C352_FLG_BUSY);
                        sample = 0;
                    }
                } else
                    pos = (uint32_t)((int32_t)pos +
                                     ((flags & C352_FLG_REVERSE) ? -1 : 1));
            }
            if (((!settled) && ((next_counter ^ counter) &
                                0x18000u))) { // c352_ramp_volume を 4 つ
                for (unsigned q = 0; (q < 4u); (q++))
                    if ((cv[q] != tgt[q]))
                        cv[q] = (uint8_t)(cv[q] + ((cv[q] > tgt[q]) ? -1 : 1));
                settled = (((((cv[0] == tgt[0]) && (cv[1] == tgt[1])) &&
                             (cv[2] == tgt[2])) &&
                            (cv[3] == tgt[3])));
                m0 = ((sg0 * cv[0]));
                m1 = ((sg1 * cv[1]));
                m2 = ((sg2 * cv[2]));
                m3 = ((sg1 * cv[3]));
            }
            counter = ((next_counter & 0xFFFFu));
            const int32_t s = ((
                filter
                    ? sample
                    : (last +
                       (int32_t)(((int64_t)counter * (sample - last)) >> 16))));
            if ((!mute)) {
                int32_t l = (((s * m0) >> 8)), r = (((s * m1) >> 8));
                if (rear) {
                    l += (((s * m2) >> 8));
                    r += (((s * m3) >> 8));
                }
                al += l;
                ar += r;
                if ((((i + 1u) == frames) && ((k + 1u) == n))) {
                    *last_l += l;
                    *last_r += r;
                }
            }
        }
        sl[i] += al;
        sr[i] += ar;
    }
done:
    v->counter = counter;
    v->pos = pos;
    v->sample = (int16_t)sample;
    v->last_sample = (int16_t)last;
    v->flags = flags;
    for (unsigned q = 0; (q < 4u); (q++))
        v->curr_vol[q] = cv[q];
    v->sd = sd;
    v->ss = ss;
    v->sl = slen;
}

// ---- 速い道（2026-11-14）----
// ふつうの声（音量が目標に着いている・前へ進む・8 ビットの標本・フィルタなし・後ろの出力が無音・ROM の断片が重ならない）を、
// レジスタに乗る数の変数だけで回す。c352_voice_block と同じ結果（補間は標本が 256 の倍数なので 32 ビットの掛け算 1 回で同じ値）。
// 標本はポインタで読み、終わり・ループ・断片の切れ目（stop）に着いたときだけ外の処理（edge）へ出る
static const uint8_t c352_ff =
    0xFF; // 断片の無い番地（何も書いていない ROM と同じ 0xFF）
static bool c352_fast_ok(const c352_t *c, const c352_voice_t *v) {
    if ((v->flags & (((C352_FLG_NOISE | C352_FLG_MULAW) | C352_FLG_FILTER) |
                     C352_FLG_REVERSE)))
        return false;
    if ((v->mute || c->rom_overlap))
        return false;
    if (((((v->curr_vol[0] != (uint8_t)(v->vol_f >> 8)) ||
           (v->curr_vol[1] != (uint8_t)(v->vol_f & 0xFF))) ||
          (v->curr_vol[2] != (uint8_t)(v->vol_r >> 8))) ||
         (v->curr_vol[3] != (uint8_t)(v->vol_r & 0xFF))))
        return false;
    if (((!c->mute_rear) && (v->curr_vol[2] | v->curr_vol[3])))
        return false;
    return ((((v->sample | v->last_sample) & 0xFF) == 0));
}
typedef struct {
    const uint8_t *ptr, *stop, *base;
    uint32_t pos_base;
} c352_cur_t;
// pos の番地を読む位置と、次に外へ出る位置（wave_end か断片の最後）を決める
static void c352_cur_set(c352_t *c, c352_voice_t *v, uint32_t pos,
                         c352_cur_t *k) {
    const uint32_t addr = ((pos & c->rom.mask));
    k->pos_base = pos;
    uint32_t off = ((addr - v->ss));
    if ((!(v->sd && (off < v->sl)))) {
        v->sd = NULL;
        for (unsigned i = 0; (i < c->rom.nseg); (i++)) {
            const uint32_t o = ((addr - c->rom.seg[i].start));
            if ((o < c->rom.seg[i].len)) {
                v->sd = c->rom.seg[i].data;
                v->ss = c->rom.seg[i].start;
                v->sl = c->rom.seg[i].len;
                off = o;
                break;
            }
        }
    }
    if ((!v->sd)) {
        k->ptr = ((k->stop = ((k->base = (&c352_ff)))));
        return;
    }
    k->ptr = ((k->base = ((v->sd + off))));
    const uint32_t to_end =
        (((uint32_t)(v->wave_end - (uint16_t)(pos & 0xFFFFu)) &
          0xFFFFu));                                 // wave_end までの標本の数
    const uint32_t to_last = (((v->sl - 1u) - off)); // 断片の最後まで
    k->stop = ((k->ptr + ((to_end < to_last) ? to_end : to_last)));
}
static void c352_fast(c352_t *c, c352_voice_t *v, const uint8_t *cnt,
                      unsigned i, unsigned frames, int32_t *sl, int32_t *sr,
                      int32_t *last_l, int32_t *last_r) {
    uint32_t counter = v->counter;
    const uint32_t freq = v->freq;
    int32_t sample = v->sample, last = v->last_sample,
            e = (((sample - last) >> 8));
    const int32_t m0 =
        (((v->flags & C352_FLG_PHASEFL) ? (-(int32_t)v->curr_vol[0])
                                        : (int32_t)v->curr_vol[0]));
    const int32_t m1 =
        (((v->flags & C352_FLG_PHASEFR) ? (-(int32_t)v->curr_vol[1])
                                        : (int32_t)v->curr_vol[1]));
    c352_cur_t k;
    c352_cur_set(c, v, v->pos, (&k));
    const uint8_t *ptr = k.ptr, *stop = k.stop;
    int32_t l = 0, r = 0;
    bool ended = false;
    for (; (i < frames); (i++)) {
        unsigned n = cnt[i];
        int32_t al = 0, ar = 0;
        do {
            const uint32_t next = ((counter + freq));
            if ((next & 0x10000u)) {
                last = sample;
                sample = (((int32_t)(int8_t)(*ptr) * 256));
                if ((ptr != stop))
                    ptr++;
                else { // 終わり・ループ・断片の切れ目（c352_fetch_sample の後半と同じ）
                    uint32_t pos = ((k.pos_base + (uint32_t)(ptr - k.base)));
                    if (((uint16_t)(pos & 0xFFFFu) == v->wave_end)) {
                        if (((v->flags & C352_FLG_LINK) &&
                             (v->flags & C352_FLG_LOOP))) {
                            pos = ((((uint32_t)v->wave_start << 16) |
                                    v->wave_loop));
                            v->flags |= C352_FLG_LOOPHIST;
                        } else if ((v->flags & C352_FLG_LOOP)) {
                            pos = (((pos & 0xFF0000u) | v->wave_loop));
                            v->flags |= C352_FLG_LOOPHIST;
                        } else {
                            v->flags |= C352_FLG_KEYOFF;
                            v->flags &= (uint16_t)(~C352_FLG_BUSY);
                            sample = 0;
                            ended = true;
                        }
                    } else
                        pos++;
                    c352_cur_set(c, v, pos, (&k));
                    ptr = k.ptr;
                    stop = k.stop;
                }
                e = (((sample - last) >> 8));
            }
            counter = ((next & 0xFFFFu));
            const int32_t s =
                ((last + ((int32_t)(counter * (uint32_t)e) >> 8)));
            l = (((s * m0) >> 8));
            r = (((s * m1) >> 8));
            al += l;
            ar += r;
            if (ended) { // この標本までで鳴り終えた
                sl[i] += al;
                sr[i] += ar;
                if ((((i + 1u) == frames) && (n == 1u))) {
                    *last_l += l;
                    *last_r += r;
                }
                goto out;
            }
        } while ((--n));
        sl[i] += al;
        sr[i] += ar;
    }
    *last_l += l;
    *last_r += r; // 塊の最後の標本
out:
    v->counter = counter;
    v->sample = (int16_t)sample;
    v->last_sample = (int16_t)last;
    v->pos = ((k.pos_base + (uint32_t)(ptr - k.base)));
}

// 事前コピー済み SRAM バッファから 1 声ぶん合成する（速い道。QMI 接触ゼロ、2026-11-24）
static void c352_fast_buf(c352_voice_t *v, const uint8_t *p, const uint8_t *cnt,
                          unsigned frames, int32_t *sl, int32_t *sr,
                          int32_t *last_l, int32_t *last_r) {
    uint32_t counter = v->counter;
    const uint32_t freq = v->freq;
    int32_t sample = v->sample, last = v->last_sample,
            e = (((sample - last) >> 8));
    const int32_t m0 =
        (((v->flags & C352_FLG_PHASEFL) ? (-(int32_t)v->curr_vol[0])
                                        : (int32_t)v->curr_vol[0]));
    const int32_t m1 =
        (((v->flags & C352_FLG_PHASEFR) ? (-(int32_t)v->curr_vol[1])
                                        : (int32_t)v->curr_vol[1]));
    int32_t l = 0, r = 0;
    for (unsigned i = 0; (i < frames); (i++)) {
        unsigned n = cnt[i];
        int32_t al = 0, ar = 0;
        do {
            const uint32_t next = ((counter + freq));
            if ((next & 0x10000u)) {
                last = sample;
                sample = (((int32_t)(int8_t)(*(p++)) * 256));
                e = (((sample - last) >> 8));
            }
            counter = ((next & 0xFFFFu));
            const int32_t s =
                ((last + ((int32_t)(counter * (uint32_t)e) >> 8)));
            l = (((s * m0) >> 8));
            r = (((s * m1) >> 8));
            al += l;
            ar += r;
        } while ((--n));
        sl[i] += al;
        sr[i] += ar;
    }
    *last_l += l;
    *last_r += r;
    v->counter = counter;
    v->sample = (int16_t)sample;
    v->last_sample = (int16_t)last;
}

// 事前コピー済み SRAM バッファから 1 声ぶん合成する（音量ランプ・mulaw・フィルタ・後輪対応。QMI 接触ゼロ、2026-11-24）
static void c352_voice_block_buf(const c352_t *c, c352_voice_t *v,
                                 const uint8_t *p, const uint8_t *cnt,
                                 unsigned frames, int32_t *sl, int32_t *sr,
                                 int32_t *last_l, int32_t *last_r) {
    uint32_t counter = v->counter;
    int32_t sample = v->sample, last = v->last_sample;
    int32_t e = ((
        (sample - last) >>
        5)); // linear(<<8) も mulaw(<<5, &~0x1F) も常に 32 の倍数なので 32bit 乗算で完全一致
    const uint16_t flags = v->flags;
    const uint32_t freq = v->freq;
    const bool rear = (!c->mute_rear), mute = ((v->mute != 0)),
               filter = (((flags & C352_FLG_FILTER) != 0)),
               mulaw = (((flags & C352_FLG_MULAW) != 0));
    const uint8_t tgt[4] = {
        (uint8_t)(v->vol_f >> 8), (uint8_t)(v->vol_f & 0xFF),
        (uint8_t)(v->vol_r >> 8), (uint8_t)(v->vol_r & 0xFF)};
    uint8_t cv[4] = {v->curr_vol[0], v->curr_vol[1], v->curr_vol[2],
                     v->curr_vol[3]};
    bool settled =
        (((((cv[0] == tgt[0]) && (cv[1] == tgt[1])) && (cv[2] == tgt[2])) &&
          (cv[3] == tgt[3])));
    const int32_t sg0 = (((flags & C352_FLG_PHASEFL) ? -1 : 1)),
                  sg1 = (((flags & C352_FLG_PHASEFR) ? -1 : 1)),
                  sg2 = (((flags & C352_FLG_PHASERL) ? -1 : 1));
    int32_t m0 = ((sg0 * cv[0])), m1 = ((sg1 * cv[1])), m2 = ((sg2 * cv[2])),
            m3 = ((sg1 * cv[3]));
    const int16_t *const mltab = c->mulaw;
    int32_t l_last = 0, r_last = 0;
    for (unsigned i = 0; (i < frames); (i++)) {
        const unsigned n = cnt[i];
        int32_t al = 0, ar = 0;
        for (unsigned k = 0; (k < n); (k++)) {
            const uint32_t next_counter = ((counter + freq));
            if ((next_counter & 0x10000u)) {
                last = sample;
                const int8_t b = (int8_t)(*(p++));
                sample = ((mulaw ? mltab[(b & 0xFF)] : ((int32_t)b * 256)));
                e = (((sample - last) >> 5));
            }
            if (((!settled) && ((next_counter ^ counter) & 0x18000u))) {
                for (unsigned q = 0; (q < 4u); (q++))
                    if ((cv[q] != tgt[q]))
                        cv[q] = (uint8_t)(cv[q] + ((cv[q] > tgt[q]) ? -1 : 1));
                settled = (((((cv[0] == tgt[0]) && (cv[1] == tgt[1])) &&
                             (cv[2] == tgt[2])) &&
                            (cv[3] == tgt[3])));
                m0 = ((sg0 * cv[0]));
                m1 = ((sg1 * cv[1]));
                m2 = ((sg2 * cv[2]));
                m3 = ((sg1 * cv[3]));
            }
            counter = ((next_counter & 0xFFFFu));
            if ((!mute)) {
                const int32_t s = ((
                    filter ? sample : (last + (((int32_t)counter * e) >> 11))));
                int32_t l = (((s * m0) >> 8)), r = (((s * m1) >> 8));
                if (rear) {
                    l += (((s * m2) >> 8));
                    r += (((s * m3) >> 8));
                }
                al += l;
                ar += r;
                l_last = l;
                r_last = r;
            }
        }
        sl[i] += al;
        sr[i] += ar;
    }
    if ((!mute)) {
        *last_l += l_last;
        *last_r += r_last;
    }
    v->counter = counter;
    v->sample = (int16_t)sample;
    v->last_sample = (int16_t)last;
    for (unsigned q = 0; (q < 4u); (q++))
        v->curr_vol[q] = cv[q];
}

// 1 声分の必要 PCM バイト列を PSRAM ROM から dst へ先読み展開する（順方向・非ノイズ・非 LINK・重なり無し。ループ折り返しも展開）
static bool c352_prefetch_voice(c352_t *c, c352_voice_t *v, uint32_t adv,
                                uint8_t *dst, uint32_t *end_pos,
                                uint8_t *lhist_out) {
    uint32_t p = v->pos;
    uint32_t rem = adv;
    uint8_t lhist = 0;
    const uint32_t mask = c->rom.mask;
    const bool loop = (((v->flags & C352_FLG_LOOP) != 0));
    const uint16_t w_end = v->wave_end, w_loop = v->wave_loop;
    const uint8_t *sd = v->sd;
    uint32_t ss = v->ss, slen = v->sl;
    while ((rem > 0u)) {
        const uint32_t addr = ((p & mask));
        uint32_t off = ((addr - ss));
        if ((!(sd && (off < slen)))) {
            sd = NULL;
            for (unsigned q = 0; (q < c->rom.nseg); (q++)) {
                const uint32_t o = ((addr - c->rom.seg[q].start));
                if ((o < c->rom.seg[q].len)) {
                    sd = c->rom.seg[q].data;
                    ss = c->rom.seg[q].start;
                    slen = c->rom.seg[q].len;
                    off = o;
                    break;
                }
            }
            if ((!sd))
                return false;
        }
        const uint32_t to_end =
            (((uint32_t)(w_end - (uint16_t)(p & 0xFFFFu)) & 0xFFFFu));
        const uint32_t to_last = (((slen - 1u) - off));
        if ((!loop)) {
            if (((rem > to_end) || ((rem - 1u) > to_last)))
                return false;
            memcpy(dst, (sd + off), rem);
            p += rem;
            rem = 0u;
        } else {
            uint32_t chunk = ((to_end + 1u));
            if ((chunk > rem))
                chunk = rem;
            if (((chunk - 1u) > to_last))
                chunk = ((to_last + 1u));
            memcpy(dst, (sd + off), chunk);
            dst += chunk;
            rem -= chunk;
            if ((chunk == (to_end + 1u))) {
                p = (((p & 0xFF0000u) | w_loop));
                lhist = 1u;
            } else {
                p += chunk;
            }
        }
    }
    v->sd = sd;
    v->ss = ss;
    v->sl = slen;
    *end_pos = p;
    *lhist_out = lhist;
    return true;
}

#define C352_BLOCK_MAX                                                         \
    128u // 呼び手の塊（vgm_engine.c の BLOCK）と同じ。作業場はスタック
#define C352_BULK_MAX                                                          \
    2560u // 全活性声分の PCM 一括先読み枠（スタック SRAM、2026-11-24）
static void c352_render_slow(int32_t *mix, unsigned frames);
void vgm_c352_render(int32_t *mix, unsigned frames) {
    if ((((!c352) || (!c352->rom.nseg)) || (!c352->rate)))
        return;
    c352_t *c = c352;
    c352_rom_check(c);
    bool noise = false;
    for (unsigned j = 0; (j < 32u); (j++))
        if (((c->v[j].flags & (C352_FLG_BUSY | C352_FLG_NOISE)) ==
             (C352_FLG_BUSY | C352_FLG_NOISE)))
            noise = true;
    // 声ごとにまとめて回す（2026-11-14: 32 声を毎標本走査すると SC0111S8 で負荷 88%・アンダーラン 3,412）。
    // 本来の速さが出力より遅い（1 フレームに 0 標本がある）・ノイズの声がある・塊が大きいときは今までの形
    if (((noise || (c->rate < VGM_RATE)) || (frames > C352_BLOCK_MAX))) {
        c352_render_slow(mix, frames);
        return;
    }
    uint8_t cnt[C352_BLOCK_MAX];
    int32_t sl[C352_BLOCK_MAX], sr[C352_BLOCK_MAX];
    uint32_t ticks = 0;
    const uint64_t out0 = c->out_pos, native0 = c->native_pos;
    for (unsigned i = 0; (i < frames); (i++)) {
        c->out_pos++;
        const uint64_t target = (((c->out_pos * (uint64_t)c->rate) / VGM_RATE));
        const uint64_t n = ((target - c->native_pos));
        if ((n > 255u)) {
            c->out_pos = out0;
            c->native_pos = native0;
            c352_render_slow(mix, frames);
            return;
        } // ありえない速さ（念のため）
        cnt[i] = (uint8_t)n;
        ticks += (uint32_t)n;
        c->native_pos = target;
        sl[i] = ((sr[i] = 0));
    }
    // 1) 全活性声の必要 PCM ROM データを bulk 枠単位でバッチ先読みし、各バッチを 100% SRAM 完結で並列合成（2026-11-24）。
    // 声数が多いサビで bulk（2.5KB）を超える場合も複数バッチへ分けて処理し、1 声ごとの MPU 関所停止（最大 32 回）を防ぐ
    uint8_t bulk[C352_BULK_MAX];
    int16_t pbuf_off[32];
    uint32_t pbuf_end[32];
    uint8_t pbuf_lhist[32];
    uint8_t vstate[32]; // 0: 未処理 / 1: 処理済み / 2: フォールバック要
    bool any_fallback = false;
    unsigned pending = 0;
    for (unsigned j = 0; (j < 32u); (j++)) {
        const c352_voice_t *v = (&c->v[j]);
        if ((!(v->flags & C352_FLG_BUSY))) {
            vstate[j] = 1u;
            continue;
        }
        if (((!c->rom_overlap) &&
             (!(v->flags &
                ((C352_FLG_NOISE | C352_FLG_REVERSE) | C352_FLG_LINK))))) {
            vstate[j] = 0u;
            pending++;
        } else {
            vstate[j] = 2u;
            any_fallback = true;
        }
    }
    int32_t last_l = 0, last_r = 0;
    // 先読み対象外の稀な声（逆再生・LINK 等）を先に処理しておき、以降は SRAM 完結フェーズで終える
    if (any_fallback) {
        for (unsigned j = 0; (j < 32u); (j++)) {
            if ((vstate[j] != 2u))
                continue;
            c352_voice_t *v = (&c->v[j]);
            if (c352_fast_ok(c, v))
                c352_fast(c, v, cnt, 0, frames, sl, sr, (&last_l), (&last_r));
            else
                c352_voice_block(c, v, cnt, 0, frames, frames, sl, sr,
                                 (&last_l), (&last_r));
            vstate[j] = 1u;
        }
    }
    while ((pending > 0u)) {
        uint32_t used = 0;
        unsigned batch = 0;
        for (unsigned j = 0; (j < 32u); (j++)) {
            pbuf_off[j] = -1;
            if ((vstate[j] != 0u))
                continue;
            c352_voice_t *v = (&c->v[j]);
            const uint32_t adv =
                (uint32_t)((((uint64_t)ticks * v->freq) + v->counter) >> 16);
            if ((adv == 0u)) {
                pbuf_off[j] = 0;
                pbuf_end[j] = v->pos;
                pbuf_lhist[j] = 0u;
                vstate[j] = 1u;
                pending--;
                batch++;
                continue;
            }
            if ((adv > C352_BULK_MAX)) {
                if (c352_fast_ok(c, v))
                    c352_fast(c, v, cnt, 0, frames, sl, sr, (&last_l),
                              (&last_r));
                else
                    c352_voice_block(c, v, cnt, 0, frames, frames, sl, sr,
                                     (&last_l), (&last_r));
                vstate[j] = 1u;
                pending--;
                continue;
            }
            if (((used + adv) > C352_BULK_MAX))
                continue; // 次バッチへ回す
            if (c352_prefetch_voice(c, v, adv, (bulk + used), (&pbuf_end[j]),
                                    (&pbuf_lhist[j]))) {
                pbuf_off[j] = (int16_t)used;
                used += adv;
                vstate[j] = 1u;
                pending--;
                batch++;
            } else {
                // 非ループ終端到達など事前展開対象外: この場で処理
                if (c352_fast_ok(c, v))
                    c352_fast(c, v, cnt, 0, frames, sl, sr, (&last_l),
                              (&last_r));
                else
                    c352_voice_block(c, v, cnt, 0, frames, frames, sl, sr,
                                     (&last_l), (&last_r));
                vstate[j] = 1u;
                pending--;
            }
        }
        if ((!batch))
            continue;
        c352_sram_phase(c);
        for (unsigned j = 0; (j < 32u); (j++)) {
            if ((pbuf_off[j] < 0))
                continue;
            c352_voice_t *v = (&c->v[j]);
            const uint8_t *p = ((bulk + pbuf_off[j]));
            if (c352_fast_ok(c, v))
                c352_fast_buf(v, p, cnt, frames, sl, sr, (&last_l), (&last_r));
            else
                c352_voice_block_buf(c, v, p, cnt, frames, sl, sr, (&last_l),
                                     (&last_r));
            v->pos = pbuf_end[j];
            if (pbuf_lhist[j])
                v->flags |= C352_FLG_LOOPHIST;
        }
    }
    for (unsigned i = 0; (i < frames); (i++)) {
        const unsigned n = cnt[i];
        int32_t al, ar;
        if ((n <= 1u)) {
            al = sl[i];
            ar = sr[i];
        } else if ((n == 2u)) {
            al = ((sl[i] / 2));
            ar = ((sr[i] / 2));
        } else {
            al = ((sl[i] / (int32_t)n));
            ar = ((sr[i] / (int32_t)n));
        }
        mix[(i * 2u)] += al;
        mix[((i * 2u) + 1u)] += ar;
    }
    c->cur_l = last_l;
    c->cur_r = last_r;
}

static void c352_render_slow(int32_t *mix, unsigned frames) {
    if ((((!c352) || (!c352->rom.nseg)) || (!c352->rate)))
        return;
    c352_t *c = c352;
    for (unsigned i = 0; (i < frames); (i++)) {
        // libvgm の Resmpl_Exec_LinearDown と同じ: 1 つの出力標本の間に作った
        // 本来の速さの標本を平均する（C352 は 85kHz など 44.1kHz より高い）。
        c->out_pos++;
        const uint64_t target = (((c->out_pos * (uint64_t)c->rate) / VGM_RATE));
        const uint64_t n = ((target - c->native_pos));
        int64_t sum_l = 0, sum_r = 0;
        if ((!n)) {
            sum_l = c->cur_l;
            sum_r = c->cur_r;
        } else {
            for (uint64_t k = 0; (k < n); (k++)) {
                c352_native_sample((&c->cur_l), (&c->cur_r));
                sum_l += c->cur_l;
                sum_r += c->cur_r;
            }
        }
        // 平均（n はふつう 1 か 2。64 ビットの割り算は M33 ではライブラリ呼び出しなので避ける。負の数も切り捨ては 0 の向き）
        int32_t al, ar;
        if ((n <= 1u)) {
            al = (int32_t)sum_l;
            ar = (int32_t)sum_r;
        } else if ((n == 2u)) {
            al = (int32_t)(sum_l / 2);
            ar = (int32_t)(sum_r / 2);
        } else {
            al = (((int32_t)sum_l / (int32_t)n));
            ar = (((int32_t)sum_r / (int32_t)n));
        }
        mix[(i * 2u)] += al;
        mix[((i * 2u) + 1u)] += ar;
        c->native_pos = target;
    }
}

void vgm_extra2_close(void) {
    if (oki6295) {
        vgm_rom_free((&oki6295->rom));
        vgm_free(oki6295);
        oki6295 = NULL;
    }
    if (k054539) {
        vgm_rom_free((&k054539->rom));
        if (k054539->ram)
            vgm_free(k054539->ram);
        vgm_free(k054539);
        k054539 = NULL;
    }
    if (c352) {
        vgm_rom_free((&c352->rom));
        vgm_free_fast(c352);
        c352 = NULL;
    }
}
