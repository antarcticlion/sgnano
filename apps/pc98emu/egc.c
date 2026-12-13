// PC-9801 テキスト VRAM + GRCG + EGC (Enhanced Graphic Charger)
// 16色実装（2026-12-06）
#include "pc98.h"
#include <string.h>

static const uint8_t k_default_pal[16][3] = {
    {0, 0, 0},  {0, 0, 10},  {10, 0, 0},  {10, 0, 10},
    {0, 10, 0}, {0, 10, 10}, {10, 10, 0}, {10, 10, 10},
    {5, 5, 5},  {0, 0, 15},  {15, 0, 0},  {15, 0, 15},
    {0, 15, 0}, {0, 15, 15}, {15, 15, 0}, {15, 15, 15},
};

// EGC の SFT/LENG ブロック転送。NP2kai（MIT、Copyright (c) 2017 AZO。元は
// Neko Project II、作者 yui 氏）の mem/memegc.c から移植した（関数・表・状態の
// 組は元と同じ形。グローバルの egc を g_es に、指す番地を添え字に直した）。
// 許諾の文は apps/pc98emu/LICENSE.NP2kai（2026-12-13 に出所を確かめて書き直した）
// 1 ビットのフォントパターンを 4 プレーンへ展開する。egc.buf は
// 「1 ソースバイトごとに 4 プレーン分を +0/+4/+8/+12 に置く」並び。
typedef struct {
  int func;
  uint32_t remain;
  uint32_t stack;
  int inpos;
  int outpos;
  uint8_t srcmask[2];
  uint8_t src[4][2];
  uint8_t last[4][2];
  uint8_t pat[4][2];
  uint8_t buf[544];
  uint8_t srcbit;
  uint8_t dstbit;
  uint8_t sft8bitl;
  uint8_t sft8bitr;
} egc_shift_t;

static egc_shift_t g_es;

static const uint8_t k_bytemask_u0[64] = {
    0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01,
    0xc0, 0x60, 0x30, 0x18, 0x0c, 0x06, 0x03, 0x01,
    0xe0, 0x70, 0x38, 0x1c, 0x0e, 0x07, 0x03, 0x01,
    0xf0, 0x78, 0x3c, 0x1e, 0x0f, 0x07, 0x03, 0x01,
    0xf8, 0x7c, 0x3e, 0x1f, 0x0f, 0x07, 0x03, 0x01,
    0xfc, 0x7e, 0x3f, 0x1f, 0x0f, 0x07, 0x03, 0x01,
    0xfe, 0x7f, 0x3f, 0x1f, 0x0f, 0x07, 0x03, 0x01,
    0xff, 0x7f, 0x3f, 0x1f, 0x0f, 0x07, 0x03, 0x01,
};

static const uint8_t k_bytemask_u1[8] = {
    0x80, 0xc0, 0xe0, 0xf0, 0xf8, 0xfc, 0xfe, 0xff,
};

static const uint8_t k_bytemask_d0[64] = {
    0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80,
    0x03, 0x06, 0x0c, 0x18, 0x30, 0x60, 0xc0, 0x80,
    0x07, 0x0e, 0x1c, 0x38, 0x70, 0xe0, 0xc0, 0x80,
    0x0f, 0x1e, 0x3c, 0x78, 0xf0, 0xe0, 0xc0, 0x80,
    0x1f, 0x3e, 0x7c, 0xf8, 0xf0, 0xe0, 0xc0, 0x80,
    0x3f, 0x7e, 0xfc, 0xf8, 0xf0, 0xe0, 0xc0, 0x80,
    0x7f, 0xfe, 0xfc, 0xf8, 0xf0, 0xe0, 0xc0, 0x80,
    0xff, 0xfe, 0xfc, 0xf8, 0xf0, 0xe0, 0xc0, 0x80,
};

static const uint8_t k_bytemask_d1[8] = {
    0x01, 0x03, 0x07, 0x0f, 0x1f, 0x3f, 0x7f, 0xff,
};

static void egcshift(const pc98_video_t *v) {
  g_es.remain = (((uint32_t)(v->egc_leng & 0x0FFFu) + 1u));
  g_es.func = (int)((v->egc_sft >> 12) & 1u);
  if ((g_es.func == 0)) {
    g_es.inpos = 0;
    g_es.outpos = 0;
  } else {
    g_es.inpos = (((4096 / 8) + 3));
    g_es.outpos = (((4096 / 8) + 3));
  }
  g_es.srcbit = (uint8_t)(v->egc_sft & 0x0Fu);
  g_es.dstbit = (uint8_t)((v->egc_sft >> 4) & 0x0Fu);
  uint8_t src8 = (uint8_t)(g_es.srcbit & 0x07u);
  uint8_t dst8 = (uint8_t)(g_es.dstbit & 0x07u);
  if ((src8 < dst8)) {
    g_es.func += 2;
    g_es.sft8bitr = (uint8_t)(dst8 - src8);
    g_es.sft8bitl = (uint8_t)(8u - g_es.sft8bitr);
  } else if ((src8 > dst8)) {
    g_es.func += 4;
    g_es.sft8bitl = (uint8_t)(src8 - dst8);
    g_es.sft8bitr = (uint8_t)(8u - g_es.sft8bitl);
  }
  g_es.stack = 0u;
}

static void egc_shift_reset(const pc98_video_t *v) {
  memset((&g_es), 0, sizeof(g_es));
  egcshift(v);
}

static void egcsftb_upn_sub(pc98_video_t *v, uint32_t ext) {
  (void)v;
  if ((g_es.dstbit >= 8u)) {
    g_es.dstbit = ((g_es.dstbit - 8u));
    g_es.srcmask[ext] = 0u;
    return;
  }
  if ((g_es.dstbit != 0u)) {
    if (((g_es.dstbit + g_es.remain) >= 8u)) {
      g_es.srcmask[ext] = k_bytemask_u0[(g_es.dstbit + (7u * 8u))];
      g_es.remain = ((g_es.remain - (8u - g_es.dstbit)));
      g_es.dstbit = 0u;
    } else {
      g_es.srcmask[ext] =
          k_bytemask_u0[(g_es.dstbit + ((g_es.remain - 1u) * 8u))];
      g_es.remain = 0u;
      g_es.dstbit = 0u;
    }
  } else {
    if ((g_es.remain >= 8u)) {
      g_es.remain = ((g_es.remain - 8u));
    } else {
      g_es.srcmask[ext] = k_bytemask_u1[(g_es.remain - 1u)];
      g_es.remain = 0u;
    }
  }
  g_es.src[0][ext] = g_es.buf[(g_es.outpos + 0)];
  g_es.src[1][ext] = g_es.buf[(g_es.outpos + 4)];
  g_es.src[2][ext] = g_es.buf[(g_es.outpos + 8)];
  g_es.src[3][ext] = g_es.buf[(g_es.outpos + 12)];
  g_es.outpos++;
}

static void egcsftb_dnn_sub(pc98_video_t *v, uint32_t ext) {
  (void)v;
  if ((g_es.dstbit >= 8u)) {
    g_es.dstbit = ((g_es.dstbit - 8u));
    g_es.srcmask[ext] = 0u;
    return;
  }
  if ((g_es.dstbit != 0u)) {
    if (((g_es.dstbit + g_es.remain) >= 8u)) {
      g_es.srcmask[ext] = k_bytemask_d0[(g_es.dstbit + (7u * 8u))];
      g_es.remain = ((g_es.remain - (8u - g_es.dstbit)));
      g_es.dstbit = 0u;
    } else {
      g_es.srcmask[ext] =
          k_bytemask_d0[(g_es.dstbit + ((g_es.remain - 1u) * 8u))];
      g_es.remain = 0u;
      g_es.dstbit = 0u;
    }
  } else {
    if ((g_es.remain >= 8u)) {
      g_es.remain = ((g_es.remain - 8u));
    } else {
      g_es.srcmask[ext] = k_bytemask_d1[(g_es.remain - 1u)];
      g_es.remain = 0u;
    }
  }
  g_es.src[0][ext] = g_es.buf[(g_es.outpos + 0)];
  g_es.src[1][ext] = g_es.buf[(g_es.outpos + 4)];
  g_es.src[2][ext] = g_es.buf[(g_es.outpos + 8)];
  g_es.src[3][ext] = g_es.buf[(g_es.outpos + 12)];
  g_es.outpos--;
}

