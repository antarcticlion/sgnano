// VGM の ymfm に無いチップ（2026-11-12、ユーザー指示）: C140 / FDS / HuC6280 / K051649。
// libvgm（BSD-3-Clause）の emu/cores の c140.c・np_nes_fds.c・c6280_mame.c・k051649.c を、
// 44.1kHz の標本を直接作る形に写した（どれも状態は vgm_alloc から取る）。
// 元の著作権: C140 = R. Belmont、HuC6280 = Charles MacDonald、K051649 = Bryan McPhail、
// FDS = NSFPlay 2.3 から Valley Bell が VGMPlay へ移植したもの。ライセンスは third_party/libvgm/LICENSE。
// C140 の ROM は VGM のデータブロック（型 0x8D）をそのまま指す（丸ごと入っていれば写さない）。
#include "vgm_chips.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define VGM_PI 3.14159265358979323846

// ---------------- C140（Namco の PCM 24 声） ----------------
#define C140_VOICES 24
#define C140_MODE_MULAW 0x08
#define C140_MODE_LOOP 0x10
#define C140_MODE_KEYON 0x80

typedef struct {
    int32_t ptoffset, pos, lastdt, prevdt, dltdt;
    uint32_t sample_start, sample_end, sample_loop;
    uint8_t key;
} c140_voice_t;

typedef struct {
    uint32_t clock;
    float pbase;
    uint8_t banking;
    vgm_rom_t rom;
    uint8_t reg[0x200];
    int16_t mulaw[256];
    c140_voice_t voi[C140_VOICES];
} c140_t;

static c140_t *c140;

static void c140_reset(void) {
    memset(c140->reg, 0, sizeof c140->reg);
    memset(c140->voi, 0, sizeof c140->voi);
}

bool vgm_c140_open(uint32_t clock, uint8_t banking) {
    if (((!c140) && (!(c140 = vgm_alloc(sizeof *c140)))))
        return false;
    memset(c140, 0, sizeof *c140);
    clock &= 0x3FFFFFFFu;
    if ((clock == 21390u))
        clock = 12288000u;
    else if ((clock < 1000000u))
        clock *= 576u;
    c140->clock = clock;
    c140->banking = banking;
    c140->pbase = ((((float)clock / 288.0f) / (float)VGM_RATE));
    for (unsigned i = 0; (i < 256); (i++)) {
        const uint8_t s1 = (uint8_t)(i & 7u);
        const uint8_t s2 = (uint8_t)(abs(((int)((int8_t)i) >> 3)) & 0x1Fu);
        int32_t v = (((0x80 << s1) & 0xFF00));
        v += (((int32_t)s2 << (s1 ? (s1 + 3u) : 4u)));
        if ((i & 0x80u))
            v = (-v);
        c140->mulaw[i] = (int16_t)v;
    }
    c140_reset();
    return true;
}

static uint32_t c140_find_sample(const c140_t *c, uint32_t adrs, uint8_t bank) {
    adrs = ((((uint32_t)bank * 0x10000u) + adrs));
    switch (c->banking) {
    case 0:
        return ((((adrs & 0x200000u) >> 2) | (adrs & 0x7FFFFu))); // System 2
    case 1:
        return ((((adrs & 0x300000u) >> 1) | (adrs & 0x7FFFFu))); // System 21
    case 3:
        return adrs; // linear
    default:
        return 0;
    }
}

void vgm_c140_rom(uint32_t rom_size, uint32_t start, const uint8_t *data,
                  uint32_t len) {
    if (c140)
        (void)vgm_rom_set((&c140->rom), rom_size, start, data, len);
}

