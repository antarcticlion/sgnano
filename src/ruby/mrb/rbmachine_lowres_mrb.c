// Machine::LowRes の mruby binding（2026-10-29 に rbmachine_mrb.c から分割）。
// 画面モード 3 の 320x240、BG 2 面（8x8 のタイルを 64x64 ます）+ オブジェクト 128 個。
#include "rbmachine_internal.h"
#include "rbmach.h"
#include <mruby.h>
#include <mruby/array.h>
#include <mruby/string.h>
#include <string.h>

// ---- Machine::LowRes（2026-10-17、画面モード 3）: 320x240、BG 2 面（8x8 のタイルを 64x64 ます）+ オブジェクト 128 個 ----
static void lr_need(mrb_state *mrb) {
    if ((!rbm_lr_open()))
        mrb_raise(
            mrb, E_RUNTIME_ERROR,
            "the lowres plane is not open (use Machine.mode = 3, 4, 5, 6, 8 or 9)");
}
static mrb_value l_ready(mrb_state *mrb, mrb_value self) {
    return mrb_bool_value(rbm_lr_open());
}
static mrb_value l_width(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(RBM_LR_W);
}
static mrb_value l_height(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(RBM_LR_H);
}
static mrb_value l_tiles(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    uint32_t n;
    rbm_lr_pattern((&n));
    return mrb_fixnum_value((mrb_int)(n / 64u));
}
static mrb_value l_palettes(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    return mrb_fixnum_value(rbm_lr_palettes());
}
// planes: 開いた BG の面の数（0〜4。2026-11-29、BASIC の LrPlanes と同じ）
static mrb_value l_planes(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    return mrb_fixnum_value(rbm_lr_planes());
}
// palette(pal, color, r, g, b): パレット pal（0〜63）の色 color（0〜127）
static mrb_value l_palette(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    int32_t a[5];
    rbm_nums(mrb, 5, a);
    rbm_idx_arg(mrb, a[0], rbm_lr_palettes(), "palette");
    rbm_idx_arg(mrb, a[1], RBM_LR_COLORS, "color");
    rbm_lr_palette(a[0])[a[1]] = rbm_rgb(
        (unsigned)(a[2] & 255), (unsigned)(a[3] & 255), (unsigned)(a[4] & 255));
    return mrb_nil_value();
}
// pattern(tile, data): タイルの番号 tile（64 バイト単位）から data を書く。data は String（1 バイト 1 画素）か Integer の Array。
// 画素は 0〜127 = パレットの色、128（bit7）= 透過。8x8 のタイルは 64 バイト、オブジェクトは幅 x 高さのバイトを行の順に
static mrb_value l_pattern(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    mrb_int t;
    mrb_value d;
    mrb_get_args(mrb, "io", (&t), (&d));
    uint32_t cap;
    uint8_t *pat = rbm_lr_pattern((&cap));
    if (((t < 0) || (((uint32_t)t * 64u) >= cap)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "tile %i is out of range (0..%i)", t,
                   (mrb_int)((cap / 64u) - 1u));
    const uint32_t off = (((uint32_t)t * 64u));
    if (mrb_string_p(d)) {
        const uint32_t n = (uint32_t)RSTRING_LEN(d);
        if (((off + n) > cap))
            mrb_raise(mrb, E_ARGUMENT_ERROR,
                      "the data goes past the end of the pattern memory");
        memcpy((pat + off), RSTRING_PTR(d), n);
        return mrb_fixnum_value((mrb_int)n);
    }
    if ((!mrb_array_p(d)))
        mrb_raise(mrb, E_TYPE_ERROR,
                  "pattern data must be a String or an Array of Integers");
    const mrb_int n = RARRAY_LEN(d);
    if (((off + (uint32_t)n) > cap))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "the data goes past the end of the pattern memory");
    for (mrb_int i = 0; (i < n); (i++))
        pat[(off + (uint32_t)i)] = (uint8_t)rbm_num(mrb, RARRAY_PTR(d)[i]);
    return mrb_fixnum_value(n);
}
static int32_t plane_arg(mrb_state *mrb, int32_t p) {
    return rbm_idx_arg(mrb, p, rbm_lr_planes(), "plane");
}
// map(plane, tx, ty, tile [, pal [, hflip [, vflip]]]): BG の面 plane（0 = 手前、1 = 奥）のます (tx, ty)（0〜63）へタイルを置く
static mrb_value l_map(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    mrb_int p, tx, ty, tile, pal = 0;
    mrb_bool hf = false, vf = false;
    mrb_get_args(mrb, "iiii|ibb", (&p), (&tx), (&ty), (&tile), (&pal), (&hf),
                 (&vf));
    plane_arg(mrb, (int32_t)p);
    if (((((tx < 0) || (tx >= RBM_LR_MAP_W)) || (ty < 0)) ||
         (ty >= RBM_LR_MAP_H)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "map cells are 0..63");
    if (((tile < 0) || (tile > (mrb_int)RBM_LR_ME_TILE)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "bad tile number");
    rbm_idx_arg(mrb, (int32_t)pal, rbm_lr_map_palettes(),
                "palette"); // マップから指せるのは 16 本まで（2026-10-31）
    rbm_lr_map((int)p)[((ty * RBM_LR_MAP_W) + tx)] =
        (uint16_t)(((((uint32_t)tile & RBM_LR_ME_TILE) |
                     (hf ? RBM_LR_ME_HFLIP : 0u)) |
                    (vf ? RBM_LR_ME_VFLIP : 0u)) |
                   ((uint32_t)pal << RBM_LR_ME_PAL_SHIFT));
    return mrb_nil_value();
}
// map_get(plane, tx, ty) -> [tile, pal, hflip, vflip]
static mrb_value l_map_get(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    int32_t a[3];
    rbm_nums(mrb, 3, a);
    plane_arg(mrb, a[0]);
    if ((((uint32_t)a[1] >= RBM_LR_MAP_W) || ((uint32_t)a[2] >= RBM_LR_MAP_H)))
        return mrb_nil_value();
    const uint32_t e = rbm_lr_map(a[0])[((a[2] * RBM_LR_MAP_W) + a[1])];
    mrb_value v[4] = {
        mrb_fixnum_value((mrb_int)(e & RBM_LR_ME_TILE)),
        mrb_fixnum_value((mrb_int)((e >> RBM_LR_ME_PAL_SHIFT) & 15u)),
        mrb_bool_value(((e & RBM_LR_ME_HFLIP) != 0)),
        mrb_bool_value(((e & RBM_LR_ME_VFLIP) != 0))};
    return mrb_ary_new_from_values(mrb, 4, v);
}
// fill_map(plane, tile [, pal]): 面の全部のますを同じタイルに
static mrb_value l_fill_map(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    mrb_int p, tile, pal = 0;
    mrb_get_args(mrb, "ii|i", (&p), (&tile), (&pal));
    plane_arg(mrb, (int32_t)p);
    rbm_idx_arg(mrb, (int32_t)pal, rbm_lr_map_palettes(), "palette");
    if (((tile < 0) || (tile > (mrb_int)RBM_LR_ME_TILE)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "bad tile number");
    const uint16_t e = (uint16_t)(((uint32_t)tile & RBM_LR_ME_TILE) |
                                  ((uint32_t)pal << RBM_LR_ME_PAL_SHIFT));
    uint16_t *m = rbm_lr_map((int)p);
    for (unsigned i = 0; (i < (RBM_LR_MAP_W * RBM_LR_MAP_H)); (i++))
        m[i] = e;
    return mrb_nil_value();
}
// scroll(plane, x, y): 面の左上に見せるマップの画素の位置（0〜511、端で折り返す）。次のフレームから
static mrb_value l_scroll(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    int32_t a[3];
    rbm_nums(mrb, 3, a);
    plane_arg(mrb, a[0]);
    bool on = true;
    (void)rbm_lr_bg_get((int)a[0], (&on), NULL,
                        NULL); // BG 0〜3（2026-11-29。BG2・BG3 は別の影）
    (void)rbm_lr_bg_set((int)a[0], on, (int)(a[1] & 511), (int)(a[2] & 511));
    rbm_lr_commit();
    return mrb_nil_value();
}
// bg_visible(plane, on) / obj_visible = on: 面・オブジェクト全体を出す・隠す。次のフレームから
static mrb_value l_bg_visible(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    mrb_int p;
    mrb_bool on;
    mrb_get_args(mrb, "ib", (&p), (&on));
    plane_arg(mrb, (int32_t)p); // 0〜面数-1（2026-11-29 から 4 面まで）
    int sx = 0, sy = 0;
    (void)rbm_lr_bg_get((int)p, NULL, (&sx), (&sy));
    (void)rbm_lr_bg_set((int)p, on, sx, sy);
    rbm_lr_commit();
    return mrb_bool_value(on);
}
static mrb_value l_obj_visible(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    mrb_bool on;
    mrb_get_args(mrb, "b", (&on));
    rbm_lr_ctrl()->obj = on;
    rbm_lr_commit();
    return mrb_bool_value(on);
}
// obj_visible（読み、2026-11-01: Python・BASIC と同じにそろえる。docs/machine_api.md）
static mrb_value l_obj_visible_get(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    return mrb_bool_value(rbm_lr_ctrl()->obj);
}
static int32_t obj_arg(mrb_state *mrb, int32_t i) {
    return rbm_idx_arg(mrb, i, RBM_LR_OBJS, "object");
}
// obj(i, x, y, tile, w, h [, pal [, pri [, hflip [, vflip]]]]): オブジェクト i（0〜127）を出す。w は 8・16・32・64、h は 1〜256。
// 絵はタイルの番号 tile から w x h バイト（行の順）。pri（0〜4、2026-11-29 から 3・4 も）は BG との前後。次のフレームから
static mrb_value l_obj(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    mrb_int i, x, y, tile, w, h, pal = 0, pri = 0, rot = 0, scale = 0;
    mrb_bool hf = false, vf = false;
    mrb_get_args(mrb, "iiiiii|iibbii", (&i), (&x), (&y), (&tile), (&w), (&h),
                 (&pal), (&pri), (&hf), (&vf), (&rot), (&scale));
    obj_arg(mrb, (int32_t)i);
    const int wc =
        (((w == 8) ? 0
                   : ((w == 16) ? 1 : ((w == 32) ? 2 : ((w == 64) ? 3 : -1)))));
    if ((wc < 0))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "object width is 8, 16, 32 or 64");
    if (((h < 1) || (h > 256)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "object height is 1..256");
    if (((pri < 0) || (pri > 4)))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "object priority is 0..4"); // 3・4 は 2026-11-29（α3）
    rbm_idx_arg(mrb, (int32_t)pal, rbm_lr_palettes(), "palette");
    if (((tile < 0) || (tile > 0xFFFF)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "bad tile number");
    rbm_lr_obj_t *o = (&rbm_lr_oam()[i]);
    o->x = (int16_t)x;
    o->y = (int16_t)y;
    o->pattern = (uint16_t)tile;
    o->attr = (uint16_t)(((((((h - 1) & 0xFF) | (wc << 8)) |
                            ((pri < 3) ? (pri << 10)
                                       : (0x8000 | ((pri - 3) << 10)))) |
                           (hf ? 0x1000 : 0)) |
                          (vf ? 0x2000 : 0)) |
                         RBM_LR_OBJ_SHOW);
    o->attr2 = (((uint32_t)pal & 63u));
    rbm_lr_obj_set_transform((int)i, (unsigned)rot, (int)scale);
    rbm_lr_commit();
    return mrb_nil_value();
}
// obj_move(i, x, y): 位置だけ変える（アニメーションの速い道）
static mrb_value l_obj_move(mrb_state *mrb, mrb_value self) {
    int32_t a[3];
    rbm_nums(mrb, 3, a);
    obj_arg(mrb, a[0]);
    rbm_lr_obj_t *o = (&rbm_lr_oam()[a[0]]);
    o->x = (int16_t)a[1];
    o->y = (int16_t)a[2];
    rbm_lr_commit();
    return mrb_nil_value();
}
static mrb_value l_obj_hide(mrb_state *mrb, mrb_value self) {
    int32_t i;
    rbm_nums(mrb, 1, (&i));
    obj_arg(mrb, i);
    rbm_lr_oam()[i].attr &= (uint16_t)(~RBM_LR_OBJ_SHOW);
    rbm_lr_commit();
    return mrb_nil_value();
}
// obj_get(i) -> [x, y, tile, shown, rot, scale]
static mrb_value l_obj_get(mrb_state *mrb, mrb_value self) {
    int32_t i;
    rbm_nums(mrb, 1, (&i));
    obj_arg(mrb, i);
    const rbm_lr_obj_t *o = (&rbm_lr_oam()[i]);
    unsigned rot = 0;
    int scale = 0;
    rbm_lr_obj_get_transform((int)i, (&rot), (&scale));
    mrb_value v[6] = {mrb_fixnum_value(o->x), mrb_fixnum_value(o->y),
                      mrb_fixnum_value(o->pattern),
                      mrb_bool_value(((o->attr & RBM_LR_OBJ_SHOW) != 0)),
                      mrb_fixnum_value(rot), mrb_fixnum_value(scale)};
    return mrb_ary_new_from_values(mrb, 6, v);
}
// ラスタオペレーションリスト（2026-10-28）。表示ライン y（0..479）ごとの背景色・BG の CLUT/スクロール。
// アプリ時間に書く。raster_clear で全ラインを「指定なし」に戻す
static mrb_value l_raster_clear(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    rbm_lr_raster_clear();
    return mrb_nil_value();
}
// backdrop(y, r, g, b): 表示ライン y の背景色（テキスト・ローレゾ・FB の奥）
static mrb_value l_backdrop(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    int32_t a[4];
    rbm_nums(mrb, 4, a);
    if (((a[0] < 0) || (a[0] >= (int32_t)(RBM_LR_H * 2u))))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "backdrop line is 0..479");
    rbm_lr_raster_backdrop((int)a[0], rbm_rgb((unsigned)(a[1] & 255),
                                              (unsigned)(a[2] & 255),
                                              (unsigned)(a[3] & 255)));
    return mrb_nil_value();
}
// raster(plane, y, clut, sx, sy): BG plane（0 = 手前、1 = 奥）の表示ライン y の
// パレット補正 clut（0..palettes-1、マップのパレット番号に足す）とスクロール補正 sx/sy（画素）
static mrb_value l_raster(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    int32_t a[5];
    rbm_nums(mrb, 5, a);
    plane_arg(mrb, a[0]);
    if (((a[1] < 0) || (a[1] >= (int32_t)(RBM_LR_H * 2u))))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "raster line is 0..479");
    rbm_idx_arg(mrb, a[2], rbm_lr_palettes(), "palette");
    rbm_lr_raster((int)a[0], (int)a[1], (int)a[2], (int)a[3], (int)a[4]);
    return mrb_nil_value();
}
// raster_wave(plane, table, phase): table（1 バイト 1 要素の String、128 = 0）から
// 全表示ラインのスクロール量を書き換える。table[(phase + y) % table.size] を sx に使う
static mrb_value l_raster_wave(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    mrb_int p, phase;
    mrb_value tab;
    mrb_get_args(mrb, "iSi", (&p), (&tab), (&phase));
    plane_arg(mrb, (int32_t)p);
    const mrb_int n = RSTRING_LEN(tab);
    if (((n <= 0) || (n > 4096)))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "raster_wave: the table is 1..4096 bytes");
    rbm_lr_raster_wave((int)p, (const uint8_t *)RSTRING_PTR(tab), (unsigned)n,
                       (unsigned)phase);
    return mrb_nil_value();
}
// clear: マップを 0 番のタイルに、オブジェクトを全部隠し、スクロールを 0 に（パターンとパレットはそのまま）
static mrb_value l_clear(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    for (int p = 0; (p < rbm_lr_planes()); (p++)) {
        uint16_t *m = rbm_lr_map(p);
        for (unsigned i = 0; (i < (RBM_LR_MAP_W * RBM_LR_MAP_H)); (i++))
            m[i] = 0;
    }
    memset(rbm_lr_oam(), 0, (sizeof(rbm_lr_obj_t) * RBM_LR_OBJS));
    for (int p = 0; (p < 4); (p++)) {
        bool on = true;
        if (rbm_lr_bg_get(p, (&on), NULL, NULL))
            (void)rbm_lr_bg_set(p, on, 0, 0);
    } // スクロールを 0 に（BG 0〜3）
    rbm_lr_raster_clear();
    rbm_lr_commit();
    return mrb_nil_value();
}

