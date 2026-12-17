// 超軽量ネイティブ 22.05kHz YM2608B (OPNA) / YM2203 (OPN) 音源合成エンジン
// （2026-12-06）。純 C11・ヒープ不要・SRAM 完結設計で Core 0 負荷と
// PSRAM バス競合を最小化する。
// 合成の元になった NP2kai（MIT、Copyright (c) 2017 AZO。元は Neko Project II、
// 作者 yui 氏）由来の部分がある。許諾文は apps/pc98emu/LICENSE.NP2kai、詳細は
// README.md §12。
#include "opna_synth.h"
#include "ym2608_rhythm_rom.h"
#include <string.h>

#define SYNTH_REGQ_SIZE 512u
#define SYNTH_REGQ_MASK 511u
#define SYNTH_PCMQ_FRAMES 1024u
#define SYNTH_PCMQ_MASK 1023u

typedef struct {
  uint32_t samp; // 書込発生時のサンプル時刻
  uint32_t data; // (bank << 16) | (reg << 8) | val
} synth_reg_ev_t;

enum {
  EG_OFF = 0,
  EG_ATK = 1,
  EG_DEC = 2,
  EG_SUS = 3,
  EG_REL = 4,
};

typedef struct {
  uint32_t phase; // 24-bit 位相
  uint32_t step;  // 24-bit 位相増分 / サンプル
  int32_t env;    // 0 (最大) .. 1023 (無音) の Q8 減衰値 (env >> 8 = 0..1023)
  uint8_t state;  // EG_*
  uint8_t mul;
  uint8_t dt;
  uint8_t tl; // 0..127
  uint8_t ks;
  uint8_t ar; // 0..31
  uint8_t dr; // 0..31
  uint8_t sr; // 0..31
  uint8_t sl; // 0..15
  uint8_t rr; // 0..15
} fm_op_t;

typedef struct {
  fm_op_t op[4]; // 0=S1(+0), 1=S2(+8), 2=S3(+4), 3=S4(+12)
  uint16_t fnum;
  uint8_t block;
  uint8_t alg;
  uint8_t fb;
  uint8_t pan; // bit7=L, bit6=R
  uint8_t keyon_mask;
  int16_t fb_prev[2];
} fm_ch_t;

typedef struct {
  uint32_t start;
  uint32_t end;
  uint32_t pos;
  uint8_t nibble;
  uint8_t pan_lv; // bit7=L, bit6=R, bit0..4=IL
  int16_t acc;
  int16_t step_idx;
  bool playing;
} rhy_ch_t;

struct pc98_synth {
  void (*free_fn)(void *);
  bool is_opna;
  uint32_t sample_rate;
  uint32_t fm_rate_q12; // (55467 * 8 * 4096) / sample_rate
  uint32_t eg_div;      // 4 サンプルに 1 回エンベロープ更新
  uint8_t irq_enable;   // reg 0x29 (bit7=6ch有効)
  uint8_t fm_hi_latch[6];
  fm_ch_t fm[6];

  // SSG 3ch + ノイズ + ハードウェアエンベロープ
  uint8_t ssg_reg[16];
  uint32_t ssg_phase[3];
  uint32_t ssg_step[3];
  uint32_t ssg_noise_phase;
  uint32_t ssg_noise_step;
  uint32_t ssg_lfsr;
  uint32_t ssg_env_phase;
  uint32_t ssg_env_step;
  uint8_t ssg_env_val;
  int8_t ssg_env_dir;
  bool ssg_env_hold;
  bool ssg_env_alt;
  bool ssg_env_cont;

  // YM2608B ADPCM-A リズム 6ch
  rhy_ch_t rhy[6];
  uint8_t rhy_tl; // 0..63
  uint32_t rhy_phase;
  uint32_t rhy_step; // Q16: 18489 / sample_rate
  int32_t rhy_cur_l;
  int32_t rhy_cur_r;

  volatile bool fm_on;
  volatile bool ssg_on;
  volatile bool rhy_on;
  volatile bool async_on;
  volatile bool stop_req;

  // 合成ホットループ用ルックアップ表を構造体（SRAM）内へ内蔵し、
  // Core 0 合成中の PSRAM .rodata 参照を完全にゼロ化する（合計 736 B）
  uint16_t tbl_qsin[256];
  uint16_t tbl_exp[64];
  uint16_t tbl_eg_inc[32];
  int16_t tbl_ssg_vol[16];

  synth_reg_ev_t reg_q[SYNTH_REGQ_SIZE];
  volatile uint32_t reg_wr;
  volatile uint32_t reg_rd;

  volatile uint32_t target_samp; // Core 1 が進行させたサンプル時刻
  uint32_t synth_samp;           // Core 0 が合成完了したサンプル時刻

  int16_t pcm_q[(SYNTH_PCMQ_FRAMES * 2u)];
  volatile uint32_t pcm_wr;
  volatile uint32_t pcm_rd;
};