static void egcsftb_upr_sub(pc98_video_t *v, uint32_t ext) {
  (void)v;
  if ((g_es.dstbit >= 8u)) {
    g_es.dstbit = ((g_es.dstbit - 8u));
    g_es.srcmask[ext] = 0u;
    return;
  }
  if ((g_es.dstbit != 0u)) {
    if (((g_es.dstbit + g_es.remain) >= 8u)) {
      g_es.srcmask[ext] = k_bytemask_u0[(g_es.dstbit + (7u * 8u))];
      g_es.remain = ((g_es.remain - (8u - g_es.dstbit)));
    } else {
      g_es.srcmask[ext] =
          k_bytemask_u0[(g_es.dstbit + ((g_es.remain - 1u) * 8u))];
      g_es.remain = 0u;
    }
    g_es.dstbit = 0u;
    g_es.src[0][ext] = (uint8_t)(g_es.buf[(g_es.outpos + 0)] >> g_es.sft8bitr);
    g_es.src[1][ext] = (uint8_t)(g_es.buf[(g_es.outpos + 4)] >> g_es.sft8bitr);
    g_es.src[2][ext] = (uint8_t)(g_es.buf[(g_es.outpos + 8)] >> g_es.sft8bitr);
    g_es.src[3][ext] = (uint8_t)(g_es.buf[(g_es.outpos + 12)] >> g_es.sft8bitr);
  } else {
    if ((g_es.remain >= 8u)) {
      g_es.remain = ((g_es.remain - 8u));
    } else {
      g_es.srcmask[ext] = k_bytemask_u1[(g_es.remain - 1u)];
      g_es.remain = 0u;
    }
    g_es.src[0][ext] = (uint8_t)(
        ((g_es.buf[(g_es.outpos + 0)] << g_es.sft8bitl) |
                   (g_es.buf[(g_es.outpos + 1)] >> g_es.sft8bitr)));
    g_es.src[1][ext] = (uint8_t)(
        ((g_es.buf[(g_es.outpos + 4)] << g_es.sft8bitl) |
                   (g_es.buf[(g_es.outpos + 5)] >> g_es.sft8bitr)));
    g_es.src[2][ext] = (uint8_t)(
        ((g_es.buf[(g_es.outpos + 8)] << g_es.sft8bitl) |
                   (g_es.buf[(g_es.outpos + 9)] >> g_es.sft8bitr)));
    g_es.src[3][ext] = (uint8_t)(
        ((g_es.buf[(g_es.outpos + 12)] << g_es.sft8bitl) |
                   (g_es.buf[(g_es.outpos + 13)] >> g_es.sft8bitr)));
    g_es.outpos++;
  }
}

static void egcsftb_dnr_sub(pc98_video_t *v, uint32_t ext) {
  (void)v;
  if ((g_es.dstbit >= 8u)) {
    g_es.dstbit = ((g_es.dstbit - 8u));
    g_es.srcmask[ext] = 0u;
    return;
  }
  if ((g_es.dstbit != 0u)) {
    if (((g_es.dstbit + g_es.remain) >= 8u)) {
      g_es.srcmask[ext] = k_bytemask_d0[(g_es.dstbit + (7u * 8u))];
      g_es.remain = ((g_es.remain - (8u - g_es.dstbit)));
    } else {
      g_es.srcmask[ext] =
          k_bytemask_d0[(g_es.dstbit + ((g_es.remain - 1u) * 8u))];
      g_es.remain = 0u;
    }
    g_es.dstbit = 0u;
    g_es.src[0][ext] = (uint8_t)(g_es.buf[(g_es.outpos + 0)] << g_es.sft8bitr);
    g_es.src[1][ext] = (uint8_t)(g_es.buf[(g_es.outpos + 4)] << g_es.sft8bitr);
    g_es.src[2][ext] = (uint8_t)(g_es.buf[(g_es.outpos + 8)] << g_es.sft8bitr);
    g_es.src[3][ext] = (uint8_t)(g_es.buf[(g_es.outpos + 12)] << g_es.sft8bitr);
  } else {
    if ((g_es.remain >= 8u)) {
      g_es.remain = ((g_es.remain - 8u));
    } else {
      g_es.srcmask[ext] = k_bytemask_d1[(g_es.remain - 1u)];
      g_es.remain = 0u;
    }
    g_es.outpos--;
    g_es.src[0][ext] = (uint8_t)(
        (g_es.buf[(g_es.outpos + 1)] >> g_es.sft8bitl) |
         (g_es.buf[(g_es.outpos + 0)] << g_es.sft8bitr));
    g_es.src[1][ext] = (uint8_t)(
        (g_es.buf[(g_es.outpos + 5)] >> g_es.sft8bitl) |
         (g_es.buf[(g_es.outpos + 4)] << g_es.sft8bitr));
    g_es.src[2][ext] = (uint8_t)(
        (g_es.buf[(g_es.outpos + 9)] >> g_es.sft8bitl) |
         (g_es.buf[(g_es.outpos + 8)] << g_es.sft8bitr));
    g_es.src[3][ext] = (uint8_t)(
        (g_es.buf[(g_es.outpos + 13)] >> g_es.sft8bitl) |
         (g_es.buf[(g_es.outpos + 12)] << g_es.sft8bitr));
  }
}

static void egcsftb_upl_sub(pc98_video_t *v, uint32_t ext) {
  (void)v;
  if ((g_es.dstbit >= 8u)) {
    g_es.dstbit = ((g_es.dstbit - 8u));
    g_es.srcmask[ext] = 0u;
    return;
  }
  if ((g_es.dstbit != 0u)) {
    if (((g_es.dstbit + g_es.remain) >= 8u)) {
      g_es.srcmask[ext] = k_bytemask_u0[(g_es.dstbit + (7u * 8u))];
      g_es.remain = ((g_es.remain - (8u - g_es.dstbit)));
      g_es.dstbit = 0u;
    } else {
      g_es.srcmask[ext] =
          k_bytemask_u0[(g_es.dstbit + ((g_es.remain - 1u) * 8u))];
      g_es.remain = 0u;
      g_es.dstbit = 0u;
    }
  } else {
    if ((g_es.remain >= 8u)) {
      g_es.remain = ((g_es.remain - 8u));
    } else {
      g_es.srcmask[ext] = k_bytemask_u1[(g_es.remain - 1u)];
      g_es.remain = 0u;
    }
  }
  g_es.src[0][ext] = (uint8_t)(
      ((g_es.buf[(g_es.outpos + 0)] << g_es.sft8bitl) |
                 (g_es.buf[(g_es.outpos + 1)] >> g_es.sft8bitr)));
  g_es.src[1][ext] = (uint8_t)(
      ((g_es.buf[(g_es.outpos + 4)] << g_es.sft8bitl) |
                 (g_es.buf[(g_es.outpos + 5)] >> g_es.sft8bitr)));
  g_es.src[2][ext] = (uint8_t)(
      ((g_es.buf[(g_es.outpos + 8)] << g_es.sft8bitl) |
                 (g_es.buf[(g_es.outpos + 9)] >> g_es.sft8bitr)));
  g_es.src[3][ext] = (uint8_t)(
      ((g_es.buf[(g_es.outpos + 12)] << g_es.sft8bitl) |
                 (g_es.buf[(g_es.outpos + 13)] >> g_es.sft8bitr)));
  g_es.outpos++;
}

static void egcsftb_dnl_sub(pc98_video_t *v, uint32_t ext) {
  (void)v;
  if ((g_es.dstbit >= 8u)) {
    g_es.dstbit = ((g_es.dstbit - 8u));
    g_es.srcmask[ext] = 0u;
    return;
  }
  if ((g_es.dstbit != 0u)) {
    if (((g_es.dstbit + g_es.remain) >= 8u)) {
      g_es.srcmask[ext] = k_bytemask_d0[(g_es.dstbit + (7u * 8u))];
      g_es.remain = ((g_es.remain - (8u - g_es.dstbit)));
      g_es.dstbit = 0u;
    } else {
      g_es.srcmask[ext] =
          k_bytemask_d0[(g_es.dstbit + ((g_es.remain - 1u) * 8u))];
      g_es.remain = 0u;
      g_es.dstbit = 0u;
    }
  } else {
    if ((g_es.remain >= 8u)) {
      g_es.remain = ((g_es.remain - 8u));
    } else {
      g_es.srcmask[ext] = k_bytemask_d1[(g_es.remain - 1u)];
      g_es.remain = 0u;
    }
  }
  g_es.outpos--;
  g_es.src[0][ext] = (uint8_t)(
        (g_es.buf[(g_es.outpos + 1)] >> g_es.sft8bitl) |
         (g_es.buf[(g_es.outpos + 0)] << g_es.sft8bitr));
  g_es.src[1][ext] = (uint8_t)(
        (g_es.buf[(g_es.outpos + 5)] >> g_es.sft8bitl) |
         (g_es.buf[(g_es.outpos + 4)] << g_es.sft8bitr));
  g_es.src[2][ext] = (uint8_t)(
        (g_es.buf[(g_es.outpos + 9)] >> g_es.sft8bitl) |
         (g_es.buf[(g_es.outpos + 8)] << g_es.sft8bitr));
  g_es.src[3][ext] = (uint8_t)(
        (g_es.buf[(g_es.outpos + 13)] >> g_es.sft8bitl) |
         (g_es.buf[(g_es.outpos + 12)] << g_es.sft8bitr));
}

static void egcsftb_upn0(pc98_video_t *v, uint32_t ext) {
  if ((g_es.stack < ((uint32_t)(8u - g_es.dstbit)))) {
    g_es.srcmask[ext] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(8u - g_es.dstbit))));
  egcsftb_upn_sub(v, ext);
  if ((g_es.remain == 0u)) {
    egcshift(v);
  }
}

static void egcsftb_dnn0(pc98_video_t *v, uint32_t ext) {
  if ((g_es.stack < ((uint32_t)(8u - g_es.dstbit)))) {
    g_es.srcmask[ext] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(8u - g_es.dstbit))));
  egcsftb_dnn_sub(v, ext);
  if ((g_es.remain == 0u)) {
    egcshift(v);
  }
}

