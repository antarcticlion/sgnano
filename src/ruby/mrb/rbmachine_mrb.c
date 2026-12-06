// Ruby の Machine クラスの mruby 版（試作、2026-10-16）。口は mruby/c 版（src/ruby/rbmachine.c）と同じ。
// Machine::FrameBuffer・Machine::Bitmap・Machine::LowRes は rbmachine_fb_mrb.c・rbmachine_bitmap_mrb.c・
// rbmachine_lowres_mrb.c に分けた（2026-10-29）。下回りは rbmach.h（rbrun.c）を共通に使う。
// rand / srand は mruby の mruby-random にあるので、ここでは足さない
#include "rbmachine_internal.h"
#include "rbvm_internal.h"
#include "rbcore.h"
#include "rbmach.h"
#include "rbterm.h"
#include "video/text.h"
#include <mruby.h>
#include <mruby/array.h>
#include <mruby/string.h>
#include <mruby/hash.h>
#include <stdio.h>
#include <string.h>
#include <mruby/class.h>
#include <mruby/value.h>

#define cls_fb (rb_vm_ctx(mrb)->cls_fb)
#define cls_bm (rb_vm_ctx(mrb)->cls_bm)
#define cls_lr (rb_vm_ctx(mrb)->cls_lr)
#define pad_cur (rb_vm_ctx(mrb)->pad_cur)
#define pad_prev (rb_vm_ctx(mrb)->pad_prev)

// 数（Integer か Float。Float は切り捨て）
int32_t rbm_num(mrb_state *mrb, mrb_value v) {
    if (mrb_integer_p(v))
        return (int32_t)mrb_integer(v);
    if (mrb_float_p(v)) {
        const double d = mrb_float(v);
        if ((d < -1e9))
            return -1000000000;
        if ((d > 1e9))
            return 1000000000;
        int32_t i = (int32_t)d;
        if (((d < 0) && ((double)i != d)))
            i--;
        return i;
    }
    mrb_raise(mrb, E_TYPE_ERROR, "a number is expected");
    return 0;
}

// 引数をちょうど n 個の数で受け取る。mrb_get_args の "*" は引数を新しい配列に写すので（呼ぶたびに作って捨てる。pset 1 回が約 50µs 重かった）、
// 写さない mrb_get_argc / mrb_get_argv で読む
void rbm_nums(mrb_state *mrb, int n, int32_t *out) {
    const mrb_int argc = mrb_get_argc(mrb);
    const mrb_value *argv = mrb_get_argv(mrb);
    if ((argc < n))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "wrong number of arguments (given %i, expected %i)", argc,
                   (mrb_int)n);
    for (int i = 0; (i < n); (i++))
        out[i] = rbm_num(mrb, argv[i]);
}