// 正弦波 1/4 周期（256 点、振幅 0..4095）
static const uint16_t k_qsin256[256] = {
    0,    25,   50,   75,   100,  125,  150,  175,  200,  225,  250,  275,
    300,  325,  350,  375,  400,  425,  450,  474,  499,  524,  549,  574,
    598,  623,  648,  672,  697,  721,  746,  770,  795,  819,  844,  868,
    892,  917,  941,  965,  989,  1013, 1037, 1061, 1085, 1109, 1133, 1157,
    1181, 1204, 1228, 1252, 1275, 1299, 1322, 1345, 1369, 1392, 1415, 1438,
    1461, 1484, 1507, 1530, 1553, 1575, 1598, 1621, 1643, 1666, 1688, 1710,
    1733, 1755, 1777, 1799, 1821, 1843, 1865, 1886, 1908, 1930, 1951, 1973,
    1994, 2015, 2036, 2058, 2079, 2099, 2120, 2141, 2162, 2182, 2203, 2223,
    2243, 2263, 2284, 2304, 2323, 2343, 2363, 2383, 2402, 2421, 2441, 2460,
    2479, 2498, 2517, 2536, 2554, 2573, 2591, 2610, 2628, 2646, 2664, 2682,
    2700, 2718, 2735, 2753, 2770, 2788, 2805, 2822, 2839, 2856, 2872, 2889,
    2906, 2922, 2938, 2954, 2970, 2986, 3002, 3018, 3033, 3049, 3064, 3079,
    3095, 3110, 3124, 3139, 3154, 3168, 3183, 3197, 3211, 3225, 3239, 3253,
    3266, 3280, 3293, 3307, 3320, 3333, 3346, 3358, 3371, 3383, 3396, 3408,
    3420, 3432, 3444, 3456, 3467, 3479, 3490, 3501, 3512, 3523, 3534, 3545,
    3555, 3566, 3576, 3586, 3596, 3606, 3616, 3626, 3635, 3645, 3654, 3663,
    3672, 3681, 3690, 3699, 3707, 3716, 3724, 3732, 3740, 3748, 3756, 3763,
    3771, 3778, 3786, 3793, 3800, 3807, 3814, 3820, 3827, 3833, 3840, 3846,
    3852, 3858, 3864, 3870, 3875, 3881, 3886, 3891, 3896, 3901, 3906, 3911,
    3916, 3920, 3925, 3929, 3933, 3937, 3941, 3945, 3949, 3953, 3956, 3960,
    3963, 3966, 3969, 3972, 3975, 3978, 3981, 3983, 3986, 3988, 3990, 3992,
    3994, 3996, 3998, 4000,
};

// 2^(-x/64) 指数減衰表（64 点、0..4096）: 10bit 減衰 (0..1023) -> 音量係数
static const uint16_t k_exp64[64] = {
    4096, 4052, 4008, 3965, 3922, 3880, 3838, 3797, 3756, 3716, 3676, 3636,
    3597, 3558, 3520, 3482, 3444, 3407, 3371, 3334, 3298, 3263, 3228, 3193,
    3158, 3124, 3091, 3057, 3024, 2992, 2960, 2928, 2896, 2865, 2834, 2804,
    2773, 2743, 2714, 2685, 2656, 2627, 2599, 2571, 2543, 2516, 2488, 2462,
    2435, 2409, 2383, 2357, 2332, 2307, 2282, 2257, 2233, 2209, 2185, 2161,
    2138, 2115, 2092, 2070,
};

// エンベロープ速度表（0..31 -> 4 サンプル 181us あたりの Q8 減衰増分）
static const uint16_t k_eg_inc[32] = {
    0,   1,    1,    2,    2,    3,    4,    5,    7,    9,    12,
    16,  21,   28,   37,   50,   66,   88,   118,  157,  210,  280,
    374, 498,  664,  886,  1180, 1574, 2100, 2800, 3800, 6000,
};

// SSG 4bit 対数音量（YM2608B バランス調整済み）
static const int16_t k_ssg_vol[16] = {
    0,   16,  24,  34,  48,  68,  96,  136,
    192, 272, 384, 544, 768, 1088, 1536, 2176,
};

// Yamaha ADPCM-A 49 段ステップ表とインデックス増分
static const uint16_t k_adpcm_step[49] = {
    16,   17,   19,   21,   23,   25,   28,   31,   34,   37,
    41,   45,   50,   55,   60,   66,   73,   80,   88,   97,
    107,  118,  130,  143,  157,  173,  190,  209,  230,  253,
    279,  307,  337,  371,  408,  449,  494,  544,  598,  658,
    724,  796,  876,  963,  1060, 1166, 1282, 1411, 1552,
};
static const int8_t k_adpcm_adj[8] = {-1, -1, -1, -1, 2, 5, 7, 9};

// YM2608 リズム 6ch の Tetorica ROM 開始・終了位置
static const uint16_t k_rhy_start[6] = {0x0000u, 0x01C0u, 0x0440u,
                                        0x1B80u, 0x1D00u, 0x1F80u};
static const uint16_t k_rhy_end[6] = {0x01BFu, 0x043Fu, 0x1B7Fu,
                                      0x1CFFu, 0x1F7Fu, 0x1FFFu};

static inline void synth_dmb(void) {
#if defined(__arm__)
  __asm__ volatile("dmb" ::: "memory");
#else
  __sync_synchronize();
#endif
}

static inline int32_t sin1024(const pc98_synth_t *s, uint32_t ph10) {
  uint32_t q = (((ph10 >> 8) & 3u));
  uint32_t i = ((ph10 & 255u));
  int32_t v = (int32_t)((((q & 1u) != 0u) ? s->tbl_qsin[(255u - i)]
                                          : s->tbl_qsin[i]));
  return ((((q & 2u) != 0u) ? (-v) : v));
}