static void egcsftb_upr0(pc98_video_t *v, uint32_t ext) {
  if ((g_es.stack < ((uint32_t)(8u - g_es.dstbit)))) {
    g_es.srcmask[ext] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(8u - g_es.dstbit))));
  egcsftb_upr_sub(v, ext);
  if ((g_es.remain == 0u)) {
    egcshift(v);
  }
}

static void egcsftb_dnr0(pc98_video_t *v, uint32_t ext) {
  if ((g_es.stack < ((uint32_t)(8u - g_es.dstbit)))) {
    g_es.srcmask[ext] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(8u - g_es.dstbit))));
  egcsftb_dnr_sub(v, ext);
  if ((g_es.remain == 0u)) {
    egcshift(v);
  }
}

static void egcsftb_upl0(pc98_video_t *v, uint32_t ext) {
  if ((g_es.stack < ((uint32_t)(8u - g_es.dstbit)))) {
    g_es.srcmask[ext] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(8u - g_es.dstbit))));
  egcsftb_upl_sub(v, ext);
  if ((g_es.remain == 0u)) {
    egcshift(v);
  }
}

static void egcsftb_dnl0(pc98_video_t *v, uint32_t ext) {
  if ((g_es.stack < ((uint32_t)(8u - g_es.dstbit)))) {
    g_es.srcmask[ext] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(8u - g_es.dstbit))));
  egcsftb_dnl_sub(v, ext);
  if ((g_es.remain == 0u)) {
    egcshift(v);
  }
}

typedef void (*egcsftb_fn)(pc98_video_t *, uint32_t);
static const egcsftb_fn k_egcsftb[6] = {
    egcsftb_upn0, egcsftb_dnn0, egcsftb_upr0,
    egcsftb_dnr0, egcsftb_upl0, egcsftb_dnl0,
};

static void shiftinput_byte(pc98_video_t *v, uint32_t ext) {
  if ((g_es.stack <= 16u)) {
    if ((g_es.srcbit >= 8u)) {
      g_es.srcbit = ((g_es.srcbit - 8u));
    } else {
      g_es.stack = ((g_es.stack + (8u - g_es.srcbit)));
      g_es.srcbit = 0u;
    }
    if (((v->egc_sft & 0x1000u) == 0u)) {
      g_es.inpos++;
    } else {
      g_es.inpos--;
    }
  }
  g_es.srcmask[ext] = 0xFFu;
  k_egcsftb[g_es.func](v, ext);
}

// ---- 16bit 書き込み用のシフト（NP2kai の egcsftw_* から移植）----
static void egcsftw_upn0(pc98_video_t *v) {
  if ((g_es.stack < ((uint32_t)(16u - g_es.dstbit)))) {
    g_es.srcmask[0] = 0u;
    g_es.srcmask[1] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(16u - g_es.dstbit))));
  egcsftb_upn_sub(v, 0u);
  if ((g_es.remain != 0u)) {
    egcsftb_upn_sub(v, 1u);
    if ((g_es.remain != 0u)) {
      return;
    }
  } else {
    g_es.srcmask[1] = 0u;
  }
  egcshift(v);
}

static void egcsftw_dnn0(pc98_video_t *v) {
  if ((g_es.stack < ((uint32_t)(16u - g_es.dstbit)))) {
    g_es.srcmask[0] = 0u;
    g_es.srcmask[1] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(16u - g_es.dstbit))));
  egcsftb_dnn_sub(v, 1u);
  if ((g_es.remain != 0u)) {
    egcsftb_dnn_sub(v, 0u);
    if ((g_es.remain != 0u)) {
      return;
    }
  } else {
    g_es.srcmask[0] = 0u;
  }
  egcshift(v);
}

static void egcsftw_upr0(pc98_video_t *v) {
  if ((g_es.stack < ((uint32_t)(16u - g_es.dstbit)))) {
    g_es.srcmask[0] = 0u;
    g_es.srcmask[1] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(16u - g_es.dstbit))));
  egcsftb_upr_sub(v, 0u);
  if ((g_es.remain != 0u)) {
    egcsftb_upr_sub(v, 1u);
    if ((g_es.remain != 0u)) {
      return;
    }
  } else {
    g_es.srcmask[1] = 0u;
  }
  egcshift(v);
}

static void egcsftw_dnr0(pc98_video_t *v) {
  if ((g_es.stack < ((uint32_t)(16u - g_es.dstbit)))) {
    g_es.srcmask[0] = 0u;
    g_es.srcmask[1] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(16u - g_es.dstbit))));
  egcsftb_dnr_sub(v, 1u);
  if ((g_es.remain != 0u)) {
    egcsftb_dnr_sub(v, 0u);
    if ((g_es.remain != 0u)) {
      return;
    }
  } else {
    g_es.srcmask[0] = 0u;
  }
  egcshift(v);
}

static void egcsftw_upl0(pc98_video_t *v) {
  if ((g_es.stack < ((uint32_t)(16u - g_es.dstbit)))) {
    g_es.srcmask[0] = 0u;
    g_es.srcmask[1] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(16u - g_es.dstbit))));
  egcsftb_upl_sub(v, 0u);
  if ((g_es.remain != 0u)) {
    egcsftb_upl_sub(v, 1u);
    if ((g_es.remain != 0u)) {
      return;
    }
  } else {
    g_es.srcmask[1] = 0u;
  }
  egcshift(v);
}

static void egcsftw_dnl0(pc98_video_t *v) {
  if ((g_es.stack < ((uint32_t)(16u - g_es.dstbit)))) {
    g_es.srcmask[0] = 0u;
    g_es.srcmask[1] = 0u;
    return;
  }
  g_es.stack = ((g_es.stack - ((uint32_t)(16u - g_es.dstbit))));
  egcsftb_dnl_sub(v, 1u);
  if ((g_es.remain != 0u)) {
    egcsftb_dnl_sub(v, 0u);
    if ((g_es.remain != 0u)) {
      return;
    }
  } else {
    g_es.srcmask[0] = 0u;
  }
  egcshift(v);
}

typedef void (*egcsftw_fn)(pc98_video_t *);
static const egcsftw_fn k_egcsftw[6] = {
    egcsftw_upn0, egcsftw_dnn0, egcsftw_upr0,
    egcsftw_dnr0, egcsftw_upl0, egcsftw_dnl0,
};

static void shiftinput_incw(pc98_video_t *v) {
  if ((g_es.stack <= 16u)) {
    g_es.inpos = ((g_es.inpos + 2));
    if ((g_es.srcbit >= 8u)) {
      g_es.outpos++;
    }
    g_es.stack = ((g_es.stack + (16u - g_es.srcbit)));
    g_es.srcbit = 0u;
  }
  g_es.srcmask[0] = 0xFFu;
  g_es.srcmask[1] = 0xFFu;
  k_egcsftw[g_es.func](v);
}

static void shiftinput_decw(pc98_video_t *v) {
  if ((g_es.stack <= 16u)) {
    g_es.inpos = ((g_es.inpos - 2));
    if ((g_es.srcbit >= 8u)) {
      g_es.outpos--;
    }
    g_es.stack = ((g_es.stack + (16u - g_es.srcbit)));
    g_es.srcbit = 0u;
  }
  g_es.srcmask[0] = 0xFFu;
  g_es.srcmask[1] = 0xFFu;
  k_egcsftw[g_es.func](v);
}


void pc98_vid_init(pc98_video_t *v, uint8_t *tvram_16k, uint8_t *gvram_128k) {
  memset(v, 0, sizeof(*v));
  v->tvram = tvram_16k;
  v->gvram = gvram_128k;
  v->text_on = true;
  v->gfx_on = false;
  v->display_off = false;
  v->analog_16 = true;
  v->egc_on = false;
  v->pegc_packed = true; // E0100 bit0=0（パックトピクセル）が既定
  v->pegc_pat_mask = 31u;
  v->pegc_planar_first_w = true;
  v->pegc_planar_first_r = true;
  v->pegc_regs[0x0Cu] = 0xFFu; // E010C ピクセルマスクの既定（全ピクセル）
  v->pegc_regs[0x0Du] = 0xFFu;
  v->pegc_regs[0x0Eu] = 0xFFu;
  v->pegc_regs[0x0Fu] = 0xFFu;
  v->cur_visible = true;
  v->egc_access = 0xFFF0u;
  v->egc_mask = 0xFFFFu;
  v->egc_leng = 0x000Fu;
  egc_shift_reset(v);
  v->gdc_t.pitch = 40u;
  v->gdc_t.mask = 0xFFFFu;
  v->gdc_g.pitch = 40u;
  v->gdc_g.mask = 0xFFFFu;
  for (int i = 0; (i < 16); (i++)) {
    v->pal_rgb[i][0] = k_default_pal[i][0];
    v->pal_rgb[i][1] = k_default_pal[i][1];
    v->pal_rgb[i][2] = k_default_pal[i][2];
  }
  pc98_tvram_clear(v, 0xE1u);
  if (v->gvram) {
    memset(v->gvram, 0, PC98_GVRAM_SIZE);
  }
  memset(v->dirty_blk, 0xFF, sizeof(v->dirty_blk));
  v->tvram_dirty_rows = 0x01FFFFFFu;
  v->text_dirty = true;
  v->gfx_dirty = true;
}

