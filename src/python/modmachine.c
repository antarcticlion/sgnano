// MicroPython の machine モジュール（2026-10-30、sgnano）。Ruby の Machine に寄せた最小限。
#include "archive/arcfw.h"
#include "py/runtime.h"
#include "py/objtuple.h"
#include "py/objlist.h"
#include "py/misc.h"
#include "rbmach.h"
#include "ruby/rbterm.h"
#include "rbdraw.h"
#include "audio/sndmgr.h"
#include "audio/sndseq.h"
#include "audio/audio.h"
#include "audio/music/music.h"
#include "midi/midi.h"
#include "gpio/userio.h"
#include "audio/adcin.h"
#include "sgx_api.h"
#include "video/text.h"
#include "sgnano_py.h"
#include <string.h>

// ---- 小物 ----
static void dset(mp_obj_t d, qstr k, mp_obj_t v) {
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(k), v);
}
static void dint(mp_obj_t d, qstr k, int v) {
    dset(d, k, mp_obj_new_int(v));
}
static void duint(mp_obj_t d, qstr k, uint32_t v) {
    dset(d, k, mp_obj_new_int_from_uint(v));
}
static void dstr(mp_obj_t d, qstr k, const char *s) {
    dset(d, k, mp_obj_new_str(s, strlen(s)));
}
static void dbool(mp_obj_t d, qstr k, bool v) {
    dset(d, k, mp_obj_new_bool(v));
}

// ---- 画面 ----
static mp_obj_t m_set_mode(mp_obj_t m) {
    if (sgnano_py_set_mode(mp_obj_get_int(m)))
        mp_raise_msg((&mp_type_OSError),
                     MP_ERROR_TEXT("could not set the screen mode"));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_set_mode_obj, m_set_mode);

static mp_obj_t m_vsync(size_t n_args, const mp_obj_t *args) {
    sgnano_py_vsync((n_args ? (unsigned)mp_obj_get_int(args[0]) : 1u));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_vsync_obj, 0, 1, m_vsync);

static mp_obj_t m_rgb(mp_obj_t r, mp_obj_t g, mp_obj_t b) {
    return mp_obj_new_int_from_uint(
        rbm_rgb(((unsigned)mp_obj_get_int(r) & 255u),
                ((unsigned)mp_obj_get_int(g) & 255u),
                ((unsigned)mp_obj_get_int(b) & 255u)));
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_rgb_obj, m_rgb);

// ---- テキスト ----
static mp_obj_t m_text_clear(size_t n_args, const mp_obj_t *args) {
    sgnano_py_text_clear(
        (n_args ? (uint32_t)mp_obj_get_int(args[0]) : TATTR_CLEAR));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_text_clear_obj, 0, 1,
                                           m_text_clear);

static mp_obj_t m_text_put(size_t n_args, const mp_obj_t *args) {
    const int x = mp_obj_get_int(args[0]), y = mp_obj_get_int(args[1]);
    size_t n = 0;
    const char *s = mp_obj_str_get_data(args[2], (&n));
    const uint32_t a = (((n_args > 3) ? (uint32_t)mp_obj_get_int(args[3])
                                      : sgnano_py_text_attr()));
    return mp_obj_new_int_from_uint(
        sgnano_py_text_put((unsigned)x, (unsigned)y, s, (unsigned)n, a));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_text_put_obj, 3, 4, m_text_put);

static mp_obj_t m_text_attr(void) {
    return mp_obj_new_int_from_uint(sgnano_py_text_attr());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_text_attr_obj, m_text_attr);
static mp_obj_t m_set_text_attr(mp_obj_t a) {
    sgnano_py_text_set_attr((uint32_t)mp_obj_get_int(a));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_set_text_attr_obj, m_set_text_attr);
static mp_obj_t m_text_rows(void) {
    return mp_obj_new_int_from_uint(sgnano_py_text_rows());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_text_rows_obj, m_text_rows);
static mp_obj_t m_text_cols(void) {
    return mp_obj_new_int_from_uint(sgnano_py_text_cols());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_text_cols_obj, m_text_cols);

static unsigned utf8_put(uint32_t cp, char *o) {
    if ((cp < 0x80u)) {
        o[0] = (char)cp;
        return 1;
    }
    if ((cp < 0x800u)) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if ((cp < 0x10000u)) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18));
    o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}
static mp_obj_t m_text_get(mp_obj_t xo, mp_obj_t yo) {
    uint32_t code = 0, a = 0;
    if ((!sgnano_py_text_get((unsigned)mp_obj_get_int(xo),
                             (unsigned)mp_obj_get_int(yo), (&code), (&a))))
        return mp_const_none;
    char b[4];
    const unsigned n = utf8_put(((code < 0x20u) ? ' ' : code), b);
    mp_obj_t v[2] = {mp_obj_new_str(b, n), mp_obj_new_int_from_uint(a)};
    return mp_obj_new_tuple(2, v);
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_text_get_obj, m_text_get);

static mp_obj_t m_text_attr_at(mp_obj_t xo, mp_obj_t yo, mp_obj_t ao) {
    return ((sgnano_py_text_attr_at((unsigned)mp_obj_get_int(xo),
                                    (unsigned)mp_obj_get_int(yo),
                                    (uint32_t)mp_obj_get_int(ao))
                 ? mp_const_true
                 : mp_const_none));
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_text_attr_at_obj, m_text_attr_at);

static mp_obj_t m_tattr(size_t n_args, const mp_obj_t *args) {
    const int fg = mp_obj_get_int(args[0]);
    const int bg = (((n_args > 1) ? mp_obj_get_int(args[1]) : 0));
    const int fl = (((n_args > 2) ? mp_obj_get_int(args[2]) : 0));
    return mp_obj_new_int_from_uint(
        (((uint32_t)(fg & 15) | ((uint32_t)(bg & 15) << 4)) | (uint32_t)fl));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_tattr_obj, 1, 3, m_tattr);

// ---- 情報 ----
static mp_obj_t m_video_info(void) {
    rbm_video_info_t v;
    sgnano_py_video_info((&v));
    mp_obj_t d = mp_obj_new_dict(14);
    dstr(d, MP_QSTR_timing, (v.timing ? v.timing : ""));
    dstr(d, MP_QSTR_mode_name, (v.mode_name ? v.mode_name : ""));
    dstr(d, MP_QSTR_fb, (v.fb_name ? v.fb_name : ""));
    duint(d, MP_QSTR_line_hz, v.line_hz);
    dset(d, MP_QSTR_frame_hz,
         mp_obj_new_float(((mp_float_t)v.frame_hz_x100 / 100.0f)));
    duint(d, MP_QSTR_frames, v.frames);
    duint(d, MP_QSTR_underrun, v.underrun);
    duint(d, MP_QSTR_fifo_stall, v.fifo_stall);
    duint(d, MP_QSTR_recover, v.recover);
    duint(d, MP_QSTR_late_start, v.late_start);
    duint(d, MP_QSTR_late_render, v.late_render);
    mp_obj_t pm[2] = {mp_obj_new_int_from_uint(v.pair_us[0]),
                      mp_obj_new_int_from_uint(v.pair_us[1])};
    dset(d, MP_QSTR_pair_max, mp_obj_new_tuple(2, pm));
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_video_info_obj, m_video_info);

static mp_obj_t m_sys_info(void) {
    rbm_sys_info_t s;
    sgnano_py_sys_info((&s));
    mp_obj_t d = mp_obj_new_dict(14);
    duint(d, MP_QSTR_uptime, s.uptime_s);
    duint(d, MP_QSTR_mem_free, s.mem_free);
    duint(d, MP_QSTR_mem_largest, s.mem_largest);
    duint(d, MP_QSTR_usb_devices, s.usb_devices);
    duint(d, MP_QSTR_hubs, s.hubs);
    duint(d, MP_QSTR_pads, s.pads);
    duint(d, MP_QSTR_usb_reinit, s.usb_reinit);
    duint(d, MP_QSTR_usb_wedged, s.usb_wedged);
    dbool(d, MP_QSTR_keyboard, s.kbd);
    dbool(d, MP_QSTR_mouse, s.mouse);
    duint(d, MP_QSTR_kbd_vid, s.kbd_vid);
    duint(d, MP_QSTR_kbd_pid, s.kbd_pid);
    duint(d, MP_QSTR_kbd_leds, s.kbd_leds);
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_sys_info_obj, m_sys_info);

static mp_obj_t m_core_stat(void) {
    rbm_core_stat_t s;
    uint32_t sub_pct_x10 = 0, sub_us = 0;
    sgnano_py_core_stat((&s), (&sub_pct_x10), (&sub_us));
    uint32_t wait_pct_x10 = 0, wait_us = 0; // 2026-12-04、ABI 5.34
    sgnano_py_core_stat_wait((&wait_pct_x10), (&wait_us));
    mp_obj_t d = mp_obj_new_dict(11);
    dset(d, MP_QSTR_idle_pct,
         mp_obj_new_float(((mp_float_t)s.idle_pct_x10 / 10.0f)));
    dset(d, MP_QSTR_busy_pct,
         mp_obj_new_float(((mp_float_t)s.busy_pct_x10 / 10.0f)));
    dset(d, MP_QSTR_sub_pct,
         mp_obj_new_float(((mp_float_t)sub_pct_x10 / 10.0f)));
    duint(d, MP_QSTR_idle_us, s.idle_us);
    duint(d, MP_QSTR_busy_us, s.busy_us);
    duint(d, MP_QSTR_sub_us, sub_us);
    dset(d, MP_QSTR_wait_pct,
         mp_obj_new_float(((mp_float_t)wait_pct_x10 / 10.0f)));
    duint(d, MP_QSTR_wait_us, wait_us);
    mp_obj_t pm[2] = {mp_obj_new_int_from_uint(s.pair_max_us[0]),
                      mp_obj_new_int_from_uint(s.pair_max_us[1])};
    dset(d, MP_QSTR_pair_max, mp_obj_new_tuple(2, pm));
    mp_obj_t pa[2] = {mp_obj_new_int_from_uint(s.pairs[0]),
                      mp_obj_new_int_from_uint(s.pairs[1])};
    dset(d, MP_QSTR_pairs, mp_obj_new_tuple(2, pa));
    duint(d, MP_QSTR_min_ready, s.min_ready);
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_core_stat_obj, m_core_stat);

static mp_obj_t m_core_id(void) {
    return mp_obj_new_int_from_uint(sgnano_py_core_id());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_core_id_obj, m_core_id);

static mp_obj_t m_tasks(void) {
    static const char *const st_names[] = {"?", "ready", "blocked", "sleep",
                                           "dead"};
    rbm_task_info_t ti[32];
    const unsigned n = sgnano_py_task_info(ti, 32);
    const unsigned show = (((n < 32u) ? n : 32u));
    mp_obj_t lst = mp_obj_new_list(0, NULL);
    for (unsigned i = 0; (i < show); (i++)) {
        mp_obj_t d = mp_obj_new_dict(12);
        const char *sn = (((ti[i].state <= 4u) ? st_names[ti[i].state] : "?"));
        dstr(d, MP_QSTR_name, ti[i].name);
        dstr(d, MP_QSTR_state, sn);
        duint(d, MP_QSTR_core, ti[i].core);
        duint(d, MP_QSTR_prio, ti[i].prio);
        duint(d, MP_QSTR_base_prio, ti[i].base_prio);
        dbool(d, MP_QSTR_current, (ti[i].current != 0));
        dbool(d, MP_QSTR_suspended, (ti[i].suspended != 0));
        duint(d, MP_QSTR_qmi, ti[i].qmi);
        duint(d, MP_QSTR_stack_size, ti[i].stack_size);
        duint(d, MP_QSTR_stack_unused, ti[i].stack_unused);
        duint(d, MP_QSTR_run_us, ti[i].run_us);
        duint(d, MP_QSTR_switches, ti[i].switches);
        mp_obj_list_append(lst, d);
    }
    return lst;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_tasks_obj, m_tasks);

// ---- ヒープ（2026-11-03）----
static mp_obj_t m_heap_reserve(mp_obj_t n) {
    const mp_int_t v = mp_obj_get_int(n);
    if ((v <= 0))
        mp_raise_ValueError(
            MP_ERROR_TEXT("heap_reserve needs a positive size"));
    return mp_obj_new_int_from_uint(sgnano_py_heap_reserve((uint32_t)v));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_heap_reserve_obj, m_heap_reserve);
static mp_obj_t m_heap_info(void) {
    mp_obj_t d = mp_obj_new_dict(4);
    duint(d, MP_QSTR_min, sgnano_py_heap_min());
    duint(d, MP_QSTR_total, sgnano_py_heap_total());
    duint(d, MP_QSTR_used, sgnano_py_heap_used());
    duint(d, MP_QSTR_free, sgnano_py_heap_free_bytes());
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_heap_info_obj, m_heap_info);

static mp_obj_t m_mouse(void) {
    rbm_mouse_t m;
    sgnano_py_mouse((&m));
    mp_obj_t d = mp_obj_new_dict(5);
    dbool(d, MP_QSTR_connected, m.connected);
    duint(d, MP_QSTR_buttons, m.buttons);
    dint(d, MP_QSTR_x, m.x);
    dint(d, MP_QSTR_y, m.y);
    dint(d, MP_QSTR_wheel, m.wheel);
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_mouse_obj, m_mouse);

static mp_obj_t m_tablet(void) {
    rbm_tablet_t t;
    sgnano_py_tablet((&t));
    static const char *const tools[] = {NULL, "pen", "eraser", "mouse"};
    mp_obj_t d = mp_obj_new_dict(18);
    dbool(d, MP_QSTR_connected, t.connected);
    dbool(d, MP_QSTR_ready, t.ready);
    if (t.name)
        dstr(d, MP_QSTR_name, t.name);
    else
        dset(d, MP_QSTR_name, mp_const_none);
    dbool(d, MP_QSTR_proximity, t.proximity);
    if (((t.tool >= 1) && (t.tool <= 3)))
        dstr(d, MP_QSTR_tool, tools[t.tool]);
    else
        dset(d, MP_QSTR_tool, mp_const_none);
    duint(d, MP_QSTR_x, t.x);
    duint(d, MP_QSTR_y, t.y);
    duint(d, MP_QSTR_pressure, t.pressure);
    duint(d, MP_QSTR_x_max, t.x_max);
    duint(d, MP_QSTR_y_max, t.y_max);
    duint(d, MP_QSTR_pressure_max, t.pressure_max);
    dbool(d, MP_QSTR_tip, t.tip);
    dbool(d, MP_QSTR_button1, t.button1);
    dbool(d, MP_QSTR_button2, t.button2);
    duint(d, MP_QSTR_pad, t.pad);
    dint(d, MP_QSTR_wheel, t.wheel);
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_tablet_obj, m_tablet);

static mp_obj_t m_pad(mp_obj_t io) {
    rbm_pad_t p;
    if ((!sgnano_py_pad(mp_obj_get_int(io), (&p))))
        return mp_const_none;
    mp_obj_t d = mp_obj_new_dict(9);
    duint(d, MP_QSTR_vid, p.vid);
    duint(d, MP_QSTR_pid, p.pid);
    duint(d, MP_QSTR_hat, ((p.hat < 8u) ? p.hat : 8u));
    duint(d, MP_QSTR_buttons, p.buttons);
    duint(d, MP_QSTR_buttons_n, p.buttons_n);
    duint(d, MP_QSTR_axes_mask, p.axes_mask);
    mp_obj_t ax[RBM_PAD_AXES];
    for (int a = 0; (a < RBM_PAD_AXES); (a++))
        ax[a] = (((p.axes_mask & (1u << a)) ? mp_obj_new_int(p.axis[a])
                                            : mp_const_none));
    dset(d, MP_QSTR_axes, mp_obj_new_tuple(RBM_PAD_AXES, ax));
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_pad_obj, m_pad);

