// 動的 SRAM ローダブルドライバー第 3 号: "ymfm.opn"（YM2203 / YM2608 / YM2610 / YM2612 / YM2149 / AY-3-8910）モジュール本体（2026-11-27）。
// - src/mod/sgmod.ld で番地 0 ベースにリンクし、scripts/sgmod_pack.py で再配置可能イメージ化する。
// - ホスト（ファーム）とのやり取りは vgm_opn_host_t / vgm_opn_api_t 経由のみ（外部シンボル参照ゼロ）。
#include "mod/sgmod.h"
#include "vgm_opn_mod.h"

#include <new>
#include <stdint.h>
#include <string.h>

#include "ymfm_misc.h"
#include "ymfm_opn.h"
#include "ymfm_ssg.h"
#include "ymfm_opn.cpp"

#define VGM_OUT_RATE 44100u

static const vgm_opn_host_t *g_host;

extern "C" {
void *vgm_alloc_fast(uint32_t bytes) { return g_host && g_host->alloc_fast ? g_host->alloc_fast(bytes) : nullptr; }
void  vgm_free_fast(void *p) { if (g_host && g_host->free_fast) g_host->free_fast(p); }
void *vgm_alloc(uint32_t bytes) { return g_host && g_host->alloc ? g_host->alloc(bytes) : nullptr; }
void  vgm_free(void *p) { if (g_host && g_host->free) g_host->free(p); }
__attribute__((optimize("no-tree-loop-distribute-patterns")))
void *memset(void *dst, int c, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) { *p++ = (uint8_t)c; __asm__ volatile("" ::: "memory"); }
    return dst;
}
__attribute__((optimize("no-tree-loop-distribute-patterns")))
void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) { *d++ = *s++; __asm__ volatile("" ::: "memory"); }
    return dst;
}
void  __cxa_pure_virtual(void) { for (;;) {} }
}
void operator delete(void *) noexcept {}
void operator delete(void *, size_t) noexcept {}

namespace {

class null_intf : public ymfm::ymfm_interface {};

static uint64_t udiv64_32(uint64_t num, uint32_t den) {
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((num >> i) & 1ull);
        if (r >= den) { r -= den; q |= (1ull << i); }
    }
    return q;
}

struct resampler {
    uint64_t step = 0, phase = 0;
    int32_t prev_l = 0, prev_r = 0, cur_l = 0, cur_r = 0;
    void init(uint32_t native) { step = udiv64_32((uint64_t)native << 32, VGM_OUT_RATE); phase = 0; }
};

template <typename CHIP, typename F>
void render_resampled(CHIP &chip, resampler &rs, int32_t *mix, unsigned frames, F read_lr) {
    constexpr unsigned NB = 32;
    typename CHIP::output_data o[NB];
    unsigned have = 0, at = 0;
    uint64_t need = (rs.phase + rs.step * frames) >> 32;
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
        const int32_t f = (int32_t)(rs.phase >> 16);
        mix[i * 2u]      += rs.prev_l + (int32_t)(((int64_t)(rs.cur_l - rs.prev_l) * f) >> 16);
        mix[i * 2u + 1u] += rs.prev_r + (int32_t)(((int64_t)(rs.cur_r - rs.prev_r) * f) >> 16);
    }
}

#define OPN_SSG_PCT_DEFAULT 76
static volatile uint32_t opn_ssg_pct = OPN_SSG_PCT_DEFAULT;

