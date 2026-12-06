// 動的 SRAM ローダブルドライバー第 1 号: "ymfm.opl" モジュール本体（2026-11-27）。
// - src/mod/sgmod.ld で番地 0 ベースにリンクし、scripts/sgmod_pack.py で再配置可能イメージ化する。
// - ホスト（ファーム）とのやり取りは vgm_opl_host_t / vgm_opl_api_t 経由のみ（外部シンボル参照ゼロ）。
#include "mod/sgmod.h"
#include "vgm_opl_mod.h"

#include <new>
#include <stdint.h>
#include <string.h>

#include "ymfm_opl.h"

#define VGM_OUT_RATE 44100u

static const vgm_opl_host_t *g_host;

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

template <typename CHIP>
struct opl_t {
    null_intf intf;
    CHIP chip{intf};
    resampler rs;
};

static opl_t<ymfm::ym3526> *ym3526;
static opl_t<ymfm::ym3812> *ym3812;
static opl_t<ymfm::ymf262> *ymf262;

template <typename T> T *make() {
    void *m = vgm_alloc_fast((uint32_t)sizeof(T));
    return m ? new (m) T() : nullptr;
}

static bool m_ym3526_open(uint32_t clock) {
    if (!ym3526 && !(ym3526 = make<opl_t<ymfm::ym3526>>())) return false;
    ym3526->chip.reset(); ym3526->rs = resampler();
    ym3526->rs.init(ym3526->chip.sample_rate(clock));
    return true;
}
static void m_ym3526_write(uint8_t reg, uint8_t data) {
    if (!ym3526) return;
    ym3526->chip.write(0, reg); ym3526->chip.write(1, data);
}
static void m_ym3526_render(int32_t *mix, unsigned frames) {
    if (!ym3526) return;
    render_resampled(ym3526->chip, ym3526->rs, mix, frames, [](const ymfm::ym3526::output_data &o, int32_t &l, int32_t &r) {
        l = r = o.data[0];
    });
}

static bool m_ym3812_open(uint32_t clock) {
    if (!ym3812 && !(ym3812 = make<opl_t<ymfm::ym3812>>())) return false;
    ym3812->chip.reset(); ym3812->rs = resampler();
    ym3812->rs.init(ym3812->chip.sample_rate(clock));
    return true;
}
static void m_ym3812_write(uint8_t reg, uint8_t data) {
    if (!ym3812) return;
    ym3812->chip.write(0, reg); ym3812->chip.write(1, data);
}
static void m_ym3812_render(int32_t *mix, unsigned frames) {
    if (!ym3812) return;
    render_resampled(ym3812->chip, ym3812->rs, mix, frames, [](const ymfm::ym3812::output_data &o, int32_t &l, int32_t &r) {
        l = r = o.data[0];
    });
}

static bool m_ymf262_open(uint32_t clock) {
    if (!ymf262 && !(ymf262 = make<opl_t<ymfm::ymf262>>())) return false;
    ymf262->chip.reset(); ymf262->rs = resampler();
    ymf262->rs.init(ymf262->chip.sample_rate(clock));
    return true;
}
static void m_ymf262_write(unsigned port, uint8_t reg, uint8_t data) {
    if (!ymf262) return;
    ymf262->chip.write(port ? 2u : 0u, reg); ymf262->chip.write(port ? 3u : 1u, data);
}
static void m_ymf262_render(int32_t *mix, unsigned frames) {
    if (!ymf262) return;
    render_resampled(ymf262->chip, ymf262->rs, mix, frames, [](const ymfm::ymf262::output_data &o, int32_t &l, int32_t &r) {
        l = o.data[0]; r = o.data[1];
    });
}

static const void *m_state(unsigned which) {
    return which == 8u ? static_cast<const void *>(ym3812)
         : which == 9u ? static_cast<const void *>(ym3526)
         : which == 10u ? static_cast<const void *>(ymf262) : nullptr;
}

static void m_close(void) {
    if (ym3526) { vgm_free_fast(ym3526); ym3526 = nullptr; }
    if (ym3812) { vgm_free_fast(ym3812); ym3812 = nullptr; }
    if (ymf262) { vgm_free_fast(ymf262); ymf262 = nullptr; }
}

} // namespace

extern "C" int ymfm_opl_mod_init(const sgmod_ctx_t *ctx, void *iface, uint32_t iface_size) {
    if (!ctx || !iface || iface_size < sizeof(vgm_opl_api_t)) return SGMOD_EINVAL;
    g_host = static_cast<const vgm_opl_host_t *>(ctx->host_api);
    vgm_opl_api_t *a = static_cast<vgm_opl_api_t *>(iface);
    a->ym3526_open   = m_ym3526_open;
    a->ym3526_write  = m_ym3526_write;
    a->ym3526_render = m_ym3526_render;
    a->ym3812_open   = m_ym3812_open;
    a->ym3812_write  = m_ym3812_write;
    a->ym3812_render = m_ym3812_render;
    a->ymf262_open   = m_ymf262_open;
    a->ymf262_write  = m_ymf262_write;
    a->ymf262_render = m_ymf262_render;
    a->state         = m_state;
    a->close         = m_close;
    return SGMOD_OK;
}

// モジュール先頭ヘッダ（番地 0 に配置。image_size / bss_size / reloc_count / crc32 は sgmod_pack.py が充填）
extern "C" __attribute__((section(".sgmod_header"), used))
const sgmod_hdr_t sgmod_header = {
    SGMOD_MAGIC,
    SGMOD_VERSION,
    SGMOD_KIND_AUDIO,
    SGMOD_F_SRAM_PREFER | SGMOD_F_FLASH_OK | SGMOD_F_REENTRANT,
    "ymfm.opl",
    0u, 0u, 0u,
    (uint32_t)(uintptr_t)&ymfm_opl_mod_init,
    { 0u, 0u },
    0u,
};
