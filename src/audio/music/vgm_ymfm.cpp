// VGM の ymfm のチップ（2026-11-07）: YM2203（OPN）・YM2151（OPM）・YM2149（SSG）・YM2608（OPNA）。OPL 系は vgm_ymfm_opl.cpp（2026-11-13、別のオーバーレイ）。
// ymfm（BSD-3）はサブプロジェクト sgnano-audio の third_party/ymfm（FM の核をヒープなしにした手直しつき）。チップの本来の速さで作り、
// 44.1kHz へ線形に補間して混ぜる。置き場は vgm_alloc（エンジンのつなぎ口）から取って placement new で作る（malloc も静的な大きい領域も使わない）
#include "vgm_chips.h"

#include <new>
#include <stdint.h>
#include <string.h>

#include "ym2608_rhythm_rom.h"
#include "ymfm_misc.h"
#include "ymfm_opn.h"
#include "ymfm_ssg.h"
#include "ymfm_opn.cpp"                                 // OPN はここでまとめて組む: この ymfm は明示の実体化を持たず、opn_registers_base・fm_engine_base の
                                                         // 本体は ymfm_opn.cpp の中だけにある（組み立てでは ymfm_opn.cpp を別に組まない）

#ifdef SGNANO_OPN_FLASH_FALLBACK
#define vgm_opn_open        vgm_opn_fb_open
#define vgm_opn_write       vgm_opn_fb_write
#define vgm_opn_render      vgm_opn_fb_render
#define vgm_opn_set_ssg_pct vgm_opn_fb_set_ssg_pct
#define vgm_opn_ssg_pct     vgm_opn_fb_ssg_pct
#define vgm_ssg_open        vgm_opn_fb_ssg_open
#define vgm_ssg_write       vgm_opn_fb_ssg_write
#define vgm_ssg_set_stereo  vgm_opn_fb_ssg_set_stereo
#define vgm_ssg_render      vgm_opn_fb_ssg_render
#define vgm_ym2612_open     vgm_opn_fb_ym2612_open
#define vgm_ym2612_write    vgm_opn_fb_ym2612_write
#define vgm_ym2612_dac      vgm_opn_fb_ym2612_dac
#define vgm_ym2612_render   vgm_opn_fb_ym2612_render
#define vgm_ym2610_open     vgm_opn_fb_ym2610_open
#define vgm_ym2610_write    vgm_opn_fb_ym2610_write
#define vgm_ym2610_rom      vgm_opn_fb_ym2610_rom
#define vgm_ym2610_render   vgm_opn_fb_ym2610_render
#define vgm_ym2608_open     vgm_opn_fb_ym2608_open
#define vgm_ym2608_write    vgm_opn_fb_ym2608_write
#define vgm_ym2608_rom      vgm_opn_fb_ym2608_rom
#define vgm_ym2608_render   vgm_opn_fb_ym2608_render
#define vgm_ymfm_state      vgm_opn_fb_state
#define vgm_ymfm_close      vgm_opn_fb_close
#endif