static inline int32_t atten_gain(const pc98_synth_t *s, int32_t att10) {
  if ((att10 >= 960)) {
    return 0;
  }
  if ((att10 <= 0)) {
    return 4096;
  }
  uint32_t sh = (((uint32_t)att10 >> 6));
  uint32_t idx = (((uint32_t)att10 & 63u));
  return (((int32_t)s->tbl_exp[idx] >> sh));
}

static void fm_update_steps(pc98_synth_t *s, uint32_t ch) {
  static const int32_t k_dt_off[4] = {0, 8, 18, 28};
  fm_ch_t *c = (&s->fm[ch]);
  uint32_t base =
      (uint32_t)((((uint64_t)((uint32_t)c->fnum << c->block) *
                   (uint64_t)s->fm_rate_q12) >>
                  12));
  for (int i = 0; (i < 4); (i++)) {
    fm_op_t *op = (&c->op[i]);
    uint32_t st =
        (((op->mul == 0u) ? (base >> 1) : (base * (uint32_t)op->mul)));
    int32_t dt = ((k_dt_off[(op->dt & 3u)] * (int32_t)(c->block + 1u)));
    if (((op->dt & 4u) != 0u)) {
      dt = (-dt);
    }
    int32_t res = (((int32_t)st + dt));
    op->step = (((res > 0) ? (uint32_t)res : 1u));
  }
}

static void ssg_update_step(pc98_synth_t *s, uint32_t ch) {
  uint32_t tp = (((uint32_t)s->ssg_reg[(ch * 2u)] |
                  (((uint32_t)s->ssg_reg[((ch * 2u) + 1u)] & 0x0Fu) << 8)));
  if ((tp == 0u)) {
    s->ssg_step[ch] = 0u;
    return;
  }
  uint64_t num = (((uint64_t)124800u << 24));
  uint64_t den = (((uint64_t)tp * (uint64_t)s->sample_rate));
  s->ssg_step[ch] = (uint32_t)(num / den);
}

static void synth_reset(pc98_synth_t *s) {
  memset(s->fm, 0, sizeof(s->fm));
  memset(s->fm_hi_latch, 0, sizeof(s->fm_hi_latch));
  memset(s->ssg_reg, 0, sizeof(s->ssg_reg));
  memset(s->ssg_phase, 0, sizeof(s->ssg_phase));
  memset(s->ssg_step, 0, sizeof(s->ssg_step));
  memset(s->rhy, 0, sizeof(s->rhy));
  s->ssg_reg[7] = 0x3Fu;
  s->ssg_lfsr = 0x1FFFFu;
  s->ssg_noise_phase = 0u;
  s->ssg_noise_step = 0u;
  s->ssg_env_phase = 0u;
  s->ssg_env_step = 0u;
  s->ssg_env_val = 0u;
  s->ssg_env_dir = 0;
  s->irq_enable = 0x1Fu;
  s->eg_div = 0u;
  s->rhy_tl = 0x3Fu;
  s->rhy_phase = 0u;
  s->rhy_cur_l = 0;
  s->rhy_cur_r = 0;
  for (int ch = 0; (ch < 6); (ch++)) {
    s->fm[ch].pan = 0xC0u;
    for (int op = 0; (op < 4); (op++)) {
      s->fm[ch].op[op].env = ((1023 << 8));
      s->fm[ch].op[op].state = EG_OFF;
    }
    s->rhy[ch].start = k_rhy_start[ch];
    s->rhy[ch].end = k_rhy_end[ch];
    s->rhy[ch].pan_lv = 0xDFu;
  }
  s->fm_on = false;
  s->ssg_on = false;
  s->rhy_on = false;
}

static void synth_mark_activity(pc98_synth_t *s, uint8_t bank, uint8_t reg,
                                uint8_t val) {
  if ((bank == 0u)) {
    if (((reg == 0x28u) && ((val & 0xF0u) != 0u))) {
      s->fm_on = true;
    } else if ((((reg >= 0x08u) && (reg <= 0x0Au)) && ((val & 0x1Fu) != 0u))) {
      s->ssg_on = true;
    } else if ((((s->is_opna && (reg == 0x10u)) && ((val & 0x80u) == 0u)) &&
                ((val & 0x3Fu) != 0u))) {
      s->rhy_on = true;
    }
  }
}

