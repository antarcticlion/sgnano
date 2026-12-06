// FB のプリミティブ描画（src/gfx/、SPEC_gfx.md）の mruby binding（2026-11-13）。
// Machine::FrameBuffer（FB のいまの書き込みページ）・Machine::Bitmap（モード 7）・Machine::Image（PSRAM の画像）に
// 同じメソッドを足す。名前は Ruby の snake_case（docs/machine_api.md の決まり。Python も同じ名前、BASIC は _ を取る）。
//   点の並び: [x0, y0, x1, y1, ...] か [[x0, y0], [x1, y1], ...]。パスの座標・角度・行列は Float でよい。
#include "rbmachine_internal.h"
#include "rbvm_internal.h"
#include "rbmach.h"
#include "gfx/gfx_sys.h"
#include "rbfh.h"
#include "rbpath.h"

#include <mruby.h>
#include <mruby/array.h>
#include <mruby/class.h>
#include <mruby/data.h>
#include <mruby/hash.h>
#include <mruby/string.h>
#include <mruby/variable.h>
#include <string.h>

#define c_fb (rb_vm_ctx(mrb)->gfx_fb)
#define c_bm (rb_vm_ctx(mrb)->gfx_bm)
#define c_img (rb_vm_ctx(mrb)->gfx_img)

// パス（相対は Ruby のいまのフォルダ = Dir.pwd から。File と同じ）
static bool rbm_path_abs(const char *in, char *out, unsigned n) {
    return rb_path_resolve(rbfh_cwd(), in, out, n);
}

// ---- 描く先 ----
static int target_of(mrb_state *mrb, mrb_value self) {
    const struct RClass *k = mrb_obj_class(mrb, self);
    if ((k == c_fb))
        return GFX_T_FB;
    if ((k == c_bm))
        return GFX_T_BM;
    if ((k == c_img)) {
        const mrb_value v = mrb_iv_get(mrb, self, mrb_intern_lit(mrb, "@id"));
        if ((!mrb_integer_p(v)))
            mrb_raise(mrb, E_RUNTIME_ERROR, "the image is freed");
        return (int)mrb_integer(v);
    }
    mrb_raise(mrb, E_TYPE_ERROR, "not a drawing surface");
    return -1;
}
static gfx_dc_t *dc_of(mrb_state *mrb, mrb_value self) {
    const int t = target_of(mrb, self);
    gfx_dc_t *dc = gfx_sys_dc(t);
    if ((!dc))
        mrb_raise(mrb, E_RUNTIME_ERROR,
                  ((t == GFX_T_BM)
                       ? "the bitmap is not open (use Machine.mode = 7)"
                       : "this surface is not available"));
    return dc;
}
// 引数: 必須 req 個・全部で n 個の数（足りない所は def の値）
static void nums(mrb_state *mrb, int req, int n, int32_t *out,
                 const int32_t *def) {
    const mrb_int argc = mrb_get_argc(mrb);
    const mrb_value *argv = mrb_get_argv(mrb);
    if (((argc < req) || (argc > n)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "wrong number of arguments (given %i, expected %i..%i)",
                   argc, (mrb_int)req, (mrb_int)n);
    for (int i = 0; (i < n); (i++))
        out[i] = ((((i < argc) && (!mrb_nil_p(argv[i]))) ? rbm_num(mrb, argv[i])
                                                         : (def ? def[i] : 0)));
}
static double fnum(mrb_state *mrb, mrb_value v) {
    if (mrb_integer_p(v))
        return (double)mrb_integer(v);
    if (mrb_float_p(v))
        return mrb_float(v);
    mrb_raise(mrb, E_TYPE_ERROR, "a number is expected");
    return 0;
}
static int32_t fx8(mrb_state *mrb, mrb_value v) {
    return (int32_t)((fnum(mrb, v) * 256.0) +
                     ((fnum(mrb, v) >= 0) ? 0.5 : -0.5));
} // 24.8
// 点の並び（平らか、対の並び）を (x, y) の int32 の対へ。数は *n（対の数）
static int32_t *points(mrb_state *mrb, mrb_value a, unsigned *n) {
    if ((!mrb_array_p(a)))
        mrb_raise(mrb, E_TYPE_ERROR, "an Array of points is expected");
    const mrb_int len = RARRAY_LEN(a);
    const bool pairs = (((len > 0) && mrb_array_p(RARRAY_PTR(a)[0])));
    const mrb_int np = ((pairs ? len : (len / 2)));
    if (((!pairs) && (len & 1)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "the points need x and y");
    if ((np > 65536))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "too many points");
    int32_t *xy = mrb_malloc(mrb, ((size_t)(np ? np : 1) * 8u));
    for (mrb_int i = 0; (i < np); (i++)) {
        if (pairs) {
            const mrb_value p = RARRAY_PTR(a)[i];
            if (((!mrb_array_p(p)) || (RARRAY_LEN(p) < 2))) {
                mrb_free(mrb, xy);
                mrb_raise(mrb, E_TYPE_ERROR, "a point is [x, y]");
            }
            xy[(i * 2)] = rbm_num(mrb, RARRAY_PTR(p)[0]);
            xy[((i * 2) + 1)] = rbm_num(mrb, RARRAY_PTR(p)[1]);
        } else {
            xy[(i * 2)] = rbm_num(mrb, RARRAY_PTR(a)[(i * 2)]);
            xy[((i * 2) + 1)] = rbm_num(mrb, RARRAY_PTR(a)[((i * 2) + 1)]);
        }
    }
    *n = (unsigned)np;
    return xy;
}
#define PTS(xy) ((const gfx_point_t *)(const void *)(xy))
static mrb_value arg0(mrb_state *mrb) {
    if ((mrb_get_argc(mrb) < 1))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "an argument is expected");
    return mrb_get_argv(mrb)[0];
}

