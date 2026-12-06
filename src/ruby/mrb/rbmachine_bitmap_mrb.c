// Machine::Bitmap の mruby binding（2026-10-29 に rbmachine_mrb.c から分割）。
// 画面モード 7 の 320x200、1 画素 1 バイト（256 色のパレットの番号）。
#include "rbmachine_internal.h"
#include "rbmach.h"
#include <mruby.h>
#include <mruby/array.h>
#include <mruby/string.h>
#include <string.h>

// ---- Machine::Bitmap（2026-10-23、画面モード 7）: 320x200、1 画素 1 バイト（256 色のパレットの番号）。VGA のモード 13h と同じ形 ----
// VRAM は SRAM なので、いつ書いてもすぐ出る（描いている途中のフレームにも）。色の番号は 0〜255 に丸める
static uint8_t *bm_need(mrb_state *mrb) {
    uint8_t *v = rbm_bm8();
    if ((!v))
        mrb_raise(mrb, E_RUNTIME_ERROR,
                  "the bitmap is not open (use Machine.mode = 7)");
    return v;
}
static mrb_value b_ready(mrb_state *mrb, mrb_value self) {
    return mrb_bool_value((rbm_bm8() != NULL));
}
static mrb_value b_width(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(RBM_BM_W);
}
static mrb_value b_height(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(RBM_BM_H);
}
static void bm_fill(uint8_t *v, int32_t x, int32_t y, int32_t w, int32_t h,
                    int32_t c) {
    int32_t x1 = ((x + w)), y1 = ((y + h));
    if ((x < 0))
        x = 0;
    if ((y < 0))
        y = 0;
    if ((x1 > (int32_t)RBM_BM_W))
        x1 = RBM_BM_W;
    if ((y1 > (int32_t)RBM_BM_H))
        y1 = RBM_BM_H;
    if (((x >= x1) || (y >= y1)))
        return;
    for (int32_t j = y; (j < y1); (j++))
        memset(((v + (j * RBM_BM_W)) + x), (c & 255), (size_t)(x1 - x));
}
static inline void bm_put(uint8_t *v, int32_t x, int32_t y, int32_t c) {
    if ((((uint32_t)x < RBM_BM_W) && ((uint32_t)y < RBM_BM_H)))
        v[((y * RBM_BM_W) + x)] = (uint8_t)c;
}
static mrb_value b_clear(mrb_state *mrb, mrb_value self) {
    mrb_value c = mrb_fixnum_value(0);
    mrb_get_args(mrb, "|o", (&c));
    memset(bm_need(mrb), (rbm_num(mrb, c) & 255), (RBM_BM_W * RBM_BM_H));
    return mrb_nil_value();
}
static mrb_value b_pset(mrb_state *mrb, mrb_value self) {
    int32_t a[3];
    rbm_nums(mrb, 3, a);
    bm_put(bm_need(mrb), a[0], a[1], a[2]);
    return mrb_nil_value();
}
static mrb_value b_pget(mrb_state *mrb, mrb_value self) {
    int32_t a[2];
    rbm_nums(mrb, 2, a);
    const uint8_t *v = bm_need(mrb);
    if ((((uint32_t)a[0] >= RBM_BM_W) || ((uint32_t)a[1] >= RBM_BM_H)))
        return mrb_nil_value();
    return mrb_fixnum_value(v[((a[1] * RBM_BM_W) + a[0])]);
}
static mrb_value
b_line(mrb_state *mrb, mrb_value self) { // ブレゼンハム（はみ出た所は描かない）
    int32_t a[5];
    rbm_nums(mrb, 5, a);
    uint8_t *v = bm_need(mrb);
    int32_t x = a[0], y = a[1];
    const int32_t x1 = a[2], y1 = a[3], dx = (((x1 > x) ? (x1 - x) : (x - x1))),
                  dy = (((y1 > y) ? (y - y1) : (y1 - y)));
    const int32_t sx = (((x < x1) ? 1 : -1)), sy = (((y < y1) ? 1 : -1));
    int32_t e = ((dx + dy));
    for (unsigned n = 0; (n < 4096u); (n++)) {
        bm_put(v, x, y, a[4]);
        if (((x == x1) && (y == y1)))
            break;
        const int32_t e2 = ((2 * e));
        if ((e2 >= dy)) {
            e += dy;
            x += sx;
        }
        if ((e2 <= dx)) {
            e += dx;
            y += sy;
        }
    }
    return mrb_nil_value();
}
static mrb_value b_rect(mrb_state *mrb, mrb_value self) {
    int32_t a[5];
    rbm_nums(mrb, 5, a);
    uint8_t *v = bm_need(mrb);
    if (((a[2] > 0) && (a[3] > 0))) {
        bm_fill(v, a[0], a[1], a[2], 1, a[4]);
        bm_fill(v, a[0], ((a[1] + a[3]) - 1), a[2], 1, a[4]);
        bm_fill(v, a[0], a[1], 1, a[3], a[4]);
        bm_fill(v, ((a[0] + a[2]) - 1), a[1], 1, a[3], a[4]);
    }
    return mrb_nil_value();
}
static mrb_value b_fill_rect(mrb_state *mrb, mrb_value self) {
    int32_t a[5];
    rbm_nums(mrb, 5, a);
    bm_fill(bm_need(mrb), a[0], a[1], a[2], a[3], a[4]);
    return mrb_nil_value();
}
// palette(i) -> [r, g, b]、palette(i, r, g, b): 色の番号 i（0〜255）。r, g, b は 0〜255（画素は各 5 ビット）
static mrb_value b_palette(mrb_state *mrb, mrb_value self) {
    (void)bm_need(mrb);
    if ((mrb_get_argc(mrb) == 1)) {
        int32_t i;
        rbm_nums(mrb, 1, (&i));
        rbm_idx_arg(mrb, i, 256, "color");
        const uint16_t c = rbm_bm8_palette_get(i);
        mrb_value v[3] = {mrb_fixnum_value((((c & 31) * 255) / 31)),
                          mrb_fixnum_value(((((c >> 5) & 31) * 255) / 31)),
                          mrb_fixnum_value(((((c >> 10) & 31) * 255) / 31))};
        return mrb_ary_new_from_values(mrb, 3, v);
    }
    int32_t a[4];
    rbm_nums(mrb, 4, a);
    rbm_idx_arg(mrb, a[0], 256, "color");
    rbm_bm8_palette(a[0],
                    rbm_rgb((unsigned)(a[1] & 255), (unsigned)(a[2] & 255),
                            (unsigned)(a[3] & 255)));
    return mrb_nil_value();
}
// write(offset, s): String のバイトをそのまま VRAM の offset（= y * 320 + x）から書く（行をまとめて描く・絵を貼る）。書いたバイト数
static mrb_value b_write(mrb_state *mrb, mrb_value self) {
    mrb_int off;
    mrb_value s;
    mrb_get_args(mrb, "iS", (&off), (&s));
    uint8_t *v = bm_need(mrb);
    if (((off < 0) || (off > (mrb_int)(RBM_BM_W * RBM_BM_H))))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "write: the offset is out of the bitmap (0..64000)");
    mrb_int n = RSTRING_LEN(s);
    if ((n > ((mrb_int)(RBM_BM_W * RBM_BM_H) - off)))
        n = (((mrb_int)(RBM_BM_W * RBM_BM_H) - off));
    memcpy((v + off), RSTRING_PTR(s), (size_t)n);
    return mrb_fixnum_value(n);
}
// read(offset, n) -> String（はみ出た分は短くなる）
static mrb_value b_read(mrb_state *mrb, mrb_value self) {
    mrb_int off, n;
    mrb_get_args(mrb, "ii", (&off), (&n));
    const uint8_t *v = bm_need(mrb);
    if ((((off < 0) || (off > (mrb_int)(RBM_BM_W * RBM_BM_H))) || (n < 0)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "read: out of the bitmap (0..64000)");
    if ((n > ((mrb_int)(RBM_BM_W * RBM_BM_H) - off)))
        n = (((mrb_int)(RBM_BM_W * RBM_BM_H) - off));
    return mrb_str_new(mrb, ((const char *)v + off), (size_t)n);
}

void rbmachine_bitmap_init(mrb_state *mrb, struct RClass *cls) {
    mrb_define_method(mrb, cls, "ready?", b_ready, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "width", b_width, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "height", b_height, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "clear", b_clear, MRB_ARGS_OPT(1));
    mrb_define_method(mrb, cls, "pset", b_pset, MRB_ARGS_REQ(3));
    mrb_define_method(mrb, cls, "pget", b_pget, MRB_ARGS_REQ(2));
    mrb_define_method(mrb, cls, "line", b_line, MRB_ARGS_REQ(5));
    mrb_define_method(mrb, cls, "rect", b_rect, MRB_ARGS_REQ(5));
    mrb_define_method(mrb, cls, "fill_rect", b_fill_rect, MRB_ARGS_REQ(5));
    mrb_define_method(mrb, cls, "palette", b_palette, MRB_ARGS_ARG(1, 3));
    mrb_define_method(mrb, cls, "write", b_write, MRB_ARGS_REQ(2));
    mrb_define_method(mrb, cls, "read", b_read, MRB_ARGS_REQ(2));
}
