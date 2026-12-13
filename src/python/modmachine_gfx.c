// FB のプリミティブ描画（src/gfx/、SPEC_gfx.md）の MicroPython の口（2026-11-13）。
// machine._gfx(描く先, 番号, 引数...) の 1 つの関数で受け、prelude.py の _Gfx（FrameBuffer・Bitmap・Image の元）が
// Ruby と同じ名前のメソッドにする（番号は prelude.py の _G_* と同じ）。点の並びは [x0, y0, ...] か [(x0, y0), ...]、
// パスの座標・行列・角度は float でよい。
#include "py/runtime.h"
#include "py/objtuple.h"
#include "py/objlist.h"
#include "py/objstr.h"
#include "gfx/gfx_sys.h"
#include "pyrun.h"
#include <string.h>

enum {
    G_RESET = 0,
    G_RGB,
    G_PEN,
    G_PEN_EXT,
    G_BRUSH,
    G_BK,
    G_ROP2,
    G_FILL_RULE,
    G_AA,
    G_CLIP,
    G_MATRIX,
    G_CONCAT,
    G_RESET_MATRIX,
    G_GET_MATRIX,
    G_MOVE_TO = 20,
    G_LINE_TO,
    G_POLYLINE,
    G_POLYLINE_TO,
    G_POLY_BEZIER,
    G_POLY_BEZIER_TO,
    G_ARC,
    G_ARC_TO,
    G_ANGLE_ARC,
    G_RECTANGLE = 30,
    G_ROUND_RECT,
    G_ELLIPSE,
    G_POLYGON,
    G_POLY_POLYGON,
    G_PIE,
    G_CHORD,
    G_BEGIN_PATH = 40,
    G_END_PATH,
    G_PATH_MOVE_TO,
    G_PATH_LINE_TO,
    G_PATH_QUAD_TO,
    G_PATH_CUBIC_TO,
    G_PATH_ARC,
    G_CLOSE_PATH,
    G_FILL_PATH,
    G_STROKE_PATH,
    G_FILL_STROKE_PATH,
    G_BITBLT = 60,
    G_STRETCH_BLT,
    G_DRAW_DIB,
    G_FONT = 70,
    G_TEXT_COLOR,
    G_TEXT_OUT,
    G_EXT_TEXT_OUT,
    G_DRAW_TEXT,
    G_TEXT_EXTENT,
    G_FONT_FILE = 76,
    G_IMAGE_NEW = 80,
    G_IMAGE_LOAD,
    G_IMAGE_FREE,
    G_IMAGE_INFO,
    G_PSET,
    G_PGET,
    G_IMAGE_CLEAR,
    G_TEXT_ALPHA, // 87（末尾に足す。番号を動かさない）
    G_TEXT_OUTLINE, // 88
    G_TEXT_SHADOW, // 89
    G_TEXT_TEXTURE, // 90
    G_TEXT_ROTATE, // 91
    G_IMAGE_SAVE,  // 92（2026-12-05）
    G_IMAGE_EXIF,  // 93
    G_IMAGE_XFORM, // 94
};

static int32_t I(const mp_obj_t *a, size_t n, size_t i, int32_t def) {
    return ((((i < n) && (a[i] != mp_const_none))
                 ? (int32_t)mp_obj_get_int(a[i])
                 : def));
}
static mp_float_t F(const mp_obj_t *a, size_t n, size_t i) {
    return (((i < n) ? mp_obj_get_float(a[i]) : 0));
}
static int32_t FX(const mp_obj_t *a, size_t n, size_t i) {
    const mp_float_t v = F(a, n, i);
    return (int32_t)((v * 256) + ((v >= 0) ? 0.5 : -0.5));
}

