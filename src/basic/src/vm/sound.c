/*
 * sound.c - the built-in Sound class
 *
 * Sound exposes the sgnano SGX sound ABI: four tone ports, the SMF/SGT
 * sequencer and the PCM mixer.  File-based helpers load a MIDI/SGT/PCM file
 * through the target file API.  The firmware copies sequencer data, while PCM
 * samples must stay alive until playback stops, so the VM keeps one buffer per
 * PCM channel.
 */
#include "sgbasic/vm.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SOUND_NAME "SOUND"
#define SOUND_MAX_FILE (16u * 1024u * 1024u)

static bool name_is(const char *name, const char *want) {
    for (;;) {
        while (((*name) == '_'))
            name++;
        while (((*want) == '_'))
            want++;
        if (((!(*name)) || (!(*want))))
            return (((!(*name)) && (!(*want))));
        if ((toupper((unsigned char)(*name)) !=
             toupper((unsigned char)(*want))))
            return false;
        name++;
        want++;
    }
}

bool vm_is_sound(const VM *vm, int type_id) {
    if ((((!vm->code) || (type_id < 0)) || (type_id >= vm->code->ntypes)))
        return false;
    return (!strcmp(vm->code->types[type_id].name, SOUND_NAME));
}

static void sound_error(VM *vm, const char *msg) {
    snprintf(vm->sound_error, sizeof(vm->sound_error), "%s", (msg ? msg : ""));
}

static bool sound_open(VM *vm) {
    if (vm->sound_opened)
        return true;
    SgTarget *t = vm->target;
    if (((!t) || (!t->snd_open))) {
        sound_error(vm, "sound is not supported");
        return false;
    }
    if ((!t->snd_open(t->ctx))) {
        sound_error(vm, "sound open failed");
        return false;
    }
    vm->sound_opened = true;
    vm->sound_error[0] = 0;
    return true;
}

static bool pcm_ensure_open(VM *vm, unsigned rate, unsigned channels) {
    if (vm->pcm_opened)
        return true;
    SgTarget *t = vm->target;
    if (((!t) || (!t->pcm_open))) {
        sound_error(vm, "PCM is not supported");
        return false;
    }
    if ((!rate))
        rate = 22050;
    if ((!channels))
        channels = 1;
    if ((rate < 11025))
        rate = 11025;
    if ((rate > 48000))
        rate = 48000;
    if ((channels > 8))
        channels = 8;
    if ((!t->pcm_open(t->ctx, rate, channels))) {
        sound_error(vm, "PCM open failed");
        return false;
    }
    vm->pcm_opened = true;
    vm->pcm_rate = rate;
    vm->pcm_channels = channels;
    vm->sound_error[0] = 0;
    return true;
}

static void pcm_free(VM *vm, int ch) {
    if (((ch < 0) || (ch >= 8)))
        return;
    free(vm->sound_pcm[ch]);
    vm->sound_pcm[ch] = NULL;
    vm->sound_pcm_len[ch] = 0;
}

void vm_sound_clear(VM *vm) {
    SgTarget *t = vm->target;
    if (((vm->pcm_opened && t) && t->pcm_close))
        t->pcm_close(t->ctx);
    for (int i = 0; (i < 8); (i++))
        pcm_free(vm, i);
    if ((vm->sound_opened && t)) {
        if (t->seq_stop)
            t->seq_stop(t->ctx);
        if (t->seq_sfx_stop)
            for (int i = 0; (i < 4); (i++))
                t->seq_sfx_stop(t->ctx, i);
        if (t->snd_all_off)
            t->snd_all_off(t->ctx);
    }
    vm->sound_opened = false;
    vm->pcm_opened = false;
    vm->pcm_rate = 0;
    vm->pcm_channels = 0;
    vm->sound_master = 127;
    vm->sound_error[0] = 0;
}

static const Value *arg_at(VM *vm, const CallSpec *spec, const ExecCtx *cx,
                           int index) {
    if ((((!spec) || (index < 0)) || (index >= spec->nargs)))
        return NULL;
    const CallArg *ca = (&vm->code->callargs[(spec->arg_start + index)]);
    if ((ca->kind == 1)) {
        const LValue *lv = (&vm->code->lvalues[ca->lv]);
        vm->arg_tmp = vm_lvalue_read(
            vm, lv,
            cx->base); /* not static: the sgnano firmware build keeps static data in scarce SRAM */
        return (&vm->arg_tmp);
    }
    return (&vm->regs[(cx->base + ca->reg)]);
}