void vgm_c140_write(uint16_t offset, uint8_t data) {
    if ((!c140))
        return;
    offset &= 0x1FFu;
    c140->reg[offset] = data;
    if ((offset >= 0x180u))
        return;
    c140_voice_t *v = (&c140->voi[(offset >> 4)]);
    if (((offset & 0xFu) != 0x5u))
        return;
    if ((data & C140_MODE_KEYON)) {
        const uint8_t *r = (&c140->reg[(offset & 0x1F0u)]);
        v->key = 1;
        v->ptoffset = 0;
        v->pos = 0;
        v->lastdt = 0;
        v->prevdt = 0;
        v->dltdt = 0;
        v->sample_loop = ((((uint32_t)r[10] << 8) | r[11]));
        v->sample_start = ((((uint32_t)r[6] << 8) | r[7]));
        v->sample_end = ((((uint32_t)r[8] << 8) | r[9]));
    } else
        v->key = 0;
}

void vgm_c140_render(int32_t *mix, unsigned frames) {
    if (((!c140) || (!c140->rom.nseg)))
        return;
    for (unsigned i = 0; (i < C140_VOICES); (i++)) {
        c140_voice_t *v = (&c140->voi[i]);
        if ((!v->key))
            continue;
        const uint8_t *r = (&c140->reg[(i * 16u)]);
        const uint32_t frequency = ((((uint32_t)r[2] << 8) | r[3]));
        if ((!frequency))
            continue;
        const int32_t delta = (int32_t)((float)frequency * c140->pbase);
        if ((!delta))
            continue;
        const int32_t sz = (int32_t)(v->sample_end - v->sample_start);
        if ((sz <= 0)) {
            v->key = 0;
            continue;
        }
        const uint8_t mode = r[5];
        const uint32_t sample_adr =
            c140_find_sample(c140, v->sample_start, r[4]);
        for (unsigned j = 0; (j < frames); (j++)) {
            v->ptoffset += delta;
            const uint32_t cnt = (((uint32_t)(v->ptoffset >> 16) & 0x7FFFu));
            v->ptoffset &= 0xFFFF;
            v->pos += (int32_t)cnt;
            if ((v->pos >= sz)) {
                if ((mode & C140_MODE_LOOP)) {
                    v->pos = (int32_t)(v->sample_loop - v->sample_start);
                    if (((v->pos < 0) || (v->pos >= sz)))
                        v->pos = 0;
                } else {
                    v->key = 0;
                    break;
                }
            }
            if (cnt) {
                v->prevdt = v->lastdt;
                const uint32_t o =
                    (((sample_adr + (uint32_t)v->pos) & c140->rom.mask));
                const uint8_t b = vgm_rom_read((&c140->rom), o);
                v->lastdt =
                    (((mode & C140_MODE_MULAW) ? c140->mulaw[b]
                                               : ((int32_t)(int8_t)b * 256)));
                v->dltdt = ((v->lastdt - v->prevdt));
            }
            const int32_t dt =
                (((int32_t)(((int64_t)v->dltdt * v->ptoffset) >> 16) +
                  v->prevdt));
            mix[(j * 2u)] += (((dt * r[1]) >> 9));        // r[1] = 左の音量
            mix[((j * 2u) + 1u)] += (((dt * r[0]) >> 9)); // r[0] = 右の音量
        }
    }
}

// ---------------- FDS（Ricoh の波形 1 声） ----------------
enum { FDS_EMOD = 0, FDS_EVOL = 1, FDS_TMOD = 0, FDS_TWAV = 1 };

typedef struct {
    uint32_t clock, rate;
    int32_t sm[2];
    int32_t fout;
    bool master_io;
    uint8_t master_vol;
    int32_t wave[2][64];
    uint32_t freq[2], phase[2];
    bool wav_write, wav_halt, env_halt, mod_halt;
    uint32_t mod_pos, mod_write_pos;
    bool env_mode[2], env_disable[2];
    uint32_t env_timer[2], env_speed[2], env_out[2], master_env_speed;
    int32_t rc_accum, rc_k, rc_l;
    uint32_t acc;
} fds_t;

static fds_t *fds;

// libvgm の NES_FDS_Render と同じ 8 ビット近似の大きさ（master_vol 0..3）
static const int32_t fds_master[4] = {372, 248, 186, 149};

