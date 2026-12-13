// PC-9801-86 (YM2608B OPNA + 86 PCM FIFO) / PC-9801-26K (YM2203 OPN)
// 音源エミュレーション（2026-12-06）。
// レジスタ・タイマー A/B・86 PCM 32KB FIFO・IRQ 12・外部 ymfm フック。
#include "pc98.h"
#include <string.h>

// 正弦波 1/4 周期テーブル（64 点、振幅 1024）
static const int16_t k_sin64[64] = {
    0,   25,  50,  75,  100, 125, 150, 175, 200, 224, 248, 272, 296,
    319, 343, 366, 389, 411, 434, 456, 478, 499, 520, 541, 562, 582,
    602, 621, 640, 658, 676, 694, 711, 728, 744, 760, 775, 790, 804,
    818, 831, 844, 856, 868, 879, 890, 900, 910, 919, 928, 936, 944,
    951, 958, 964, 970, 975, 980, 984, 988, 991, 994, 996, 998,
};

// PC-9801-86 PCM サンプリング周波数 (0xA468 bit0..2)
static const uint32_t k_pcm86_rates[8] = {
    44100u, 33075u, 22050u, 16538u, 11025u, 8269u, 5513u, 4134u,
};

// PC-9801-86 音量減衰テーブル (0xA466 bit0..3: 0=0dB .. 15=無音、256=1.0)
static const uint16_t k_pcm86_vol[16] = {
    256u, 215u, 181u, 152u, 128u, 108u, 91u, 76u,
    64u,  54u,  45u,  38u,  32u,  27u,  22u, 0u,
};

static int16_t sin256(uint8_t idx) {
  uint8_t q = (uint8_t)(idx >> 6);
  uint8_t i = (uint8_t)(idx & 63u);
  int16_t v = ((((q & 1u) != 0u) ? k_sin64[(63u - i)] : k_sin64[i]));
  return ((((q & 2u) != 0u) ? (int16_t)(-v) : v));
}

static uint8_t pcm86_fifo_pop(pc98_opna_t *o) {
  if (((o->pcm86_used == 0u) || (!o->pcm86_fifo))) {
    return 0u;
  }
  uint8_t b = o->pcm86_fifo[o->pcm86_rd];
  o->pcm86_rd = (((o->pcm86_rd + 1u) & PC98_PCM86_FIFO_MASK));
  o->pcm86_used--;
  return b;
}

static void pcm86_check_irq(pc98_opna_t *o) {
  if (((((o->pcm86_ctrl & 0xA0u) == 0xA0u) && (!o->pcm86_irq_flag)) &&
       (o->pcm86_used <= (uint32_t)o->pcm86_irq_wm))) {
    o->pcm86_irq_flag = true;
    o->pcm86_irq_pending = true;
  }
}

void pc98_opna_init(pc98_opna_t *o, uint8_t *pcm86_32k, bool is_opna) {
  memset(o, 0, sizeof(*o));
  o->pcm86_fifo = pcm86_32k;
  o->is_opna = is_opna;
  o->s86_id = ((is_opna ? 0x40u : 0x00u));
  o->ssg_lfsr = 0x1FFFFu;
  // SSG ミキサ初期値: 全 CH OFF、Port A (0x0E) = INT5(IRQ12) + 入力未押下
  o->regs[0x07] = 0x3Fu;
  o->regs[0x0E] = 0xFFu;
  // PC-9801-86 PCM 初期値: 8bit ステレオ、しきい値 128B、音量最大
  o->pcm86_dac = 0x72u;
  o->pcm86_irq_wm = 128u;
}

