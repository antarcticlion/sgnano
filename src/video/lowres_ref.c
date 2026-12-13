// ローレゾ面の「素朴な版」（SPEC_lowres_2core.md §10.2 の実機自己検証用）。
//
// §5 の定義をそのまま1画素ずつ計算する。奥から順に塗る画家のアルゴリズムで、
// SIMD も飛ばしもまとめ書きも使わない。lowres.c の最適化された実装と突き合わせて、
// 最適化が結果を変えていないことを実機で確かめるために使う。
//
// **この版は速度を一切考えない。** 1ラインに数百µs かかるので、表示を止めてから呼ぶこと。

#include "video/lowres_ref.h"
#include "video/lowres.h"
#include "video/lowres_m7.h"

static void naive_bg(uint8_t *pix, uint8_t *pal, unsigned plane, unsigned L) {
    for (unsigned x = 0; (x < LR_W); (x++)) {
        const uint32_t mx =
            ((((uint32_t)x + lr_ctrl.sx[plane]) & (LR_MAP_PIX - 1u)));
        const uint32_t my =
            ((((uint32_t)L + lr_ctrl.sy[plane]) & (LR_MAP_PIX - 1u)));
        const uint32_t e =
            lr_map[plane]
                  [(((my >> 3) * LR_MAP_W) + (mx >> 3))]; // 16 ビットのます
        if (((e & LR_ME_TILE) >= lr_pattern_units))
            continue; // 範囲外のタイルは透過（SPEC_vram_alloc.md §9.1）
        unsigned row = ((my & 7u)), col = ((mx & 7u));
        if ((e & LR_ME_VFLIP))
            row = ((7u - row));
        if ((e & LR_ME_HFLIP))
            col = ((7u - col));
        const uint8_t v =
            lr_pattern[((((e & LR_ME_TILE) * 64u) + (row * 8u)) + col)];
        if ((v & 0x80u))
            continue; // 透過画素は下を残す
        pix[(LR_VIEW + x)] = v;
        unsigned pn = (((e & LR_ME_PAL_MASK) >> LR_ME_PAL_SHIFT));
        if ((pn > (lr_palettes - 1u)))
            pn = ((lr_palettes - 1u)); // パレットは本数-1 で頭打ち
        pal[(LR_VIEW + x)] = (uint8_t)pn;
    }
}

// M7（アフィン面。選んだ BG 面）。SPEC_lowres_m7.md §4 の定義をそのまま 1 画素ずつ。
static void naive_m7(uint8_t *pix, uint8_t *pal, unsigned L) {
    const unsigned plane = lr_ctrl.m7_plane;
    if ((((!lr_map) || (!lr_pattern)) || (plane >= lr_planes)))
        return;
    const lr_m7_line_t *t = lr_m7_line_at(L);
    const lr_m7_line_t identity = {0, (((int32_t)L << 8)), 256, 0};
    if ((!t))
        t = (&identity);
    const unsigned over = lr_m7_active_over();
    const unsigned pmax = ((lr_palettes ? (unsigned)(lr_palettes - 1u) : 0u));
    int32_t u = t->u0, v = t->v0;
    for (unsigned x = 0; (x < LR_W); (x++), (u += t->du), (v += t->dv)) {
        int32_t mx = ((u >> 8)), my = ((v >> 8));
        if ((over == LR_M7_WRAP)) {
            mx &= (int32_t)(LR_MAP_PIX - 1u);
            my &= (int32_t)(LR_MAP_PIX - 1u);
        } else if ((((uint32_t)mx >= LR_MAP_PIX) ||
                    ((uint32_t)my >= LR_MAP_PIX))) {
            continue;
        }
        const uint32_t e = lr_map[plane][((((uint32_t)my >> 3) * LR_MAP_W) +
                                         ((uint32_t)mx >> 3))];
        const uint32_t tile = ((e & LR_ME_TILE));
        if ((tile >= lr_pattern_units))
            continue;
        unsigned row = (((uint32_t)my & 7u)), col = (((uint32_t)mx & 7u));
        if ((e & LR_ME_VFLIP))
            row = ((7u - row));
        if ((e & LR_ME_HFLIP))
            col = ((7u - col));
        const uint8_t p = lr_pattern[(((tile * 64u) + (row * 8u)) + col)];
        if ((p & 0x80u))
            continue;
        unsigned pn = (((e >> LR_ME_PAL_SHIFT) & 15u));
        if ((pn > pmax))
            pn = pmax;
        pix[(LR_VIEW + x)] = p;
        pal[(LR_VIEW + x)] = (uint8_t)pn;
    }
}