void pc98_tvram_clear(pc98_video_t *v, uint8_t attr) {
  if ((!v->tvram)) {
    return;
  }
  for (uint32_t i = 0u; (i < 2000u); (i++)) {
    v->tvram[(i * 2u)] = 0x20u;
    v->tvram[((i * 2u) + 1u)] = 0x00u;
    v->tvram[(0x2000u + (i * 2u))] = attr;
    v->tvram[((0x2000u + (i * 2u)) + 1u)] = 0x00u;
  }
  v->cur_x = 0u;
  v->cur_y = 0u;
  v->tvram_dirty_rows = 0x01FFFFFFu;
  v->text_dirty = true;
}

static void tvram_scroll_up(pc98_video_t *v, uint8_t attr) {
  uint8_t rows = (((v->lines_mode != 0u) ? 20u : 25u));
  uint32_t row_bytes = ((80u * 2u));
  for (uint8_t r = 1u; (r < rows); (r++)) {
    memcpy((v->tvram + ((uint32_t)(r - 1u) * row_bytes)),
           (v->tvram + ((uint32_t)r * row_bytes)), row_bytes);
    memcpy((v->tvram + (0x2000u + ((uint32_t)(r - 1u) * row_bytes))),
           (v->tvram + (0x2000u + ((uint32_t)r * row_bytes))), row_bytes);
  }
  uint32_t last = (((uint32_t)(rows - 1u) * row_bytes));
  for (uint32_t c = 0u; (c < 80u); (c++)) {
    v->tvram[(last + (c * 2u))] = 0x20u;
    v->tvram[((last + (c * 2u)) + 1u)] = 0x00u;
    v->tvram[((0x2000u + last) + (c * 2u))] = attr;
    v->tvram[(((0x2000u + last) + (c * 2u)) + 1u)] = 0x00u;
  }
  v->tvram_dirty_rows = 0x01FFFFFFu;
}

void pc98_tvram_putc(pc98_video_t *v, uint16_t ch, uint8_t attr) {
  uint8_t rows = (((v->lines_mode != 0u) ? 20u : 25u));
  if ((v->cur_y < 25u)) {
    v->tvram_dirty_rows |= ((1u << v->cur_y));
  }
  if ((ch == '\r')) {
    v->cur_x = 0u;
    v->text_dirty = true;
    return;
  }
  if ((ch == '\n')) {
    v->cur_y++;
    if ((v->cur_y >= rows)) {
      tvram_scroll_up(v, attr);
      v->cur_y = (uint8_t)(rows - 1u);
    }
    if ((v->cur_y < 25u)) {
      v->tvram_dirty_rows |= ((1u << v->cur_y));
    }
    v->text_dirty = true;
    return;
  }
  if ((ch == '\b')) {
    if ((v->cur_x > 0u)) {
      v->cur_x--;
    }
    v->text_dirty = true;
    return;
  }
  if ((ch == 0x07u)) {
    return;
  }
  uint32_t idx = ((((uint32_t)v->cur_y * 80u) + (uint32_t)v->cur_x));
  if ((idx < 2000u)) {
    v->tvram[(idx * 2u)] = (uint8_t)(ch & 0xFFu);
    v->tvram[((idx * 2u) + 1u)] = (uint8_t)(ch >> 8);
    v->tvram[(0x2000u + (idx * 2u))] = attr;
    v->tvram[((0x2000u + (idx * 2u)) + 1u)] = 0x00u;
  }
  v->cur_x++;
  if ((v->cur_x >= 80u)) {
    v->cur_x = 0u;
    v->cur_y++;
    if ((v->cur_y >= rows)) {
      tvram_scroll_up(v, attr);
      v->cur_y = (uint8_t)(rows - 1u);
    }
  }
  if ((v->cur_y < 25u)) {
    v->tvram_dirty_rows |= ((1u << v->cur_y));
  }
  v->text_dirty = true;
}

static int gfx_plane_of(uint32_t addr, uint32_t *off_out) {
  if (((addr >= 0xA8000u) && (addr < 0xB0000u))) {
    *off_out = ((addr - 0xA8000u));
    return 0; // Blue
  }
  if (((addr >= 0xB0000u) && (addr < 0xB8000u))) {
    *off_out = ((addr - 0xB0000u));
    return 1; // Red
  }
  if (((addr >= 0xB8000u) && (addr < 0xC0000u))) {
    *off_out = ((addr - 0xB8000u));
    return 2; // Green
  }
  if (((addr >= 0xE0000u) && (addr < 0xE8000u))) {
    *off_out = ((addr - 0xE0000u));
    return 3; // Intensity
  }
  return -1;
}

// EGC 8-bit ROP 評価（ビットごとの 3 入力真理値表: pat, src, dst）
static uint8_t egc_rop8(uint8_t rop, uint8_t pat, uint8_t src, uint8_t dst) {
  uint8_t out = 0u;
  for (int b = 0; (b < 8); (b++)) {
    // PC-98 の ROP は (shifter, destination, pattern) の順の真理値表。
    // 0xF0 = shifter のコピー、0xCC = dst のコピー、0xAA = pattern の塗り。
    uint8_t idx =
        (uint8_t)(((((src >> b) & 1u) << 2) | (((dst >> b) & 1u) << 1)) |
                  ((pat >> b) & 1u));
    if ((((rop >> idx) & 1u) != 0u)) {
      out |= (uint8_t)(1u << b);
    }
  }
  return out;
}

static uint8_t egc_pattern_byte(pc98_video_t *v, uint32_t p, uint32_t ext) {
  uint16_t fgbg = v->egc_fgbg;
  if (((fgbg & 0x6000u) == 0x2000u)) {
    return (((((v->egc_bgc >> p) & 1u) != 0u) ? 0xFFu : 0x00u));
  }
  if (((fgbg & 0x6000u) == 0x4000u)) {
    return (((((v->egc_fgc >> p) & 1u) != 0u) ? 0xFFu : 0x00u));
  }
  if (((fgbg & 0x6000u) == 0x6000u)) {
    uint16_t c = (((p < 2u) ? v->egc_fgc : v->egc_bgc));
    return (((((c >> p) & 1u) != 0u) ? 0xFFu : 0x00u));
  }
  if (((v->egc_ope & 0x0300u) == 0x0100u)) {
    return g_es.src[p][ext];
  }
  return g_es.pat[p][ext];
}

static void egc_write_byte(pc98_video_t *v, uint8_t *gv, uint32_t off,
                           uint8_t value) {
  uint32_t ext = ((off & 1u));
  uint8_t mask2 = (uint8_t)((v->egc_mask >> (8u * ext)) & 0xFFu);
  if (((v->egc_ope & 0x0300u) == 0x0200u)) {
    for (int p = 0; (p < 4); (p++)) {
      g_es.pat[p][ext] = gv[((p * 32768u) + off)];
    }
  }
  uint8_t data[4];
  uint16_t mode = (uint16_t)(v->egc_ope & 0x1800u);
  if ((mode == 0x0800u)) {
    if (((v->egc_ope & 0x0400u) != 0u)) {
      for (int p = 0; (p < 4); (p++)) {
        g_es.buf[(g_es.inpos + (int)(p * 4u))] = value;
      }
      shiftinput_byte(v, ext);
    }
    mask2 &= g_es.srcmask[ext];
    for (int p = 0; (p < 4); (p++)) {
      uint8_t pat = egc_pattern_byte(v, p, ext);
      uint8_t src = g_es.src[p][ext];
      uint8_t dst = gv[((p * 32768u) + off)];
      data[p] = egc_rop8((uint8_t)(v->egc_ope & 0xFFu), pat, src, dst);
    }
  } else if ((mode == 0x1000u)) {
    uint16_t fgbg = (uint16_t)(v->egc_fgbg & 0x6000u);
    if ((fgbg == 0x2000u)) {
      for (int p = 0; (p < 4); (p++)) {
        data[p] = (((((v->egc_bgc >> p) & 1u) != 0u) ? 0xFFu : 0x00u));
      }
    } else if ((fgbg == 0x4000u)) {
      for (int p = 0; (p < 4); (p++)) {
        data[p] = (((((v->egc_fgc >> p) & 1u) != 0u) ? 0xFFu : 0x00u));
      }
    } else {
      if (((v->egc_ope & 0x0400u) != 0u)) {
        for (int p = 0; (p < 4); (p++)) {
          g_es.buf[(g_es.inpos + (int)(p * 4u))] = value;
        }
        shiftinput_byte(v, ext);
      }
      mask2 &= g_es.srcmask[ext];
      for (int p = 0; (p < 4); (p++)) {
        data[p] = g_es.src[p][ext];
      }
    }
  } else {
    for (int p = 0; (p < 4); (p++)) {
      data[p] = value;
    }
  }
  for (int p = 0; (p < 4); (p++)) {
    if ((((v->egc_access >> p) & 1u) != 0u)) {
      continue;
    }
    uint8_t *dstp = (&gv[((p * 32768u) + off)]);
    *dstp = (uint8_t)(((*dstp) & (uint8_t)(~mask2)) | (data[p] & mask2));
  }
}


