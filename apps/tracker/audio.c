// Thin wrapper around the SGX sound API (same shape as the mruby Sound module).
#include "tracker.h"

static bool audio_open;

void audio_init(void) {
    if ((!audio_open)) {
        if ((!sgx->snd_open()))
            return;
        audio_open = true;
    }
    for (int ch = 0; (ch < TRACKS); (ch++)) {
        sgx->snd_set_mode((unsigned)ch, SGX_SND_WT);
        sgx->snd_wave((unsigned)ch, SGX_WAVE_SQUARE);
        sgx->snd_adsr((unsigned)ch, 0, 40, 90, 50);
        sgx->snd_volume((unsigned)ch, 100);
        sgx->snd_bend((unsigned)ch, 0, 2);
    }
}

void audio_configure(int ch, const Instrument *inst) {
    if (((((!audio_open) || (ch < 0)) || (ch >= TRACKS)) || (!inst)))
        return;
    if ((inst->wave == WAVE_NOISE)) {
        sgx->snd_set_mode((unsigned)ch, SGX_SND_NOISE);
        sgx->snd_wave((unsigned)ch, SGX_WAVE_NOISE);
    } else {
        sgx->snd_set_mode((unsigned)ch, SGX_SND_WT);
        sgx->snd_wave((unsigned)ch, inst->wave);
    }
    sgx->snd_adsr((unsigned)ch, inst->attack, inst->decay, inst->sustain,
                  inst->release);
}

void audio_note_on(int ch, int note, int vel) {
    if ((((!audio_open) || (ch < 0)) || (ch >= TRACKS)))
        return;
    sgx->snd_note_on((unsigned)ch, (unsigned)util_clamp(note, 0, 127),
                     (unsigned)util_clamp(vel, 0, 127));
}

void audio_note_off(int ch) {
    if ((((!audio_open) || (ch < 0)) || (ch >= TRACKS)))
        return;
    sgx->snd_note_off((unsigned)ch);
}

void audio_volume(int ch, int v) {
    if ((((!audio_open) || (ch < 0)) || (ch >= TRACKS)))
        return;
    sgx->snd_volume((unsigned)ch, (unsigned)util_clamp(v, 0, 127));
}

void audio_bend(int ch, int v, int range) {
    if ((((!audio_open) || (ch < 0)) || (ch >= TRACKS)))
        return;
    if ((range < 0))
        range = 0;
    sgx->snd_bend((unsigned)ch, util_clamp(v, -8192, 8191), (unsigned)range);
}

void audio_freq(int ch, double hz) {
    if ((((!audio_open) || (ch < 0)) || (ch >= TRACKS)))
        return;
    if ((hz < 0.0))
        hz = 0.0;
    // The SGX API takes milli-Hz so pitch does not go through a float ABI.
    const double mhz = (((hz * 1000.0) + 0.5));
    const uint32_t value =
        (((mhz >= 4294967295.0) ? 0xFFFFFFFFu : (uint32_t)mhz));
    sgx->snd_freq_mhz((unsigned)ch, value);
}

void audio_all_off(void) {
    if ((!audio_open))
        return;
    sgx->snd_all_off();
}

int audio_level(int ch) {
    if ((((!audio_open) || (ch < 0)) || (ch >= TRACKS)))
        return 0;
    const unsigned v = sgx->snd_level((unsigned)ch);
    return (((v > 255u) ? 255 : (int)v));
}