uint8_t pc98_opna_io_rd(pc98_opna_t *o, uint16_t port) {
  if ((port == 0x188u)) {
    return o->status; // bit0=TimerA, bit1=TimerB, bit7=Busy(0)
  }
  if ((port == 0x18Au)) {
    if ((o->addr_lo == 0xFFu)) {
      return ((o->is_opna ? 0x01u : 0x00u)); // YM2608 識別
    }
    if ((o->addr_lo == 0x0Eu)) {
      return 0xFFu; // bit7..6=11 (INT5=IRQ12), bit5..0=111111
    }
    return o->regs[o->addr_lo];
  }
  if ((port == 0x18Cu)) {
    return (((o->is_opna && ((o->s86_id & 0x01u) != 0u)) ? o->status : 0xFFu));
  }
  if ((port == 0x18Eu)) {
    return (((o->is_opna && ((o->s86_id & 0x01u) != 0u))
                 ? o->regs[(256u + o->addr_hi)]
                 : 0xFFu));
  }
  if ((port == 0xA460u)) {
    return o->s86_id;
  }
  if ((!o->is_opna)) {
    return 0xFFu;
  }
  if ((port == 0xA466u)) {
    uint8_t st = 0u;
    if ((o->pcm86_used >= PC98_PCM86_FIFO_SIZE)) {
      st |= 0x80u; // FIFO FULL
    }
    if ((o->pcm86_used == 0u)) {
      st |= 0x40u; // FIFO EMPTY
    }
    o->pcm86_lr_clk ^= 1u;
    st |= o->pcm86_lr_clk;
    return st;
  }
  if ((port == 0xA468u)) {
    return (uint8_t)((o->pcm86_ctrl & (~0x10u)) |
                     ((o->pcm86_irq_flag ? 0x10u : 0x00u)));
  }
  if ((port == 0xA46Au)) {
    return o->pcm86_dac;
  }
  if ((port == 0xA46Cu)) {
    return 0x00u;
  }
  return 0xFFu;
}

void pc98_opna_io_wr(pc98_opna_t *o, uint16_t port, uint8_t val) {
  if ((port == 0x188u)) {
    o->addr_lo = val;
    return;
  }
  if ((port == 0x18Au)) {
    uint8_t r = o->addr_lo;
    o->regs[r] = val;
    if ((r == 0x24u)) {
      o->timer_a_reload =
          (uint16_t)(((uint16_t)val << 2) | (o->timer_a_reload & 3u));
    } else if ((r == 0x25u)) {
      o->timer_a_reload =
          (uint16_t)((o->timer_a_reload & 0x3FCu) | (uint16_t)(val & 3u));
    } else if ((r == 0x26u)) {
      o->timer_b_reload = val;
    } else if ((r == 0x27u)) {
      uint8_t prev = o->timer_ctrl;
      o->timer_ctrl = val;
      if ((((val & 0x01u) != 0u) && ((prev & 0x01u) == 0u))) {
        o->timer_a_cnt = 0u;
      }
      if ((((val & 0x02u) != 0u) && ((prev & 0x02u) == 0u))) {
        o->timer_b_cnt = 0u;
      }
      if (((val & 0x10u) != 0u)) {
        o->status &= (uint8_t)(~0x01u);
      }
      if (((val & 0x20u) != 0u)) {
        o->status &= (uint8_t)(~0x02u);
      }
    } else if ((r == 0x28u)) {
      uint8_t ch = (uint8_t)(val & 7u);
      if ((ch >= 4u)) {
        ch = (uint8_t)(ch - 1u); // 4,5,6 -> 3,4,5
      }
      if ((ch < 6u)) {
        if (((val & 0xF0u) != 0u)) {
          o->fm_keyon |= (uint8_t)(1u << ch);
        } else {
          o->fm_keyon &= (uint8_t)(~(1u << ch));
        }
      }
    }
    if (o->synth_write) {
      o->synth_write(o->synth_ctx, 0u, r, val);
    }
    return;
  }
  if ((port == 0x18Cu)) {
    o->addr_hi = val;
    return;
  }
  if (((port == 0x18Eu) && o->is_opna)) {
    o->regs[(256u + o->addr_hi)] = val;
    if (o->synth_write) {
      o->synth_write(o->synth_ctx, 1u, o->addr_hi, val);
    }
    return;
  }
  if ((port == 0xA460u)) {
    // bit0: 1=OPNA (YM2608B) 拡張有効
    o->s86_id = (uint8_t)((o->is_opna ? 0x40u : 0x00u) | (val & 0x03u));
    return;
  }
  if ((!o->is_opna)) {
    return;
  }
  if ((port == 0xA466u)) {
    o->pcm86_vol[((val >> 5) & 7u)] = (uint8_t)(val & 0x0Fu);
    return;
  }
  if ((port == 0xA468u)) {
    // bit4=0 書き込みで割り込みフラグクリア
    if (((val & 0x10u) == 0u)) {
      o->pcm86_irq_flag = false;
    }
    // bit3=1 で FIFO ポインタ初期化
    if (((val & 0x08u) != 0u)) {
      o->pcm86_rd = 0u;
      o->pcm86_wr = 0u;
      o->pcm86_used = 0u;
      o->pcm86_cur_l = 0;
      o->pcm86_cur_r = 0;
    }
    o->pcm86_ctrl = (uint8_t)(val & (~0x10u));
    return;
  }
  if ((port == 0xA46Au)) {
    if (((o->pcm86_ctrl & 0x20u) != 0u)) {
      // IRQ 有効時は割り込みしきい値 (val + 1) * 128 バイト
      o->pcm86_irq_wm = (uint16_t)(((uint32_t)(val & 0x7Fu) + 1u) * 128u);
    } else {
      // IRQ 無効時は DAC 形式 (bit6=8bit, bit5=L, bit4=R)
      o->pcm86_dac = val;
    }
    return;
  }
  if ((port == 0xA46Cu)) {
    if (((((o->pcm86_ctrl & 0x40u) == 0u) &&
          (o->pcm86_used < PC98_PCM86_FIFO_SIZE)) &&
         (o->pcm86_fifo != NULL))) {
      o->pcm86_fifo[o->pcm86_wr] = val;
      o->pcm86_wr = (((o->pcm86_wr + 1u) & PC98_PCM86_FIFO_MASK));
      o->pcm86_used++;
    }
    return;
  }
}

