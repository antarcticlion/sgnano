// Test doubles for the audio side of snd_tick_isr (scripts/test_audioasm.py).
//
// The same file is compiled for the host (C implementation) and for the ARM
// qemu run (assembly implementation). Every call is written to the trace as
// 32-bit words, so the two runs can be compared byte for byte.
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "audio/audio.h"
#include "audio/sndmgr_layout.h"

void asm_test_emit(uint32_t word);

// Set by the harness before each tick.
unsigned asm_test_stream_active;
unsigned asm_test_stream_mask;

static uint32_t call_no;

static uint32_t next_call(void) { return ++call_no; }

void asm_test_reset_calls(void) { call_no = 0; }

#define TRACE_CALL 0x20000000u
enum {
    T_STREAM_ACTIVE = 1,
    T_STREAM_ACTIVE_VOICE,
    T_GAIN_Q15,
    T_SET_VOICE_GAIN,
    T_SET_VOICE_LR_GAIN,
    T_SET_PCM_VOICE_GAIN,
    T_SET_FREQ,
    T_SET_PCM_DATA,
    T_SET_VOICE,
};

static void emit_call(unsigned id) { asm_test_emit(TRACE_CALL | id); }

static uint32_t float_bits(float f) { uint32_t u; memcpy(&u, &f, sizeof u); return u; }

bool audio_stream_active(void) {
    emit_call(T_STREAM_ACTIVE);
    asm_test_emit(asm_test_stream_active);
    return asm_test_stream_active != 0u;
}

bool audio_stream_active_voice(unsigned v) {
    emit_call(T_STREAM_ACTIVE_VOICE);
    asm_test_emit(v);
    const unsigned on = (asm_test_stream_mask >> (v & 31u)) & 1u;
    asm_test_emit(on);
    return on != 0u;
}

int32_t audio_gain_q15(int32_t q8) {
    emit_call(T_GAIN_Q15);
    asm_test_emit((uint32_t)q8);
    uint32_t h = (uint32_t)q8 * 2654435761u;
    int32_t r = (int32_t)((h >> 16) & 0x7fffu);
    if ((q8 & 0x3f) == 0) r = 0;                 // 無音
    else if ((q8 & 0x3f) == 1) r = 32768;        // フルスケール
    asm_test_emit((uint32_t)r);
    return r;
}

bool audio_set_voice_gain(unsigned v, unsigned wave_idx, int32_t gain_q15) {
    emit_call(T_SET_VOICE_GAIN);
    asm_test_emit(v); asm_test_emit(wave_idx); asm_test_emit((uint32_t)gain_q15);
    const bool ok = (next_call() & 1u) != 0u;
    asm_test_emit(ok);
    return ok;
}

bool audio_set_voice_lr_gain(unsigned v, unsigned wave_idx, int32_t gain_q15, int16_t gl_q15, int16_t gr_q15) {
    emit_call(T_SET_VOICE_LR_GAIN);
    asm_test_emit(v); asm_test_emit(wave_idx); asm_test_emit((uint32_t)gain_q15);
    asm_test_emit((uint16_t)gl_q15); asm_test_emit((uint16_t)gr_q15);
    const bool ok = (next_call() & 1u) != 0u;
    asm_test_emit(ok);
    return ok;
}

bool audio_set_pcm_voice_gain(unsigned v, int32_t gain_q15, int16_t gl_q15, int16_t gr_q15) {
    emit_call(T_SET_PCM_VOICE_GAIN);
    asm_test_emit(v); asm_test_emit((uint32_t)gain_q15);
    asm_test_emit((uint16_t)gl_q15); asm_test_emit((uint16_t)gr_q15);
    const bool ok = (next_call() & 1u) != 0u;
    asm_test_emit(ok);
    return ok;
}

float audio_set_freq(unsigned v, float hz) {
    emit_call(T_SET_FREQ);
    asm_test_emit(v); asm_test_emit(float_bits(hz));
    return hz;
}

void audio_set_pcm_data(unsigned v, const int8_t *data, unsigned n) {
    emit_call(T_SET_PCM_DATA);
    asm_test_emit(v); asm_test_emit(n);
    uint32_t sum = 0x811c9dc5u;
    for (unsigned i = 0; i < n && i < AUDIO_PCM_SAMPLES; i++) sum = (sum ^ (uint8_t)data[i]) * 16777619u;
    asm_test_emit(sum);
}

void audio_set_voice(unsigned v, unsigned wave_idx, unsigned gain_step) {
    emit_call(T_SET_VOICE);
    asm_test_emit(v); asm_test_emit(wave_idx); asm_test_emit(gain_step);
}
