// Song state and the .SGT file format (version 1).
//
//   "SGTRK"        magic (5 bytes)
//   version        currently 1
//   bpm            32..255
//   speed          1..31 ticks per row
//   title length   0..32
//   title          ASCII
//   order length   1..128
//   order          pattern numbers
//   pattern count  1..64
//   repeated: pattern number, 1280 bytes of pattern data
//
// Only patterns that exist in memory are written.  Every order entry must
// refer to one of the written patterns.
#include "tracker.h"

#include <stdio.h>
#include <string.h>

static bool set_error(char *err, size_t errlen, const char *text) {
    if ((err && errlen)) {
        snprintf(err, errlen, "%s", text);
    }
    return false;
}

void song_init(Song *song) {
    memset(song, 0, sizeof *song);
    memcpy(song->title, "UNTITLED", 9);
    song->bpm = DEFAULT_BPM;
    song->speed = DEFAULT_SPEED;
    song->order_len = 1;
    song->order[0] = 0;
    song_ensure_pattern(song, 0);
}

void song_set_title(Song *song, const char *title) {
    util_clean_title((title ? title : ""), song->title, sizeof song->title);
}

void song_set_bpm(Song *song, int bpm) {
    song->bpm = (uint8_t)util_clamp(bpm, MIN_BPM, MAX_BPM);
}

void song_set_speed(Song *song, int speed) {
    song->speed = (uint8_t)util_clamp(speed, MIN_SPEED, MAX_SPEED);
}

void song_replace_order(Song *song, const uint8_t *order, int len) {
    if (((!order) || (len <= 0))) {
        song->order_len = 1;
        song->order[0] = 0;
        return;
    }
    if ((len > MAX_ORDER))
        len = MAX_ORDER;
    for (int i = 0; (i < len); (i++)) {
        song->order[i] = (uint8_t)util_clamp(order[i], 0, (MAX_PATTERNS - 1));
    }
    song->order_len = len;
}

void song_clear_patterns(Song *song) {
    for (int i = 0; (i < MAX_PATTERNS); (i++))
        song->pattern_used[i] = false;
}

Pattern *song_pattern(Song *song, int index, bool create) {
    if (((index < 0) || (index >= MAX_PATTERNS)))
        return NULL;
    if ((create && (!song->pattern_used[index]))) {
        pattern_init((&song->patterns[index]));
        song->pattern_used[index] = true;
    }
    return ((song->pattern_used[index] ? (&song->patterns[index]) : NULL));
}

Pattern *song_ensure_pattern(Song *song, int index) {
    return song_pattern(song, index, true);
}

void song_set_pattern(Song *song, int index, const Pattern *pat) {
    if ((((index < 0) || (index >= MAX_PATTERNS)) || (!pat)))
        return;
    song->patterns[index] = (*pat);
    song->pattern_used[index] = true;
}

int song_pattern_count(const Song *song) {
    int n = 0;
    for (int i = 0; (i < MAX_PATTERNS); (i++)) {
        if (song->pattern_used[i])
            n++;
    }
    return n;
}

int song_order_pattern(const Song *song, int pos) {
    if ((song->order_len <= 0))
        return 0;
    pos = util_clamp(pos, 0, (song->order_len - 1));
    return song->order[pos];
}

bool song_insert_order(Song *song, int pos) {
    if ((song->order_len >= MAX_ORDER))
        return false;
    if ((song->order_len <= 0))
        return false;
    pos = util_clamp(pos, 0, (song->order_len - 1));
    const uint8_t pat = song->order[pos];
    for (int i = song->order_len; (i > pos); (i--)) {
        song->order[i] = song->order[(i - 1)];
    }
    song->order[pos] = pat;
    song->order_len++;
    return true;
}

bool song_delete_order(Song *song, int pos) {
    if ((song->order_len <= 1))
        return false;
    pos = util_clamp(pos, 0, (song->order_len - 1));
    for (int i = pos; (i < (song->order_len - 1)); (i++)) {
        song->order[i] = song->order[(i + 1)];
    }
    song->order_len--;
    return true;
}

