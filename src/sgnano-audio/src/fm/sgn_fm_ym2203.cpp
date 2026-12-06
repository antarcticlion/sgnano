// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors
//
// YM2203 wrapper for ymfm.
//
// The upstream ymfm core is used with OPN_FIDELITY_MIN. FM is clocked at
// clock/72; ymfm produces samples at clock/24. A small linear resampler
// converts that stream to the requested output rate (49716 Hz for the PC-98
// clock, 44100 Hz for the 4 MHz clock).

#include "sgn_fm.h"

#include "ymfm_opn.h"

#include <cstring>
#include <new>

namespace {

constexpr uint32_t kMagic = 0x53474E46u; /* "SGNF" */
constexpr uint32_t kSrcBlock = 128;

/* MIDI note 0..127 in milli-Hz, A4 = 440000. */
const uint32_t kNoteMilliHz[128] = {
    8176u, 8662u, 9177u, 9723u, 10301u, 10913u, 11562u, 12250u,
    12978u, 13750u, 14568u, 15434u, 16352u, 17324u, 18354u, 19445u,
    20602u, 21827u, 23125u, 24500u, 25957u, 27500u, 29135u, 30868u,
    32703u, 34648u, 36708u, 38891u, 41203u, 43654u, 46249u, 48999u,
    51913u, 55000u, 58270u, 61735u, 65406u, 69296u, 73416u, 77782u,
    82407u, 87307u, 92499u, 97999u, 103826u, 110000u, 116541u, 123471u,
    130813u, 138591u, 146832u, 155563u, 164814u, 174614u, 184997u, 195998u,
    207652u, 220000u, 233082u, 246942u, 261626u, 277183u, 293665u, 311127u,
    329628u, 349228u, 369994u, 391995u, 415305u, 440000u, 466164u, 493883u,
    523251u, 554365u, 587330u, 622254u, 659255u, 698456u, 739989u, 783991u,
    830609u, 880000u, 932328u, 987767u, 1046502u, 1108731u, 1174659u, 1244508u,
    1318510u, 1396913u, 1479978u, 1567982u, 1661219u, 1760000u, 1864655u, 1975533u,
    2093005u, 2217461u, 2349318u, 2489016u, 2637020u, 2793826u, 2959955u, 3135963u,
    3322438u, 3520000u, 3729310u, 3951066u, 4186009u, 4434922u, 4698636u, 4978032u,
    5274041u, 5587652u, 5919911u, 6271927u, 6644875u, 7040000u, 7458620u, 7902133u,
    8372018u, 8869844u, 9397273u, 9956063u, 10548082u, 11175303u, 11839822u, 12543854u,
};

class fm_interface : public ymfm::ymfm_interface {
public:
    fm_interface() : m_total_clocks(0), m_busy_end(0) {
        reset_timers();
    }

    void reset_timers() {
        m_timer_remaining[0] = -1;
        m_timer_remaining[1] = -1;
        m_busy_end = 0;
    }

    void ymfm_set_timer(uint32_t tnum, int32_t duration_in_clocks) override {
        if (tnum < 2u)
            m_timer_remaining[tnum] = duration_in_clocks < 0 ? -1 : duration_in_clocks;
    }

    void ymfm_set_busy_end(uint32_t clocks) override {
        m_busy_end = m_total_clocks + clocks;
    }

    bool ymfm_is_busy() override {
        return m_total_clocks < m_busy_end;
    }

    void advance(uint32_t clocks) {
        m_total_clocks += clocks;
        for (uint32_t i = 0; i < 2u; i++) {
            if (m_timer_remaining[i] < 0)
                continue;
            m_timer_remaining[i] -= clocks;
            if (m_timer_remaining[i] <= 0) {
                m_timer_remaining[i] = -1;
                if (m_engine != nullptr)
                    m_engine->engine_timer_expired(i);
            }
        }
    }

private:
    int64_t m_timer_remaining[2];
    uint64_t m_total_clocks;
    uint64_t m_busy_end;
};

struct fm_state {
    uint32_t magic;
    sgn_fm_config_t config;
    fm_interface intf;
    alignas(ymfm::ym2203) unsigned char chip_storage[sizeof(ymfm::ym2203)];
    ymfm::ym2203 *chip;