static bool fds_write_addr(uint16_t adr, uint8_t val);

static void fds_set_rate(void) {
    const double leak = exp((((-2.0 * VGM_PI) * 2000.0) / (double)VGM_RATE));
    fds->rc_k = (int32_t)(leak * (double)(1 << 12));
    fds->rc_l = (((1 << 12) - fds->rc_k));
}

static void fds_reset(void) {
    fds->master_io = true;
    fds->master_vol = 0;
    fds->rc_accum = 0;
    for (unsigned i = 0; (i < 2u); (i++)) {
        memset(fds->wave[i], 0, sizeof fds->wave[i]);
        fds->freq[i] = 0;
        fds->phase[i] = 0;
    }
    fds->wav_write = false;
    fds->wav_halt = true;
    fds->env_halt = true;
    fds->mod_halt = true;
    fds->mod_pos = 0;
    fds->mod_write_pos = 0;
    for (unsigned i = 0; (i < 2u); (i++)) {
        fds->env_mode[i] = false;
        fds->env_disable[i] = true;
        fds->env_timer[i] = 0;
        fds->env_speed[i] = 0;
        fds->env_out[i] = 0;
    }
    fds->master_env_speed = 0xFF;
    // FDS の BIOS と同じ初期化
    (void)fds_write_addr(0x4023, 0x00);
    (void)fds_write_addr(0x4023, 0x83);
    (void)fds_write_addr(0x4080, 0x80);
    (void)fds_write_addr(0x408A, 0xE8);
    (void)fds_write_addr(0x4082, 0x00);
    (void)fds_write_addr(0x4083, 0x80);
    (void)fds_write_addr(0x4084, 0x80);
    (void)fds_write_addr(0x4085, 0x00);
    (void)fds_write_addr(0x4086, 0x00);
    (void)fds_write_addr(0x4087, 0x80);
    (void)fds_write_addr(0x4089, 0x00);
}

bool vgm_fds_open(uint32_t clock) {
    if (((!fds) && (!(fds = vgm_alloc(sizeof *fds)))))
        return false;
    memset(fds, 0, sizeof *fds);
    fds->clock = ((clock & 0x7FFFFFFFu));
    fds->rate = VGM_RATE;
    fds->sm[0] = ((fds->sm[1] = 128));
    fds_set_rate();
    fds_reset();
    return true;
}