bool song_change_order_pattern(Song *song, int pos, int delta) {
    if (((pos < 0) || (pos >= song->order_len)))
        return false;
    const int old = song->order[pos];
    int nv = (((old + delta) % MAX_PATTERNS));
    if ((nv < 0))
        nv += MAX_PATTERNS;
    song->order[pos] = (uint8_t)nv;
    song_ensure_pattern(song, nv);
    return true;
}

void song_normalize(Song *song) {
    char title[MAX_TITLE + 1];
    util_clean_title(song->title, title, sizeof title);
    memcpy(song->title, title, sizeof song->title);
    song->bpm = (uint8_t)util_clamp(song->bpm, MIN_BPM, MAX_BPM);
    song->speed = (uint8_t)util_clamp(song->speed, MIN_SPEED, MAX_SPEED);
    if ((song->order_len <= 0)) {
        song->order_len = 1;
        song->order[0] = 0;
    }
    if ((song->order_len > MAX_ORDER))
        song->order_len = MAX_ORDER;
    for (int i = 0; (i < song->order_len); (i++)) {
        const int p = util_clamp(song->order[i], 0, (MAX_PATTERNS - 1));
        song->order[i] = (uint8_t)p;
        song_ensure_pattern(song, p);
    }
    song_ensure_pattern(song, 0);
}

static bool validate_pattern_bytes(const uint8_t *bytes, uint8_t version) {
    for (int i = 0; (i < PATTERN_BYTES); (i++)) {
        const uint8_t value = bytes[i];
        const int field = ((i % FIELDS_PER_CELL));
        bool ok;
        if ((field == FIELD_NOTE)) {
            ok = ((((value <= 127) || (value == NOTE_OFF)) ||
                   (value == NOTE_EMPTY)));
        } else if ((field == FIELD_INST)) {
            ok = (((value <= ((version >= 2) ? 8 : 7)) || (value == EMPTY)));
        } else if ((field == FIELD_VOL)) {
            ok = (((value <= 64) || (value == EMPTY)));
        } else if ((field == FIELD_FX)) {
            ok = (((value == EMPTY) || ((value >= 65) && (value <= 90))));
        } else {
            ok = true;
        }
        if ((!ok))
            return false;
    }
    return true;
}

bool song_to_bytes(Song *song, uint8_t *out, size_t cap, size_t *out_len,
                   char *err, size_t errlen) {
    song_normalize(song);
    size_t pos = 0;
    const char *title = song->title;
    const size_t title_len = strlen(title);

    // Worst case is 82155 bytes.
    if (((cap < 12) || (cap < (title_len + 13))))
        return set_error(err, errlen, "song is too large");
    if (((((((pos + 9) + title_len) + 1) + (size_t)song->order_len) + 1) >
         cap)) {
        return set_error(err, errlen, "song is too large");
    }

    uint8_t version = 1; // ノイズ（音色 8）を使う曲だけ v2
    for (int i = 0; (i < MAX_PATTERNS); (i++)) {
        if ((!song->pattern_used[i]))
            continue;
        for (int j = FIELD_INST; (j < PATTERN_BYTES); (j += FIELDS_PER_CELL)) {
            if ((song->patterns[i].data[j] == 8)) {
                version = 2;
                break;
            }
        }
        if ((version == 2))
            break;
    }
    memcpy((out + pos), "SGTRK", 5);
    pos += 5;
    out[(pos++)] = version;
    out[(pos++)] = song->bpm;
    out[(pos++)] = song->speed;
    out[(pos++)] = (uint8_t)title_len;
    memcpy((out + pos), title, title_len);
    pos += title_len;
    out[(pos++)] = (uint8_t)song->order_len;
    for (int i = 0; (i < song->order_len); (i++))
        out[(pos++)] = song->order[i];

    int used = 0;
    for (int i = 0; (i < MAX_PATTERNS); (i++)) {
        if (song->pattern_used[i])
            used++;
    }
    out[(pos++)] = (uint8_t)used;
    for (int i = 0; (i < MAX_PATTERNS); (i++)) {
        if ((!song->pattern_used[i]))
            continue;
        if ((((pos + 1) + PATTERN_BYTES) > cap)) {
            return set_error(err, errlen, "song is too large");
        }
        out[(pos++)] = (uint8_t)i;
        memcpy((out + pos), song->patterns[i].data, PATTERN_BYTES);
        pos += PATTERN_BYTES;
    }
    if (out_len)
        *out_len = pos;
    return true;
}