static uint16_t egc_rop16(uint8_t rop, uint16_t pat, uint16_t src,
                          uint16_t dst) {
  return ((uint16_t)((uint16_t)egc_rop8(rop, (uint8_t)(pat & 0xFFu),
                                        (uint8_t)(src & 0xFFu),
                                        (uint8_t)(dst & 0xFFu)) |
                     ((uint16_t)egc_rop8(rop, (uint8_t)(pat >> 8),
                                         (uint8_t)(src >> 8),
                                         (uint8_t)(dst >> 8))
                      << 8)));
}

static uint16_t egc_color16(uint16_t c, uint32_t p) {
  return (((((c >> p) & 1u) != 0u) ? 0xFFFFu : 0u));
}

static void egc_shift_input_word(pc98_video_t *v, uint16_t value) {
  if (((v->egc_sft & 0x1000u) == 0u)) {
    g_es.buf[(g_es.inpos + 0)] = (uint8_t)(value & 0xFFu);
    g_es.buf[(g_es.inpos + 1)] = (uint8_t)(value >> 8);
    g_es.buf[(g_es.inpos + 4)] = (uint8_t)(value & 0xFFu);
    g_es.buf[(g_es.inpos + 5)] = (uint8_t)(value >> 8);
    g_es.buf[(g_es.inpos + 8)] = (uint8_t)(value & 0xFFu);
    g_es.buf[(g_es.inpos + 9)] = (uint8_t)(value >> 8);
    g_es.buf[(g_es.inpos + 12)] = (uint8_t)(value & 0xFFu);
    g_es.buf[(g_es.inpos + 13)] = (uint8_t)(value >> 8);
    shiftinput_incw(v);
  } else {
    g_es.buf[(g_es.inpos - 1)] = (uint8_t)(value & 0xFFu);
    g_es.buf[(g_es.inpos + 0)] = (uint8_t)(value >> 8);
    g_es.buf[(g_es.inpos + 3)] = (uint8_t)(value & 0xFFu);
    g_es.buf[(g_es.inpos + 4)] = (uint8_t)(value >> 8);
    g_es.buf[(g_es.inpos + 7)] = (uint8_t)(value & 0xFFu);
    g_es.buf[(g_es.inpos + 8)] = (uint8_t)(value >> 8);
    g_es.buf[(g_es.inpos + 11)] = (uint8_t)(value & 0xFFu);
    g_es.buf[(g_es.inpos + 12)] = (uint8_t)(value >> 8);
    shiftinput_decw(v);
  }
}

// EGC の 16bit 書き込み（NP2kai の egc_writeword から移植）。
static void egc_write_word(pc98_video_t *v, uint8_t *gv, uint32_t off,
                           uint16_t value) {
  if (((off & 1u) != 0u)) {
    egc_write_byte(v, gv, off, (uint8_t)(value & 0xFFu));
    egc_write_byte(v, gv, (off + 1u), (uint8_t)(value >> 8));
    return;
  }
  if (((v->egc_ope & 0x0300u) == 0x0200u)) {
    for (int p = 0; (p < 4); (p++)) {
      g_es.pat[p][0] = gv[((p * 32768u) + off)];
      g_es.pat[p][1] = gv[(((p * 32768u) + off) + 1u)];
    }
  }
  uint16_t mask2 = v->egc_mask;
  uint16_t data[4];
  uint16_t mode = (uint16_t)(v->egc_ope & 0x1800u);
  if ((mode == 0x0800u)) {
    if (((v->egc_ope & 0x0400u) != 0u)) {
      egc_shift_input_word(v, value);
    }
    mask2 &= (((uint16_t)g_es.srcmask[0] |
              ((uint16_t)g_es.srcmask[1] << 8)));
    uint8_t rop = (uint8_t)(v->egc_ope & 0xFFu);
    for (int p = 0; (p < 4); (p++)) {
      uint16_t pat = (((uint16_t)egc_pattern_byte(v, (uint32_t)p, 0u) |
                      ((uint16_t)egc_pattern_byte(v, (uint32_t)p, 1u)
                       << 8)));
      uint16_t src = (((uint16_t)g_es.src[p][0] |
                      ((uint16_t)g_es.src[p][1] << 8)));
      uint16_t dst = (((uint16_t)gv[((p * 32768u) + off)] |
                      ((uint16_t)gv[(((p * 32768u) + off) + 1u)] << 8)));
      data[p] = egc_rop16(rop, pat, src, dst);
    }
  } else if ((mode == 0x1000u)) {
    egc_shift_input_word(v, value);
    mask2 &= (((uint16_t)g_es.srcmask[0] |
              ((uint16_t)g_es.srcmask[1] << 8)));
    uint16_t fgbg = (uint16_t)(v->egc_fgbg & 0x6000u);
    for (int p = 0; (p < 4); (p++)) {
      if ((fgbg == 0x2000u)) {
        data[p] = egc_color16(v->egc_bgc, (uint32_t)p);
      } else if ((fgbg == 0x4000u)) {
        data[p] = egc_color16(v->egc_fgc, (uint32_t)p);
      } else {
        data[p] = (((uint16_t)g_es.pat[p][0] |
                   ((uint16_t)g_es.pat[p][1] << 8)));
      }
    }
  } else {
    for (int p = 0; (p < 4); (p++)) {
      data[p] = value;
    }
    egc_shift_input_word(v, value);
    mask2 &= (((uint16_t)g_es.srcmask[0] |
              ((uint16_t)g_es.srcmask[1] << 8)));
  }
  for (int p = 0; (p < 4); (p++)) {
    if ((((v->egc_access >> p) & 1u) != 0u)) {
      continue;
    }
    uint32_t po = (((uint32_t)(p * 32768u) + off));
    uint8_t ml = (uint8_t)(mask2 & 0xFFu);
    uint8_t mh = (uint8_t)(mask2 >> 8);
    gv[po] = (uint8_t)((gv[po] & (uint8_t)(~ml)) |
                       ((uint8_t)(data[p] & 0xFFu) & ml));
    gv[(po + 1u)] = (uint8_t)((gv[(po + 1u)] & (uint8_t)(~mh)) |
                              ((uint8_t)(data[p] >> 8) & mh));
  }
}

bool pc98_egc_word_wr(pc98_video_t *v, uint32_t addr, uint16_t value) {
  uint32_t off = 0u;
  if (((!v) || (!v->egc_on))) {
    return false;
  }
  int plane = gfx_plane_of(addr, (&off));
  if (((plane < 0) || ((off & 1u) != 0u))) {
    return false;
  }
  uint8_t *gv = ((v->gvram + ((uint32_t)v->draw_bank * PC98_GVRAM_BANK_SIZE)));
  egc_write_word(v, gv, off, value);
  return true;
}


// EGC の 16bit 読み出し（NP2kai の egc_readword から移植）。
bool pc98_egc_word_rd(pc98_video_t *v, uint32_t addr, uint16_t *out) {
  uint32_t off = 0u;
  if ((((!v) || (!v->egc_on)) || (!out))) {
    return false;
  }
  int plane = gfx_plane_of(addr, (&off));
  if (((plane < 0) || ((off & 1u) != 0u))) {
    return false;
  }
  const uint8_t *gv =
      ((v->gvram + ((uint32_t)v->draw_bank * PC98_GVRAM_BANK_SIZE)));
  for (int p = 0; (p < 4); (p++)) {
    g_es.last[p][0] = gv[((p * 32768u) + off)];
    g_es.last[p][1] = gv[(((p * 32768u) + off) + 1u)];
    v->egc_lastvram[p] = g_es.last[p][0];
  }
  if (((v->egc_ope & 0x0300u) == 0x0100u)) {
    for (int p = 0; (p < 4); (p++)) {
      g_es.pat[p][0] = g_es.last[p][0];
      g_es.pat[p][1] = g_es.last[p][1];
      v->egc_patreg[p] = (((uint16_t)g_es.last[p][0] |
                          ((uint16_t)g_es.last[p][1] << 8)));
    }
  }
  if (((v->egc_ope & 0x0400u) == 0u)) {
    if (((v->egc_sft & 0x1000u) == 0u)) {
      g_es.buf[(g_es.inpos + 0)] = g_es.last[0][0];
      g_es.buf[(g_es.inpos + 1)] = g_es.last[0][1];
      g_es.buf[(g_es.inpos + 4)] = g_es.last[1][0];
      g_es.buf[(g_es.inpos + 5)] = g_es.last[1][1];
      g_es.buf[(g_es.inpos + 8)] = g_es.last[2][0];
      g_es.buf[(g_es.inpos + 9)] = g_es.last[2][1];
      g_es.buf[(g_es.inpos + 12)] = g_es.last[3][0];
      g_es.buf[(g_es.inpos + 13)] = g_es.last[3][1];
      shiftinput_incw(v);
    } else {
      g_es.buf[(g_es.inpos - 1)] = g_es.last[0][0];
      g_es.buf[(g_es.inpos + 0)] = g_es.last[0][1];
      g_es.buf[(g_es.inpos + 3)] = g_es.last[1][0];
      g_es.buf[(g_es.inpos + 4)] = g_es.last[1][1];
      g_es.buf[(g_es.inpos + 7)] = g_es.last[2][0];
      g_es.buf[(g_es.inpos + 8)] = g_es.last[2][1];
      g_es.buf[(g_es.inpos + 11)] = g_es.last[3][0];
      g_es.buf[(g_es.inpos + 12)] = g_es.last[3][1];
      shiftinput_decw(v);
    }
  }
  if (((v->egc_ope & 0x2000u) == 0u)) {
    uint32_t pl = (((v->egc_fgbg >> 8) & 3u));
    if (((v->egc_ope & 0x0400u) == 0u)) {
      *out = (((uint16_t)g_es.src[pl][0] |
              ((uint16_t)g_es.src[pl][1] << 8)));
    } else {
      *out = (((uint16_t)g_es.last[pl][0] |
              ((uint16_t)g_es.last[pl][1] << 8)));
    }
  } else {
    *out = (((uint16_t)g_es.last[(uint32_t)plane][0] |
            ((uint16_t)g_es.last[(uint32_t)plane][1] << 8)));
  }
  return true;
}