static bool fds_write_addr(uint16_t adr, uint8_t val) {
    if ((adr == 0x4023)) {
        fds->master_io = (((val & 2u) != 0));
        return true;
    }
    if ((!fds->master_io))
        return false;
    if (((adr < 0x4040) || (adr > 0x408A)))
        return false;
    if ((adr < 0x4080)) { // 波形 RAM
        if (fds->wav_write)
            fds->wave[FDS_TWAV][(adr - 0x4040)] = ((val & 0x3F));
        return true;
    }
    switch ((adr & 0xFFu)) {
    case 0x80:
        fds->env_disable[FDS_EVOL] = (((val & 0x80u) != 0));
        fds->env_mode[FDS_EVOL] = (((val & 0x40u) != 0));
        fds->env_timer[FDS_EVOL] = 0;
        fds->env_speed[FDS_EVOL] = ((val & 0x3Fu));
        if (fds->env_disable[FDS_EVOL])
            fds->env_out[FDS_EVOL] = fds->env_speed[FDS_EVOL];
        return true;
    case 0x82:
        fds->freq[FDS_TWAV] = (((fds->freq[FDS_TWAV] & 0xF00u) | val));
        return true;
    case 0x83:
        fds->freq[FDS_TWAV] =
            (((fds->freq[FDS_TWAV] & 0x0FFu) | ((uint32_t)(val & 0x0Fu) << 8)));
        fds->wav_halt = (((val & 0x80u) != 0));
        fds->env_halt = (((val & 0x40u) != 0));
        if (fds->wav_halt)
            fds->phase[FDS_TWAV] = 0;
        if (fds->env_halt) {
            fds->env_timer[FDS_EMOD] = 0;
            fds->env_timer[FDS_EVOL] = 0;
        }
        return true;
    case 0x84:
        fds->env_disable[FDS_EMOD] = (((val & 0x80u) != 0));
        fds->env_mode[FDS_EMOD] = (((val & 0x40u) != 0));
        fds->env_timer[FDS_EMOD] = 0;
        fds->env_speed[FDS_EMOD] = ((val & 0x3Fu));
        if (fds->env_disable[FDS_EMOD])
            fds->env_out[FDS_EMOD] = fds->env_speed[FDS_EMOD];
        return true;
    case 0x85:
        fds->mod_pos = ((val & 0x7Fu));
        return true;
    case 0x86:
        fds->freq[FDS_TMOD] = (((fds->freq[FDS_TMOD] & 0xF00u) | val));
        return true;
    case 0x87:
        fds->freq[FDS_TMOD] =
            (((fds->freq[FDS_TMOD] & 0x0FFu) | ((uint32_t)(val & 0x0Fu) << 8)));
        fds->mod_halt = (((val & 0x80u) != 0));
        if (fds->mod_halt)
            fds->phase[FDS_TMOD] &= 0x3F0000u;
        return true;
    case 0x88:
        if (fds->mod_halt) {
            fds->wave[FDS_TMOD][((fds->phase[FDS_TMOD] >> 16) & 0x3Fu)] =
                ((val & 0x07));
            fds->phase[FDS_TMOD] =
                (((fds->phase[FDS_TMOD] + 0x010000u) & 0x3FFFFFu));
            fds->wave[FDS_TMOD][((fds->phase[FDS_TMOD] >> 16) & 0x3Fu)] =
                ((val & 0x07));
            fds->phase[FDS_TMOD] =
                (((fds->phase[FDS_TMOD] + 0x010000u) & 0x3FFFFFu));
            fds->mod_write_pos = ((fds->phase[FDS_TMOD] >> 16));
        }
        return true;
    case 0x89:
        fds->wav_write = (((val & 0x80u) != 0));
        fds->master_vol = ((val & 0x03u));
        return true;
    case 0x8A:
        fds->master_env_speed = val;
        fds->env_timer[FDS_EMOD] = 0;
        fds->env_timer[FDS_EVOL] = 0;
        return true;
    default:
        return false;
    }
}

void vgm_fds_write(uint8_t reg, uint8_t data) {
    if (fds)
        (void)fds_write_addr((uint16_t)(0x4000u | reg), data);
}