struct opn_t {
    using fm_engine = ymfm::fm_engine_base<ymfm::opn_registers>;
    null_intf intf;
    fm_engine fm{intf};
    ymfm::ssg_engine ssg{intf};
    uint32_t clock = 0;
    uint8_t  addr = 0;
    bool     ssg_on = false;
    uint64_t fm_step = 0, fm_phase = 0;
    int32_t  fm_prev = 0, fm_cur = 0;
    uint64_t ssg_step = 0, ssg_phase = 0;
    void set_prescale(unsigned p) {
        fm.set_clock_prescale(p);
        ssg.prescale_changed();
        fm_step = udiv64_32((uint64_t)(clock / (12u * p)) << 32, VGM_OUT_RATE);
        const uint32_t scale = p * 2u / 3u;
        ssg_step = udiv64_32((uint64_t)(clock * 2u / scale / 8u) << 32, VGM_OUT_RATE);
    }
    void write(uint8_t reg, uint8_t data) {
        addr = reg;
        if (reg == 0x2d) set_prescale(6);
        else if (reg == 0x2e && fm.clock_prescale() == 6) set_prescale(3);
        else if (reg == 0x2f) set_prescale(2);
        if (reg < 0x10) {
            ssg.write(reg & 0x0f, data);
            if (reg >= 8 && reg <= 10 && (data & 0x1f)) ssg_on = true;
        } else fm.write(reg, data);
    }
    int32_t fm_sample() {
        fm_engine::output_data o;
        fm.clock(fm_engine::ALL_CHANNELS);
        fm.output(o.clear(), 0, 32767, fm_engine::ALL_CHANNELS);
        o.roundtrip_fp();
        return o.data[0];
    }
    void render(int32_t *mix, unsigned frames) {
        for (unsigned i = 0; i < frames; i++) {
            fm_phase += fm_step;
            while (fm_phase >= (1ull << 32)) { fm_phase -= 1ull << 32; fm_prev = fm_cur; fm_cur = fm_sample(); }
            const int32_t f = (int32_t)(fm_phase >> 16);
            int32_t m = fm_prev + (int32_t)(((int64_t)(fm_cur - fm_prev) * f) >> 16);
            if (ssg_on) {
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
                if (n) m += (sum * (int32_t)opn_ssg_pct) / (100 * (int32_t)n);
            }
            mix[i * 2u] += m; mix[i * 2u + 1u] += m;
        }
    }
};

struct ssg_t {
    null_intf intf;
    ymfm::ym2149 chip{intf};
    resampler rs;
};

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

static opn_t *opn[2];
static ssg_t *ssg[2];
static uint8_t ssg_stereo[2] = { 0x3Fu, 0x3Fu };
static ym2612_t *ym2612[2];
static ym2610_t *ym2610;
static ym2608_t *ym2608;

template <typename T> T *make() {
    void *m = vgm_alloc_fast((uint32_t)sizeof(T));
    return m ? new (m) T() : nullptr;
}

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
        if (!*own) return;
        uint8_t *p = static_cast<uint8_t *>(vgm_alloc(rom_size));
        if (!p) return;
        memcpy(p, *buf, *size);
        memset(p + *size, 0, rom_size - *size);
        vgm_free(const_cast<uint8_t *>(*buf));
        *buf = p; *size = rom_size; *own = true;
    }
    if (start >= *size) return;
    if (len > *size - start) len = *size - start;
    memcpy(const_cast<uint8_t *>(*buf + start), data, len);
}

static bool m_opn_open(unsigned i, uint32_t clock) {
    if (i >= 2u) return false;
    if (!opn[i] && !(opn[i] = make<opn_t>())) return false;
    opn_t &o = *opn[i];
    o.fm.reset(); o.ssg.reset();
    o.clock = clock; o.addr = 0; o.ssg_on = false;
    o.fm_phase = o.ssg_phase = 0; o.fm_prev = o.fm_cur = 0;
    o.set_prescale(6);
    return true;
}
static void m_opn_write(unsigned i, uint8_t reg, uint8_t data) {
    if (i < 2u && opn[i]) opn[i]->write(reg, data);
}
static void m_opn_render(unsigned i, int32_t *mix, unsigned frames) {
    if (i < 2u && opn[i]) opn[i]->render(mix, frames);
}
static void m_opn_set_ssg_pct(unsigned pct) { opn_ssg_pct = pct > 200u ? 200u : pct; }
static unsigned m_opn_ssg_pct(void) { return opn_ssg_pct; }

static bool m_ssg_open(unsigned i, uint32_t clock) {
    if (i >= 2u) return false;
    if (!ssg[i] && !(ssg[i] = make<ssg_t>())) return false;
    ssg[i]->chip.reset();
    ssg[i]->rs = resampler();
    ssg[i]->rs.init(clock / (uint32_t)ymfm::ssg_engine::CLOCK_DIVIDER);
    return true;
}
static void m_ssg_write(unsigned i, uint8_t reg, uint8_t data) {
    if (i >= 2u || !ssg[i]) return;
    ssg[i]->chip.write_address(reg);
    ssg[i]->chip.write_data(data);
}
static void m_ssg_set_stereo(unsigned i, uint8_t mask) { if (i < 2u) ssg_stereo[i] = mask & 0x3Fu; }
static void m_ssg_render(int32_t *mix, unsigned frames) {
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
            l /= 3; r /= 3;
        });
    }
}

