// Sequencer, channel state, and effects.
#include "tracker.h"

#include <string.h>

static double note_hz[128];
static bool note_hz_ready;

double player_note_hz(int note) {
    if ((!note_hz_ready)) {
        double hz = 8.175798915643707;
        for (int i = 0; (i < 128); (i++)) {
            note_hz[i] = hz;
            hz *= 1.0594630943592953;
        }
        note_hz_ready = true;
    }
    return note_hz[util_clamp(note, 0, 127)];
}

void player_init(Player *player, Song *song) {
    memset(player, 0, sizeof *player);
    player->song = song;
    player->mode = PLAYER_MODE_PATTERN;
    player->playing = false;
    player->speed = DEFAULT_SPEED;
    player->bpm = DEFAULT_BPM;
    player_reset_channels(player);
}

void player_reset_channels(Player *player) {
    for (int ch = 0; (ch < TRACKS); (ch++)) {
        player->ch_note[ch] = -1;
        player->ch_inst[ch] = 0;
        player->ch_vol[ch] = 0;
        player->ch_bend[ch] = 0;
        player->row_fx[ch].kind = FX_NONE;
        player->row_fx[ch].prm = 0;
        player->ch_cut[ch] = -1;
    }
}

int player_channel_note(const Player *player, int ch) {
    if (((ch < 0) || (ch >= TRACKS)))
        return -1;
    return player->ch_note[ch];
}

int player_channel_volume(const Player *player, int ch) {
    if (((ch < 0) || (ch >= TRACKS)))
        return 0;
    return player->ch_vol[ch];
}

int player_channel_bend(const Player *player, int ch) {
    if (((ch < 0) || (ch >= TRACKS)))
        return 0;
    return player->ch_bend[ch];
}

void player_play_song(Player *player, Song *song, int order_pos,
                      int start_row) {
    if ((!song))
        return;
    player->song = song;
    player->mode = PLAYER_MODE_SONG;
    player->order_pos = util_clamp(order_pos, 0, (song->order_len - 1));
    player->pattern_index = song_order_pattern(song, player->order_pos);
    player_start_play(player, start_row);
}

void player_play_pattern(Player *player, Song *song, int pattern_index,
                         int start_row) {
    if ((!song))
        return;
    player->song = song;
    player->mode = PLAYER_MODE_PATTERN;
    player->pattern_index = util_clamp(pattern_index, 0, (MAX_PATTERNS - 1));
    player->order_pos = 0;
    player_start_play(player, start_row);
}

void player_start_play(Player *player, int start_row) {
    if ((!player->song))
        return;
    player->playing = true;
    player->row = util_clamp(start_row, 0, (ROWS_PER_PATTERN - 1));
    player->tick = 0;
    player->acc = 0;
    player->has_last_now = false;
    player->last_now = 0;
    player->speed = player->song->speed;
    player->bpm = player->song->bpm;
    audio_all_off();
    player_reset_channels(player);
    player_trigger_row(player);
}

void player_stop(Player *player) {
    player->playing = false;
    player->has_last_now = false;
    player->acc = 0;
    audio_all_off();
    for (int ch = 0; (ch < TRACKS); (ch++)) {
        player->row_fx[ch].kind = FX_NONE;
        player->row_fx[ch].prm = 0;
        player->ch_cut[ch] = -1;
        player->ch_note[ch] = -1;
        player->ch_vol[ch] = 0;
    }
}

int player_tick_milli(const Player *player) {
    if ((player->bpm <= 0))
        return 1000000;
    return ((2500000 / player->bpm));
}

void player_update(Player *player, int now_ms) {
    if ((!player->playing))
        return;
    const int now = now_ms;
    if ((!player->has_last_now)) {
        player->last_now = now;
        player->has_last_now = true;
        return;
    }
    int dt = ((now - player->last_now));
    player->last_now = now;
    if ((dt <= 0))
        return;
    // Do not replay minutes of music after a long pause or a debugger stop.
    if ((dt > 1000))
        dt = 1000;
    player->acc += ((dt * 1000));
    int guard = 0;
    while (((player->playing && (player->acc >= player_tick_milli(player))) &&
            (guard < 512))) {
        player->acc -= player_tick_milli(player);
        player_advance_tick(player);
        guard++;
    }
}

void player_advance_tick(Player *player) {
    player->tick++;
    if ((player->tick >= player->speed)) {
        player->tick = 0;
        player_advance_row(player);
        player_trigger_row(player);
    } else {
        player_apply_tick_effects(player);
    }
}

void player_advance_row(Player *player) {
    if (((player->row + 1) < ROWS_PER_PATTERN)) {
        player->row++;
    } else {
        player->row = 0;
        if ((player->mode == PLAYER_MODE_SONG)) {
            player->order_pos++;
            if ((player->order_pos >= player->song->order_len))
                player->order_pos = 0;
            player->pattern_index =
                song_order_pattern(player->song, player->order_pos);
        }
    }
}