static void fds_tick(uint32_t clocks) {
    if ((((!fds->env_halt) && (!fds->wav_halt)) && fds->master_env_speed)) {
        for (unsigned i = 0; (i < 2u); (i++)) {
            if (fds->env_disable[i])
                continue;
            fds->env_timer[i] += clocks;
            const uint32_t period =
                ((((fds->env_speed[i] + 1u) * fds->master_env_speed) << 3));
            while ((period && (fds->env_timer[i] >= period))) {
                if (fds->env_mode[i]) {
                    if ((fds->env_out[i] < 32u))
                        fds->env_out[i]++;
                } else if (fds->env_out[i])
                    fds->env_out[i]--;
                fds->env_timer[i] -= period;
            }
        }
    }
    if ((!fds->mod_halt)) {
        const uint32_t start_pos = ((fds->phase[FDS_TMOD] >> 16));
        fds->phase[FDS_TMOD] += ((clocks * fds->freq[FDS_TMOD]));
        const uint32_t end_pos = ((fds->phase[FDS_TMOD] >> 16));
        fds->phase[FDS_TMOD] &= 0x3FFFFFu;
        for (uint32_t p = start_pos; (p < end_pos); (p++)) {
            const int32_t wv = fds->wave[FDS_TMOD][(p & 0x3Fu)];
            if ((wv == 4))
                fds->mod_pos = 0;
            else {
                static const int32_t bias[8] = {0, 1, 2, 4, 0, -4, -2, -1};
                fds->mod_pos =
                    (((fds->mod_pos + (uint32_t)bias[(wv & 7u)]) & 0x7Fu));
            }
        }
    }
    if ((!fds->wav_halt)) {
        int32_t mod = 0;
        if ((fds->env_out[FDS_EMOD] != 0)) {
            const int32_t pos =
                (((fds->mod_pos < 64u) ? (int32_t)fds->mod_pos
                                       : ((int32_t)fds->mod_pos - 128)));
            int32_t temp = ((pos * (int32_t)fds->env_out[FDS_EMOD]));
            const int32_t rem = ((temp & 0x0F));
            temp >>= 4;
            if (((rem > 0) && ((temp & 0x80) == 0)))
                temp += (((pos < 0) ? -1 : 2));
            while ((temp >= 192))
                temp -= 256;
            while ((temp < -64))
                temp += 256;
            temp = (((int32_t)fds->freq[FDS_TWAV] * temp));
            const int32_t rem2 = ((temp & 0x3F));
            temp >>= 6;
            if ((rem2 >= 32))
                temp++;
            mod = temp;
        }
        const int32_t f = (((int32_t)fds->freq[FDS_TWAV] + mod));
        fds->phase[FDS_TWAV] =
            (((fds->phase[FDS_TWAV] + (clocks * (uint32_t)f)) & 0x3FFFFFu));
    }
    int32_t vol = (int32_t)fds->env_out[FDS_EVOL];
    if ((vol > 32))
        vol = 32;
    if ((!fds->wav_write))
        fds->fout = ((
            fds->wave[FDS_TWAV][((fds->phase[FDS_TWAV] >> 16) & 0x3Fu)] * vol));
}

void vgm_fds_render(int32_t *mix, unsigned frames) {
    if ((!fds))
        return;
    for (unsigned i = 0; (i < frames); (i++)) {
        fds->acc += fds->clock;
        const uint32_t clocks = ((fds->acc / VGM_RATE));
        fds->acc %= VGM_RATE;
        fds_tick(clocks);
        int32_t v = (((fds->fout * fds_master[(fds->master_vol & 3u)]) >> 8));
        const int32_t rc_out =
            ((((fds->rc_accum * fds->rc_k) + (v * fds->rc_l)) >> 12));
        fds->rc_accum = rc_out;
        mix[(i * 2u)] += (((rc_out * fds->sm[0]) >> 5));
        mix[((i * 2u) + 1u)] += (((rc_out * fds->sm[1]) >> 5));
    }
}

// ---------------- HuC6280（PC エンジンの波形 6 声） ----------------
typedef struct {
    uint16_t frequency;
    uint8_t control, balance;
    uint8_t waveform[32];
    uint8_t index;
    int16_t dda;
    uint8_t noise_control;
    uint32_t noise_counter, noise_seed, counter;
} huc_channel_t;

typedef struct {
    uint8_t select, balance, lfo_frequency, lfo_control;
    huc_channel_t channel[8];
    int16_t volume_table[32];
    uint32_t noise_freq_tab[32];
    uint32_t wave_freq_tab[4096];
} huc_t;

static huc_t *huc;

bool vgm_huc6280_open(uint32_t clock) {
    if (((!huc) && (!(huc = vgm_alloc(sizeof *huc)))))
        return false;
    memset(huc, 0, sizeof *huc);
    clock &= 0x3FFFFFFFu;
    const double clk = (double)clock;
    for (int i = 0; (i < 4096); (i++)) {
        const double step =
            ((((clk / (double)VGM_RATE) * 4096.0) / (double)(i + 1)));
        huc->wave_freq_tab[((1 + i) & 0xFFF)] = (uint32_t)step;
    }
    for (int i = 0; (i < 32); (i++)) {
        const double step =
            ((((clk / (double)VGM_RATE) * 32.0) / (double)(i + 1)));
        huc->noise_freq_tab[i] = (uint32_t)step;
    }
    double level = (((65536.0 / 6.0) / 32.0));
    const double step = ((48.0 / 32.0));
    for (int i = 0; (i < 31); (i++)) {
        huc->volume_table[i] = (int16_t)level;
        level /= pow(10.0, (step / 20.0));
    }
    huc->volume_table[31] = 0;
    for (unsigned i = 0; (i < 8u); (i++))
        huc->channel[i].noise_seed = 1;
    return true;
}

