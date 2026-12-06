// Ruby の Machine クラスと Machine::FrameBuffer（2026-10-11、SPEC_rubymachine.md）。フラッシュ。
// Machine: 画面モード（0〜2）・FB とテキスト面の表示・フレーム待ち・色。FrameBuffer: 点・線・矩形（外枠・塗りつぶし）。
// 描画はいまの書き込みページ（rbm_fb）へ直接書く。実機では FB を表示したまま書いても、取得（PSRAM -> リング）の間は core0 が
// 待たされるので重ならない（render_park_on、rbrun.c が実行の間だけ立てる）。座標は整数か浮動小数（切り捨て）、範囲の外は描かない
#include "rbmach.h"
#include <stdlib.h>
#include "mrubyc.h"

static mrbc_class *cls_machine, *cls_fb;

// ---- 引数 ----
static bool num(const mrbc_value *v, int32_t *out) {
    if ((mrbc_type((*v)) == MRBC_TT_INTEGER)) {
        *out = (int32_t)v->i;
        return true;
    }
    if ((mrbc_type((*v)) == MRBC_TT_FLOAT)) {
        const double d = v->d;
        *out = (((d < -1e9) ? -1000000000
                            : ((d > 1e9) ? 1000000000 : (int32_t)d)));
        if (((d < 0) && ((double)(*out) != d)))
            (*out)--; // 切り捨て（-0.5 -> -1）
        return true;
    }
    return false;
}

// v[1..n] を数で受け取る（足りない・数でなければ例外を出して false）
static bool nums(mrbc_vm *vm, mrbc_value v[], int argc, int n, int32_t *out) {
    if ((argc < n)) {
        mrbc_raisef(vm, MRBC_CLASS(ArgumentError),
                    "wrong number of arguments (given %d, expected %d)", argc,
                    n);
        return false;
    }
    for (int i = 0; (i < n); (i++))
        if ((!num((&v[(i + 1)]), (&out[i])))) {
            mrbc_raise(vm, MRBC_CLASS(TypeError), "a number is expected");
            return false;
        }
    return true;
}

static bool truthy(const mrbc_value *v) {
    return (((mrbc_type((*v)) != MRBC_TT_NIL) &&
             (mrbc_type((*v)) != MRBC_TT_FALSE)));
}

#include "rbdraw.h"

// ---- Machine ----
static void c_mode(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    (void)argc;
    SET_INT_RETURN(rbm_mode());
}

static void c_set_mode(mrbc_vm *vm, mrbc_value v[], int argc) {
    int32_t m;
    if ((!nums(vm, v, argc, 1, (&m))))
        return;
    if (((m < 0) || (m > 2))) {
        mrbc_raisef(vm, MRBC_CLASS(ArgumentError),
                    "screen mode %d is not supported (0, 1 and 2)", (int)m);
        return;
    }
    const char *e = rbm_set_mode((int)m);
    if (e) {
        mrbc_raise(vm, MRBC_CLASS(RuntimeError), e);
        return;
    }
    SET_INT_RETURN(m);
}

static void c_fb_visible(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    (void)argc;
    SET_BOOL_RETURN(rbm_fb_visible());
}
static void c_set_fb_visible(mrbc_vm *vm, mrbc_value v[], int argc) {
    if ((argc < 1)) {
        mrbc_raise(vm, MRBC_CLASS(ArgumentError), "true or false is expected");
        return;
    }
    rbm_set_fb_visible(truthy((&v[1])));
    SET_BOOL_RETURN(rbm_fb_visible());
}
static void c_text_visible(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    (void)argc;
    SET_BOOL_RETURN(rbm_text_visible());
}
static void c_set_text_visible(mrbc_vm *vm, mrbc_value v[], int argc) {
    if ((argc < 1)) {
        mrbc_raise(vm, MRBC_CLASS(ArgumentError), "true or false is expected");
        return;
    }
    rbm_set_text_visible(truthy((&v[1])));
    SET_BOOL_RETURN(rbm_text_visible());
}

// Machine.vsync(n = 1): n フレーム待つ（その間に表示が進む）
static void c_vsync(mrbc_vm *vm, mrbc_value v[], int argc) {
    int32_t n = 1;
    if (((argc >= 1) && (!nums(vm, v, argc, 1, (&n)))))
        return;
    if ((n > 0))
        rbm_wait_frames((unsigned)((n > 3600) ? 3600 : n));
    SET_NIL_RETURN();
}

