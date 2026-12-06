// Machine::FrameBuffer の mruby binding（2026-10-29 に rbmachine_mrb.c から分割）。
// 描画は rbdraw.h、下回りは rbmach.h（rbrun.c）を共通に使う。
#include "rbmachine_internal.h"
#include "rbmach.h"
#include "rbdraw.h"
#include <mruby.h>
#include <mruby/string.h>
#include <stddef.h>

// ---- Machine::FrameBuffer ----
// 【2026-10-17】画面モード 3 では FB が CLUT8（1 画素 1 バイト、色はパレットの番号 0〜255）、モード 4 では CLUT4（1 画素 4 ビット、色は 0〜15）。
// どのメソッドも、呼んだときの形式で描く（FB を出さないモード 0・1・5・6 は RGB555 のページに描く）
static inline uint8_t *fb8(void) {
    return (uint8_t *)(void *)rbm_fb();
}
// 形式ごとの関数（name・name8・name4）を呼び分ける。色は呼ばれた関数の画素の型に丸める
#define DRAW(name, ...)                                                        \
    do {                                                                       \
        const int b_ = rbm_fb_bits();                                          \
        if (b_ == 8)                                                           \
            name##8(fb8(), __VA_ARGS__);                                       \
        else if (b_ == 4)                                                      \
            name##4(fb8(), __VA_ARGS__);                                       \
        else                                                                   \
            name(rbm_fb(), __VA_ARGS__);                                       \
    } while (0)
static mrb_value f_width(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(RBM_W);
}
static mrb_value f_height(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(RBM_H);
}
static mrb_value f_bytes(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(rbm_fb_bytes());
} // 1 画素のバイト数（1 = CLUT8・CLUT4、2 = RGB555）
static mrb_value f_bits(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(rbm_fb_bits());
} // 1 画素のビット数（16・8・4、2026-10-17）
static mrb_value f_clear(mrb_state *mrb, mrb_value self) {
    mrb_value c = mrb_fixnum_value(0);
    mrb_get_args(mrb, "|o", (&c));
    const int32_t v = rbm_num(mrb, c);
    if ((rbm_fb_bits() == 16))
        rbm_fb_clear((uint32_t)(v & 0xFFFF));
    else
        DRAW(fill, 0, 0, RBM_W, RBM_H, v);
    return mrb_nil_value();
}
static mrb_value f_pset(mrb_state *mrb, mrb_value self) {
    int32_t a[3];
    rbm_nums(mrb, 3, a);
    DRAW(put, a[0], a[1], a[2]);
    return mrb_nil_value();
}
static mrb_value f_pget(mrb_state *mrb, mrb_value self) {
    int32_t a[2];
    rbm_nums(mrb, 2, a);
    if ((((uint32_t)a[0] >= (uint32_t)RBM_W) ||
         ((uint32_t)a[1] >= (uint32_t)RBM_H)))
        return mrb_nil_value();
    const int b = rbm_fb_bits();
    return mrb_fixnum_value(
        ((b == 8) ? fb8()[((a[1] * RBM_W) + a[0])]
                  : ((b == 4) ? get4(fb8(), a[0], a[1])
                              : rbm_fb()[((a[1] * RBM_W) + a[0])])));
}
static mrb_value f_line(mrb_state *mrb, mrb_value self) {
    int32_t a[5];
    rbm_nums(mrb, 5, a);
    DRAW(line, a[0], a[1], a[2], a[3], a[4]);
    return mrb_nil_value();
}
static mrb_value f_rect(mrb_state *mrb, mrb_value self) {
    int32_t a[5];
    rbm_nums(mrb, 5, a);
    const int32_t x = a[0], y = a[1], w = a[2], h = a[3];
    if (((w > 0) && (h > 0))) {
        const int32_t x1 = clampc(((x + w) - 1)), y1 = clampc(((y + h) - 1));
        const int32_t c = a[4];
        DRAW(hline, x, x1, y, c);
        DRAW(hline, x, x1, y1, c);
        DRAW(vline, x, y, y1, c);
        DRAW(vline, x1, y, y1, c);
    }
    return mrb_nil_value();
}
static mrb_value f_fill_rect(mrb_state *mrb, mrb_value self) {
    int32_t a[5];
    rbm_nums(mrb, 5, a);
    DRAW(fill, a[0], a[1], a[2], a[3], a[4]);
    return mrb_nil_value();
}

