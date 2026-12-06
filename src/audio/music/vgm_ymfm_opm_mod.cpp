// 動的 SRAM ローダブルドライバー第 2 号: "ymfm.opm"（YM2151）モジュール本体（2026-11-27）。
// - src/mod/sgmod.ld で番地 0 ベースにリンクし、scripts/sgmod_pack.py で再配置可能イメージ化する。
// - ホスト（ファーム）とのやり取りは vgm_opm_host_t / vgm_opm_api_t 経由のみ（外部シンボル参照ゼロ）。
#include "mod/sgmod.h"
#include "vgm_opm_mod.h"

#include <new>
#include <stdint.h>
#include <string.h>

#include "ymfm_opm.h"

#define VGM_OUT_RATE 44100u

static const vgm_opm_host_t *g_host;

extern "C" {
void *vgm_alloc_fast(uint32_t bytes) { return g_host && g_host->alloc_fast ? g_host->alloc_fast(bytes) : nullptr; }
void  vgm_free_fast(void *p) { if (g_host && g_host->free_fast) g_host->free_fast(p); }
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

// 64bit 除算（libgcc 依存を避けるため最小のシフト減算: init 時 1 回のみ呼ぶ）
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

struct opm_t {
    null_intf intf;
    ymfm::ym2151 chip{intf};
    resampler rs;
};

static opm_t *opm;

template <typename T> T *make() {
    void *m = vgm_alloc_fast((uint32_t)sizeof(T));
    return m ? new (m) T() : nullptr;
}

static bool m_opm_open(uint32_t clock) {
    if (!opm && !(opm = make<opm_t>())) return false;
    opm->chip.reset();
    opm->rs = resampler();
    opm->rs.init(opm->chip.sample_rate(clock));
    return true;
}
static void m_opm_write(uint8_t reg, uint8_t data) {
    if (!opm) return;
    opm->chip.write(0, reg);
    opm->chip.write(1, data);
}
static void m_opm_render(int32_t *mix, unsigned frames) {
    if (!opm) return;
    render_resampled(opm->chip, opm->rs, mix, frames, [](const ymfm::ym2151::output_data &o, int32_t &l, int32_t &r) {
        l = o.data[0]; r = o.data[1];
    });
}
static const void *m_opm_state(void) {
    return static_cast<const void *>(opm);
}
static void m_opm_close(void) {
    if (opm) { opm->~opm_t(); vgm_free_fast(opm); opm = nullptr; }
}

} // namespace

extern "C" int ymfm_opm_mod_init(const sgmod_ctx_t *ctx, void *iface, uint32_t iface_size) {
    if (!ctx || !iface || iface_size < sizeof(vgm_opm_api_t)) return SGMOD_EINVAL;
    g_host = static_cast<const vgm_opm_host_t *>(ctx->host_api);
    vgm_opm_api_t *a = static_cast<vgm_opm_api_t *>(iface);
    a->opm_open   = m_opm_open;
    a->opm_write  = m_opm_write;
    a->opm_render = m_opm_render;
    a->state      = m_opm_state;
    a->close      = m_opm_close;
    return SGMOD_OK;
}

extern "C" __attribute__((section(".sgmod_header"), used))
const sgmod_hdr_t sgmod_header = {
    SGMOD_MAGIC,
    SGMOD_VERSION,
    SGMOD_KIND_AUDIO,
    SGMOD_F_SRAM_PREFER | SGMOD_F_FLASH_OK | SGMOD_F_REENTRANT,
    "ymfm.opm",
    0u, 0u, 0u,
    (uint32_t)(uintptr_t)&ymfm_opm_mod_init,
    { 0u, 0u },
    0u,
};