static mp_obj_t m_pad_bits(mp_obj_t io) {
    rbm_pad_t v;
    if ((!sgnano_py_pad(mp_obj_get_int(io), (&v))))
        return mp_obj_new_int_from_uint(0);
    uint32_t b = ((v.buttons & 0x0FFFFFFFu));
    static const uint8_t hat_dir[8] = {
        1, ((1 | 8)), 8, ((2 | 8)),
        2, ((2 | 4)), 4, ((1 | 4))}; // 上・右上・右・右下・下・左下・左・左上
    unsigned d = (((v.hat < 8u) ? hat_dir[v.hat] : 0u));
    if ((v.axes_mask & 1u)) {
        if ((v.axis[0] <= -64))
            d |= 4u;
        else if ((v.axis[0] >= 64))
            d |= 8u;
    }
    if ((v.axes_mask & 2u)) {
        if ((v.axis[1] <= -64))
            d |= 1u;
        else if ((v.axis[1] >= 64))
            d |= 2u;
    }
    return mp_obj_new_int_from_uint((b | ((uint32_t)d << 28)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_pad_bits_obj, m_pad_bits);

static mp_obj_t m_storage(mp_obj_t io) {
    rbm_msc_t s;
    if ((!sgnano_py_storage(mp_obj_get_int(io), (&s))))
        return mp_const_none;
    mp_obj_t d = mp_obj_new_dict(3);
    dstr(d, MP_QSTR_vendor, s.vendor);
    dstr(d, MP_QSTR_product, s.product);
    duint(d, MP_QSTR_mb, s.mb);
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_storage_obj, m_storage);

// ---- 音 ----
static mp_obj_t m_snd_play(size_t n_args, const mp_obj_t *args) {
    size_t n = 0;
    const char *p = mp_obj_str_get_data(args[0], (&n));
    const bool loop = (((n_args > 1) && mp_obj_is_true(args[1])));
    const char *why = NULL;
    if ((!sgnano_py_snd_play(p, (uint32_t)n, loop, (&why))))
        mp_raise_msg_varg((&mp_type_ValueError), MP_ERROR_TEXT("%s"),
                          (why ? why : "could not play"));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_snd_play_obj, 1, 2, m_snd_play);
static mp_obj_t m_snd_stop(void) {
    sgnano_py_snd_stop();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_snd_stop_obj, m_snd_stop);
static mp_obj_t m_snd_pause(size_t n_args, const mp_obj_t *args) {
    return mp_obj_new_bool(
        sgnano_py_snd_pause((n_args ? mp_obj_is_true(args[0]) : true)));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_snd_pause_obj, 0, 1, m_snd_pause);
static mp_obj_t m_snd_resume(void) {
    return mp_obj_new_bool(sgnano_py_snd_pause(false));
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_snd_resume_obj, m_snd_resume);
static mp_obj_t m_snd_playing(void) {
    return mp_obj_new_bool(sgnano_py_snd_playing());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_snd_playing_obj, m_snd_playing);
static mp_obj_t m_snd_paused(void) {
    return mp_obj_new_bool(sgnano_py_snd_paused());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_snd_paused_obj, m_snd_paused);
static mp_obj_t m_snd_length(void) {
    return mp_obj_new_int_from_uint(sgnano_py_snd_length());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_snd_length_obj, m_snd_length);

// ---- 画面モード・表示 ----
static mp_obj_t m_mode(void) {
    return mp_obj_new_int(rbm_mode());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_mode_obj, m_mode);
static mp_obj_t m_fb_visible(void) {
    return mp_obj_new_bool(sgnano_py_fb_visible());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_fb_visible_obj, m_fb_visible);
static mp_obj_t m_set_fb_visible(mp_obj_t b) {
    sgnano_py_set_fb_visible(mp_obj_is_true(b));
    return mp_obj_new_bool(sgnano_py_fb_visible());
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_set_fb_visible_obj, m_set_fb_visible);
static mp_obj_t m_text_visible(void) {
    return mp_obj_new_bool(sgnano_py_text_visible());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_text_visible_obj, m_text_visible);
static mp_obj_t m_set_text_visible(mp_obj_t b) {
    sgnano_py_set_text_visible(mp_obj_is_true(b));
    return mp_obj_new_bool(sgnano_py_text_visible());
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_set_text_visible_obj, m_set_text_visible);
// 2026-11-13: 次に画面モードを変えるとき、ローレゾ面は 16KB のパターンでよい（Ruby の Machine.lowres_small=）。ファームの video/screen.c の変数
// （MicroPython の組み立ては pico の頭書きを見ないので、screen.h を取り込まず extern だけ）
extern bool screen_lowres_allow_small;
static mp_obj_t m_lowres_small(void) {
    return mp_obj_new_bool(screen_lowres_allow_small);
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lowres_small_obj, m_lowres_small);
static mp_obj_t m_set_lowres_small(mp_obj_t b) {
    screen_lowres_allow_small = mp_obj_is_true(b);
    return mp_obj_new_bool(screen_lowres_allow_small);
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_set_lowres_small_obj, m_set_lowres_small);
// 2026-11-29（α3）: 次に画面モードを変えるとき、ローレゾ面の BG を何面で開くか（1〜4。Ruby の Machine.lowres_planes=）
extern uint8_t screen_lowres_planes;
static mp_obj_t m_lowres_planes(void) {
    return mp_obj_new_int((screen_lowres_planes ? screen_lowres_planes : 2));
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lowres_planes_obj, m_lowres_planes);
static mp_obj_t m_set_lowres_planes(mp_obj_t n) {
    const mp_int_t v = mp_obj_get_int(n);
    if (((v < 1) || (v > 4)))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("lowres_planes is 1..4"));
    screen_lowres_planes = (uint8_t)v;
    return mp_obj_new_int(v);
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_set_lowres_planes_obj, m_set_lowres_planes);

// ---- フレームバッファ（Ruby の Machine::FrameBuffer 相当）----
// モード 3 は CLUT8、モード 4 は CLUT4、ほかは RGB555。描画は rbdraw.h を Ruby と同じように使う
static inline uint8_t *fb8(void) {
    return (uint8_t *)(void *)rbm_fb();
}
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
static mp_obj_t m_fb_width(void) {
    return mp_obj_new_int(RBM_W);
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_fb_width_obj, m_fb_width);
static mp_obj_t m_fb_height(void) {
    return mp_obj_new_int(RBM_H);
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_fb_height_obj, m_fb_height);
static mp_obj_t m_fb_bits(void) {
    return mp_obj_new_int(rbm_fb_bits());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_fb_bits_obj, m_fb_bits);
static mp_obj_t m_fb_bytes(void) {
    return mp_obj_new_int(rbm_fb_bytes());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_fb_bytes_obj, m_fb_bytes);
static mp_obj_t m_fb_clear(size_t n_args, const mp_obj_t *args) {
    const int32_t c = ((n_args ? mp_obj_get_int(args[0]) : 0));
    if ((rbm_fb_bits() ==
         16)) { // 表示を止めずに直接埋める（rbm_fb_clear は Ruby の頼みを使うので呼ばない）
        uint32_t *p = (uint32_t *)(void *)rbm_fb();
        const uint32_t pat =
            (((uint32_t)(c & 0xFFFF) | ((uint32_t)(c & 0xFFFF) << 16)));
        for (uint32_t i = 0; (i < ((uint32_t)(RBM_W * RBM_H) / 2u)); (i++))
            p[i] = pat;
    } else
        DRAW(fill, 0, 0, RBM_W, RBM_H, c);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_fb_clear_obj, 0, 1, m_fb_clear);
static mp_obj_t m_fb_pset(mp_obj_t xo, mp_obj_t yo, mp_obj_t co) {
    DRAW(put, mp_obj_get_int(xo), mp_obj_get_int(yo), mp_obj_get_int(co));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_fb_pset_obj, m_fb_pset);
static mp_obj_t m_fb_pget(mp_obj_t xo, mp_obj_t yo) {
    const int32_t x = mp_obj_get_int(xo), y = mp_obj_get_int(yo);
    if ((((uint32_t)x >= (uint32_t)RBM_W) || ((uint32_t)y >= (uint32_t)RBM_H)))
        return mp_const_none;
    const int b = rbm_fb_bits();
    return mp_obj_new_int(
        ((b == 8)
             ? fb8()[((y * RBM_W) + x)]
             : ((b == 4) ? get4(fb8(), x, y) : rbm_fb()[((y * RBM_W) + x)])));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_fb_pget_obj, m_fb_pget);
static mp_obj_t m_fb_line(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    DRAW(line, mp_obj_get_int(args[0]), mp_obj_get_int(args[1]),
         mp_obj_get_int(args[2]), mp_obj_get_int(args[3]),
         mp_obj_get_int(args[4]));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_fb_line_obj, 5, 5, m_fb_line);
static mp_obj_t m_fb_rect(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    const int32_t x = mp_obj_get_int(args[0]), y = mp_obj_get_int(args[1]),
                  w = mp_obj_get_int(args[2]), h = mp_obj_get_int(args[3]),
                  c = mp_obj_get_int(args[4]);
    if (((w > 0) && (h > 0))) {
        const int32_t x1 = clampc(((x + w) - 1)), y1 = clampc(((y + h) - 1));
        DRAW(hline, x, x1, y, c);
        DRAW(hline, x, x1, y1, c);
        DRAW(vline, x, y, y1, c);
        DRAW(vline, x1, y, y1, c);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_fb_rect_obj, 5, 5, m_fb_rect);
static mp_obj_t m_fb_fill_rect(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    DRAW(fill, mp_obj_get_int(args[0]), mp_obj_get_int(args[1]),
         mp_obj_get_int(args[2]), mp_obj_get_int(args[3]),
         mp_obj_get_int(args[4]));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_fb_fill_rect_obj, 5, 5,
                                           m_fb_fill_rect);
// 三角形・ブロック転送（2026-11-01、Ruby の FrameBuffer と同じ。描き方は rbdraw.h、SGX の sgx.c と同じ）
static mp_obj_t m_fb_triangle(size_t n_args, const mp_obj_t *a) {
    (void)n_args;
    DRAW(tri, mp_obj_get_int(a[0]), mp_obj_get_int(a[1]), mp_obj_get_int(a[2]),
         mp_obj_get_int(a[3]), mp_obj_get_int(a[4]), mp_obj_get_int(a[5]),
         mp_obj_get_int(a[6]));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_fb_triangle_obj, 7, 7,
                                           m_fb_triangle);
static mp_obj_t m_fb_fill_triangle(size_t n_args, const mp_obj_t *a) {
    (void)n_args;
    DRAW(fill_tri, mp_obj_get_int(a[0]), mp_obj_get_int(a[1]),
         mp_obj_get_int(a[2]), mp_obj_get_int(a[3]), mp_obj_get_int(a[4]),
         mp_obj_get_int(a[5]), mp_obj_get_int(a[6]));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_fb_fill_triangle_obj, 7, 7,
                                           m_fb_fill_triangle);
// blit(sx, sy, w, h, dx, dy[, src_page[, key]]): 書き込みページへ写す（Ruby と同じ並び。src_page を省くか None・負は書き込みページ、key は透明色）
static mp_obj_t m_fb_blit(size_t n_args, const mp_obj_t *a) {
    int sp = ((((n_args > 6) && (a[6] != mp_const_none)) ? mp_obj_get_int(a[6])
                                                         : -1));
    const int32_t key = ((
        ((n_args > 7) && (a[7] != mp_const_none)) ? mp_obj_get_int(a[7]) : -1));
    if ((sp < 0))
        sp = rbm_write_page();
    if ((sp >= rbm_pages()))
        mp_raise_ValueError(MP_ERROR_TEXT("no such page"));
    const int sx = mp_obj_get_int(a[0]), sy = mp_obj_get_int(a[1]),
              w = mp_obj_get_int(a[2]), h = mp_obj_get_int(a[3]);
    const int dx = mp_obj_get_int(a[4]), dy = mp_obj_get_int(a[5]);
    const int bits = rbm_fb_bits();
    if ((bits == 8))
        blit8(fb8(), (const uint8_t *)(const void *)rbm_page_fb(sp), sx, sy, w,
              h, dx, dy, ((key > 0xFF) ? -1 : key));
    else if ((bits == 4))
        blit4(fb8(), (const uint8_t *)(const void *)rbm_page_fb(sp), sx, sy, w,
              h, dx, dy, ((key > 0xF) ? -1 : key));
    else
        blit(rbm_fb(), rbm_page_fb(sp), sx, sy, w, h, dx, dy,
             ((key > 0xFFFF) ? -1 : key));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_fb_blit_obj, 6, 8, m_fb_blit);
static bool block_ok(int w, int h) {
    return ((((w > 0) && (h > 0)) &&
             (((int64_t)w * h) <= ((int64_t)RBM_W * RBM_H))));
}
// get_block(x, y, w, h) -> bytes（1 画素 2 バイト（RGB555）か 1 バイト（CLUT8・CLUT4）。Ruby の String と同じ並び）
static mp_obj_t m_fb_get_block(size_t n_args, const mp_obj_t *a) {
    (void)n_args;
    const int x = mp_obj_get_int(a[0]), y = mp_obj_get_int(a[1]),
              w = mp_obj_get_int(a[2]), h = mp_obj_get_int(a[3]);
    if ((!block_ok(w, h)))
        mp_raise_ValueError(MP_ERROR_TEXT("bad block size"));
    const size_t n = ((((size_t)w * (size_t)h) * (size_t)rbm_fb_bytes()));
    vstr_t vs;
    vstr_init_len((&vs), n);
    if ((rbm_fb_bits() == 4))
        get_block4(fb8(), x, y, w, h, (uint8_t *)vs.buf);
    else if ((rbm_fb_bytes() == 1))
        get_block8(fb8(), x, y, w, h, (uint8_t *)vs.buf);
    else
        get_block(rbm_fb(), x, y, w, h, (uint8_t *)vs.buf);
    return mp_obj_new_bytes_from_vstr((&vs));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_fb_get_block_obj, 4, 4,
                                           m_fb_get_block);
// put_block(x, y, w, h, data[, key])
static mp_obj_t m_fb_put_block(size_t n_args, const mp_obj_t *a) {
    const int x = mp_obj_get_int(a[0]), y = mp_obj_get_int(a[1]),
              w = mp_obj_get_int(a[2]), h = mp_obj_get_int(a[3]);
    const int32_t key = ((
        ((n_args > 5) && (a[5] != mp_const_none)) ? mp_obj_get_int(a[5]) : -1));
    if ((!block_ok(w, h)))
        mp_raise_ValueError(MP_ERROR_TEXT("bad block size"));
    mp_buffer_info_t bi;
    mp_get_buffer_raise(a[4], (&bi), MP_BUFFER_READ);
    if ((bi.len < (((size_t)w * (size_t)h) * (size_t)rbm_fb_bytes())))
        mp_raise_ValueError(MP_ERROR_TEXT("the data is too short"));
    if ((rbm_fb_bits() == 4))
        put_block4(fb8(), x, y, w, h, bi.buf, ((key > 0xF) ? -1 : key));
    else if ((rbm_fb_bytes() == 1))
        put_block8(fb8(), x, y, w, h, bi.buf, ((key > 0xFF) ? -1 : key));
    else
        put_block(rbm_fb(), x, y, w, h, bi.buf, ((key > 0xFFFF) ? -1 : key));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_fb_put_block_obj, 5, 6,
                                           m_fb_put_block);
// ページ（2026-11-01）: pages / display_page([p]) / write_page([p])。切り替えはアプリ時間に（pyrun.c）
static mp_obj_t m_pages(void) {
    return mp_obj_new_int(rbm_pages());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_pages_obj, m_pages);
static mp_obj_t m_display_page(size_t n_args, const mp_obj_t *a) {
    if (n_args)
        sgnano_py_set_disp_page(mp_obj_get_int(a[0]));
    return mp_obj_new_int(rbm_disp_page());
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_display_page_obj, 0, 1,
                                           m_display_page);
static mp_obj_t m_write_page(size_t n_args, const mp_obj_t *a) {
    if (n_args)
        sgnano_py_set_write_page(mp_obj_get_int(a[0]));
    return mp_obj_new_int(rbm_write_page());
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_write_page_obj, 0, 1,
                                           m_write_page);
static mp_obj_t m_clock_set(void) {
    return mp_obj_new_bool(rbm_clock_set());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_clock_set_obj, m_clock_set);
static mp_obj_t m_fb_palette(size_t n_args, const mp_obj_t *args) {
    const int i = mp_obj_get_int(args[0]);
    if (((i < 0) || (i > 255)))
        mp_raise_ValueError(MP_ERROR_TEXT("color 0..255"));
    if ((n_args == 1)) {
        const uint16_t c = rbm_fb_palette_get(i);
        mp_obj_t v[3] = {mp_obj_new_int((((c & 31) * 255) / 31)),
                         mp_obj_new_int(((((c >> 5) & 31) * 255) / 31)),
                         mp_obj_new_int(((((c >> 10) & 31) * 255) / 31))};
        return mp_obj_new_tuple(3, v);
    }
    rbm_fb_palette(i, rbm_rgb(((unsigned)mp_obj_get_int(args[1]) & 255u),
                              ((unsigned)mp_obj_get_int(args[2]) & 255u),
                              ((unsigned)mp_obj_get_int(args[3]) & 255u)));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_fb_palette_obj, 1, 4,
                                           m_fb_palette);

// ---- ビットマップ面（モード 7、320x200x8。Ruby の Machine::Bitmap 相当）----
static uint8_t *bm_need(void) {
    uint8_t *v = rbm_bm8();
    if ((!v))
        mp_raise_msg(
            (&mp_type_RuntimeError),
            MP_ERROR_TEXT("the bitmap is not open (use Machine.mode = 7)"));
    return v;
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
static mp_obj_t m_bm_ready(void) {
    return mp_obj_new_bool((rbm_bm8() != NULL));
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_bm_ready_obj, m_bm_ready);
static mp_obj_t m_bm_width(void) {
    return mp_obj_new_int(RBM_BM_W);
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_bm_width_obj, m_bm_width);
static mp_obj_t m_bm_height(void) {
    return mp_obj_new_int(RBM_BM_H);
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_bm_height_obj, m_bm_height);
static mp_obj_t m_bm_clear(size_t n_args, const mp_obj_t *args) {
    memset(bm_need(), (n_args ? (mp_obj_get_int(args[0]) & 255) : 0),
           (RBM_BM_W * RBM_BM_H));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_bm_clear_obj, 0, 1, m_bm_clear);
static mp_obj_t m_bm_pset(mp_obj_t xo, mp_obj_t yo, mp_obj_t co) {
    bm_put(bm_need(), mp_obj_get_int(xo), mp_obj_get_int(yo),
           mp_obj_get_int(co));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_bm_pset_obj, m_bm_pset);
static mp_obj_t m_bm_pget(mp_obj_t xo, mp_obj_t yo) {
    const uint8_t *v = bm_need();
    const int32_t x = mp_obj_get_int(xo), y = mp_obj_get_int(yo);
    if ((((uint32_t)x >= RBM_BM_W) || ((uint32_t)y >= RBM_BM_H)))
        return mp_const_none;
    return mp_obj_new_int(v[((y * RBM_BM_W) + x)]);
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_bm_pget_obj, m_bm_pget);
static mp_obj_t m_bm_line(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    uint8_t *v = bm_need();
    int32_t x = mp_obj_get_int(args[0]), y = mp_obj_get_int(args[1]);
    const int32_t x1 = mp_obj_get_int(args[2]), y1 = mp_obj_get_int(args[3]),
                  c = mp_obj_get_int(args[4]);
    const int32_t dx = (((x1 > x) ? (x1 - x) : (x - x1))),
                  dy = (((y1 > y) ? (y - y1) : (y1 - y)));
    const int32_t sx = (((x < x1) ? 1 : -1)), sy = (((y < y1) ? 1 : -1));
    int32_t e = ((dx + dy));
    for (unsigned n = 0; (n < 4096u); (n++)) {
        bm_put(v, x, y, c);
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
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_bm_line_obj, 5, 5, m_bm_line);
static mp_obj_t m_bm_rect(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    uint8_t *v = bm_need();
    const int32_t x = mp_obj_get_int(args[0]), y = mp_obj_get_int(args[1]),
                  w = mp_obj_get_int(args[2]), h = mp_obj_get_int(args[3]),
                  c = mp_obj_get_int(args[4]);
    if (((w > 0) && (h > 0))) {
        bm_fill(v, x, y, w, 1, c);
        bm_fill(v, x, ((y + h) - 1), w, 1, c);
        bm_fill(v, x, y, 1, h, c);
        bm_fill(v, ((x + w) - 1), y, 1, h, c);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_bm_rect_obj, 5, 5, m_bm_rect);
static mp_obj_t m_bm_fill_rect(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    bm_fill(bm_need(), mp_obj_get_int(args[0]), mp_obj_get_int(args[1]),
            mp_obj_get_int(args[2]), mp_obj_get_int(args[3]),
            mp_obj_get_int(args[4]));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_bm_fill_rect_obj, 5, 5,
                                           m_bm_fill_rect);
static mp_obj_t m_bm_palette(size_t n_args, const mp_obj_t *args) {
    (void)bm_need();
    const int i = mp_obj_get_int(args[0]);
    if (((i < 0) || (i > 255)))
        mp_raise_ValueError(MP_ERROR_TEXT("color 0..255"));
    if ((n_args == 1)) {
        const uint16_t c = rbm_bm8_palette_get(i);
        mp_obj_t v[3] = {mp_obj_new_int((((c & 31) * 255) / 31)),
                         mp_obj_new_int(((((c >> 5) & 31) * 255) / 31)),
                         mp_obj_new_int(((((c >> 10) & 31) * 255) / 31))};
        return mp_obj_new_tuple(3, v);
    }
    rbm_bm8_palette(i, rbm_rgb(((unsigned)mp_obj_get_int(args[1]) & 255u),
                               ((unsigned)mp_obj_get_int(args[2]) & 255u),
                               ((unsigned)mp_obj_get_int(args[3]) & 255u)));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_bm_palette_obj, 1, 4,
                                           m_bm_palette);
static mp_obj_t m_bm_write(mp_obj_t offo, mp_obj_t data) {
    uint8_t *v = bm_need();
    mp_buffer_info_t b;
    mp_get_buffer_raise(data, (&b), MP_BUFFER_READ);
    int32_t off = mp_obj_get_int(offo);
    if (((off < 0) || (off > (int32_t)(RBM_BM_W * RBM_BM_H))))
        mp_raise_ValueError(
            MP_ERROR_TEXT("write: the offset is out of the bitmap (0..64000)"));
    size_t n = b.len;
    if ((n > ((size_t)(RBM_BM_W * RBM_BM_H) - (size_t)off)))
        n = (((size_t)(RBM_BM_W * RBM_BM_H) - (size_t)off));
    memcpy((v + off), b.buf, n);
    return mp_obj_new_int_from_uint(n);
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_bm_write_obj, m_bm_write);
static mp_obj_t m_bm_read(mp_obj_t offo, mp_obj_t no) {
    const uint8_t *v = bm_need();
    const int32_t off = mp_obj_get_int(offo);
    int32_t n = mp_obj_get_int(no);
    if ((((off < 0) || (off > (int32_t)(RBM_BM_W * RBM_BM_H))) || (n < 0)))
        mp_raise_ValueError(
            MP_ERROR_TEXT("read: out of the bitmap (0..64000)"));
    if ((n > ((int32_t)(RBM_BM_W * RBM_BM_H) - off)))
        n = (((int32_t)(RBM_BM_W * RBM_BM_H) - off));
    return mp_obj_new_bytes((v + off), (size_t)n);
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_bm_read_obj, m_bm_read);

// ---- 音（Ruby の Sound 相当）----
static void snd_ensure(void) {
    if ((!snd_is_open()))
        snd_open();
}
static unsigned chan_arg(mp_obj_t o) {
    const int v = mp_obj_get_int(o);
    if (((v < 0) || ((unsigned)v >= snd_port_count())))
        mp_raise_msg_varg((&mp_type_ValueError),
                          MP_ERROR_TEXT("no such sound channel %d (0..%d)"), v,
                          ((int)snd_port_count() - 1));
    return (unsigned)v;
}
static unsigned midi_arg(mp_obj_t o, const char *what) {
    const int v = mp_obj_get_int(o);
    if (((v < 0) || (v > 127)))
        mp_raise_msg_varg((&mp_type_ValueError),
                          MP_ERROR_TEXT("%s %d is out of range (0..127)"), what,
                          v);
    return (unsigned)v;
}
static void snd_ok(bool ok) {
    if ((!ok))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("the sound queue is full"));
}
static mp_obj_t m_snd_channels(void) {
    return mp_obj_new_int_from_uint(snd_port_count());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_snd_channels_obj, m_snd_channels);
static mp_obj_t m_snd_note_on(size_t n_args, const mp_obj_t *args) {
    snd_ensure();
    snd_ok(snd_note_on(chan_arg(args[0]), midi_arg(args[1], "note"),
                       ((n_args > 2) ? midi_arg(args[2], "velocity") : 100u)));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_snd_note_on_obj, 2, 3,
                                           m_snd_note_on);
static mp_obj_t m_snd_note_off(mp_obj_t ch) {
    snd_ensure();
    snd_ok(snd_note_off(chan_arg(ch)));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_snd_note_off_obj, m_snd_note_off);
static mp_obj_t m_snd_volume(mp_obj_t ch, mp_obj_t v) {
    snd_ensure();
    snd_ok(snd_volume(chan_arg(ch), midi_arg(v, "volume")));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_snd_volume_obj, m_snd_volume);
static mp_obj_t m_snd_expression(mp_obj_t ch, mp_obj_t v) {
    snd_ensure();
    snd_ok(snd_expression(chan_arg(ch), midi_arg(v, "expression")));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_snd_expression_obj, m_snd_expression);
static mp_obj_t m_snd_pan(mp_obj_t ch, mp_obj_t v) {
    snd_ensure();
    snd_ok(snd_pan(chan_arg(ch), midi_arg(v, "pan")));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_snd_pan_obj, m_snd_pan);
static mp_obj_t m_snd_adsr(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    snd_ensure();
    snd_ok(snd_adsr(chan_arg(args[0]), midi_arg(args[1], "attack"),
                    midi_arg(args[2], "decay"), midi_arg(args[3], "sustain"),
                    midi_arg(args[4], "release")));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_snd_adsr_obj, 5, 5, m_snd_adsr);
static mp_obj_t m_snd_wave(mp_obj_t ch, mp_obj_t w) {
    snd_ensure();
    const int v = mp_obj_get_int(w);
    if (((v < 0) || (v >= AUDIO_WAVE_COUNT)))
        mp_raise_msg_varg((&mp_type_ValueError),
                          MP_ERROR_TEXT("no such wave %d (0..%d)"), v,
                          ((int)AUDIO_WAVE_COUNT - 1));
    snd_ok(snd_wave(chan_arg(ch), (unsigned)v));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_snd_wave_obj, m_snd_wave);
static mp_obj_t m_snd_program(mp_obj_t ch, mp_obj_t gm) {
    snd_ensure();
    const seq_patch_t p = seq_patch_of(midi_arg(gm, "program"));
    const unsigned c = chan_arg(ch);
    snd_ok((snd_wave(c, p.wave) && snd_adsr(c, p.a, p.d, p.s, p.r)));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_snd_program_obj, m_snd_program);
static mp_obj_t m_snd_bend(size_t n_args, const mp_obj_t *args) {
    snd_ensure();
    const int b = mp_obj_get_int(args[1]),
              range = (((n_args > 2) ? mp_obj_get_int(args[2]) : 2));
    if (((b < -8192) || (b > 8191)))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("bend is out of range (-8192..8191)"));
    if (((range < 0) || (range > 24)))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("bend range is out of range (0..24)"));
    snd_ok(snd_bend(chan_arg(args[0]), b, (unsigned)range));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_snd_bend_obj, 2, 3, m_snd_bend);
static mp_obj_t m_snd_freq(mp_obj_t ch, mp_obj_t hz) {
    snd_ensure();
    const mp_float_t f = mp_obj_get_float(hz);
    if (((f <= 0.0) || (f > 20000.0)))
        mp_raise_msg(
            (&mp_type_ValueError),
            MP_ERROR_TEXT("frequency is out of range (0 < hz <= 20000)"));
    snd_ok(snd_freq(chan_arg(ch), (float)f));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_snd_freq_obj, m_snd_freq);
static mp_obj_t m_snd_all_off(void) {
    if (snd_is_open())
        snd_all_off();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_snd_all_off_obj, m_snd_all_off);
static mp_obj_t m_snd_master(mp_obj_t v) {
    snd_ensure();
    snd_ok(snd_master(midi_arg(v, "master volume")));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_snd_master_obj, m_snd_master);
static mp_obj_t m_snd_mode(mp_obj_t ch) {
    return mp_obj_new_int_from_uint(snd_mode(chan_arg(ch)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_snd_mode_obj, m_snd_mode);
static mp_obj_t m_snd_set_mode(mp_obj_t ch, mp_obj_t m) {
    snd_ensure();
    const int v = mp_obj_get_int(m);
    if (((((v != SND_MODE_WT) && (v != SND_MODE_STREAM)) &&
          (v != SND_MODE_NOISE)) &&
         (v != SND_MODE_PCM)))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("no such sound mode"));
    snd_ok(snd_set_mode(chan_arg(ch), (unsigned)v));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_snd_set_mode_obj, m_snd_set_mode);
static mp_obj_t m_snd_level(mp_obj_t ch) {
    return mp_obj_new_int_from_uint(snd_level(chan_arg(ch)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_snd_level_obj, m_snd_level);
static mp_obj_t m_snd_phase(mp_obj_t ch) {
    static const char *const ph[] = {"idle", "attack", "decay", "sustain",
                                     "release"};
    const unsigned p = snd_phase(chan_arg(ch));
    return mp_obj_new_str(ph[((p < 5u) ? p : 0)],
                          strlen(ph[((p < 5u) ? p : 0)]));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_snd_phase_obj, m_snd_phase);
static mp_obj_t m_snd_pcm(mp_obj_t cho, mp_obj_t data) {
    snd_ensure();
    mp_buffer_info_t b;
    mp_get_buffer_raise(data, (&b), MP_BUFFER_READ);
    if (((b.len < 1) || (b.len > AUDIO_PCM_SAMPLES)))
        mp_raise_msg_varg(
            (&mp_type_ValueError),
            MP_ERROR_TEXT(
                "PCM data must be 1..%d bytes of signed 8-bit samples"),
            (int)AUDIO_PCM_SAMPLES);
    int8_t pcm[AUDIO_PCM_SAMPLES];
    memcpy(pcm, b.buf, b.len);
    snd_ok(snd_pcm(chan_arg(cho), pcm, (unsigned)b.len));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_snd_pcm_obj, m_snd_pcm);
static mp_obj_t m_snd_position(void) {
    return mp_obj_new_int_from_uint(sndseq_position_ms());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_snd_position_obj, m_snd_position);
static mp_obj_t m_snd_tempo(mp_obj_t pct) {
    const int v = mp_obj_get_int(pct);
    if (((v < 25) || (v > 400)))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("tempo is out of range (25..400)"));
    sndseq_tempo((unsigned)v);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_snd_tempo_obj, m_snd_tempo);
static mp_obj_t m_snd_sfx(mp_obj_t cho, mp_obj_t data) {
    snd_ensure();
    mp_buffer_info_t b;
    mp_get_buffer_raise(data, (&b), MP_BUFFER_READ);
    const char *why = "";
    if ((!sndseq_sfx((const uint8_t *)b.buf, (uint32_t)b.len, chan_arg(cho),
                     (&why))))
        mp_raise_msg_varg((&mp_type_ValueError), MP_ERROR_TEXT("%s"), why);
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_snd_sfx_obj, m_snd_sfx);
static mp_obj_t m_snd_sfx_stop(mp_obj_t ch) {
    sndseq_sfx_stop(chan_arg(ch));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_snd_sfx_stop_obj, m_snd_sfx_stop);
static mp_obj_t m_snd_sfx_playing(mp_obj_t ch) {
    return mp_obj_new_bool(sndseq_sfx_playing(chan_arg(ch)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_snd_sfx_playing_obj, m_snd_sfx_playing);
static mp_obj_t m_snd_reserve(mp_obj_t ch, mp_obj_t on) {
    sndseq_reserve(chan_arg(ch), mp_obj_is_true(on));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_snd_reserve_obj, m_snd_reserve);

// ---- ローレゾ面（モード 3〜6。Ruby の Machine::LowRes 相当）----
static void lr_need(void) {
    if ((!rbm_lr_open()))
        mp_raise_msg(
            (&mp_type_RuntimeError),
            MP_ERROR_TEXT(
                "the lowres plane is not open (use Machine.mode = 3, 4, 5, 6, 8 or 9)"));
}
static int lr_plane(mp_obj_t o) {
    const int p = mp_obj_get_int(o);
    if (((p < 0) || (p >= rbm_lr_planes())))
        mp_raise_msg_varg((&mp_type_ValueError),
                          MP_ERROR_TEXT("plane %d is out of range (0..%d)"), p,
                          (rbm_lr_planes() - 1));
    return p;
}
static int lr_palette_arg(mp_obj_t o) {
    const int p = mp_obj_get_int(o);
    if (((p < 0) || (p >= rbm_lr_palettes())))
        mp_raise_msg_varg((&mp_type_ValueError),
                          MP_ERROR_TEXT("palette %d is out of range (0..%d)"),
                          p, (rbm_lr_palettes() - 1));
    return p;
}
static int lr_map_palette_arg(
    mp_obj_t
        o) { // マップから指せるのは 16 本まで（2026-10-31、1 ます 16 ビット）
    const int p = mp_obj_get_int(o);
    if (((p < 0) || (p >= rbm_lr_map_palettes())))
        mp_raise_msg_varg(
            (&mp_type_ValueError),
            MP_ERROR_TEXT("map palette %d is out of range (0..%d)"), p,
            (rbm_lr_map_palettes() - 1));
    return p;
}
static mp_obj_t m_lr_ready(void) {
    return mp_obj_new_bool(rbm_lr_open());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_ready_obj, m_lr_ready);
static mp_obj_t m_lr_width(void) {
    return mp_obj_new_int(RBM_LR_W);
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_width_obj, m_lr_width);
static mp_obj_t m_lr_height(void) {
    return mp_obj_new_int(RBM_LR_H);
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_height_obj, m_lr_height);
static mp_obj_t m_lr_tiles(void) {
    lr_need();
    uint32_t n;
    rbm_lr_pattern((&n));
    return mp_obj_new_int_from_uint((n / 64u));
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_tiles_obj, m_lr_tiles);
static mp_obj_t m_lr_palettes(void) {
    lr_need();
    return mp_obj_new_int(rbm_lr_palettes());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_palettes_obj, m_lr_palettes);
static mp_obj_t m_lr_planes(void) {
    lr_need();
    return mp_obj_new_int(rbm_lr_planes());
} // 開いた BG の面の数（2026-11-29）
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_planes_obj, m_lr_planes);
static mp_obj_t m_lr_palette(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    lr_need();
    const int pal = lr_palette_arg(args[0]), c = mp_obj_get_int(args[1]);
    if (((c < 0) || (c >= RBM_LR_COLORS)))
        mp_raise_msg((&mp_type_ValueError), MP_ERROR_TEXT("color 0..127"));
    rbm_lr_palette(pal)[c] =
        rbm_rgb(((unsigned)mp_obj_get_int(args[2]) & 255u),
                ((unsigned)mp_obj_get_int(args[3]) & 255u),
                ((unsigned)mp_obj_get_int(args[4]) & 255u));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_lr_palette_obj, 5, 5,
                                           m_lr_palette);
static mp_obj_t m_lr_pattern(mp_obj_t tileo, mp_obj_t data) {
    lr_need();
    const int t = mp_obj_get_int(tileo);
    uint32_t cap;
    uint8_t *pat = rbm_lr_pattern((&cap));
    if (((t < 0) || (((uint32_t)t * 64u) >= cap)))
        mp_raise_msg_varg((&mp_type_ValueError),
                          MP_ERROR_TEXT("tile %d is out of range (0..%d)"), t,
                          (int)((cap / 64u) - 1u));
    const uint32_t off = (((uint32_t)t * 64u));
    mp_buffer_info_t b;
    if (mp_get_buffer(data, (&b), MP_BUFFER_READ)) {
        if (((off + b.len) > cap))
            mp_raise_msg(
                (&mp_type_ValueError),
                MP_ERROR_TEXT(
                    "the data goes past the end of the pattern memory"));
        memcpy((pat + off), b.buf, b.len);
        return mp_obj_new_int_from_uint(b.len);
    }
    size_t n;
    mp_obj_t *items;
    mp_obj_get_array(data, (&n), (&items));
    if (((off + n) > cap))
        mp_raise_msg(
            (&mp_type_ValueError),
            MP_ERROR_TEXT("the data goes past the end of the pattern memory"));
    for (size_t i = 0; (i < n); (i++))
        pat[(off + i)] = (uint8_t)mp_obj_get_int(items[i]);
    return mp_obj_new_int_from_uint(n);
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_lr_pattern_obj, m_lr_pattern);
static mp_obj_t m_lr_map(size_t n_args, const mp_obj_t *args) {
    lr_need();
    const int p = lr_plane(args[0]), tx = mp_obj_get_int(args[1]),
              ty = mp_obj_get_int(args[2]), tile = mp_obj_get_int(args[3]);
    const int pal = (((n_args > 4) ? lr_map_palette_arg(args[4]) : 0));
    const bool hf = (((n_args > 5) && mp_obj_is_true(args[5]))),
               vf = (((n_args > 6) && mp_obj_is_true(args[6])));
    if (((((tx < 0) || (tx >= (int)RBM_LR_MAP_W)) || (ty < 0)) ||
         (ty >= (int)RBM_LR_MAP_H)))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("map cells are 0..63"));
    if (((tile < 0) || (tile > (int)RBM_LR_ME_TILE)))
        mp_raise_msg((&mp_type_ValueError), MP_ERROR_TEXT("bad tile number"));
    rbm_lr_map(p)[((ty * RBM_LR_MAP_W) + tx)] =
        (uint16_t)(((((uint32_t)tile & RBM_LR_ME_TILE) |
                     (hf ? RBM_LR_ME_HFLIP : 0u)) |
                    (vf ? RBM_LR_ME_VFLIP : 0u)) |
                   ((uint32_t)pal << RBM_LR_ME_PAL_SHIFT));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_lr_map_obj, 4, 7, m_lr_map);
static mp_obj_t m_lr_map_get(mp_obj_t po, mp_obj_t txo, mp_obj_t tyo) {
    lr_need();
    const int p = lr_plane(po), tx = mp_obj_get_int(txo),
              ty = mp_obj_get_int(tyo);
    if ((((uint32_t)tx >= RBM_LR_MAP_W) || ((uint32_t)ty >= RBM_LR_MAP_H)))
        return mp_const_none;
    const uint32_t e = rbm_lr_map(p)[((ty * RBM_LR_MAP_W) + tx)];
    mp_obj_t v[4] = {mp_obj_new_int((e & RBM_LR_ME_TILE)),
                     mp_obj_new_int(((e >> RBM_LR_ME_PAL_SHIFT) & 15u)),
                     mp_obj_new_bool((e & RBM_LR_ME_HFLIP)),
                     mp_obj_new_bool((e & RBM_LR_ME_VFLIP))};
    return mp_obj_new_tuple(4, v);
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_lr_map_get_obj, m_lr_map_get);
static mp_obj_t m_lr_fill_map(size_t n_args, const mp_obj_t *args) {
    lr_need();
    const int p = lr_plane(args[0]), tile = mp_obj_get_int(args[1]);
    const int pal = (((n_args > 2) ? lr_map_palette_arg(args[2]) : 0));
    if (((tile < 0) || (tile > (int)RBM_LR_ME_TILE)))
        mp_raise_msg((&mp_type_ValueError), MP_ERROR_TEXT("bad tile number"));
    const uint16_t e = (uint16_t)(((uint32_t)tile & RBM_LR_ME_TILE) |
                                  ((uint32_t)pal << RBM_LR_ME_PAL_SHIFT));
    uint16_t *m = rbm_lr_map(p);
    for (unsigned i = 0; (i < (RBM_LR_MAP_W * RBM_LR_MAP_H)); (i++))
        m[i] = e;
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_lr_fill_map_obj, 2, 3,
                                           m_lr_fill_map);
static mp_obj_t m_lr_scroll(mp_obj_t po, mp_obj_t xo, mp_obj_t yo) {
    lr_need();
    const int p = lr_plane(po);
    bool on = true;
    (void)rbm_lr_bg_get(p, (&on), NULL,
                        NULL); // BG 0〜3（2026-11-29。BG2・BG3 は別の影）
    (void)rbm_lr_bg_set(p, on, (int)(mp_obj_get_int(xo) & 511),
                        (int)(mp_obj_get_int(yo) & 511));
    rbm_lr_commit();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_lr_scroll_obj, m_lr_scroll);
static mp_obj_t m_lr_bg_visible(mp_obj_t po, mp_obj_t on) {
    lr_need();
    const int p = lr_plane(po); // 0〜面数-1（2026-11-29 から 4 面まで）
    int sx = 0, sy = 0;
    (void)rbm_lr_bg_get(p, NULL, (&sx), (&sy));
    (void)rbm_lr_bg_set(p, mp_obj_is_true(on), sx, sy);
    rbm_lr_commit();
    return mp_obj_new_bool(mp_obj_is_true(on));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_lr_bg_visible_obj, m_lr_bg_visible);
static mp_obj_t m_lr_obj_visible(mp_obj_t on) {
    lr_need();
    rbm_lr_ctrl()->obj = mp_obj_is_true(on);
    rbm_lr_commit();
    return mp_obj_new_bool(mp_obj_is_true(on));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_lr_obj_visible_obj, m_lr_obj_visible);
static int lr_obj_arg(mp_obj_t o) {
    const int i = mp_obj_get_int(o);
    if (((i < 0) || (i >= RBM_LR_OBJS)))
        mp_raise_msg_varg((&mp_type_ValueError),
                          MP_ERROR_TEXT("object %d is out of range (0..%d)"), i,
                          (RBM_LR_OBJS - 1));
    return i;
}
static mp_obj_t m_lr_obj(size_t n_args, const mp_obj_t *args) {
    lr_need();
    const int i = lr_obj_arg(args[0]);
    const int x = mp_obj_get_int(args[1]), y = mp_obj_get_int(args[2]),
              tile = mp_obj_get_int(args[3]);
    const int w = mp_obj_get_int(args[4]), h = mp_obj_get_int(args[5]);
    const int pal = (((n_args > 6) ? lr_palette_arg(args[6]) : 0));
    const int pri = (((n_args > 7) ? mp_obj_get_int(args[7]) : 0));
    const bool hf = (((n_args > 8) && mp_obj_is_true(args[8]))),
               vf = (((n_args > 9) && mp_obj_is_true(args[9])));
    const int rot = (((n_args > 10) ? mp_obj_get_int(args[10]) : 0));
    const int scale = (((n_args > 11) ? mp_obj_get_int(args[11]) : 0));
    const int wc =
        (((w == 8) ? 0
                   : ((w == 16) ? 1 : ((w == 32) ? 2 : ((w == 64) ? 3 : -1)))));
    if ((wc < 0))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("object width is 8, 16, 32 or 64"));
    if (((h < 1) || (h > 256)))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("object height is 1..256"));
    if (((pri < 0) || (pri > 4)))
        mp_raise_msg(
            (&mp_type_ValueError),
            MP_ERROR_TEXT(
                "object priority is 0..4")); // 3・4 は 2026-11-29（α3）
    if (((tile < 0) || (tile > 0xFFFF)))
        mp_raise_msg((&mp_type_ValueError), MP_ERROR_TEXT("bad tile number"));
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
    rbm_lr_obj_set_transform(i, (unsigned)rot, scale);
    rbm_lr_commit();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_lr_obj_obj, 6, 12, m_lr_obj);
static mp_obj_t m_lr_obj_move(mp_obj_t io, mp_obj_t xo, mp_obj_t yo) {
    const int i = lr_obj_arg(io);
    rbm_lr_obj_t *o = (&rbm_lr_oam()[i]);
    o->x = (int16_t)mp_obj_get_int(xo);
    o->y = (int16_t)mp_obj_get_int(yo);
    rbm_lr_commit();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_lr_obj_move_obj, m_lr_obj_move);
static mp_obj_t m_lr_obj_hide(mp_obj_t io) {
    const int i = lr_obj_arg(io);
    rbm_lr_oam()[i].attr &= (uint16_t)(~RBM_LR_OBJ_SHOW);
    rbm_lr_commit();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_lr_obj_hide_obj, m_lr_obj_hide);
static mp_obj_t m_lr_obj_get(mp_obj_t io) {
    const int i = lr_obj_arg(io);
    const rbm_lr_obj_t *o = (&rbm_lr_oam()[i]);
    unsigned rot = 0;
    int scale = 0;
    rbm_lr_obj_get_transform(i, (&rot), (&scale));
    mp_obj_t v[6] = {mp_obj_new_int(o->x), mp_obj_new_int(o->y),
                     mp_obj_new_int(o->pattern),
                     mp_obj_new_bool((o->attr & RBM_LR_OBJ_SHOW)),
                     mp_obj_new_int_from_uint(rot), mp_obj_new_int(scale)};
    return mp_obj_new_tuple(6, v);
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_lr_obj_get_obj, m_lr_obj_get);
static mp_obj_t m_lr_clear(void) {
    lr_need();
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
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_clear_obj, m_lr_clear);
static mp_obj_t m_lr_raster_clear(void) {
    lr_need();
    rbm_lr_raster_clear();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_raster_clear_obj, m_lr_raster_clear);
static mp_obj_t m_lr_backdrop(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    lr_need();
    const int y = mp_obj_get_int(args[0]);
    if (((y < 0) || (y >= (int)(RBM_LR_H * 2u))))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("backdrop line is 0..479"));
    rbm_lr_raster_backdrop(y,
                           rbm_rgb(((unsigned)mp_obj_get_int(args[1]) & 255u),
                                   ((unsigned)mp_obj_get_int(args[2]) & 255u),
                                   ((unsigned)mp_obj_get_int(args[3]) & 255u)));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_lr_backdrop_obj, 4, 4,
                                           m_lr_backdrop);
static mp_obj_t m_lr_raster(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    lr_need();
    const int p = lr_plane(args[0]), y = mp_obj_get_int(args[1]),
              clut = lr_palette_arg(args[2]);
    if (((y < 0) || (y >= (int)(RBM_LR_H * 2u))))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("raster line is 0..479"));
    rbm_lr_raster(p, y, clut, mp_obj_get_int(args[3]), mp_obj_get_int(args[4]));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_lr_raster_obj, 5, 5, m_lr_raster);