// 点の並び（平らか、対の並び）を (x, y) の対へ。m_new で取るので m_del で返す
static int32_t *points(mp_obj_t o, size_t *np) {
    size_t len;
    mp_obj_t *items;
    mp_obj_get_array(o, (&len), (&items));
    const bool pairs =
        (((len > 0) && (mp_obj_is_type(items[0], (&mp_type_tuple)) ||
                        mp_obj_is_type(items[0], (&mp_type_list)))));
    const size_t n = ((pairs ? len : (len / 2u)));
    if (((!pairs) && (len & 1u)))
        mp_raise_ValueError(MP_ERROR_TEXT("the points need x and y"));
    if ((n > 65536u))
        mp_raise_ValueError(MP_ERROR_TEXT("too many points"));
    int32_t *xy = m_new(int32_t, ((n ? n : 1u) * 2u));
    for (size_t i = 0; (i < n); (i++)) {
        if (pairs) {
            size_t pl;
            mp_obj_t *pi;
            mp_obj_get_array(items[i], (&pl), (&pi));
            if ((pl < 2u)) {
                m_del(int32_t, xy, ((n ? n : 1u) * 2u));
                mp_raise_ValueError(MP_ERROR_TEXT("a point is (x, y)"));
            }
            xy[(i * 2u)] = (int32_t)mp_obj_get_int(pi[0]);
            xy[((i * 2u) + 1u)] = (int32_t)mp_obj_get_int(pi[1]);
        } else {
            xy[(i * 2u)] = (int32_t)mp_obj_get_int(items[(i * 2u)]);
            xy[((i * 2u) + 1u)] =
                (int32_t)mp_obj_get_int(items[((i * 2u) + 1u)]);
        }
    }
    *np = n;
    return xy;
}
#define PTS(xy) ((const gfx_point_t *)(const void *)(xy))
static gfx_dc_t *dc_of(int t) {
    gfx_dc_t *dc = gfx_sys_dc(t);
    if ((!dc))
        mp_raise_msg((&mp_type_RuntimeError),
                     ((t == GFX_T_BM)
                          ? MP_ERROR_TEXT(
                                "the bitmap is not open (use machine.mode = 7)")
                          : MP_ERROR_TEXT("this surface is not available")));
    return dc;
}
static const gfx_surface_t *src_of(int t) {
    const gfx_surface_t *s = gfx_sys_surface(t);
    if ((!s))
        mp_raise_msg((&mp_type_RuntimeError),
                     MP_ERROR_TEXT("the source surface is not available"));
    return s;
}
static int32_t dib_stride(unsigned fmt, int32_t w, unsigned nb) {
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
        return ((w * (int32_t)nb));
    default:
        return w;
    }
}

// gfx の口を組ごとに分けた関数。受け持たない op なら MP_OBJ_NULL を返す
typedef mp_obj_t (*gfx_op_fn_t)(int t, gfx_dc_t *dc, int op,
                                 const mp_obj_t *a, size_t n);