void pc98_opna_tick(pc98_machine_t *pc, uint32_t cycles) {
  pc98_opna_t *o = (&pc->opna);
  bool irq = false;
  // YM2608B Timer A: 18us * (1024 - TA) -> 16MHz で約 288 * (1024 - TA)
  if (((o->timer_ctrl & 0x01u) != 0u)) {
    uint32_t period = (((1024u - (uint32_t)o->timer_a_reload) * 288u));
    if ((period < 288u)) {
      period = 288u;
    }
    o->timer_a_cnt += cycles;
    if ((o->timer_a_cnt >= period)) {
      o->timer_a_cnt %= period;
      if (((o->timer_ctrl & 0x04u) != 0u)) {
        o->status |= 0x01u;
        irq = true;
      }
    }
  }
  // Timer B: 288us * (256 - TB) -> 16MHz で約 4608 * (256 - TB)
  if (((o->timer_ctrl & 0x02u) != 0u)) {
    uint32_t period = (((256u - (uint32_t)o->timer_b_reload) * 4608u));
    if ((period < 4608u)) {
      period = 4608u;
    }
    o->timer_b_cnt += cycles;
    if ((o->timer_b_cnt >= period)) {
      o->timer_b_cnt %= period;
      if (((o->timer_ctrl & 0x08u) != 0u)) {
        o->status |= 0x02u;
        irq = true;
      }
    }
  }
  if (o->pcm86_irq_pending) {
    o->pcm86_irq_pending = false;
    irq = true;
  }
  if (irq) {
    pc98_raise_irq(pc, 12u); // PC-98 音源割り込み: IRQ 12 (INT 14h)
  }
}

void pc98_opna_tick_us(pc98_machine_t *pc, uint32_t dt_us) {
  pc98_opna_t *o = (&pc->opna);
  bool irq = false;
  // 1us = 80 スケールティック: TA=18.025us(1442/80), TB=288.4625us(23077/80)
  uint32_t dt_s = ((dt_us * 80u));
  if (((o->timer_ctrl & 0x01u) != 0u)) {
    uint32_t period = (((1024u - (uint32_t)o->timer_a_reload) * 1442u));
    if ((period < 1442u)) {
      period = 1442u;
    }
    o->timer_a_cnt += dt_s;
    if ((o->timer_a_cnt >= period)) {
      o->timer_a_cnt %= period;
      if (((o->timer_ctrl & 0x04u) != 0u)) {
        o->status |= 0x01u;
        irq = true;
      }
    }
  }
  if (((o->timer_ctrl & 0x02u) != 0u)) {
    uint32_t period = (((256u - (uint32_t)o->timer_b_reload) * 23077u));
    if ((period < 23077u)) {
      period = 23077u;
    }
    o->timer_b_cnt += dt_s;
    if ((o->timer_b_cnt >= period)) {
      o->timer_b_cnt %= period;
      if (((o->timer_ctrl & 0x08u) != 0u)) {
        o->status |= 0x02u;
        irq = true;
      }
    }
  }
  if (o->pcm86_irq_pending) {
    o->pcm86_irq_pending = false;
    irq = true;
  }
  if (irq) {
    pc98_raise_irq(pc, 12u);
  }
}

