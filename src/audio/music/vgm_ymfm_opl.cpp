// VGM の OPL 系のチップ（YM3526 / YM3812 / YMF262）。2026-11-13 に vgm_ymfm.cpp から分けた: VGM の合成のオーバーレイのうち、
// OPL 系だけを別の区画（.music_ovl_opl）に置き、OPL の曲を鳴らすときだけ写す（SRAM 不足 #78、ユーザー判断。ld/placement.cmake）。
// このファイルと third_party/ymfm/src/ymfm_opl.cpp の熱い関数がその区画に入る。ほかのファイルから OPL の型を使わない
// （テンプレートの実体がほかのファイルにでき、本体の区画に入ってしまう）
#include "vgm_chips.h"

#ifdef SGNANO_OPL_FLASH_FALLBACK
// ファームウェアのフラッシュフォールバック版として組み込むときはシンボルを分け、
// 通常の vgm_ym3526_* 等は vgm_opl_dispatch.c が sgmod 経由で中継する（2026-11-27）
#define vgm_ym3526_open    vgm_opl_fb_ym3526_open
#define vgm_ym3526_write   vgm_opl_fb_ym3526_write
#define vgm_ym3526_render  vgm_opl_fb_ym3526_render
#define vgm_ym3812_open    vgm_opl_fb_ym3812_open
#define vgm_ym3812_write   vgm_opl_fb_ym3812_write
#define vgm_ym3812_render  vgm_opl_fb_ym3812_render
#define vgm_ymf262_open    vgm_opl_fb_ymf262_open
#define vgm_ymf262_write   vgm_opl_fb_ymf262_write
#define vgm_ymf262_render  vgm_opl_fb_ymf262_render
#define vgm_ymfm_opl_state vgm_opl_fb_state
#define vgm_ymfm_opl_close vgm_opl_fb_close
#endif

#include <new>
#include <stdint.h>
#include <string.h>

#include "ymfm_opl.h"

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

template <typename CHIP>
struct opl_t {
    null_intf intf;
    CHIP chip{intf};
    resampler rs;
};

opl_t<ymfm::ym3526> *ym3526;
opl_t<ymfm::ym3812> *ym3812;
opl_t<ymfm::ymf262> *ymf262;

template <typename T> T *make() {
    void *m = vgm_alloc_fast((uint32_t)sizeof(T));      // よく触るので速い置き場（SRAM）を先に
    return m ? new (m) T() : nullptr;
}

} // namespace

extern "C" {

bool vgm_ym3526_open(uint32_t clock) {
    if (!ym3526 && !(ym3526 = make<opl_t<ymfm::ym3526>>())) return false;
    ym3526->chip.reset();
    ym3526->rs = resampler();
    ym3526->rs.init(ym3526->chip.sample_rate(clock));
    return true;
}
void vgm_ym3526_write(uint8_t reg, uint8_t data) {
    if (!ym3526) return;
    ym3526->chip.write(0, reg);
    ym3526->chip.write(1, data);
}
void vgm_ym3526_render(int32_t *mix, unsigned frames) {
    if (!ym3526) return;
    render_resampled(ym3526->chip, ym3526->rs, mix, frames, [](const ymfm::ym3526::output_data &o, int32_t &l, int32_t &r) {
        l = r = o.data[0];
    });
}

bool vgm_ym3812_open(uint32_t clock) {
    if (!ym3812 && !(ym3812 = make<opl_t<ymfm::ym3812>>())) return false;
    ym3812->chip.reset();
    ym3812->rs = resampler();
    ym3812->rs.init(ym3812->chip.sample_rate(clock));
    return true;
}
void vgm_ym3812_write(uint8_t reg, uint8_t data) {
    if (!ym3812) return;
    ym3812->chip.write(0, reg);
    ym3812->chip.write(1, data);
}
void vgm_ym3812_render(int32_t *mix, unsigned frames) {
    if (!ym3812) return;
    render_resampled(ym3812->chip, ym3812->rs, mix, frames, [](const ymfm::ym3812::output_data &o, int32_t &l, int32_t &r) {
        l = r = o.data[0];
    });
}

bool vgm_ymf262_open(uint32_t clock) {
    if (!ymf262 && !(ymf262 = make<opl_t<ymfm::ymf262>>())) return false;
    ymf262->chip.reset();
    ymf262->rs = resampler();
    ymf262->rs.init(ymf262->chip.sample_rate(clock));
    return true;
}
void vgm_ymf262_write(unsigned port, uint8_t reg, uint8_t data) {
    if (!ymf262) return;
    ymf262->chip.write(port ? 2u : 0u, reg);
    ymf262->chip.write(port ? 3u : 1u, data);
}
void vgm_ymf262_render(int32_t *mix, unsigned frames) {
    if (!ymf262) return;
    render_resampled(ymf262->chip, ymf262->rs, mix, frames, [](const ymfm::ymf262::output_data &o, int32_t &l, int32_t &r) {
        l = o.data[0] + o.data[2];                      // OPL3 の 2 対の DAC（左 = 0 + 2、右 = 1 + 3）
        r = o.data[1] + o.data[3];
    });
}

const void *vgm_ymfm_opl_state(unsigned which) {
    return which == 8u ? static_cast<const void *>(ym3526) : which == 9u ? static_cast<const void *>(ym3812)
         : which == 10u ? static_cast<const void *>(ymf262) : nullptr;
}

void vgm_ymfm_opl_close(void) {
    if (ym3526) { ym3526->~opl_t<ymfm::ym3526>(); vgm_free_fast(ym3526); ym3526 = nullptr; }
    if (ym3812) { ym3812->~opl_t<ymfm::ym3812>(); vgm_free_fast(ym3812); ym3812 = nullptr; }
    if (ymf262) { ymf262->~opl_t<ymfm::ymf262>(); vgm_free_fast(ymf262); ymf262 = nullptr; }
}

} // extern "C"
