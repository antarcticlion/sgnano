// Ruby の Sound クラス（mruby 版、2026-10-18、SPEC_sound.md）。下回りは発音マネージャ（src/audio/sndmgr.h、core0）と
// シーケンサー（src/audio/sndseq.h、core1 のタスク）。初めて Sound を使ったときに音を開き（消音を解く）、Ruby の終わりに rbrun.c が閉じる。
//
//   ポートの直接の操作（ch = 0..Sound.channels-1、値は MIDI の 0..127）
//     Sound.note_on(ch, note, vel = 100) / note_off(ch) / volume(ch, v) / expression(ch, v) / pan(ch, v) / adsr(ch, a, d, s, r)
//     Sound.wave(ch, Sound::SQUARE など) / program(ch, gm) / bend(ch, -8192..8191, range = 2) / freq(ch, hz) / all_off / master(v)
//     Sound.mode(ch) / set_mode(ch, Sound::WT | STREAM | NOISE_MODE | PCM) / level(ch) / phase(ch)
//     Sound.pcm(ch, data)（PCM の標本。符号付き 8 ビットを 32 個まで、ループする。2026-10-30）
//     Sound::NOISE は RNG から作るノイズの波形、NOISE_MODE は 4ch 目のドラム用モード（2026-10-29）
//   シーケンサー（SMF 0・1、SGT v1・v2）
//     Sound.play(data_or_path, loop = false) / stop / pause / resume / playing? / paused? / position / length（ms） / tempo(percent)
//     Sound.sfx(data_or_path, ch) / sfx_stop(ch) / sfx_playing?(ch) / reserve(ch, true|false)（効果音は SMF のみ）
#include "audio/sndmgr.h"
#include "audio/sndseq.h"
#include "audio/audio.h"
#include "audio/music/music.h"
#include "midi/midi.h"
#include "rbfh.h"
#include <mruby.h>
#include <mruby/string.h>
#include <mruby/class.h>
#include <mruby/variable.h>
#include <string.h>

static void ensure_open(void) {
    if ((!snd_is_open()))
        snd_open();
}