static mp_obj_t m_lr_raster_wave(mp_obj_t po, mp_obj_t tab, mp_obj_t phaseo) {
    lr_need();
    const int p = lr_plane(po);
    mp_buffer_info_t b;
    mp_get_buffer_raise(tab, (&b), MP_BUFFER_READ);
    if (((b.len < 1) || (b.len > 4096)))
        mp_raise_msg((&mp_type_ValueError),
                     MP_ERROR_TEXT("raster_wave: the table is 1..4096 bytes"));
    rbm_lr_raster_wave(p, (const uint8_t *)b.buf, (unsigned)b.len,
                       (unsigned)mp_obj_get_int(phaseo));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_lr_raster_wave_obj, m_lr_raster_wave);

// M7（画面モード 8・9、2026-11-29）。24.8 固定小数点（1.0 = 256）。
static mp_obj_t m_lr_m7_active(void) {
    lr_need();
    return mp_obj_new_bool(rbm_lr_m7_active());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_m7_active_obj, m_lr_m7_active);
static mp_obj_t m_lr_m7_affine(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    lr_need();
    rbm_lr_m7_set_affine(mp_obj_get_int(args[0]), mp_obj_get_int(args[1]),
                         mp_obj_get_int(args[2]), mp_obj_get_int(args[3]),
                         mp_obj_get_int(args[4]), mp_obj_get_int(args[5]));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_lr_m7_affine_obj, 6, 6,
                                           m_lr_m7_affine);