// 画像の番号だけで済む口（描く先を使わない）
static mp_obj_t gfx_op_image(int t, gfx_dc_t *dc, int op, const mp_obj_t *a,
                             size_t n) {
    (void)t;
    (void)dc;
    (void)n;
    switch (op) {
    case G_RESET:
        gfx_sys_reset(t);
        return mp_const_none;
    case G_IMAGE_NEW: {
        const int id = gfx_sys_image_new(I(a, n, 0, 0), I(a, n, 1, 0),
                                         (unsigned)I(a, n, 2, GFX_FMT_RGB555));
        if ((id < 0))
            mp_raise_msg((&mp_type_MemoryError),
                         ((id == -1)
                              ? MP_ERROR_TEXT("not enough memory for the image")
                              : MP_ERROR_TEXT("bad image size")));
        return mp_obj_new_int(id);
    }
    case G_IMAGE_LOAD: {
        char abs[260];
        const char *path = mp_obj_str_get_str(a[0]);
        if ((!py_path_abs(path, abs, sizeof abs)))
            mp_raise_ValueError(MP_ERROR_TEXT("bad path"));
        const char *why = NULL;
        const int id = gfx_sys_image_load(
            abs, (unsigned)I(a, n, 1, GFX_FMT_RGB555), (&why));
        if ((id < 0))
            mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s: %s"), path,
                              (why ? why : "cannot load the image"));
        return mp_obj_new_int(id);
    }
    case G_IMAGE_SAVE: { // save(path, quality=0, kind=-1): 描く面をファイルへ
        char abs[260];
        const char *path = mp_obj_str_get_str(a[0]);
        if ((!py_path_abs(path, abs, sizeof abs)))
            mp_raise_ValueError(MP_ERROR_TEXT("bad path"));
        const char *why = NULL;
        if ((gfx_sys_image_save(t, abs, I(a, n, 2, -1), I(a, n, 1, 0), 0, 0, 0, 0, (&why)) < 0))
            mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s: %s"), path,
                              (why ? why : "cannot save the image"));
        return mp_const_none;
    }
    case G_IMAGE_EXIF: { // Image.exif(path): dict か None
        char abs[260];
        const char *path = mp_obj_str_get_str(a[0]);
        if ((!py_path_abs(path, abs, sizeof abs)))
            mp_raise_ValueError(MP_ERROR_TEXT("bad path"));
        gfx_exif_t e;
        if ((gfx_sys_image_exif(abs, (&e)) < 0))
            mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s: cannot read the file"), path);
        if ((!e.present))
            return mp_const_none;
        mp_obj_t d = mp_obj_new_dict(16);
#define DS(k, v) mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(qstr_from_str(k)), mp_obj_new_str((v), strlen(v)))
#define DI(k, v) mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(qstr_from_str(k)), mp_obj_new_int((mp_int_t)(v)))
#define DF(k, nu, de)                                                                              \
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(qstr_from_str(k)),                                        \
                      (de) ? mp_obj_new_float((mp_float_t)(nu) / (mp_float_t)(de)) : mp_const_none)
        DI("orientation", e.orientation);
        DS("make", e.make);
        DS("model", e.model);
        DS("software", e.software);
        DS("datetime", e.datetime);
        DS("datetime_original", e.datetime_original);
        DF("exposure", e.exposure_num, e.exposure_den);
        DF("fnumber", e.fnumber_num, e.fnumber_den);
        DF("focal", e.focal_num, e.focal_den);
        DI("iso", e.iso);
        DI("flash", e.flash);
        DI("width", e.width);
        DI("height", e.height);
        if ((e.has_gps)) {
            DF("latitude", e.latitude_e7, 10000000);
            DF("longitude", e.longitude_e7, 10000000);
            DF("altitude", e.altitude_cm, 100);
        }
#undef DS
#undef DI
#undef DF
        return d;
    }
    case G_IMAGE_XFORM: { // 変形した新しい画像の番号
        const int id = gfx_sys_image_xform(t, (unsigned)I(a, n, 0, 0), I(a, n, 1, 0), I(a, n, 2, 0),
                                           I(a, n, 3, 0), I(a, n, 4, 0));
        if ((id == -1))
            mp_raise_msg((&mp_type_MemoryError), MP_ERROR_TEXT("not enough memory for the image"));
        if ((id < 0))
            mp_raise_ValueError(MP_ERROR_TEXT("bad transform arguments"));
        return mp_obj_new_int(id);
    }
    case G_IMAGE_FREE:
        gfx_sys_image_free(t);
        return mp_const_none;
    case G_IMAGE_INFO: {
        int32_t w = 0, h = 0;
        unsigned f = 0;
        if ((!gfx_sys_image_size(t, (&w), (&h), (&f))))
            mp_raise_msg((&mp_type_RuntimeError),
                         MP_ERROR_TEXT("the image is freed"));
        mp_obj_t r[3] = {mp_obj_new_int(w), mp_obj_new_int(h),
                         mp_obj_new_int((mp_int_t)f)};
        return mp_obj_new_tuple(3, r);
    }
    default:
        return MP_OBJ_NULL;
    }
    return mp_const_none;
}