// ---- Machine ----
static mrb_value m_mode(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(rbm_mode());
}
static mrb_value m_set_mode(mrb_state *mrb, mrb_value self) {
    int32_t m;
    rbm_nums(mrb, 1, (&m));
    if (((m < 0) || (m > 9)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "screen mode %i is not supported (0..9)", (mrb_int)m);
    const char *e = rbm_set_mode((int)m);
    if (e)
        mrb_raise(mrb, E_RUNTIME_ERROR, e);
    return mrb_fixnum_value(m);
}
static mrb_value m_fb_visible(mrb_state *mrb, mrb_value self) {
    return mrb_bool_value(rbm_fb_visible());
}
static mrb_value m_set_fb_visible(mrb_state *mrb, mrb_value self) {
    mrb_bool b;
    mrb_get_args(mrb, "b", (&b));
    rbm_set_fb_visible(b);
    return mrb_bool_value(rbm_fb_visible());
}
static mrb_value m_text_visible(mrb_state *mrb, mrb_value self) {
    return mrb_bool_value(rbm_text_visible());
}
// 2026-11-13: 次に画面モードを変えるとき、ローレゾ面は 16KB のパターンでよい（VGM の合成の区画を借りずに開く。SGX の SGX_MODE_LR_SMALL）。
// 変数はファームの video/screen.c（ホストの試しは rbmach_host.c）。screen.h は pico の頭書きを引くので取り込まない
extern bool screen_lowres_allow_small;
static mrb_value m_lowres_small(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_bool_value(screen_lowres_allow_small);
}
static mrb_value m_set_lowres_small(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_bool b;
    mrb_get_args(mrb, "b", (&b));
    screen_lowres_allow_small = b;
    return mrb_bool_value(b);
}
// 2026-11-29（α3、SPEC_lowres_bg4.md）: 次に画面モードを変えるとき、ローレゾ面の BG を何面で開くか（1〜4。0 = 既定の 2 面）。SGX の SGX_MODE_LR_BG3 / BG4
extern uint8_t screen_lowres_planes;
static mrb_value m_lowres_planes(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_fixnum_value((screen_lowres_planes ? screen_lowres_planes : 2));
}
static mrb_value m_set_lowres_planes(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int n;
    mrb_get_args(mrb, "i", (&n));
    if (((n < 1) || (n > 4)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "lowres_planes is 1..4");
    screen_lowres_planes = (uint8_t)n;
    return mrb_fixnum_value(n);
}
static mrb_value m_set_text_visible(mrb_state *mrb, mrb_value self) {
    mrb_bool b;
    mrb_get_args(mrb, "b", (&b));
    rbm_set_text_visible(b);
    return mrb_bool_value(rbm_text_visible());
}
// ---- パッドの写し（2026-10-18）: vsync のたびに（か pad_update で）全パッドの状態を写し、押した瞬間・離した瞬間は前の写しとの差で決める ----
// 写しのビット: ボタン 1〜28 番 = bit0〜27、向き（十字キーか左スティック）= 29 上・30 下・31 左・32 右（bit28〜31）
#define PADS 4
#define PAD_UP 29
#define PAD_DOWN 30
#define PAD_LEFT 31
#define PAD_RIGHT 32
#define STICK_DIR 64 // 左スティックを向きとして数える振れ（-127..127 の半分）
static uint32_t pad_bits(int i) {
    rbm_pad_t v;
    if ((!rbm_pad(i, (&v))))
        return 0;
    uint32_t b = ((v.buttons & 0x0FFFFFFFu));
    static const uint8_t hat_dir[8] = {
        1,         ((1 | 8)), 8,        ((2 | 8)), 2,
        ((2 | 4)), 4,         ((1 | 4))}; // 上・右上・右・右下・下・左下・左・左上（1 上 2 下 4 左 8 右）
    unsigned d = (((v.hat < 8u) ? hat_dir[v.hat] : 0u));
    if ((v.axes_mask & 1u)) {
        if ((v.axis[0] <= -STICK_DIR))
            d |= 4u;
        else if ((v.axis[0] >= STICK_DIR))
            d |= 8u;
    }
    if ((v.axes_mask & 2u)) {
        if ((v.axis[1] <= -STICK_DIR))
            d |= 1u;
        else if ((v.axis[1] >= STICK_DIR))
            d |= 2u;
    }
    return ((b | ((uint32_t)d << 28)));
}
static void pad_snap(mrb_state *mrb) {
    for (int i = 0; (i < PADS); (i++)) {
        pad_prev[i] = pad_cur[i];
        pad_cur[i] = pad_bits(i);
    }
}
static uint32_t pad_mask(mrb_state *mrb, mrb_int i, mrb_int n) {
    if (((i < 0) || (i >= PADS)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "no such pad %i (0..3)", i);
    if (((n < 1) || (n > 32)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "button %i is out of range (1..32)",
                   n);
    return ((1u << (n - 1)));
}
static mrb_value m_pad_update(mrb_state *mrb, mrb_value self) {
    pad_snap(mrb);
    return mrb_nil_value();
}
static mrb_value
m_pad_button(mrb_state *mrb, mrb_value self) { // いま押している（写しの時点で）
    mrb_int i, n;
    mrb_get_args(mrb, "ii", (&i), (&n));
    return mrb_bool_value(((pad_cur[(i & 3)] & pad_mask(mrb, i, n)) != 0));
}
static mrb_value
m_pad_pressed(mrb_state *mrb,
              mrb_value self) { // 前の写しで離していて、いまの写しで押している
    mrb_int i, n;
    mrb_get_args(mrb, "ii", (&i), (&n));
    const uint32_t m = pad_mask(mrb, i, n);
    return mrb_bool_value(
        ((pad_cur[(i & 3)] & m) && (!(pad_prev[(i & 3)] & m))));
}
static mrb_value m_pad_released(mrb_state *mrb, mrb_value self) {
    mrb_int i, n;
    mrb_get_args(mrb, "ii", (&i), (&n));
    const uint32_t m = pad_mask(mrb, i, n);
    return mrb_bool_value(
        ((!(pad_cur[(i & 3)] & m)) && (pad_prev[(i & 3)] & m)));
}
static mrb_value m_pad_dir(mrb_state *mrb,
                           mrb_value self) { // [dx, dy]（-1 / 0 / 1。上が -1）
    mrb_int i;
    mrb_get_args(mrb, "i", (&i));
    (void)pad_mask(mrb, i, 1);
    const uint32_t d = ((pad_cur[i] >> 28));
    mrb_value v[2] = {mrb_fixnum_value(((d & 8u) ? 1 : ((d & 4u) ? -1 : 0))),
                      mrb_fixnum_value(((d & 2u) ? 1 : ((d & 1u) ? -1 : 0)))};
    return mrb_ary_new_from_values(mrb, 2, v);
}
// 軸 a（0 X・1 Y・2 Z・3 Rx・4 Ry・5 Rz）を -1.0..1.0 に。dead（既定 0.15）より内は 0.0、外は 0..1 に広げ直す。無い軸・つながっていなければ 0.0
static double axis_f(int i, int a, double dead) {
    rbm_pad_t v;
    if (((((a < 0) || (a >= RBM_PAD_AXES)) || (!rbm_pad(i, (&v)))) ||
         (!(v.axes_mask & (1u << a)))))
        return 0.0;
    double x = ((v.axis[a] / 127.0));
    if ((x > 1.0))
        x = 1.0;
    if ((x < -1.0))
        x = -1.0;
    const double m = (((x < 0) ? (-x) : x));
    if ((m <= dead))
        return 0.0;
    const double r = (((m - dead) / (1.0 - dead)));
    return (((x < 0) ? (-r) : r));
}
static mrb_value m_pad_axis(mrb_state *mrb, mrb_value self) {
    mrb_int i, a;
    mrb_float dead = 0.15;
    mrb_get_args(mrb, "ii|f", (&i), (&a), (&dead));
    (void)pad_mask(mrb, i, 1);
    if (((a < 0) || (a >= RBM_PAD_AXES)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "axis %i is out of range (0..5)", a);
    return mrb_float_value(mrb, axis_f((int)i, (int)a, dead));
}
// スティック [x, y]（-1.0..1.0）。:left = X・Y、:right = Z・Rz があればそれ（F310 など）、無ければ Rx・Ry
static mrb_value m_pad_stick(mrb_state *mrb, mrb_value self) {
    mrb_int i;
    mrb_sym side;
    mrb_float dead = 0.15;
    mrb_get_args(mrb, "in|f", (&i), (&side), (&dead));
    (void)pad_mask(mrb, i, 1);
    int ax = 0, ay = 1;
    if ((side == mrb_intern_lit(mrb, "right"))) {
        rbm_pad_t v;
        const bool zrz =
            (((rbm_pad((int)i, (&v)) && (v.axes_mask & (1u << 2))) &&
              (v.axes_mask & (1u << 5))));
        ax = ((zrz ? 2 : 3));
        ay = ((zrz ? 5 : 4));
    } else if ((side != mrb_intern_lit(mrb, "left")))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "side must be :left or :right");
    mrb_value v[2] = {mrb_float_value(mrb, axis_f((int)i, ax, dead)),
                      mrb_float_value(mrb, axis_f((int)i, ay, dead))};
    return mrb_ary_new_from_values(mrb, 2, v);
}

static mrb_value m_vsync(mrb_state *mrb, mrb_value self) {
    mrb_int n = 1;
    mrb_get_args(mrb, "|i", (&n));
    if ((n > 0))
        rbm_wait_frames((unsigned)((n > 3600) ? 3600 : n));
    pad_snap(mrb); // パッドを写す（押した瞬間・離した瞬間は vsync ごとの差）
    return mrb_nil_value();
}
static mrb_value m_rgb(mrb_state *mrb, mrb_value self) {
    int32_t a[3];
    rbm_nums(mrb, 3, a);
    for (int i = 0; (i < 3); (i++))
        a[i] = (((a[i] < 0) ? 0 : ((a[i] > 255) ? 255 : a[i])));
    return mrb_fixnum_value(
        rbm_rgb((unsigned)a[0], (unsigned)a[1], (unsigned)a[2]));
}
static mrb_value m_fb(mrb_state *mrb, mrb_value self) {
    return mrb_obj_new(mrb, cls_fb, 0, NULL);
}
static mrb_value m_ms(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value((mrb_int)(rbm_ms() & 0x7FFFFFFFu));
}
static mrb_value m_clock_set(mrb_state *mrb, mrb_value self) {
    return mrb_bool_value(rbm_clock_set());
} // 時計（NTP）を合わせてあるか
// ---- キー（2026-10-16）----
static mrb_value m_key(mrb_state *mrb, mrb_value self) {
    const int k = rbm_key(false);
    return (((k < 0) ? mrb_nil_value() : mrb_fixnum_value(k)));
}
static mrb_value m_wait_key(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(rbm_key(true));
}
static mrb_value m_clear_keys(mrb_state *mrb, mrb_value self) {
    rbm_key_clear();
    return mrb_nil_value();
}
static mrb_value m_keyboard(mrb_state *mrb, mrb_value self) {
    return mrb_bool_value(rbm_keyboard());
}
// key_down?(キー): Integer（キーのコード・Machine::KEY_*）か 1 文字の String（"a"・" " など）
static int key_arg(mrb_state *mrb) {
    mrb_value k;
    mrb_get_args(mrb, "o", (&k));
    if (mrb_string_p(k)) {
        if ((!RSTRING_LEN(k)))
            mrb_raise(mrb, E_ARGUMENT_ERROR, "empty key");
        return (uint8_t)RSTRING_PTR(k)[0];
    }
    return (int)mrb_as_int(mrb, k);
}
static mrb_value m_key_down(mrb_state *mrb, mrb_value self) {
    return mrb_bool_value(rbm_key_down(key_arg(mrb)));
}
// key_name(コード): "a"・"Enter"・"Up"・"F1"・"Ctrl-A" など（表示・ログ用）
static mrb_value m_key_name(mrb_state *mrb, mrb_value self) {
    mrb_int k;
    mrb_get_args(mrb, "i", (&k));
    static const char *const sp[] = {"Up",   "Down", "Left", "Right", "PgUp",
                                     "PgDn", "Home", "End",  "Ins",   "IME"};
    char b[16];
    if ((k == 0x0D))
        return mrb_str_new_lit(mrb, "Enter");
    if ((k == 0x08))
        return mrb_str_new_lit(mrb, "BS");
    if ((k == 0x09))
        return mrb_str_new_lit(mrb, "Tab");
    if ((k == 0x1B))
        return mrb_str_new_lit(mrb, "ESC");
    if ((k == 0x7F))
        return mrb_str_new_lit(mrb, "Del");
    if ((k == 0x20))
        return mrb_str_new_lit(mrb, "Space");
    if (((k >= 0x01) && (k <= 0x1A))) {
        snprintf(b, sizeof b, "Ctrl-%c", (char)(('A' + k) - 1));
        return mrb_str_new_cstr(mrb, b);
    }
    if (((k > 0x20) && (k < 0x7F))) {
        b[0] = (char)k;
        return mrb_str_new(mrb, b, 1);
    }
    if (((k >= 0x81) && (k <= 0x8C))) {
        snprintf(b, sizeof b, "F%d", (int)(k - 0x80));
        return mrb_str_new_cstr(mrb, b);
    }
    if (((k >= 0xA1) && (k <= 0xAC))) {
        snprintf(b, sizeof b, "Shift+F%d", (int)(k - 0xA0));
        return mrb_str_new_cstr(mrb, b);
    }
    if (((k >= 0x90) && (k <= 0x99)))
        return mrb_str_new_cstr(mrb, sp[(k - 0x90)]);
    if ((k == 0x100))
        return mrb_str_new_lit(mrb, "Shift");
    if ((k == 0x101))
        return mrb_str_new_lit(mrb, "Ctrl");
    if ((k == 0x102))
        return mrb_str_new_lit(mrb, "Alt");
    snprintf(b, sizeof b, "0x%02x", (unsigned)k);
    return mrb_str_new_cstr(mrb, b);
}

static mrb_value m_pages(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(rbm_pages());
}
static mrb_value m_disp_page(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(rbm_disp_page());
}
static mrb_value m_write_page(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(rbm_write_page());
}
static int32_t page_arg(mrb_state *mrb) {
    int32_t p;
    rbm_nums(mrb, 1, (&p));
    if (((p < 0) || (p >= rbm_pages())))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "page %i is out of range (0..%i)",
                   (mrb_int)p, (mrb_int)(rbm_pages() - 1));
    return p;
}
static mrb_value m_set_disp_page(mrb_state *mrb, mrb_value self) {
    const int32_t p = page_arg(mrb);
    rbm_set_disp_page(p);
    return mrb_fixnum_value(p);
}
static mrb_value m_set_write_page(mrb_state *mrb, mrb_value self) {
    const int32_t p = page_arg(mrb);
    rbm_set_write_page(p);
    return mrb_fixnum_value(p);
}

// ---- 機械の状態（読むだけ、2026-10-17）: 値は Hash（記号の鍵）。テスト用アプリの Ruby 版（samples/ruby/testapp/）が使う ----
static void hset(mrb_state *mrb, mrb_value h, const char *k, mrb_value v) {
    mrb_hash_set(mrb, h, mrb_symbol_value(mrb_intern_cstr(mrb, k)), v);
}
static void hint(mrb_state *mrb, mrb_value h, const char *k, uint32_t v) {
    hset(mrb, h, k,
         mrb_fixnum_value((mrb_int)((v > 0x7FFFFFFFu) ? 0x7FFFFFFFu : v)));
}
// Machine.video_info -> {timing:, mode_name:, fb:, line_hz:, frame_hz:（Float）, frames:, underrun:, fifo_stall:, recover:, late_start:, late_render:, pair_max: [us, us]}
static mrb_value m_video_info(mrb_state *mrb, mrb_value self) {
    rbm_video_info_t v;
    rbm_video_info((&v));
    mrb_value h = mrb_hash_new(mrb);
    hset(mrb, h, "timing", mrb_str_new_cstr(mrb, v.timing));
    hset(mrb, h, "mode_name", mrb_str_new_cstr(mrb, v.mode_name));
    hset(mrb, h, "fb", mrb_str_new_cstr(mrb, v.fb_name));
    hint(mrb, h, "line_hz", v.line_hz);
    hset(mrb, h, "frame_hz",
         mrb_float_value(mrb, ((mrb_float)v.frame_hz_x100 / 100.0f)));
    hint(mrb, h, "frames", v.frames);
    hint(mrb, h, "underrun", v.underrun);
    hint(mrb, h, "fifo_stall", v.fifo_stall);
    hint(mrb, h, "recover", v.recover);
    hint(mrb, h, "late_start", v.late_start);
    hint(mrb, h, "late_render", v.late_render);
    mrb_value pm[2] = {mrb_fixnum_value((mrb_int)v.pair_us[0]),
                       mrb_fixnum_value((mrb_int)v.pair_us[1])};
    hset(mrb, h, "pair_max", mrb_ary_new_from_values(mrb, 2, pm));
    return h;
}
// Machine.core_stat -> {idle_pct:, busy_pct:, sub_pct:, wait_pct:, idle_us:, busy_us:, sub_us:, wait_us:, pair_max: [us, us], pairs: [n, n], min_ready:}
static mrb_value m_core_stat(mrb_state *mrb, mrb_value self) {
    (void)self;
    rbm_core_stat_t s;
    rbm_core_stat((&s));
    uint32_t sub_pct_x10 = 0, sub_us = 0;
    rbm_core_stat_sub((&sub_pct_x10), (&sub_us));
    uint32_t wait_pct_x10 = 0, wait_us = 0; // 2026-12-04、ABI 5.34
    rbm_core_stat_wait((&wait_pct_x10), (&wait_us));
    mrb_value h = mrb_hash_new(mrb);
    hset(mrb, h, "idle_pct",
         mrb_float_value(mrb, ((mrb_float)s.idle_pct_x10 / 10.0f)));
    hset(mrb, h, "busy_pct",
         mrb_float_value(mrb, ((mrb_float)s.busy_pct_x10 / 10.0f)));
    hset(mrb, h, "sub_pct",
         mrb_float_value(mrb, ((mrb_float)sub_pct_x10 / 10.0f)));
    hint(mrb, h, "idle_us", s.idle_us);
    hint(mrb, h, "busy_us", s.busy_us);
    hint(mrb, h, "sub_us", sub_us);
    hset(mrb, h, "wait_pct",
         mrb_float_value(mrb, ((mrb_float)wait_pct_x10 / 10.0f)));
    hint(mrb, h, "wait_us", wait_us);
    mrb_value pm[2] = {mrb_fixnum_value((mrb_int)s.pair_max_us[0]),
                       mrb_fixnum_value((mrb_int)s.pair_max_us[1])};
    hset(mrb, h, "pair_max", mrb_ary_new_from_values(mrb, 2, pm));
    mrb_value pa[2] = {mrb_fixnum_value((mrb_int)s.pairs[0]),
                       mrb_fixnum_value((mrb_int)s.pairs[1])};
    hset(mrb, h, "pairs", mrb_ary_new_from_values(mrb, 2, pa));
    hint(mrb, h, "min_ready", s.min_ready);
    return h;
}
// Machine.core_id -> 0 (Core 0) or 1 (Core 1)
static mrb_value m_core_id(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_fixnum_value((mrb_int)rbm_core_id());
}
// Machine.tasks -> [{name:, state:, core:, prio:, base_prio:, current:, suspended:, qmi:, stack_size:, stack_unused:, run_us:, switches:}, ...]
static mrb_value m_tasks(mrb_state *mrb, mrb_value self) {
    (void)self;
    static const char *const st_names[] = {"?", "ready", "blocked", "sleep",
                                           "dead"};
    rbm_task_info_t ti[32];
    const unsigned n = rbm_task_info(ti, 32);
    const unsigned show = (((n < 32u) ? n : 32u));
    mrb_value ary = mrb_ary_new_capa(mrb, (mrb_int)show);
    for (unsigned i = 0; (i < show); (i++)) {
        mrb_value h = mrb_hash_new(mrb);
        const char *sn = (((ti[i].state <= 4u) ? st_names[ti[i].state] : "?"));
        hset(mrb, h, "name", mrb_str_new_cstr(mrb, ti[i].name));
        hset(mrb, h, "state", mrb_str_new_cstr(mrb, sn));
        hint(mrb, h, "core", ti[i].core);
        hint(mrb, h, "prio", ti[i].prio);
        hint(mrb, h, "base_prio", ti[i].base_prio);
        hset(mrb, h, "current", mrb_bool_value((ti[i].current != 0)));
        hset(mrb, h, "suspended", mrb_bool_value((ti[i].suspended != 0)));
        hint(mrb, h, "qmi", ti[i].qmi);
        hint(mrb, h, "stack_size", ti[i].stack_size);
        hint(mrb, h, "stack_unused", ti[i].stack_unused);
        hint(mrb, h, "run_us", ti[i].run_us);
        hint(mrb, h, "switches", ti[i].switches);
        mrb_ary_push(mrb, ary, h);
    }
    return ary;
}
// Machine.sys_info -> {uptime:, mem_free:, mem_largest:, usb_devices:, hubs:, pads:, usb_reinit:, usb_wedged:, keyboard:, kbd_vid:, kbd_pid:, kbd_leds:, mouse:}
static mrb_value m_sys_info(mrb_state *mrb, mrb_value self) {
    rbm_sys_info_t v;
    rbm_sys_info((&v));
    mrb_value h = mrb_hash_new(mrb);
    hint(mrb, h, "uptime", v.uptime_s);
    hint(mrb, h, "mem_free", v.mem_free);
    hint(mrb, h, "mem_largest", v.mem_largest);
    hint(mrb, h, "usb_devices", v.usb_devices);
    hint(mrb, h, "hubs", v.hubs);
    hint(mrb, h, "pads", v.pads);
    hint(mrb, h, "usb_reinit", v.usb_reinit);
    hint(mrb, h, "usb_wedged", v.usb_wedged);
    hset(mrb, h, "keyboard", mrb_bool_value(v.kbd));
    hint(mrb, h, "kbd_vid", v.kbd_vid);
    hint(mrb, h, "kbd_pid", v.kbd_pid);
    hint(mrb, h, "kbd_leds", v.kbd_leds);
    hset(mrb, h, "mouse", mrb_bool_value(v.mouse));
    return h;
}
// ---- ヒープ（2026-11-03）----
// Machine.heap_reserve(512*1024) で最小ヒープを上げる。戻り値は、いま確保してある合計
static mrb_value m_heap_reserve(mrb_state *mrb, mrb_value self) {
    mrb_int n;
    mrb_get_args(mrb, "i", (&n));
    if ((n <= 0))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "heap_reserve needs a positive size");
    return mrb_fixnum_value((mrb_int)rb_core_heap_reserve((uint32_t)n));
}
static mrb_value m_heap_total(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value((mrb_int)rb_core_heap_total());
}
static mrb_value m_heap_free(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value((mrb_int)rb_core_heap_free());
}
static mrb_value m_heap_min(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value((mrb_int)rb_core_heap_min());
}
static mrb_value m_heap_info(mrb_state *mrb, mrb_value self) {
    uint32_t total = 0, used = 0, fr = 0, frags = 0;
    rb_heap_stat((&total), (&used), (&fr), (&frags));
    mrb_value h = mrb_hash_new(mrb);
    hint(mrb, h, "min", rb_core_heap_min());
    hint(mrb, h, "total", total);
    hint(mrb, h, "used", used);
    hint(mrb, h, "free", fr);
    return h;
}

// Machine.mouse -> {connected:, buttons:（bit0 左・bit1 右・bit2 中）, x:, y:, wheel:（起動からの累計）}
static mrb_value m_mouse(mrb_state *mrb, mrb_value self) {
    rbm_mouse_t v;
    rbm_mouse((&v));
    mrb_value h = mrb_hash_new(mrb);
    hset(mrb, h, "connected", mrb_bool_value(v.connected));
    hint(mrb, h, "buttons", v.buttons);
    hset(mrb, h, "x", mrb_fixnum_value(v.x));
    hset(mrb, h, "y", mrb_fixnum_value(v.y));
    hset(mrb, h, "wheel", mrb_fixnum_value(v.wheel));
    return h;
}
// Machine.tablet -> {connected:, ready:, name:, proximity:, tool:（:pen / :eraser / :mouse / nil）, x:, y:, pressure:, x_max:, y_max:,
//   pressure_max:, tip:, button1:, button2:, pad:（bit0 / bit1 = 板のボタン）, wheel:（起動からの累計）}（2026-10-23）
static mrb_value m_tablet(mrb_state *mrb, mrb_value self) {
    rbm_tablet_t v;
    rbm_tablet((&v));
    mrb_value h = mrb_hash_new(mrb);
    static const char *const tools[] = {NULL, "pen", "eraser", "mouse"};
    hset(mrb, h, "connected", mrb_bool_value(v.connected));
    hset(mrb, h, "ready", mrb_bool_value(v.ready));
    hset(mrb, h, "name",
         (v.name ? mrb_str_new_cstr(mrb, v.name) : mrb_nil_value()));
    hset(mrb, h, "proximity", mrb_bool_value(v.proximity));
    hset(mrb, h, "tool",
         (((v.tool >= 1) && (v.tool <= 3))
              ? mrb_symbol_value(mrb_intern_cstr(mrb, tools[v.tool]))
              : mrb_nil_value()));
    hint(mrb, h, "x", v.x);
    hint(mrb, h, "y", v.y);
    hint(mrb, h, "pressure", v.pressure);
    hint(mrb, h, "x_max", v.x_max);
    hint(mrb, h, "y_max", v.y_max);
    hint(mrb, h, "pressure_max", v.pressure_max);
    hset(mrb, h, "tip", mrb_bool_value(v.tip));
    hset(mrb, h, "button1", mrb_bool_value(v.button1));
    hset(mrb, h, "button2", mrb_bool_value(v.button2));
    hint(mrb, h, "pad", v.pad);
    hset(mrb, h, "wheel", mrb_fixnum_value(v.wheel));
    return h;
}
// Machine.pad(i) -> nil（つながっていない）か {vid:, pid:, layout:, hat:（0..7 = 上から時計回り、8 = 中立）,
// buttons:（bit0 = 1 番。DS3/Switch は F310 の並びに正規化）, buttons_raw:（記述子の生）, buttons_n:, axes: [6 個、無い軸は nil]}
static mrb_value m_pad_rumble(mrb_state *mrb, mrb_value self) {
    mrb_int i, weak, strong;
    mrb_get_args(mrb, "iii", (&i), (&weak), (&strong));
    return mrb_bool_value(rbm_pad_rumble((int)i, (int)weak, (int)strong));
}
static mrb_value m_pad(mrb_state *mrb, mrb_value self) {
    mrb_int i;
    mrb_get_args(mrb, "i", (&i));
    rbm_pad_ex_t v;
    if ((!rbm_pad_ex((int)i, (&v))))
        return mrb_nil_value();
    mrb_value h = mrb_hash_new(mrb);
    hint(mrb, h, "vid", v.base.vid);
    hint(mrb, h, "pid", v.base.pid);
    hint(mrb, h, "layout", v.layout);
    hint(mrb, h, "hat", ((v.base.hat < 8u) ? v.base.hat : 8u));
    hint(mrb, h, "buttons", v.base.buttons);
    hint(mrb, h, "buttons_raw", v.buttons_raw);
    hint(mrb, h, "buttons_n", v.base.buttons_n);
    mrb_value ax[RBM_PAD_AXES];
    for (int a = 0; (a < RBM_PAD_AXES); (a++))
        ax[a] =
            (((v.base.axes_mask & (1u << a)) ? mrb_fixnum_value(v.base.axis[a])
                                             : mrb_nil_value()));
    hset(mrb, h, "axes", mrb_ary_new_from_values(mrb, RBM_PAD_AXES, ax));
    return h;
}
// Machine.storage(i) -> nil か {vendor:, product:, mb:}（USB ストレージ、0〜3）
static mrb_value m_storage(mrb_state *mrb, mrb_value self) {
    mrb_int i;
    mrb_get_args(mrb, "i", (&i));
    rbm_msc_t v;
    if ((!rbm_msc((int)i, (&v))))
        return mrb_nil_value();
    mrb_value h = mrb_hash_new(mrb);
    hset(mrb, h, "vendor", mrb_str_new_cstr(mrb, v.vendor));
    hset(mrb, h, "product", mrb_str_new_cstr(mrb, v.product));
    hint(mrb, h, "mb", v.mb);
    return h;
}

// ---- CLUT8 のパレット（2026-10-17、画面モード 3）----
int32_t rbm_idx_arg(mrb_state *mrb, int32_t v, int32_t n, const char *what) {
    if (((v < 0) || (v >= n)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "%s %i is out of range (0..%i)", what,
                   (mrb_int)v, (mrb_int)(n - 1));
    return v;
}
// fb_palette(i, r, g, b): 色の番号 i（0〜255）の色を決める（r, g, b は 0〜255）。fb_palette(i) は [r, g, b]
static mrb_value m_fb_palette(mrb_state *mrb, mrb_value self) {
    const mrb_int argc = mrb_get_argc(mrb);
    if ((argc == 1)) {
        int32_t i;
        rbm_nums(mrb, 1, (&i));
        rbm_idx_arg(mrb, i, 256, "color");
        const uint16_t c = rbm_fb_palette_get(i);
        mrb_value v[3] = {mrb_fixnum_value((((c & 31) * 255) / 31)),
                          mrb_fixnum_value(((((c >> 5) & 31) * 255) / 31)),
                          mrb_fixnum_value(((((c >> 10) & 31) * 255) / 31))};
        return mrb_ary_new_from_values(mrb, 3, v);
    }
    int32_t a[4];
    rbm_nums(mrb, 4, a);
    rbm_idx_arg(mrb, a[0], 256, "color");
    rbm_fb_palette(a[0], rbm_rgb((unsigned)(a[1] & 255), (unsigned)(a[2] & 255),
                                 (unsigned)(a[3] & 255)));
    return mrb_nil_value();
}

// ---- テキストの属性・位置（2026-10-16）。端末（rbterm.c）の 28 行 x 80 桁へ ----
static uint32_t attr_arg(mrb_state *mrb, mrb_value v) {
    const int32_t a = rbm_num(mrb, v);
    if (((a < 0) || (a > 0x01FFFFFF)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "bad text attribute %i (Machine.tattr makes one)",
                   (mrb_int)a);
    return (uint32_t)a;
}
static mrb_value m_text_attr(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value((mrb_int)rbterm_attr());
}
static mrb_value m_set_text_attr(mrb_state *mrb, mrb_value self) {
    mrb_value v;
    mrb_get_args(mrb, "o", (&v));
    rbterm_set_attr(attr_arg(mrb, v));
    return mrb_fixnum_value((mrb_int)rbterm_attr());
}
// tattr(fg, bg = 0, flags = 0): 属性の数を作る（色は 0〜15、flags は TEXT_BOLD などを | で）
static mrb_value m_tattr(mrb_state *mrb, mrb_value self) {
    mrb_int fg, bg = 0, fl = 0;
    mrb_get_args(mrb, "i|ii", (&fg), (&bg), (&fl));
    if (((((fg < 0) || (fg > 15)) || (bg < 0)) || (bg > 15)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "text colors are 0..15");
    if ((((fl < 0) || (fl > 0x01FFFFFF)) || (fl & 0x0FF)))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "bad text flags (use Machine::TEXT_* constants)");
    return mrb_fixnum_value(
        (mrb_int)(((uint32_t)fg | ((uint32_t)bg << 4)) | (uint32_t)fl));
}
// text_color(fg, bg = nil): いまの属性の色だけ変える（透過の印も外す）
static mrb_value m_text_color(mrb_state *mrb, mrb_value self) {
    mrb_int fg;
    mrb_value bgv = mrb_nil_value();
    mrb_get_args(mrb, "i|o", (&fg), (&bgv));
    if (((fg < 0) || (fg > 15)))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "text colors are 0..15");
    uint32_t a =
        (((rbterm_attr() & (~(uint32_t)(TATTR_FG_MASK | TATTR_FG_TRANS))) |
          (uint32_t)fg));
    if ((!mrb_nil_p(bgv))) {
        const int32_t bg = rbm_num(mrb, bgv);
        if (((bg < 0) || (bg > 15)))
            mrb_raise(mrb, E_ARGUMENT_ERROR, "text colors are 0..15");
        a = (((a & (~(uint32_t)(TATTR_BG_MASK | TATTR_BG_TRANS))) |
              ((uint32_t)bg << TATTR_BG_SHIFT)));
    }
    rbterm_set_attr(a);
    return mrb_nil_value();
}
static mrb_value m_locate(mrb_state *mrb, mrb_value self) {
    int32_t a[2];
    rbm_nums(mrb, 2, a);
    if (((((a[0] < 0) || (a[0] >= (int32_t)TEXT_COLS)) || (a[1] < 0)) ||
         (a[1] >= (int32_t)rbterm_rows())))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "locate(%i, %i) is out of the screen (0..%i, 0..%i)",
                   (mrb_int)a[0], (mrb_int)a[1], ((mrb_int)TEXT_COLS - 1),
                   ((mrb_int)rbterm_rows() - 1));
    rbterm_locate((unsigned)a[0], (unsigned)a[1]);
    return mrb_nil_value();
}
static mrb_value m_cursor(mrb_state *mrb, mrb_value self) {
    unsigned x, y;
    rbterm_cursor((&x), (&y));
    mrb_value v[2] = {mrb_fixnum_value((mrb_int)x),
                      mrb_fixnum_value((mrb_int)y)};
    return mrb_ary_new_from_values(mrb, 2, v);
}
static mrb_value m_text_clear(mrb_state *mrb, mrb_value self) {
    mrb_value v = mrb_fixnum_value(TATTR_CLEAR);
    mrb_get_args(mrb, "|o", (&v));
    rbterm_clear(attr_arg(mrb, v));
    return mrb_nil_value();
}
// text_put(x, y, str [, attr]): カーソルを動かさずに置く。右端で切る。使った桁を返す
static mrb_value m_text_put(mrb_state *mrb, mrb_value self) {
    mrb_int x, y;
    mrb_value s, av = mrb_nil_value();
    mrb_get_args(mrb, "iiS|o", (&x), (&y), (&s), (&av));
    if (((((x < 0) || (x >= (mrb_int)TEXT_COLS)) || (y < 0)) ||
         (y >= (mrb_int)rbterm_rows())))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "text_put: out of the screen");
    const uint32_t a = ((mrb_nil_p(av) ? rbterm_attr() : attr_arg(mrb, av)));
    return mrb_fixnum_value((mrb_int)rbterm_put_at(
        (unsigned)x, (unsigned)y, RSTRING_PTR(s), (unsigned)RSTRING_LEN(s), a));
}

// text_attr_at(x, y, attr): セルの字はそのまま、属性だけ書き換える（2026-10-29）。
// 倍角の印（DH / DW）と位置の印（全角の右側・右半分・下半分）は残す。
static mrb_value m_text_attr_at(mrb_state *mrb, mrb_value self) {
    mrb_int x, y;
    mrb_value av;
    mrb_get_args(mrb, "iio", (&x), (&y), (&av));
    if (((((x < 0) || (x >= (mrb_int)TEXT_COLS)) || (y < 0)) ||
         (y >= (mrb_int)rbterm_rows())))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "text_attr_at: out of the screen");
    const uint32_t a = attr_arg(mrb, av);
    if ((!rbterm_set_cell_attr((unsigned)x, (unsigned)y, a)))
        mrb_raise(mrb, E_RUNTIME_ERROR, "text_attr_at: no text plane");
    uint16_t code;
    uint32_t at;
    if ((!rbterm_cell((unsigned)x, (unsigned)y, (&code), (&at))))
        return mrb_nil_value();
    return mrb_fixnum_value((mrb_int)at);
}
// text_get(x, y) -> [字, 属性]（空きは " "、全角・横倍角の右側は ""）
static mrb_value m_text_get(mrb_state *mrb, mrb_value self) {
    mrb_int x, y;
    mrb_get_args(mrb, "ii", (&x), (&y));
    uint16_t code;
    uint32_t a;
    if ((((x < 0) || (y < 0)) ||
         (!rbterm_cell((unsigned)x, (unsigned)y, (&code), (&a)))))
        return mrb_nil_value();
    char b[4] = {0};
    unsigned n = 0;
    if ((a & (TATTR_RIGHT | TATTR_DW_RIGHT)))
        n = 0;
    else if ((code < 0x20)) {
        b[0] = ' ';
        n = 1;
    } else if ((code < 0x80)) {
        b[0] = (char)code;
        n = 1;
    } else if ((code < 0x800)) {
        b[0] = (char)(0xC0 | (code >> 6));
        b[1] = (char)(0x80 | (code & 0x3F));
        n = 2;
    } else {
        b[0] = (char)(0xE0 | (code >> 12));
        b[1] = (char)(0x80 | ((code >> 6) & 0x3F));
        b[2] = (char)(0x80 | (code & 0x3F));
        n = 3;
    }
    mrb_value v[2] = {mrb_str_new(mrb, b, n), mrb_fixnum_value((mrb_int)a)};
    return mrb_ary_new_from_values(mrb, 2, v);
}
static mrb_value m_text_cols(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(TEXT_COLS);
}
static mrb_value m_text_rows(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value(rbterm_rows());
}