static mp_obj_t m_lr_m7_set(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    lr_need();
    rbm_lr_m7_set_matrix(mp_obj_get_int(args[0]), mp_obj_get_int(args[1]),
                         mp_obj_get_int(args[2]), mp_obj_get_int(args[3]),
                         mp_obj_get_int(args[4]), mp_obj_get_int(args[5]),
                         mp_obj_get_int(args[6]), mp_obj_get_int(args[7]));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_lr_m7_set_obj, 8, 8, m_lr_m7_set);
static mp_obj_t m_lr_m7_line(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    lr_need();
    rbm_lr_m7_set_line(mp_obj_get_int(args[0]), mp_obj_get_int(args[1]),
                       mp_obj_get_int(args[2]), mp_obj_get_int(args[3]),
                       mp_obj_get_int(args[4]));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_lr_m7_line_obj, 5, 5,
                                           m_lr_m7_line);
static mp_obj_t m_lr_m7_clear(void) {
    lr_need();
    rbm_lr_m7_clear_lines();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_m7_clear_obj, m_lr_m7_clear);
static mp_obj_t m_lr_m7_begin(void) {
    lr_need();
    rbm_lr_m7_begin();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_m7_begin_obj, m_lr_m7_begin);
static mp_obj_t m_lr_m7_commit(void) {
    lr_need();
    rbm_lr_m7_commit();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_m7_commit_obj, m_lr_m7_commit);
static mp_obj_t m_lr_m7_over(void) {
    lr_need();
    return mp_obj_new_int(rbm_lr_m7_get_over());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_m7_over_obj, m_lr_m7_over);
static mp_obj_t m_lr_m7_set_over(mp_obj_t mode) {
    lr_need();
    rbm_lr_m7_set_over(mp_obj_get_int(mode));
    return mode;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_lr_m7_set_over_obj, m_lr_m7_set_over);
static mp_obj_t m_lr_m7_plane(void) {
    lr_need();
    return mp_obj_new_int(rbm_lr_m7_get_plane());
}
static MP_DEFINE_CONST_FUN_OBJ_0(m_lr_m7_plane_obj, m_lr_m7_plane);
static mp_obj_t m_lr_m7_set_plane(mp_obj_t plane) {
    lr_need();
    rbm_lr_m7_set_plane(mp_obj_get_int(plane));
    return plane;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_lr_m7_set_plane_obj, m_lr_m7_set_plane);

// ---- 既存の時計・キー・テキスト端末 ----
static mp_obj_t machine_key_down(mp_obj_t k) {
    return mp_obj_new_bool(rbm_key_down(mp_obj_get_int(k)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(machine_key_down_obj, machine_key_down);
static mp_obj_t machine_clear_keys(void) {
    rbm_key_clear();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_clear_keys_obj, machine_clear_keys);
static mp_obj_t machine_keyboard(void) {
    return mp_obj_new_bool(rbm_keyboard());
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_keyboard_obj, machine_keyboard);
static mp_obj_t machine_locate(mp_obj_t x, mp_obj_t y) {
    rbterm_locate((unsigned)mp_obj_get_int(x), (unsigned)mp_obj_get_int(y));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(machine_locate_obj, machine_locate);
static mp_obj_t machine_cursor(void) {
    unsigned x = 0, y = 0;
    rbterm_cursor((&x), (&y));
    mp_obj_t v[2] = {mp_obj_new_int_from_uint(x), mp_obj_new_int_from_uint(y)};
    return mp_obj_new_tuple(2, v);
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_cursor_obj, machine_cursor);

static mp_obj_t machine_delay(mp_obj_t ms) {
    sgnano_py_delay_us(((uint32_t)mp_obj_get_int(ms) * 1000u));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(machine_delay_obj, machine_delay);
static mp_obj_t machine_sleep_ms(mp_obj_t ms) {
    sgnano_py_delay_us(((uint32_t)mp_obj_get_int(ms) * 1000u));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(machine_sleep_ms_obj, machine_sleep_ms);
static mp_obj_t machine_sleep_us(mp_obj_t us) {
    sgnano_py_delay_us((uint32_t)mp_obj_get_int(us));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(machine_sleep_us_obj, machine_sleep_us);
static mp_obj_t machine_ticks_ms(void) {
    return mp_obj_new_int_from_uint(sgnano_py_ms());
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_ticks_ms_obj, machine_ticks_ms);
static mp_obj_t machine_ticks_us(void) {
    return mp_obj_new_int_from_uint(sgnano_py_us());
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_ticks_us_obj, machine_ticks_us);
static mp_obj_t machine_key(void) {
    return mp_obj_new_int(sgnano_py_key_read_nb());
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_key_obj, machine_key);
static mp_obj_t machine_key_wait(void) {
    return mp_obj_new_int(sgnano_py_key_read());
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_key_wait_obj, machine_key_wait);
// IME を通した 1 バイト（UTF-8 の字はバイトで続けて届く。2026-11-16、input() のため）
int sgnano_py_key_read_line(void);
static mp_obj_t machine_key_wait_line(void) {
    return mp_obj_new_int(sgnano_py_key_read_line());
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_key_wait_line_obj,
                                 machine_key_wait_line);
// キーを画面から読んでいるか（シェルの stdin・パイプ・リダイレクトからでない）。input() が打った字を画面に返すかに使う（2026-11-16）
bool rbterm_sink_has_in(void);
static mp_obj_t machine_key_echo(void) {
    return mp_obj_new_bool((!rbterm_sink_has_in()));
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_key_echo_obj, machine_key_echo);
static mp_obj_t machine_text_write(mp_obj_t s) {
    const char *p = mp_obj_str_get_str(s);
    sgnano_py_term_write(p, strlen(p));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(machine_text_write_obj, machine_text_write);
static mp_obj_t machine_text_puts(mp_obj_t s) {
    sgnano_py_text_puts(mp_obj_str_get_str(s));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(machine_text_puts_obj, machine_text_puts);
static mp_obj_t machine_text_clear_term(void) {
    sgnano_py_text_clear(TATTR_CLEAR);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_text_clear_term_obj,
                                 machine_text_clear_term);
static mp_obj_t machine_cols(void) {
    return mp_obj_new_int_from_uint(sgnano_py_term_cols());
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_cols_obj, machine_cols);
static mp_obj_t machine_rows(void) {
    return mp_obj_new_int_from_uint(sgnano_py_term_rows());
}
static MP_DEFINE_CONST_FUN_OBJ_0(machine_rows_obj, machine_rows);

// ---- 音楽の口（machine.Music、2026-11-11）----
// Ruby の Machine::Music と同じ。VGM/VGZ・MP3/OGG/WAV を裏のタスクで鳴らす。
// 引数付きのメソッドを持つので、型ではなく 1 つのインスタンスを machine.Music に置く
// （MicroPython の型オブジェクトは、引数付きの関数を self 検査に掛けてしまうため）。
typedef struct {
    mp_obj_base_t base;
} machine_namespace_t;

static mp_obj_t m_music_play(size_t n_args, const mp_obj_t *args) {
    (void)args[0];
    const char *path = mp_obj_str_get_str(args[1]);
    const bool loop = (((n_args > 2) && mp_obj_is_true(args[2])));
    char abs[300];
    if ((!sgnano_py_abs_path(path, abs, sizeof abs)))
        mp_raise_ValueError(MP_ERROR_TEXT("invalid path"));
    const int rc = music_play(abs, (loop ? MUSIC_F_LOOP : 0u));
    if ((rc < 0)) {
        music_info_t mi;
        music_info((&mi));
        mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s"),
                          (mi.error[0] ? mi.error : "could not play"));
    }
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_music_play_obj, 2, 3,
                                           m_music_play);
static mp_obj_t m_music_stop(mp_obj_t self) {
    (void)self;
    music_stop();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_music_stop_obj, m_music_stop);
static mp_obj_t m_music_pause(mp_obj_t self, mp_obj_t on) {
    (void)self;
    music_pause(mp_obj_is_true(on));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_music_pause_obj, m_music_pause);
static mp_obj_t m_music_playing(mp_obj_t self) {
    (void)self;
    music_info_t mi;
    music_info((&mi));
    return mp_obj_new_bool(
        ((mi.state == MUSIC_PLAYING) || (mi.state == MUSIC_PAUSED)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_music_playing_obj, m_music_playing);
static mp_obj_t m_music_paused(mp_obj_t self) {
    (void)self;
    music_info_t mi;
    music_info((&mi));
    return mp_obj_new_bool((mi.state == MUSIC_PAUSED));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_music_paused_obj, m_music_paused);
static mp_obj_t m_music_volume(mp_obj_t self, mp_obj_t v) {
    (void)self;
    const int n = mp_obj_get_int(v);
    if (((n < 0) || (n > (int)MUSIC_VOL_MAX)))
        mp_raise_ValueError(MP_ERROR_TEXT(
            "music volume must be 0..254")); // 127 = 100%、254 = 200%
    music_volume((unsigned)n);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_music_volume_obj, m_music_volume);
static mp_obj_t m_music_seek(mp_obj_t self, mp_obj_t ms) {
    (void)self;
    const int n = mp_obj_get_int(ms);
    if ((n < 0))
        mp_raise_ValueError(MP_ERROR_TEXT("music seek must be >= 0"));
    if ((music_seek((uint32_t)n) < 0))
        mp_raise_msg((&mp_type_NotImplementedError),
                     MP_ERROR_TEXT("this music format cannot seek"));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_music_seek_obj, m_music_seek);
static mp_obj_t m_music_position(mp_obj_t self) {
    (void)self;
    music_info_t mi;
    music_info((&mi));
    return mp_obj_new_int_from_uint(mi.pos_ms);
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_music_position_obj, m_music_position);
static mp_obj_t m_music_length(mp_obj_t self) {
    (void)self;
    music_info_t mi;
    music_info((&mi));
    return mp_obj_new_int_from_uint(mi.len_ms);
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_music_length_obj, m_music_length);
static mp_obj_t m_music_format(mp_obj_t self) {
    (void)self;
    music_info_t mi;
    music_info((&mi));
    return mp_obj_new_int(mi.format);
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_music_format_obj, m_music_format);
static mp_obj_t m_music_title(mp_obj_t self) {
    (void)self;
    music_info_t mi;
    music_info((&mi));
    return mp_obj_new_str(mi.title, strlen(mi.title));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_music_title_obj, m_music_title);
static mp_obj_t m_music_underruns(mp_obj_t self) {
    (void)self;
    music_info_t mi;
    music_info((&mi));
    return mp_obj_new_int_from_uint(mi.underruns);
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_music_underruns_obj, m_music_underruns);
static mp_obj_t m_music_load(mp_obj_t self) {
    (void)self;
    music_info_t mi;
    music_info((&mi));
    return mp_obj_new_int_from_uint(mi.load_pct);
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_music_load_obj, m_music_load);

static const mp_rom_map_elem_t machine_music_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_play), MP_ROM_PTR((&m_music_play_obj))},
    {MP_ROM_QSTR(MP_QSTR_stop), MP_ROM_PTR((&m_music_stop_obj))},
    {MP_ROM_QSTR(MP_QSTR_pause), MP_ROM_PTR((&m_music_pause_obj))},
    {MP_ROM_QSTR(MP_QSTR_playing), MP_ROM_PTR((&m_music_playing_obj))},
    {MP_ROM_QSTR(MP_QSTR_paused), MP_ROM_PTR((&m_music_paused_obj))},
    {MP_ROM_QSTR(MP_QSTR_volume), MP_ROM_PTR((&m_music_volume_obj))},
    {MP_ROM_QSTR(MP_QSTR_seek), MP_ROM_PTR((&m_music_seek_obj))},
    {MP_ROM_QSTR(MP_QSTR_position), MP_ROM_PTR((&m_music_position_obj))},
    {MP_ROM_QSTR(MP_QSTR_length), MP_ROM_PTR((&m_music_length_obj))},
    {MP_ROM_QSTR(MP_QSTR_format), MP_ROM_PTR((&m_music_format_obj))},
    {MP_ROM_QSTR(MP_QSTR_title), MP_ROM_PTR((&m_music_title_obj))},
    {MP_ROM_QSTR(MP_QSTR_underruns), MP_ROM_PTR((&m_music_underruns_obj))},
    {MP_ROM_QSTR(MP_QSTR_load), MP_ROM_PTR((&m_music_load_obj))},
    {MP_ROM_QSTR(MP_QSTR_LOOP), MP_ROM_INT(MUSIC_F_LOOP)},
    {MP_ROM_QSTR(MP_QSTR_MP3), MP_ROM_INT(MUSIC_FMT_MP3)},
    {MP_ROM_QSTR(MP_QSTR_OGG), MP_ROM_INT(MUSIC_FMT_OGG)},
    {MP_ROM_QSTR(MP_QSTR_WAV), MP_ROM_INT(MUSIC_FMT_WAV)},
    {MP_ROM_QSTR(MP_QSTR_VGM), MP_ROM_INT(MUSIC_FMT_VGM)},
};
static MP_DEFINE_CONST_DICT(machine_music_locals, machine_music_locals_table);
static MP_DEFINE_CONST_OBJ_TYPE(machine_music_type, MP_QSTR_Music,
                                MP_TYPE_FLAG_NONE, locals_dict,
                                &machine_music_locals);
static machine_namespace_t machine_music_obj = {{(&machine_music_type)}};

// ---- 圧縮と書庫（machine.Archive、2026-11-17。Ruby の Machine::Archive と同じ、src/archive/arcfw.h）----
static void arc_raise(const char *what, int e) {
    const char *w = arcfw_last_why();
    mp_raise_msg_varg((&mp_type_OSError), MP_ERROR_TEXT("%s: %s"), what,
                      (w ? w : arc_strerror(e)));
}
static bool arc_tick(void *u, uint64_t in, uint64_t out, const char *name) {
    (void)u;
    (void)in;
    (void)out;
    (void)name;
    return (!sgnano_py_stop_requested());
}
static void arc_path(mp_obj_t o, char *abs) {
    if ((!sgnano_py_abs_path(mp_obj_str_get_str(o), abs, 300)))
        mp_raise_ValueError(MP_ERROR_TEXT("invalid path"));
}
static mp_obj_t m_arc_compress(size_t n_args, const mp_obj_t *args) {
    mp_buffer_info_t b;
    mp_get_buffer_raise(args[1], (&b), MP_BUFFER_READ);
    const int fmt = (((n_args > 2) ? mp_obj_get_int(args[2]) : ARC_GZIP)),
              level = (((n_args > 3) ? mp_obj_get_int(args[3]) : 6));
    if (((fmt < 0) || (fmt >= ARC_FMT_COUNT)))
        mp_raise_ValueError(MP_ERROR_TEXT("unknown format"));
    const uint32_t cap = ((((uint32_t)b.len + ((uint32_t)b.len / 8u)) + 1024u));
    vstr_t v;
    vstr_init_len((&v), cap);
    uint32_t got = 0;
    const int e = arcfw_mem(true, (arc_fmt_t)fmt, level, b.buf, (uint32_t)b.len,
                            v.buf, cap, (&got));
    if (e) {
        vstr_clear((&v));
        arc_raise("Archive.compress", e);
    }
    v.len = got;
    return mp_obj_new_bytes_from_vstr((&v));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_arc_compress_obj, 2, 4,
                                           m_arc_compress);
static mp_obj_t m_arc_decompress(size_t n_args, const mp_obj_t *args) {
    mp_buffer_info_t b;
    mp_get_buffer_raise(args[1], (&b), MP_BUFFER_READ);
    const int fmt = ((((n_args > 2) && (args[2] != mp_const_none))
                          ? mp_obj_get_int(args[2])
                          : arc_detect((const uint8_t *)b.buf, b.len)));
    if (((fmt < 0) || (fmt >= ARC_FMT_COUNT)))
        mp_raise_ValueError(
            MP_ERROR_TEXT("unknown format (give machine.Archive.GZIP etc.)"));
    for (uint32_t cap = (((uint32_t)b.len * 4u) + 4096u);;
         (cap *= 2u)) { // 伸張後の大きさは分からないので、入らなければ倍に
        if ((cap > ((4u * 1024u) * 1024u)))
            cap = (((4u * 1024u) * 1024u));
        vstr_t v;
        vstr_init_len((&v), cap);
        uint32_t got = 0;
        const int e = arcfw_mem(false, (arc_fmt_t)fmt, 0, b.buf,
                                (uint32_t)b.len, v.buf, cap, (&got));
        if ((!e)) {
            v.len = got;
            return mp_obj_new_bytes_from_vstr((&v));
        }
        vstr_clear((&v));
        if (((e != ARC_EINVAL) || (cap >= ((4u * 1024u) * 1024u))))
            arc_raise("Archive.decompress",
                      ((e == ARC_EINVAL) ? ARC_ENOMEM : e));
    }
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_arc_decompress_obj, 2, 3,
                                           m_arc_decompress);
static mp_obj_t m_arc_compress_file(size_t n_args, const mp_obj_t *args) {
    char ai[300], ao[300];
    arc_path(args[1], ai);
    arc_path(args[2], ao);
    const int fmt = (((n_args > 3) ? mp_obj_get_int(args[3]) : ARC_GZIP)),
              level = (((n_args > 4) ? mp_obj_get_int(args[4]) : 6));
    if (((fmt < 0) || (fmt >= ARC_FMT_COUNT)))
        mp_raise_ValueError(MP_ERROR_TEXT("unknown format"));
    const int e = arcfw_file(true, fmt, level, ai, ao, arc_tick, NULL);
    if (e)
        arc_raise("Archive.compress_file", e);
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_arc_compress_file_obj, 3, 5,
                                           m_arc_compress_file);
static mp_obj_t m_arc_decompress_file(mp_obj_t self, mp_obj_t in,
                                      mp_obj_t out) {
    (void)self;
    char ai[300], ao[300];
    arc_path(in, ai);
    arc_path(out, ao);
    const int e = arcfw_file(false, -1, 0, ai, ao, arc_tick, NULL);
    if (e)
        arc_raise("Archive.decompress_file", e);
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_arc_decompress_file_obj,
                                 m_arc_decompress_file);
static int arc_list_cb(void *u, const arcfw_entry_t *e) {
    mp_obj_t d = mp_obj_new_dict(6);
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_name),
                      mp_obj_new_str(e->name, strlen(e->name)));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_size),
                      mp_obj_new_int_from_ull(e->size));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_csize),
                      mp_obj_new_int_from_ull(e->csize));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_mtime),
                      mp_obj_new_int_from_uint(e->mtime));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_crc),
                      mp_obj_new_int_from_uint(e->crc));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_dir),
                      mp_obj_new_bool(e->is_dir));
    mp_obj_list_append((*(mp_obj_t *)u), d);
    return ((sgnano_py_stop_requested() ? ARC_ECANCEL : 0));
}
static mp_obj_t m_arc_list(mp_obj_t self, mp_obj_t path) {
    (void)self;
    char abs[300];
    arc_path(path, abs);
    mp_obj_t l = mp_obj_new_list(0, NULL);
    const int e = arcfw_list(abs, arc_list_cb, (&l));
    if (e)
        arc_raise("Archive.list", e);
    return l;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_arc_list_obj, m_arc_list);