static void synth_apply_write(pc98_synth_t *s, uint8_t bank, uint8_t reg,
                              uint8_t val) {
  if ((bank == 0u)) {
    if ((reg < 0x10u)) {
      // SSG レジスタ 0x00..0x0F
      s->ssg_reg[reg] = val;
      if ((reg < 6u)) {
        ssg_update_step(s, (uint32_t)(reg >> 1));
      } else if ((reg == 6u)) {
        uint32_t np = ((((val & 0x1Fu) != 0u) ? (uint32_t)(val & 0x1Fu) : 1u));
        s->ssg_noise_step =
            (uint32_t)((((uint64_t)124800u << 16) /
                        ((uint64_t)np * (uint64_t)s->sample_rate)));
      } else if (((reg == 11u) || (reg == 12u))) {
        uint32_t ep = (((uint32_t)s->ssg_reg[11] |
                        ((uint32_t)s->ssg_reg[12] << 8)));
        if ((ep == 0u)) {
          ep = 1u;
        }
        s->ssg_env_step =
            (uint32_t)((((uint64_t)124800u << 16) /
                        ((uint64_t)ep * (uint64_t)s->sample_rate)));
      } else if ((reg == 13u)) {
        s->ssg_env_phase = 0u;
        s->ssg_env_cont = (((val & 0x08u) != 0u));
        bool atk = (((val & 0x04u) != 0u));
        s->ssg_env_alt = (((val & 0x02u) != 0u));
        s->ssg_env_hold = (((val & 0x01u) != 0u));
        s->ssg_env_val = ((atk ? 0u : 15u));
        s->ssg_env_dir = ((atk ? 1 : -1));
      }
      return;
    }
    if (((reg < 0x20u) && s->is_opna)) {
      // ADPCM-A リズムレジスタ 0x10..0x1D
      if ((reg == 0x10u)) {
        bool dump = (((val & 0x80u) != 0u));
        for (int i = 0; (i < 6); (i++)) {
          if ((((val >> i) & 1u) != 0u)) {
            if (dump) {
              s->rhy[i].playing = false;
            } else {
              s->rhy[i].pos = s->rhy[i].start;
              s->rhy[i].nibble = 0u;
              s->rhy[i].acc = 0;
              s->rhy[i].step_idx = 0;
              s->rhy[i].playing = true;
            }
          }
        }
      } else if ((reg == 0x11u)) {
        s->rhy_tl = ((val & 0x3Fu));
      } else if (((reg >= 0x18u) && (reg <= 0x1Du))) {
        s->rhy[(reg - 0x18u)].pan_lv = val;
      }
      return;
    }
    if ((reg == 0x29u)) {
      s->irq_enable = val;
      return;
    }
    if ((reg == 0x28u)) {
      uint8_t ch = ((val & 7u));
      if ((ch >= 4u)) {
        ch = (uint8_t)(ch - 1u);
      }
      if ((ch < 6u)) {
        fm_ch_t *c = (&s->fm[ch]);
        uint8_t km = (((val >> 4) & 0x0Fu));
        for (int op = 0; (op < 4); (op++)) {
          bool on = ((((km >> op) & 1u) != 0u));
          bool was = ((((c->keyon_mask >> op) & 1u) != 0u));
          if ((on && (!was))) {
            c->op[op].phase = 0u;
            if ((c->op[op].ar >= 31u)) {
              c->op[op].env = 0;
              c->op[op].state = EG_DEC;
            } else {
              c->op[op].state = EG_ATK;
            }
          } else if (((!on) && was)) {
            if ((c->op[op].state != EG_OFF)) {
              c->op[op].state = EG_REL;
            }
          }
        }
        c->keyon_mask = km;
      }
      return;
    }
  } else if ((!s->is_opna)) {
    return;
  }

  // FM オペレータ・チャンネルレジスタ (0x30..0xB6)
  if ((reg < 0x30u)) {
    return;
  }
  uint32_t ch_off = ((reg & 3u));
  if ((ch_off == 3u)) {
    return;
  }
  uint32_t ch = ((((bank != 0u) ? 3u : 0u) + ch_off));
  if ((reg < 0xA0u)) {
    // スロット番号: 0(+0)=op0, 1(+4)=op2, 2(+8)=op1, 3(+12)=op3
    static const uint8_t k_slot_map[4] = {0u, 2u, 1u, 3u};
    uint8_t opi = k_slot_map[((reg >> 2) & 3u)];
    fm_op_t *op = (&s->fm[ch].op[opi]);
    uint8_t grp = ((reg & 0xF0u));
    if ((grp == 0x30u)) {
      op->mul = ((val & 0x0Fu));
      op->dt = (((val >> 4) & 7u));
      fm_update_steps(s, ch);
    } else if ((grp == 0x40u)) {
      op->tl = ((val & 0x7Fu));
    } else if ((grp == 0x50u)) {
      op->ar = ((val & 0x1Fu));
      op->ks = (((val >> 6) & 3u));
    } else if ((grp == 0x60u)) {
      op->dr = ((val & 0x1Fu));
    } else if ((grp == 0x70u)) {
      op->sr = ((val & 0x1Fu));
    } else if ((grp == 0x80u)) {
      op->rr = ((val & 0x0Fu));
      op->sl = (((val >> 4) & 0x0Fu));
    }
    return;
  }
  if (((reg >= 0xA4u) && (reg <= 0xA6u))) {
    s->fm_hi_latch[ch] = val;
  } else if ((reg <= 0xA2u)) {
    uint8_t hi = s->fm_hi_latch[ch];
    s->fm[ch].fnum = (uint16_t)((((uint16_t)(hi & 7u) << 8) | (uint16_t)val));
    s->fm[ch].block = (((hi >> 3) & 7u));
    fm_update_steps(s, ch);
  } else if (((reg >= 0xB0u) && (reg <= 0xB2u))) {
    s->fm[ch].alg = ((val & 7u));
    s->fm[ch].fb = (((val >> 3) & 7u));
  } else if (((reg >= 0xB4u) && (reg <= 0xB6u))) {
    s->fm[ch].pan = ((val & 0xC0u));
  }
}