static uint8_t egc_read_byte(pc98_video_t *v, const uint8_t *gv,
                             uint32_t off, int plane) {
  uint32_t ext = ((off & 1u));
  for (int p = 0; (p < 4); (p++)) {
    g_es.last[p][ext] = gv[((p * 32768u) + off)];
    v->egc_lastvram[p] = g_es.last[p][ext];
  }
  if (((v->egc_ope & 0x0300u) == 0x0100u)) {
    for (int p = 0; (p < 4); (p++)) {
      g_es.pat[p][ext] = g_es.last[p][ext];
      v->egc_patreg[p] = g_es.last[p][ext];
    }
  }
  if (((v->egc_ope & 0x0400u) == 0u)) {
    for (int p = 0; (p < 4); (p++)) {
      g_es.buf[(g_es.inpos + (int)(p * 4u))] = g_es.last[p][ext];
    }
    shiftinput_byte(v, ext);
  }
  if (((v->egc_ope & 0x2000u) == 0u)) {
    uint32_t pl = (((v->egc_fgbg >> 8) & 3u));
    if (((v->egc_ope & 0x0400u) == 0u)) {
      return g_es.src[pl][ext];
    }
    return g_es.last[pl][ext];
  }
  return g_es.last[(uint32_t)plane][ext];
}

uint8_t pc98_vid_mem_rd(pc98_video_t *v, uint32_t addr) {
  if (((addr >= 0xA0000u) && (addr < 0xA4000u))) {
    return v->tvram[(addr - 0xA0000u)];
  }
  uint32_t off = 0u;
  int plane = gfx_plane_of(addr, (&off));
  if ((plane < 0)) {
    return 0xFFu;
  }
  const uint8_t *gv =
      ((v->gvram + ((uint32_t)v->draw_bank * PC98_GVRAM_BANK_SIZE)));
  // EGC 読み込みモード: SFT/LENG のソース取り込みも行う
  if (v->egc_on) {
    return egc_read_byte(v, gv, off, plane);
  }
  // GRCG TCR (Tile Compare Read)
  if ((((v->grcg_mode & 0x80u) != 0u) && ((v->grcg_mode & 0x40u) == 0u))) {
    uint8_t eq = 0xFFu;
    for (int p = 0; (p < 4); (p++)) {
      if ((((v->grcg_mode >> p) & 1u) == 0u)) {
        uint8_t d = gv[(((uint32_t)p * 32768u) + off)];
        eq &= (uint8_t)(~(d ^ v->grcg_tile[p]));
      }
    }
    return eq;
  }
  return gv[(((uint32_t)plane * 32768u) + off)];
}

void pc98_vid_mem_wr(pc98_video_t *v, uint32_t addr, uint8_t val) {
  if (((addr >= 0xA0000u) && (addr < 0xA4000u))) {
    uint32_t off = ((addr - 0xA0000u));
    if ((v->tvram[off] != val)) {
      v->tvram[off] = val;
      uint32_t row = (((off & 0x1FFFu) / 160u));
      if ((row < 25u)) {
        v->tvram_dirty_rows |= ((1u << row));
        v->text_dirty = true;
      }
    }
    return;
  }
  uint32_t off = 0u;
  int plane = gfx_plane_of(addr, (&off));
  if ((plane < 0)) {
    return;
  }
  (void)plane;
  uint8_t *gv = ((v->gvram + ((uint32_t)v->draw_bank * PC98_GVRAM_BANK_SIZE)));
  v->dirty_blk[v->draw_bank][(off >> 9)] |= ((1u << ((off >> 4) & 31u)));
  v->gfx_dirty = true;

  // EGC 書き込み（SFT/LENG のブロック転送を含む）
  if (v->egc_on) {
    egc_write_byte(v, gv, off, val);
    return;
  }

  // GRCG TDW / RMW
  if (((v->grcg_mode & 0x80u) != 0u)) {
    uint8_t gm = v->grcg_mode;
    if (((gm & 0x40u) != 0u)) {
      uint8_t nval = (uint8_t)(~val);
      if (((gm & 0x01u) == 0u)) {
        gv[off] = (uint8_t)((gv[off] & nval) | (v->grcg_tile[0] & val));
      }
      if (((gm & 0x02u) == 0u)) {
        gv[(32768u + off)] =
            (uint8_t)((gv[(32768u + off)] & nval) | (v->grcg_tile[1] & val));
      }
      if (((gm & 0x04u) == 0u)) {
        gv[(65536u + off)] =
            (uint8_t)((gv[(65536u + off)] & nval) | (v->grcg_tile[2] & val));
      }
      if (((gm & 0x08u) == 0u)) {
        gv[(98304u + off)] =
            (uint8_t)((gv[(98304u + off)] & nval) | (v->grcg_tile[3] & val));
      }
    } else {
      if (((gm & 0x01u) == 0u)) {
        gv[off] = v->grcg_tile[0];
      }
      if (((gm & 0x02u) == 0u)) {
        gv[(32768u + off)] = v->grcg_tile[1];
      }
      if (((gm & 0x04u) == 0u)) {
        gv[(65536u + off)] = v->grcg_tile[2];
      }
      if (((gm & 0x08u) == 0u)) {
        gv[(98304u + off)] = v->grcg_tile[3];
      }
    }
    return;
  }

  // 通常プレーン書き込み
  gv[(((uint32_t)plane * 32768u) + off)] = val;
}

static void gdc_step_ead(pc98_gdc_t *g) {
  static const int8_t k_dx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
  static const int8_t k_dy[8] = {1, 1, 0, -1, -1, -1, 0, 1};
  int32_t pitch = (((g->pitch > 0u) ? (int32_t)g->pitch : 40));
  int32_t d = (((int32_t)g->dot + (int32_t)k_dx[(g->v_dir & 7u)]));
  int32_t e = (((int32_t)g->ead + ((int32_t)k_dy[(g->v_dir & 7u)] * pitch)));
  if ((d < 0)) {
    d += 16;
    e--;
  } else if ((d >= 16)) {
    d -= 16;
    e++;
  }
  g->dot = (uint8_t)(d & 15);
  g->ead = (((uint32_t)e & 0x3FFFFu));
}

static void gdc_gfx_plot_word(pc98_video_t *v, uint32_t ead, uint16_t data,
                              uint8_t mod) {
  uint32_t byte_off = (((ead & 0x3FFFu) * 2u));
  uint8_t bank = v->draw_bank;
  uint8_t *gv = ((v->gvram + ((uint32_t)bank * PC98_GVRAM_BANK_SIZE)));
  uint8_t lo = (uint8_t)(data & 0xFFu);
  uint8_t hi = (uint8_t)(data >> 8);
  for (uint32_t p = 0u; (p < 4u); (p++)) {
    uint32_t p_off = (((p * 32768u) + byte_off));
    uint8_t d0 = gv[p_off];
    uint8_t d1 = gv[(p_off + 1u)];
    if ((mod == 0u)) {
      d0 = lo;
      d1 = hi;
    } else if ((mod == 1u)) {
      d0 ^= lo;
      d1 ^= hi;
    } else if ((mod == 2u)) {
      d0 = (uint8_t)(d0 & (~lo));
      d1 = (uint8_t)(d1 & (~hi));
    } else {
      d0 |= lo;
      d1 |= hi;
    }
    gv[p_off] = d0;
    gv[(p_off + 1u)] = d1;
  }
  v->dirty_blk[bank][(byte_off >> 9)] |= ((1u << ((byte_off >> 4) & 31u)));
  v->gfx_dirty = true;
}

