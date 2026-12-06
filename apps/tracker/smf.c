// SGT <-> SMF conversion for the SGX tracker (2026-10-29).
//
// The tracker has four tracks and a fixed 64-row pattern grid.  The SMF
// exporter writes a format-0 file with a 480 tick/quarter division; one SGT
// tick is 20 SMF ticks (24 SGT ticks per quarter).  A row is speed SGT ticks.
// Notes, instrument changes, volume (CC7) and tempo are converted.  The
// tracker's tick-based effects (A/P/Q/H/C) are not represented in SMF.
//
// The importer quantises SMF events to 16th-note rows (division / 4) and
// creates consecutive 64-row patterns.  MIDI channel 9 (drums) maps to track
// 4 with the NOISE instrument; channels 0..3 map to the four tracks, other
// channels are folded by channel % 4.  Program 127 is used as the NOISE marker
// on a non-drum channel.
#include "tracker.h"

#include <stdio.h>
#include <string.h>

#define SMF_DIV 480u
#define SMF_ROW_TICKS(s)                                                       \
    ((uint32_t)(s) * (SMF_DIV / 24u)) // 20 ticks per SGT tick
#define SMF_MAX_ROWS (MAX_PATTERNS * ROWS_PER_PATTERN)

static bool fail(char *err, size_t errlen, const char *text) {
    if ((err && errlen))
        snprintf(err, errlen, "%s", text);
    return false;
}