void vgm_huc6280_write(uint8_t offset, uint8_t data) {
    if ((!huc))
        return;
    huc_channel_t *chan = (&huc->channel[(huc->select & 7u)]);
    switch ((offset & 0x0Fu)) {
    case 0x00:
        huc->select = ((data & 0x07u));
        break;
    case 0x01:
        huc->balance = data;
        break;
    case 0x02:
        chan->frequency = (uint16_t)((chan->frequency & 0x0F00u) | data);
        chan->frequency &= 0x0FFFu;
        break;
    case 0x03:
        chan->frequency =
            (uint16_t)((chan->frequency & 0x00FFu) | ((uint16_t)data << 8));
        chan->frequency &= 0x0FFFu;
        break;
    case 0x04:
        if (((chan->control & 0x40u) && (!(data & 0x40u))))
            chan->index = 0;
        if (((!(chan->control & 0x80u)) && (data & 0x80u)))
            chan->counter = 0;
        chan->control = data;
        break;
    case 0x05:
        chan->balance = data;
        break;
    case 0x06:
        if ((chan->control & 0x40u))
            chan->dda = (int16_t)(data & 0x1Fu);
        else {
            chan->waveform[(chan->index & 0x1Fu)] = ((data & 0x1Fu));
            if ((!(chan->control & 0x80u)))
                chan->index = (uint8_t)((chan->index + 1u) & 0x1Fu);
        }
        break;
    case 0x07:
        chan->noise_control = data;
        break;
    case 0x08:
        huc->lfo_frequency = data;
        break;
    case 0x09:
        huc->lfo_control = data;
        break;
    default:
        break;
    }
}