// Machine.bitmap / Machine.lowres: それぞれのクラスのインスタンスを作る（m_fb と同じ）
static mrb_value m_bitmap(mrb_state *mrb, mrb_value self) {
    return mrb_obj_new(mrb, cls_bm, 0, NULL);
}
static mrb_value m_lowres(mrb_state *mrb, mrb_value self) {
    return mrb_obj_new(mrb, cls_lr, 0, NULL);
}

bool rbmachine_mrb_init(mrb_state *mrb) {
    struct RClass *m = mrb_define_class(mrb, "Machine", mrb->object_class);
    cls_fb = mrb_define_class_under(mrb, m, "FrameBuffer", mrb->object_class);
    mrb_define_class_method(mrb, m, "mode", m_mode, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "mode=", m_set_mode, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "fb_visible?", m_fb_visible,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "fb_visible=", m_set_fb_visible,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "text_visible?", m_text_visible,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "text_visible=", m_set_text_visible,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "lowres_small?", m_lowres_small,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "lowres_small=", m_set_lowres_small,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "lowres_planes", m_lowres_planes,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "lowres_planes=", m_set_lowres_planes,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "vsync", m_vsync, MRB_ARGS_OPT(1));
    mrb_define_class_method(mrb, m, "rgb", m_rgb, MRB_ARGS_REQ(3));
    mrb_define_class_method(mrb, m, "fb", m_fb, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "ms", m_ms, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "clock_set?", m_clock_set, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "key", m_key, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "wait_key", m_wait_key, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "clear_keys", m_clear_keys,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "keyboard?", m_keyboard, MRB_ARGS_NONE());
    mrb_define_class_method(
        mrb, m, "video_info", m_video_info,
        MRB_ARGS_NONE()); // 2026-10-17: 機械の状態（読むだけ）
    mrb_define_class_method(mrb, m, "core_stat", m_core_stat, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "core_id", m_core_id, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "tasks", m_tasks, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "sys_info", m_sys_info, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "heap_reserve", m_heap_reserve,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "heap_total", m_heap_total,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "heap_free", m_heap_free, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "heap_min", m_heap_min, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "heap_info", m_heap_info, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "mouse", m_mouse, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "tablet", m_tablet, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "pad", m_pad, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "storage", m_storage, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "pad_update", m_pad_update,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "pad_button?", m_pad_button,
                            MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, m, "pad_pressed?", m_pad_pressed,
                            MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, m, "pad_released?", m_pad_released,
                            MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, m, "pad_dir", m_pad_dir, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "pad_axis", m_pad_axis, MRB_ARGS_ARG(2, 1));
    mrb_define_class_method(mrb, m, "pad_stick", m_pad_stick,
                            MRB_ARGS_ARG(2, 1));
    mrb_define_class_method(mrb, m, "pad_rumble", m_pad_rumble,
                            MRB_ARGS_REQ(3)); // DS3
    static const struct {
        const char *n;
        int v;
    } pc[] = {
        // ボタンの番号（F310 の D モードの並び。ほかのパッドでは並びが違うことがある）と向き
        {"PAD_X", 1},           {"PAD_A", 2},
        {"PAD_B", 3},           {"PAD_Y", 4},
        {"PAD_LB", 5},          {"PAD_RB", 6},
        {"PAD_LT", 7},          {"PAD_RT", 8},
        {"PAD_BACK", 9},        {"PAD_START", 10},
        {"PAD_LS", 11},         {"PAD_RS", 12},
        {"PAD_UP", PAD_UP},     {"PAD_DOWN", PAD_DOWN},
        {"PAD_LEFT", PAD_LEFT}, {"PAD_RIGHT", PAD_RIGHT},
    };
    for (unsigned i = 0; (i < (sizeof pc / sizeof pc[0])); (i++))
        mrb_define_const(mrb, m, pc[i].n, mrb_fixnum_value(pc[i].v));
    mrb_define_class_method(mrb, m, "key_down?", m_key_down, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "key_name", m_key_name, MRB_ARGS_REQ(1));
    static const struct {
        const char *n;
        int v;
    } kc[] = {
        // キーのコード（src/input/keycode.h と同じ）
        {"KEY_ENTER", 0x0D}, {"KEY_BS", 0x08},    {"KEY_TAB", 0x09},
        {"KEY_DEL", 0x7F},   {"KEY_SPACE", 0x20}, {"KEY_UP", 0x90},
        {"KEY_DOWN", 0x91},  {"KEY_LEFT", 0x92},  {"KEY_RIGHT", 0x93},
        {"KEY_PGUP", 0x94},  {"KEY_PGDN", 0x95},  {"KEY_HOME", 0x96},
        {"KEY_END", 0x97},   {"KEY_INS", 0x98},   {"KEY_F1", 0x81},
        {"KEY_F2", 0x82},    {"KEY_F3", 0x83},    {"KEY_F4", 0x84},
        {"KEY_F5", 0x85},    {"KEY_F6", 0x86},    {"KEY_F7", 0x87},
        {"KEY_F8", 0x88},    {"KEY_F9", 0x89},    {"KEY_F10", 0x8A},
        {"KEY_F11", 0x8B},   {"KEY_F12", 0x8C},   {"KEY_SHIFT", 0x100},
        {"KEY_CTRL", 0x101}, {"KEY_ALT", 0x102},
    };
    for (unsigned i = 0; (i < (sizeof kc / sizeof kc[0])); (i++))
        mrb_define_const(mrb, m, kc[i].n, mrb_fixnum_value(kc[i].v));
    mrb_define_class_method(mrb, m, "text_attr", m_text_attr, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "text_attr=", m_set_text_attr,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "tattr", m_tattr, MRB_ARGS_ARG(1, 2));
    mrb_define_class_method(mrb, m, "text_color", m_text_color,
                            MRB_ARGS_ARG(1, 1));
    mrb_define_class_method(mrb, m, "locate", m_locate, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, m, "cursor", m_cursor, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "text_clear", m_text_clear,
                            MRB_ARGS_OPT(1));
    mrb_define_class_method(mrb, m, "text_put", m_text_put, MRB_ARGS_ARG(3, 1));
    mrb_define_class_method(mrb, m, "text_attr_at", m_text_attr_at,
                            MRB_ARGS_REQ(3));
    mrb_define_class_method(mrb, m, "text_get", m_text_get, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, m, "text_cols", m_text_cols, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "text_rows", m_text_rows, MRB_ARGS_NONE());
    static const struct {
        const char *n;
        int v;
    } tc[] = {
        // テキストの色（PC-98 の 16 色の番号）と属性の印（video/text.h の TATTR_*）
        {"TEXT_BLACK", 0},
        {"TEXT_BLUE", 1},
        {"TEXT_RED", 2},
        {"TEXT_MAGENTA", 3},
        {"TEXT_GREEN", 4},
        {"TEXT_CYAN", 5},
        {"TEXT_YELLOW", 6},
        {"TEXT_WHITE", 7},
        {"TEXT_GRAY", 8},
        {"TEXT_BRIGHT_BLUE", 9},
        {"TEXT_BRIGHT_RED", 10},
        {"TEXT_BRIGHT_MAGENTA", 11},
        {"TEXT_BRIGHT_GREEN", 12},
        {"TEXT_BRIGHT_CYAN", 13},
        {"TEXT_BRIGHT_YELLOW", 14},
        {"TEXT_BRIGHT_WHITE", 15},
        {"TEXT_FG_TRANSPARENT", TATTR_FG_TRANS},
        {"TEXT_BG_TRANSPARENT", TATTR_BG_TRANS},
        {"TEXT_REVERSE", TATTR_REVERSE},
        {"TEXT_BLINK", TATTR_BLINK},
        {"TEXT_UNDERLINE", TATTR_UNDER},
        {"TEXT_STRIKE", TATTR_STRIKE},
        {"TEXT_OVERLINE", TATTR_OVER},
        {"TEXT_UNDER", TATTR_UNDER},
        {"TEXT_DH", (int)TATTR_DH},
        {"TEXT_DW", (int)TATTR_DW}, // Python の名前の別名（2026-11-01）
        {"TEXT_LEFT_LINE", (int)TATTR_LEFT_LINE},
        {"TEXT_RIGHT_LINE", (int)TATTR_RIGHT_LINE},
        {"TEXT_BOLD", (int)TATTR_BOLD},
        {"TEXT_ROT90", (int)TATTR_ROT90},
        {"TEXT_ROT180", (int)TATTR_ROT180},
        {"TEXT_ROT270", (int)TATTR_ROT270},
        {"TEXT_DOUBLE_HEIGHT", (int)TATTR_DH},
        {"TEXT_DOUBLE_WIDTH", (int)TATTR_DW},
        {"TEXT_DEFAULT", RBTERM_DEFAULT_ATTR},
        {"TEXT_CLEAR", TATTR_CLEAR},
    };
    for (unsigned i = 0; (i < (sizeof tc / sizeof tc[0])); (i++))
        mrb_define_const(mrb, m, tc[i].n, mrb_fixnum_value(tc[i].v));
    mrb_define_class_method(mrb, m, "pages", m_pages, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "display_page", m_disp_page,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "display_page=", m_set_disp_page,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "write_page", m_write_page,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, m, "write_page=", m_set_write_page,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, m, "fb_palette", m_fb_palette,
                            MRB_ARGS_ARG(1, 3));
    mrb_define_class_method(mrb, m, "lowres", m_lowres, MRB_ARGS_NONE());
    mrb_define_class_method(
        mrb, m, "bitmap", m_bitmap,
        MRB_ARGS_NONE()); // 2026-10-23: 画面モード 7 の 320x200x8
    cls_bm = mrb_define_class_under(mrb, m, "Bitmap", mrb->object_class);
    cls_lr = mrb_define_class_under(mrb, m, "LowRes", mrb->object_class);
    rbmachine_fb_init(mrb, cls_fb);
    rbmachine_bitmap_init(mrb, cls_bm);
    rbmachine_lowres_init(mrb, cls_lr);
    rbmachine_gfx_init(mrb, m, cls_fb, cls_bm);
    return true;
}