static bool synth_drain_regq_upto(pc98_synth_t *s, uint32_t upto_samp) {
  uint32_t rd = s->reg_rd;
  uint32_t wr = s->reg_wr;
  synth_dmb();
  bool any = false;
  while ((rd != wr)) {
    const synth_reg_ev_t *ev = (&s->reg_q[(rd & SYNTH_REGQ_MASK)]);
    if (((int32_t)(ev->samp - upto_samp) > 0)) {
      break;
    }
    uint32_t pk = ev->data;
    synth_apply_write(s, (uint8_t)(pk >> 16), (uint8_t)((pk >> 8) & 0xFFu),
                      (uint8_t)(pk & 0xFFu));
    rd++;
    any = true;
  }
  if (any) {
    synth_dmb();
    s->reg_rd = rd;
  }
  return any;
}

static void fm_step_eg(const pc98_synth_t *s, fm_ch_t *c) {
  for (int i = 0; (i < 4); (i++)) {
    fm_op_t *op = (&c->op[i]);
    if ((op->state == EG_OFF)) {
      continue;
    }
    if ((op->state == EG_ATK)) {
      uint32_t inc = s->tbl_eg_inc[op->ar];
      if ((inc > 0u)) {
        int32_t d = ((((op->env * (int32_t)inc) >> 14) + (int32_t)(inc * 3u)));
        op->env -= d;
        if ((op->env <= 0)) {
          op->env = 0;
          op->state = EG_DEC;
        }
      }
    } else if ((op->state == EG_DEC)) {
      int32_t sl_lvl = ((((op->sl == 15u) ? 31 : (int32_t)op->sl) << 13));
      op->env += (int32_t)s->tbl_eg_inc[op->dr];
      if ((op->env >= sl_lvl)) {
        op->env = sl_lvl;
        op->state = EG_SUS;
      }
    } else if ((op->state == EG_SUS)) {
      op->env += (int32_t)s->tbl_eg_inc[op->sr];
      if ((op->env >= (960 << 8))) {
        op->env = ((1023 << 8));
        op->state = EG_OFF;
      }
    } else {
      uint32_t rr_idx = ((((uint32_t)op->rr * 2u) + 1u));
      op->env += (int32_t)s->tbl_eg_inc[rr_idx];
      if ((op->env >= (960 << 8))) {
        op->env = ((1023 << 8));
        op->state = EG_OFF;
      }
    }
  }
}

static inline int32_t op_eval(const pc98_synth_t *s, fm_op_t *op, int32_t mod) {
  op->phase += op->step;
  int32_t att = (((op->env >> 8) + ((int32_t)op->tl << 3)));
  if ((att >= 960)) {
    return 0;
  }
  uint32_t ph10 = ((((op->phase >> 14) + (uint32_t)mod) & 1023u));
  return (((sin1024(s, ph10) * atten_gain(s, att)) >> 12));
}

static void rhy_clock_one(pc98_synth_t *s, int32_t *ol, int32_t *or_) {
  int32_t ml = 0;
  int32_t mr = 0;
  int32_t master_att = (((63 - (int32_t)s->rhy_tl) * 8));
  bool any = false;
  for (int i = 0; (i < 6); (i++)) {
    rhy_ch_t *r = (&s->rhy[i]);
    if ((!r->playing)) {
      continue;
    }
    any = true;
    uint8_t byte = ym2608_rhythm_rom[(r->pos & 0x1FFFu)];
    uint8_t code = ((((r->nibble == 0u) ? (byte >> 4) : (byte & 0x0Fu))));
    r->nibble ^= 1u;
    if ((r->nibble == 0u)) {
      r->pos++;
      if ((r->pos > r->end)) {
        r->playing = false;
      }
    }
    int32_t step = (int32_t)k_adpcm_step[r->step_idx];
    int32_t diff = ((((((int32_t)(code & 7u) * 2) + 1) * step) >> 3));
    if (((code & 8u) != 0u)) {
      diff = (-diff);
    }
    r->acc = (int16_t)(r->acc + diff);
    if ((r->acc > 2047)) {
      r->acc = 2047;
    } else if ((r->acc < -2048)) {
      r->acc = -2048;
    }
    int32_t nidx = ((r->step_idx + (int32_t)k_adpcm_adj[(code & 7u)]));
    if ((nidx < 0)) {
      nidx = 0;
    } else if ((nidx > 48)) {
      nidx = 48;
    }
    r->step_idx = (int16_t)nidx;

    int32_t il = ((31 - (int32_t)(r->pan_lv & 0x1Fu)));
    int32_t gain = atten_gain(s, (master_att + (il * 16)));
    int32_t v = ((((int32_t)r->acc * gain) >> 10));
    if (((r->pan_lv & 0x80u) != 0u)) {
      ml += v;
    }
    if (((r->pan_lv & 0x40u) != 0u)) {
      mr += v;
    }
  }
  if ((!any)) {
    s->rhy_on = false;
  }
  (*ol) = ml;
  (*or_) = mr;
}