namespace {

class null_intf : public ymfm::ymfm_interface {};    // タイマー・割り込み・外部メモリは使わない（VGM は書き込みだけ）

// 本来の速さ -> 44.1kHz（Q32 の位相で、前と今の標本の間を線形に）
struct resampler {
    uint64_t step = 0, phase = 0;                       // 出力 1 標本あたりに進む本来の標本（Q32）
    int32_t prev_l = 0, prev_r = 0, cur_l = 0, cur_r = 0;
    void init(uint32_t native) { step = ((uint64_t)native << 32) / VGM_RATE; phase = 0; }
};

// エンジンはこの呼び出しの間にチップへ書かないので、この呼び出しで要る本来の標本はまとめて作ってよい（時間はずれない）。
// 呼び出しの外へは作り置きしない（作り置きすると書き込みが遅れて効く。下の YM2203 の説明）
template <typename CHIP, typename F>
void render_resampled(CHIP &chip, resampler &rs, int32_t *mix, unsigned frames, F read_lr) {
    constexpr unsigned NB = 32;
    typename CHIP::output_data o[NB];
    unsigned have = 0, at = 0;
    uint64_t need = (rs.phase + rs.step * frames) >> 32;  // この呼び出しで進む本来の標本の数
    for (unsigned i = 0; i < frames; i++) {
        rs.phase += rs.step;
        while (rs.phase >= (1ull << 32)) {
            rs.phase -= 1ull << 32;
            if (at >= have) {
                have = need < NB ? (unsigned)need : NB;
                chip.generate(o, have);
                need -= have; at = 0;
            }
            rs.prev_l = rs.cur_l; rs.prev_r = rs.cur_r;
            read_lr(o[at++], rs.cur_l, rs.cur_r);
        }
        const int32_t f = (int32_t)(rs.phase >> 16);     // 0..65535
        mix[i * 2u]      += rs.prev_l + (int32_t)(((int64_t)(rs.cur_l - rs.prev_l) * f) >> 16);
        mix[i * 2u + 1u] += rs.prev_r + (int32_t)(((int64_t)(rs.cur_r - rs.prev_r) * f) >> 16);
    }
}

// YM2203 は sgnano-audio の sgn_fm を使わない（2026-11-07）: sgn_fm は本来の速さの音を 128 標本（4MHz で約 2.3ms）ずつ先に作り置きするので、
// 書き込みが最大 2.3ms 遅れて効き、短い間のキーオフ -> キーオンが同じ作り置きに収まって打ち直しが消えた（Ys II の 8 曲目でベースが抜けた）。
// ymfm の ym2203 も使わない（2026-11-08）: 最低の精度でもクロック / 24 で出力を作り、FM（クロック / 72）を 3 回くり返し、SSG をクロック / 16 で
// 回して 2:3 に直していた（Darius の 2 チップで実機の負荷 98%）。ここでは ymfm の部品を直に使い、FM はクロック / 72 で 1 回ずつ作って 44.1kHz へ補間、
// SSG は本来の速さで回して出力 1 標本ぶんを平均する。SSG は音量（レジスタ 8〜10）に 0 でない値が来るまで回さない（Darius は使わない）。
// レジスタの振り分け・プリスケーラ（0x2D〜0x2F）・FM の DAC の丸め（roundtrip_fp）は ymfm の ym2203 と同じ
#define OPN_SSG_PCT_DEFAULT 76                          // YM2203 の SSG（2026-11-08、ユーザー: 15% + さらに 10% 下げる）
static volatile uint32_t opn_ssg_pct = OPN_SSG_PCT_DEFAULT;
struct opn_t {
    using fm_engine = ymfm::fm_engine_base<ymfm::opn_registers>;
    null_intf intf;
    fm_engine fm{intf};
    ymfm::ssg_engine ssg{intf};
    uint32_t clock = 0;
    uint8_t  addr = 0;
    bool     ssg_on = false;
    uint64_t fm_step = 0, fm_phase = 0;                 // 出力 1 標本あたりに進む FM の標本（Q32）
    int32_t  fm_prev = 0, fm_cur = 0;
    uint64_t ssg_step = 0, ssg_phase = 0;               // 出力 1 標本あたりに進む SSG の標本（Q32、1 より大きい）
    void set_prescale(unsigned p) {
        fm.set_clock_prescale(p);
        ssg.prescale_changed();
        fm_step = ((uint64_t)(clock / (12u * p)) << 32) / VGM_RATE;   // FM の速さ = クロック / (12 * プリスケーラ)
        const uint32_t scale = p * 2u / 3u;                             // ym2203::ssg_effective_clock と同じ
        ssg_step = ((uint64_t)(clock * 2u / scale / 8u) << 32) / VGM_RATE;
    }
    void write(uint8_t reg, uint8_t data) {
        addr = reg;                                     // ym2203::write_address と同じ（プリスケーラの選択）
        if (reg == 0x2d) set_prescale(6);
        else if (reg == 0x2e && fm.clock_prescale() == 6) set_prescale(3);
        else if (reg == 0x2f) set_prescale(2);
        if (reg < 0x10) {
            ssg.write(reg & 0x0f, data);
            if (reg >= 8 && reg <= 10 && (data & 0x1f)) ssg_on = true;   // 音量か包絡線が付いた: これから回す
        } else fm.write(reg, data);
    }
    int32_t fm_sample() {
        fm_engine::output_data o;
        fm.clock(fm_engine::ALL_CHANNELS);
        fm.output(o.clear(), 0, 32767, fm_engine::ALL_CHANNELS);   // OPN は 14 ビット、途中で切らない
        o.roundtrip_fp();                               // DAC の 10.3 の浮動小数点へ丸めて戻す
        return o.data[0];
    }
    void render(int32_t *mix, unsigned frames) {
        for (unsigned i = 0; i < frames; i++) {
            fm_phase += fm_step;
            while (fm_phase >= (1ull << 32)) { fm_phase -= 1ull << 32; fm_prev = fm_cur; fm_cur = fm_sample(); }
            const int32_t f = (int32_t)(fm_phase >> 16);
            int32_t m = fm_prev + (int32_t)(((int64_t)(fm_cur - fm_prev) * f) >> 16);
            if (ssg_on) {                               // 出力 1 標本の間に進む SSG の標本を平均する（3 声を足す。ym2203 と同じ大きさ）
                ssg_phase += ssg_step;
                const unsigned n = (unsigned)(ssg_phase >> 32);
                ssg_phase &= 0xFFFFFFFFull;
                int32_t sum = 0;
                for (unsigned k = 0; k < n; k++) {
                    ymfm::ssg_engine::output_data so;
                    ssg.clock();
                    ssg.output(so);
                    sum += so.data[0] + so.data[1] + so.data[2];
                }
                if (n) m += (int32_t)(((int64_t)sum * opn_ssg_pct) / (100 * (int32_t)n));
            }
            mix[i * 2u] += m; mix[i * 2u + 1u] += m;    // モノラル
        }
    }
};
struct ssg_t {
    null_intf intf;
    ymfm::ym2149 chip{intf};
    resampler rs;
};

// YM2610 / YM2608 の ADPCM-A/B は外の ROM を読む。VGM のデータブロック（YM2610 = 0x82/0x83、YM2608 = 0x81）をここへ写す。
// YM2608 の ADPCM-A（リズム）は同梱の Tetorica ROM を指すだけなので、自分の置き場ではない（own_a = false）
class vgm_intf : public ymfm::ymfm_interface {
public:
    const uint8_t *rom_a = nullptr, *rom_b = nullptr;
    uint32_t size_a = 0, size_b = 0;
    bool own_a = false, own_b = false;
    uint8_t ymfm_external_read(ymfm::access_class type, uint32_t address) override {
        if (type == ymfm::ACCESS_ADPCM_A) return address < size_a ? rom_a[address] : 0;
        if (type == ymfm::ACCESS_ADPCM_B) return address < size_b ? rom_b[address] : 0;
        return 0;
    }
};
struct ym2612_t {
    null_intf intf;
    ymfm::ym2612 chip{intf};
    resampler rs;
};
struct ym2610_t {
    vgm_intf intf;
    ymfm::ym2610 *chip = nullptr;
    void *mem = nullptr;
    bool is_b = false;
    resampler rs;
};
struct ym2608_t {
    vgm_intf intf;
    ymfm::ym2608 *chip = nullptr;
    void *mem = nullptr;
    resampler rs;
};

opn_t *opn[2];
ssg_t *ssg[2];                                          // AY-3-8910 / YM2149（VGM の bit7 で 2 台目。2026-11-09）
ym2612_t *ym2612[2];                                    // YM2612 / YM3438（クロックの bit30 で 2 台目。2026-11-13、Moonwalker の System 18）
ym2610_t *ym2610;
ym2608_t *ym2608;

template <typename T> T *make() {
    void *m = vgm_alloc_fast((uint32_t)sizeof(T));      // よく触るので速い置き場（SRAM）を先に
    return m ? new (m) T() : nullptr;
}

// VGM の ROM/RAM のデータブロックを intf の ROM へ写す（YM2610 の 0x82/0x83、YM2608 の 0x81）。
// 自分で取った ROM だけを返す（YM2608 の ADPCM-A は同梱の ROM を指すので own = false）
static void rom_write(vgm_intf &in, bool b, uint32_t rom_size, uint32_t start, const uint8_t *data, uint32_t len) {
    if (!rom_size) return;
    const uint8_t **buf = b ? &in.rom_b : &in.rom_a;
    uint32_t *size = b ? &in.size_b : &in.size_a;
    bool *own = b ? &in.own_b : &in.own_a;
    if (!*buf) {
        uint8_t *p = static_cast<uint8_t *>(vgm_alloc(rom_size));
        if (!p) return;
        memset(p, 0, rom_size);
        *buf = p; *size = rom_size; *own = true;
    } else if (*size < rom_size) {
        if (!*own) return;                              // 同梱の ROM は置き換えない
        uint8_t *p = static_cast<uint8_t *>(vgm_alloc(rom_size));
        if (!p) return;
        memcpy(p, *buf, *size);                         // 前のブロックで書いた所を残す（2026-11-13 精査: 大きい ROM の頭が後から来ると消えた）
        memset(p + *size, 0, rom_size - *size);
        vgm_free(const_cast<uint8_t *>(*buf));
        *buf = p; *size = rom_size; *own = true;
    }
    if (start >= *size) return;
    if (len > *size - start) len = *size - start;
    memcpy(const_cast<uint8_t *>(*buf + start), data, len);
}

} // namespace