// ペン・ブラシ・文字の飾り・切り抜き・変換行列
static mp_obj_t gfx_op_state(int t, gfx_dc_t *dc, int op, const mp_obj_t *a,
                             size_t n) {
    (void)t;
    (void)dc;
    (void)n;
    switch (op) {
    case G_RGB:
        return mp_obj_new_int((mp_int_t)gfx_rgb(
            (&dc->s), (unsigned)I(a, n, 0, 0), (unsigned)I(a, n, 1, 0),
            (unsigned)I(a, n, 2, 0)));
    case G_PEN:
        gfx_set_pen(dc, (uint32_t)I(a, n, 0, 0), (unsigned)I(a, n, 1, 1),
                    (unsigned)I(a, n, 2, GFX_PS_SOLID));
        break;
    case G_PEN_EXT:
        gfx_set_pen_ext(dc, (unsigned)I(a, n, 0, 0), (unsigned)I(a, n, 1, 0));
        break;
    case G_BRUSH:
        gfx_set_brush(dc, (uint32_t)I(a, n, 0, 0),
                      (unsigned)I(a, n, 1, GFX_BS_SOLID));
        break;
    case G_BK:
        gfx_set_bk(dc, (unsigned)I(a, n, 0, 0), (uint32_t)I(a, n, 1, 0));
        break;
    case G_ROP2:
        gfx_set_rop2(dc, (unsigned)I(a, n, 0, 0));
        break;
    case G_FILL_RULE:
        gfx_set_fill_rule(dc, (unsigned)I(a, n, 0, 0));
        break;
    case G_AA:
        gfx_set_aa(dc, ((n > 0) && mp_obj_is_true(a[0])));
        break;
    case G_TEXT_ALPHA:
        gfx_set_text_alpha(dc, (unsigned)I(a, n, 0, 255),
                           (unsigned)I(a, n, 1, 255));
        break;
    case G_TEXT_OUTLINE:
        gfx_set_text_outline(dc, (uint32_t)I(a, n, 0, 0),
                             (unsigned)I(a, n, 1, 1));
        break;
    case G_TEXT_SHADOW:
        gfx_set_text_shadow(dc, (uint32_t)I(a, n, 0, 0), I(a, n, 1, 0),
                            I(a, n, 2, 0), (unsigned)I(a, n, 3, 255));
        break;
    case G_TEXT_TEXTURE:
        gfx_set_text_texture(dc, gfx_sys_image(I(a, n, 0, 0)),
                             (unsigned)I(a, n, 1, 100), I(a, n, 2, 0));
        break;
    case G_TEXT_ROTATE:
        gfx_set_text_rotate(dc, (unsigned)I(a, n, 0, 0));
        break;
    case G_CLIP:
        gfx_set_clip(dc, I(a, n, 0, 0), I(a, n, 1, 0), I(a, n, 2, 0),
                     I(a, n, 3, 0));
        break;
    case G_MATRIX:
    case G_CONCAT: {
        int32_t m[6];
        for (size_t i = 0; (i < 4u); (i++))
            m[i] = (int32_t)(F(a, n, i) * 65536);
        m[4] = FX(a, n, 4);
        m[5] = FX(a, n, 5);
        if ((op == G_MATRIX))
            gfx_set_matrix(dc, m[0], m[1], m[2], m[3], m[4], m[5]);
        else
            gfx_concat_matrix(dc, m[0], m[1], m[2], m[3], m[4], m[5]);
        break;
    }
    case G_RESET_MATRIX:
        gfx_set_matrix(dc, 65536, 0, 0, 65536, 0, 0);
        break;
    case G_GET_MATRIX: {
        int32_t m[6];
        gfx_get_matrix(dc, m);
        mp_obj_t r[6];
        for (int i = 0; (i < 6); (i++))
            r[i] = mp_obj_new_float(((i < 4) ? ((mp_float_t)m[i] / 65536)
                                             : ((mp_float_t)m[i] / 256)));
        return mp_obj_new_tuple(6, r);
    }
    default:
        return MP_OBJ_NULL;
    }
    return mp_const_none;
}