static int32_t arg_int(VM *vm, const Value *args, int argc, int index,
                       int32_t def) {
    if (((index < 0) || (index >= argc)))
        return def;
    const Value *v = (&args[index]);
    if ((((v->type == VT_STRING) || (v->type == VT_OBJECT)) ||
         (v->type == VT_NULL)))
        vm_error(vm, ERR_TM);
    if ((v->type == VT_EMPTY))
        return 0;
    double d = trunc(v->num);
    if (((d < -2147483648.0) || (d > 2147483647.0)))
        vm_error(vm, ERR_FC);
    return (int32_t)d;
}

static int arg_ch(VM *vm, const Value *args, int argc, int index, int def,
                  int max) {
    int ch = arg_int(vm, args, argc, index, def);
    if (((unsigned)ch >=
         (unsigned)
             max)) /* negative too: arg_int returns what the program passed */
        vm_error(vm, ERR_FC);
    return ch;
}

static int clamp_i(int v, int lo, int hi) {
    return (((v < lo) ? lo : ((v > hi) ? hi : v)));
}

static const char *arg_str(VM *vm, const Value *args, int argc, int index) {
    if (((index < 0) || (index >= argc)))
        return "";
    const Value *v = (&args[index]);
    if ((v->type == VT_EMPTY))
        return "";
    if ((v->type != VT_STRING))
        vm_error(vm, ERR_TM);
    return v->s;
}

static Value out_bool(bool b) {
    return value_int((b ? -1 : 0));
}

static void *load_file(VM *vm, const char *path, uint32_t *len) {
    SgTarget *t = vm->target;
    *len = 0;
    if (((!path) || (!(*path)))) {
        sound_error(vm, "empty sound file name");
        return NULL;
    }
    if ((((((!t) || (!t->file_open)) || (!t->file_size)) || (!t->file_read)) ||
         (!t->file_close))) {
        sound_error(vm, "file API is not available");
        return NULL;
    }
    SgFile *f = t->file_open(t->ctx, path, "rb");
    if ((!f)) {
        sound_error(vm, "sound file not found");
        return NULL;
    }
    long size = t->file_size(t->ctx, f);
    if (((size <= 0) || ((unsigned long)size > SOUND_MAX_FILE))) {
        t->file_close(t->ctx, f);
        sound_error(vm, "sound file is too large or empty");
        return NULL;
    }
    void *buf = malloc((size_t)size);
    if ((!buf)) {
        t->file_close(t->ctx, f);
        sound_error(vm, "out of memory");
        return NULL;
    }
    size_t got = t->file_read(t->ctx, f, buf, (size_t)size);
    t->file_close(t->ctx, f);
    if ((got != (size_t)size)) {
        free(buf);
        sound_error(vm, "cannot read sound file");
        return NULL;
    }
    *len = (uint32_t)got;
    return buf;
}

static bool sound_property_get(VM *vm, const char *name, Value *out) {
    SgTarget *t = vm->target;
    if (name_is(name, "CHANNELS")) {
        *out = value_int(((t && t->snd_ports) ? t->snd_ports(t->ctx) : 0));
    } else if (name_is(name, "OPENED")) {
        *out = out_bool(vm->sound_opened);
    } else if (name_is(name, "PCMOPENED")) {
        *out = out_bool(vm->pcm_opened);
    } else if (name_is(name, "PCMRATE")) {
        *out = value_num(vm->pcm_rate);
    } else if (name_is(name, "PCMCHANNELS")) {
        *out = value_num(vm->pcm_channels);
    } else if (name_is(name, "PLAYING")) {
        *out = out_bool(((t && t->seq_playing) && t->seq_playing(t->ctx)));
    } else if (name_is(name, "PAUSED")) {
        *out = out_bool(((t && t->seq_paused) && t->seq_paused(t->ctx)));
    } else if (name_is(name, "POSITION")) {
        *out =
            value_num(((t && t->seq_position) ? t->seq_position(t->ctx) : 0));
    } else if (name_is(name, "LENGTH")) {
        *out = value_num(((t && t->seq_length) ? t->seq_length(t->ctx) : 0));
    } else if (name_is(name, "MASTER")) {
        *out = value_int(vm->sound_master);
    } else if (name_is(name, "LASTERROR")) {
        *out = value_str_cstr(vm->sound_error);
    } else {
        return false;
    }
    return true;
}