static bool m_ym2612_open(unsigned i, uint32_t clock) {
    if (i >= 2u) return false;
    if (!ym2612[i] && !(ym2612[i] = make<ym2612_t>())) return false;
    ym2612[i]->chip.reset();
    ym2612[i]->rs = resampler();
    ym2612[i]->rs.init(ym2612[i]->chip.sample_rate(clock));
    return true;
}
static void m_ym2612_write(unsigned i, unsigned port, uint8_t reg, uint8_t data) {
    if (i >= 2u || !ym2612[i]) return;
    if (port) { ym2612[i]->chip.write_address_hi(reg); ym2612[i]->chip.write_data_hi(data); }
    else { ym2612[i]->chip.write_address(reg); ym2612[i]->chip.write_data(data); }
}
static void m_ym2612_dac(unsigned i, uint8_t data) {
    if (i >= 2u || !ym2612[i]) return;
    ym2612[i]->chip.write_address(0x2Au);
    ym2612[i]->chip.write_data(data);
}
static void m_ym2612_render(unsigned i, int32_t *mix, unsigned frames) {
    if (i >= 2u || !ym2612[i]) return;
    render_resampled(ym2612[i]->chip, ym2612[i]->rs, mix, frames, [](const ymfm::ym2612::output_data &o, int32_t &l, int32_t &r) {
        l = o.data[0]; r = o.data[1];
    });
}

static bool m_ym2610_open(uint32_t clock, bool is_b) {
    if (!ym2610 && !(ym2610 = make<ym2610_t>())) return false;
    if (ym2610->chip) {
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
    ym2610->chip->set_fidelity(ymfm::OPN_FIDELITY_MED);
    ym2610->chip->reset();
    ym2610->rs = resampler();
    ym2610->rs.init(ym2610->chip->sample_rate(clock));
    return true;
}
static void m_ym2610_write(unsigned port, uint8_t reg, uint8_t data) {
    if (!ym2610 || !ym2610->chip) return;
    if (port) { ym2610->chip->write_address_hi(reg); ym2610->chip->write_data_hi(data); }
    else { ym2610->chip->write_address(reg); ym2610->chip->write_data(data); }
}
static void m_ym2610_rom(uint8_t type, uint32_t rom_size, uint32_t start, const uint8_t *data, uint32_t len) {
    if (!ym2610) return;
    if (type == 0x82u) rom_write(ym2610->intf, false, rom_size, start, data, len);
    else if (type == 0x83u) rom_write(ym2610->intf, true, rom_size, start, data, len);
}
static void m_ym2610_render(int32_t *mix, unsigned frames) {
    if (!ym2610 || !ym2610->chip) return;
    render_resampled(*ym2610->chip, ym2610->rs, mix, frames, [](const ymfm::ym2610::output_data &o, int32_t &l, int32_t &r) {
        l = o.data[0] + o.data[2];
        r = o.data[1] + o.data[2];
    });
}

static bool m_ym2608_open(uint32_t clock) {
    if (!ym2608 && !(ym2608 = make<ym2608_t>())) return false;
    if (ym2608->chip) {
        ym2608->chip->~ym2608();
        vgm_free_fast(ym2608->mem);
        ym2608->chip = nullptr; ym2608->mem = nullptr;
    }
    void *m = vgm_alloc_fast((uint32_t)sizeof(ymfm::ym2608));
    if (!m) return false;
    ym2608->mem = m;
    ym2608->chip = new (m) ymfm::ym2608(ym2608->intf);
    ym2608->intf.rom_a = g_host ? g_host->ym2608_rhythm_rom : nullptr;
    ym2608->intf.size_a = g_host ? g_host->ym2608_rhythm_rom_size : 0u;
    ym2608->intf.own_a = false;
    ym2608->intf.rom_b = nullptr;
    ym2608->intf.size_b = 0;
    ym2608->intf.own_b = false;
    ym2608->chip->set_fidelity(ymfm::OPN_FIDELITY_MED);
    ym2608->chip->reset();
    ym2608->rs = resampler();
    ym2608->rs.init(ym2608->chip->sample_rate(clock));
    return true;
}
static void m_ym2608_write(unsigned port, uint8_t reg, uint8_t data) {
    if (!ym2608 || !ym2608->chip) return;
    if (port) { ym2608->chip->write_address_hi(reg); ym2608->chip->write_data_hi(data); }
    else { ym2608->chip->write_address(reg); ym2608->chip->write_data(data); }
}
static void m_ym2608_rom(uint8_t type, uint32_t rom_size, uint32_t start, const uint8_t *data, uint32_t len) {
    if (!ym2608 || type != 0x81u) return;
    rom_write(ym2608->intf, true, rom_size, start, data, len);
}
static void m_ym2608_render(int32_t *mix, unsigned frames) {
    if (!ym2608 || !ym2608->chip) return;
    render_resampled(*ym2608->chip, ym2608->rs, mix, frames, [](const ymfm::ym2608::output_data &o, int32_t &l, int32_t &r) {
        l = o.data[0] + o.data[2];
        r = o.data[1] + o.data[2];
    });
}

static const void *m_state(unsigned which) {
    return which < 2u ? static_cast<const void *>(opn[which])
         : which == 3u ? static_cast<const void *>(ssg[0])
         : which == 4u ? static_cast<const void *>(ym2612[0])
         : which == 5u ? static_cast<const void *>(ym2610)
         : which == 6u ? static_cast<const void *>(ssg[1])
         : which == 7u ? static_cast<const void *>(ym2608) : nullptr;
}

static void m_close(void) {
    for (unsigned i = 0; i < 2u; i++)
        if (opn[i]) { opn[i]->~opn_t(); vgm_free_fast(opn[i]); opn[i] = nullptr; }
    for (unsigned i = 0; i < 2u; i++)
        if (ssg[i]) { ssg[i]->~ssg_t(); vgm_free_fast(ssg[i]); ssg[i] = nullptr; }
    for (unsigned i = 0; i < 2u; i++)
        if (ym2612[i]) { ym2612[i]->~ym2612_t(); vgm_free_fast(ym2612[i]); ym2612[i] = nullptr; }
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
}

} // namespace