static void gdc_exec_vecte(pc98_video_t *v, pc98_gdc_t *g) {
  uint8_t mod = ((g->cmd & 3u));
  uint32_t cnt = (((uint32_t)g->v_dc + 1u));
  if ((cnt > 2048u)) {
    cnt = 2048u;
  }
  int32_t err = (int32_t)g->v_d;
  bool is_line = (((g->v_fig & 0x01u) != 0u));
  for (uint32_t i = 0u; (i < cnt); (i++)) {
    uint16_t bit = (uint16_t)(1u << (g->dot & 15u));
    uint16_t pat = ((((g->mask & bit) != 0u) ? bit : 0u));
    if ((pat != 0u)) {
      gdc_gfx_plot_word(v, g->ead, pat, ((mod == 0u) ? 3u : mod));
    }
    gdc_step_ead(g);
    if (is_line) {
      if ((err >= 0)) {
        err += (int32_t)g->v_d2;
        uint8_t saved = g->v_dir;
        g->v_dir = (uint8_t)((g->v_dir + 2u) & 7u);
        gdc_step_ead(g);
        g->v_dir = saved;
      } else {
        err += (int32_t)g->v_d1;
      }
    }
  }
}

static void gdc_cmd_wr(pc98_video_t *v, pc98_gdc_t *g, bool is_gfx,
                       uint8_t cmd) {
  g->cmd = cmd;
  g->param_cnt = 0u;
  if ((cmd == 0x00u)) {
    // RESET
    g->pitch = 40u;
    g->mask = 0xFFFFu;
    g->ead = 0u;
    g->dot = 0u;
    g->scroll_addr = 0u;
    if (is_gfx) {
      v->gfx_on = false;
      v->gfx_dirty = true;
    } else {
      v->text_on = false;
      v->tvram_dirty_rows = 0x01FFFFFFu;
      v->text_dirty = true;
    }
  } else if ((cmd == 0x0Cu)) {
    // STOP
    if (is_gfx) {
      v->gfx_on = false;
      v->gfx_dirty = true;
    } else if (v->text_on) {
      v->text_on = false;
      v->tvram_dirty_rows = 0x01FFFFFFu;
      v->text_dirty = true;
    }
  } else if (((cmd == 0x0Du) || (cmd == 0x6Bu))) {
    // START
    if (is_gfx) {
      v->gfx_on = true;
      v->gfx_dirty = true;
    } else if ((!v->text_on)) {
      v->text_on = true;
      v->tvram_dirty_rows = 0x01FFFFFFu;
      v->text_dirty = true;
    }
  } else if ((cmd == 0x0Eu)) {
    // SYNC (表示 OFF)
    if (is_gfx) {
      v->gfx_on = false;
      v->gfx_dirty = true;
    }
  } else if ((cmd == 0x0Fu)) {
    // SYNC (表示 ON)
    if (is_gfx) {
      v->gfx_on = true;
      v->gfx_dirty = true;
    }
  } else if ((cmd == 0x6Cu)) {
    // VECTE (ベクタ描画実行)
    if (is_gfx) {
      gdc_exec_vecte(v, g);
    }
  } else if ((cmd == 0xE0u)) {
    // CSRR (カーソル位置読出 5 バイト)
    g->rd_buf[0] = (uint8_t)(g->ead & 0xFFu);
    g->rd_buf[1] = (uint8_t)((g->ead >> 8) & 0xFFu);
    g->rd_buf[2] = (uint8_t)((g->ead >> 16) & 0x03u);
    uint16_t dm = (uint16_t)(1u << (g->dot & 15u));
    g->rd_buf[3] = (uint8_t)(dm & 0xFFu);
    g->rd_buf[4] = (uint8_t)(dm >> 8);
    g->rd_pos = 0u;
    g->rd_len = 5u;
  } else if (((cmd >= 0xA0u) && (cmd <= 0xBFu))) {
    // RDAT (VRAM 読出)
    uint32_t off = (((g->ead & 0x3FFFu) * 2u));
    const uint8_t *src =
        ((is_gfx ? (v->gvram + ((uint32_t)v->draw_bank * PC98_GVRAM_BANK_SIZE))
                 : v->tvram));
    uint32_t limit = ((is_gfx ? 32766u : 16382u));
    if ((off > limit)) {
      off = 0u;
    }
    g->rd_buf[0] = src[off];
    g->rd_buf[1] = src[(off + 1u)];
    g->rd_pos = 0u;
    g->rd_len = 2u;
    g->ead = (((g->ead + 1u) & 0x3FFFFu));
  }
}

static void gdc_param_wr(pc98_video_t *v, pc98_gdc_t *g, bool is_gfx,
                         uint8_t val) {
  if ((g->param_cnt < 16u)) {
    g->param[g->param_cnt] = val;
    g->param_cnt++;
  }
  uint8_t c = g->cmd;
  if ((c == 0x46u)) {
    g->zoom = val;
  } else if ((c == 0x47u)) {
    g->pitch = (((val != 0u) ? val : 40u));
  } else if ((c == 0x49u)) {
    // CSRW
    if ((g->param_cnt == 2u)) {
      g->ead = (((uint32_t)g->param[0] | ((uint32_t)g->param[1] << 8)));
      if ((!is_gfx)) {
        uint32_t cell = ((g->ead & 0x0FFFu));
        v->cur_x = (uint8_t)(cell % 80u);
        v->cur_y = (uint8_t)(cell / 80u);
        if ((v->cur_y < 25u)) {
          v->tvram_dirty_rows |= ((1u << v->cur_y));
        }
        v->text_dirty = true;
      }
    } else if ((g->param_cnt == 3u)) {
      g->ead = (((g->ead & 0xFFFFu) | (((uint32_t)val & 3u) << 16)));
      g->dot = (((val >> 4) & 0x0Fu));
    }
  } else if ((c == 0x4Au)) {
    // MASK
    if ((g->param_cnt == 2u)) {
      g->mask = (uint16_t)(((uint16_t)g->param[0] |
                            ((uint16_t)g->param[1] << 8)));
    }
  } else if ((c == 0x4Bu)) {
    // CSRFORM
    if (((g->param_cnt == 1u) && (!is_gfx))) {
      v->cur_visible = (((val & 0x80u) != 0u));
      if ((v->cur_y < 25u)) {
        v->tvram_dirty_rows |= ((1u << v->cur_y));
      }
      v->text_dirty = true;
    }
  } else if ((c == 0x4Cu)) {
    // VECTW
    if ((g->param_cnt == 1u)) {
      g->v_dir = ((val & 7u));
      g->v_fig = (((val >> 3) & 0x1Fu));
    } else if ((g->param_cnt == 3u)) {
      g->v_dc = (uint16_t)(((uint16_t)g->param[1] |
                            (((uint16_t)g->param[2] & 0x3Fu) << 8)));
    } else if ((g->param_cnt == 5u)) {
      g->v_d = (int16_t)(((uint16_t)g->param[3] |
                          ((uint16_t)g->param[4] << 8)));
    } else if ((g->param_cnt == 7u)) {
      g->v_d2 = (int16_t)(((uint16_t)g->param[5] |
                           ((uint16_t)g->param[6] << 8)));
    } else if ((g->param_cnt == 9u)) {
      g->v_d1 = (int16_t)(((uint16_t)g->param[7] |
                           ((uint16_t)g->param[8] << 8)));
    }
  } else if (((c >= 0x70u) && (c <= 0x7Fu))) {
    // SCROLL (パーティション 1 開始アドレス)
    if ((g->param_cnt == 2u)) {
      g->scroll_addr = (uint16_t)(((uint16_t)g->param[0] |
                                   ((uint16_t)g->param[1] << 8)));
      if (is_gfx) {
        v->gfx_dirty = true;
      } else {
        v->tvram_dirty_rows = 0x01FFFFFFu;
        v->text_dirty = true;
      }
    }
  } else if (((c >= 0x20u) && (c <= 0x3Fu))) {
    // WDAT (VRAM 書き込み)
    uint8_t typ = (((c >> 3) & 3u));
    uint8_t mod = ((c & 3u));
    if ((typ == 0u)) {
      if (((g->param_cnt & 1u) == 0u)) {
        uint16_t w = (uint16_t)(((uint16_t)g->param[(g->param_cnt - 2u)] |
                                 ((uint16_t)val << 8)));
        if (is_gfx) {
          gdc_gfx_plot_word(v, g->ead, (uint16_t)(w & g->mask), mod);
        }
        g->ead = (((g->ead + 1u) & 0x3FFFFu));
      }
    } else {
      uint16_t w = (((typ == 3u) ? (uint16_t)((uint16_t)val << 8)
                                 : (uint16_t)val));
      if (is_gfx) {
        gdc_gfx_plot_word(v, g->ead, (uint16_t)(w & g->mask), mod);
      }
      g->ead = (((g->ead + 1u) & 0x3FFFFu));
    }
  }
}