// Parsing uses a static Song so that a failed load never damages the caller's
// current song.  This is in .bss; it is much too large for the 16 KB stack.
static Song parse_song;

bool song_from_bytes(const uint8_t *data, size_t len, Song *out, char *err,
                     size_t errlen) {
    if (((!data) || (len < 12)))
        return set_error(err, errlen, "empty file");
    if ((memcmp(data, "SGTRK", 5) != 0))
        return set_error(err, errlen, "not an SGT file");

    size_t pos = 5;
    const uint8_t version = data[(pos++)];
    if (((version < 1) || (version > 2))) {
        char msg[48];
        snprintf(msg, sizeof msg, "unsupported version %u", (unsigned)version);
        return set_error(err, errlen, msg);
    }
    const uint8_t bpm = data[(pos++)];
    const uint8_t speed = data[(pos++)];
    if ((bpm < MIN_BPM))
        return set_error(err, errlen, "bad BPM");
    if (((speed < MIN_SPEED) || (speed > MAX_SPEED)))
        return set_error(err, errlen, "bad speed");

    const uint8_t title_len = data[(pos++)];
    if ((title_len > MAX_TITLE))
        return set_error(err, errlen, "bad title length");
    if (((pos + title_len) > len))
        return set_error(err, errlen, "truncated title");
    for (int i = 0; (i < title_len); (i++)) {
        if (((data[(pos + (size_t)i)] < 32) ||
             (data[(pos + (size_t)i)] > 126))) {
            return set_error(err, errlen, "bad character in title");
        }
    }
    const uint8_t *title = ((data + pos));
    pos += title_len;

    if ((pos >= len))
        return set_error(err, errlen, "truncated order");
    const uint8_t order_len = data[(pos++)];
    if (((order_len < 1) || (order_len > MAX_ORDER)))
        return set_error(err, errlen, "bad order length");
    if (((pos + order_len) > len))
        return set_error(err, errlen, "truncated order");
    uint8_t order[MAX_ORDER];
    for (int i = 0; (i < order_len); (i++)) {
        const uint8_t p = data[(pos++)];
        if ((p >= MAX_PATTERNS))
            return set_error(err, errlen, "bad pattern number in order");
        order[i] = p;
    }

    if ((pos >= len))
        return set_error(err, errlen, "truncated pattern list");
    const uint8_t pattern_count = data[(pos++)];
    if (((pattern_count < 1) || (pattern_count > MAX_PATTERNS))) {
        return set_error(err, errlen, "bad pattern count");
    }

    song_init((&parse_song));
    song_clear_patterns((&parse_song));
    memcpy(parse_song.title, title, title_len);
    parse_song.title[title_len] = '\0';
    parse_song.bpm = bpm;
    parse_song.speed = speed;
    song_replace_order((&parse_song), order, order_len);

    bool seen[MAX_PATTERNS];
    memset(seen, 0, sizeof seen);
    for (int i = 0; (i < pattern_count); (i++)) {
        if ((pos >= len))
            return set_error(err, errlen, "truncated pattern list");
        const uint8_t idx = data[(pos++)];
        if ((idx >= MAX_PATTERNS))
            return set_error(err, errlen, "bad pattern index");
        if (seen[idx])
            return set_error(err, errlen, "duplicate pattern");
        if (((pos + PATTERN_BYTES) > len))
            return set_error(err, errlen, "truncated pattern data");
        if ((!validate_pattern_bytes((data + pos), version))) {
            return set_error(err, errlen, "invalid pattern data");
        }
        pattern_init_data((&parse_song.patterns[idx]), (data + pos),
                          PATTERN_BYTES);
        parse_song.pattern_used[idx] = true;
        pos += PATTERN_BYTES;
        seen[idx] = true;
    }

    if ((pos != len))
        return set_error(err, errlen, "trailing data in file");
    for (int i = 0; (i < order_len); (i++)) {
        if ((!seen[order[i]]))
            return set_error(err, errlen, "order refers to a missing pattern");
    }

    if (out)
        *out = parse_song;
    return true;
}