static void synth_render(pc98_synth_t *s, int32_t *mix_lr, uint32_t frames) {
  if ((((!s->fm_on) && (!s->ssg_on)) && (!s->rhy_on))) {
    return;
  }
  int max_fm = (((s->is_opna && ((s->irq_enable & 0x80u) != 0u)) ? 6 : 3));
  uint8_t ssg_mix = s->ssg_reg[7];

  for (uint32_t i = 0u; (i < frames); (i++)) {
    int32_t l = 0;
    int32_t r = 0;

    // 1. FM 6ch (ネイティブ sample_rate、EG は 4 サンプルに 1 回更新)
    if (s->fm_on) {
      bool do_eg = (((s->eg_div & 3u) == 0u));
      s->eg_div++;
      bool any_fm = false;
      for (int ch = 0; (ch < max_fm); (ch++)) {
        fm_ch_t *c = (&s->fm[ch]);
        if (((((c->op[0].state == EG_OFF) && (c->op[1].state == EG_OFF)) &&
              (c->op[2].state == EG_OFF)) &&
             (c->op[3].state == EG_OFF))) {
          continue;
        }
        any_fm = true;
        if (do_eg) {
          fm_step_eg(s, c);
        }
        int32_t fb_mod =
            (((c->fb != 0u)
                  ? (((int32_t)c->fb_prev[0] + (int32_t)c->fb_prev[1]) >>
                     (10u - c->fb))
                  : 0));
        int32_t o0 = op_eval(s, (&c->op[0]), fb_mod);
        c->fb_prev[1] = c->fb_prev[0];
        c->fb_prev[0] = (int16_t)o0;

        int32_t out = 0;
        switch (c->alg) {
        case 0: {
          int32_t o1 = op_eval(s, (&c->op[1]), (o0 >> 2));
          int32_t o2 = op_eval(s, (&c->op[2]), (o1 >> 2));
          out = op_eval(s, (&c->op[3]), (o2 >> 2));
          break;
        }
        case 1: {
          int32_t o1 = op_eval(s, (&c->op[1]), 0);
          int32_t o2 = op_eval(s, (&c->op[2]), ((o0 + o1) >> 2));
          out = op_eval(s, (&c->op[3]), (o2 >> 2));
          break;
        }
        case 2: {
          int32_t o1 = op_eval(s, (&c->op[1]), 0);
          int32_t o2 = op_eval(s, (&c->op[2]), (o1 >> 2));
          out = op_eval(s, (&c->op[3]), ((o0 + o2) >> 2));
          break;
        }
        case 3: {
          int32_t o1 = op_eval(s, (&c->op[1]), (o0 >> 2));
          int32_t o2 = op_eval(s, (&c->op[2]), 0);
          out = op_eval(s, (&c->op[3]), ((o1 + o2) >> 2));
          break;
        }
        case 4: {
          int32_t o1 = op_eval(s, (&c->op[1]), (o0 >> 2));
          int32_t o2 = op_eval(s, (&c->op[2]), 0);
          int32_t o3 = op_eval(s, (&c->op[3]), (o2 >> 2));
          out = ((o1 + o3));
          break;
        }
        case 5: {
          int32_t m = ((o0 >> 2));
          out = (((op_eval(s, (&c->op[1]), m) + op_eval(s, (&c->op[2]), m)) +
                  op_eval(s, (&c->op[3]), m)));
          break;
        }
        case 6: {
          int32_t o1 = op_eval(s, (&c->op[1]), (o0 >> 2));
          out = (((o1 + op_eval(s, (&c->op[2]), 0)) +
                  op_eval(s, (&c->op[3]), 0)));
          break;
        }
        default: {
          out = ((((o0 + op_eval(s, (&c->op[1]), 0)) +
                   op_eval(s, (&c->op[2]), 0)) +
                  op_eval(s, (&c->op[3]), 0)));
          break;
        }
        }
        // スケール調整 (OPNA 6ch 合成でクリップしない適切な音量へ)
        out = ((out >> 1));
        if (((!s->is_opna) || ((c->pan & 0x80u) != 0u))) {
          l += out;
        }
        if (((!s->is_opna) || ((c->pan & 0x40u) != 0u))) {
          r += out;
        }
      }
      if ((!any_fm)) {
        s->fm_on = false;
      }
    }

    // 2. SSG 3ch + ノイズ + ハードウェアエンベロープ
    if (s->ssg_on) {
      s->ssg_noise_phase += s->ssg_noise_step;
      if ((s->ssg_noise_phase >= 65536u)) {
        s->ssg_noise_phase &= 0xFFFFu;
        uint32_t b = (((s->ssg_lfsr ^ (s->ssg_lfsr >> 3)) & 1u));
        s->ssg_lfsr = (((s->ssg_lfsr >> 1) | (b << 16)));
      }
      if ((s->ssg_env_dir != 0)) {
        s->ssg_env_phase += s->ssg_env_step;
        while ((s->ssg_env_phase >= 65536u)) {
          s->ssg_env_phase -= 65536u;
          int32_t nv = (((int32_t)s->ssg_env_val + (int32_t)s->ssg_env_dir));
          if (((nv < 0) || (nv > 15))) {
            if ((!s->ssg_env_cont)) {
              s->ssg_env_val = 0u;
              s->ssg_env_dir = 0;
              break;
            }
            if (s->ssg_env_hold) {
              s->ssg_env_val =
                  (((s->ssg_env_alt ? ((nv < 0) ? 15u : 0u)
                                    : ((nv < 0) ? 0u : 15u))));
              s->ssg_env_dir = 0;
              break;
            }
            if (s->ssg_env_alt) {
              s->ssg_env_dir = (int8_t)(-s->ssg_env_dir);
              s->ssg_env_val = (((nv < 0) ? 0u : 15u));
            } else {
              s->ssg_env_val = (((nv < 0) ? 15u : 0u));
            }
          } else {
            s->ssg_env_val = (uint8_t)nv;
          }
        }
      }
      int32_t sm = 0;
      bool nbit = (((s->ssg_lfsr & 1u) != 0u));
      for (int ch = 0; (ch < 3); (ch++)) {
        uint8_t vr = s->ssg_reg[(8 + ch)];
        uint8_t vol_idx =
            ((((vr & 0x10u) != 0u) ? s->ssg_env_val : (uint8_t)(vr & 0x0Fu)));
        if ((vol_idx == 0u)) {
          continue;
        }
        bool t_en = ((((ssg_mix >> ch) & 1u) == 0u));
        bool n_en = ((((ssg_mix >> (ch + 3)) & 1u) == 0u));
        bool hi = true;
        if (t_en) {
          s->ssg_phase[ch] += s->ssg_step[ch];
          hi = (((s->ssg_phase[ch] & 0x00800000u) != 0u));
        }
        if (n_en) {
          hi = ((hi && nbit));
        }
        if ((t_en || n_en)) {
          sm += (((hi ? (int32_t)s->tbl_ssg_vol[vol_idx]
                      : (-(int32_t)s->tbl_ssg_vol[vol_idx]))));
        }
      }
      l += sm;
      r += sm;
    }

    // 3. ADPCM-A リズム 6ch (18.49kHz -> sample_rate)
    if (s->rhy_on) {
      s->rhy_phase += s->rhy_step;
      while ((s->rhy_phase >= 65536u)) {
        s->rhy_phase -= 65536u;
        rhy_clock_one(s, (&s->rhy_cur_l), (&s->rhy_cur_r));
      }
      l += s->rhy_cur_l;
      r += s->rhy_cur_r;
    }

    // 全体音量を +50% (1.5 倍) して実機スピーカーでの聴感を適正化
    mix_lr[(i * 2u)] += ((l + (l >> 1)));
    mix_lr[((i * 2u) + 1u)] += ((r + (r >> 1)));
  }
}