uint32_t pc98_opna_samples_to_next_irq(const pc98_opna_t *o,
                                       uint32_t sample_rate) {
  if (((!o) || (sample_rate == 0u))) {
    return 0xFFFFFFFFu;
  }
  // YM2608B 7.9872MHz: 1 サンプル = 166400 単位、
  // TA = (1024-TA)*(3*fs)、TB = (256-TB)*(48*fs) の厳密有理数比（誤差 0ppm）
  const uint32_t add = 166400u;
  uint32_t best = 0xFFFFFFFFu;
  if (((o->timer_ctrl & 0x01u) != 0u)) {
    uint32_t unit_a = ((3u * sample_rate));
    uint32_t period_a = (((1024u - (uint32_t)o->timer_a_reload) * unit_a));
    if ((period_a < unit_a)) {
      period_a = unit_a;
    }
    uint32_t rem =
        (((o->timer_a_cnt < period_a) ? (period_a - o->timer_a_cnt) : 0u));
    uint32_t s = (((rem + (add - 1u)) / add));
    if ((s == 0u)) {
      s = 1u;
    }
    if ((s < best)) {
      best = s;
    }
  }
  if (((o->timer_ctrl & 0x02u) != 0u)) {
    uint32_t unit_b = ((48u * sample_rate));
    uint32_t period_b = (((256u - (uint32_t)o->timer_b_reload) * unit_b));
    if ((period_b < unit_b)) {
      period_b = unit_b;
    }
    uint32_t rem =
        (((o->timer_b_cnt < period_b) ? (period_b - o->timer_b_cnt) : 0u));
    uint32_t s = (((rem + (add - 1u)) / add));
    if ((s == 0u)) {
      s = 1u;
    }
    if ((s < best)) {
      best = s;
    }
  }
  return best;
}

bool pc98_opna_tick_samples(pc98_machine_t *pc, uint32_t samples,
                            uint32_t sample_rate) {
  pc98_opna_t *o = (&pc->opna);
  if (((samples == 0u) || (sample_rate == 0u))) {
    return false;
  }
  bool irq = false;
  const uint32_t dt = ((samples * 166400u));
  if (((o->timer_ctrl & 0x01u) != 0u)) {
    uint32_t unit_a = ((3u * sample_rate));
    uint32_t period_a = (((1024u - (uint32_t)o->timer_a_reload) * unit_a));
    if ((period_a < unit_a)) {
      period_a = unit_a;
    }
    o->timer_a_cnt += dt;
    if ((o->timer_a_cnt >= period_a)) {
      o->timer_a_cnt -= period_a;
      if ((o->timer_a_cnt >= period_a)) {
        o->timer_a_cnt %= period_a;
      }
      if (((o->timer_ctrl & 0x04u) != 0u)) {
        o->status |= 0x01u;
        irq = true;
      }
    }
  }
  if (((o->timer_ctrl & 0x02u) != 0u)) {
    uint32_t unit_b = ((48u * sample_rate));
    uint32_t period_b = (((256u - (uint32_t)o->timer_b_reload) * unit_b));
    if ((period_b < unit_b)) {
      period_b = unit_b;
    }
    o->timer_b_cnt += dt;
    if ((o->timer_b_cnt >= period_b)) {
      o->timer_b_cnt -= period_b;
      if ((o->timer_b_cnt >= period_b)) {
        o->timer_b_cnt %= period_b;
      }
      if (((o->timer_ctrl & 0x08u) != 0u)) {
        o->status |= 0x02u;
        irq = true;
      }
    }
  }
  if (o->pcm86_irq_pending) {
    o->pcm86_irq_pending = false;
    irq = true;
  }
  if (irq) {
    pc98_raise_irq(pc, 12u);
  }
  return irq;
}