void vgm_huc6280_render(int32_t *mix, unsigned frames) {
    if ((!huc))
        return;
    static const uint8_t scale_tab[16] = {0x00, 0x03, 0x05, 0x07, 0x09, 0x0B,
                                          0x0D, 0x0F, 0x10, 0x13, 0x15, 0x17,
                                          0x19, 0x1B, 0x1D, 0x1F};
    const uint8_t lmal = scale_tab[((huc->balance >> 4) & 0x0Fu)];
    const uint8_t rmal = scale_tab[(huc->balance & 0x0Fu)];
    for (unsigned ch = 0; (ch < 6u); (ch++)) {
        huc_channel_t *chan = (&huc->channel[ch]);
        if ((!(chan->control & 0x80u)))
            continue;
        const uint8_t lal = scale_tab[((chan->balance >> 4) & 0x0Fu)];
        const uint8_t ral = scale_tab[(chan->balance & 0x0Fu)];
        const uint8_t al = ((chan->control & 0x1Fu));
        int vll = ((((0x1F - lmal) + (0x1F - al)) + (0x1F - lal)));
        int vlr = ((((0x1F - rmal) + (0x1F - al)) + (0x1F - ral)));
        if ((vll > 0x1F))
            vll = 0x1F;
        if ((vlr > 0x1F))
            vlr = 0x1F;
        const int32_t gl = huc->volume_table[vll];
        const int32_t gr = huc->volume_table[vlr];
        if (((ch >= 4u) && (chan->noise_control & 0x80u))) {
            const uint32_t step =
                huc->noise_freq_tab[((chan->noise_control & 0x1Fu) ^ 0x1Fu)];
            for (unsigned i = 0; (i < frames); (i++)) {
                const int32_t data = (((chan->noise_seed & 1u) ? 0x1F : 0));
                chan->noise_counter += step;
                if ((chan->noise_counter >= 0x800u)) {
                    const uint32_t seed = chan->noise_seed;
                    const uint32_t feedback =
                        ((((((seed ^ (seed >> 1)) ^ (seed >> 11)) ^
                            (seed >> 12)) ^
                           (seed >> 17)) &
                          1u));
                    chan->noise_seed =
                        (((chan->noise_seed >> 1) ^ (feedback << 17)));
                }
                chan->noise_counter &= 0x7FFu;
                mix[(i * 2u)] += ((gl * (data - 16)));
                mix[((i * 2u) + 1u)] += ((gr * (data - 16)));
            }
        } else if ((chan->control & 0x40u)) {
            for (unsigned i = 0; (i < frames); (i++)) {
                mix[(i * 2u)] += ((gl * (chan->dda - 16)));
                mix[((i * 2u) + 1u)] += ((gr * (chan->dda - 16)));
            }
        } else if (((huc->lfo_control & 3u) && (ch < 2u))) {
            if ((ch == 0u)) {
                huc_channel_t *src = (&huc->channel[1]);
                huc_channel_t *dst = (&huc->channel[0]);
                const uint16_t lfo_step = src->frequency;
                for (unsigned i = 0; (i < frames); (i++)) {
                    uint32_t step = dst->frequency;
                    if ((huc->lfo_control & 0x80u))
                        src->counter = 0;
                    else {
                        const int lfooffset = (((src->counter >> 12) & 0x1Fu));
                        const int32_t lfo_data = src->waveform[lfooffset];
                        src->counter += huc->wave_freq_tab[(
                            (lfo_step * huc->lfo_frequency) & 0xFFFu)];
                        src->counter &= 0x1FFFFu;
                        src->index = (uint8_t)((src->counter >> 12) & 0x1Fu);
                        step += (uint32_t)((lfo_data - 16)
                                           << (((huc->lfo_control & 3u) - 1u)
                                               << 1));
                    }
                    const uint8_t offs = (((dst->counter >> 12) & 0x1Fu));
                    const int32_t data = dst->waveform[offs];
                    dst->counter += huc->wave_freq_tab[(step & 0xFFFu)];
                    dst->counter &= 0x1FFFFu;
                    dst->index = (uint8_t)((dst->counter >> 12) & 0x1Fu);
                    mix[(i * 2u)] += ((gl * (data - 16)));
                    mix[((i * 2u) + 1u)] += ((gr * (data - 16)));
                }
            }
        } else {
            const uint32_t step =
                huc->wave_freq_tab[(chan->frequency & 0xFFFu)];
            for (unsigned i = 0; (i < frames); (i++)) {
                const uint8_t offs = (((chan->counter >> 12) & 0x1Fu));
                const int32_t data = chan->waveform[offs];
                chan->counter += step;
                chan->counter &= 0x1FFFFu;
                chan->index = (uint8_t)((chan->counter >> 12) & 0x1Fu);
                mix[(i * 2u)] += ((gl * (data - 16)));
                mix[((i * 2u) + 1u)] += ((gr * (data - 16)));
            }
        }
    }
}

// ---------------- K051649（コナミ SCC の波形 5 声） ----------------
typedef struct {
    uint32_t counter;
    int32_t frequency;
    uint8_t volume, key;
    int8_t waveram[32];
} k051_channel_t;

typedef struct {
    k051_channel_t ch[5];
    uint32_t clock;
    uint8_t test, cur_reg, mode_plus;
} k051_t;

static k051_t *k051;

bool vgm_k051649_open(uint32_t clock, bool plus) {
    if (((!k051) && (!(k051 = vgm_alloc(sizeof *k051)))))
        return false;
    memset(k051, 0, sizeof *k051);
    k051->clock = ((clock & 0x3FFFFFFFu));
    k051->mode_plus = ((plus ? 1u : 0u));
    return true;
}