static void synth_cb_write(void *ctx, uint8_t bank, uint8_t reg, uint8_t val) {
  pc98_synth_t *s = (pc98_synth_t *)ctx;
  if ((!s)) {
    return;
  }
  synth_mark_activity(s, bank, reg, val);
  if (s->async_on) {
    uint32_t wr = s->reg_wr;
    uint32_t rd = s->reg_rd;
    if (((wr - rd) < SYNTH_REGQ_SIZE)) {
      synth_reg_ev_t *ev = (&s->reg_q[(wr & SYNTH_REGQ_MASK)]);
      ev->samp = s->target_samp;
      ev->data =
          (((((uint32_t)bank << 16) | ((uint32_t)reg << 8)) | (uint32_t)val));
      synth_dmb();
      s->reg_wr = ((wr + 1u));
    }
  } else {
    synth_apply_write(s, bank, reg, val);
  }
}

static bool synth_cb_active(void *ctx) {
  const pc98_synth_t *s = (const pc98_synth_t *)ctx;
  if ((!s)) {
    return false;
  }
  return (((s->fm_on || s->ssg_on) || s->rhy_on));
}

static void synth_cb_mix(void *ctx, int32_t *mix_lr, uint32_t frames,
                         uint32_t sample_rate) {
  pc98_synth_t *s = (pc98_synth_t *)ctx;
  if ((!s)) {
    return;
  }
  if (s->async_on) {
    uint32_t rd = s->pcm_rd;
    uint32_t wr = s->pcm_wr;
    synth_dmb();
    uint32_t avail = ((wr - rd));
    uint32_t take = (((avail < frames) ? avail : frames));
    for (uint32_t i = 0u; (i < take); (i++)) {
      uint32_t idx = (((rd + i) & SYNTH_PCMQ_MASK));
      mix_lr[(i * 2u)] += (int32_t)s->pcm_q[(idx * 2u)];
      mix_lr[((i * 2u) + 1u)] += (int32_t)s->pcm_q[((idx * 2u) + 1u)];
    }
    synth_dmb();
    s->pcm_rd = ((rd + take));
    return;
  }
  if ((((!s->fm_on) && (!s->ssg_on)) && (!s->rhy_on))) {
    return;
  }
  (void)sample_rate;
  synth_render(s, mix_lr, frames);
}