static unsigned chan_arg(mrb_state *mrb, mrb_int ch) {
    if (((ch < 0) || ((mrb_int)snd_port_count() <= ch)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "no such sound channel %i (0..%i)",
                   ch, ((mrb_int)snd_port_count() - 1));
    return (unsigned)ch;
}
static unsigned midi_arg(mrb_state *mrb, mrb_int v, const char *what) {
    if (((v < 0) || (v > 127)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "%s %i is out of range (0..127)",
                   what, v);
    return (unsigned)v;
}
static void ok_or_raise(mrb_state *mrb, bool ok) {
    if ((!ok))
        mrb_raise(mrb, E_RUNTIME_ERROR,
                  "the sound manager is busy (command queue full)");
}

// ---- ポート ----
static mrb_value s_channels(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value((mrb_int)snd_port_count());
}
static mrb_value s_note_on(mrb_state *mrb, mrb_value self) {
    mrb_int ch, note, vel = 100;
    mrb_get_args(mrb, "ii|i", (&ch), (&note), (&vel));
    ensure_open();
    ok_or_raise(mrb, snd_note_on(chan_arg(mrb, ch), midi_arg(mrb, note, "note"),
                                 midi_arg(mrb, vel, "velocity")));
    return mrb_nil_value();
}
static mrb_value s_note_off(mrb_state *mrb, mrb_value self) {
    mrb_int ch;
    mrb_get_args(mrb, "i", (&ch));
    ensure_open();
    ok_or_raise(mrb, snd_note_off(chan_arg(mrb, ch)));
    return mrb_nil_value();
}
static mrb_value s_volume(mrb_state *mrb, mrb_value self) {
    mrb_int ch, v;
    mrb_get_args(mrb, "ii", (&ch), (&v));
    ensure_open();
    ok_or_raise(mrb, snd_volume(chan_arg(mrb, ch), midi_arg(mrb, v, "volume")));
    return mrb_nil_value();
}
static mrb_value s_expression(mrb_state *mrb, mrb_value self) {
    mrb_int ch, v;
    mrb_get_args(mrb, "ii", (&ch), (&v));
    ensure_open();
    ok_or_raise(
        mrb, snd_expression(chan_arg(mrb, ch), midi_arg(mrb, v, "expression")));
    return mrb_nil_value();
}
static mrb_value s_pan(mrb_state *mrb, mrb_value self) {
    mrb_int ch, v;
    mrb_get_args(mrb, "ii", (&ch), (&v));
    ensure_open();
    ok_or_raise(mrb, snd_pan(chan_arg(mrb, ch), midi_arg(mrb, v, "pan")));
    return mrb_nil_value();
}
static mrb_value s_pcm(mrb_state *mrb, mrb_value self) {
    mrb_int ch;
    mrb_value data;
    mrb_get_args(mrb, "iS", (&ch), (&data));
    ensure_open();
    const mrb_int n = RSTRING_LEN(data);
    if (((n < 1) || (n > (mrb_int)AUDIO_PCM_SAMPLES)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "PCM data must be 1..%i bytes of signed 8-bit samples",
                   (mrb_int)AUDIO_PCM_SAMPLES);
    int8_t pcm[AUDIO_PCM_SAMPLES];
    memcpy(pcm, RSTRING_PTR(data), (size_t)n);
    ok_or_raise(mrb, snd_pcm(chan_arg(mrb, ch), pcm, (unsigned)n));
    return mrb_nil_value();
}
static mrb_value s_adsr(mrb_state *mrb, mrb_value self) {
    mrb_int ch, a, d, s, r;
    mrb_get_args(mrb, "iiiii", (&ch), (&a), (&d), (&s), (&r));
    ensure_open();
    ok_or_raise(mrb,
                snd_adsr(chan_arg(mrb, ch), midi_arg(mrb, a, "attack"),
                         midi_arg(mrb, d, "decay"), midi_arg(mrb, s, "sustain"),
                         midi_arg(mrb, r, "release")));
    return mrb_nil_value();
}
static mrb_value s_wave(mrb_state *mrb, mrb_value self) {
    mrb_int ch, w;
    mrb_get_args(mrb, "ii", (&ch), (&w));
    ensure_open();
    if (((w < 0) || (w >= AUDIO_WAVE_COUNT)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "no such wave %i (0..%i)", w,
                   ((mrb_int)AUDIO_WAVE_COUNT - 1));
    ok_or_raise(mrb, snd_wave(chan_arg(mrb, ch), (unsigned)w));
    return mrb_nil_value();
}
static mrb_value s_program(mrb_state *mrb, mrb_value self) {
    mrb_int ch, gm;
    mrb_get_args(mrb, "ii", (&ch), (&gm));
    ensure_open();
    const unsigned c = chan_arg(mrb, ch);
    const seq_patch_t p = seq_patch_of(midi_arg(mrb, gm, "program"));
    ok_or_raise(mrb, (snd_wave(c, p.wave) && snd_adsr(c, p.a, p.d, p.s, p.r)));
    return mrb_nil_value();
}
static mrb_value s_bend(mrb_state *mrb, mrb_value self) {
    mrb_int ch, b, range = 2;
    mrb_get_args(mrb, "ii|i", (&ch), (&b), (&range));
    ensure_open();
    if (((b < -8192) || (b > 8191)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "bend %i is out of range (-8192..8191)", b);
    if (((range < 0) || (range > 24)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "bend range %i is out of range (0..24)", range);
    ok_or_raise(mrb, snd_bend(chan_arg(mrb, ch), (int)b, (unsigned)range));
    return mrb_nil_value();
}
static mrb_value s_freq(mrb_state *mrb, mrb_value self) {
    mrb_int ch;
    mrb_float hz;
    mrb_get_args(mrb, "if", (&ch), (&hz));
    ensure_open();
    if (((hz <= 0.0) || (hz > 20000.0)))
        mrb_raise(mrb, E_ARGUMENT_ERROR,
                  "frequency is out of range (0 < hz <= 20000)");
    ok_or_raise(mrb, snd_freq(chan_arg(mrb, ch), (float)hz));
    return mrb_nil_value();
}
static mrb_value s_all_off(mrb_state *mrb, mrb_value self) {
    if (snd_is_open())
        snd_all_off();
    return mrb_nil_value();
}
static mrb_value s_master(mrb_state *mrb, mrb_value self) {
    mrb_int v;
    mrb_get_args(mrb, "i", (&v));
    ensure_open();
    ok_or_raise(mrb, snd_master(midi_arg(mrb, v, "master volume")));
    return mrb_nil_value();
}
static mrb_value s_mode(mrb_state *mrb, mrb_value self) {
    mrb_int ch;
    mrb_get_args(mrb, "i", (&ch));
    return mrb_fixnum_value((mrb_int)snd_mode(chan_arg(mrb, ch)));
}
static mrb_value s_set_mode(mrb_state *mrb, mrb_value self) {
    mrb_int ch, m;
    mrb_get_args(mrb, "ii", (&ch), (&m));
    ensure_open();
    const unsigned c = chan_arg(mrb, ch);
    if (((((m != SND_MODE_WT) && (m != SND_MODE_STREAM)) &&
          (m != SND_MODE_NOISE)) &&
         (m != SND_MODE_PCM)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "no such mode %i", m);
    ok_or_raise(mrb, snd_set_mode(c, (unsigned)m));
    return mrb_nil_value();
}
static mrb_value s_level(mrb_state *mrb, mrb_value self) {
    mrb_int ch;
    mrb_get_args(mrb, "i", (&ch));
    return mrb_fixnum_value((mrb_int)snd_level(chan_arg(mrb, ch)));
}
static mrb_value s_phase(mrb_state *mrb, mrb_value self) {
    mrb_int ch;
    mrb_get_args(mrb, "i", (&ch));
    static const char *const names[] = {"idle", "attack", "decay", "sustain",
                                        "release"};
    const unsigned p = snd_phase(chan_arg(mrb, ch));
    return mrb_symbol_value(mrb_intern_cstr(mrb, names[((p < 5u) ? p : 0u)]));
}

// ---- シーケンサー ----
// 曲データ: "MThd"（SMF）か "SGTRK"（SGT）で始まる String ならそのまま、ほかはパスとして File.binread で読む
static mrb_value song_data(mrb_state *mrb, mrb_value v) {
    if ((!mrb_string_p(v)))
        mrb_raise(mrb, E_TYPE_ERROR,
                  "a String (SMF/SGT data or a path) is expected");
    if (((RSTRING_LEN(v) >= 4) && (!memcmp(RSTRING_PTR(v), "MThd", 4))))
        return v;
    if (((RSTRING_LEN(v) >= 5) && (!memcmp(RSTRING_PTR(v), "SGTRK", 5))))
        return v;
    struct RClass *file = mrb_class_get(mrb, "File");
    return mrb_funcall(mrb, mrb_obj_value(file), "binread", 1, v);
}
static mrb_value s_play(mrb_state *mrb, mrb_value self) {
    mrb_value v;
    mrb_bool loop = FALSE;
    mrb_get_args(mrb, "o|b", (&v), (&loop));
    ensure_open();
    mrb_value d = song_data(mrb, v);
    const char *why = "";
    if ((!sndseq_play((const uint8_t *)RSTRING_PTR(d), (uint32_t)RSTRING_LEN(d),
                      loop, (&why))))
        mrb_raise(mrb, E_ARGUMENT_ERROR, why);
    return mrb_true_value();
}
static mrb_value s_stop(mrb_state *mrb, mrb_value self) {
    sndseq_stop();
    return mrb_nil_value();
}
static mrb_value s_pause(mrb_state *mrb, mrb_value self) {
    return mrb_bool_value(sndseq_pause(true));
}
static mrb_value s_resume(mrb_state *mrb, mrb_value self) {
    return mrb_bool_value(sndseq_pause(false));
}
static mrb_value s_playing(mrb_state *mrb, mrb_value self) {
    return mrb_bool_value(sndseq_playing());
}
static mrb_value s_paused(mrb_state *mrb, mrb_value self) {
    return mrb_bool_value(sndseq_paused());
}
static mrb_value s_position(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value((mrb_int)sndseq_position_ms());
}
static mrb_value s_length(mrb_state *mrb, mrb_value self) {
    return mrb_fixnum_value((mrb_int)sndseq_length_ms());
}
static mrb_value s_tempo(mrb_state *mrb, mrb_value self) {
    mrb_int pct;
    mrb_get_args(mrb, "i", (&pct));
    if (((pct < 25) || (pct > 400)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "tempo %i%% is out of range (25..400)", pct);
    sndseq_tempo((unsigned)pct);
    return mrb_nil_value();
}
static mrb_value s_sfx(mrb_state *mrb, mrb_value self) {
    mrb_value v;
    mrb_int ch;
    mrb_get_args(mrb, "oi", (&v), (&ch));
    ensure_open();
    const unsigned c = chan_arg(mrb, ch);
    mrb_value d = song_data(mrb, v);
    const char *why = "";
    if ((!sndseq_sfx((const uint8_t *)RSTRING_PTR(d), (uint32_t)RSTRING_LEN(d),
                     c, (&why))))
        mrb_raise(mrb, E_ARGUMENT_ERROR, why);
    return mrb_true_value();
}
static mrb_value s_sfx_stop(mrb_state *mrb, mrb_value self) {
    mrb_int ch;
    mrb_get_args(mrb, "i", (&ch));
    sndseq_sfx_stop(chan_arg(mrb, ch));
    return mrb_nil_value();
}
static mrb_value s_sfx_playing(mrb_state *mrb, mrb_value self) {
    mrb_int ch;
    mrb_get_args(mrb, "i", (&ch));
    return mrb_bool_value(sndseq_sfx_playing(chan_arg(mrb, ch)));
}
static mrb_value s_reserve(mrb_state *mrb, mrb_value self) {
    mrb_int ch;
    mrb_bool on;
    mrb_get_args(mrb, "ib", (&ch), (&on));
    sndseq_reserve(chan_arg(mrb, ch), on);
    return mrb_nil_value();
}

// ---- 音楽の口（ABI 4.4、2026-11-11）----
// music.c の music_play / stop / pause / volume / info をそのまま見せる。VGM/VGZ・MP3/OGG/WAV を
// 裏のタスクで鳴らす。Sound（SMF/SGT のシーケンサー）とは別で、鳴っている間はポート 0 を使う。
static void music_info_now(music_info_t *mi) {
    music_info(mi);
}
static mrb_value m_play(mrb_state *mrb, mrb_value self) {
    const char *path;
    mrb_bool loop = FALSE;
    mrb_get_args(mrb, "z|b", (&path), (&loop));
    char abs[RBFH_PATH];
    if ((!rbfh_resolve(path, abs)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "invalid path: %s", path);
    const int rc = music_play(abs, (loop ? MUSIC_F_LOOP : 0u));
    if ((rc < 0)) {
        music_info_t mi;
        music_info_now((&mi));
        mrb_raisef(mrb, E_RUNTIME_ERROR, "%s",
                   (mi.error[0] ? mi.error : "could not play"));
    }
    return mrb_true_value();
}
static mrb_value m_stop(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    music_stop();
    return mrb_nil_value();
}
static mrb_value m_pause(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_bool on;
    mrb_get_args(mrb, "b", (&on));
    music_pause(on);
    return mrb_nil_value();
}
static mrb_value m_paused(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    music_info_t mi;
    music_info_now((&mi));
    return mrb_bool_value((mi.state == MUSIC_PAUSED));
}
static mrb_value m_playing(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    music_info_t mi;
    music_info_now((&mi));
    return mrb_bool_value(
        ((mi.state == MUSIC_PLAYING) || (mi.state == MUSIC_PAUSED)));
}
static mrb_value m_volume(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int v;
    mrb_get_args(mrb, "i", (&v));
    if (((v < 0) || (v > (mrb_int)MUSIC_VOL_MAX)))
        mrb_raisef(mrb, E_ARGUMENT_ERROR,
                   "music volume %i is out of range (0..254)",
                   v); // 127 = 100%、254 = 200%
    music_volume((unsigned)v);
    return mrb_nil_value();
}
static mrb_value m_seek(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int ms;
    mrb_get_args(mrb, "i", (&ms));
    if ((ms < 0))
        mrb_raise(mrb, E_ARGUMENT_ERROR, "music seek must be >= 0");
    const int rc = music_seek((uint32_t)ms);
    if ((rc < 0))
        mrb_raise(mrb, E_NOTIMP_ERROR, "this music format cannot seek");
    return mrb_nil_value();
}
static mrb_value m_position(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    music_info_t mi;
    music_info_now((&mi));
    return mrb_fixnum_value((mrb_int)mi.pos_ms);
}
static mrb_value m_length(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    music_info_t mi;
    music_info_now((&mi));
    return mrb_fixnum_value((mrb_int)mi.len_ms);
}
static mrb_value m_format(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    music_info_t mi;
    music_info_now((&mi));
    return mrb_fixnum_value((mrb_int)mi.format);
}
static mrb_value m_title(mrb_state *mrb, mrb_value self) {
    (void)self;
    music_info_t mi;
    music_info_now((&mi));
    return mrb_str_new_cstr(mrb, mi.title);
}
static mrb_value m_underruns(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    music_info_t mi;
    music_info_now((&mi));
    return mrb_fixnum_value((mrb_int)mi.underruns);
}
static mrb_value m_load_pct(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    music_info_t mi;
    music_info_now((&mi));
    return mrb_fixnum_value((mrb_int)mi.load_pct);
}

// ---- MIDI（2026-11-11、ABI 4.13）----
static mrb_value md_available(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_bool_value(midi_available());
}
static mrb_value md_usb(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_bool_value(midi_usb_available());
}
static mrb_value md_bytes(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_fixnum_value((mrb_int)midi_available_bytes());
}
static mrb_value md_read(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int max = 64;
    mrb_get_args(mrb, "|i", (&max));
    if ((max < 0))
        max = 0;
    if ((max > 255))
        max = 255;
    uint8_t b[256];
    const unsigned n = midi_read(b, (unsigned)max);
    return mrb_str_new(mrb, (const char *)b, (mrb_int)n);
}
static mrb_value md_write(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_value v;
    mrb_get_args(mrb, "S", (&v));
    return mrb_fixnum_value((mrb_int)midi_write((const uint8_t *)RSTRING_PTR(v),
                                                (unsigned)RSTRING_LEN(v)));
}
static mrb_value md_input_route(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_fixnum_value((mrb_int)midi_input_route());
}
static mrb_value md_output_route(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_fixnum_value((mrb_int)midi_output_route());
}
static mrb_value md_set_route(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int in, out;
    mrb_get_args(mrb, "ii", (&in), (&out));
    midi_set_route((unsigned)in, (unsigned)out);
    return mrb_nil_value();
}

bool rbsound_mrb_init(mrb_state *mrb) {
    struct RClass *s = mrb_define_class(mrb, "Sound", mrb->object_class);
    static const struct {
        const char *n;
        mrb_int v;
    } k[] = {
        {"SINE", AUDIO_WAVE_SINE},       {"TRIANGLE", AUDIO_WAVE_TRIANGLE},
        {"SAW", AUDIO_WAVE_SAW},         {"SQUARE", AUDIO_WAVE_SQUARE},
        {"PULSE25", AUDIO_WAVE_PULSE25}, {"ORGAN", AUDIO_WAVE_ORGAN},
        {"NOISE", AUDIO_WAVE_NOISE},     {"WT", SND_MODE_WT},
        {"PCM", SND_MODE_PCM},           {"STREAM", SND_MODE_STREAM},
        {"NOISE_MODE", SND_MODE_NOISE},
    };
    for (unsigned i = 0; (i < (sizeof k / sizeof k[0])); (i++))
        mrb_define_const(mrb, s, k[i].n, mrb_fixnum_value(k[i].v));
    mrb_define_class_method(mrb, s, "channels", s_channels, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, s, "note_on", s_note_on, MRB_ARGS_ARG(2, 1));
    mrb_define_class_method(mrb, s, "note_off", s_note_off, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, s, "volume", s_volume, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, s, "expression", s_expression,
                            MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, s, "pan", s_pan, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, s, "pcm", s_pcm, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, s, "adsr", s_adsr, MRB_ARGS_REQ(5));
    mrb_define_class_method(mrb, s, "wave", s_wave, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, s, "program", s_program, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, s, "bend", s_bend, MRB_ARGS_ARG(2, 1));
    mrb_define_class_method(mrb, s, "freq", s_freq, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, s, "all_off", s_all_off, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, s, "master", s_master, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, s, "mode", s_mode, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, s, "set_mode", s_set_mode, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, s, "level", s_level, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, s, "phase", s_phase, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, s, "play", s_play, MRB_ARGS_ARG(1, 1));
    mrb_define_class_method(mrb, s, "stop", s_stop, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, s, "pause", s_pause, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, s, "resume", s_resume, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, s, "playing?", s_playing, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, s, "paused?", s_paused, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, s, "position", s_position, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, s, "length", s_length, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, s, "tempo", s_tempo, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, s, "sfx", s_sfx, MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, s, "sfx_stop", s_sfx_stop, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, s, "sfx_playing?", s_sfx_playing,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, s, "reserve", s_reserve, MRB_ARGS_REQ(2));

    // 音楽の口（2026-11-11、ABI 4.4）。Machine の下に置く（Machine::Music）。
    struct RClass *machine = mrb_class_get(mrb, "Machine");
    struct RClass *mu =
        mrb_define_class_under(mrb, machine, "Music", mrb->object_class);
    static const struct {
        const char *n;
        mrb_int v;
    } mk[] = {
        {"LOOP", MUSIC_F_LOOP}, {"MP3", MUSIC_FMT_MP3}, {"OGG", MUSIC_FMT_OGG},
        {"WAV", MUSIC_FMT_WAV}, {"VGM", MUSIC_FMT_VGM},
    };
    for (unsigned i = 0; (i < (sizeof mk / sizeof mk[0])); (i++))
        mrb_define_const(mrb, mu, mk[i].n, mrb_fixnum_value(mk[i].v));
    mrb_define_class_method(mrb, mu, "play", m_play, MRB_ARGS_ARG(1, 1));
    mrb_define_class_method(mrb, mu, "stop", m_stop, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, mu, "pause", m_pause, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, mu, "paused?", m_paused, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, mu, "playing?", m_playing, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, mu, "volume", m_volume, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, mu, "seek", m_seek, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, mu, "position", m_position, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, mu, "length", m_length, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, mu, "format", m_format, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, mu, "title", m_title, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, mu, "underruns", m_underruns, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, mu, "load", m_load_pct, MRB_ARGS_NONE());

    // MIDI（2026-11-11、ABI 4.13）。Machine::MIDI。
    struct RClass *md =
        mrb_define_class_under(mrb, machine, "MIDI", mrb->object_class);
    mrb_define_const(mrb, md, "DIN", mrb_fixnum_value(1));
    mrb_define_const(mrb, md, "USB", mrb_fixnum_value(2));
    mrb_define_class_method(mrb, md, "available?", md_available,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, md, "usb?", md_usb, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, md, "bytes", md_bytes, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, md, "read", md_read, MRB_ARGS_OPT(1));
    mrb_define_class_method(mrb, md, "write", md_write, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, md, "input_route", md_input_route,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, md, "output_route", md_output_route,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, md, "set_route", md_set_route,
                            MRB_ARGS_REQ(2));
    return true;
}
