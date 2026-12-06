// Fixed instrument presets and pattern-screen layout constants.
#include "tracker.h"

const int TRACK_X[TRACKS] = {4, 19, 34, 49};
const int FIELD_OFFSET[FIELDS_PER_CELL] = {0, 4, 7, 10, 11};
const int FIELD_WIDTH[FIELDS_PER_CELL] = {3, 2, 2, 1, 2};

// Nine fixed wavetable presets (the last one is the RNG noise for drums).
// The .SGT file refers to these by index, so this order must stay stable
// across versions.
const Instrument INSTRUMENTS[INSTRUMENT_COUNT] = {
    {"SINE PAD", WAVE_SINE, 20, 30, 100, 50, 90},
    {"TRIANGLE", WAVE_TRIANGLE, 0, 35, 90, 40, 100},
    {"SAW LEAD", WAVE_SAW, 0, 25, 80, 30, 90},
    {"SQUARE", WAVE_SQUARE, 0, 40, 90, 50, 100},
    {"PULSE 25", WAVE_PULSE25, 0, 30, 85, 35, 95},
    {"ORGAN", WAVE_ORGAN, 0, 20, 127, 20, 90},
    {"BASS", WAVE_TRIANGLE, 0, 20, 70, 20, 110},
    {"BELL", WAVE_SINE, 0, 60, 0, 80, 100},
    {"NOISE", WAVE_NOISE, 0, 18, 0, 12, 100} // 4ch 目のドラム用（2026-10-29）
};

const char *instrument_wave_name(uint8_t wave) {
    switch (wave) {
    case WAVE_SINE:
        return "SINE";
    case WAVE_TRIANGLE:
        return "TRIANGLE";
    case WAVE_SAW:
        return "SAW";
    case WAVE_SQUARE:
        return "SQUARE";
    case WAVE_PULSE25:
        return "PULSE 25";
    case WAVE_ORGAN:
        return "ORGAN";
    case WAVE_NOISE:
        return "NOISE";
    default:
        return "?";
    }
}