// ---- 状態 ----
static mrb_value g_reset(mrb_state *mrb, mrb_value self) {
    gfx_sys_reset(target_of(mrb, self));
    return mrb_nil_value();
}
static mrb_value g_rgb(mrb_state *mrb, mrb_value self) {
    int32_t a[3];
    nums(mrb, 3, 3, a, NULL);
    gfx_dc_t *dc = dc_of(mrb, self);
    return mrb_fixnum_value((mrb_int)gfx_rgb((&dc->s), (unsigned)a[0],
                                             (unsigned)a[1], (unsigned)a[2]));
}
static mrb_value g_pen(mrb_state *mrb, mrb_value self) {
    static const int32_t d[3] = {0, 1, GFX_PS_SOLID};
    int32_t a[3];
    nums(mrb, 1, 3, a, d);
    gfx_set_pen(dc_of(mrb, self), (uint32_t)a[0], (unsigned)a[1],
                (unsigned)a[2]);
    return self;
}
static mrb_value g_pen_ext(mrb_state *mrb, mrb_value self) {
    int32_t a[2];
    nums(mrb, 2, 2, a, NULL);
    gfx_set_pen_ext(dc_of(mrb, self), (unsigned)a[0], (unsigned)a[1]);
    return self;
}
static mrb_value g_brush(mrb_state *mrb, mrb_value self) {
    static const int32_t d[2] = {0, GFX_BS_SOLID};
    int32_t a[2];
    nums(mrb, 1, 2, a, d);
    gfx_set_brush(dc_of(mrb, self), (uint32_t)a[0], (unsigned)a[1]);
    return self;
}
static mrb_value g_bk(mrb_state *mrb, mrb_value self) {
    int32_t a[2];
    nums(mrb, 1, 2, a, NULL);
    gfx_set_bk(dc_of(mrb, self), (unsigned)a[0], (uint32_t)a[1]);
    return self;
}
static mrb_value g_rop2(mrb_state *mrb, mrb_value self) {
    int32_t a[1];
    nums(mrb, 1, 1, a, NULL);
    gfx_set_rop2(dc_of(mrb, self), (unsigned)a[0]);
    return self;
}
static mrb_value g_fill_rule(mrb_state *mrb, mrb_value self) {
    int32_t a[1];
    nums(mrb, 1, 1, a, NULL);
    gfx_set_fill_rule(dc_of(mrb, self), (unsigned)a[0]);
    return self;
}
static mrb_value g_aa(mrb_state *mrb, mrb_value self) {
    gfx_set_aa(dc_of(mrb, self), mrb_test(arg0(mrb)));
    return self;
}
static mrb_value g_text_alpha(mrb_state *mrb, mrb_value self) {
    mrb_int body = 255, aa = 255;
    mrb_get_args(mrb, "i|i", (&body), (&aa));
    gfx_set_text_alpha(dc_of(mrb, self), (unsigned)body, (unsigned)aa);
    return self;
}
static mrb_value g_text_outline(mrb_state *mrb, mrb_value self) {
    mrb_int color = 0, width = 1;
    mrb_get_args(mrb, "i|i", (&color), (&width));
    gfx_set_text_outline(dc_of(mrb, self), (uint32_t)color, (unsigned)width);
    return self;
}
static mrb_value g_text_shadow(mrb_state *mrb, mrb_value self) {
    mrb_int color = 0, dx = 0, dy = 0, strength = 255;
    mrb_get_args(mrb, "iii|i", (&color), (&dx), (&dy), (&strength));
    gfx_set_text_shadow(dc_of(mrb, self), (uint32_t)color, (int32_t)dx,
                        (int32_t)dy, (unsigned)strength);
    return self;
}
static mrb_value g_text_texture(mrb_state *mrb, mrb_value self) {
    mrb_value img;
    mrb_int scale = 100, angle = 0;
    mrb_get_args(mrb, "o|ii", (&img), (&scale), (&angle));
    const mrb_value id = mrb_iv_get(mrb, img, mrb_intern_lit(mrb, "@id"));
    const gfx_image_t *im =
        (mrb_integer_p(id) ? gfx_sys_image((int)mrb_integer(id)) : NULL);
    gfx_set_text_texture(dc_of(mrb, self), im, (unsigned)scale, (int32_t)angle);
    return self;
}
static mrb_value g_text_rotate(mrb_state *mrb, mrb_value self) {
    mrb_int a = 0;
    mrb_get_args(mrb, "i", (&a));
    gfx_set_text_rotate(dc_of(mrb, self), (unsigned)a);
    return self;
}
static mrb_value g_clip(mrb_state *mrb, mrb_value self) {
    int32_t a[4];
    nums(mrb, 0, 4, a, NULL);
    gfx_set_clip(dc_of(mrb, self), a[0], a[1], a[2], a[3]); // 引数なしは全体
    return self;
}
static void mat_args(mrb_state *mrb, int32_t m[6]) {
    if ((mrb_get_argc(mrb) != 6))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "a, b, c, d, e, f are expected");
    const mrb_value *v = mrb_get_argv(mrb);
    for (int i = 0; (i < 4); (i++))
        m[i] = (int32_t)(fnum(mrb, v[i]) * 65536.0);
    m[4] = fx8(mrb, v[4]);
    m[5] = fx8(mrb, v[5]);
}
static mrb_value g_matrix(mrb_state *mrb, mrb_value self) {
    int32_t m[6];
    mat_args(mrb, m);
    gfx_set_matrix(dc_of(mrb, self), m[0], m[1], m[2], m[3], m[4], m[5]);
    return self;
}
static mrb_value g_concat(mrb_state *mrb, mrb_value self) {
    int32_t m[6];
    mat_args(mrb, m);
    gfx_concat_matrix(dc_of(mrb, self), m[0], m[1], m[2], m[3], m[4], m[5]);
    return self;
}
static mrb_value g_reset_matrix(mrb_state *mrb, mrb_value self) {
    gfx_set_matrix(dc_of(mrb, self), 65536, 0, 0, 65536, 0, 0);
    return self;
}
static mrb_value g_get_matrix(mrb_state *mrb, mrb_value self) {
    int32_t m[6];
    gfx_get_matrix(dc_of(mrb, self), m);
    mrb_value a = mrb_ary_new_capa(mrb, 6);
    for (int i = 0; (i < 6); (i++))
        mrb_ary_push(mrb, a,
                     mrb_float_value(mrb, ((i < 4) ? ((double)m[i] / 65536.0)
                                                   : ((double)m[i] / 256.0))));
    return a;
}

// ---- 線と曲線 ----
static mrb_value g_move_to(mrb_state *mrb, mrb_value self) {
    int32_t a[2];
    nums(mrb, 2, 2, a, NULL);
    gfx_move_to(dc_of(mrb, self), a[0], a[1]);
    return self;
}
static mrb_value g_line_to(mrb_state *mrb, mrb_value self) {
    int32_t a[2];
    nums(mrb, 2, 2, a, NULL);
    gfx_line_to(dc_of(mrb, self), a[0], a[1]);
    return self;
}
typedef void (*pts_fn)(gfx_dc_t *, const gfx_point_t *, unsigned);
static mrb_value with_points(mrb_state *mrb, mrb_value self, pts_fn fn) {
    gfx_dc_t *dc = dc_of(mrb, self);
    unsigned n = 0;
    int32_t *xy = points(mrb, arg0(mrb), (&n));
    fn(dc, PTS(xy), n);
    mrb_free(mrb, xy);
    return self;
}
static mrb_value g_polyline(mrb_state *mrb, mrb_value self) {
    return with_points(mrb, self, gfx_polyline);
}
static mrb_value g_polyline_to(mrb_state *mrb, mrb_value self) {
    return with_points(mrb, self, gfx_polyline_to);
}
static mrb_value g_poly_bezier(mrb_state *mrb, mrb_value self) {
    return with_points(mrb, self, gfx_poly_bezier);
}
static mrb_value g_poly_bezier_to(mrb_state *mrb, mrb_value self) {
    return with_points(mrb, self, gfx_poly_bezier_to);
}
static mrb_value g_polygon(mrb_state *mrb, mrb_value self) {
    return with_points(mrb, self, gfx_polygon);
}
typedef void (*arc_fn)(gfx_dc_t *, int32_t, int32_t, int32_t, int32_t, int32_t,
                       int32_t, int32_t, int32_t);