// Machine.rgb(r, g, b): 0..255 の各色から画素の値
static void c_rgb(mrbc_vm *vm, mrbc_value v[], int argc) {
    int32_t a[3];
    if ((!nums(vm, v, argc, 3, a)))
        return;
    for (int i = 0; (i < 3); (i++))
        a[i] = (((a[i] < 0) ? 0 : ((a[i] > 255) ? 255 : a[i])));
    SET_INT_RETURN(rbm_rgb((unsigned)a[0], (unsigned)a[1], (unsigned)a[2]));
}

static void c_fb(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)argc;
    v[0] = mrbc_instance_new(vm, cls_fb, 0);
}

// ---- FB のページ（2026-10-11）----
static bool page_arg(mrbc_vm *vm, mrbc_value v[], int argc, int32_t *p) {
    if ((!nums(vm, v, argc, 1, p)))
        return false;
    if ((((*p) < 0) || ((*p) >= rbm_pages()))) {
        mrbc_raisef(vm, MRBC_CLASS(ArgumentError),
                    "page %d is out of range (0..%d)", (int)(*p),
                    (rbm_pages() - 1));
        return false;
    }
    return true;
}
static void c_pages(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    (void)argc;
    SET_INT_RETURN(rbm_pages());
}
static void c_disp_page(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    (void)argc;
    SET_INT_RETURN(rbm_disp_page());
}
static void c_write_page(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    (void)argc;
    SET_INT_RETURN(rbm_write_page());
}
// Machine.display_page = p: 表示するページ（フレームの境目で切り替わる。切り替わるまで待つ）
static void c_set_disp_page(mrbc_vm *vm, mrbc_value v[], int argc) {
    int32_t p;
    if ((!page_arg(vm, v, argc, (&p))))
        return;
    rbm_set_disp_page((int)p);
    SET_INT_RETURN(p);
}
// Machine.write_page = p: FrameBuffer が描くページ
static void c_set_write_page(mrbc_vm *vm, mrbc_value v[], int argc) {
    int32_t p;
    if ((!page_arg(vm, v, argc, (&p))))
        return;
    rbm_set_write_page((int)p);
    SET_INT_RETURN(p);
}

// Machine.ms: 起動からのミリ秒（経過時間を測る。mruby/c には Time が無い）
static void c_ms(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    (void)argc;
    SET_INT_RETURN((mrbc_int_t)(rbm_ms() & 0x7FFFFFFFu));
}

// ---- rand / srand（mruby/c には無い。xorshift32）----
static uint32_t rng = 2463534242u, rng_seed;
static uint32_t xs32(void) {
    rng ^= ((rng << 13));
    rng ^= ((rng >> 17));
    rng ^= ((rng << 5));
    return rng;
}
static void seed(uint32_t s) {
    rng_seed = s;
    rng = ((s ? s : 2463534242u));
    for (int i = 0; (i < 4); (i++))
        xs32();
}

// rand -> 0.0 以上 1.0 未満、rand(n) -> 0 以上 n 未満の整数（n が Float なら 0.0 以上 n 未満）
static void c_rand(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    const double u = (((double)xs32() / 4294967296.0));
    if ((((argc >= 1) && (mrbc_type(v[1]) == MRBC_TT_INTEGER)) &&
         (v[1].i > 0))) {
        SET_INT_RETURN((mrbc_int_t)(u * (double)v[1].i));
        return;
    }
    if (((argc >= 1) && (mrbc_type(v[1]) == MRBC_TT_FLOAT))) {
        SET_FLOAT_RETURN((u * v[1].d));
        return;
    }
    SET_FLOAT_RETURN(u);
}

// srand(n = 時刻) -> 前の種
static void c_srand(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    const uint32_t old = rng_seed;
    int32_t s;
    seed((((argc >= 1) && num((&v[1]), (&s))) ? (uint32_t)s : rbm_seed()));
    SET_INT_RETURN((mrbc_int_t)(old & 0x7FFFFFFFu));
}

// ---- Machine::FrameBuffer ----
static uint16_t color(const mrbc_value *v) {
    int32_t c = 0;
    num(v, (&c));
    return (uint16_t)c;
}

static void c_width(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    (void)argc;
    SET_INT_RETURN(RBM_W);
}
static void c_height(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    (void)argc;
    SET_INT_RETURN(RBM_H);
}

static void c_clear(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    const uint16_t c = (((argc >= 1) ? (uint16_t)color((&v[1])) : 0));
    if ((rbm_fb_bits() == 16)) {
        rbm_fb_clear(c);
    } else {
        // CLUT8/CLUT4 の全面も、書いている間だけ FB を隠す（表示の取得と PSRAM でぶつからない。
        // 2026-11-03: mode3.rb の glitch 切り分け。16 ビットの道と同じ作法）
        const bool was = rbm_fb_visible();
        if (was)
            rbm_set_fb_visible(false);
        fill(rbm_fb(), 0, 0, RBM_W, RBM_H, c);
        if (was)
            rbm_set_fb_visible(true);
    }
    SET_NIL_RETURN();
}