static bool sound_dispatch(VM *vm, const char *name, const Value *args,
                           int argc, Value *out) {
    SgTarget *t = vm->target;
    if (((argc == 0) && sound_property_get(vm, name, out)))
        return true;

    if (name_is(name, "OPEN")) {
        *out = out_bool(sound_open(vm));
    } else if (name_is(name, "NOTEON")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        int note = clamp_i(arg_int(vm, args, argc, 1, 60), 0, 127);
        int vel = clamp_i(arg_int(vm, args, argc, 2, 100), 0, 127);
        *out = out_bool(((sound_open(vm) && t->snd_note_on) &&
                         t->snd_note_on(t->ctx, ch, note, vel)));
    } else if (name_is(name, "NOTEOFF")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        *out = out_bool(((sound_open(vm) && t->snd_note_off) &&
                         t->snd_note_off(t->ctx, ch)));
    } else if (name_is(name, "VOLUME")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        int v = clamp_i(arg_int(vm, args, argc, 1, 100), 0, 127);
        *out = out_bool(((sound_open(vm) && t->snd_volume) &&
                         t->snd_volume(t->ctx, ch, v)));
    } else if (name_is(name, "EXPRESSION")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        int v = clamp_i(arg_int(vm, args, argc, 1, 127), 0, 127);
        *out = out_bool(((sound_open(vm) && t->snd_expression) &&
                         t->snd_expression(t->ctx, ch, v)));
    } else if (name_is(name, "ADSR")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        int a = clamp_i(arg_int(vm, args, argc, 1, 0), 0, 127);
        int d = clamp_i(arg_int(vm, args, argc, 2, 40), 0, 127);
        int s = clamp_i(arg_int(vm, args, argc, 3, 100), 0, 127);
        int r = clamp_i(arg_int(vm, args, argc, 4, 40), 0, 127);
        *out = out_bool(((sound_open(vm) && t->snd_adsr) &&
                         t->snd_adsr(t->ctx, ch, a, d, s, r)));
    } else if (name_is(name, "WAVE")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        int w = clamp_i(arg_int(vm, args, argc, 1, 3), 0, 6);
        *out = out_bool(
            ((sound_open(vm) && t->snd_wave) && t->snd_wave(t->ctx, ch, w)));
    } else if (name_is(name, "BEND")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        int b = clamp_i(arg_int(vm, args, argc, 1, 0), -8192, 8191);
        int range = clamp_i(arg_int(vm, args, argc, 2, 2), 0, 127);
        *out = out_bool(((sound_open(vm) && t->snd_bend) &&
                         t->snd_bend(t->ctx, ch, b, range)));
    } else if (name_is(name, "FREQ")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        if ((argc < 2))
            vm_error(vm, ERR_SN);
        const Value *v = (&args[1]);
        if ((((v->type == VT_STRING) || (v->type == VT_OBJECT)) ||
             (v->type == VT_NULL)))
            vm_error(vm, ERR_TM);
        double hz = v->num;
        if ((hz < 0.0))
            hz = 0.0;
        *out = out_bool(
            ((sound_open(vm) && t->snd_freq) && t->snd_freq(t->ctx, ch, hz)));
    } else if (name_is(name, "ALLOFF")) {
        *out = out_bool(
            ((sound_open(vm) && t->snd_all_off) && t->snd_all_off(t->ctx)));
    } else if (name_is(name, "MASTER")) {
        int v = clamp_i(arg_int(vm, args, argc, 0, 127), 0, 127);
        bool ok =
            (((sound_open(vm) && t->snd_master) && t->snd_master(t->ctx, v)));
        if (ok)
            vm->sound_master = v;
        *out = out_bool(ok);
    } else if (name_is(name, "MODE")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        *out = value_int(((t && t->snd_mode) ? t->snd_mode(t->ctx, ch) : -1));
    } else if (name_is(name, "SETMODE")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        int m = clamp_i(arg_int(vm, args, argc, 1, 0), 0, 3);
        *out = out_bool(((sound_open(vm) && t->snd_set_mode) &&
                         t->snd_set_mode(t->ctx, ch, m)));
    } else if (name_is(name, "LEVEL")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        *out = value_int(((t && t->snd_level) ? t->snd_level(t->ctx, ch) : -1));
    } else if (name_is(name, "PHASE")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        *out = value_int(((t && t->snd_phase) ? t->snd_phase(t->ctx, ch) : -1));
    } else if (name_is(name, "PLAY")) {
        if ((!sound_open(vm))) {
            *out = value_int(0);
            return true;
        }
        const char *path = arg_str(vm, args, argc, 0);
        bool loop = (((argc > 1) && value_truth((&args[1]))));
        uint32_t len = 0;
        void *data = load_file(vm, path, (&len));
        if ((!data)) {
            *out = value_int(0);
            return true;
        }
        const char *why = NULL;
        bool ok =
            ((t->seq_play && t->seq_play(t->ctx, data, len, loop, (&why))));
        free(data);
        if ((!ok))
            sound_error(vm, (why ? why : "sequence rejected"));
        else
            sound_error(vm, "");
        *out = out_bool(ok);
    } else if (name_is(name, "STOP")) {
        if ((t && t->seq_stop))
            t->seq_stop(t->ctx);
        *out = value_empty();
    } else if (name_is(name, "PAUSE")) {
        bool on = (((argc > 0) ? value_truth((&args[0])) : true));
        *out = out_bool(((t && t->seq_pause) && t->seq_pause(t->ctx, on)));
    } else if (name_is(name, "RESUME")) {
        *out = out_bool(((t && t->seq_pause) && t->seq_pause(t->ctx, false)));
    } else if (name_is(name, "TEMPO")) {
        int pct = arg_int(vm, args, argc, 0, 100);
        if ((pct < 25))
            pct = 25;
        if ((pct > 400))
            pct = 400;
        if ((t && t->seq_tempo))
            t->seq_tempo(t->ctx, (unsigned)pct);
        *out = value_empty();
    } else if (name_is(name, "SFX")) {
        if ((!sound_open(vm))) {
            *out = value_int(0);
            return true;
        }
        const char *path = arg_str(vm, args, argc, 0);
        int ch = arg_ch(vm, args, argc, 1, 0, 4);
        uint32_t len = 0;
        void *data = load_file(vm, path, (&len));
        if ((!data)) {
            *out = value_int(0);
            return true;
        }
        const char *why = NULL;
        bool ok = ((t->seq_sfx && t->seq_sfx(t->ctx, data, len, ch, (&why))));
        free(data);
        if ((!ok))
            sound_error(vm, (why ? why : "sound effect rejected"));
        else
            sound_error(vm, "");
        *out = out_bool(ok);
    } else if (name_is(name, "SFXSTOP")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        if ((t && t->seq_sfx_stop))
            t->seq_sfx_stop(t->ctx, ch);
        *out = value_empty();
    } else if (name_is(name, "SFXPLAYING")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        *out = out_bool(
            ((t && t->seq_sfx_playing) && t->seq_sfx_playing(t->ctx, ch)));
    } else if (name_is(name, "RESERVE")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 4);
        bool on = (((argc > 1) && value_truth((&args[1]))));
        if ((t && t->seq_reserve))
            t->seq_reserve(t->ctx, ch, on);
        *out = value_empty();
    } else if (name_is(name, "PCMOPEN")) {
        unsigned rate = (unsigned)arg_int(vm, args, argc, 0, 22050);
        unsigned channels = (unsigned)arg_int(vm, args, argc, 1, 1);
        if (((vm->pcm_opened && t) && t->pcm_close)) {
            t->pcm_close(t->ctx);
            vm->pcm_opened = false;
        }
        for (int i = 0; (i < 8); (i++))
            pcm_free(vm, i);
        *out =
            out_bool((sound_open(vm) && pcm_ensure_open(vm, rate, channels)));
    } else if (name_is(name, "PCMCLOSE")) {
        if (((vm->pcm_opened && t) && t->pcm_close))
            t->pcm_close(t->ctx);
        for (int i = 0; (i < 8); (i++))
            pcm_free(vm, i);
        vm->pcm_opened = false;
        vm->pcm_rate = 0;
        vm->pcm_channels = 0;
        *out = value_empty();
    } else if (name_is(name, "PCMPLAY")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 8);
        const char *path = arg_str(vm, args, argc, 1);
        int format = (((arg_int(vm, args, argc, 2, 0) == 1) ? 1 : 0));
        unsigned rate = (unsigned)arg_int(
            vm, args, argc, 3, (int32_t)(vm->pcm_rate ? vm->pcm_rate : 22050));
        int vol_l = clamp_i(arg_int(vm, args, argc, 4, 255), 0, 255);
        int vol_r = clamp_i(arg_int(vm, args, argc, 5, 255), 0, 255);
        if ((rate < 11025))
            rate = 11025;
        if ((rate > 48000))
            rate = 48000;
        if (((ch < 0) || (ch >= 8)))
            vm_error(vm, ERR_FC);
        if (((!sound_open(vm)) || (!pcm_ensure_open(vm, rate, 1)))) {
            *out = value_int(0);
            return true;
        }
        uint32_t len = 0;
        void *data = load_file(vm, path, (&len));
        if ((!data)) {
            *out = value_int(0);
            return true;
        }
        uint32_t count = (((format == 1) ? (len / 2u) : len));
        if ((!count)) {
            free(data);
            sound_error(vm, "PCM data is empty");
            *out = value_int(0);
            return true;
        }
        if ((vm->sound_pcm[ch] && t->pcm_stop))
            t->pcm_stop(t->ctx, ch);
        pcm_free(vm, ch);
        bool ok = ((t->pcm_play && t->pcm_play(t->ctx, ch, data, count, format,
                                               rate, vol_l, vol_r)));
        if ((!ok)) {
            free(data);
            sound_error(vm, "PCM play failed");
        } else {
            vm->sound_pcm[ch] = data;
            vm->sound_pcm_len[ch] = len;
            sound_error(vm, "");
        }
        *out = out_bool(ok);
    } else if (name_is(name, "PCMSETVOLUME")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 8);
        int l = clamp_i(arg_int(vm, args, argc, 1, 255), 0, 255);
        int r = clamp_i(arg_int(vm, args, argc, 2, 255), 0, 255);
        if ((t && t->pcm_set_volume))
            t->pcm_set_volume(t->ctx, ch, l, r);
        *out = value_empty();
    } else if (name_is(name, "PCMSTOP")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 8);
        if ((t && t->pcm_stop))
            t->pcm_stop(t->ctx, ch);
        pcm_free(vm, ch);
        *out = value_empty();
    } else if (name_is(name, "PCMPLAYING")) {
        int ch = arg_ch(vm, args, argc, 0, 0, 8);
        *out = out_bool(((t && t->pcm_playing) && t->pcm_playing(t->ctx, ch)));
    } else {
        return false;
    }
    return true;
}

