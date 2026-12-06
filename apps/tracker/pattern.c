// Pattern data: 64 rows x 4 tracks x 5 bytes, packed in one byte array.
//
//   byte 0: note       0..127, 0xFE = note off, 0xFF = empty
//   byte 1: instrument 0..7,  0xFF = empty
//   byte 2: volume     0..64, 0xFF = empty
//   byte 3: effect     ASCII 'A'..'Z', 0xFF = empty
//   byte 4: parameter  0..255 (two hex digits)
#include "tracker.h"

#include <string.h>

void pattern_init(Pattern *pat) {
    for (int row = 0; (row < ROWS_PER_PATTERN); (row++)) {
        for (int track = 0; (track < TRACKS); (track++)) {
            uint8_t *cell =
                ((pat->data + (((row * TRACKS) + track) * FIELDS_PER_CELL)));
            cell[FIELD_NOTE] = NOTE_EMPTY;
            cell[FIELD_INST] = EMPTY;
            cell[FIELD_VOL] = EMPTY;
            cell[FIELD_FX] = EMPTY;
            cell[FIELD_PARAM] = 0;
        }
    }
}

bool pattern_init_data(Pattern *pat, const uint8_t *data, size_t len) {
    if ((len != PATTERN_BYTES))
        return false;
    memcpy(pat->data, data, PATTERN_BYTES);
    return true;
}

int pattern_index(int row, int track, int field) {
    return (((((row * TRACKS) + track) * FIELDS_PER_CELL) + field));
}

uint8_t pattern_get(const Pattern *pat, int row, int track, int field) {
    return pat->data[pattern_index(row, track, field)];
}

void pattern_set(Pattern *pat, int row, int track, int field, uint8_t value) {
    pat->data[pattern_index(row, track, field)] = value;
}

void pattern_clear_field(Pattern *pat, int row, int track, int field) {
    if ((field == FIELD_FX)) {
        pattern_set(pat, row, track, FIELD_FX, EMPTY);
        pattern_set(pat, row, track, FIELD_PARAM, 0);
    } else if ((field == FIELD_PARAM)) {
        pattern_set(pat, row, track, FIELD_PARAM, 0);
    } else {
        pattern_set(pat, row, track, field, EMPTY);
    }
}

void pattern_clear_cell(Pattern *pat, int row, int track) {
    for (int f = 0; (f < FIELDS_PER_CELL); (f++)) {
        const uint8_t value =
            ((((((f == FIELD_NOTE) || (f == FIELD_INST)) || (f == FIELD_VOL)) ||
               (f == FIELD_FX))
                  ? EMPTY
                  : 0));
        pattern_set(pat, row, track, f, value);
    }
}

bool pattern_empty(const Pattern *pat) {
    for (int row = 0; (row < ROWS_PER_PATTERN); (row++)) {
        for (int track = 0; (track < TRACKS); (track++)) {
            if ((pattern_get(pat, row, track, FIELD_NOTE) != EMPTY))
                return false;
            if ((pattern_get(pat, row, track, FIELD_INST) != EMPTY))
                return false;
            if ((pattern_get(pat, row, track, FIELD_VOL) != EMPTY))
                return false;
            if ((pattern_get(pat, row, track, FIELD_FX) != EMPTY))
                return false;
        }
    }
    return true;
}