static mrb_value with_arc(mrb_state *mrb, mrb_value self, arc_fn fn) {
    int32_t a[8];
    nums(mrb, 8, 8, a, NULL);
    fn(dc_of(mrb, self), a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    return self;
}
static mrb_value g_arc(mrb_state *mrb, mrb_value self) {
    return with_arc(mrb, self, gfx_arc);
}
static mrb_value g_arc_to(mrb_state *mrb, mrb_value self) {
    return with_arc(mrb, self, gfx_arc_to);
}
static mrb_value g_pie(mrb_state *mrb, mrb_value self) {
    return with_arc(mrb, self, gfx_pie);
}
static mrb_value g_chord(mrb_state *mrb, mrb_value self) {
    return with_arc(mrb, self, gfx_chord);
}
static mrb_value
g_angle_arc(mrb_state *mrb,
            mrb_value self) { // angle_arc(x, y, r, 始まりの度, 広がりの度)
    if ((mrb_get_argc(mrb) != 5))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "x, y, r, start, sweep are expected");
    const mrb_value *v = mrb_get_argv(mrb);
    gfx_angle_arc(dc_of(mrb, self), rbm_num(mrb, v[0]), rbm_num(mrb, v[1]),
                  (uint32_t)rbm_num(mrb, v[2]),
                  (int32_t)(fnum(mrb, v[3]) * 16.0),
                  (int32_t)(fnum(mrb, v[4]) * 16.0));
    return self;
}

// ---- 閉じた図形 ----
static mrb_value g_rectangle(mrb_state *mrb, mrb_value self) {
    int32_t a[4];
    nums(mrb, 4, 4, a, NULL);
    gfx_rectangle(dc_of(mrb, self), a[0], a[1], a[2], a[3]);
    return self;
}
static mrb_value g_round_rect(mrb_state *mrb, mrb_value self) {
    int32_t a[6];
    nums(mrb, 6, 6, a, NULL);
    gfx_round_rect(dc_of(mrb, self), a[0], a[1], a[2], a[3], a[4], a[5]);
    return self;
}
static mrb_value g_ellipse(mrb_state *mrb, mrb_value self) {
    int32_t a[4];
    nums(mrb, 4, 4, a, NULL);
    gfx_ellipse(dc_of(mrb, self), a[0], a[1], a[2], a[3]);
    return self;
}
static mrb_value
g_poly_polygon(mrb_state *mrb,
               mrb_value self) { // poly_polygon([輪, 輪, ...])（輪は点の並び）
    gfx_dc_t *dc = dc_of(mrb, self);
    const mrb_value a = arg0(mrb);
    if ((!mrb_array_p(a)))
        mrb_raise(mrb, E_TYPE_ERROR, "an Array of point lists is expected");
    const mrb_int nc = RARRAY_LEN(a);
    if (((nc < 1) || (nc > 1024)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "1..1024 contours are expected");
    uint32_t total = 0;
    uint32_t *counts = mrb_malloc(mrb, ((size_t)nc * 4u));
    int32_t **parts = mrb_malloc(mrb, ((size_t)nc * sizeof *parts));
    for (mrb_int i = 0; (i < nc); (i++)) {
        unsigned n = 0;
        parts[i] = points(mrb, RARRAY_PTR(a)[i], (&n));
        counts[i] = n;
        total += n;
    }
    int32_t *all = mrb_malloc(mrb, ((size_t)(total ? total : 1u) * 8u));
    uint32_t off = 0;
    for (mrb_int i = 0; (i < nc); (i++)) {
        memcpy((all + (off * 2u)), parts[i], (counts[i] * 8u));
        off += counts[i];
        mrb_free(mrb, parts[i]);
    }
    gfx_poly_polygon(dc, PTS(all), counts, (unsigned)nc);
    mrb_free(mrb, all);
    mrb_free(mrb, parts);
    mrb_free(mrb, counts);
    return self;
}

// ---- パス（座標は Float でよい。行列を通る） ----
static void fx_args(mrb_state *mrb, int n, int32_t *o) {
    if ((mrb_get_argc(mrb) != n))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "%i numbers are expected",
                   (mrb_int)n);
    const mrb_value *v = mrb_get_argv(mrb);
    for (int i = 0; (i < n); (i++))
        o[i] = fx8(mrb, v[i]);
}
static mrb_value g_begin_path(mrb_state *mrb, mrb_value self) {
    gfx_path_begin(dc_of(mrb, self));
    return self;
}
static mrb_value g_end_path(mrb_state *mrb, mrb_value self) {
    gfx_path_end(dc_of(mrb, self));
    return self;
}
static mrb_value g_path_move_to(mrb_state *mrb, mrb_value self) {
    int32_t a[2];
    fx_args(mrb, 2, a);
    gfx_path_move_to(dc_of(mrb, self), a[0], a[1]);
    return self;
}
static mrb_value g_path_line_to(mrb_state *mrb, mrb_value self) {
    int32_t a[2];
    fx_args(mrb, 2, a);
    gfx_path_line_to(dc_of(mrb, self), a[0], a[1]);
    return self;
}
static mrb_value g_path_quad_to(mrb_state *mrb, mrb_value self) {
    int32_t a[4];
    fx_args(mrb, 4, a);
    gfx_path_quad_to(dc_of(mrb, self), a[0], a[1], a[2], a[3]);
    return self;
}
static mrb_value g_path_cubic_to(mrb_state *mrb, mrb_value self) {
    int32_t a[6];
    fx_args(mrb, 6, a);
    gfx_path_cubic_to(dc_of(mrb, self), a[0], a[1], a[2], a[3], a[4], a[5]);
    return self;
}
static mrb_value
g_path_arc(mrb_state *mrb,
           mrb_value self) { // path_arc(cx, cy, r, 始まりの度, 終わりの度)
    if ((mrb_get_argc(mrb) != 5))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "cx, cy, r, a0, a1 are expected");
    const mrb_value *v = mrb_get_argv(mrb);
    gfx_path_arc(dc_of(mrb, self), fx8(mrb, v[0]), fx8(mrb, v[1]),
                 fx8(mrb, v[2]), (int32_t)(fnum(mrb, v[3]) * 16.0),
                 (int32_t)(fnum(mrb, v[4]) * 16.0));
    return self;
}
static mrb_value g_close_path(mrb_state *mrb, mrb_value self) {
    gfx_path_close(dc_of(mrb, self));
    return self;
}
static mrb_value g_fill_path(mrb_state *mrb, mrb_value self) {
    gfx_path_fill(dc_of(mrb, self));
    return self;
}
static mrb_value g_stroke_path(mrb_state *mrb, mrb_value self) {
    gfx_path_stroke(dc_of(mrb, self));
    return self;
}
static mrb_value g_fill_stroke_path(mrb_state *mrb, mrb_value self) {
    gfx_path_fill_stroke(dc_of(mrb, self));
    return self;
}