bool vm_sound_get(VM *vm, const char *name, Value *out) {
    if (sound_property_get(vm, name, out))
        return true;
    return sound_dispatch(vm, name, NULL, 0, out);
}

bool vm_sound_set(VM *vm, const char *name, const Value *v) {
    if ((((v->type == VT_STRING) || (v->type == VT_OBJECT)) ||
         (v->type == VT_NULL)))
        vm_error(vm, ERR_TM);
    if (name_is(name, "MASTER")) {
        int value = clamp_i((int)trunc(v->num), 0, 127);
        bool ok =
            ((((sound_open(vm) && vm->target) && vm->target->snd_master) &&
              vm->target->snd_master(vm->target->ctx, value)));
        if (ok)
            vm->sound_master = value;
        return ok;
    }
    return false;
}

bool vm_sound_call(VM *vm, const char *name, const CallSpec *spec,
                   const ExecCtx *cx, Value *out) {
    Value args[16];
    int argc = ((spec ? spec->nargs : 0));
    if ((argc < 0))
        argc = 0;
    if ((argc > 16))
        argc = 16;
    for (int i = 0; (i < argc); (i++)) {
        const Value *v = arg_at(vm, spec, cx, i);
        args[i] = ((v ? (*v) : value_empty()));
    }
    if ((!out)) {
        Value tmp;
        return sound_dispatch(vm, name, args, argc, (&tmp));
    }
    return sound_dispatch(vm, name, args, argc, out);
}