static void k051_waveform_w(uint8_t offset, uint8_t data) {
    if ((k051->test & 0x40u))
        return;
    if ((offset >= 0x60u)) {
        k051->ch[3].waveram[(offset & 0x1Fu)] = (int8_t)data;
        k051->ch[4].waveram[(offset & 0x1Fu)] = (int8_t)data;
    } else
        k051->ch[(offset >> 5)].waveram[(offset & 0x1Fu)] = (int8_t)data;
}

static void k052539_waveform_w(uint8_t offset, uint8_t data) {
    if (((k051->test & 0x40u) || ((offset >> 5) >= 5u)))
        return; // 5 声ぶん（0xA0 から先は外。2026-11-13 精査）
    k051->ch[(offset >> 5)].waveram[(offset & 0x1Fu)] = (int8_t)data;
}

static void k051_frequency_w(uint8_t offset, uint8_t data) {
    const uint8_t hi = ((offset & 1u));
    if (((offset >> 1) >= 5u))
        return;
    k051_channel_t *c = (&k051->ch[(offset >> 1)]);
    if (hi)
        c->frequency =
            (((c->frequency & 0x0FF) | (((int32_t)data << 8) & 0xF00)));
    else
        c->frequency = (((c->frequency & 0xF00) | data));
    c->counter &= 0xFFFF0000u;
    if ((k051->test & 0x20u))
        c->counter = (~0u);
    else if ((c->frequency < 9))
        c->counter |= 0xFFFFu;
}

static void k051_w(uint8_t offset, uint8_t data) {
    if ((!(offset & 1u))) {
        k051->cur_reg = data;
        return;
    }
    switch ((offset >> 1)) {
    case 0x00:
    case 0x04:
        if (k051->mode_plus)
            k052539_waveform_w(k051->cur_reg, data);
        else
            k051_waveform_w(k051->cur_reg, data);
        break;
    case 0x01:
        k051_frequency_w(k051->cur_reg, data);
        break;
    case 0x02:
        if (((k051->cur_reg & 7u) < 5u))
            k051->ch[(k051->cur_reg & 7u)].volume = ((data & 0x0Fu));
        break;
    case 0x03:
        for (unsigned i = 0; (i < 5u); (i++)) {
            k051->ch[i].key = ((data & 1u));
            data >>= 1;
        }
        break;
    case 0x05:
        k051->test = data;
        break;
    default:
        break;
    }
}

void vgm_k051649_write(uint8_t port, uint8_t reg, uint8_t data) {
    if ((!k051))
        return;
    k051_w((uint8_t)(port << 1), reg);
    k051_w((uint8_t)((port << 1) | 1u), data);
}

void vgm_k051649_render(int32_t *mix, unsigned frames) {
    if ((!k051))
        return;
    for (unsigned j = 0; (j < 5u); (j++)) {
        k051_channel_t *c = (&k051->ch[j]);
        if ((c->frequency <= 8))
            continue;
        const double step_d =
            ((((double)k051->clock * 65536.0) /
              ((((double)c->frequency + 1.0) * (double)VGM_RATE) / 2.0)));
        const uint32_t step = (uint32_t)(step_d + 0.5);
        if ((!step))
            continue;
        for (unsigned i = 0; (i < frames); (i++)) {
            c->counter += step;
            if (c->key) {
                const uint32_t offs = (((c->counter >> 16) & 0x1Fu));
                int32_t smpl = (((int32_t)c->waveram[offs] * c->volume));
                smpl >>= 4;
                mix[(i * 2u)] += ((smpl * 32));
                mix[((i * 2u) + 1u)] += ((smpl * 32));
            }
        }
    }
}

void vgm_extra_close(void) {
    if (c140) {
        vgm_rom_free((&c140->rom));
        vgm_free(c140);
        c140 = NULL;
    }
    if (fds) {
        vgm_free(fds);
        fds = NULL;
    }
    if (huc) {
        vgm_free(huc);
        huc = NULL;
    }
    if (k051) {
        vgm_free(k051);
        k051 = NULL;
    }
}
