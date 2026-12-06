// ローレゾ面の SNES Mode 7 風アフィン面（画面モード 8・9）。仕様は SPEC_lowres_m7.md。
//
// 表は 2 枚（front / back）。アプリは back に書き、lr_m7_commit() で「次のフレームの頭に
// 切り替えてよい」と伝える。lr_m7_frame_prepare() が front と back を入れ替える。
// 描画は front だけを読む（描画中にアプリが書くのは back だけ）。
#include "video/lowres_m7.h"
#include "video/lowres.h"

#include <string.h>
#include "pico/stdlib.h"

#ifndef SGNANO_HOST_TEST
#include "hardware/sync.h"
#include "mem/vmem.h"
#endif

// 2 枚の表。ホスト試験は静的配列、実機は vmem から取る。
static lr_m7_line_t *m7_lines[2];
static volatile unsigned m7_front; // 0 か 1
static volatile bool m7_dirty;     // back を次のフレームの頭に切り替える
static volatile unsigned m7_over_shadow = LR_M7_WRAP;
static volatile unsigned m7_over_active = LR_M7_WRAP;
static volatile unsigned m7_plane_shadow = 0;
static volatile unsigned m7_plane_active = 0;

#ifdef SGNANO_HOST_TEST
static lr_m7_line_t m7_host[2][LR_M7_LINES];
#endif

static inline int32_t clamp_i32(int64_t v) {
    if ((v > INT32_MAX))
        return INT32_MAX;
    if ((v < INT32_MIN))
        return INT32_MIN;
    return (int32_t)v;
}

bool lr_m7_is_open(void) {
    return ((m7_lines[0] != NULL));
}

size_t lr_m7_need_bytes(void) {
    return (((sizeof(lr_m7_line_t) * LR_M7_LINES) * 2u));
}

const char *lr_m7_open(void) {
    if (m7_lines[0])
        return NULL;
#ifdef SGNANO_HOST_TEST
    m7_lines[0] = m7_host[0];
    m7_lines[1] = m7_host[1];
#else
    lr_m7_line_t *p = vmem_alloc(lr_m7_need_bytes(), 4, VMEM_PLANE, "m7 lines");
    if ((!p))
        return "not enough memory for the mode 7 lines";
    m7_lines[0] = p;
    m7_lines[1] = ((p + LR_M7_LINES));
#endif
    m7_front = 0;
    m7_dirty = false;
    m7_over_shadow = LR_M7_WRAP;
    m7_over_active = LR_M7_WRAP;
    m7_plane_shadow = 0;
    m7_plane_active = 0;
    lr_ctrl.m7_plane = 0;
    for (unsigned L = 0; (L < LR_M7_LINES); (L++)) {
        const lr_m7_line_t t = {0, (((int32_t)L << 8)), 256, 0};
        m7_lines[0][L] = t;
        m7_lines[1][L] = t;
    }
    __dmb();
    return NULL;
}

const char *lr_m7_close(void) {
    if ((!m7_lines[0]))
        return NULL;
    if ((lr_ctrl.enable && lr_ctrl.m7))
        return "the mode 7 lines are shown (turn them off first)";
#ifndef SGNANO_HOST_TEST
    vmem_free(m7_lines[0]);
#endif
    m7_lines[0] = NULL;
    m7_lines[1] = NULL;
    m7_front = 0;
    m7_dirty = false;
    m7_plane_shadow = 0;
    m7_plane_active = 0;
    lr_ctrl.m7_plane = 0;
    return NULL;
}

void lr_m7_set_affine(int32_t a, int32_t b, int32_t c, int32_t d, int32_t tx,
                      int32_t ty) {
    if ((!m7_lines[0]))
        return;
    lr_m7_line_t *const back = m7_lines[(m7_front ^ 1u)];
    for (unsigned L = 0; (L < LR_M7_LINES); (L++)) {
        back[L].u0 = clamp_i32((((int64_t)b * (int32_t)L) + tx));
        back[L].v0 = clamp_i32((((int64_t)d * (int32_t)L) + ty));
        back[L].du = a;
        back[L].dv = c;
    }
}

void lr_m7_set_matrix(int32_t a, int32_t b, int32_t c, int32_t d, int32_t cx,
                      int32_t cy, int32_t shx, int32_t svy) {
    // SNES: [u,v] = M * [x + shx - cx, y + svy - cy] + [cx, cy]
    // x=0, y=L のときの tx/ty を 24.8 で作る。
    const int64_t dx = (((int64_t)shx - cx));
    const int64_t dy = (((int64_t)svy - cy));
    const int64_t tx =
        (((((int64_t)a * dx) + ((int64_t)b * dy)) + ((int64_t)cx << 8)));
    const int64_t ty =
        (((((int64_t)c * dx) + ((int64_t)d * dy)) + ((int64_t)cy << 8)));
    lr_m7_set_affine(a, b, c, d, clamp_i32(tx), clamp_i32(ty));
}

void lr_m7_set_line(unsigned L, int32_t u0, int32_t v0, int32_t du,
                    int32_t dv) {
    if (((!m7_lines[0]) || (L >= LR_M7_LINES)))
        return;
    lr_m7_line_t *const back = m7_lines[(m7_front ^ 1u)];
    back[L].u0 = u0;
    back[L].v0 = v0;
    back[L].du = du;
    back[L].dv = dv;
}