void player_trigger_row(Player *player) {
    Pattern *pat = song_ensure_pattern(player->song, player->pattern_index);
    if ((!pat))
        return;

    for (int ch = 0; (ch < TRACKS); (ch++)) {
        const RowFx prev_fx = player->row_fx[ch];
        player->row_fx[ch].kind = FX_NONE;
        player->row_fx[ch].prm = 0;
        player->ch_cut[ch] = -1;

        const int note = pattern_get(pat, player->row, ch, FIELD_NOTE);
        const int inst = pattern_get(pat, player->row, ch, FIELD_INST);
        const int vol = pattern_get(pat, player->row, ch, FIELD_VOL);
        const int fx = pattern_get(pat, player->row, ch, FIELD_FX);
        const int prm = pattern_get(pat, player->row, ch, FIELD_PARAM);

        if (((inst != EMPTY) && (inst < INSTRUMENT_COUNT))) {
            player->ch_inst[ch] = inst;
        }

        if ((note == NOTE_OFF)) {
            audio_note_off(ch);
            player->ch_note[ch] = -1;
            player->ch_bend[ch] = 0;
            audio_bend(ch, 0, 2);
        } else if (((note != EMPTY) && (note <= 127))) {
            int ins_index = player->ch_inst[ch];
            ins_index = util_clamp(ins_index, 0, (INSTRUMENT_COUNT - 1));
            const Instrument *ins = (&INSTRUMENTS[ins_index]);
            audio_configure(ch, ins);
            if ((vol != EMPTY)) {
                player->ch_vol[ch] = player_volume_to_127(vol);
            } else {
                player->ch_vol[ch] = ins->volume;
            }
            audio_volume(ch, player->ch_vol[ch]);
            audio_note_on(ch, note, 100);
            player->ch_note[ch] = note;
            player->ch_bend[ch] = 0;
            audio_bend(ch, 0, 2);
        } else if ((vol != EMPTY)) {
            player->ch_vol[ch] = player_volume_to_127(vol);
            audio_volume(ch, player->ch_vol[ch]);
        }

        player_process_effect(player, ch, fx, prm);

        // Arpeggio is row-local.  If the previous row was arpeggiating but
        // this row does not, put the channel back on its base note.
        if ((prev_fx.kind == FX_ARP)) {
            const RowFx *current = (&player->row_fx[ch]);
            if (((current->kind != FX_ARP) && (player->ch_note[ch] >= 0))) {
                audio_freq(ch, player_note_hz(player->ch_note[ch]));
            }
        }
    }

    player_apply_tick_effects(player);
}

int player_volume_to_127(int v) {
    if ((v >= 64))
        return 127;
    if ((v < 0))
        v = 0;
    return ((((v * 127) + 32) / 64));
}

void player_process_effect(Player *player, int ch, int fx, int prm) {
    if ((((fx == EMPTY) || (fx < 65)) || (fx > 90)))
        return;
    switch (fx) {
    case 65: // Axy volume slide
        player->row_fx[ch].kind = FX_VOL;
        player->row_fx[ch].prm = prm;
        break;
    case 67: // Cxx note cut
        player->ch_cut[ch] = prm;
        break;
    case 68: { // Dxx set volume
        int v = prm;
        if ((v > 127))
            v = 127;
        player->ch_vol[ch] = v;
        audio_volume(ch, v);
        break;
    }
    case 70: // Fxx speed / BPM
        if ((prm > 0)) {
            if ((prm < 0x20)) {
                player->speed = util_clamp(prm, MIN_SPEED, MAX_SPEED);
            } else {
                player->bpm = util_clamp(prm, MIN_BPM, MAX_BPM);
            }
        }
        break;
    case 72: // Hxy arpeggio
        player->row_fx[ch].kind = FX_ARP;
        player->row_fx[ch].prm = prm;
        break;
    case 80: // Pxx pitch slide up
        player->row_fx[ch].kind = FX_UP;
        player->row_fx[ch].prm = prm;
        break;
    case 81: // Qxx pitch slide down
        player->row_fx[ch].kind = FX_DOWN;
        player->row_fx[ch].prm = prm;
        break;
    default:
        break;
    }
}

void player_apply_tick_effects(Player *player) {
    for (int ch = 0; (ch < TRACKS); (ch++)) {
        RowFx *fx = (&player->row_fx[ch]);
        if ((fx->kind != FX_NONE)) {
            const int prm = fx->prm;
            if ((fx->kind == FX_VOL)) {
                if ((player->ch_note[ch] < 0)) {
                    fx->kind = FX_NONE;
                } else {
                    const int up = (((prm >> 4) & 15));
                    const int down = ((prm & 15));
                    player->ch_vol[ch] = util_clamp(
                        ((player->ch_vol[ch] + (up * 2)) - (down * 2)), 0, 127);
                    audio_volume(ch, player->ch_vol[ch]);
                }
            } else if ((fx->kind == FX_ARP)) {
                const int base = player->ch_note[ch];
                if ((base < 0)) {
                    fx->kind = FX_NONE;
                } else {
                    const int x = (((prm >> 4) & 15));
                    const int y = ((prm & 15));
                    int off = 0;
                    if (((player->tick % 3) == 1))
                        off = x;
                    if (((player->tick % 3) == 2))
                        off = y;
                    const int n = util_clamp((base + off), 0, 127);
                    audio_freq(ch, player_note_hz(n));
                }
            } else if (((fx->kind == FX_UP) || (fx->kind == FX_DOWN))) {
                if ((player->ch_note[ch] < 0)) {
                    fx->kind = FX_NONE;
                } else {
                    int delta = ((prm * 32));
                    if ((fx->kind == FX_DOWN))
                        delta = (-delta);
                    player->ch_bend[ch] =
                        util_clamp((player->ch_bend[ch] + delta), -8192, 8191);
                    audio_bend(ch, player->ch_bend[ch], 2);
                }
            }
        }

        const int cut = player->ch_cut[ch];
        if ((cut >= 0)) {
            if ((cut <= 0)) {
                audio_note_off(ch);
                player->ch_note[ch] = -1;
                player->ch_cut[ch] = -1;
                player->row_fx[ch].kind = FX_NONE;
            } else {
                player->ch_cut[ch] = ((cut - 1));
            }
        }
    }
}