    uint32_t chip_rate;
    uint32_t step_q16;
    uint32_t phase_q16;
    bool primed;
    int16_t s0;
    int16_t s1;
    ymfm::ym2203::output_data out[kSrcBlock];
    int16_t src[kSrcBlock];
    uint32_t src_pos;
    uint32_t src_len;
    uint8_t ssg_enable;
};

static_assert(sizeof(fm_state) <= SGN_FM_STATE_BYTES,
              "fm_state does not fit in sgn_fm_t");
static_assert(alignof(fm_state) <= alignof(sgn_fm_t),
              "fm_state alignment exceeds sgn_fm_t");

fm_state *state_of(sgn_fm_t *fm) {
    if (fm == nullptr)
        return nullptr;
    fm_state *st = reinterpret_cast<fm_state *>(fm->opaque);
    return st->magic == kMagic ? st : nullptr;
}

const fm_state *state_of(const sgn_fm_t *fm) {
    if (fm == nullptr)
        return nullptr;
    const fm_state *st = reinterpret_cast<const fm_state *>(fm->opaque);
    return st->magic == kMagic ? st : nullptr;
}

void fill_block(fm_state *st) {
    st->chip->generate(st->out, kSrcBlock);

    const int32_t gain = st->config.gain_q15;
    for (uint32_t i = 0; i < kSrcBlock; i++) {
        int32_t v = st->out[i].data[0];
        if (st->ssg_enable)
            v += st->out[i].data[1] + st->out[i].data[2] + st->out[i].data[3];
        int64_t scaled = ((int64_t)v * gain) >> 15;
        if (scaled > 32767)
            scaled = 32767;
        else if (scaled < -32768)
            scaled = -32768;
        st->src[i] = (int16_t)scaled;
    }
    st->src_pos = 0;
    st->src_len = kSrcBlock;

    const uint32_t clocks = (uint32_t)(((uint64_t)kSrcBlock * st->config.clock_hz) / st->chip_rate);
    st->intf.advance(clocks);
}

int16_t next_source(fm_state *st) {
    if (st->src_pos >= st->src_len)
        fill_block(st);
    return st->src[st->src_pos++];
}

void prime(fm_state *st) {
    if (st->primed)
        return;
    st->s0 = next_source(st);
    st->s1 = next_source(st);
    st->phase_q16 = 0;
    st->primed = true;
}

int32_t apply_gain(int32_t v, int32_t gain_q15) {
    v = (v * gain_q15) >> 15;
    if (v > 32767)
        return 32767;
    if (v < -32768)
        return -32768;
    return v;
}

bool note_to_fnum(uint32_t clock_hz, unsigned note, uint8_t *block, uint16_t *fnum) {
    if (note >= 128u)
        return false;
    const uint64_t freq = kNoteMilliHz[note];
    const uint64_t den = (uint64_t)clock_hz * 1000u;
    for (int b = 0; b <= 7; b++) {
        const uint64_t num = freq * 72u * (1ull << (21 - b));
        const uint64_t f = (num + den / 2u) / den;
        if (f <= 2047u) {
            *block = (uint8_t)b;
            *fnum = (uint16_t)f;
            return true;
        }
    }
    return false;
}

void setup_default_patch(fm_state *st, unsigned channel) {
    /* Algorithm 7 (all operators are carriers), op1 only. */
    st->chip->write(0, (uint8_t)(0xB0u + channel));
    st->chip->write(1, 0x07u);
    for (unsigned op = 0; op < 4u; op++) {
        const unsigned base = channel + op * 4u;
        st->chip->write(0, (uint8_t)(0x30u + base));
        st->chip->write(1, 0x01u); /* MUL = 1 */
        st->chip->write(0, (uint8_t)(0x40u + base));
        st->chip->write(1, op == 0u ? 0x00u : 0x7Fu); /* TL */
        st->chip->write(0, (uint8_t)(0x50u + base));
        st->chip->write(1, 0x1Fu); /* AR = 31 */
        st->chip->write(0, (uint8_t)(0x60u + base));
        st->chip->write(1, 0x00u); /* DR = 0 */
        st->chip->write(0, (uint8_t)(0x70u + base));
        st->chip->write(1, 0x00u); /* SR = 0 */
        st->chip->write(0, (uint8_t)(0x80u + base));
        st->chip->write(1, 0x0Fu); /* SL = 0, RR = 15 */
    }
}

} // namespace