// 優先度 pri のオブジェクトを、OAM 番号の大きいものから塗る
// （番号の小さいものが手前なので、最後に塗られるようにする）
static void naive_obj(uint8_t *pix, uint8_t *pal, unsigned pri, unsigned L) {
    for (int i = ((int)LR_OBJ_COUNT - 1); (i >= 0); (i--)) {
        const lr_obj_t *const o = (&lr_oam[i]);
        const uint32_t a = o->attr;
        if ((!(a & LR_OBJ_SHOW)))
            continue;
        if ((lr_obj_pri(a) != pri))
            continue; // 5 段階（2026-11-29）。描画しないものは LR_PRI_NONE で当たらない
        const unsigned h = (((a & LR_OBJ_H_MASK) + 1u));
        const unsigned wb = ((8u << ((a >> LR_OBJ_W_SHIFT) & 3u)));
        if (((((uint32_t)o->pattern * 64u) + (h * wb)) > lr_pattern_bytes))
            continue;
        unsigned pn = ((o->attr2 & LR_OBJ_PAL_MASK));
        if ((pn > (lr_palettes - 1u)))
            pn = ((lr_palettes - 1u));
        const uint8_t p = (uint8_t)pn;
        unsigned rot = lr_obj_rot(o->attr2);
        if ((rot >= LR_OBJ_ROT_STEPS))
            rot = 0; // 240..255 は 0 と同じ
        const int16_t s16 = lr_obj_scale(o->attr2);
        const lr_obj_xf_t *const xfp = lr_obj_xf_of(i, o);
        const bool xf = ((xfp != NULL));
        if ((((rot != 0u) || (s16 != 0)) && xf)) {
            // 回転・拡大縮小（2026-12-03）。表の逆写像を 1 画素ずつ進める。
            // 【2026-12-04】範囲と u・v の始まりは描くときに OAM の位置から出す
            int xs0, xs1, ys0, ys1;
            lr_obj_xf_bounds(xfp, o, (&xs0), (&xs1), (&ys0), (&ys1));
            if ((((int)L < ys0) || ((int)L > ys1)))
                continue;
            if ((xs0 < 0))
                xs0 = 0;
            if ((xs1 >= (int)LR_W))
                xs1 = (((int)LR_W - 1));
            if ((xs0 > xs1))
                continue;
            const uint8_t *const pat =
                (&lr_pattern[((uint32_t)o->pattern * 64u)]);
            float u0, v0;
            lr_obj_xf_uv0(xfp, o, L, (&u0), (&v0));
            const float rx = (float)((xs0 - (int)o->x));
            int32_t fu = (int32_t)(((u0 + (xfp->m00 * rx)) * 65536.0f));
            int32_t fv = (int32_t)(((v0 + (xfp->m10 * rx)) * 65536.0f));
            for (int sx = xs0; (sx <= xs1);
                 (sx++), (fu += xfp->fm00), (fv += xfp->fm10)) {
                const int iu = ((fu >> 16)), iv = ((fv >> 16));
                if ((((unsigned)iu >= wb) || ((unsigned)iv >= h)))
                    continue;
                unsigned row = (unsigned)iv, col = (unsigned)iu;
                if ((a & LR_OBJ_VFLIP))
                    row = (((h - 1u) - row));
                if ((a & LR_OBJ_HFLIP))
                    col = (((wb - 1u) - col));
                const uint8_t vv = pat[((row * wb) + col)];
                if ((vv & 0x80u))
                    continue;
                pix[(LR_VIEW + sx)] = vv;
                pal[(LR_VIEW + sx)] = p;
            }
            continue;
        }
        const int dy = (((int)L - (int)o->y));
        if (((dy < 0) || (dy >= (int)h)))
            continue;
        if (((o->x <= (-(int)wb)) || (o->x >= (int)LR_W)))
            continue;
        unsigned r = (unsigned)dy;
        if ((a & LR_OBJ_VFLIP))
            r = (((h - 1u) - r));
        const uint8_t *const row =
            (&lr_pattern[(((uint32_t)o->pattern * 64u) + (r * wb))]);
        for (unsigned k = 0; (k < wb); (k++)) {
            const int x = ((o->x + (int)k));
            if (((x < 0) || (x >= (int)LR_W)))
                continue;
            const uint8_t v = row[((a & LR_OBJ_HFLIP) ? ((wb - 1u) - k) : k)];
            if ((v & 0x80u))
                continue;
            pix[(LR_VIEW + x)] = v;
            pal[(LR_VIEW + x)] = p;
        }
    }
}

void lr_render_line_naive(uint8_t *pix, uint8_t *pal, unsigned L) {
    for (unsigned i = 0; (i < LR_BUF); (i++)) {
        pix[i] = LR_TRANSPARENT;
        pal[i] = 0;
    }

    // 奥から手前へ塗り重ねる。T = max(面数, 2) として、手前から順に
    // OBJ(4..T) > BG0 > OBJ(T-1) > BG1 > ... > BG(T-1) > OBJ(0)（2026-11-29、α3。面数 2 以下は今までの OBJ(2) > BG0 > OBJ(1) > BG1 > OBJ(0) と同じ）
    // なので、塗る順はその逆になる
    const unsigned T = (((lr_planes > 2u) ? lr_planes : 2u));
    for (unsigned p = T; ((p--) > 0);) {
        if (lr_ctrl.obj_enable)
            naive_obj(pix, pal, ((T - 1u) - p), L);
        if (((p < lr_planes) && lr_ctrl.bg_enable[p])) {
            if (((p == lr_ctrl.m7_plane) && lr_ctrl.m7))
                naive_m7(pix, pal, L);
            else
                naive_bg(pix, pal, p, L);
        }
    }
    if (lr_ctrl.obj_enable)
        for (unsigned k = T; (k < LR_PRI_N); (k++))
            naive_obj(pix, pal, k, L);
}