static mp_obj_t m_arc_extract(size_t n_args, const mp_obj_t *args) {
    char abs[300], ad[300];
    arc_path(args[1], abs);
    if ((n_args > 2))
        arc_path(args[2], ad);
    else if ((!sgnano_py_abs_path(".", ad, sizeof ad)))
        mp_raise_ValueError(MP_ERROR_TEXT("invalid path"));
    const char *only = ((((n_args > 3) && (args[3] != mp_const_none))
                             ? mp_obj_str_get_str(args[3])
                             : NULL));
    unsigned files = 0;
    const int e = arcfw_extract(abs, ad, ((only && (*only)) ? only : NULL), 0,
                                arc_tick, NULL, (&files));
    if (e)
        arc_raise("Archive.extract", e);
    return mp_obj_new_int_from_uint(files);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_arc_extract_obj, 2, 4,
                                           m_arc_extract);
static mp_obj_t m_arc_create(size_t n_args, const mp_obj_t *args) {
    char abs[300];
    arc_path(args[1], abs);
    int kind;
    arc_fmt_t method;
    if ((!arcfw_kind_of(abs, (&kind), (&method))))
        mp_raise_ValueError(MP_ERROR_TEXT(
            "the archive name must end with .zip .7z .tar .tar.gz .tar.bz2 .tar.xz or .tar.lzma"));
    if (((n_args > 3) && (args[3] != mp_const_none))) {
        const int v = mp_obj_get_int(args[3]);
        if ((((((kind == ARC_KIND_ZIP) && (v != ARC_STORE)) &&
               (v != ARC_DEFLATE)) &&
              (v != ARC_BZIP2)) &&
             (v != ARC_LZMA)))
            mp_raise_ValueError(
                MP_ERROR_TEXT("zip: use STORE, DEFLATE, BZIP2 or LZMA"));
        if ((kind != ARC_KIND_7Z))
            method = (arc_fmt_t)v;
    }
    const int level = (((n_args > 4) ? mp_obj_get_int(args[4]) : 6));
    size_t n;
    mp_obj_t *items;
    mp_obj_get_array(args[2], (&n), (&items));
    if (((n < 1) || (n > 256)))
        mp_raise_ValueError(MP_ERROR_TEXT("give 1 to 256 paths"));
    char (*pp)[300] = (char (*)[300])m_new(char, (n * 300u));
    const char **pv = m_new(const char *, n);
    for (size_t i = 0; (i < n); (i++)) {
        arc_path(items[i], pp[i]);
        pv[i] = pp[i];
    }
    unsigned cnt = 0;
    const int e = arcfw_create(abs, kind, method, level, pv, (unsigned)n,
                               arc_tick, NULL, (&cnt));
    m_del(char, pp, (n * 300u));
    m_del(const char *, pv, n);
    if (e)
        arc_raise("Archive.create", e);
    return mp_obj_new_int_from_uint(cnt);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_arc_create_obj, 3, 5,
                                           m_arc_create);
static const mp_rom_map_elem_t machine_archive_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_compress), MP_ROM_PTR((&m_arc_compress_obj))},
    {MP_ROM_QSTR(MP_QSTR_decompress), MP_ROM_PTR((&m_arc_decompress_obj))},
    {MP_ROM_QSTR(MP_QSTR_compress_file),
     MP_ROM_PTR((&m_arc_compress_file_obj))},
    {MP_ROM_QSTR(MP_QSTR_decompress_file),
     MP_ROM_PTR((&m_arc_decompress_file_obj))},
    {MP_ROM_QSTR(MP_QSTR_list), MP_ROM_PTR((&m_arc_list_obj))},
    {MP_ROM_QSTR(MP_QSTR_extract), MP_ROM_PTR((&m_arc_extract_obj))},
    {MP_ROM_QSTR(MP_QSTR_create), MP_ROM_PTR((&m_arc_create_obj))},
    {MP_ROM_QSTR(MP_QSTR_STORE), MP_ROM_INT(ARC_STORE)},
    {MP_ROM_QSTR(MP_QSTR_DEFLATE), MP_ROM_INT(ARC_DEFLATE)},
    {MP_ROM_QSTR(MP_QSTR_ZLIB), MP_ROM_INT(ARC_ZLIB)},
    {MP_ROM_QSTR(MP_QSTR_GZIP), MP_ROM_INT(ARC_GZIP)},
    {MP_ROM_QSTR(MP_QSTR_BZIP2), MP_ROM_INT(ARC_BZIP2)},
    {MP_ROM_QSTR(MP_QSTR_LZMA), MP_ROM_INT(ARC_LZMA)},
    {MP_ROM_QSTR(MP_QSTR_XZ), MP_ROM_INT(ARC_XZ)},
};
static MP_DEFINE_CONST_DICT(machine_archive_locals,
                            machine_archive_locals_table);
static MP_DEFINE_CONST_OBJ_TYPE(machine_archive_type, MP_QSTR_Archive,
                                MP_TYPE_FLAG_NONE, locals_dict,
                                &machine_archive_locals);
static machine_namespace_t machine_archive_obj = {{(&machine_archive_type)}};

// ---- MIDI（machine.MIDI、2026-11-11、ABI 4.13）----
static mp_obj_t m_midi_available(mp_obj_t self) {
    (void)self;
    return mp_obj_new_bool(midi_available());
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_midi_available_obj, m_midi_available);
static mp_obj_t m_midi_usb(mp_obj_t self) {
    (void)self;
    return mp_obj_new_bool(midi_usb_available());
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_midi_usb_obj, m_midi_usb);
static mp_obj_t m_midi_bytes(mp_obj_t self) {
    (void)self;
    return mp_obj_new_int_from_uint(midi_available_bytes());
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_midi_bytes_obj, m_midi_bytes);
static mp_obj_t m_midi_read(size_t n_args, const mp_obj_t *args) {
    (void)args[0];
    int n = (((n_args > 1) ? mp_obj_get_int(args[1]) : 64));
    if ((n < 0))
        n = 0;
    if ((n > 255))
        n = 255;
    uint8_t b[256];
    const unsigned got = midi_read(b, (unsigned)n);
    return mp_obj_new_bytes(b, got);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_midi_read_obj, 1, 2, m_midi_read);
static mp_obj_t m_midi_write(mp_obj_t self, mp_obj_t data) {
    (void)self;
    size_t n = 0;
    const char *p = mp_obj_str_get_data(data, (&n));
    return mp_obj_new_int_from_uint(
        midi_write((const uint8_t *)p, (unsigned)n));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_midi_write_obj, m_midi_write);
static mp_obj_t m_midi_input_route(mp_obj_t self) {
    (void)self;
    return mp_obj_new_int_from_uint(midi_input_route());
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_midi_input_route_obj, m_midi_input_route);
static mp_obj_t m_midi_output_route(mp_obj_t self) {
    (void)self;
    return mp_obj_new_int_from_uint(midi_output_route());
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_midi_output_route_obj, m_midi_output_route);
static mp_obj_t m_midi_set_route(mp_obj_t self, mp_obj_t in, mp_obj_t out) {
    (void)self;
    midi_set_route((unsigned)mp_obj_get_int(in), (unsigned)mp_obj_get_int(out));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_midi_set_route_obj, m_midi_set_route);

static const mp_rom_map_elem_t machine_midi_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_available), MP_ROM_PTR((&m_midi_available_obj))},
    {MP_ROM_QSTR(MP_QSTR_usb), MP_ROM_PTR((&m_midi_usb_obj))},
    {MP_ROM_QSTR(MP_QSTR_bytes), MP_ROM_PTR((&m_midi_bytes_obj))},
    {MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR((&m_midi_read_obj))},
    {MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR((&m_midi_write_obj))},
    {MP_ROM_QSTR(MP_QSTR_input_route), MP_ROM_PTR((&m_midi_input_route_obj))},
    {MP_ROM_QSTR(MP_QSTR_output_route), MP_ROM_PTR((&m_midi_output_route_obj))},
    {MP_ROM_QSTR(MP_QSTR_set_route), MP_ROM_PTR((&m_midi_set_route_obj))},
    {MP_ROM_QSTR(MP_QSTR_DIN), MP_ROM_INT(1)},
    {MP_ROM_QSTR(MP_QSTR_USB), MP_ROM_INT(2)},
};
static MP_DEFINE_CONST_DICT(machine_midi_locals, machine_midi_locals_table);
static MP_DEFINE_CONST_OBJ_TYPE(machine_midi_type, MP_QSTR_MIDI,
                                MP_TYPE_FLAG_NONE, locals_dict,
                                &machine_midi_locals);
static machine_namespace_t machine_midi_obj = {{(&machine_midi_type)}};

// ---- GPIO（machine.GPIO、2026-11-11、ABI 5.0）----