extern "C" {

bool vgm_opn_open(unsigned i, uint32_t clock) {
    if (i >= 2u) return false;
    if (!opn[i] && !(opn[i] = make<opn_t>())) return false;
    opn_t &o = *opn[i];
    o.fm.reset(); o.ssg.reset();
    o.clock = clock; o.addr = 0; o.ssg_on = false;
#ifdef VGM_SSG_ALWAYS
    o.ssg_on = true;                                    // 試し: 初めから回す（ymfm の ym2203 と位相をそろえて比べる）
#endif
    o.fm_phase = o.ssg_phase = 0; o.fm_prev = o.fm_cur = 0;
    o.set_prescale(6);                                  // 電源を入れたときは 6
    return true;
}
void vgm_opn_write(unsigned i, uint8_t reg, uint8_t data) {
    if (i >= 2u || !opn[i]) return;
    opn[i]->write(reg, data);
}
void vgm_opn_render(unsigned i, int32_t *mix, unsigned frames) {
    if (i >= 2u || !opn[i]) return;
    opn[i]->render(mix, frames);
}
void vgm_opn_set_ssg_pct(unsigned pct) {
    opn_ssg_pct = pct > 200u ? 200u : pct;
}
unsigned vgm_opn_ssg_pct(void) { return opn_ssg_pct; }

bool vgm_ssg_open(unsigned i, uint32_t clock) {
    if (i >= 2u) return false;
    if (!ssg[i] && !(ssg[i] = make<ssg_t>())) return false;
    ssg[i]->chip.reset();
    ssg[i]->rs = resampler();
    // ym2149::sample_rate() は clock/64 を返すが、generate() は 1 標本ごとに SSG を 1 回 clock するだけなので、
    // 本来の SSG の速さは clock/8。8 倍しないと YM2149 だけ音程が 8 倍低くなる（2026-11-08、Sorcerian の PSG）
    ssg[i]->rs.init(clock / (uint32_t)ymfm::ssg_engine::CLOCK_DIVIDER);
    return true;
}
void vgm_ssg_write(unsigned i, uint8_t reg, uint8_t data) {
    if (i >= 2u || !ssg[i]) return;
    ssg[i]->chip.write_address(reg);                    // ym2149::write の番地は 0 = アドレス・2 = データ（1 は何もしない。2026-11-07 に 1 へ書いて無音）
    ssg[i]->chip.write_data(data);
}
static uint8_t ssg_stereo[2] = { 0x3Fu, 0x3Fu };        // bit0-5 = A/B/C の左右（00 消す・01 左・10 右・11 中央）
void vgm_ssg_set_stereo(unsigned i, uint8_t mask) { if (i < 2u) ssg_stereo[i] = mask & 0x3Fu; }
void vgm_ssg_render(int32_t *mix, unsigned frames) {
    for (unsigned i = 0; i < 2u; i++) {
        if (!ssg[i]) continue;
        render_resampled(ssg[i]->chip, ssg[i]->rs, mix, frames, [i](const ymfm::ym2149::output_data &o, int32_t &l, int32_t &r) {
            l = r = 0;
            for (unsigned k = 0; k < 3u; k++) {
                const int32_t m = o.data[k];
                const unsigned mode = (ssg_stereo[i] >> (2u * k)) & 3u;
                if (mode == 1u) l += m;
                else if (mode == 2u) r += m;
                else if (mode == 3u) { l += m; r += m; }
            }
            l /= 3; r /= 3;                              // 3 声を足したときの大きさを据え置く
        });
    }
}

bool vgm_ym2612_open(unsigned i, uint32_t clock) {
    if (i >= 2u) return false;
    if (!ym2612[i] && !(ym2612[i] = make<ym2612_t>())) return false;
    ym2612[i]->chip.reset();
    ym2612[i]->rs = resampler();
    ym2612[i]->rs.init(ym2612[i]->chip.sample_rate(clock));
    return true;
}
void vgm_ym2612_write(unsigned i, unsigned port, uint8_t reg, uint8_t data) {
    if (i >= 2u || !ym2612[i]) return;
    if (port) { ym2612[i]->chip.write_address_hi(reg); ym2612[i]->chip.write_data_hi(data); }
    else { ym2612[i]->chip.write_address(reg); ym2612[i]->chip.write_data(data); }
}
void vgm_ym2612_dac(unsigned i, uint8_t data) {
    if (i >= 2u || !ym2612[i]) return;
    ym2612[i]->chip.write_address(0x2Au);
    ym2612[i]->chip.write_data(data);
}
void vgm_ym2612_render(unsigned i, int32_t *mix, unsigned frames) {
    if (i >= 2u || !ym2612[i]) return;
    render_resampled(ym2612[i]->chip, ym2612[i]->rs, mix, frames, [](const ymfm::ym2612::output_data &o, int32_t &l, int32_t &r) {
        l = o.data[0]; r = o.data[1];
    });
}

bool vgm_ym2610_open(uint32_t clock, bool is_b) {
    if (!ym2610 && !(ym2610 = make<ym2610_t>())) return false;
    if (ym2610->chip) {                                 // 開き直し（別の型になることがある）
        if (ym2610->is_b) static_cast<ymfm::ym2610b *>(ym2610->chip)->~ym2610b();
        else ym2610->chip->~ym2610();
        vgm_free_fast(ym2610->mem);
        ym2610->chip = nullptr; ym2610->mem = nullptr;
    }
    const uint32_t sz = (uint32_t)(is_b ? sizeof(ymfm::ym2610b) : sizeof(ymfm::ym2610));
    void *m = vgm_alloc_fast(sz);
    if (!m) return false;
    ym2610->mem = m; ym2610->is_b = is_b;
    if (is_b) ym2610->chip = new (m) ymfm::ym2610b(ym2610->intf);
    else ym2610->chip = new (m) ymfm::ym2610(ym2610->intf);
    ym2610->chip->set_fidelity(ymfm::OPN_FIDELITY_MED);   // 8MHz / 144 = 55.5kHz。MAX（500kHz）は重すぎる
    ym2610->chip->reset();
    ym2610->rs = resampler();
    ym2610->rs.init(ym2610->chip->sample_rate(clock));
    return true;
}
void vgm_ym2610_write(unsigned port, uint8_t reg, uint8_t data) {
    if (!ym2610 || !ym2610->chip) return;
    if (port) { ym2610->chip->write_address_hi(reg); ym2610->chip->write_data_hi(data); }
    else { ym2610->chip->write_address(reg); ym2610->chip->write_data(data); }
}
void vgm_ym2610_rom(uint8_t type, uint32_t rom_size, uint32_t start, const uint8_t *data, uint32_t len) {
    if (!ym2610) return;
    if (type == 0x82u) rom_write(ym2610->intf, false, rom_size, start, data, len);   // ADPCM-A
    else if (type == 0x83u) rom_write(ym2610->intf, true, rom_size, start, data, len);   // ADPCM-B
}
void vgm_ym2610_render(int32_t *mix, unsigned frames) {
    if (!ym2610 || !ym2610->chip) return;
    render_resampled(*ym2610->chip, ym2610->rs, mix, frames, [](const ymfm::ym2610::output_data &o, int32_t &l, int32_t &r) {
        l = o.data[0] + o.data[2];
        r = o.data[1] + o.data[2];
    });
}

bool vgm_ym2608_open(uint32_t clock) {
    if (!ym2608 && !(ym2608 = make<ym2608_t>())) return false;
    if (ym2608->chip) {                                 // 開き直し
        ym2608->chip->~ym2608();
        vgm_free_fast(ym2608->mem);
        ym2608->chip = nullptr; ym2608->mem = nullptr;
    }
    void *m = vgm_alloc_fast((uint32_t)sizeof(ymfm::ym2608));
    if (!m) return false;
    ym2608->mem = m;
    ym2608->chip = new (m) ymfm::ym2608(ym2608->intf);
    ym2608->intf.rom_a = ym2608_rhythm_rom;             // ADPCM-A（リズム）は同梱の Tetorica ROM
    ym2608->intf.size_a = (uint32_t)sizeof ym2608_rhythm_rom;
    ym2608->intf.own_a = false;
    ym2608->intf.rom_b = nullptr;                       // ADPCM-B は VGM のデータブロック 0x81
    ym2608->intf.size_b = 0;
    ym2608->intf.own_b = false;
    ym2608->chip->set_fidelity(ymfm::OPN_FIDELITY_MED); // 8MHz / 24 = 333kHz。MAX（1MHz）は重すぎる
    ym2608->chip->reset();
    ym2608->rs = resampler();
    ym2608->rs.init(ym2608->chip->sample_rate(clock));
    return true;
}
void vgm_ym2608_write(unsigned port, uint8_t reg, uint8_t data) {
    if (!ym2608 || !ym2608->chip) return;
    if (port) { ym2608->chip->write_address_hi(reg); ym2608->chip->write_data_hi(data); }
    else { ym2608->chip->write_address(reg); ym2608->chip->write_data(data); }
}
void vgm_ym2608_rom(uint8_t type, uint32_t rom_size, uint32_t start, const uint8_t *data, uint32_t len) {
    if (!ym2608 || type != 0x81u) return;               // DELTA-T（ADPCM-B）
    rom_write(ym2608->intf, true, rom_size, start, data, len);
}
void vgm_ym2608_render(int32_t *mix, unsigned frames) {
    if (!ym2608 || !ym2608->chip) return;
    render_resampled(*ym2608->chip, ym2608->rs, mix, frames, [](const ymfm::ym2608::output_data &o, int32_t &l, int32_t &r) {
        l = o.data[0] + o.data[2];                      // FM + ADPCM（L/R）と SSG（モノラル）
        r = o.data[1] + o.data[2];
    });
}

const void *vgm_ymfm_state(unsigned which) {
#ifdef SGNANO_OPN_FLASH_FALLBACK
    return which < 2u ? static_cast<const void *>(opn[which])
         : which == 3u ? static_cast<const void *>(ssg[0]) : which == 4u ? static_cast<const void *>(ym2612[0])
         : which == 5u ? static_cast<const void *>(ym2610) : which == 6u ? static_cast<const void *>(ssg[1])
         : which == 7u ? static_cast<const void *>(ym2608) : nullptr;
#else
    return which < 2u ? static_cast<const void *>(opn[which]) : which == 2u ? vgm_ymfm_opm_state()
         : which == 3u ? static_cast<const void *>(ssg[0]) : which == 4u ? static_cast<const void *>(ym2612[0])
         : which == 5u ? static_cast<const void *>(ym2610) : which == 6u ? static_cast<const void *>(ssg[1])
         : which == 7u ? static_cast<const void *>(ym2608) : vgm_ymfm_opl_state(which);   // 8〜10 は OPL（vgm_ymfm_opl.cpp）
#endif
}

void vgm_ymfm_close(void) {
    for (unsigned i = 0; i < 2u; i++)
        if (opn[i]) { opn[i]->~opn_t(); vgm_free_fast(opn[i]); opn[i] = nullptr; }
#ifndef SGNANO_OPN_FLASH_FALLBACK
    vgm_ymfm_opm_close();                               // OPM（動的 SRAM モジュール or フラッシュフォールバック）
#endif
    for (unsigned i = 0; i < 2u; i++) if (ssg[i]) { ssg[i]->~ssg_t(); vgm_free_fast(ssg[i]); ssg[i] = nullptr; }
    for (unsigned i = 0; i < 2u; i++) if (ym2612[i]) { ym2612[i]->~ym2612_t(); vgm_free_fast(ym2612[i]); ym2612[i] = nullptr; }
    if (ym2610) {
        if (ym2610->chip) {
            if (ym2610->is_b) static_cast<ymfm::ym2610b *>(ym2610->chip)->~ym2610b();
            else ym2610->chip->~ym2610();
            vgm_free_fast(ym2610->mem);
        }
        if (ym2610->intf.own_a) vgm_free(const_cast<uint8_t *>(ym2610->intf.rom_a));
        if (ym2610->intf.own_b) vgm_free(const_cast<uint8_t *>(ym2610->intf.rom_b));
        ym2610->~ym2610_t();
        vgm_free_fast(ym2610);
        ym2610 = nullptr;
    }
    if (ym2608) {
        if (ym2608->chip) {
            ym2608->chip->~ym2608();
            vgm_free_fast(ym2608->mem);
        }
        if (ym2608->intf.own_a) vgm_free(const_cast<uint8_t *>(ym2608->intf.rom_a));
        if (ym2608->intf.own_b) vgm_free(const_cast<uint8_t *>(ym2608->intf.rom_b));
        ym2608->~ym2608_t();
        vgm_free_fast(ym2608);
        ym2608 = nullptr;
    }
#ifndef SGNANO_OPN_FLASH_FALLBACK
    vgm_ymfm_opl_close();                               // OPL（別のオーバーレイ。開いていれば写してある）
#endif
}

} // extern "C"
