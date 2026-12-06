// VGM の ymfm の OPM 系チップ（YM2151、2026-11-27 に vgm_ymfm.cpp から分離）。
// ホスト / vgmplay.sgx では通常の vgm_opm_* としてリンクされ、
// ファームウェアでは SGNANO_OPM_FLASH_FALLBACK=1 でフラッシュフォールバック版 vgm_opm_fb_* としてリンクされる。
#include "vgm_chips.h"

#include <new>
#include <stdint.h>

#include "ymfm_opm.h"

#ifdef SGNANO_OPM_FLASH_FALLBACK
#define vgm_opm_open       vgm_opm_fb_open
#define vgm_opm_write      vgm_opm_fb_write
#define vgm_opm_render     vgm_opm_fb_render
#define vgm_ymfm_opm_state vgm_opm_fb_state
#define vgm_ymfm_opm_close vgm_opm_fb_close
#endif

namespace {

class null_intf : public ymfm::ymfm_interface {};

struct resampler {
    uint64_t step = 0, phase = 0;
    int32_t prev_l = 0, prev_r = 0, cur_l = 0, cur_r = 0;
    void init(uint32_t native) { step = ((uint64_t)native << 32) / VGM_RATE; phase = 0; }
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

opm_t *opm;

template <typename T> T *make() {
    void *m = vgm_alloc_fast((uint32_t)sizeof(T));
    return m ? new (m) T() : nullptr;
}

} // namespace

extern "C" {

bool vgm_opm_open(uint32_t clock) {
    if (!opm && !(opm = make<opm_t>())) return false;
    opm->chip.reset();
    opm->rs = resampler();
    opm->rs.init(opm->chip.sample_rate(clock));
    return true;
}
void vgm_opm_write(uint8_t reg, uint8_t data) {
    if (!opm) return;
    opm->chip.write(0, reg);
    opm->chip.write(1, data);
}
void vgm_opm_render(int32_t *mix, unsigned frames) {
    if (!opm) return;
    render_resampled(opm->chip, opm->rs, mix, frames, [](const ymfm::ym2151::output_data &o, int32_t &l, int32_t &r) {
        l = o.data[0]; r = o.data[1];
    });
}
const void *vgm_ymfm_opm_state(void) {
    return static_cast<const void *>(opm);
}
void vgm_ymfm_opm_close(void) {
    if (opm) { opm->~opm_t(); vgm_free_fast(opm); opm = nullptr; }
}

} // extern "C"