// ---- ビットマップ ----
static const gfx_surface_t *src_of(mrb_state *mrb, mrb_value v) {
    const int t = target_of(mrb, v);
    const gfx_surface_t *s = gfx_sys_surface(t);
    if ((!s))
        mrb_raise(mrb, E_RUNTIME_ERROR, "the source surface is not available");
    return s;
}
static mrb_value
g_bitblt(mrb_state *mrb,
         mrb_value self) { // bitblt(dx, dy, w, h, src[, sx, sy, rop, key])
    const mrb_int argc = mrb_get_argc(mrb);
    const mrb_value *v = mrb_get_argv(mrb);
    if (((argc < 5) || (argc > 9)))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "dx, dy, w, h, src[, sx, sy, rop, key] are expected");
    gfx_dc_t *dc = dc_of(mrb, self);
    const gfx_surface_t *s = src_of(mrb, v[4]);
    const int32_t sx = (((argc > 5) ? rbm_num(mrb, v[5]) : 0)),
                  sy = (((argc > 6) ? rbm_num(mrb, v[6]) : 0));
    const unsigned rop =
        (((argc > 7) ? (unsigned)rbm_num(mrb, v[7]) : GFX_SRCCOPY));
    const int32_t key =
        ((((argc > 8) && (!mrb_nil_p(v[8]))) ? rbm_num(mrb, v[8]) : -1));
    gfx_bitblt(dc, rbm_num(mrb, v[0]), rbm_num(mrb, v[1]), rbm_num(mrb, v[2]),
               rbm_num(mrb, v[3]), s, sx, sy, rop, key);
    return self;
}
static mrb_value g_stretch_blt(
    mrb_state *mrb,
    mrb_value
        self) { // stretch_blt(dx, dy, dw, dh, src, sx, sy, sw, sh[, rop, key])
    const mrb_int argc = mrb_get_argc(mrb);
    const mrb_value *v = mrb_get_argv(mrb);
    if (((argc < 9) || (argc > 11)))
        mrb_raise(
            mrb, E_ARGUMENT_ERROR,
            "dx, dy, dw, dh, src, sx, sy, sw, sh[, rop, key] are expected");
    gfx_dc_t *dc = dc_of(mrb, self);
    const gfx_surface_t *s = src_of(mrb, v[4]);
    const unsigned rop =
        (((argc > 9) ? (unsigned)rbm_num(mrb, v[9]) : GFX_SRCCOPY));
    const int32_t key =
        ((((argc > 10) && (!mrb_nil_p(v[10]))) ? rbm_num(mrb, v[10]) : -1));
    gfx_stretch_blt(dc, rbm_num(mrb, v[0]), rbm_num(mrb, v[1]),
                    rbm_num(mrb, v[2]), rbm_num(mrb, v[3]), s,
                    rbm_num(mrb, v[5]), rbm_num(mrb, v[6]), rbm_num(mrb, v[7]),
                    rbm_num(mrb, v[8]), rop, key);
    return self;
}
static int32_t dib_stride(unsigned fmt, int32_t w, unsigned native_bytes) {
    switch (fmt) {
    case GFX_DIB_RGB888:
        return ((w * 3));
    case GFX_DIB_RGBA8888:
        return ((w * 4));
    case GFX_DIB_RGB565:
    case GFX_DIB_RGB555:
        return ((w * 2));
    case GFX_DIB_INDEX4:
        return (((w + 1) / 2));
    case GFX_DIB_INDEX1:
        return (((w + 7) / 8));
    case GFX_DIB_NATIVE:
        return ((w * (int32_t)native_bytes));
    default:
        return w;
    }
}
static mrb_value g_draw_dib(
    mrb_state *mrb,
    mrb_value
        self) { // draw_dib(dx, dy, dw, dh, bits, fmt, w, h[, palette, rop])
    const mrb_int argc = mrb_get_argc(mrb);
    const mrb_value *v = mrb_get_argv(mrb);
    if ((((argc < 8) || (argc > 10)) || (!mrb_string_p(v[4]))))
        mrb_raise(
            mrb, E_ARGUMENT_ERROR,
            "dx, dy, dw, dh, bits(String), fmt, w, h[, palette, rop] are expected");
    gfx_dc_t *dc = dc_of(mrb, self);
    const unsigned fmt = (unsigned)rbm_num(mrb, v[5]);
    const int32_t w = rbm_num(mrb, v[6]), h = rbm_num(mrb, v[7]);
    const int32_t stride =
        dib_stride(fmt, w, ((dc->s.fmt == GFX_FMT_RGB555) ? 2u : 1u));
    if (((((w <= 0) || (h <= 0)) || (fmt > GFX_DIB_NATIVE)) ||
         (((mrb_int)stride * h) > RSTRING_LEN(v[4]))))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "the String is shorter than w x h pixels");
    uint32_t *pal = NULL;
    unsigned npal = 0;
    if (((argc > 8) && mrb_array_p(v[8]))) {
        npal = (unsigned)RARRAY_LEN(v[8]);
        if ((npal > 256u))
            npal = 256u;
        pal = mrb_malloc(mrb, ((npal ? npal : 1u) * 4u));
        for (unsigned i = 0; (i < npal); (i++))
            pal[i] = (uint32_t)rbm_num(mrb, RARRAY_PTR(v[8])[i]);
    }
    const unsigned rop =
        (((argc > 9) ? (unsigned)rbm_num(mrb, v[9]) : GFX_SRCCOPY));
    gfx_draw_dib(dc, rbm_num(mrb, v[0]), rbm_num(mrb, v[1]), rbm_num(mrb, v[2]),
                 rbm_num(mrb, v[3]), RSTRING_PTR(v[4]), fmt, w, h, stride, pal,
                 npal, 0, 0, w, h, rop);
    mrb_free(mrb, pal);
    return self;
}