// ---- M7（画面モード 8・9、2026-11-29）----
static mrb_value l_m7_active(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    return mrb_bool_value(rbm_lr_m7_active());
}
// m7_affine(a,b,c,d,tx,ty): u = a*x + b*y + tx, v = c*x + d*y + ty（24.8、1.0 = 256）を全行に
static mrb_value l_m7_affine(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    int32_t a[6];
    rbm_nums(mrb, 6, a);
    rbm_lr_m7_set_affine(a[0], a[1], a[2], a[3], a[4], a[5]);
    return mrb_nil_value();
}
// m7_set(a,b,c,d,cx,cy,shx,svy): SNES 式の中心とスクロール（画素）
static mrb_value l_m7_set(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    int32_t a[8];
    rbm_nums(mrb, 8, a);
    rbm_lr_m7_set_matrix(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    return mrb_nil_value();
}
// m7_line(l,u0,v0,du,dv): 1 行だけ直接
static mrb_value l_m7_line(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    int32_t a[5];
    rbm_nums(mrb, 5, a);
    rbm_lr_m7_set_line((int)a[0], a[1], a[2], a[3], a[4]);
    return mrb_nil_value();
}
static mrb_value l_m7_clear(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    rbm_lr_m7_clear_lines();
    return mrb_nil_value();
}
static mrb_value l_m7_begin(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    rbm_lr_m7_begin();
    return mrb_nil_value();
}
static mrb_value l_m7_commit(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    rbm_lr_m7_commit();
    return mrb_nil_value();
}
static mrb_value l_m7_over(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    return mrb_fixnum_value(rbm_lr_m7_get_over());
}
static mrb_value l_m7_over_set(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    mrb_int v;
    mrb_get_args(mrb, "i", (&v));
    rbm_lr_m7_set_over((int)v);
    return mrb_fixnum_value(v);
}
// m7_plane / m7_plane=: アフィン変換する BG 面（0〜3）。commit で次のフレームの頭に切り替わる
static mrb_value l_m7_plane(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    return mrb_fixnum_value(rbm_lr_m7_get_plane());
}
static mrb_value l_m7_plane_set(mrb_state *mrb, mrb_value self) {
    lr_need(mrb);
    mrb_int v;
    mrb_get_args(mrb, "i", (&v));
    rbm_lr_m7_set_plane((int)v);
    return mrb_fixnum_value(v);
}

void rbmachine_lowres_init(mrb_state *mrb, struct RClass *cls) {
    mrb_define_method(mrb, cls, "ready?", l_ready, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "width", l_width, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "height", l_height, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "tiles", l_tiles, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "palettes", l_palettes, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "planes", l_planes, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "palette", l_palette, MRB_ARGS_REQ(5));
    mrb_define_method(mrb, cls, "pattern", l_pattern, MRB_ARGS_REQ(2));
    mrb_define_method(mrb, cls, "map", l_map, MRB_ARGS_ARG(4, 3));
    mrb_define_method(mrb, cls, "map_get", l_map_get, MRB_ARGS_REQ(3));
    mrb_define_method(mrb, cls, "fill_map", l_fill_map, MRB_ARGS_ARG(2, 1));
    mrb_define_method(mrb, cls, "scroll", l_scroll, MRB_ARGS_REQ(3));
    mrb_define_method(mrb, cls, "bg_visible", l_bg_visible, MRB_ARGS_REQ(2));
    mrb_define_method(mrb, cls, "obj_visible=", l_obj_visible, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, cls, "obj_visible", l_obj_visible_get,
                      MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "obj", l_obj, MRB_ARGS_ARG(6, 6));
    mrb_define_method(mrb, cls, "obj_move", l_obj_move, MRB_ARGS_REQ(3));
    mrb_define_method(mrb, cls, "obj_hide", l_obj_hide, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, cls, "obj_get", l_obj_get, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, cls, "clear", l_clear, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "raster_clear", l_raster_clear,
                      MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "backdrop", l_backdrop, MRB_ARGS_REQ(4));
    mrb_define_method(mrb, cls, "raster", l_raster, MRB_ARGS_REQ(5));
    mrb_define_method(mrb, cls, "raster_wave", l_raster_wave, MRB_ARGS_REQ(3));
    // M7（画面モード 8・9、2026-11-29）。m7_over= は M7 の範囲外の扱い
    mrb_define_method(mrb, cls, "m7_active?", l_m7_active, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "m7_affine", l_m7_affine, MRB_ARGS_REQ(6));
    mrb_define_method(mrb, cls, "m7_set", l_m7_set, MRB_ARGS_REQ(8));
    mrb_define_method(mrb, cls, "m7_line", l_m7_line, MRB_ARGS_REQ(5));
    mrb_define_method(mrb, cls, "m7_clear", l_m7_clear, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "m7_begin", l_m7_begin, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "m7_commit", l_m7_commit, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "m7_over", l_m7_over, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "m7_over=", l_m7_over_set, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, cls, "m7_plane", l_m7_plane, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "m7_plane=", l_m7_plane_set, MRB_ARGS_REQ(1));
    mrb_define_const(mrb, cls, "M7_WRAP", mrb_fixnum_value(0));
    mrb_define_const(mrb, cls, "M7_TRANSPARENT", mrb_fixnum_value(1));
    mrb_define_const(mrb, cls, "TRANSPARENT",
                     mrb_fixnum_value(RBM_LR_TRANSPARENT));
}