void lr_m7_clear_lines(void) {
    if ((!m7_lines[0]))
        return;
    lr_m7_line_t *const back = m7_lines[(m7_front ^ 1u)];
    for (unsigned L = 0; (L < LR_M7_LINES); (L++)) {
        back[L].u0 = 0;
        back[L].v0 = (((int32_t)L << 8));
        back[L].du = 256;
        back[L].dv = 0;
    }
}

void lr_m7_begin(void) {
    if ((!m7_lines[0]))
        return;
    memcpy(m7_lines[(m7_front ^ 1u)], m7_lines[m7_front],
           (sizeof(lr_m7_line_t) * LR_M7_LINES));
}

void lr_m7_commit(void) {
    if ((!m7_lines[0]))
        return;
    __dmb();
    m7_dirty = true;
}

void lr_m7_set_over(unsigned mode) {
    m7_over_shadow =
        (((mode == LR_M7_TRANSPARENT) ? LR_M7_TRANSPARENT : LR_M7_WRAP));
}

unsigned lr_m7_get_over(void) {
    return m7_over_shadow;
}
unsigned lr_m7_active_over(void) {
    return m7_over_active;
}
void lr_m7_set_plane(unsigned plane) {
    m7_plane_shadow = ((plane < LR_MAX_PLANES) ? plane : 0u);
}
unsigned lr_m7_get_plane(void) {
    return m7_plane_shadow;
}

const lr_m7_line_t *lr_m7_line_at(unsigned L) {
    if (((!m7_lines[0]) || (L >= LR_M7_LINES)))
        return NULL;
    return (&m7_lines[m7_front][L]);
}

void lr_m7_frame_prepare(void) {
    if (((!m7_lines[0]) || (!m7_dirty)))
        return;
    m7_over_active = m7_over_shadow;
    m7_plane_active = m7_plane_shadow;
    lr_ctrl.m7_plane = (uint8_t)m7_plane_active;
    m7_front ^= 1u;
    m7_dirty = false;
    __dmb();
}

/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
bool __not_in_flash_func(lr_m7_draw_line)(uint8_t *pix, uint8_t *pal,
                                          unsigned plane, unsigned L,
                                          unsigned clut, bool first) {
    // 表・マップ・パターンが無いときは全画素透過（安全側）。
    if (((((!m7_lines[0]) || (L >= LR_M7_LINES)) || (plane >= lr_planes)) ||
         (!lr_map)) ||
        (!lr_pattern)) {
        bool remaining = false;
        for (unsigned x = 0; (x < LR_W); (x++)) {
            if (first) {
                pix[x] = LR_TRANSPARENT;
                remaining = true;
            } else if ((pix[x] & 0x80u))
                remaining = true;
        }
        return remaining;
    }

    const lr_m7_line_t *const t = (&m7_lines[m7_front][L]);
    const lr_me_t *const map = lr_map[plane];
    const uint32_t units = lr_pattern_units;
    const uint32_t pmax = ((lr_palettes ? (uint32_t)(lr_palettes - 1u) : 0u));
    const unsigned over = m7_over_active;
    int32_t u = t->u0, v = t->v0;
    bool remaining = false;
    uint32_t last_key = 0xFFFFFFFFu;
    uint32_t tile_base = 0;
    uint32_t pn = 0;
    uint32_t e = 0;

    for (unsigned x = 0; (x < LR_W); (x++), (u += t->du), (v += t->dv)) {
        if ((!first) && ((pix[x] & 0x80u) == 0u))
            continue; // 手前の層（オブジェクト）で確定済み。逆写像の手間を省く
        int32_t mx = ((u >> 8)), my = ((v >> 8));
        if ((over == LR_M7_WRAP)) {
            mx &= (int32_t)(LR_MAP_PIX - 1u);
            my &= (int32_t)(LR_MAP_PIX - 1u);
        } else if ((((uint32_t)mx >= LR_MAP_PIX) ||
                    ((uint32_t)my >= LR_MAP_PIX))) {
            if (first)
                pix[x] = LR_TRANSPARENT;
            remaining = true;
            continue;
        }

        const uint32_t tx = ((((uint32_t)mx >> 3) & (LR_MAP_W - 1u)));
        const uint32_t ty = ((((uint32_t)my >> 3) & (LR_MAP_H - 1u)));
        const uint32_t key = (((ty << 6) | tx));
        if ((key != last_key)) {
            last_key = key;
            e = map[((ty * LR_MAP_W) + tx)];
            const uint32_t tile = ((e & LR_ME_TILE));
            if ((tile >= units)) {
                pn = 0xFFFFFFFFu; // 範囲外のタイルは全画素透過
            } else {
                tile_base = ((tile * 64u));
                pn = ((((e >> LR_ME_PAL_SHIFT) & 15u) + clut));
                if ((pn > pmax))
                    pn = pmax;
            }
        }
        if ((pn == 0xFFFFFFFFu)) {
            if (first)
                pix[x] = LR_TRANSPARENT;
            remaining = true;
            continue;
        }

        uint32_t row = (((uint32_t)my & 7u));
        uint32_t col = (((uint32_t)mx & 7u));
        if ((e & LR_ME_VFLIP))
            row = ((7u - row));
        if ((e & LR_ME_HFLIP))
            col = ((7u - col));
        const uint8_t p = lr_pattern[((tile_base + (row * 8u)) + col)];
        if ((p & 0x80u)) {
            if (first)
                pix[x] = LR_TRANSPARENT;
            remaining = true;
            continue;
        }
        pix[x] = p;
        pal[x] = (uint8_t)pn;
    }
    return remaining;
}