pc98_synth_t *pc98_synth_create(bool is_opna, uint32_t sample_rate,
                                void *(*alloc_fn)(uint32_t size),
                                void (*free_fn)(void *ptr)) {
  if ((!alloc_fn)) {
    return NULL;
  }
  pc98_synth_t *s = (pc98_synth_t *)alloc_fn((uint32_t)sizeof(pc98_synth_t));
  if ((!s)) {
    return NULL;
  }
  memset(s, 0, sizeof(*s));
  memcpy(s->tbl_qsin, k_qsin256, sizeof(s->tbl_qsin));
  memcpy(s->tbl_exp, k_exp64, sizeof(s->tbl_exp));
  memcpy(s->tbl_eg_inc, k_eg_inc, sizeof(s->tbl_eg_inc));
  memcpy(s->tbl_ssg_vol, k_ssg_vol, sizeof(s->tbl_ssg_vol));
  s->free_fn = free_fn;
  s->is_opna = is_opna;
  s->sample_rate = (((sample_rate > 0u) ? sample_rate : 22050u));
  s->fm_rate_q12 =
      (uint32_t)((((uint64_t)55467u * 8u) * 4096u) / (uint64_t)s->sample_rate);
  s->rhy_step =
      (uint32_t)((((uint64_t)18489u << 16) / (uint64_t)s->sample_rate));
  synth_reset(s);
  return s;
}

void pc98_synth_destroy(pc98_synth_t *s) {
  if ((!s)) {
    return;
  }
  void (*ff)(void *) = s->free_fn;
  if (ff) {
    ff(s);
  }
}

void pc98_synth_attach(pc98_synth_t *s, pc98_opna_t *opna) {
  if ((!opna)) {
    return;
  }
  if ((!s)) {
    opna->synth_ctx = NULL;
    opna->synth_write = NULL;
    opna->synth_mix = NULL;
    opna->synth_active = NULL;
    return;
  }
  opna->synth_ctx = s;
  opna->synth_write = synth_cb_write;
  opna->synth_mix = synth_cb_mix;
  opna->synth_active = synth_cb_active;
}

void pc98_synth_set_async(pc98_synth_t *s, bool async_on) {
  if ((!s)) {
    return;
  }
  s->stop_req = false;
  s->async_on = async_on;
  synth_dmb();
}

void pc98_synth_stop_async(pc98_synth_t *s) {
  if ((!s)) {
    return;
  }
  s->stop_req = true;
  s->async_on = false;
  synth_dmb();
}

bool pc98_synth_is_async(const pc98_synth_t *s) {
  if ((!s)) {
    return false;
  }
  return s->async_on;
}

void pc98_synth_advance(pc98_synth_t *s, uint32_t samples) {
  if (((!s) || (samples == 0u))) {
    return;
  }
  synth_dmb();
  s->target_samp = ((s->target_samp + samples));
  synth_dmb();
}

uint32_t pc98_synth_pcm_avail(const pc98_synth_t *s) {
  if ((!s)) {
    return 0u;
  }
  uint32_t wr = s->pcm_wr;
  uint32_t rd = s->pcm_rd;
  synth_dmb();
  return ((wr - rd));
}

uint32_t pc98_synth_pipe_depth(const pc98_synth_t *s) {
  if ((!s)) {
    return 0u;
  }
  uint32_t tgt = s->target_samp;
  uint32_t rd = s->pcm_rd;
  synth_dmb();
  return ((tgt - rd));
}

bool pc98_synth_worker_step(pc98_synth_t *s) {
  if (((!s) || s->stop_req)) {
    return false;
  }
  bool did = synth_drain_regq_upto(s, s->synth_samp);
  uint32_t target = s->target_samp;
  synth_dmb();
  uint32_t want = ((target - s->synth_samp));
  if ((want == 0u)) {
    return did;
  }
  uint32_t wr = s->pcm_wr;
  uint32_t rd = s->pcm_rd;
  synth_dmb();
  uint32_t used = ((wr - rd));
  if ((used >= (SYNTH_PCMQ_FRAMES - 1u))) {
    return did;
  }
  uint32_t free_sp = (((SYNTH_PCMQ_FRAMES - 1u) - used));
  if ((want > free_sp)) {
    want = free_sp;
  }
  if ((want > 64u)) {
    want = 64u;
  }
  int32_t tmp[(64 * 2)];
  memset(tmp, 0, ((size_t)want * (2u * sizeof(int32_t))));
  uint32_t done = 0u;
  while ((done < want)) {
    (void)synth_drain_regq_upto(s, s->synth_samp);
    uint32_t run = ((want - done));
    uint32_t rrd = s->reg_rd;
    uint32_t rwr = s->reg_wr;
    synth_dmb();
    if ((rrd != rwr)) {
      uint32_t ev_samp = s->reg_q[(rrd & SYNTH_REGQ_MASK)].samp;
      int32_t dist = (int32_t)(ev_samp - s->synth_samp);
      if (((dist > 0) && ((uint32_t)dist < run))) {
        run = (uint32_t)dist;
      }
    }
    synth_render(s, (&tmp[(done * 2u)]), run);
    s->synth_samp = ((s->synth_samp + run));
    done += run;
  }
  for (uint32_t i = 0u; (i < want); (i++)) {
    int32_t l = tmp[(i * 2u)];
    int32_t r = tmp[((i * 2u) + 1u)];
    if ((l > 32767)) {
      l = 32767;
    } else if ((l < -32768)) {
      l = -32768;
    }
    if ((r > 32767)) {
      r = 32767;
    } else if ((r < -32768)) {
      r = -32768;
    }
    uint32_t idx = (((wr + i) & SYNTH_PCMQ_MASK));
    s->pcm_q[(idx * 2u)] = (int16_t)l;
    s->pcm_q[((idx * 2u) + 1u)] = (int16_t)r;
  }
  synth_dmb();
  s->pcm_wr = ((wr + want));
  return true;
}