bool pc98_opna_audio_active(const pc98_opna_t *o) {
  if (((o->is_opna && ((o->pcm86_ctrl & 0x80u) != 0u)) &&
       ((o->pcm86_ctrl & 0x40u) == 0u))) {
    return true;
  }
  if ((o->synth_active && o->synth_active(o->synth_ctx))) {
    return true;
  }
  if (((o->fm_keyon != 0u) || ((o->regs[7] & 0x3Fu) != 0x3Fu))) {
    return true;
  }
  return false;
}

static void opna_fallback_mix(pc98_opna_t *o, int32_t *mix_lr, uint32_t frames,
                              uint32_t sample_rate) {
  // SSG 音量テーブル（4bit 対数近似）
  static const int16_t k_ssg_vol[16] = {
      0,   40,  60,  85,   120,  170,  240,  340,
      480, 680, 960, 1360, 1920, 2700, 3800, 5200,
  };
  uint8_t mixer = o->regs[0x07];
  uint32_t ssg_step[3];
  int16_t ssg_amp[3];
  for (int ch = 0; (ch < 3); (ch++)) {
    uint32_t tp = (((uint32_t)o->regs[(ch * 2)] |
                    (((uint32_t)o->regs[((ch * 2) + 1)] & 0x0Fu) << 8)));
    if (((tp > 0u) && (((mixer >> ch) & 1u) == 0u))) {
      uint32_t hz = ((124800u / tp));
      ssg_step[ch] = (uint32_t)(((uint64_t)hz << 24) / sample_rate);
      ssg_amp[ch] = k_ssg_vol[(o->regs[(8 + ch)] & 0x0Fu)];
    } else {
      ssg_step[ch] = 0u;
      ssg_amp[ch] = 0;
    }
  }

  uint32_t fm_step[6];
  int16_t fm_amp[6];
  int max_fm = ((o->is_opna ? 6 : 3));
  for (int ch = 0; (ch < max_fm); (ch++)) {
    if ((((o->fm_keyon >> ch) & 1u) == 0u)) {
      fm_step[ch] = 0u;
      fm_amp[ch] = 0;
      continue;
    }
    uint32_t bank = (((ch >= 3) ? 256u : 0u));
    uint32_t c = (((ch >= 3) ? (uint32_t)(ch - 3) : (uint32_t)ch));
    uint8_t lo = o->regs[((bank + 0xA0u) + c)];
    uint8_t hi = o->regs[((bank + 0xA4u) + c)];
    uint32_t fnum = ((((uint32_t)(hi & 7u) << 8) | (uint32_t)lo));
    uint32_t blk = (((hi >> 3) & 7u));
    uint32_t hz = (uint32_t)(((uint64_t)fnum * 55467u) >> (21u - blk));
    fm_step[ch] = (uint32_t)(((uint64_t)hz << 24) / sample_rate);
    uint8_t tl = (uint8_t)(o->regs[((bank + 0x4Cu) + c)] & 0x7Fu);
    fm_amp[ch] = (((tl < 64u) ? (int16_t)((64u - tl) * 48u) : 0));
  }

  for (uint32_t i = 0u; (i < frames); (i++)) {
    int32_t m = 0;
    for (int ch = 0; (ch < 3); (ch++)) {
      if ((ssg_amp[ch] != 0)) {
        o->ssg_phase[ch] += ssg_step[ch];
        m += ((((o->ssg_phase[ch] & 0x00800000u) != 0u) ? ssg_amp[ch]
                                                        : (-ssg_amp[ch])));
      }
    }
    for (int ch = 0; (ch < max_fm); (ch++)) {
      if ((fm_amp[ch] != 0)) {
        o->fm_phase[ch] += fm_step[ch];
        uint8_t idx = (uint8_t)(o->fm_phase[ch] >> 16);
        m += ((((int32_t)sin256(idx) * (int32_t)fm_amp[ch]) >> 10));
      }
    }
    mix_lr[(i * 2u)] += m;
    mix_lr[((i * 2u) + 1u)] += m;
  }
}