// 線・図形
static mp_obj_t gfx_op_shape(int t, gfx_dc_t *dc, int op, const mp_obj_t *a,
                             size_t n) {
    (void)t;
    (void)dc;
    (void)n;
    switch (op) {
    case G_MOVE_TO:
        gfx_move_to(dc, I(a, n, 0, 0), I(a, n, 1, 0));
        break;
    case G_LINE_TO:
        gfx_line_to(dc, I(a, n, 0, 0), I(a, n, 1, 0));
        break;
    case G_POLYLINE:
    case G_POLYLINE_TO:
    case G_POLY_BEZIER:
    case G_POLY_BEZIER_TO:
    case G_POLYGON: {
        if ((n < 1u))
            mp_raise_TypeError(MP_ERROR_TEXT("a list of points is expected"));
        size_t np = 0;
        int32_t *xy = points(a[0], (&np));
        if ((op == G_POLYLINE))
            gfx_polyline(dc, PTS(xy), (unsigned)np);
        else if ((op == G_POLYLINE_TO))
            gfx_polyline_to(dc, PTS(xy), (unsigned)np);
        else if ((op == G_POLY_BEZIER))
            gfx_poly_bezier(dc, PTS(xy), (unsigned)np);
        else if ((op == G_POLY_BEZIER_TO))
            gfx_poly_bezier_to(dc, PTS(xy), (unsigned)np);
        else
            gfx_polygon(dc, PTS(xy), (unsigned)np);
        m_del(int32_t, xy, ((np ? np : 1u) * 2u));
        break;
    }
    case G_ARC:
    case G_ARC_TO:
    case G_PIE:
    case G_CHORD: {
        int32_t v[8];
        for (size_t i = 0; (i < 8u); (i++))
            v[i] = I(a, n, i, 0);
        if ((op == G_ARC))
            gfx_arc(dc, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        else if ((op == G_ARC_TO))
            gfx_arc_to(dc, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        else if ((op == G_PIE))
            gfx_pie(dc, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        else
            gfx_chord(dc, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        break;
    }
    case G_ANGLE_ARC:
        gfx_angle_arc(dc, I(a, n, 0, 0), I(a, n, 1, 0), (uint32_t)I(a, n, 2, 0),
                      (int32_t)(F(a, n, 3) * 16), (int32_t)(F(a, n, 4) * 16));
        break;
    case G_RECTANGLE:
        gfx_rectangle(dc, I(a, n, 0, 0), I(a, n, 1, 0), I(a, n, 2, 0),
                      I(a, n, 3, 0));
        break;
    case G_ROUND_RECT:
        gfx_round_rect(dc, I(a, n, 0, 0), I(a, n, 1, 0), I(a, n, 2, 0),
                       I(a, n, 3, 0), I(a, n, 4, 0), I(a, n, 5, 0));
        break;
    case G_ELLIPSE:
        gfx_ellipse(dc, I(a, n, 0, 0), I(a, n, 1, 0), I(a, n, 2, 0),
                    I(a, n, 3, 0));
        break;
    case G_POLY_POLYGON: {
        size_t nc;
        mp_obj_t *rings;
        mp_obj_get_array(a[0], (&nc), (&rings));
        if (((nc < 1u) || (nc > 1024u)))
            mp_raise_ValueError(MP_ERROR_TEXT("1..1024 contours are expected"));
        uint32_t *counts = m_new(uint32_t, nc);
        int32_t **parts = m_new(int32_t *, nc);
        size_t total = 0;
        for (size_t i = 0; (i < nc); (i++)) {
            size_t k = 0;
            parts[i] = points(rings[i], (&k));
            counts[i] = (uint32_t)k;
            total += k;
        }
        int32_t *xy = m_new(int32_t, ((total ? total : 1u) * 2u));
        size_t off = 0;
        for (size_t i = 0; (i < nc); (i++)) {
            memcpy((xy + (off * 2u)), parts[i], (counts[i] * 8u));
            off += counts[i];
            m_del(int32_t, parts[i], ((counts[i] ? counts[i] : 1u) * 2u));
        }
        gfx_poly_polygon(dc, PTS(xy), counts, (unsigned)nc);
        m_del(int32_t, xy, ((total ? total : 1u) * 2u));
        m_del(int32_t *, parts, nc);
        m_del(uint32_t, counts, nc);
        break;
    }
    default:
        return MP_OBJ_NULL;
    }
    return mp_const_none;
}

// パスと転送（BitBlt・StretchBlt・DIB）
static mp_obj_t gfx_op_path_blit(int t, gfx_dc_t *dc, int op, const mp_obj_t *a,
                                 size_t n) {
    (void)t;
    (void)dc;
    (void)n;
    switch (op) {
    case G_BEGIN_PATH:
        gfx_path_begin(dc);
        break;
    case G_END_PATH:
        gfx_path_end(dc);
        break;
    case G_PATH_MOVE_TO:
        gfx_path_move_to(dc, FX(a, n, 0), FX(a, n, 1));
        break;
    case G_PATH_LINE_TO:
        gfx_path_line_to(dc, FX(a, n, 0), FX(a, n, 1));
        break;
    case G_PATH_QUAD_TO:
        gfx_path_quad_to(dc, FX(a, n, 0), FX(a, n, 1), FX(a, n, 2),
                         FX(a, n, 3));
        break;
    case G_PATH_CUBIC_TO:
        gfx_path_cubic_to(dc, FX(a, n, 0), FX(a, n, 1), FX(a, n, 2),
                          FX(a, n, 3), FX(a, n, 4), FX(a, n, 5));
        break;
    case G_PATH_ARC:
        gfx_path_arc(dc, FX(a, n, 0), FX(a, n, 1), FX(a, n, 2),
                     (int32_t)(F(a, n, 3) * 16), (int32_t)(F(a, n, 4) * 16));
        break;
    case G_CLOSE_PATH:
        gfx_path_close(dc);
        break;
    case G_FILL_PATH:
        gfx_path_fill(dc);
        break;
    case G_STROKE_PATH:
        gfx_path_stroke(dc);
        break;
    case G_FILL_STROKE_PATH:
        gfx_path_fill_stroke(dc);
        break;
    case G_BITBLT: // dx, dy, w, h, src, sx, sy, rop, key
        gfx_bitblt(dc, I(a, n, 0, 0), I(a, n, 1, 0), I(a, n, 2, 0),
                   I(a, n, 3, 0), src_of(I(a, n, 4, 0)), I(a, n, 5, 0),
                   I(a, n, 6, 0), (unsigned)I(a, n, 7, GFX_SRCCOPY),
                   I(a, n, 8, -1));
        break;
    case G_STRETCH_BLT: // dx, dy, dw, dh, src, sx, sy, sw, sh, rop, key
        gfx_stretch_blt(dc, I(a, n, 0, 0), I(a, n, 1, 0), I(a, n, 2, 0),
                        I(a, n, 3, 0), src_of(I(a, n, 4, 0)), I(a, n, 5, 0),
                        I(a, n, 6, 0), I(a, n, 7, 0), I(a, n, 8, 0),
                        (unsigned)I(a, n, 9, GFX_SRCCOPY), I(a, n, 10, -1));
        break;
    case G_DRAW_DIB: { // dx, dy, dw, dh, bits, fmt, w, h, palette, rop
        mp_buffer_info_t bi;
        mp_get_buffer_raise(a[4], (&bi), MP_BUFFER_READ);
        const unsigned fmt = (unsigned)I(a, n, 5, 0);
        const int32_t w = I(a, n, 6, 0), h = I(a, n, 7, 0);
        const int32_t stride =
            dib_stride(fmt, w, ((dc->s.fmt == GFX_FMT_RGB555) ? 2u : 1u));
        if (((((w <= 0) || (h <= 0)) || (fmt > GFX_DIB_NATIVE)) ||
             (((size_t)stride * (size_t)h) > bi.len)))
            mp_raise_ValueError(
                MP_ERROR_TEXT("the buffer is shorter than w x h pixels"));
        uint32_t pal[256];
        unsigned npal = 0;
        if (((n > 8u) && (a[8] != mp_const_none))) {
            size_t pl;
            mp_obj_t *pi;
            mp_obj_get_array(a[8], (&pl), (&pi));
            npal = (((pl > 256u) ? 256u : (unsigned)pl));
            for (unsigned i = 0; (i < npal); (i++))
                pal[i] = (uint32_t)mp_obj_get_int(pi[i]);
        }
        gfx_draw_dib(dc, I(a, n, 0, 0), I(a, n, 1, 0), I(a, n, 2, 0),
                     I(a, n, 3, 0), bi.buf, fmt, w, h, stride,
                     (npal ? pal : NULL), npal, 0, 0, w, h,
                     (unsigned)I(a, n, 9, GFX_SRCCOPY));
        break;
    }
    default:
        return MP_OBJ_NULL;
    }
    return mp_const_none;
}

// 文字とフォント
static mp_obj_t gfx_op_text(int t, gfx_dc_t *dc, int op, const mp_obj_t *a,
                            size_t n) {
    (void)t;
    (void)dc;
    (void)n;
    switch (op) {
    case G_FONT:
        gfx_sys_font(t, (unsigned)I(a, n, 0, GFX_FONT_ROM), I(a, n, 1, 16),
                     (unsigned)I(a, n, 2, GFX_FW_NORMAL),
                     (unsigned)I(a, n, 3, 0), (unsigned)I(a, n, 4, 0));
        break;
    case G_TEXT_COLOR:
        gfx_set_text(dc, (uint32_t)I(a, n, 0, 0), (unsigned)I(a, n, 1, 0),
                     I(a, n, 2, 0));
        break;
    case G_TEXT_OUT: {
        size_t l;
        const char *s = mp_obj_str_get_data(a[2], (&l));
        gfx_text_out(dc, I(a, n, 0, 0), I(a, n, 1, 0), s, (uint32_t)l);
        break;
    }
    case G_EXT_TEXT_OUT: { // x, y, opt, rect or None, s, dx or None
        size_t l;
        const char *s = mp_obj_str_get_data(a[4], (&l));
        int32_t r[4];
        bool has = false;
        if ((a[3] != mp_const_none)) {
            size_t rl;
            mp_obj_t *ri;
            mp_obj_get_array(a[3], (&rl), (&ri));
            if ((rl >= 4u)) {
                for (int i = 0; (i < 4); (i++))
                    r[i] = (int32_t)mp_obj_get_int(ri[i]);
                has = true;
            }
        }
        int32_t *dx = NULL;
        if (((n > 5u) && (a[5] != mp_const_none))) {
            size_t dl;
            mp_obj_t *di;
            mp_obj_get_array(a[5], (&dl), (&di));
            dx = m_new(int32_t, (l + 1u));
            for (size_t i = 0; (i <= l); (i++))
                dx[i] =
                    (((i < dl)
                          ? (int32_t)mp_obj_get_int(di[i])
                          : (dl ? (int32_t)mp_obj_get_int(di[(dl - 1u)]) : 8)));
        }
        gfx_ext_text_out(dc, I(a, n, 0, 0), I(a, n, 1, 0),
                         (unsigned)I(a, n, 2, 0), (has ? r : NULL), s,
                         (uint32_t)l, dx);
        if (dx)
            m_del(int32_t, dx, (l + 1u));
        break;
    }
    case G_DRAW_TEXT: { // s, l, t, r, b, flags -> 高さ（CALCRECT は (l, t, r, b)）
        size_t l;
        const char *s = mp_obj_str_get_data(a[0], (&l));
        int32_t rc[4] = {I(a, n, 1, 0), I(a, n, 2, 0), I(a, n, 3, 0),
                         I(a, n, 4, 0)};
        const unsigned fl = (unsigned)I(a, n, 5, 0);
        const int32_t h = gfx_draw_text(dc, s, (uint32_t)l, rc, fl);
        if ((fl & GFX_DT_CALCRECT)) {
            mp_obj_t r[4];
            for (int i = 0; (i < 4); (i++))
                r[i] = mp_obj_new_int(rc[i]);
            return mp_obj_new_tuple(4, r);
        }
        return mp_obj_new_int(h);
    }
    case G_FONT_FILE: {
        char abs[260];
        const char *path = mp_obj_str_get_str(a[0]);
        if ((!py_path_abs(path, abs, sizeof abs)))
            mp_raise_ValueError(MP_ERROR_TEXT("bad path"));
        const char *why = NULL;
        const int rc = gfx_sys_font_file(
            t, abs, path, I(a, n, 1, 16),
            (unsigned)I(a, n, 2, GFX_FW_NORMAL), (unsigned)I(a, n, 3, 0),
            (unsigned)I(a, n, 4, 0), (&why));
        if ((rc < 0))
            mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s: %s"), path,
                              (why ? why : "cannot load the font"));
        return mp_const_none;
    }
    case G_TEXT_EXTENT: {
        size_t l;
        const char *s = mp_obj_str_get_data(a[0], (&l));
        int32_t w = 0, h = 0;
        gfx_text_extent(dc, s, (uint32_t)l, (&w), (&h));
        mp_obj_t r[2] = {mp_obj_new_int(w), mp_obj_new_int(h)};
        return mp_obj_new_tuple(2, r);
    }
    default:
        return MP_OBJ_NULL;
    }
    return mp_const_none;
}

// 点と画像の塗りつぶし
static mp_obj_t gfx_op_pixel(int t, gfx_dc_t *dc, int op, const mp_obj_t *a,
                             size_t n) {
    (void)t;
    (void)dc;
    (void)n;
    switch (op) {
    case G_PSET:
        gfx_pset(dc, I(a, n, 0, 0), I(a, n, 1, 0), (uint32_t)I(a, n, 2, 0));
        break;
    case G_PGET: {
        const int32_t v = gfx_pget(dc, I(a, n, 0, 0), I(a, n, 1, 0));
        return (((v < 0) ? mp_const_none : mp_obj_new_int(v)));
    }
    case G_IMAGE_CLEAR: {
        const uint8_t r = dc->rop2;
        const int32_t c0 = dc->clip_x0, c1 = dc->clip_y0, c2 = dc->clip_x1,
                      c3 = dc->clip_y1;
        dc->rop2 = GFX_ROP2_COPY;
        gfx_set_clip(dc, 0, 0, 0, 0);
        gfx_fill_rect(dc, 0, 0, dc->s.w, dc->s.h, (uint32_t)I(a, n, 0, 0));
        dc->rop2 = r;
        dc->clip_x0 = c0;
        dc->clip_y0 = c1;
        dc->clip_x1 = c2;
        dc->clip_y1 = c3;
        break;
    }
    default:
        return MP_OBJ_NULL;
    }
    return mp_const_none;
}

static mp_obj_t m_gfx(size_t n_all, const mp_obj_t *all) {
    const int t = (int)mp_obj_get_int(all[0]);
    const int op = (int)mp_obj_get_int(all[1]);
    const mp_obj_t *a = ((all + 2));
    const size_t n = ((n_all - 2u));
    // 描く先を使わない口
    mp_obj_t r = gfx_op_image(t, NULL, op, a, n);
    if ((r != MP_OBJ_NULL))
        return r;
    gfx_dc_t *dc = dc_of(t);
    static const gfx_op_fn_t groups[] = {gfx_op_state, gfx_op_shape,
                                         gfx_op_path_blit, gfx_op_text,
                                         gfx_op_pixel};
    for (size_t i = 0; (i < (sizeof groups / sizeof groups[0])); (i++)) {
        r = groups[i](t, dc, op, a, n);
        if ((r != MP_OBJ_NULL))
            return r;
    }
    mp_raise_ValueError(MP_ERROR_TEXT("unknown drawing operation"));
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(machine_gfx_obj, 2, 16, m_gfx);