static void c_pset(mrbc_vm *vm, mrbc_value v[], int argc) {
    int32_t a[3];
    if ((!nums(vm, v, argc, 3, a)))
        return;
    put(rbm_fb(), a[0], a[1], (uint16_t)a[2]);
    SET_NIL_RETURN();
}

static void c_pget(mrbc_vm *vm, mrbc_value v[], int argc) {
    int32_t a[2];
    if ((!nums(vm, v, argc, 2, a)))
        return;
    if ((((uint32_t)a[0] >= (uint32_t)RBM_W) ||
         ((uint32_t)a[1] >= (uint32_t)RBM_H))) {
        SET_NIL_RETURN();
        return;
    }
    SET_INT_RETURN(rbm_fb()[((a[1] * RBM_W) + a[0])]);
}

static void c_line(mrbc_vm *vm, mrbc_value v[], int argc) {
    int32_t a[5];
    if ((!nums(vm, v, argc, 5, a)))
        return;
    line(rbm_fb(), a[0], a[1], a[2], a[3], (uint16_t)a[4]);
    SET_NIL_RETURN();
}

// rect(x, y, w, h, color): 外枠
static void c_rect(mrbc_vm *vm, mrbc_value v[], int argc) {
    int32_t a[5];
    if ((!nums(vm, v, argc, 5, a)))
        return;
    const int32_t x = a[0], y = a[1], w = a[2], h = a[3];
    const uint16_t c = (uint16_t)a[4];
    if (((w > 0) && (h > 0))) {
        uint16_t *fb = rbm_fb();
        const int32_t x1 = clampc(((x + w) - 1)), y1 = clampc(((y + h) - 1));
        hline(fb, x, x1, y, c);
        hline(fb, x, x1, y1, c);
        vline(fb, x, y, y1, c);
        vline(fb, x1, y, y1, c);
    }
    SET_NIL_RETURN();
}

// fill_rect(x, y, w, h, color): 塗りつぶし
static void c_fill_rect(mrbc_vm *vm, mrbc_value v[], int argc) {
    int32_t a[5];
    if ((!nums(vm, v, argc, 5, a)))
        return;
    fill(rbm_fb(), a[0], a[1], a[2], a[3], (uint16_t)a[4]);
    SET_NIL_RETURN();
}

bool rbmachine_init(mrbc_vm *vm) {
    cls_machine = mrbc_define_class(vm, "Machine", 0);
    cls_fb = mrbc_define_class_under(vm, cls_machine, "FrameBuffer", 0);
    mrbc_define_method(vm, cls_machine, "mode", c_mode);
    mrbc_define_method(vm, cls_machine, "mode=", c_set_mode);
    mrbc_define_method(vm, cls_machine, "fb_visible?", c_fb_visible);
    mrbc_define_method(vm, cls_machine, "fb_visible=", c_set_fb_visible);
    mrbc_define_method(vm, cls_machine, "text_visible?", c_text_visible);
    mrbc_define_method(vm, cls_machine, "text_visible=", c_set_text_visible);
    mrbc_define_method(vm, cls_machine, "vsync", c_vsync);
    mrbc_define_method(vm, cls_machine, "rgb", c_rgb);
    mrbc_define_method(vm, cls_machine, "fb", c_fb);
    mrbc_define_method(vm, cls_machine, "ms", c_ms);
    mrbc_define_method(vm, cls_machine, "pages", c_pages);
    mrbc_define_method(vm, cls_machine, "display_page", c_disp_page);
    mrbc_define_method(vm, cls_machine, "display_page=", c_set_disp_page);
    mrbc_define_method(vm, cls_machine, "write_page", c_write_page);
    mrbc_define_method(vm, cls_machine, "write_page=", c_set_write_page);
    mrbc_define_method(vm, 0, "rand", c_rand);
    mrbc_define_method(vm, 0, "srand", c_srand);
    seed(rbm_seed());
    mrbc_define_method(vm, cls_fb, "width", c_width);
    mrbc_define_method(vm, cls_fb, "height", c_height);
    mrbc_define_method(vm, cls_fb, "clear", c_clear);
    mrbc_define_method(vm, cls_fb, "pset", c_pset);
    mrbc_define_method(vm, cls_fb, "pget", c_pget);
    mrbc_define_method(vm, cls_fb, "line", c_line);
    mrbc_define_method(vm, cls_fb, "rect", c_rect);
    mrbc_define_method(vm, cls_fb, "fill_rect", c_fill_rect);
    return true;
}