// ---- 三角形・矩形ブロック転送（2026-10-16）----
static mrb_value f_triangle(mrb_state *mrb, mrb_value self) {
    int32_t a[7];
    rbm_nums(mrb, 7, a);
    DRAW(tri, a[0], a[1], a[2], a[3], a[4], a[5], a[6]);
    return mrb_nil_value();
}
static mrb_value f_fill_triangle(mrb_state *mrb, mrb_value self) {
    int32_t a[7];
    rbm_nums(mrb, 7, a);
    DRAW(fill_tri, a[0], a[1], a[2], a[3], a[4], a[5], a[6]);
    return mrb_nil_value();
}
// 省いてよい引数（nil か無ければ -1）
static int32_t opt_num(mrb_state *mrb, mrb_int i) {
    const mrb_value *argv = mrb_get_argv(mrb);
    return ((((i < mrb_get_argc(mrb)) && (!mrb_nil_p(argv[i])))
                 ? rbm_num(mrb, argv[i])
                 : -1));
}
// blit(sx, sy, w, h, dx, dy [, 元のページ [, 透明色]]): 元のページ（省けば書き込みページ）の矩形を、書き込みページへ写す
static mrb_value f_blit(mrb_state *mrb, mrb_value self) {
    int32_t a[6];
    rbm_nums(mrb, 6, a);
    if ((mrb_get_argc(mrb) > 8))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "wrong number of arguments (expected 6..8)");
    int32_t sp = opt_num(mrb, 6);
    if ((sp < 0))
        sp = rbm_write_page();
    if ((sp >= rbm_pages()))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "page %i is out of range (0..%i)",
                   (mrb_int)sp, (mrb_int)(rbm_pages() - 1));
    const int32_t key = opt_num(mrb, 7);
    const int bits = rbm_fb_bits();
    if ((bits == 8))
        blit8(fb8(), (const uint8_t *)(const void *)rbm_page_fb(sp), a[0], a[1],
              a[2], a[3], a[4], a[5], ((key > 0xFF) ? -1 : key));
    else if ((bits == 4))
        blit4(fb8(), (const uint8_t *)(const void *)rbm_page_fb(sp), a[0], a[1],
              a[2], a[3], a[4], a[5], ((key > 0xF) ? -1 : key));
    else
        blit(rbm_fb(), rbm_page_fb(sp), a[0], a[1], a[2], a[3], a[4], a[5],
             ((key > 0xFFFF) ? -1 : key));
    return mrb_nil_value();
}
static void block_size(mrb_state *mrb, int32_t w, int32_t h) {
    if ((((((w <= 0) || (h <= 0)) || (w > (RBM_W * 4))) || (h > (RBM_H * 4))) ||
         (((int64_t)w * h) > ((int64_t)RBM_W * RBM_H))))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "bad block size (1..640 x 480 pixels in all)");
}
// get_block(x, y, w, h) -> String（行の順。RGB555 は 1 画素 2 バイト・下位バイトが先、CLUT8 は 1 バイト、CLUT4 も 1 画素 1 バイト（0〜15））
static mrb_value f_get_block(mrb_state *mrb, mrb_value self) {
    int32_t a[4];
    rbm_nums(mrb, 4, a);
    block_size(mrb, a[2], a[3]);
    const unsigned bpp = (unsigned)rbm_fb_bytes();
    // 大きな String を続けて作ってもヒープが尽きないよう、GC は確保したバイト数でも回る（tools/mruby/patches/0003）
    mrb_value s = mrb_str_new(mrb, NULL, (((size_t)a[2] * (size_t)a[3]) * bpp));
    if ((rbm_fb_bits() == 4))
        get_block4(fb8(), a[0], a[1], a[2], a[3], (uint8_t *)RSTRING_PTR(s));
    else if ((bpp == 1))
        get_block8(fb8(), a[0], a[1], a[2], a[3], (uint8_t *)RSTRING_PTR(s));
    else
        get_block(rbm_fb(), a[0], a[1], a[2], a[3], (uint8_t *)RSTRING_PTR(s));
    return s;
}
// put_block(x, y, w, h, s [, 透明色]): get_block の String を書き込みページへ
static mrb_value f_put_block(mrb_state *mrb, mrb_value self) {
    int32_t a[4];
    rbm_nums(mrb, 4, a);
    block_size(mrb, a[2], a[3]);
    const unsigned bpp = (unsigned)rbm_fb_bytes();
    const mrb_value *argv = mrb_get_argv(mrb);
    if (((mrb_get_argc(mrb) < 5) || (!mrb_string_p(argv[4]))))
        mrb_raise(mrb, E_TYPE_ERROR,
                  "a String of pixels is expected (from get_block)");
    if (((size_t)RSTRING_LEN(argv[4]) != (((size_t)a[2] * (size_t)a[3]) * bpp)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "the String has %i bytes, but %i x %i pixels need %i",
                   (mrb_int)RSTRING_LEN(argv[4]), (mrb_int)a[2], (mrb_int)a[3],
                   (mrb_int)((a[2] * a[3]) * (int32_t)bpp));
    const int32_t key = opt_num(mrb, 5);
    if ((rbm_fb_bits() == 4))
        put_block4(fb8(), a[0], a[1], a[2], a[3],
                   (const uint8_t *)RSTRING_PTR(argv[4]),
                   ((key > 0xF) ? -1 : key));
    else if ((bpp == 1))
        put_block8(fb8(), a[0], a[1], a[2], a[3],
                   (const uint8_t *)RSTRING_PTR(argv[4]),
                   ((key > 0xFF) ? -1 : key));
    else
        put_block(rbm_fb(), a[0], a[1], a[2], a[3],
                  (const uint8_t *)RSTRING_PTR(argv[4]),
                  ((key > 0xFFFF) ? -1 : key));
    return mrb_nil_value();
}

void rbmachine_fb_init(mrb_state *mrb, struct RClass *cls) {
    mrb_define_method(mrb, cls, "width", f_width, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "height", f_height, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "clear", f_clear, MRB_ARGS_OPT(1));
    mrb_define_method(mrb, cls, "pset", f_pset, MRB_ARGS_REQ(3));
    mrb_define_method(mrb, cls, "pget", f_pget, MRB_ARGS_REQ(2));
    mrb_define_method(mrb, cls, "line", f_line, MRB_ARGS_REQ(5));
    mrb_define_method(mrb, cls, "rect", f_rect, MRB_ARGS_REQ(5));
    mrb_define_method(mrb, cls, "fill_rect", f_fill_rect, MRB_ARGS_REQ(5));
    mrb_define_method(mrb, cls, "bytes_per_pixel", f_bytes, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "bits_per_pixel", f_bits, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls, "triangle", f_triangle, MRB_ARGS_REQ(7));
    mrb_define_method(mrb, cls, "fill_triangle", f_fill_triangle,
                      MRB_ARGS_REQ(7));
    mrb_define_method(mrb, cls, "blit", f_blit, MRB_ARGS_ARG(6, 2));
    mrb_define_method(mrb, cls, "get_block", f_get_block, MRB_ARGS_REQ(4));
    mrb_define_method(mrb, cls, "put_block", f_put_block, MRB_ARGS_ARG(5, 1));
}