void sgn_fm_config_default(sgn_fm_config_t *config) {
    if (config == nullptr)
        return;
    std::memset(config, 0, sizeof(*config));
    config->clock_hz = 3579545u;
    config->output_rate_hz = 49716u;
    config->gain_q15 = 32768;
    config->ssg_enable = 1;
}

int sgn_fm_init(sgn_fm_t *fm, const sgn_fm_config_t *config) {
    if (fm == nullptr || config == nullptr)
        return SGN_EINVAL;
    if (config->clock_hz < SGN_FM_MIN_CLOCK_HZ ||
        config->clock_hz > SGN_FM_MAX_CLOCK_HZ)
        return SGN_EINVAL;
    if (config->output_rate_hz < SGN_FM_MIN_RATE_HZ ||
        config->output_rate_hz > SGN_FM_MAX_RATE_HZ)
        return SGN_EINVAL;
    if (config->ssg_enable > 1u)
        return SGN_EINVAL;

    fm_state *old = state_of(fm);
    if (old != nullptr) {
        old->chip->~ym2203();
        old->~fm_state();
    }
    std::memset(fm, 0, sizeof(*fm));

    fm_state *st = new (fm->opaque) fm_state();
    st->config = *config;
    if (st->config.gain_q15 < 0)
        st->config.gain_q15 = 0;
    if (st->config.gain_q15 > 32768)
        st->config.gain_q15 = 32768;
    st->ssg_enable = config->ssg_enable;
    st->intf.reset_timers();
    st->chip = new (st->chip_storage) ymfm::ym2203(st->intf);
    st->chip->set_fidelity(ymfm::OPN_FIDELITY_MIN);
    st->chip->reset();
    st->chip_rate = st->chip->sample_rate(config->clock_hz);
    if (st->chip_rate == 0u) {
        st->chip->~ym2203();
        st->~fm_state();
        std::memset(fm, 0, sizeof(*fm));
        return SGN_EINVAL;
    }
    st->step_q16 = (uint32_t)(((uint64_t)st->chip_rate << 16) / config->output_rate_hz);
    st->phase_q16 = 0;
    st->primed = false;
    st->s0 = 0;
    st->s1 = 0;
    st->src_pos = 0;
    st->src_len = 0;
    st->magic = kMagic;
    return SGN_OK;
}

void sgn_fm_reset(sgn_fm_t *fm) {
    fm_state *st = state_of(fm);
    if (st == nullptr)
        return;
    st->chip->reset();
    st->intf.reset_timers();
    st->phase_q16 = 0;
    st->primed = false;
    st->s0 = 0;
    st->s1 = 0;
    st->src_pos = 0;
    st->src_len = 0;
}

void sgn_fm_write_addr(sgn_fm_t *fm, uint8_t addr) {
    fm_state *st = state_of(fm);
    if (st != nullptr)
        st->chip->write(0, addr);
}

void sgn_fm_write_data(sgn_fm_t *fm, uint8_t data) {
    fm_state *st = state_of(fm);
    if (st != nullptr)
        st->chip->write(1, data);
}