// ---- 文字 ----
static mrb_value g_font(
    mrb_state *mrb,
    mrb_value
        self) { // font(face = FONT_ROM, height = 16, weight = FW_NORMAL, flags = 0, escapement = 0)
    static const int32_t d[5] = {GFX_FONT_ROM, 16, GFX_FW_NORMAL, 0, 0};
    int32_t a[5];
    nums(mrb, 0, 5, a, d);
    const int t = target_of(mrb, self);
    (void)dc_of(mrb, self);
    gfx_sys_font(t, (unsigned)a[0], a[1], (unsigned)a[2], (unsigned)a[3],
                 (unsigned)a[4]);
    return self;
}
static mrb_value g_font_file(
    mrb_state *mrb,
    mrb_value self) { // font_file(path, height = 16, weight = FW_NORMAL, flags = 0, escapement = 0)
    const char *path;
    mrb_int height = 16, weight = GFX_FW_NORMAL, flags = 0, esc = 0;
    mrb_get_args(mrb, "z|iiii", (&path), (&height), (&weight), (&flags), (&esc));
    char abs[260];
    if ((!rbm_path_abs(path, abs, sizeof abs)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "bad path: %s", path);
    const char *why = NULL;
    const int rc = gfx_sys_font_file(
        target_of(mrb, self), abs, path, (int32_t)height, (unsigned)weight,
        (unsigned)flags, (unsigned)esc, (&why));
    if ((rc < 0))
        mrb_raisef(mrb, E_RUNTIME_ERROR, "%s: %s", path,
                   (why ? why : "cannot load the font"));
    return self;
}
static mrb_value g_text_color(
    mrb_state *mrb,
    mrb_value self) { // text_color(color, align = TA_LEFT | TA_TOP, extra = 0)
    int32_t a[3];
    nums(mrb, 1, 3, a, NULL);
    gfx_set_text(dc_of(mrb, self), (uint32_t)a[0], (unsigned)a[1], a[2]);
    return self;
}
static mrb_value g_text_out(mrb_state *mrb, mrb_value self) {
    mrb_int x, y;
    char *s;
    mrb_int n;
    mrb_get_args(mrb, "iis", (&x), (&y), (&s), (&n));
    gfx_text_out(dc_of(mrb, self), (int32_t)x, (int32_t)y, s, (uint32_t)n);
    return self;
}
static mrb_value g_ext_text_out(
    mrb_state *mrb,
    mrb_value self) { // ext_text_out(x, y, opt, [l,t,r,b] or nil, s[, dx])
    mrb_int x, y, opt;
    mrb_value rect, dxv = mrb_nil_value();
    char *s;
    mrb_int n;
    mrb_get_args(mrb, "iiios|o", (&x), (&y), (&opt), (&rect), (&s), (&n),
                 (&dxv));
    gfx_dc_t *dc = dc_of(mrb, self);
    int32_t r[4], *dx = NULL;
    const bool has_rect = ((mrb_array_p(rect) && (RARRAY_LEN(rect) >= 4)));
    if (has_rect)
        for (int i = 0; (i < 4); (i++))
            r[i] = rbm_num(mrb, RARRAY_PTR(rect)[i]);
    if (mrb_array_p(dxv)) {
        const mrb_int k = RARRAY_LEN(dxv);
        dx = mrb_malloc(mrb, ((size_t)(n + 1) * 4u));
        for (mrb_int i = 0; (i <= n); (i++))
            dx[i] =
                (((i < k) ? rbm_num(mrb, RARRAY_PTR(dxv)[i])
                          : (k ? rbm_num(mrb, RARRAY_PTR(dxv)[(k - 1)]) : 8)));
    }
    gfx_ext_text_out(dc, (int32_t)x, (int32_t)y, (unsigned)opt,
                     (has_rect ? r : NULL), s, (uint32_t)n, dx);
    mrb_free(mrb, dx);
    return self;
}
static mrb_value g_draw_text(
    mrb_state *mrb,
    mrb_value
        self) { // draw_text(s, l, t, r, b[, flags]) -> 高さ（CALCRECT は [l, t, r, b]）
    char *s;
    mrb_int n, l, t, r, b, flags = 0;
    mrb_get_args(mrb, "siiii|i", (&s), (&n), (&l), (&t), (&r), (&b), (&flags));
    int32_t rc[4] = {(int32_t)l, (int32_t)t, (int32_t)r, (int32_t)b};
    const int32_t h =
        gfx_draw_text(dc_of(mrb, self), s, (uint32_t)n, rc, (unsigned)flags);
    if ((flags & GFX_DT_CALCRECT)) {
        mrb_value a = mrb_ary_new_capa(mrb, 4);
        for (int i = 0; (i < 4); (i++))
            mrb_ary_push(mrb, a, mrb_fixnum_value(rc[i]));
        return a;
    }
    return mrb_fixnum_value(h);
}
static mrb_value g_text_extent(mrb_state *mrb, mrb_value self) {
    char *s;
    mrb_int n;
    mrb_get_args(mrb, "s", (&s), (&n));
    int32_t w = 0, h = 0;
    gfx_text_extent(dc_of(mrb, self), s, (uint32_t)n, (&w), (&h));
    mrb_value a = mrb_ary_new_capa(mrb, 2);
    mrb_ary_push(mrb, a, mrb_fixnum_value(w));
    mrb_ary_push(mrb, a, mrb_fixnum_value(h));
    return a;
}

// ---- Machine::Image ----
static mrb_value img_wrap(mrb_state *mrb, int id);
// save(path, quality = 0, kind = 拡張子から): 描く面をファイルへ（2026-12-05）
static mrb_value g_save(mrb_state *mrb, mrb_value self) {
    const char *path;
    mrb_int q = 0, kind = -1;
    mrb_get_args(mrb, "z|ii", (&path), (&q), (&kind));
    char abs[260];
    if ((!rbm_path_abs(path, abs, sizeof abs)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "bad path: %s", path);
    const char *why = NULL;
    if ((gfx_sys_image_save(target_of(mrb, self), abs, (int)kind, (int)q, 0, 0, 0, 0, (&why)) < 0))
        mrb_raisef(mrb, E_RUNTIME_ERROR, "%s: %s", path, (why ? why : "cannot save the image"));
    return self;
}
// 変形は新しい Machine::Image を返す（元はそのまま）
static mrb_value i_xf(mrb_state *mrb, mrb_value self, unsigned op, int32_t a, int32_t b, int32_t c,
                      int32_t d) {
    const int id = gfx_sys_image_xform(target_of(mrb, self), op, a, b, c, d);
    if ((id == -2))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "bad transform arguments");
    return img_wrap(mrb, id);
}
static mrb_value i_rotate(mrb_state *mrb, mrb_value self) { // rotate(90 | 180 | 270)、時計回り
    mrb_int deg;
    mrb_get_args(mrb, "i", (&deg));
    deg = ((deg % 360) + 360) % 360;
    if ((deg != 90) && (deg != 180) && (deg != 270))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "rotate takes 90, 180 or 270");
    return i_xf(mrb, self, (deg == 90) ? GFX_XF_ROT90 : ((deg == 180) ? GFX_XF_ROT180 : GFX_XF_ROT270),
                0, 0, 0, 0);
}
static mrb_value i_flip_h(mrb_state *mrb, mrb_value self) {
    return i_xf(mrb, self, GFX_XF_FLIP_H, 0, 0, 0, 0);
}
static mrb_value i_flip_v(mrb_state *mrb, mrb_value self) {
    return i_xf(mrb, self, GFX_XF_FLIP_V, 0, 0, 0, 0);
}
static mrb_value i_crop(mrb_state *mrb, mrb_value self) {
    int32_t a[4];
    nums(mrb, 4, 4, a, NULL);
    return i_xf(mrb, self, GFX_XF_CROP, a[0], a[1], a[2], a[3]);
}
static mrb_value i_resize(mrb_state *mrb, mrb_value self) {
    int32_t a[2];
    nums(mrb, 2, 2, a, NULL);
    return i_xf(mrb, self, GFX_XF_RESIZE, a[0], a[1], 0, 0);
}
static mrb_value i_orient(mrb_state *mrb, mrb_value self) {
    int32_t a[1];
    nums(mrb, 1, 1, a, NULL);
    return i_xf(mrb, self, GFX_XF_ORIENT, a[0], 0, 0, 0);
}
static void hset_s(mrb_state *mrb, mrb_value h, const char *k, const char *v) {
    mrb_hash_set(mrb, h, mrb_str_new_cstr(mrb, k), mrb_str_new_cstr(mrb, v));
}
static void hset_i(mrb_state *mrb, mrb_value h, const char *k, mrb_int v) {
    mrb_hash_set(mrb, h, mrb_str_new_cstr(mrb, k), mrb_fixnum_value(v));
}
static void hset_f(mrb_state *mrb, mrb_value h, const char *k, uint32_t num, uint32_t den) {
    mrb_hash_set(mrb, h, mrb_str_new_cstr(mrb, k),
                 den ? mrb_float_value(mrb, (mrb_float)num / (mrb_float)den) : mrb_nil_value());
}
// Machine::Image.exif(path): Hash か nil（EXIF が無い）
static mrb_value i_exif(mrb_state *mrb, mrb_value self) {
    (void)self;
    const char *path;
    mrb_get_args(mrb, "z", (&path));
    char abs[260];
    if ((!rbm_path_abs(path, abs, sizeof abs)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "bad path: %s", path);
    gfx_exif_t e;
    if ((gfx_sys_image_exif(abs, (&e)) < 0))
        mrb_raisef(mrb, E_RUNTIME_ERROR, "%s: cannot read the file", path);
    if ((!e.present))
        return mrb_nil_value();
    mrb_value h = mrb_hash_new(mrb);
    hset_i(mrb, h, "orientation", e.orientation);
    hset_s(mrb, h, "make", e.make);
    hset_s(mrb, h, "model", e.model);
    hset_s(mrb, h, "software", e.software);
    hset_s(mrb, h, "datetime", e.datetime);
    hset_s(mrb, h, "datetime_original", e.datetime_original);
    hset_f(mrb, h, "exposure", e.exposure_num, e.exposure_den);
    hset_f(mrb, h, "fnumber", e.fnumber_num, e.fnumber_den);
    hset_f(mrb, h, "focal", e.focal_num, e.focal_den);
    hset_i(mrb, h, "iso", e.iso);
    hset_i(mrb, h, "flash", e.flash);
    hset_i(mrb, h, "width", e.width);
    hset_i(mrb, h, "height", e.height);
    if ((e.has_gps)) {
        mrb_hash_set(mrb, h, mrb_str_new_cstr(mrb, "latitude"),
                     mrb_float_value(mrb, (mrb_float)e.latitude_e7 / 1e7));
        mrb_hash_set(mrb, h, mrb_str_new_cstr(mrb, "longitude"),
                     mrb_float_value(mrb, (mrb_float)e.longitude_e7 / 1e7));
        mrb_hash_set(mrb, h, mrb_str_new_cstr(mrb, "altitude"),
                     mrb_float_value(mrb, (mrb_float)e.altitude_cm / 100.0));
    }
    return h;
}
static mrb_value img_wrap(mrb_state *mrb, int id) {
    if ((id < 0))
        mrb_raise(mrb, E_RUNTIME_ERROR,
                  ((id == -1) ? "not enough memory for the image"
                              : "bad image size"));
    mrb_value o = mrb_obj_new(mrb, c_img, 0, NULL);
    mrb_iv_set(mrb, o, mrb_intern_lit(mrb, "@id"), mrb_fixnum_value(id));
    return o;
}
static mrb_value
i_new(mrb_state *mrb,
      mrb_value self) { // Machine::Image.create(w, h, fmt = FMT_RGB555)
    (void)self;
    int32_t a[3];
    nums(mrb, 2, 3, a, NULL);
    return img_wrap(mrb, gfx_sys_image_new(a[0], a[1], (unsigned)a[2]));
}
static mrb_value
i_load(mrb_state *mrb,
       mrb_value self) { // Machine::Image.load(path, fmt = FMT_RGB555)
    (void)self;
    const char *path;
    mrb_int fmt = GFX_FMT_RGB555;
    mrb_get_args(mrb, "z|i", (&path), (&fmt));
    char abs[260];
    if ((!rbm_path_abs(path, abs, sizeof abs)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "bad path: %s", path);
    const char *why = NULL;
    const int id = gfx_sys_image_load(abs, (unsigned)fmt, (&why));
    if ((id < 0))
        mrb_raisef(mrb, E_RUNTIME_ERROR, "%s: %s", path,
                   (why ? why : "cannot load the image"));
    return img_wrap(mrb, id);
}
static mrb_value i_free(mrb_state *mrb, mrb_value self) {
    const mrb_value v = mrb_iv_get(mrb, self, mrb_intern_lit(mrb, "@id"));
    if (mrb_integer_p(v))
        gfx_sys_image_free((int)mrb_integer(v));
    mrb_iv_set(mrb, self, mrb_intern_lit(mrb, "@id"), mrb_nil_value());
    return mrb_nil_value();
}
static mrb_value i_dim(mrb_state *mrb, mrb_value self, int which) {
    int32_t w = 0, h = 0;
    unsigned fmt = 0;
    if ((!gfx_sys_image_size(target_of(mrb, self), (&w), (&h), (&fmt))))
        mrb_raise(mrb, E_RUNTIME_ERROR, "the image is freed");
    return mrb_fixnum_value(
        ((which == 0) ? w : ((which == 1) ? h : (mrb_int)fmt)));
}
static mrb_value i_width(mrb_state *mrb, mrb_value self) {
    return i_dim(mrb, self, 0);
}
static mrb_value i_height(mrb_state *mrb, mrb_value self) {
    return i_dim(mrb, self, 1);
}
static mrb_value i_format(mrb_state *mrb, mrb_value self) {
    return i_dim(mrb, self, 2);
}
static mrb_value i_pset(mrb_state *mrb, mrb_value self) {
    int32_t a[3];
    nums(mrb, 3, 3, a, NULL);
    gfx_pset(dc_of(mrb, self), a[0], a[1], (uint32_t)a[2]);
    return self;
}
static mrb_value i_pget(mrb_state *mrb, mrb_value self) {
    int32_t a[2];
    nums(mrb, 2, 2, a, NULL);
    const int32_t v = gfx_pget(dc_of(mrb, self), a[0], a[1]);
    return (((v < 0) ? mrb_nil_value() : mrb_fixnum_value(v)));
}
static mrb_value i_clear(mrb_state *mrb, mrb_value self) {
    int32_t a[1];
    nums(mrb, 0, 1, a, NULL);
    gfx_dc_t *dc = dc_of(mrb, self);
    const uint8_t r = dc->rop2;
    const int32_t c0 = dc->clip_x0, c1 = dc->clip_y0, c2 = dc->clip_x1,
                  c3 = dc->clip_y1;
    dc->rop2 = GFX_ROP2_COPY;
    gfx_set_clip(dc, 0, 0, 0, 0);
    gfx_fill_rect(dc, 0, 0, dc->s.w, dc->s.h, (uint32_t)a[0]);
    dc->rop2 = r;
    dc->clip_x0 = c0;
    dc->clip_y0 = c1;
    dc->clip_x1 = c2;
    dc->clip_y1 = c3;
    return self;
}

static void define_drawing(mrb_state *mrb, struct RClass *k) {
    static const struct {
        const char *n;
        mrb_func_t f;
        mrb_aspec a;
    } m[] = {
        {"reset_drawing", g_reset, MRB_ARGS_NONE()},
        {"rgb", g_rgb, MRB_ARGS_REQ(3)},
        {"pen", g_pen, MRB_ARGS_ARG(1, 2)},
        {"pen_ext", g_pen_ext, MRB_ARGS_REQ(2)},
        {"brush", g_brush, MRB_ARGS_ARG(1, 1)},
        {"bk", g_bk, MRB_ARGS_ARG(1, 1)},
        {"rop2", g_rop2, MRB_ARGS_REQ(1)},
        {"fill_rule", g_fill_rule, MRB_ARGS_REQ(1)},
        {"aa", g_aa, MRB_ARGS_REQ(1)},
        {"text_alpha", g_text_alpha, MRB_ARGS_ARG(1, 1)},
        {"text_outline", g_text_outline, MRB_ARGS_ARG(1, 1)},
        {"text_shadow", g_text_shadow, MRB_ARGS_ARG(3, 1)},
        {"text_texture", g_text_texture, MRB_ARGS_ARG(1, 2)},
        {"text_rotate", g_text_rotate, MRB_ARGS_REQ(1)},
        {"clip", g_clip, MRB_ARGS_OPT(4)},
        {"matrix", g_matrix, MRB_ARGS_REQ(6)},
        {"concat", g_concat, MRB_ARGS_REQ(6)},
        {"reset_matrix", g_reset_matrix, MRB_ARGS_NONE()},
        {"get_matrix", g_get_matrix, MRB_ARGS_NONE()},
        {"move_to", g_move_to, MRB_ARGS_REQ(2)},
        {"line_to", g_line_to, MRB_ARGS_REQ(2)},
        {"polyline", g_polyline, MRB_ARGS_REQ(1)},
        {"polyline_to", g_polyline_to, MRB_ARGS_REQ(1)},
        {"poly_bezier", g_poly_bezier, MRB_ARGS_REQ(1)},
        {"poly_bezier_to", g_poly_bezier_to, MRB_ARGS_REQ(1)},
        {"arc", g_arc, MRB_ARGS_REQ(8)},
        {"arc_to", g_arc_to, MRB_ARGS_REQ(8)},
        {"angle_arc", g_angle_arc, MRB_ARGS_REQ(5)},
        {"rectangle", g_rectangle, MRB_ARGS_REQ(4)},
        {"round_rect", g_round_rect, MRB_ARGS_REQ(6)},
        {"ellipse", g_ellipse, MRB_ARGS_REQ(4)},
        {"polygon", g_polygon, MRB_ARGS_REQ(1)},
        {"poly_polygon", g_poly_polygon, MRB_ARGS_REQ(1)},
        {"pie", g_pie, MRB_ARGS_REQ(8)},
        {"chord", g_chord, MRB_ARGS_REQ(8)},
        {"begin_path", g_begin_path, MRB_ARGS_NONE()},
        {"end_path", g_end_path, MRB_ARGS_NONE()},
        {"path_move_to", g_path_move_to, MRB_ARGS_REQ(2)},
        {"path_line_to", g_path_line_to, MRB_ARGS_REQ(2)},
        {"path_quad_to", g_path_quad_to, MRB_ARGS_REQ(4)},
        {"path_cubic_to", g_path_cubic_to, MRB_ARGS_REQ(6)},
        {"path_arc", g_path_arc, MRB_ARGS_REQ(5)},
        {"close_path", g_close_path, MRB_ARGS_NONE()},
        {"fill_path", g_fill_path, MRB_ARGS_NONE()},
        {"stroke_path", g_stroke_path, MRB_ARGS_NONE()},
        {"fill_stroke_path", g_fill_stroke_path, MRB_ARGS_NONE()},
        {"bitblt", g_bitblt, MRB_ARGS_ARG(5, 4)},
        {"stretch_blt", g_stretch_blt, MRB_ARGS_ARG(9, 2)},
        {"draw_dib", g_draw_dib, MRB_ARGS_ARG(8, 2)},
        {"font", g_font, MRB_ARGS_OPT(5)},
        {"font_file", g_font_file, MRB_ARGS_ARG(1, 4)},
        {"text_color", g_text_color, MRB_ARGS_ARG(1, 2)},
        {"text_out", g_text_out, MRB_ARGS_REQ(3)},
        {"ext_text_out", g_ext_text_out, MRB_ARGS_ARG(5, 1)},
        {"draw_text", g_draw_text, MRB_ARGS_ARG(5, 1)},
        {"text_extent", g_text_extent, MRB_ARGS_REQ(1)},
        {"save", g_save, MRB_ARGS_ARG(1, 2)},
    };
    for (unsigned i = 0; (i < (sizeof m / sizeof m[0])); (i++))
        mrb_define_method(mrb, k, m[i].n, m[i].f, m[i].a);
}

void rbmachine_gfx_init(mrb_state *mrb, struct RClass *machine,
                        struct RClass *fb, struct RClass *bm) {
    c_fb = fb;
    c_bm = bm;
    c_img = mrb_define_class_under(mrb, machine, "Image", mrb->object_class);
    define_drawing(mrb, fb);
    define_drawing(mrb, bm);
    define_drawing(mrb, c_img);
    mrb_define_class_method(mrb, c_img, "new", i_new, MRB_ARGS_ARG(2, 1));
    mrb_define_class_method(mrb, c_img, "create", i_new, MRB_ARGS_ARG(2, 1));
    mrb_define_class_method(mrb, c_img, "load", i_load, MRB_ARGS_ARG(1, 1));
    mrb_define_method(mrb, c_img, "free", i_free, MRB_ARGS_NONE());
    mrb_define_method(mrb, c_img, "width", i_width, MRB_ARGS_NONE());
    mrb_define_method(mrb, c_img, "height", i_height, MRB_ARGS_NONE());
    mrb_define_method(mrb, c_img, "format", i_format, MRB_ARGS_NONE());
    mrb_define_method(mrb, c_img, "pset", i_pset, MRB_ARGS_REQ(3));
    mrb_define_method(mrb, c_img, "pget", i_pget, MRB_ARGS_REQ(2));
    mrb_define_method(mrb, c_img, "clear", i_clear, MRB_ARGS_OPT(1));
    mrb_define_class_method(mrb, c_img, "exif", i_exif, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, c_img, "rotate", i_rotate, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, c_img, "flip_h", i_flip_h, MRB_ARGS_NONE());
    mrb_define_method(mrb, c_img, "flip_v", i_flip_v, MRB_ARGS_NONE());
    mrb_define_method(mrb, c_img, "crop", i_crop, MRB_ARGS_REQ(4));
    mrb_define_method(mrb, c_img, "resize", i_resize, MRB_ARGS_REQ(2));
    mrb_define_method(mrb, c_img, "orient", i_orient, MRB_ARGS_REQ(1));
    static const struct {
        const char *n;
        mrb_int v;
    } k[] = {
        {"FMT_RGB555", GFX_FMT_RGB555},
        {"FMT_CLUT8", GFX_FMT_CLUT8},
        {"FMT_CLUT4", GFX_FMT_CLUT4},
        {"LOAD_NO_ORIENT", GFX_LOAD_NO_ORIENT},
        {"SAVE_PNG", GFX_SAVE_PNG},
        {"SAVE_JPEG", GFX_SAVE_JPEG},
        {"SAVE_GIF", GFX_SAVE_GIF},
        {"SAVE_TIFF", GFX_SAVE_TIFF},
        {"SAVE_WEBP", GFX_SAVE_WEBP},
        {"SAVE_BMP", GFX_SAVE_BMP},
        {"PS_SOLID", GFX_PS_SOLID},
        {"PS_DASH", GFX_PS_DASH},
        {"PS_DOT", GFX_PS_DOT},
        {"PS_DASHDOT", GFX_PS_DASHDOT},
        {"PS_DASHDOTDOT", GFX_PS_DASHDOTDOT},
        {"PS_NULL", GFX_PS_NULL},
        {"CAP_ROUND", GFX_CAP_ROUND},
        {"CAP_SQUARE", GFX_CAP_SQUARE},
        {"CAP_FLAT", GFX_CAP_FLAT},
        {"JOIN_ROUND", GFX_JOIN_ROUND},
        {"JOIN_BEVEL", GFX_JOIN_BEVEL},
        {"JOIN_MITER", GFX_JOIN_MITER},
        {"BS_SOLID", GFX_BS_SOLID},
        {"BS_NULL", GFX_BS_NULL},
        {"BS_HORIZONTAL", GFX_BS_HORIZONTAL},
        {"BS_VERTICAL", GFX_BS_VERTICAL},
        {"BS_FDIAGONAL", GFX_BS_FDIAGONAL},
        {"BS_BDIAGONAL", GFX_BS_BDIAGONAL},
        {"BS_CROSS", GFX_BS_CROSS},
        {"BS_DIAGCROSS", GFX_BS_DIAGCROSS},
        {"BK_TRANSPARENT", GFX_BK_TRANSPARENT},
        {"BK_OPAQUE", GFX_BK_OPAQUE},
        {"R2_COPYPEN", GFX_ROP2_COPY},
        {"R2_XORPEN", GFX_ROP2_XOR},
        {"R2_MERGEPEN", GFX_ROP2_OR},
        {"R2_MASKPEN", GFX_ROP2_AND},
        {"R2_NOT", GFX_ROP2_NOT},
        {"R2_NOTCOPYPEN", GFX_ROP2_NOTCOPY},
        {"FILL_NONZERO", GFX_FILL_NONZERO},
        {"FILL_EVENODD", GFX_FILL_EVENODD},
        {"SRCCOPY", GFX_SRCCOPY},
        {"SRCPAINT", GFX_SRCPAINT},
        {"SRCAND", GFX_SRCAND},
        {"SRCINVERT", GFX_SRCINVERT},
        {"NOTSRCCOPY", GFX_NOTSRCCOPY},
        {"DSTINVERT", GFX_DSTINVERT},
        {"BLACKNESS", GFX_BLACKNESS},
        {"WHITENESS", GFX_WHITENESS},
        {"DIB_RGB888", GFX_DIB_RGB888},
        {"DIB_RGBA8888", GFX_DIB_RGBA8888},
        {"DIB_RGB565", GFX_DIB_RGB565},
        {"DIB_RGB555", GFX_DIB_RGB555},
        {"DIB_GRAY8", GFX_DIB_GRAY8},
        {"DIB_INDEX8", GFX_DIB_INDEX8},
        {"DIB_INDEX4", GFX_DIB_INDEX4},
        {"DIB_INDEX1", GFX_DIB_INDEX1},
        {"DIB_NATIVE", GFX_DIB_NATIVE},
        {"FONT_ROM", GFX_FONT_ROM},
        {"FONT_8X8", GFX_FONT_8X8},
        {"FW_NORMAL", GFX_FW_NORMAL},
        {"FW_BOLD", GFX_FW_BOLD},
        {"FF_ITALIC", GFX_FF_ITALIC},
        {"FF_UNDERLINE", GFX_FF_UNDERLINE},
        {"FF_STRIKEOUT", GFX_FF_STRIKEOUT},
        {"TA_LEFT", GFX_TA_LEFT},
        {"TA_CENTER", GFX_TA_CENTER},
        {"TA_RIGHT", GFX_TA_RIGHT},
        {"TA_TOP", GFX_TA_TOP},
        {"TA_BASELINE", GFX_TA_BASELINE},
        {"TA_BOTTOM", GFX_TA_BOTTOM},
        {"ETO_OPAQUE", GFX_ETO_OPAQUE},
        {"ETO_CLIPPED", GFX_ETO_CLIPPED},
        {"DT_LEFT", GFX_DT_LEFT},
        {"DT_CENTER", GFX_DT_CENTER},
        {"DT_RIGHT", GFX_DT_RIGHT},
        {"DT_TOP", GFX_DT_TOP},
        {"DT_VCENTER", GFX_DT_VCENTER},
        {"DT_BOTTOM", GFX_DT_BOTTOM},
        {"DT_WORDBREAK", GFX_DT_WORDBREAK},
        {"DT_SINGLELINE", GFX_DT_SINGLELINE},
        {"DT_NOCLIP", GFX_DT_NOCLIP},
        {"DT_CALCRECT", GFX_DT_CALCRECT},
    };
    for (unsigned i = 0; (i < (sizeof k / sizeof k[0])); (i++))
        mrb_define_const(mrb, machine, k[i].n, mrb_fixnum_value(k[i].v));
}