uint8_t pc98_vid_io_rd(pc98_video_t *v, uint16_t port) {
  if ((port == 0x68u)) {
    uint8_t st = 0u;
    if ((v->ff68[5] != 0u))
      st |= 0x80u;
    if ((v->ff68[6] != 0u))
      st |= 0x40u;
    if ((v->ff68[2] != 0u))
      st |= 0x08u;
    if ((v->ff68[1] != 0u))
      st |= 0x04u;
    if ((v->ff68[0] != 0u))
      st |= 0x01u;
    return st;
  }
  if ((port == 0x6Au))
    return 0u;
  if ((port == 0x9A2u))
    return v->dpms;
  if ((port == 0x9A0u)) {
    uint8_t bit = 0u;
    switch (v->status_sel) {
    case 0x00u:
      return 0xFFu; // 未使用
    case 0x01u:
      bit = v->ff68[1];
      break;
    case 0x02u:
      bit = v->ff68[4];
      break;
    case 0x03u:
      bit = (((v->display_off ? 1u : 0u)));
      break;
    case 0x04u:
      bit = v->ff6a[0x00u];
      break;
    case 0x05u:
      bit = v->ff6a[0x20u];
      break;
    case 0x06u:
      bit = v->ff6a[0x22u];
      break;
    case 0x07u:
      bit = v->ff6a[0x02u];
      break;
    case 0x08u:
      bit = v->ff6a[0x03u];
      break;
    case 0x09u:
      bit = v->ff6a[0x41u];
      break;
    case 0x0Au:
      bit = v->ff6a[0x10u];
      break;
    case 0x0Bu:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x0Cu:
      bit = 0u;
      break;
    case 0x0Du:
      bit = v->ff6a[0x34u];
      break;
    case 0x0Eu:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x0Fu:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x10u:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x11u:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x12u:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x13u:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x14u:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x15u:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x16u:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x17u:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x18u:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x19u:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x1Au:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x1Bu:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x1Cu:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x1Du:
      bit = 0u; // H98 専用（対象外）
      break;
    case 0x1Eu:
      bit = v->ff6a[0x23u];
      break;
    case 0x1Fu:
      bit = v->ff6a[0x04u];
      break;
    default:
      bit = 0u;
      break;
    }
    return (uint8_t)((v->ff6a[0x42u] ? 0x02u : 0x00u) | bit);
  }
  if ((port == 0xA4u))
    return v->disp_bank;
  if ((port == 0xA6u))
    return v->draw_bank;
  if (((port == 0x60u) || (port == 0xA0u))) {
    // uPD7220 GDC ステータス: bit0=DATA_READY, bit2=FIFO_EMPTY, bit5=VSYNC。
    // bit6 は Windows の egcn4.drv / pegcv8.drv が書き込み前に見る
    // ハンドシェイク（0→1 の立ち上がりを待つ）。VSYNC と同じ位相で
    // 読み出しごとに切り替え、待ちループが進むようにする。
    const pc98_gdc_t *g = (((port == 0x60u) ? (&v->gdc_t) : (&v->gdc_g)));
    v->gdc_vsync_cnt++;
    uint8_t st = (uint8_t)(0x04u |
                           (((v->gdc_vsync_cnt & 4u) != 0u) ? 0x60u : 0u));
    if ((g->rd_pos < g->rd_len)) {
      st |= 0x01u;
    }
    return st;
  }
  if (((port == 0x62u) || (port == 0xA2u))) {
    pc98_gdc_t *g = (((port == 0x62u) ? (&v->gdc_t) : (&v->gdc_g)));
    if ((g->rd_pos < g->rd_len)) {
      uint8_t b = g->rd_buf[g->rd_pos];
      g->rd_pos++;
      return b;
    }
    return 0x00u;
  }
  if ((port == 0xA9u)) {
    return 0x00u; // CGROM パターン（簡易）
  }
  if ((v->pegc_256 || v->native_256)) {
    // PEGC の 256色パレット（8 ビット）の読み返し（2026-12-08）
    if ((port == 0xA8u))
      return v->pegc_pal_idx;
    if ((port == 0xAAu))
      return v->pegc_pal[v->pegc_pal_idx][1];
    if ((port == 0xACu))
      return v->pegc_pal[v->pegc_pal_idx][0];
    if ((port == 0xAEu))
      return v->pegc_pal[v->pegc_pal_idx][2];
    if ((port == 0x9A8u))
      return v->pegc_line;
  }
  return 0xFFu;
}

void pc98_vid_io_wr(pc98_video_t *v, uint16_t port, uint8_t val) {
  switch (port) {
  case 0x60: // マスタ GDC パラメータ
    gdc_param_wr(v, (&v->gdc_t), false, val);
    break;
  case 0x62: // マスタ GDC コマンド
    gdc_cmd_wr(v, (&v->gdc_t), false, val);
    break;
  case 0x68: // モードフリップフロップ 1
    v->ff68[((val >> 1) & 7u)] = (uint8_t)(val & 1u);
    if ((val == 0x0Eu)) {
      v->display_off = true; // 全画面の表示 OFF
    } else if ((val == 0x0Fu)) {
      v->display_off = false; // 表示 ON
    }
    break;
  case 0x6A: // モードフリップフロップ 2（アナログ16色 / EGC / PEGC）
    v->ff6a[((val >> 1) & 0x7Fu)] = (uint8_t)(val & 1u);
    if ((val == 0x00u)) {
      v->analog_16 = false;
      v->pegc_256 = false;
    } else if ((val == 0x01u)) {
      v->analog_16 = true;
      v->pegc_256 = false;
    } else if ((val == 0x04u)) {
      v->egc_on = false;
      v->pegc_256 = false;
    } else if ((val == 0x05u)) {
      v->egc_on = true;
      v->pegc_256 = false;
    } else if ((val == 0x20u)) {
      v->pegc_256 = false; // 16色モードへ
    } else if ((val == 0x21u)) {
      v->pegc_256 = true; // 256色パックトピクセル
      v->pegc_pal_dirty = true;
    } else if ((val == 0x68u)) {
      v->pegc_single = false; // 2画面
    } else if ((val == 0x69u)) {
      v->pegc_single = true; // 1画面（ライン数は BIOS の AH=30h で決める）
    }
    v->gfx_dirty = true;
    break;
  case 0x7C: // GRCG モード
    v->grcg_mode = val;
    v->grcg_tile_idx = 0u;
    break;
  case 0x7E: // GRCG タイル
    v->grcg_tile[(v->grcg_tile_idx & 3u)] = val;
    v->grcg_tile_idx = (uint8_t)((v->grcg_tile_idx + 1u) & 3u);
    break;
  case 0xA0: // スレーブ GDC パラメータ
    gdc_param_wr(v, (&v->gdc_g), true, val);
    break;
  case 0xA2: // スレーブ GDC コマンド
    gdc_cmd_wr(v, (&v->gdc_g), true, val);
    break;
  case 0xA1:
    v->cg_code_hi = val;
    break;
  case 0xA3:
    v->cg_code_lo = val;
    break;
  case 0xA4: // グラフィック表示バンク (0 or 1)
    v->disp_bank = (uint8_t)(val & 1u);
    v->gfx_dirty = true;
    break;
  case 0xA5:
    v->cg_line = val;
    break;
  case 0xA6: // グラフィック描画バンク (0 or 1)
    v->draw_bank = (uint8_t)(val & 1u);
    break;
  case 0xA8: // アナログパレット番号（PEGC の 256色では 8 ビット）
    if ((v->pegc_256 || v->native_256)) {
      v->pegc_pal_idx = val;
    } else {
      v->pal_idx = (uint8_t)(val & 0x0Fu);
    }
    break;
  case 0xAA: // Green
    if ((v->pegc_256 || v->native_256)) {
      v->pegc_pal[v->pegc_pal_idx][1] = val;
      v->pegc_pal_dirty = true;
    } else {
      v->pal_rgb[v->pal_idx][1] = (uint8_t)(val & 0x0Fu);
      v->gfx_dirty = true;
    }
    break;
  case 0xAC: // Red
    if ((v->pegc_256 || v->native_256)) {
      v->pegc_pal[v->pegc_pal_idx][0] = val;
      v->pegc_pal_dirty = true;
    } else {
      v->pal_rgb[v->pal_idx][0] = (uint8_t)(val & 0x0Fu);
      v->gfx_dirty = true;
    }
    break;
  case 0xAE: // Blue
    if ((v->pegc_256 || v->native_256)) {
      v->pegc_pal[v->pegc_pal_idx][2] = val;
      v->pegc_pal_dirty = true;
    } else {
      v->pal_rgb[v->pal_idx][2] = (uint8_t)(val & 0x0Fu);
      v->gfx_dirty = true;
    }
    break;
  case 0x9A0: // 各種グラフィック関係ステータス読み出しの選択
    v->status_sel = val;
    break;
  case 0x9A2: // DPMS コントロール
    v->dpms = val;
    break;
  case 0x9A8: // PEGC 走査線（0 = 400ライン 24kHz, 1 = 480ライン 31kHz）
    v->pegc_line = (uint8_t)(val & 1u);
    break;
  default:
    break;
  }
}

void pc98_egc_io_wr16(pc98_video_t *v, uint16_t port, uint16_t val) {
  switch (port) {
  case 0x04A0:
    v->egc_access = val;
    break;
  case 0x04A2:
    v->egc_fgbg = val;
    break;
  case 0x04A4:
    v->egc_ope = val;
    break;
  case 0x04A6:
    v->egc_fgc = val;
    break;
  case 0x04A8:
    v->egc_mask = val;
    break;
  case 0x04AA:
    v->egc_bgc = val;
    break;
  case 0x04AC:
    v->egc_sft = val;
    egcshift(v);
    break;
  case 0x04AE:
    v->egc_leng = val;
    egcshift(v);
    break;
  default:
    break;
  }
}