static uint32_t rd32(const uint8_t *p) {
    return ((((((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)) |
              ((uint32_t)p[2] << 8)) |
             p[3]));
}

static bool read_vlq(const uint8_t **pp, const uint8_t *end, uint32_t *out) {
    uint32_t v = 0;
    for (unsigned i = 0; (i < 4); (i++)) {
        if (((*pp) >= end))
            return false;
        const uint8_t c = (*((*pp)++));
        v = (((v << 7) | (c & 0x7Fu)));
        if ((!(c & 0x80u))) {
            *out = v;
            return true;
        }
    }
    return false;
}

static int program_to_inst(unsigned prog) {
    if ((prog == 127u))
        return 8;            // NOISE marker
    return (int)(prog % 8u); // eight WT presets (8 is the noise marker)
}

static uint8_t vol127_to_cell(unsigned v) {
    return (uint8_t)(((v * 64u) + 63u) / 127u);
}

static uint8_t cell_to_vol127(unsigned v) {
    return (uint8_t)(((v * 127u) + 32u) / 64u);
}

// ---------------------------------------------------------------------------
// SMF -> SGT
// ---------------------------------------------------------------------------
bool smf_to_song(const uint8_t *data, size_t len, Song *out, char *err,
                 size_t errlen) {
    if (((!data) || (len < 14)))
        return fail(err, errlen, "not a standard MIDI file (no MThd)");
    if ((memcmp(data, "MThd", 4) != 0))
        return fail(err, errlen, "not a standard MIDI file (no MThd)");
    const uint32_t hlen = rd32((data + 4));
    if (((hlen < 6) || ((8u + hlen) > len)))
        return fail(err, errlen, "broken MThd");
    const unsigned fmt = ((((unsigned)data[8] << 8) | data[9]));
    const unsigned ntrk = ((((unsigned)data[10] << 8) | data[11]));
    const unsigned div = ((((unsigned)data[12] << 8) | data[13]));
    if ((fmt > 1u))
        return fail(err, errlen,
                    "SMF format 2 is not supported (0 and 1 only)");
    if (((!div) || (div & 0x8000u)))
        return fail(err, errlen, "SMPTE time division is not supported");
    if ((ntrk < 1u))
        return fail(err, errlen, "no tracks");

    static Song tmp;
    song_init((&tmp));
    song_clear_patterns((&tmp));
    song_set_title((&tmp), "MIDI IMPORT");
    tmp.bpm = DEFAULT_BPM;
    tmp.speed = DEFAULT_SPEED;
    const uint32_t row_ticks = (((div / 4u) ? (div / 4u) : 1u));
    bool tempo_seen = false;
    uint32_t pos = ((8u + hlen));

    for (unsigned ti = 0; (ti < ntrk); (ti++)) {
        if (((pos + 8u) > len))
            return fail(err, errlen, "a track is broken (MTrk)");
        if ((memcmp((data + pos), "MTrk", 4) != 0))
            return fail(err, errlen, "a track is broken (MTrk)");
        const uint32_t tlen = rd32(((data + pos) + 4));
        if ((((pos + 8u) + tlen) > len))
            return fail(err, errlen, "a track is broken (MTrk)");
        const uint8_t *pp = (((data + pos) + 8u));
        const uint8_t *end = ((pp + tlen));
        pos += ((8u + tlen));

        uint8_t run = 0;
        uint32_t tick = 0;
        uint8_t prog[16] = {0}, vol[16];
        int note[16];
        memset(vol, 127, sizeof vol);
        for (int c = 0; (c < 16); (c++))
            note[c] = -1;

        while ((pp < end)) {
            uint32_t dt;
            if ((!read_vlq((&pp), end, (&dt))))
                return fail(err, errlen, "broken delta time");
            tick += dt;
            if ((pp >= end))
                break;
            uint8_t st = (*(pp++));
            if ((st < 0x80u)) {
                if ((!run))
                    return fail(err, errlen, "broken running status");
                pp--;
                st = run;
            } else if ((st < 0xF0u))
                run = st;

            if ((st == 0xFFu)) {
                if ((pp >= end))
                    return fail(err, errlen, "broken meta event");
                const uint8_t ty = (*(pp++));
                uint32_t l;
                if (((!read_vlq((&pp), end, (&l))) ||
                     ((uint32_t)(end - pp) < l)))
                    return fail(err, errlen, "broken meta event");
                if ((ty == 0x2Fu))
                    break;
                if ((((ty == 0x51u) && (l == 3u)) &&
                     ((pp[0] + pp[1]) + pp[2]))) {
                    const uint32_t tempo =
                        (((((uint32_t)pp[0] << 16) | ((uint32_t)pp[1] << 8)) |
                          pp[2]));
                    if ((!tempo_seen)) {
                        int bpm = (int)((60000000u + (tempo / 2u)) / tempo);
                        tmp.bpm = (uint8_t)util_clamp(bpm, MIN_BPM, MAX_BPM);
                        tempo_seen = true;
                    }
                }
                pp += l;
                continue;
            }
            if (((st == 0xF0u) || (st == 0xF7u))) {
                uint32_t l;
                if (((!read_vlq((&pp), end, (&l))) ||
                     ((uint32_t)(end - pp) < l)))
                    return fail(err, errlen, "broken sysex event");
                pp += l;
                continue;
            }

            const unsigned hi = ((st & 0xF0u)), ch = ((st & 0x0Fu));
            const unsigned n = ((((hi == 0xC0u) || (hi == 0xD0u)) ? 1u : 2u));
            if (((uint32_t)(end - pp) < n))
                return fail(err, errlen, "broken channel event");
            const unsigned a = ((pp[0] & 0x7Fu)),
                           b = (((n > 1u) ? (pp[1] & 0x7Fu) : 0u));
            pp += n;

            if ((hi == 0xC0u)) {
                prog[ch] = (uint8_t)a;
                continue;
            }
            if ((hi == 0xB0u)) {
                if ((a == 7u))
                    vol[ch] = (uint8_t)b;
                continue;
            }
            if (((hi != 0x90u) && (hi != 0x80u)))
                continue; // pitch bend / aftertouch are not imported

            const uint32_t row = ((tick / row_ticks));
            if ((row >= SMF_MAX_ROWS))
                continue;
            const unsigned pat_i = ((row / ROWS_PER_PATTERN));
            const unsigned r = ((row % ROWS_PER_PATTERN));
            const int tr = (((ch == 9u) ? 3 : (int)(ch % 4u)));
            Pattern *pat = song_ensure_pattern((&tmp), (int)pat_i);
            if ((!pat))
                continue;
            if (((hi == 0x80u) || ((hi == 0x90u) && (b == 0u)))) {
                if ((note[ch] == (int)a)) {
                    pattern_set(pat, (int)r, tr, FIELD_NOTE, NOTE_OFF);
                    pattern_set(pat, (int)r, tr, FIELD_INST, EMPTY);
                    pattern_set(pat, (int)r, tr, FIELD_VOL, EMPTY);
                    note[ch] = -1;
                }
                continue;
            }
            int inst = (((ch == 9u) ? 8 : program_to_inst(prog[ch])));
            if ((inst < 0))
                inst = 0;
            if ((inst >= INSTRUMENT_COUNT))
                inst = ((INSTRUMENT_COUNT - 1));
            pattern_set(pat, (int)r, tr, FIELD_NOTE, (uint8_t)a);
            pattern_set(pat, (int)r, tr, FIELD_INST, (uint8_t)inst);
            pattern_set(pat, (int)r, tr, FIELD_VOL, vol127_to_cell(vol[ch]));
            pattern_set(pat, (int)r, tr, FIELD_FX, EMPTY);
            pattern_set(pat, (int)r, tr, FIELD_PARAM, 0);
            note[ch] = (int)a;
        }
    }

    int last = 0;
    for (int i = 0; (i < MAX_PATTERNS); (i++))
        if (tmp.pattern_used[i])
            last = i;
    song_ensure_pattern((&tmp), 0);
    uint8_t order[MAX_ORDER];
    for (int i = 0; ((i <= last) && (i < MAX_ORDER)); (i++))
        order[i] = (uint8_t)i;
    song_replace_order((&tmp), order, (last + 1));
    song_normalize((&tmp));
    if (out)
        *out = tmp;
    return true;
}

// ---------------------------------------------------------------------------
// SGT -> SMF
// ---------------------------------------------------------------------------
typedef struct {
    uint8_t *p;
    size_t cap, pos;
    uint32_t last_tick;
} wr_t;

static bool wb(wr_t *w, const void *p, size_t n) {
    if (((w->pos + n) > w->cap))
        return false;
    memcpy((w->p + w->pos), p, n);
    w->pos += n;
    return true;
}

static bool w1(wr_t *w, uint8_t v) {
    return wb(w, (&v), 1);
}

static bool wvlq(wr_t *w, uint32_t v) {
    uint8_t b[5];
    unsigned n = 0;
    b[(n++)] = (uint8_t)(v & 0x7Fu);
    while (((v >>= 7) != 0))
        b[(n++)] = (uint8_t)(0x80u | (v & 0x7Fu));
    while (n)
        if ((!w1(w, b[(--n)])))
            return false;
    return true;
}

static bool wdelta(wr_t *w, uint32_t tick) {
    if ((tick < w->last_tick))
        return false;
    const bool ok = wvlq(w, (tick - w->last_tick));
    w->last_tick = tick;
    return ok;
}

static bool wevent(wr_t *w, uint32_t tick, const uint8_t *ev, size_t n) {
    return ((wdelta(w, tick) && wb(w, ev, n)));
}

static bool tempo_event(wr_t *w, uint32_t tick, int bpm) {
    bpm = util_clamp(bpm, MIN_BPM, MAX_BPM);
    const uint32_t tempo = ((60000000u / (uint32_t)bpm));
    const uint8_t ev[6] = {0xFF,
                           0x51,
                           0x03,
                           (uint8_t)(tempo >> 16),
                           (uint8_t)(tempo >> 8),
                           (uint8_t)tempo};
    return wevent(w, tick, ev, sizeof ev);
}

static bool note_off_event(wr_t *w, uint32_t tick, unsigned ch, unsigned note) {
    const uint8_t ev[3] = {(uint8_t)(0x80u | (ch & 15u)),
                           (uint8_t)(note & 127u), 0};
    return wevent(w, tick, ev, sizeof ev);
}

static bool note_on_event(wr_t *w, uint32_t tick, unsigned ch, unsigned note,
                          unsigned vel) {
    const uint8_t ev[3] = {(uint8_t)(0x90u | (ch & 15u)),
                           (uint8_t)(note & 127u), (uint8_t)(vel & 127u)};
    return wevent(w, tick, ev, sizeof ev);
}

static bool program_event(wr_t *w, uint32_t tick, unsigned ch, unsigned prog) {
    const uint8_t ev[2] = {(uint8_t)(0xC0u | (ch & 15u)),
                           (uint8_t)(prog & 127u)};
    return wevent(w, tick, ev, sizeof ev);
}

static bool cc7_event(wr_t *w, uint32_t tick, unsigned ch, unsigned v) {
    const uint8_t ev[3] = {(uint8_t)(0xB0u | (ch & 15u)), 7,
                           (uint8_t)(v & 127u)};
    return wevent(w, tick, ev, sizeof ev);
}

bool song_to_smf(const Song *song, uint8_t *out, size_t cap, size_t *out_len,
                 char *err, size_t errlen) {
    if ((((!song) || (!out)) || (cap < 22u)))
        return fail(err, errlen, "SMF output is too small");
    static const uint8_t hdr[14] = {'M',
                                    'T',
                                    'h',
                                    'd',
                                    0,
                                    0,
                                    0,
                                    6,
                                    0,
                                    0,
                                    0,
                                    1,
                                    (uint8_t)(SMF_DIV >> 8),
                                    (uint8_t)SMF_DIV};
    memcpy(out, hdr, sizeof hdr);
    memcpy((out + 14), "MTrk", 4);
    wr_t w = {.p = out, .cap = cap, .pos = 22u, .last_tick = 0};
    int speed = ((song->speed ? song->speed : DEFAULT_SPEED));
    int bpm = ((song->bpm ? song->bpm : DEFAULT_BPM));
    int cur_bpm = -1;
    int active_ch[TRACKS] = {-1, -1, -1, -1};
    int active_note[TRACKS] = {-1, -1, -1, -1};
    int cur_inst[TRACKS] = {-1, -1, -1, -1};
    int cur_vol[TRACKS] = {-1, -1, -1, -1};
    int cur_ch[TRACKS] = {-1, -1, -1, -1};
    uint32_t tick = 0;

    if ((!tempo_event((&w), 0, bpm)))
        return fail(err, errlen, "SMF output is too large");
    cur_bpm = bpm;
    const int order_len = (((song->order_len > 0) ? song->order_len : 1));
    for (int oi = 0; (oi < order_len); (oi++)) {
        const int pi = song->order[oi];
        if ((((pi < 0) || (pi >= MAX_PATTERNS)) || (!song->pattern_used[pi])))
            continue;
        const Pattern *pat = (&song->patterns[pi]);
        for (int r = 0; (r < ROWS_PER_PATTERN); (r++)) {
            // F (speed/BPM) applies at the start of the row.
            for (int tr = 0; (tr < TRACKS); (tr++)) {
                if ((pattern_get(pat, r, tr, FIELD_FX) != 'F'))
                    continue;
                const int prm = pattern_get(pat, r, tr, FIELD_PARAM);
                if ((prm <= 0))
                    continue;
                if ((prm < 0x20))
                    speed = util_clamp(prm, MIN_SPEED, MAX_SPEED);
                else {
                    bpm = util_clamp(prm, MIN_BPM, MAX_BPM);
                    if ((bpm != cur_bpm)) {
                        if ((!tempo_event((&w), tick, bpm)))
                            return fail(err, errlen, "SMF output is too large");
                        cur_bpm = bpm;
                    }
                }
            }
            for (int tr = 0; (tr < TRACKS); (tr++)) {
                const int note = pattern_get(pat, r, tr, FIELD_NOTE);
                const int inst = pattern_get(pat, r, tr, FIELD_INST);
                const int vol = pattern_get(pat, r, tr, FIELD_VOL);
                const int fx = pattern_get(pat, r, tr, FIELD_FX);
                const int prm = pattern_get(pat, r, tr, FIELD_PARAM);
                if ((note == NOTE_OFF)) {
                    if ((active_note[tr] >= 0)) {
                        if ((!note_off_event((&w), tick,
                                             (unsigned)active_ch[tr],
                                             (unsigned)active_note[tr])))
                            return fail(err, errlen, "SMF output is too large");
                        active_note[tr] = -1;
                        active_ch[tr] = -1;
                    }
                    continue;
                }
                if (((note == NOTE_EMPTY) || (note > 127)))
                    continue;
                const int use_inst =
                    ((((inst != EMPTY) && (inst < INSTRUMENT_COUNT))
                          ? inst
                          : ((cur_inst[tr] >= 0) ? cur_inst[tr] : 0)));
                const unsigned ch = (((use_inst == 8) ? 9u : (unsigned)tr));
                if ((cur_ch[tr] != (int)ch))
                    cur_inst[tr] = ((cur_vol[tr] = -1));
                if ((active_note[tr] >= 0)) {
                    if ((!note_off_event((&w), tick, (unsigned)active_ch[tr],
                                         (unsigned)active_note[tr])))
                        return fail(err, errlen, "SMF output is too large");
                    active_note[tr] = -1;
                }
                if ((cur_inst[tr] != use_inst)) {
                    const unsigned prog =
                        (((use_inst == 8) ? 127u : (unsigned)use_inst));
                    if ((!program_event((&w), tick, ch, prog)))
                        return fail(err, errlen, "SMF output is too large");
                    cur_inst[tr] = use_inst;
                }
                const int cc =
                    (((fx == 'D') ? util_clamp(prm, 0, 127)
                                  : ((vol != EMPTY)
                                         ? (int)cell_to_vol127(
                                               (unsigned)util_clamp(vol, 0, 64))
                                         : INSTRUMENTS[use_inst].volume)));
                if ((cc != cur_vol[tr])) {
                    if ((!cc7_event((&w), tick, ch,
                                    (unsigned)util_clamp(cc, 0, 127))))
                        return fail(err, errlen, "SMF output is too large");
                    cur_vol[tr] = cc;
                }
                if ((!note_on_event((&w), tick, ch, (unsigned)note, 100)))
                    return fail(err, errlen, "SMF output is too large");
                active_note[tr] = note;
                active_ch[tr] = (int)ch;
                cur_ch[tr] = (int)ch;
            }
            tick += SMF_ROW_TICKS(speed);
            if ((tick > 0x0FFFFFFFu))
                return fail(err, errlen, "the song is too long for SMF");
        }
    }
    for (int tr = 0; (tr < TRACKS); (tr++)) {
        if ((active_note[tr] < 0))
            continue;
        if ((!note_off_event((&w), tick, (unsigned)active_ch[tr],
                             (unsigned)active_note[tr])))
            return fail(err, errlen, "SMF output is too large");
    }
    {
        const uint8_t end[3] = {0xFF, 0x2F, 0x00};
        if ((!wevent((&w), tick, end, sizeof end)))
            return fail(err, errlen, "SMF output is too large");
    }
    const uint32_t body = (uint32_t)(w.pos - 22u);
    out[18] = (uint8_t)(body >> 24);
    out[19] = (uint8_t)(body >> 16);
    out[20] = (uint8_t)(body >> 8);
    out[21] = (uint8_t)body;
    if (out_len)
        *out_len = w.pos;
    return true;
}