void sgn_fm_write(sgn_fm_t *fm, uint8_t addr, uint8_t data) {
    sgn_fm_write_addr(fm, addr);
    sgn_fm_write_data(fm, data);
}

int sgn_fm_note_on(sgn_fm_t *fm, unsigned channel, unsigned note, unsigned velocity) {
    fm_state *st = state_of(fm);
    if (st == nullptr || channel >= SGN_FM_CHANNELS || note >= 128u || velocity > 127u)
        return SGN_EINVAL;
    if (velocity == 0u)
        return sgn_fm_note_off(fm, channel);

    uint8_t block = 0;
    uint16_t fnum = 0;
    if (!note_to_fnum(st->config.clock_hz, note, &block, &fnum))
        return SGN_EINVAL;

    setup_default_patch(st, channel);
    st->chip->write(0, (uint8_t)(0x40u + channel));
    st->chip->write(1, (uint8_t)(127u - velocity)); /* carrier TL */
    st->chip->write(0, (uint8_t)(0xA4u + channel));
    st->chip->write(1, (uint8_t)((block << 3) | (fnum >> 8)));
    st->chip->write(0, (uint8_t)(0xA0u + channel));
    st->chip->write(1, (uint8_t)(fnum & 0xFFu));
    st->chip->write(0, 0x28u);
    st->chip->write(1, (uint8_t)(0xF0u | channel));
    return SGN_OK;
}

int sgn_fm_note_off(sgn_fm_t *fm, unsigned channel) {
    fm_state *st = state_of(fm);
    if (st == nullptr || channel >= SGN_FM_CHANNELS)
        return SGN_EINVAL;
    st->chip->write(0, 0x28u);
    st->chip->write(1, (uint8_t)channel);
    return SGN_OK;
}

void sgn_fm_set_gain(sgn_fm_t *fm, int32_t gain_q15) {
    fm_state *st = state_of(fm);
    if (st == nullptr)
        return;
    if (gain_q15 < 0)
        gain_q15 = 0;
    if (gain_q15 > 32768)
        gain_q15 = 32768;
    st->config.gain_q15 = gain_q15;
}

int32_t sgn_fm_get_gain(const sgn_fm_t *fm) {
    const fm_state *st = state_of(fm);
    return st != nullptr ? st->config.gain_q15 : 0;
}

uint8_t sgn_fm_read_status(sgn_fm_t *fm) {
    fm_state *st = state_of(fm);
    return st != nullptr ? st->chip->read_status() : 0u;
}

void sgn_fm_generate_mono(sgn_fm_t *fm, int16_t *dst, unsigned frames) {
    if (dst == nullptr || frames == 0u)
        return;
    fm_state *st = state_of(fm);
    if (st == nullptr) {
        std::memset(dst, 0, (size_t)frames * sizeof(*dst));
        return;
    }

    prime(st);
    const int32_t gain = st->config.gain_q15;
    for (unsigned i = 0; i < frames; i++) {
        while (st->phase_q16 >= 65536u) {
            st->phase_q16 -= 65536u;
            st->s0 = st->s1;
            st->s1 = next_source(st);
        }
        const int32_t diff = (int32_t)st->s1 - (int32_t)st->s0;
        const int32_t frac = (int32_t)(st->phase_q16 >> 8);
        int32_t v = (int32_t)st->s0 + ((diff * frac) >> 8);
        dst[i] = (int16_t)apply_gain(v, gain);
        st->phase_q16 += st->step_q16;
    }
}

void sgn_fm_generate_stereo(sgn_fm_t *fm, int16_t *dst, unsigned frames) {
    int16_t tmp[128];
    unsigned done = 0;
    while (done < frames) {
        unsigned n = frames - done;
        if (n > 128u)
            n = 128u;
        sgn_fm_generate_mono(fm, tmp, n);
        for (unsigned i = 0; i < n; i++) {
            dst[(done + i) * 2u] = tmp[i];
            dst[(done + i) * 2u + 1u] = tmp[i];
        }
        done += n;
    }
}