extern "C" int ymfm_opn_mod_init(const sgmod_ctx_t *ctx, void *iface, uint32_t iface_size) {
    if (!ctx || !iface || iface_size < sizeof(vgm_opn_api_t)) return SGMOD_EINVAL;
    g_host = static_cast<const vgm_opn_host_t *>(ctx->host_api);
    vgm_opn_api_t *a = static_cast<vgm_opn_api_t *>(iface);
    a->opn_open        = m_opn_open;
    a->opn_write       = m_opn_write;
    a->opn_render      = m_opn_render;
    a->opn_set_ssg_pct = m_opn_set_ssg_pct;
    a->opn_ssg_pct     = m_opn_ssg_pct;
    a->ssg_open        = m_ssg_open;
    a->ssg_write       = m_ssg_write;
    a->ssg_set_stereo  = m_ssg_set_stereo;
    a->ssg_render      = m_ssg_render;
    a->ym2612_open     = m_ym2612_open;
    a->ym2612_write    = m_ym2612_write;
    a->ym2612_dac      = m_ym2612_dac;
    a->ym2612_render   = m_ym2612_render;
    a->ym2610_open     = m_ym2610_open;
    a->ym2610_write    = m_ym2610_write;
    a->ym2610_rom      = m_ym2610_rom;
    a->ym2610_render   = m_ym2610_render;
    a->ym2608_open     = m_ym2608_open;
    a->ym2608_write    = m_ym2608_write;
    a->ym2608_rom      = m_ym2608_rom;
    a->ym2608_render   = m_ym2608_render;
    a->state           = m_state;
    a->close           = m_close;
    return SGMOD_OK;
}

extern "C" __attribute__((section(".sgmod_header"), used))
const sgmod_hdr_t sgmod_header = {
    SGMOD_MAGIC,
    SGMOD_VERSION,
    SGMOD_KIND_AUDIO,
    SGMOD_F_SRAM_PREFER | SGMOD_F_FLASH_OK | SGMOD_F_REENTRANT,
    "ymfm.opn",
    0u, 0u, 0u,
    (uint32_t)(uintptr_t)&ymfm_opn_mod_init,
    { 0u, 0u },
    0u,
};