static mp_obj_t m_gpio_init(mp_obj_t self, mp_obj_t pin) {
    (void)self;
    return mp_obj_new_int(userio_gpio_init((unsigned)mp_obj_get_int(pin)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_gpio_init_obj, m_gpio_init);
static mp_obj_t m_gpio_set_dir(mp_obj_t self, mp_obj_t pin, mp_obj_t out) {
    (void)self;
    return mp_obj_new_int(userio_gpio_set_dir((unsigned)mp_obj_get_int(pin),
                                              mp_obj_is_true(out)));
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_gpio_set_dir_obj, m_gpio_set_dir);
static mp_obj_t m_gpio_set_pull(mp_obj_t self, mp_obj_t pin, mp_obj_t pull) {
    (void)self;
    return mp_obj_new_int(userio_gpio_set_pull((unsigned)mp_obj_get_int(pin),
                                               mp_obj_get_int(pull)));
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_gpio_set_pull_obj, m_gpio_set_pull);
static mp_obj_t m_gpio_set_function(mp_obj_t self, mp_obj_t pin,
                                    mp_obj_t func) {
    (void)self;
    return mp_obj_new_int(userio_gpio_set_function(
        (unsigned)mp_obj_get_int(pin), (unsigned)mp_obj_get_int(func)));
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_gpio_set_function_obj, m_gpio_set_function);
static mp_obj_t m_gpio_put(mp_obj_t self, mp_obj_t pin, mp_obj_t value) {
    (void)self;
    userio_gpio_put((unsigned)mp_obj_get_int(pin), mp_obj_is_true(value));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_gpio_put_obj, m_gpio_put);
static mp_obj_t m_gpio_get(mp_obj_t self, mp_obj_t pin) {
    (void)self;
    return mp_obj_new_bool(userio_gpio_get((unsigned)mp_obj_get_int(pin)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_gpio_get_obj, m_gpio_get);

static const mp_rom_map_elem_t machine_gpio_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_init), MP_ROM_PTR((&m_gpio_init_obj))},
    {MP_ROM_QSTR(MP_QSTR_set_dir), MP_ROM_PTR((&m_gpio_set_dir_obj))},
    {MP_ROM_QSTR(MP_QSTR_set_pull), MP_ROM_PTR((&m_gpio_set_pull_obj))},
    {MP_ROM_QSTR(MP_QSTR_set_function), MP_ROM_PTR((&m_gpio_set_function_obj))},
    {MP_ROM_QSTR(MP_QSTR_put), MP_ROM_PTR((&m_gpio_put_obj))},
    {MP_ROM_QSTR(MP_QSTR_get), MP_ROM_PTR((&m_gpio_get_obj))},
    {MP_ROM_QSTR(MP_QSTR_IN), MP_ROM_INT(SGX_GPIO_IN)},
    {MP_ROM_QSTR(MP_QSTR_OUT), MP_ROM_INT(SGX_GPIO_OUT)},
    {MP_ROM_QSTR(MP_QSTR_PULL_NONE), MP_ROM_INT(SGX_GPIO_PULL_NONE)},
    {MP_ROM_QSTR(MP_QSTR_PULL_UP), MP_ROM_INT(SGX_GPIO_PULL_UP)},
    {MP_ROM_QSTR(MP_QSTR_PULL_DOWN), MP_ROM_INT(SGX_GPIO_PULL_DOWN)},
    {MP_ROM_QSTR(MP_QSTR_FUNC_SIO), MP_ROM_INT(SGX_GPIO_FUNC_SIO)},
    {MP_ROM_QSTR(MP_QSTR_FUNC_PIO2), MP_ROM_INT(SGX_GPIO_FUNC_PIO2)},
    {MP_ROM_QSTR(MP_QSTR_FUNC_NULL), MP_ROM_INT(SGX_GPIO_FUNC_NULL)},
};
static MP_DEFINE_CONST_DICT(machine_gpio_locals, machine_gpio_locals_table);
static MP_DEFINE_CONST_OBJ_TYPE(machine_gpio_type, MP_QSTR_GPIO,
                                MP_TYPE_FLAG_NONE, locals_dict,
                                &machine_gpio_locals);
static machine_namespace_t machine_gpio_obj = {{(&machine_gpio_type)}};

// ---- PIO2（machine.PIO2、2026-11-11、ABI 5.0）----
static mp_obj_t m_pio2_available(mp_obj_t self) {
    (void)self;
    return mp_obj_new_bool((userio_pio2_available() != 0));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_pio2_available_obj, m_pio2_available);
static mp_obj_t m_pio2_available_mask(mp_obj_t self) {
    (void)self;
    return mp_obj_new_int((mp_int_t)userio_pio_available_mask());
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_pio2_available_mask_obj,
                                 m_pio2_available_mask);
static mp_obj_t m_pio2_select(size_t n_args, const mp_obj_t *args) {
    const int n = ((n_args > 1u) ? (int)mp_obj_get_int(args[1]) : -1);
    return mp_obj_new_int(userio_pio_select(n));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_pio2_select_obj, 1, 2,
                                           m_pio2_select);
static mp_obj_t m_pio2_set_gpio_base(mp_obj_t self, mp_obj_t pio_idx,
                                     mp_obj_t base) {
    (void)self;
    return mp_obj_new_int(userio_pio_set_gpio_base(
        (unsigned)mp_obj_get_int(pio_idx), (unsigned)mp_obj_get_int(base)));
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_pio2_set_gpio_base_obj,
                                 m_pio2_set_gpio_base);
static mp_obj_t m_pio2_load(mp_obj_t self, mp_obj_t seq) {
    (void)self;
    size_t n = 0;
    mp_obj_t *items = NULL;
    mp_obj_get_array(seq, (&n), (&items));
    if (((n < 1) || (n > 32)))
        mp_raise_ValueError(
            MP_ERROR_TEXT("a PIO program is 1..32 instructions"));
    uint16_t insns[32];
    for (size_t i = 0; (i < n); (i++)) {
        const mp_int_t v = mp_obj_get_int(items[i]);
        if (((v < 0) || (v > 0xFFFF)))
            mp_raise_ValueError(
                MP_ERROR_TEXT("a PIO instruction must be 16 bits"));
        insns[i] = (uint16_t)v;
    }
    return mp_obj_new_int(userio_pio2_load(insns, (unsigned)n));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_load_obj, m_pio2_load);
static mp_obj_t m_pio2_insn(mp_obj_t self, mp_obj_t index, mp_obj_t insn) {
    (void)self;
    return mp_obj_new_int(userio_pio2_insn((unsigned)mp_obj_get_int(index),
                                           (unsigned)mp_obj_get_int(insn)));
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_pio2_insn_obj, m_pio2_insn);
static mp_obj_t m_pio2_load_staged(mp_obj_t self, mp_obj_t count) {
    (void)self;
    return mp_obj_new_int(
        userio_pio2_load_staged((unsigned)mp_obj_get_int(count)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_load_staged_obj, m_pio2_load_staged);
static mp_obj_t m_pio2_gpio_init(mp_obj_t self, mp_obj_t pin) {
    (void)self;
    return mp_obj_new_int(userio_pio2_gpio_init((unsigned)mp_obj_get_int(pin)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_gpio_init_obj, m_pio2_gpio_init);
static mp_obj_t m_pio2_sm_claim(mp_obj_t self, mp_obj_t sm) {
    (void)self;
    return mp_obj_new_int(userio_pio2_sm_claim((unsigned)mp_obj_get_int(sm)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_sm_claim_obj, m_pio2_sm_claim);
static mp_obj_t m_pio2_sm_unclaim(mp_obj_t self, mp_obj_t sm) {
    (void)self;
    return mp_obj_new_int(userio_pio2_sm_unclaim((unsigned)mp_obj_get_int(sm)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_sm_unclaim_obj, m_pio2_sm_unclaim);
static mp_obj_t m_pio2_sm_config(size_t n_args, const mp_obj_t *args) {
    (void)args[0];
    return mp_obj_new_int(userio_pio2_sm_config(
        (unsigned)mp_obj_get_int(args[1]), (unsigned)mp_obj_get_int(args[2]),
        ((n_args > 3) ? (unsigned)mp_obj_get_int(args[3]) : 1u),
        ((n_args > 4) ? (unsigned)mp_obj_get_int(args[4]) : 0u),
        ((n_args > 5) ? (unsigned)mp_obj_get_int(args[5]) : 31u),
        ((n_args > 6) ? (unsigned)mp_obj_get_int(args[6]) : 0u),
        ((n_args > 7) ? (unsigned)mp_obj_get_int(args[7]) : 0u)));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_pio2_sm_config_obj, 3, 8,
                                           m_pio2_sm_config);
static mp_obj_t m_pio2_sm_pins(size_t n_args, const mp_obj_t *args) {
    (void)args[0];
    const unsigned sm = (unsigned)mp_obj_get_int(args[1]);
    unsigned v[10] = {SGX_PIO2_PIN_MIN,
                      0,
                      SGX_PIO2_PIN_MIN,
                      0,
                      SGX_PIO2_PIN_MIN,
                      SGX_PIO2_PIN_MIN,
                      0,
                      0,
                      0,
                      SGX_PIO2_PIN_MIN};
    for (size_t i = 0; ((i < 10) && ((i + 2) < n_args)); (i++))
        v[i] = (unsigned)mp_obj_get_int(args[(i + 2)]);
    return mp_obj_new_int(userio_pio2_sm_pins(sm, v[0], v[1], v[2], v[3], v[4],
                                              v[5], v[6], v[7], v[8], v[9]));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_pio2_sm_pins_obj, 2, 12,
                                           m_pio2_sm_pins);
static mp_obj_t m_pio2_sm_shift(size_t n_args, const mp_obj_t *args) {
    (void)args[0];
    const unsigned sm = (unsigned)mp_obj_get_int(args[1]);
    unsigned v[6] = {0, 0, 32, 0, 0, 32};
    for (size_t i = 0; ((i < 6) && ((i + 2) < n_args)); (i++))
        v[i] = (unsigned)mp_obj_get_int(args[(i + 2)]);
    return mp_obj_new_int(
        userio_pio2_sm_shift(sm, v[0], v[1], v[2], v[3], v[4], v[5]));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_pio2_sm_shift_obj, 2, 8,
                                           m_pio2_sm_shift);
static mp_obj_t m_pio2_sm_clkdiv(size_t n_args, const mp_obj_t *args) {
    (void)args[0];
    return mp_obj_new_int(userio_pio2_sm_clkdiv(
        (unsigned)mp_obj_get_int(args[1]), (unsigned)mp_obj_get_int(args[2]),
        ((n_args > 3) ? (unsigned)mp_obj_get_int(args[3]) : 0u)));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_pio2_sm_clkdiv_obj, 3, 4,
                                           m_pio2_sm_clkdiv);
static mp_obj_t m_pio2_sm_enable(mp_obj_t self, mp_obj_t sm, mp_obj_t on) {
    (void)self;
    return mp_obj_new_int(userio_pio2_sm_enable((unsigned)mp_obj_get_int(sm),
                                                mp_obj_is_true(on)));
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_pio2_sm_enable_obj, m_pio2_sm_enable);
static mp_obj_t m_pio2_sm_restart(mp_obj_t self, mp_obj_t sm) {
    (void)self;
    userio_pio2_sm_restart((unsigned)mp_obj_get_int(sm));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_sm_restart_obj, m_pio2_sm_restart);
static mp_obj_t m_pio2_sm_clear_fifos(mp_obj_t self, mp_obj_t sm) {
    (void)self;
    userio_pio2_sm_clear_fifos((unsigned)mp_obj_get_int(sm));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_sm_clear_fifos_obj,
                                 m_pio2_sm_clear_fifos);
static mp_obj_t m_pio2_sm_exec(mp_obj_t self, mp_obj_t sm, mp_obj_t insn) {
    (void)self;
    userio_pio2_sm_exec((unsigned)mp_obj_get_int(sm),
                        (unsigned)mp_obj_get_int(insn));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_pio2_sm_exec_obj, m_pio2_sm_exec);
static mp_obj_t m_pio2_sm_put(mp_obj_t self, mp_obj_t sm, mp_obj_t value) {
    (void)self;
    const int r = userio_pio2_sm_put((unsigned)mp_obj_get_int(sm),
                                     (uint32_t)mp_obj_get_int(value));
    return (((r < 0) ? mp_obj_new_int(r) : mp_obj_new_bool((r != 0))));
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_pio2_sm_put_obj, m_pio2_sm_put);
static mp_obj_t m_pio2_sm_get(mp_obj_t self, mp_obj_t sm) {
    (void)self;
    uint32_t v = 0;
    const int r = userio_pio2_sm_get((unsigned)mp_obj_get_int(sm), (&v));
    if ((r == 1))
        return mp_obj_new_int_from_uint(v);
    if ((r == 0))
        return mp_const_none;
    return mp_obj_new_int(r);
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_sm_get_obj, m_pio2_sm_get);
static mp_obj_t m_pio2_sm_tx_level(mp_obj_t self, mp_obj_t sm) {
    (void)self;
    return mp_obj_new_int_from_uint(
        userio_pio2_sm_tx_level((unsigned)mp_obj_get_int(sm)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_sm_tx_level_obj, m_pio2_sm_tx_level);
static mp_obj_t m_pio2_sm_rx_level(mp_obj_t self, mp_obj_t sm) {
    (void)self;
    return mp_obj_new_int_from_uint(
        userio_pio2_sm_rx_level((unsigned)mp_obj_get_int(sm)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_sm_rx_level_obj, m_pio2_sm_rx_level);
static mp_obj_t m_pio2_sm_tx_full(mp_obj_t self, mp_obj_t sm) {
    (void)self;
    return mp_obj_new_bool(
        userio_pio2_sm_tx_full((unsigned)mp_obj_get_int(sm)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_sm_tx_full_obj, m_pio2_sm_tx_full);
static mp_obj_t m_pio2_sm_rx_empty(mp_obj_t self, mp_obj_t sm) {
    (void)self;
    return mp_obj_new_bool(
        userio_pio2_sm_rx_empty((unsigned)mp_obj_get_int(sm)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_sm_rx_empty_obj, m_pio2_sm_rx_empty);
static mp_obj_t m_pio2_sm_set_pins(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    (void)args[0];
    return mp_obj_new_int(userio_pio2_sm_set_pins(
        (unsigned)mp_obj_get_int(args[1]), (unsigned)mp_obj_get_int(args[2]),
        (uint32_t)mp_obj_get_int(args[3]), (unsigned)mp_obj_get_int(args[4])));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_pio2_sm_set_pins_obj, 5, 5,
                                           m_pio2_sm_set_pins);
static mp_obj_t m_pio2_sm_set_pindirs(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    (void)args[0];
    return mp_obj_new_int(userio_pio2_sm_set_pindirs(
        (unsigned)mp_obj_get_int(args[1]), (unsigned)mp_obj_get_int(args[2]),
        (uint32_t)mp_obj_get_int(args[3]), (unsigned)mp_obj_get_int(args[4])));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_pio2_sm_set_pindirs_obj, 5, 5,
                                           m_pio2_sm_set_pindirs);
static mp_obj_t m_pio2_sm_drain_tx(mp_obj_t self, mp_obj_t sm) {
    (void)self;
    userio_pio2_sm_drain_tx((unsigned)mp_obj_get_int(sm));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_sm_drain_tx_obj, m_pio2_sm_drain_tx);
static mp_obj_t m_pio2_irq_flags(mp_obj_t self) {
    (void)self;
    return mp_obj_new_int_from_uint(userio_pio2_irq_flags());
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_pio2_irq_flags_obj, m_pio2_irq_flags);
static mp_obj_t m_pio2_irq_clear(mp_obj_t self, mp_obj_t mask) {
    (void)self;
    userio_pio2_irq_clear((uint32_t)mp_obj_get_int(mask));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_pio2_irq_clear_obj, m_pio2_irq_clear);

static const mp_rom_map_elem_t machine_pio2_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_available), MP_ROM_PTR((&m_pio2_available_obj))},
    {MP_ROM_QSTR(MP_QSTR_available_mask),
     MP_ROM_PTR((&m_pio2_available_mask_obj))},
    {MP_ROM_QSTR(MP_QSTR_select), MP_ROM_PTR((&m_pio2_select_obj))},
    {MP_ROM_QSTR(MP_QSTR_set_gpio_base),
     MP_ROM_PTR((&m_pio2_set_gpio_base_obj))},
    {MP_ROM_QSTR(MP_QSTR_load), MP_ROM_PTR((&m_pio2_load_obj))},
    {MP_ROM_QSTR(MP_QSTR_insn), MP_ROM_PTR((&m_pio2_insn_obj))},
    {MP_ROM_QSTR(MP_QSTR_load_staged), MP_ROM_PTR((&m_pio2_load_staged_obj))},
    {MP_ROM_QSTR(MP_QSTR_gpio_init), MP_ROM_PTR((&m_pio2_gpio_init_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_claim), MP_ROM_PTR((&m_pio2_sm_claim_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_unclaim), MP_ROM_PTR((&m_pio2_sm_unclaim_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_config), MP_ROM_PTR((&m_pio2_sm_config_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_pins), MP_ROM_PTR((&m_pio2_sm_pins_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_shift), MP_ROM_PTR((&m_pio2_sm_shift_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_clkdiv), MP_ROM_PTR((&m_pio2_sm_clkdiv_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_enable), MP_ROM_PTR((&m_pio2_sm_enable_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_restart), MP_ROM_PTR((&m_pio2_sm_restart_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_clear_fifos),
     MP_ROM_PTR((&m_pio2_sm_clear_fifos_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_exec), MP_ROM_PTR((&m_pio2_sm_exec_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_put), MP_ROM_PTR((&m_pio2_sm_put_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_get), MP_ROM_PTR((&m_pio2_sm_get_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_tx_level), MP_ROM_PTR((&m_pio2_sm_tx_level_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_rx_level), MP_ROM_PTR((&m_pio2_sm_rx_level_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_tx_full), MP_ROM_PTR((&m_pio2_sm_tx_full_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_rx_empty), MP_ROM_PTR((&m_pio2_sm_rx_empty_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_set_pins), MP_ROM_PTR((&m_pio2_sm_set_pins_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_set_pindirs),
     MP_ROM_PTR((&m_pio2_sm_set_pindirs_obj))},
    {MP_ROM_QSTR(MP_QSTR_sm_drain_tx), MP_ROM_PTR((&m_pio2_sm_drain_tx_obj))},
    {MP_ROM_QSTR(MP_QSTR_irq_flags), MP_ROM_PTR((&m_pio2_irq_flags_obj))},
    {MP_ROM_QSTR(MP_QSTR_irq_clear), MP_ROM_PTR((&m_pio2_irq_clear_obj))},
    {MP_ROM_QSTR(MP_QSTR_SM_MAX), MP_ROM_INT(SGX_PIO2_SM_MAX)},
    {MP_ROM_QSTR(MP_QSTR_PIN_MIN), MP_ROM_INT(SGX_PIO2_PIN_MIN)},
    {MP_ROM_QSTR(MP_QSTR_PIN_MAX), MP_ROM_INT(SGX_PIO2_PIN_MAX)},
    {MP_ROM_QSTR(MP_QSTR_FIFO_JOIN_NONE), MP_ROM_INT(SGX_PIO_FIFO_JOIN_NONE)},
    {MP_ROM_QSTR(MP_QSTR_FIFO_JOIN_TX), MP_ROM_INT(SGX_PIO_FIFO_JOIN_TX)},
    {MP_ROM_QSTR(MP_QSTR_FIFO_JOIN_RX), MP_ROM_INT(SGX_PIO_FIFO_JOIN_RX)},
    {MP_ROM_QSTR(MP_QSTR_SHIFT_RIGHT), MP_ROM_INT(SGX_PIO_SHIFT_RIGHT)},
    {MP_ROM_QSTR(MP_QSTR_SHIFT_LEFT), MP_ROM_INT(SGX_PIO_SHIFT_LEFT)},
};
static MP_DEFINE_CONST_DICT(machine_pio2_locals, machine_pio2_locals_table);
static MP_DEFINE_CONST_OBJ_TYPE(machine_pio2_type, MP_QSTR_PIO2,
                                MP_TYPE_FLAG_NONE, locals_dict,
                                &machine_pio2_locals);
static machine_namespace_t machine_pio2_obj = {{(&machine_pio2_type)}};

// ---- ADC（machine.ADC、2026-11-11、ABI 5.1/5.2）----
static mp_obj_t m_adc_pins(mp_obj_t self) {
    (void)self;
    uint8_t pins[SGX_ADC_MAX_PINS];
    const unsigned n = adcin_pin_list(pins, SGX_ADC_MAX_PINS);
    mp_obj_t list = mp_obj_new_list(0, NULL);
    for (unsigned i = 0; (i < n); (i++))
        mp_obj_list_append(list, mp_obj_new_int_from_uint(pins[i]));
    return list;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_adc_pins_obj, m_adc_pins);
static mp_obj_t m_adc_can_read(mp_obj_t self, mp_obj_t pin) {
    (void)self;
    return mp_obj_new_bool(adcin_pin_ok((unsigned)mp_obj_get_int(pin)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_adc_can_read_obj, m_adc_can_read);
static mp_obj_t m_adc_read(mp_obj_t self, mp_obj_t pin) {
    (void)self;
    const int r = adcin_read((unsigned)mp_obj_get_int(pin));
    return mp_obj_new_int(
        ((r == -1) ? -SGX_EINVAL : ((r == -2) ? -SGX_EBUSY : r)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_adc_read_obj, m_adc_read);
static int adc_reason(const char *why) {
    if ((!why))
        return 0;
    if ((!strcmp(why, "bad ADC pins")))
        return -SGX_EINVAL;
    if ((!strcmp(why, "no memory")))
        return -SGX_ENOMEM;
    if ((!strcmp(why, "no audio")))
        return -SGX_ENODEV;
    if (((!strcmp(why, "already running")) || strstr(why, "busy")))
        return -SGX_EBUSY;
    return -SGX_EIO;
}
static mp_obj_t m_adc_start(size_t n_args, const mp_obj_t *args) {
    if ((n_args == 2))
        mp_raise_ValueError(
            MP_ERROR_TEXT("ADC.start needs both pins, or neither"));
    const char *why =
        (((n_args <= 1) ? adcin_start()
                        : adcin_start_pins((unsigned)mp_obj_get_int(args[1]),
                                           (unsigned)mp_obj_get_int(args[2]))));
    return mp_obj_new_int(adc_reason(why));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_adc_start_obj, 1, 3, m_adc_start);
static mp_obj_t m_adc_stop(mp_obj_t self) {
    (void)self;
    adcin_stop();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_adc_stop_obj, m_adc_stop);
static mp_obj_t m_adc_active(mp_obj_t self) {
    (void)self;
    return mp_obj_new_bool(adcin_active());
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_adc_active_obj, m_adc_active);
static mp_obj_t m_adc_temperature(mp_obj_t self) {
    (void)self;
    int32_t mc = 0;
    if ((!adcin_temperature_mc((&mc))))
        return mp_const_none;
    return mp_obj_new_float(((mp_float_t)mc / 1000.0f));
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_adc_temperature_obj, m_adc_temperature);
static mp_obj_t m_adc_stats(mp_obj_t self) {
    (void)self;
    adcin_stats_t st;
    memset((&st), 0, sizeof st);
    adcin_stats((&st));
    mp_obj_t d = mp_obj_new_dict(8);
    duint(d, MP_QSTR_frames, st.frames);
    duint(d, MP_QSTR_dropped, st.dropped);
    duint(d, MP_QSTR_underruns, st.underruns);
    duint(d, MP_QSTR_fifo_over, st.fifo_over);
    dint(d, MP_QSTR_peak0, st.peak[0]);
    dint(d, MP_QSTR_peak1, st.peak[1]);
    dint(d, MP_QSTR_dc0, st.dc[0]);
    dint(d, MP_QSTR_dc1, st.dc[1]);
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_1(m_adc_stats_obj, m_adc_stats);

static const mp_rom_map_elem_t machine_adc_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_pins), MP_ROM_PTR((&m_adc_pins_obj))},
    {MP_ROM_QSTR(MP_QSTR_can_read), MP_ROM_PTR((&m_adc_can_read_obj))},
    {MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR((&m_adc_read_obj))},
    {MP_ROM_QSTR(MP_QSTR_start), MP_ROM_PTR((&m_adc_start_obj))},
    {MP_ROM_QSTR(MP_QSTR_stop), MP_ROM_PTR((&m_adc_stop_obj))},
    {MP_ROM_QSTR(MP_QSTR_active), MP_ROM_PTR((&m_adc_active_obj))},
    {MP_ROM_QSTR(MP_QSTR_stats), MP_ROM_PTR((&m_adc_stats_obj))},
    {MP_ROM_QSTR(MP_QSTR_temperature), MP_ROM_PTR((&m_adc_temperature_obj))},
    {MP_ROM_QSTR(MP_QSTR_MAX_PINS), MP_ROM_INT(SGX_ADC_MAX_PINS)},
};
static MP_DEFINE_CONST_DICT(machine_adc_locals, machine_adc_locals_table);
static MP_DEFINE_CONST_OBJ_TYPE(machine_adc_type, MP_QSTR_ADC,
                                MP_TYPE_FLAG_NONE, locals_dict,
                                &machine_adc_locals);
static machine_namespace_t machine_adc_obj = {{(&machine_adc_type)}};

// ---- MCULINK（machine.MCULink、2026-12-20、ABI 5.51）----
static mp_obj_t m_ml_open(size_t n_args, const mp_obj_t *pos_args,
                          mp_map_t *kw_args) {
    (void)n_args;
    (void)pos_args;
    enum {
        ARG_transport, ARG_tx_unit, ARG_rx_unit, ARG_spi_mode, ARG_iface,
        ARG_word_bits, ARG_clock_hz, ARG_tx_data_pin, ARG_tx_sck_pin,
        ARG_tx_cs_pin, ARG_rx_data_pin, ARG_rx_sck_pin, ARG_rx_cs_pin,
        ARG_rx_ready_pin, ARG_tx_ready_pin, ARG_max_payload, ARG_flags,
        ARG_peer_handle
    };
    static const mp_arg_t allowed_args[] = {
        {MP_QSTR_transport, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = SGX_ML_TRANSPORT_LOOPBACK}},
        {MP_QSTR_tx_unit, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 0}},
        {MP_QSTR_rx_unit, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 1}},
        {MP_QSTR_spi_mode, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 0}},
        {MP_QSTR_iface, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = SGX_ML_IF_SPI_X1}},
        {MP_QSTR_word_bits, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 8}},
        {MP_QSTR_clock_hz, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 1000000}},
        {MP_QSTR_tx_data_pin, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1}},
        {MP_QSTR_tx_sck_pin, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1}},
        {MP_QSTR_tx_cs_pin, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1}},
        {MP_QSTR_rx_data_pin, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1}},
        {MP_QSTR_rx_sck_pin, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1}},
        {MP_QSTR_rx_cs_pin, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1}},
        {MP_QSTR_rx_ready_pin, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1}},
        {MP_QSTR_tx_ready_pin, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1}},
        {MP_QSTR_max_payload, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 512}},
        {MP_QSTR_flags, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 0}},
        {MP_QSTR_peer_handle, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1}},
    };
    mp_arg_val_t vals[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all(0, NULL, kw_args, MP_ARRAY_SIZE(allowed_args),
                     allowed_args, vals);
    sgx_mculink_cfg_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.transport = (uint8_t)vals[ARG_transport].u_int;
    cfg.tx_unit = (uint8_t)vals[ARG_tx_unit].u_int;
    cfg.rx_unit = (uint8_t)vals[ARG_rx_unit].u_int;
    cfg.spi_mode = (uint8_t)vals[ARG_spi_mode].u_int;
    cfg.iface = (uint16_t)vals[ARG_iface].u_int;
    cfg.word_bits = (uint16_t)vals[ARG_word_bits].u_int;
    cfg.clock_hz = (uint32_t)vals[ARG_clock_hz].u_int;
    cfg.tx_data_pin = (int8_t)vals[ARG_tx_data_pin].u_int;
    cfg.tx_sck_pin = (int8_t)vals[ARG_tx_sck_pin].u_int;
    cfg.tx_cs_pin = (int8_t)vals[ARG_tx_cs_pin].u_int;
    cfg.rx_data_pin = (int8_t)vals[ARG_rx_data_pin].u_int;
    cfg.rx_sck_pin = (int8_t)vals[ARG_rx_sck_pin].u_int;
    cfg.rx_cs_pin = (int8_t)vals[ARG_rx_cs_pin].u_int;
    cfg.rx_ready_pin = (int8_t)vals[ARG_rx_ready_pin].u_int;
    cfg.tx_ready_pin = (int8_t)vals[ARG_tx_ready_pin].u_int;
    cfg.max_payload = (uint16_t)vals[ARG_max_payload].u_int;
    cfg.flags = (uint16_t)vals[ARG_flags].u_int;
    cfg.peer_handle = (int8_t)vals[ARG_peer_handle].u_int;
    return mp_obj_new_int(userio_mculink_open(&cfg));
}
static MP_DEFINE_CONST_FUN_OBJ_KW(m_ml_open_obj, 1, m_ml_open);
static mp_obj_t m_ml_close(mp_obj_t self, mp_obj_t h) {
    (void)self;
    return mp_obj_new_int(userio_mculink_close((int)mp_obj_get_int(h)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_ml_close_obj, m_ml_close);
static mp_obj_t m_ml_poll(mp_obj_t self, mp_obj_t h) {
    (void)self;
    return mp_obj_new_int(userio_mculink_poll((int)mp_obj_get_int(h)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_ml_poll_obj, m_ml_poll);
static mp_obj_t m_ml_send(mp_obj_t self, mp_obj_t h, mp_obj_t data) {
    (void)self;
    mp_buffer_info_t bi;
    mp_get_buffer_raise(data, &bi, MP_BUFFER_READ);
    return mp_obj_new_int(
        userio_mculink_send((int)mp_obj_get_int(h), bi.buf, (uint32_t)bi.len));
}
static MP_DEFINE_CONST_FUN_OBJ_3(m_ml_send_obj, m_ml_send);
static mp_obj_t m_ml_recv(size_t n_args, const mp_obj_t *args) {
    (void)args[0];
    const int h = (int)mp_obj_get_int(args[1]);
    mp_int_t max = (n_args >= 3) ? mp_obj_get_int(args[2]) : 1024;
    if (max <= 0)
        return mp_const_none;
    if (max > 1024)
        max = 1024;
    uint8_t buf[1024];
    const int r = userio_mculink_recv(h, buf, (uint32_t)max);
    if (r < 0)
        return mp_obj_new_int(r);
    if (r == 0)
        return mp_const_none;
    return mp_obj_new_bytes(buf, (size_t)r);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(m_ml_recv_obj, 2, 3, m_ml_recv);
static mp_obj_t m_ml_state(mp_obj_t self, mp_obj_t h) {
    (void)self;
    return mp_obj_new_int(userio_mculink_state((int)mp_obj_get_int(h)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_ml_state_obj, m_ml_state);
static mp_obj_t m_ml_mtu(mp_obj_t self, mp_obj_t h) {
    (void)self;
    return mp_obj_new_int(userio_mculink_mtu((int)mp_obj_get_int(h)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_ml_mtu_obj, m_ml_mtu);
static mp_obj_t m_ml_tx_space(mp_obj_t self, mp_obj_t h) {
    (void)self;
    return mp_obj_new_int(userio_mculink_tx_space((int)mp_obj_get_int(h)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_ml_tx_space_obj, m_ml_tx_space);
static mp_obj_t m_ml_stats(mp_obj_t self, mp_obj_t h) {
    (void)self;
    sgx_mculink_stats_t st;
    if (userio_mculink_stats((int)mp_obj_get_int(h), &st) != 0)
        return mp_const_none;
    mp_obj_t d = mp_obj_new_dict(12);
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_tx_bytes), mp_obj_new_int_from_uint(st.tx_bytes));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_rx_bytes), mp_obj_new_int_from_uint(st.rx_bytes));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_tx_frames), mp_obj_new_int_from_uint(st.tx_frames));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_rx_frames), mp_obj_new_int_from_uint(st.rx_frames));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_tx_data_frames), mp_obj_new_int_from_uint(st.tx_data_frames));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_rx_data_frames), mp_obj_new_int_from_uint(st.rx_data_frames));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_rx_crc_errors), mp_obj_new_int_from_uint(st.rx_crc_errors));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_rx_format_errors), mp_obj_new_int_from_uint(st.rx_format_errors));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_rx_overflow_errors), mp_obj_new_int_from_uint(st.rx_overflow_errors));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_rx_data_dropped), mp_obj_new_int_from_uint(st.rx_data_dropped));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_flow_stalls), mp_obj_new_int_from_uint(st.flow_stalls));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_peer_timeouts), mp_obj_new_int_from_uint(st.peer_timeouts));
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_2(m_ml_stats_obj, m_ml_stats);

static const mp_rom_map_elem_t machine_mculink_locals_table[] = {
    {MP_ROM_QSTR(MP_QSTR_open), MP_ROM_PTR((&m_ml_open_obj))},
    {MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR((&m_ml_close_obj))},
    {MP_ROM_QSTR(MP_QSTR_poll), MP_ROM_PTR((&m_ml_poll_obj))},
    {MP_ROM_QSTR(MP_QSTR_send), MP_ROM_PTR((&m_ml_send_obj))},
    {MP_ROM_QSTR(MP_QSTR_recv), MP_ROM_PTR((&m_ml_recv_obj))},
    {MP_ROM_QSTR(MP_QSTR_state), MP_ROM_PTR((&m_ml_state_obj))},
    {MP_ROM_QSTR(MP_QSTR_mtu), MP_ROM_PTR((&m_ml_mtu_obj))},
    {MP_ROM_QSTR(MP_QSTR_tx_space), MP_ROM_PTR((&m_ml_tx_space_obj))},
    {MP_ROM_QSTR(MP_QSTR_stats), MP_ROM_PTR((&m_ml_stats_obj))},
    {MP_ROM_QSTR(MP_QSTR_LOOPBACK), MP_ROM_INT(SGX_ML_TRANSPORT_LOOPBACK)},
    {MP_ROM_QSTR(MP_QSTR_RP2_PIO), MP_ROM_INT(SGX_ML_TRANSPORT_RP2_PIO)},
    {MP_ROM_QSTR(MP_QSTR_RP2_SPI), MP_ROM_INT(SGX_ML_TRANSPORT_RP2_SPI)},
    {MP_ROM_QSTR(MP_QSTR_IF_SPI_X1), MP_ROM_INT(SGX_ML_IF_SPI_X1)},
    {MP_ROM_QSTR(MP_QSTR_IF_SPI_X2), MP_ROM_INT(SGX_ML_IF_SPI_X2)},
    {MP_ROM_QSTR(MP_QSTR_IF_SPI_X4), MP_ROM_INT(SGX_ML_IF_SPI_X4)},
    {MP_ROM_QSTR(MP_QSTR_IF_SPI_X8), MP_ROM_INT(SGX_ML_IF_SPI_X8)},
    {MP_ROM_QSTR(MP_QSTR_IF_SPI_X16), MP_ROM_INT(SGX_ML_IF_SPI_X16)},
    {MP_ROM_QSTR(MP_QSTR_IF_DVP8), MP_ROM_INT(SGX_ML_IF_DVP8)},
    {MP_ROM_QSTR(MP_QSTR_F_TX_REVERSE), MP_ROM_INT(SGX_ML_F_TX_REVERSE)},
    {MP_ROM_QSTR(MP_QSTR_F_RX_REVERSE), MP_ROM_INT(SGX_ML_F_RX_REVERSE)},
    {MP_ROM_QSTR(MP_QSTR_F_TX_ONLY), MP_ROM_INT(SGX_ML_F_TX_ONLY)},
    {MP_ROM_QSTR(MP_QSTR_F_RX_ONLY), MP_ROM_INT(SGX_ML_F_RX_ONLY)},
    {MP_ROM_QSTR(MP_QSTR_STOPPED), MP_ROM_INT(SGX_ML_STATE_STOPPED)},
    {MP_ROM_QSTR(MP_QSTR_HANDSHAKE), MP_ROM_INT(SGX_ML_STATE_HANDSHAKE)},
    {MP_ROM_QSTR(MP_QSTR_UP), MP_ROM_INT(SGX_ML_STATE_UP)},
};
static MP_DEFINE_CONST_DICT(machine_mculink_locals,
                            machine_mculink_locals_table);
static MP_DEFINE_CONST_OBJ_TYPE(machine_mculink_type, MP_QSTR_MCULink,
                                MP_TYPE_FLAG_NONE, locals_dict,
                                &machine_mculink_locals);
static machine_namespace_t machine_mculink_obj = {{(&machine_mculink_type)}};

extern const mp_obj_fun_builtin_var_t machine_gfx_obj; // modmachine_gfx.c
extern const mp_obj_type_t machine_shm_type, machine_mq_type, machine_sem_type,
    machine_mutex_type;                       // modipc.c（ABI 5.42 と同じ IPC）
extern const mp_obj_base_t machine_ipc_obj; // modipc.c
static const mp_rom_map_elem_t machine_module_globals_table[] = {
    {MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_machine)},
    {MP_ROM_QSTR(MP_QSTR_Music), MP_ROM_PTR((&machine_music_obj))},
    {MP_ROM_QSTR(MP_QSTR_Archive), MP_ROM_PTR((&machine_archive_obj))},
    {MP_ROM_QSTR(MP_QSTR_MIDI), MP_ROM_PTR((&machine_midi_obj))},
    {MP_ROM_QSTR(MP_QSTR_GPIO), MP_ROM_PTR((&machine_gpio_obj))},
    {MP_ROM_QSTR(MP_QSTR_PIO2), MP_ROM_PTR((&machine_pio2_obj))},
    {MP_ROM_QSTR(MP_QSTR_ADC), MP_ROM_PTR((&machine_adc_obj))},
    {MP_ROM_QSTR(MP_QSTR_MCULink), MP_ROM_PTR((&machine_mculink_obj))},
    {MP_ROM_QSTR(MP_QSTR_IPC), MP_ROM_PTR((&machine_ipc_obj))},
    {MP_ROM_QSTR(MP_QSTR_SharedMemory), MP_ROM_PTR((&machine_shm_type))},
    {MP_ROM_QSTR(MP_QSTR_MessageQueue), MP_ROM_PTR((&machine_mq_type))},
    {MP_ROM_QSTR(MP_QSTR_Semaphore), MP_ROM_PTR((&machine_sem_type))},
    {MP_ROM_QSTR(MP_QSTR_Mutex), MP_ROM_PTR((&machine_mutex_type))},
    {MP_ROM_QSTR(MP_QSTR_set_mode), MP_ROM_PTR((&m_set_mode_obj))},
    {MP_ROM_QSTR(MP_QSTR_mode), MP_ROM_PTR((&m_mode_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_visible), MP_ROM_PTR((&m_fb_visible_obj))},
    {MP_ROM_QSTR(MP_QSTR_set_fb_visible), MP_ROM_PTR((&m_set_fb_visible_obj))},
    {MP_ROM_QSTR(MP_QSTR_text_visible), MP_ROM_PTR((&m_text_visible_obj))},
    {MP_ROM_QSTR(MP_QSTR_set_text_visible),
     MP_ROM_PTR((&m_set_text_visible_obj))},
    {MP_ROM_QSTR(MP_QSTR_lowres_small), MP_ROM_PTR((&m_lowres_small_obj))},
    {MP_ROM_QSTR(MP_QSTR_set_lowres_small),
     MP_ROM_PTR((&m_set_lowres_small_obj))},
    {MP_ROM_QSTR(MP_QSTR_lowres_planes), MP_ROM_PTR((&m_lowres_planes_obj))},
    {MP_ROM_QSTR(MP_QSTR_set_lowres_planes),
     MP_ROM_PTR((&m_set_lowres_planes_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_width), MP_ROM_PTR((&m_fb_width_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_height), MP_ROM_PTR((&m_fb_height_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_bits), MP_ROM_PTR((&m_fb_bits_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_bytes), MP_ROM_PTR((&m_fb_bytes_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_clear), MP_ROM_PTR((&m_fb_clear_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_pset), MP_ROM_PTR((&m_fb_pset_obj))},
    {MP_ROM_QSTR(MP_QSTR__gfx),
     MP_ROM_PTR((
         &machine_gfx_obj))}, // FB のプリミティブ描画（modmachine_gfx.c、2026-11-13）
    {MP_ROM_QSTR(MP_QSTR_fb_pget), MP_ROM_PTR((&m_fb_pget_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_line), MP_ROM_PTR((&m_fb_line_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_rect), MP_ROM_PTR((&m_fb_rect_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_fill_rect), MP_ROM_PTR((&m_fb_fill_rect_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_triangle), MP_ROM_PTR((&m_fb_triangle_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_fill_triangle),
     MP_ROM_PTR((&m_fb_fill_triangle_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_blit), MP_ROM_PTR((&m_fb_blit_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_get_block), MP_ROM_PTR((&m_fb_get_block_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_put_block), MP_ROM_PTR((&m_fb_put_block_obj))},
    {MP_ROM_QSTR(MP_QSTR_pages), MP_ROM_PTR((&m_pages_obj))},
    {MP_ROM_QSTR(MP_QSTR_display_page), MP_ROM_PTR((&m_display_page_obj))},
    {MP_ROM_QSTR(MP_QSTR_write_page), MP_ROM_PTR((&m_write_page_obj))},
    {MP_ROM_QSTR(MP_QSTR_clock_set), MP_ROM_PTR((&m_clock_set_obj))},
    {MP_ROM_QSTR(MP_QSTR_fb_palette), MP_ROM_PTR((&m_fb_palette_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_ready), MP_ROM_PTR((&m_lr_ready_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_width), MP_ROM_PTR((&m_lr_width_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_height), MP_ROM_PTR((&m_lr_height_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_tiles), MP_ROM_PTR((&m_lr_tiles_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_palettes), MP_ROM_PTR((&m_lr_palettes_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_planes), MP_ROM_PTR((&m_lr_planes_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_palette), MP_ROM_PTR((&m_lr_palette_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_pattern), MP_ROM_PTR((&m_lr_pattern_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_map), MP_ROM_PTR((&m_lr_map_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_map_get), MP_ROM_PTR((&m_lr_map_get_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_fill_map), MP_ROM_PTR((&m_lr_fill_map_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_scroll), MP_ROM_PTR((&m_lr_scroll_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_bg_visible), MP_ROM_PTR((&m_lr_bg_visible_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_obj_visible), MP_ROM_PTR((&m_lr_obj_visible_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_obj), MP_ROM_PTR((&m_lr_obj_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_obj_move), MP_ROM_PTR((&m_lr_obj_move_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_obj_hide), MP_ROM_PTR((&m_lr_obj_hide_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_obj_get), MP_ROM_PTR((&m_lr_obj_get_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_clear), MP_ROM_PTR((&m_lr_clear_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_raster_clear),
     MP_ROM_PTR((&m_lr_raster_clear_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_backdrop), MP_ROM_PTR((&m_lr_backdrop_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_raster), MP_ROM_PTR((&m_lr_raster_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_raster_wave), MP_ROM_PTR((&m_lr_raster_wave_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_m7_active), MP_ROM_PTR((&m_lr_m7_active_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_m7_affine), MP_ROM_PTR((&m_lr_m7_affine_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_m7_set), MP_ROM_PTR((&m_lr_m7_set_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_m7_line), MP_ROM_PTR((&m_lr_m7_line_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_m7_clear), MP_ROM_PTR((&m_lr_m7_clear_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_m7_begin), MP_ROM_PTR((&m_lr_m7_begin_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_m7_commit), MP_ROM_PTR((&m_lr_m7_commit_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_m7_over), MP_ROM_PTR((&m_lr_m7_over_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_m7_set_over), MP_ROM_PTR((&m_lr_m7_set_over_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_m7_plane), MP_ROM_PTR((&m_lr_m7_plane_obj))},
    {MP_ROM_QSTR(MP_QSTR_lr_m7_set_plane), MP_ROM_PTR((&m_lr_m7_set_plane_obj))},
    {MP_ROM_QSTR(MP_QSTR_LR_M7_WRAP), MP_ROM_INT(0)},
    {MP_ROM_QSTR(MP_QSTR_LR_M7_TRANSPARENT), MP_ROM_INT(1)},
    {MP_ROM_QSTR(MP_QSTR_bm_ready), MP_ROM_PTR((&m_bm_ready_obj))},
    {MP_ROM_QSTR(MP_QSTR_bm_width), MP_ROM_PTR((&m_bm_width_obj))},
    {MP_ROM_QSTR(MP_QSTR_bm_height), MP_ROM_PTR((&m_bm_height_obj))},
    {MP_ROM_QSTR(MP_QSTR_bm_clear), MP_ROM_PTR((&m_bm_clear_obj))},
    {MP_ROM_QSTR(MP_QSTR_bm_pset), MP_ROM_PTR((&m_bm_pset_obj))},
    {MP_ROM_QSTR(MP_QSTR_bm_pget), MP_ROM_PTR((&m_bm_pget_obj))},
    {MP_ROM_QSTR(MP_QSTR_bm_line), MP_ROM_PTR((&m_bm_line_obj))},
    {MP_ROM_QSTR(MP_QSTR_bm_rect), MP_ROM_PTR((&m_bm_rect_obj))},
    {MP_ROM_QSTR(MP_QSTR_bm_fill_rect), MP_ROM_PTR((&m_bm_fill_rect_obj))},
    {MP_ROM_QSTR(MP_QSTR_bm_palette), MP_ROM_PTR((&m_bm_palette_obj))},
    {MP_ROM_QSTR(MP_QSTR_bm_write), MP_ROM_PTR((&m_bm_write_obj))},
    {MP_ROM_QSTR(MP_QSTR_bm_read), MP_ROM_PTR((&m_bm_read_obj))},
    {MP_ROM_QSTR(MP_QSTR_vsync), MP_ROM_PTR((&m_vsync_obj))},
    {MP_ROM_QSTR(MP_QSTR_rgb), MP_ROM_PTR((&m_rgb_obj))},
    {MP_ROM_QSTR(MP_QSTR_text_clear), MP_ROM_PTR((&m_text_clear_obj))},
    {MP_ROM_QSTR(MP_QSTR_text_put), MP_ROM_PTR((&m_text_put_obj))},
    {MP_ROM_QSTR(MP_QSTR_text_attr), MP_ROM_PTR((&m_text_attr_obj))},
    {MP_ROM_QSTR(MP_QSTR_set_text_attr), MP_ROM_PTR((&m_set_text_attr_obj))},
    {MP_ROM_QSTR(MP_QSTR_text_rows), MP_ROM_PTR((&m_text_rows_obj))},
    {MP_ROM_QSTR(MP_QSTR_text_cols), MP_ROM_PTR((&m_text_cols_obj))},
    {MP_ROM_QSTR(MP_QSTR_text_get), MP_ROM_PTR((&m_text_get_obj))},
    {MP_ROM_QSTR(MP_QSTR_text_attr_at), MP_ROM_PTR((&m_text_attr_at_obj))},
    {MP_ROM_QSTR(MP_QSTR_tattr), MP_ROM_PTR((&m_tattr_obj))},
    {MP_ROM_QSTR(MP_QSTR_video_info), MP_ROM_PTR((&m_video_info_obj))},
    {MP_ROM_QSTR(MP_QSTR_core_stat), MP_ROM_PTR((&m_core_stat_obj))},
    {MP_ROM_QSTR(MP_QSTR_core_id), MP_ROM_PTR((&m_core_id_obj))},
    {MP_ROM_QSTR(MP_QSTR_tasks), MP_ROM_PTR((&m_tasks_obj))},
    {MP_ROM_QSTR(MP_QSTR_sys_info), MP_ROM_PTR((&m_sys_info_obj))},
    {MP_ROM_QSTR(MP_QSTR_heap_reserve), MP_ROM_PTR((&m_heap_reserve_obj))},
    {MP_ROM_QSTR(MP_QSTR_heap_info), MP_ROM_PTR((&m_heap_info_obj))},
    {MP_ROM_QSTR(MP_QSTR_mouse), MP_ROM_PTR((&m_mouse_obj))},
    {MP_ROM_QSTR(MP_QSTR_tablet), MP_ROM_PTR((&m_tablet_obj))},
    {MP_ROM_QSTR(MP_QSTR_pad), MP_ROM_PTR((&m_pad_obj))},
    {MP_ROM_QSTR(MP_QSTR_pad_bits), MP_ROM_PTR((&m_pad_bits_obj))},
    {MP_ROM_QSTR(MP_QSTR_storage), MP_ROM_PTR((&m_storage_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_play), MP_ROM_PTR((&m_snd_play_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_channels), MP_ROM_PTR((&m_snd_channels_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_note_on), MP_ROM_PTR((&m_snd_note_on_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_note_off), MP_ROM_PTR((&m_snd_note_off_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_volume), MP_ROM_PTR((&m_snd_volume_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_expression), MP_ROM_PTR((&m_snd_expression_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_pan), MP_ROM_PTR((&m_snd_pan_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_adsr), MP_ROM_PTR((&m_snd_adsr_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_wave), MP_ROM_PTR((&m_snd_wave_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_program), MP_ROM_PTR((&m_snd_program_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_bend), MP_ROM_PTR((&m_snd_bend_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_freq), MP_ROM_PTR((&m_snd_freq_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_all_off), MP_ROM_PTR((&m_snd_all_off_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_master), MP_ROM_PTR((&m_snd_master_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_mode), MP_ROM_PTR((&m_snd_mode_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_set_mode), MP_ROM_PTR((&m_snd_set_mode_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_level), MP_ROM_PTR((&m_snd_level_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_phase), MP_ROM_PTR((&m_snd_phase_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_pcm), MP_ROM_PTR((&m_snd_pcm_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_position), MP_ROM_PTR((&m_snd_position_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_tempo), MP_ROM_PTR((&m_snd_tempo_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_sfx), MP_ROM_PTR((&m_snd_sfx_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_sfx_stop), MP_ROM_PTR((&m_snd_sfx_stop_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_sfx_playing),
     MP_ROM_PTR((&m_snd_sfx_playing_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_reserve), MP_ROM_PTR((&m_snd_reserve_obj))},
    {MP_ROM_QSTR(MP_QSTR_SND_WAVE_SINE), MP_ROM_INT(AUDIO_WAVE_SINE)},
    {MP_ROM_QSTR(MP_QSTR_SND_WAVE_TRIANGLE), MP_ROM_INT(AUDIO_WAVE_TRIANGLE)},
    {MP_ROM_QSTR(MP_QSTR_SND_WAVE_SAW), MP_ROM_INT(AUDIO_WAVE_SAW)},
    {MP_ROM_QSTR(MP_QSTR_SND_WAVE_SQUARE), MP_ROM_INT(AUDIO_WAVE_SQUARE)},
    {MP_ROM_QSTR(MP_QSTR_SND_WAVE_PULSE25), MP_ROM_INT(AUDIO_WAVE_PULSE25)},
    {MP_ROM_QSTR(MP_QSTR_SND_WAVE_ORGAN), MP_ROM_INT(AUDIO_WAVE_ORGAN)},
    {MP_ROM_QSTR(MP_QSTR_SND_WAVE_NOISE), MP_ROM_INT(AUDIO_WAVE_NOISE)},
    {MP_ROM_QSTR(MP_QSTR_SND_MODE_WT), MP_ROM_INT(SND_MODE_WT)},
    {MP_ROM_QSTR(MP_QSTR_SND_MODE_PCM), MP_ROM_INT(SND_MODE_PCM)},
    {MP_ROM_QSTR(MP_QSTR_SND_MODE_STREAM), MP_ROM_INT(SND_MODE_STREAM)},
    {MP_ROM_QSTR(MP_QSTR_SND_MODE_NOISE), MP_ROM_INT(SND_MODE_NOISE)},
    {MP_ROM_QSTR(MP_QSTR_snd_stop), MP_ROM_PTR((&m_snd_stop_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_pause), MP_ROM_PTR((&m_snd_pause_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_resume), MP_ROM_PTR((&m_snd_resume_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_playing), MP_ROM_PTR((&m_snd_playing_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_paused), MP_ROM_PTR((&m_snd_paused_obj))},
    {MP_ROM_QSTR(MP_QSTR_snd_length), MP_ROM_PTR((&m_snd_length_obj))},
    {MP_ROM_QSTR(MP_QSTR_delay), MP_ROM_PTR((&machine_delay_obj))},
    {MP_ROM_QSTR(MP_QSTR_sleep_ms), MP_ROM_PTR((&machine_sleep_ms_obj))},
    {MP_ROM_QSTR(MP_QSTR_sleep_us), MP_ROM_PTR((&machine_sleep_us_obj))},
    {MP_ROM_QSTR(MP_QSTR_ticks_ms), MP_ROM_PTR((&machine_ticks_ms_obj))},
    {MP_ROM_QSTR(MP_QSTR_ticks_us), MP_ROM_PTR((&machine_ticks_us_obj))},
    {MP_ROM_QSTR(MP_QSTR_key), MP_ROM_PTR((&machine_key_obj))},
    {MP_ROM_QSTR(MP_QSTR_key_down), MP_ROM_PTR((&machine_key_down_obj))},
    {MP_ROM_QSTR(MP_QSTR_clear_keys), MP_ROM_PTR((&machine_clear_keys_obj))},
    {MP_ROM_QSTR(MP_QSTR_keyboard), MP_ROM_PTR((&machine_keyboard_obj))},
    {MP_ROM_QSTR(MP_QSTR_locate), MP_ROM_PTR((&machine_locate_obj))},
    {MP_ROM_QSTR(MP_QSTR_cursor), MP_ROM_PTR((&machine_cursor_obj))},
    {MP_ROM_QSTR(MP_QSTR_key_wait), MP_ROM_PTR((&machine_key_wait_obj))},
    {MP_ROM_QSTR(MP_QSTR_key_wait_line),
     MP_ROM_PTR((&machine_key_wait_line_obj))},
    {MP_ROM_QSTR(MP_QSTR_key_echo), MP_ROM_PTR((&machine_key_echo_obj))},
    {MP_ROM_QSTR(MP_QSTR_text_write), MP_ROM_PTR((&machine_text_write_obj))},
    {MP_ROM_QSTR(MP_QSTR_text_puts), MP_ROM_PTR((&machine_text_puts_obj))},
    {MP_ROM_QSTR(MP_QSTR_text_clear_term),
     MP_ROM_PTR((&machine_text_clear_term_obj))},
    {MP_ROM_QSTR(MP_QSTR_cols), MP_ROM_PTR((&machine_cols_obj))},
    {MP_ROM_QSTR(MP_QSTR_rows), MP_ROM_PTR((&machine_rows_obj))},
    {MP_ROM_QSTR(MP_QSTR_TEXT_FG_TRANSPARENT), MP_ROM_INT(TATTR_FG_TRANS)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_BG_TRANSPARENT), MP_ROM_INT(TATTR_BG_TRANS)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_REVERSE), MP_ROM_INT(TATTR_REVERSE)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_BLINK), MP_ROM_INT(TATTR_BLINK)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_UNDER), MP_ROM_INT(TATTR_UNDER)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_STRIKE), MP_ROM_INT(TATTR_STRIKE)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_BOLD), MP_ROM_INT(TATTR_BOLD)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_ROT90), MP_ROM_INT(TATTR_ROT90)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_ROT180), MP_ROM_INT(TATTR_ROT180)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_ROT270), MP_ROM_INT(TATTR_ROT270)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_DW), MP_ROM_INT(TATTR_DW)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_DH), MP_ROM_INT(TATTR_DH)},
    {MP_ROM_QSTR(MP_QSTR_TEXT_CLEAR), MP_ROM_INT(TATTR_CLEAR)},
    {MP_ROM_QSTR(MP_QSTR_PAD_X), MP_ROM_INT(1)},
    {MP_ROM_QSTR(MP_QSTR_PAD_A), MP_ROM_INT(2)},
    {MP_ROM_QSTR(MP_QSTR_PAD_B), MP_ROM_INT(3)},
    {MP_ROM_QSTR(MP_QSTR_PAD_Y), MP_ROM_INT(4)},
    {MP_ROM_QSTR(MP_QSTR_PAD_LB), MP_ROM_INT(5)},
    {MP_ROM_QSTR(MP_QSTR_PAD_RB), MP_ROM_INT(6)},
    {MP_ROM_QSTR(MP_QSTR_PAD_LT), MP_ROM_INT(7)},
    {MP_ROM_QSTR(MP_QSTR_PAD_RT), MP_ROM_INT(8)},
    {MP_ROM_QSTR(MP_QSTR_PAD_BACK), MP_ROM_INT(9)},
    {MP_ROM_QSTR(MP_QSTR_PAD_START), MP_ROM_INT(10)},
    {MP_ROM_QSTR(MP_QSTR_PAD_LS), MP_ROM_INT(11)},
    {MP_ROM_QSTR(MP_QSTR_PAD_RS), MP_ROM_INT(12)},
    {MP_ROM_QSTR(MP_QSTR_PAD_UP), MP_ROM_INT(29)},
    {MP_ROM_QSTR(MP_QSTR_PAD_DOWN), MP_ROM_INT(30)},
    {MP_ROM_QSTR(MP_QSTR_PAD_LEFT), MP_ROM_INT(31)},
    {MP_ROM_QSTR(MP_QSTR_PAD_RIGHT), MP_ROM_INT(32)},
};
static MP_DEFINE_CONST_DICT(machine_module_globals,
                            machine_module_globals_table);

const mp_obj_module_t mp_module_machine = {
    .base = {(&mp_type_module)},
    .globals = (mp_obj_dict_t *)(&machine_module_globals),
};

MP_REGISTER_MODULE(MP_QSTR_machine, mp_module_machine);