static void pcm86_mix(pc98_opna_t *o, int32_t *mix_lr, uint32_t frames,
                      uint32_t sample_rate) {
  if ((((!o->is_opna) || ((o->pcm86_ctrl & 0x80u) == 0u)) ||
       ((o->pcm86_ctrl & 0x40u) != 0u))) {
    return;
  }
  uint32_t src_rate = k_pcm86_rates[(o->pcm86_ctrl & 7u)];
  uint32_t step = (uint32_t)(((uint64_t)src_rate << 16) / sample_rate);
  bool is_8bit = (((o->pcm86_dac & 0x40u) != 0u));
  bool en_l = (((o->pcm86_dac & 0x20u) != 0u));
  bool en_r = (((o->pcm86_dac & 0x10u) != 0u));
  uint32_t ch_cnt = (((uint32_t)(en_l ? 1u : 0u) + (uint32_t)(en_r ? 1u : 0u)));
  uint32_t bpf = (((is_8bit ? 1u : 2u) * ch_cnt));
  int32_t vol = (int32_t)k_pcm86_vol[(o->pcm86_vol[5] & 0x0Fu)];

  for (uint32_t i = 0u; (i < frames); (i++)) {
    o->pcm86_phase += step;
    while ((o->pcm86_phase >= 65536u)) {
      o->pcm86_phase -= 65536u;
      if (((bpf > 0u) && (o->pcm86_used >= bpf))) {
        int16_t sl = 0;
        int16_t sr = 0;
        if (is_8bit) {
          if (en_l) {
            sl = (int16_t)((int32_t)(int8_t)pcm86_fifo_pop(o) << 8);
          }
          if (en_r) {
            sr = (int16_t)((int32_t)(int8_t)pcm86_fifo_pop(o) << 8);
          }
        } else {
          if (en_l) {
            uint8_t hi = pcm86_fifo_pop(o);
            uint8_t lo = pcm86_fifo_pop(o);
            sl = (int16_t)(((uint16_t)hi << 8) | (uint16_t)lo);
          }
          if (en_r) {
            uint8_t hi = pcm86_fifo_pop(o);
            uint8_t lo = pcm86_fifo_pop(o);
            sr = (int16_t)(((uint16_t)hi << 8) | (uint16_t)lo);
          }
        }
        if ((en_l && (!en_r))) {
          sr = sl;
        } else if (((!en_l) && en_r)) {
          sl = sr;
        }
        o->pcm86_cur_l = sl;
        o->pcm86_cur_r = sr;
      } else {
        o->pcm86_cur_l = 0;
        o->pcm86_cur_r = 0;
      }
      pcm86_check_irq(o);
    }
    mix_lr[(i * 2u)] += ((((int32_t)o->pcm86_cur_l * vol) >> 8));
    mix_lr[((i * 2u) + 1u)] += ((((int32_t)o->pcm86_cur_r * vol) >> 8));
  }
}

void pc98_opna_mix(pc98_opna_t *o, int16_t *stereo_out, uint32_t frames,
                   uint32_t sample_rate) {
  int32_t mix_lr[(256 * 2)];
  uint32_t off = 0u;
  while ((off < frames)) {
    uint32_t n = ((frames - off));
    if ((n > 256u)) {
      n = 256u;
    }
    memset(mix_lr, 0, ((size_t)n * (2u * sizeof(int32_t))));
    if (o->synth_mix) {
      o->synth_mix(o->synth_ctx, mix_lr, n, sample_rate);
    } else {
      opna_fallback_mix(o, mix_lr, n, sample_rate);
    }
    pcm86_mix(o, mix_lr, n, sample_rate);
    for (uint32_t i = 0u; (i < (n * 2u)); (i++)) {
      int32_t s = mix_lr[i];
      if ((s > 32767)) {
        s = 32767;
      } else if ((s < -32768)) {
        s = -32768;
      }
      stereo_out[((off * 2u) + i)] = (int16_t)s;
    }
    off += n;
  }
}
