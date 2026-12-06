// Application state, input handling, editing, file actions, and dialogs.
// This is a direct port of src/70_app.rb (same messages and state transitions).
#include "tracker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_str(char *dst, size_t cap, const char *src) {
    if ((cap == 0))
        return;
    snprintf(dst, cap, "%s", (src ? src : ""));
}

static const char *safe_pwd(void) {
    if ((sgx && sgx->program_dir)) {
        const char *p = sgx->program_dir();
        if ((p && (p[0] != '\0')))
            return p;
    }
    return "A:/";
}

const char *app_tr(const char *s) {
    static char ring[4][192];
    static unsigned k;
    if ((!s))
        return "";
    if (((!sgx) || (!sgx->translate)))
        return s;
    char *b = ring[((k++) & 3u)];
    copy_str(b, sizeof ring[0], sgx->translate(s));
    return b;
}

void app_set_message(App *app, const char *text, bool error,
                     uint32_t duration) {
    copy_str(
        app->message, sizeof app->message,
        app_tr(text)); // translated here (a padded line is not a table key)
    app->message_error = error;
    app->message_until = ((app->now + duration));
    app->needs_draw = true;
}

void app_clear_message(App *app) {
    app->message[0] = '\0';
    app->message_until = 0;
    app->message_error = false;
    app->needs_draw = true;
}

void app_init(App *app, const Song *song, const char *work_dir) {
    memset(app, 0, sizeof *app);
    if (song)
        app->song = (*song);
    else
        song_init((&app->song));
    player_init((&app->player), (&app->song));

    app->running = true;
    app->mode = MODE_PATTERN;
    app->pattern = 0;
    app->order_pos = 0;
    app->row = 0;
    app->track = 0;
    app->field = 0;
    app->top_row = 0;
    app->octave = 4;
    app->instrument = 0;
    app->edit = true;
    app->follow = true;

    app->has_path = false;
    copy_str(app->file_dir, sizeof app->file_dir,
             ((work_dir && (work_dir[0] != '\0')) ? work_dir : safe_pwd()));
    copy_str(app->file_label, sizeof app->file_label, "(untitled)");
    app->dirty = false;
    app->undo_count = 0;

    app->help_page = 0;
    app->settings_field = 0;
    app->instr_sel = 0;
    copy_str(app->save_name, sizeof app->save_name, DEFAULT_SONG_FILE);
    copy_str(app->save_dir, sizeof app->save_dir, app->file_dir);
    copy_str(app->browser_dir, sizeof app->browser_dir, app->file_dir);
    app->browser_index = 0;
    app->browser_top = 0;
    app->browser_count = 0;
    app->browser_error[0] = '\0';
    app->confirm_text[0] = '\0';
    app->confirm_action = CONFIRM_NONE;
    app->confirm_return = MODE_PATTERN;
    app->pending_save_path[0] = '\0';
    app->has_pending_save = false;

    app->now = 0;
    copy_str(app->message, sizeof app->message, "Ready. Press F1 for help.");
    app->message_until = 0;
    app->message_error = false;
    app->preview_ch = -1;
    app->preview_until = 0;
    app->meter_until = 0;
    app->last_meter_draw = 0;
    app->needs_draw = true;
    app->last_play_key[0] = '\0';
}

// ---------------------------------------------------------------------------
// Main update / draw loop
// ---------------------------------------------------------------------------
static void ensure_visible(App *app) {
    if ((app->row < app->top_row))
        app->top_row = app->row;
    if ((app->row >= (app->top_row + VISIBLE_ROWS))) {
        app->top_row = (((app->row - VISIBLE_ROWS) + 1));
    }
    app->top_row =
        util_clamp(app->top_row, 0, (ROWS_PER_PATTERN - VISIBLE_ROWS));
}

static void make_play_key(const App *app, char *out, size_t cap) {
    if (app->player.playing) {
        snprintf(out, cap, "%d:%d:%d:%d:%d:%d", (int)app->player.mode,
                 app->player.order_pos, app->player.pattern_index,
                 app->player.row, app->player.speed, app->player.bpm);
    } else {
        copy_str(out, cap, "stopped");
    }
}

void app_tick(App *app, uint32_t now_ms) {
    app->now = now_ms;
    player_update((&app->player), (int)now_ms);

    if ((app->player.playing && app->follow)) {
        if ((app->player.mode == PLAYER_MODE_SONG))
            app->order_pos = app->player.order_pos;
        app->pattern = app->player.pattern_index;
        app->row = app->player.row;
        ensure_visible(app);
    }

    char play_key[80];
    make_play_key(app, play_key, sizeof play_key);
    if ((strcmp(play_key, app->last_play_key) != 0)) {
        copy_str(app->last_play_key, sizeof app->last_play_key, play_key);
        app->needs_draw = true;
    }

    if (((app->message_until > 0) && (app->now >= app->message_until))) {
        app->message[0] = '\0';
        app->message_until = 0;
        app->message_error = false;
        app->needs_draw = true;
    }

    if (((app->preview_ch >= 0) && (app->now >= app->preview_until))) {
        audio_note_off(app->preview_ch);
        app->preview_ch = -1;
        app->meter_until = ((app->now + 700));
        app->needs_draw = true;
    }

    if ((app->player.playing || (app->now < app->meter_until))) {
        if (((uint32_t)(app->now - app->last_meter_draw) >= 120)) {
            app->last_meter_draw = app->now;
            app->needs_draw = true;
        }
    }

    if (app->needs_draw) {
        ui_draw(app);
        app->needs_draw = false;
    }
}

// ---------------------------------------------------------------------------
// Navigation
// ---------------------------------------------------------------------------
static void break_follow(App *app) {
    if ((app->player.playing && app->follow)) {
        app->follow = false;
        app_set_message(app, "Follow OFF", false, 4200);
    }
}

static void move_row(App *app, int delta) {
    break_follow(app);
    app->row = util_clamp((app->row + delta), 0, (ROWS_PER_PATTERN - 1));
    ensure_visible(app);
}

static void move_field(App *app, int delta) {
    break_follow(app);
    const int total = ((TRACKS * FIELDS_PER_CELL));
    int pos = (((app->track * FIELDS_PER_CELL) + app->field));
    pos = (((pos + delta) % total));
    if ((pos < 0))
        pos += total;
    app->track = ((pos / FIELDS_PER_CELL));
    app->field = ((pos % FIELDS_PER_CELL));
}

static void change_octave(App *app, int delta) {
    app->octave = util_clamp((app->octave + delta), 0, 8);
    char msg[64];
    snprintf(msg, sizeof msg, app_tr("Octave %d"), app->octave);
    app_set_message(app, msg, false, 4200);
}

// ---------------------------------------------------------------------------
// Pattern editing
// ---------------------------------------------------------------------------
static Pattern *current_pattern(App *app) {
    return song_ensure_pattern((&app->song), app->pattern);
}

static void push_undo(App *app) {
    Pattern *pat = current_pattern(app);
    if ((app->undo_count >= UNDO_LIMIT)) {
        memmove((&app->undo[0]), (&app->undo[1]),
                (sizeof(UndoEntry) * (UNDO_LIMIT - 1)));
        app->undo_count = ((UNDO_LIMIT - 1));
    }
    UndoEntry *e = (&app->undo[(app->undo_count++)]);
    e->pattern_index = app->pattern;
    if (pat)
        memcpy(e->data, pat->data, PATTERN_BYTES);
    else
        memset(e->data, 0, PATTERN_BYTES);
    memcpy(e->order, app->song.order, sizeof e->order);
    e->order_len = app->song.order_len;
    e->order_pos = app->order_pos;
    e->row = app->row;
    e->track = app->track;
    e->field = app->field;
    e->top_row = app->top_row;
}

static void undo(App *app) {
    if ((app->undo_count <= 0)) {
        app_set_message(app, "Nothing to undo", false, 4200);
        return;
    }
    const UndoEntry *e = (&app->undo[(--app->undo_count)]);
    app->pattern = e->pattern_index;
    Pattern *pat = song_ensure_pattern((&app->song), app->pattern);
    if (pat)
        memcpy(pat->data, e->data, PATTERN_BYTES);
    song_replace_order((&app->song), e->order, e->order_len);
    app->order_pos = util_clamp(e->order_pos, 0, (app->song.order_len - 1));
    app->row = e->row;
    app->track = e->track;
    app->field = e->field;
    app->top_row = e->top_row;
    ensure_visible(app);
    app->dirty = true;
    app_set_message(app, "Undo", false, 4200);
}

static void advance_after_note(App *app) {
    break_follow(app);
    app->row++;
    if ((app->row >= ROWS_PER_PATTERN))
        app->row = 0;
    ensure_visible(app);
}

static int piano_low(int k) {
    switch (k) {
    case 'z':
        return 0;
    case 's':
        return 1;
    case 'x':
        return 2;
    case 'd':
        return 3;
    case 'c':
        return 4;
    case 'v':
        return 5;
    case 'g':
        return 6;
    case 'b':
        return 7;
    case 'h':
        return 8;
    case 'n':
        return 9;
    case 'j':
        return 10;
    case 'm':
        return 11;
    default:
        return -1;
    }
}

static int piano_high(int k) {
    switch (k) {
    case 'q':
        return 0;
    case '2':
        return 1;
    case 'w':
        return 2;
    case '3':
        return 3;
    case 'e':
        return 4;
    case 'r':
        return 5;
    case '5':
        return 6;
    case 't':
        return 7;
    case '6':
        return 8;
    case 'y':
        return 9;
    case '7':
        return 10;
    case 'u':
        return 11;
    default:
        return -1;
    }
}

static bool piano_key(int k, int *semi, int *octave_offset) {
    if (((k < 0) || (k > 127)))
        return false;
    int s = piano_low(k);
    if ((s >= 0)) {
        *semi = s;
        *octave_offset = 0;
        return true;
    }
    s = piano_high(k);
    if ((s >= 0)) {
        *semi = s;
        *octave_offset = 1;
        return true;
    }
    if (((k >= 'A') && (k <= 'Z'))) {
        const int lower = ((k + 32));
        s = piano_low(lower);
        if ((s >= 0)) {
            *semi = s;
            *octave_offset = 0;
            return true;
        }
        s = piano_high(lower);
        if ((s >= 0)) {
            *semi = s;
            *octave_offset = 1;
            return true;
        }
    }
    return false;
}

static void edit_note_key(App *app, int k) {
    if ((k == '1')) {
        push_undo(app);
        Pattern *pat = current_pattern(app);
        pattern_set(pat, app->row, app->track, FIELD_NOTE, NOTE_OFF);
        app->dirty = true;
        advance_after_note(app);
        app_set_message(app, "Note OFF", false, 4200);
        return;
    }
    if ((k == '0')) {
        app_clear_current_field(app);
        return;
    }

    int semi, oct;
    if ((!piano_key(k, (&semi), (&oct))))
        return;
    int note = (((((app->octave + 1) + oct) * 12) + semi));
    note = util_clamp(note, 0, 127);
    push_undo(app);
    Pattern *pat = current_pattern(app);
    pattern_set(pat, app->row, app->track, FIELD_NOTE, (uint8_t)note);
    pattern_set(pat, app->row, app->track, FIELD_INST,
                (uint8_t)app->instrument);
    app->dirty = true;
    if ((!app->player.playing)) {
        app_preview_note(app, app->track, note, app->instrument);
    }
    advance_after_note(app);
    char name[4];
    util_note_name(note, name);
    char msg[64];
    snprintf(msg, sizeof msg, app_tr("Note %s"), name);
    app_set_message(app, msg, false, 4200);
}

static void edit_instrument_key(App *app, int k) {
    if (((k >= '1') && (k <= '9'))) {
        push_undo(app);
        Pattern *pat = current_pattern(app);
        pattern_set(pat, app->row, app->track, FIELD_INST, (uint8_t)(k - '1'));
        app->dirty = true;
        char msg[64];
        snprintf(msg, sizeof msg, app_tr("Instrument %d"), (k - '0'));
        app_set_message(app, msg, false, 4200);
    } else if ((k == '0')) {
        app_clear_current_field(app);
    }
}

static void edit_volume_key(App *app, int k) {
    if (((k < '0') || (k > '9')))
        return;
    Pattern *pat = current_pattern(app);
    int old = pattern_get(pat, app->row, app->track, FIELD_VOL);
    if ((old == EMPTY))
        old = 0;
    int value = ((((old % 10) * 10) + (k - '0')));
    if ((value > 64))
        value = 64;
    push_undo(app);
    pattern_set(pat, app->row, app->track, FIELD_VOL, (uint8_t)value);
    app->dirty = true;
    char dec[3];
    util_dec2(value, dec);
    char msg[64];
    snprintf(msg, sizeof msg, app_tr("Volume %s"), dec);
    app_set_message(app, msg, false, 4200);
}

static void edit_effect_key(App *app, int k) {
    if ((k == '0')) {
        app_clear_current_field(app);
        return;
    }
    const int letter = util_upper_char(k);
    if (((letter < 'A') || (letter > 'Z')))
        return;
    push_undo(app);
    Pattern *pat = current_pattern(app);
    pattern_set(pat, app->row, app->track, FIELD_FX, (uint8_t)letter);
    app->dirty = true;
    char msg[64];
    snprintf(msg, sizeof msg, app_tr("Effect %c"), (char)letter);
    app_set_message(app, msg, false, 4200);
}

static void edit_param_key(App *app, int k) {
    const int hv = util_hex_value(k);
    if ((hv < 0))
        return;
    Pattern *pat = current_pattern(app);
    if ((pattern_get(pat, app->row, app->track, FIELD_FX) == EMPTY)) {
        app_set_message(app, "Set an effect letter first", false, 4200);
        return;
    }
    const int old = pattern_get(pat, app->row, app->track, FIELD_PARAM);
    const int value = ((((old & 0x0F) << 4) | hv));
    push_undo(app);
    pattern_set(pat, app->row, app->track, FIELD_PARAM, (uint8_t)value);
    app->dirty = true;
    char hex[3];
    util_hex2(value, hex);
    char msg[64];
    snprintf(msg, sizeof msg, app_tr("Parameter %s"), hex);
    app_set_message(app, msg, false, 4200);
}

static void handle_edit_key(App *app, int k) {
    if ((app->field == FIELD_NOTE))
        edit_note_key(app, k);
    else if ((app->field == FIELD_INST))
        edit_instrument_key(app, k);
    else if ((app->field == FIELD_VOL))
        edit_volume_key(app, k);
    else if ((app->field == FIELD_FX))
        edit_effect_key(app, k);
    else if ((app->field == FIELD_PARAM))
        edit_param_key(app, k);
}

void app_clear_current_field(App *app) {
    push_undo(app);
    Pattern *pat = current_pattern(app);
    switch (app->field) {
    case FIELD_FX:
        pattern_clear_field(pat, app->row, app->track, FIELD_FX);
        app_set_message(app, "Effect cleared", false, 4200);
        break;
    case FIELD_PARAM:
        pattern_clear_field(pat, app->row, app->track, FIELD_PARAM);
        app_set_message(app, "Parameter cleared", false, 4200);
        break;
    case FIELD_NOTE:
        pattern_clear_field(pat, app->row, app->track, FIELD_NOTE);
        if ((!app->player.playing))
            audio_note_off(app->track);
        app_set_message(app, "Note cleared", false, 4200);
        break;
    case FIELD_INST:
        pattern_clear_field(pat, app->row, app->track, FIELD_INST);
        app_set_message(app, "Instrument cleared", false, 4200);
        break;
    case FIELD_VOL:
        pattern_clear_field(pat, app->row, app->track, FIELD_VOL);
        app_set_message(app, "Volume cleared", false, 4200);
        break;
    default:
        break;
    }
    app->dirty = true;
}

// ---------------------------------------------------------------------------
// Order list
// ---------------------------------------------------------------------------
static void sync_pattern_from_order(App *app) {
    app->pattern = song_order_pattern((&app->song), app->order_pos);
    song_ensure_pattern((&app->song), app->pattern);
}

static void change_order(App *app, int delta) {
    break_follow(app);
    app->order_pos += delta;
    if ((app->order_pos >= app->song.order_len))
        app->order_pos = 0;
    if ((app->order_pos < 0))
        app->order_pos = ((app->song.order_len - 1));
    sync_pattern_from_order(app);
    app->needs_draw = true;
}

static void insert_order(App *app) {
    if ((app->song.order_len >= MAX_ORDER)) {
        app_set_message(app, "Order list is full", false, 4200);
        return;
    }
    break_follow(app);
    push_undo(app);
    song_insert_order((&app->song), app->order_pos);
    app->dirty = true;
    app_set_message(app, "Order inserted", false, 4200);
}

static void delete_order(App *app) {
    if ((app->song.order_len <= 1)) {
        app_set_message(app, "Cannot delete the last order", false, 4200);
        return;
    }
    break_follow(app);
    push_undo(app);
    song_delete_order((&app->song), app->order_pos);
    app->order_pos = util_clamp(app->order_pos, 0, (app->song.order_len - 1));
    sync_pattern_from_order(app);
    app->dirty = true;
    app_set_message(app, "Order deleted", false, 4200);
}

static void change_order_pattern(App *app, int delta) {
    break_follow(app);
    push_undo(app);
    song_change_order_pattern((&app->song), app->order_pos, delta);
    sync_pattern_from_order(app);
    app->dirty = true;
    char dec[3];
    util_dec2(app->pattern, dec);
    char msg[64];
    snprintf(msg, sizeof msg, app_tr("Pattern %s"), dec);
    app_set_message(app, msg, false, 4200);
}

// ---------------------------------------------------------------------------
// Preview
// ---------------------------------------------------------------------------
void app_preview_note(App *app, int ch, int note, int inst_index) {
    if (app->player.playing)
        return;
    if (((ch < 0) || (ch >= TRACKS)))
        return;
    if (((inst_index < 0) || (inst_index >= INSTRUMENT_COUNT)))
        return;
    if (((app->preview_ch >= 0) && (app->preview_ch != ch))) {
        audio_note_off(app->preview_ch);
    }
    const Instrument *ins = (&INSTRUMENTS[inst_index]);
    audio_configure(ch, ins);
    audio_volume(ch, ins->volume);
    audio_note_on(ch, note, 100);
    app->preview_ch = ch;
    app->preview_until = ((app->now + 360));
    app->meter_until = ((app->now + 1200));
    app->needs_draw = true;
}

static void preview_current_note(App *app) {
    Pattern *pat = current_pattern(app);
    int note = pattern_get(pat, app->row, app->track, FIELD_NOTE);
    int inst = pattern_get(pat, app->row, app->track, FIELD_INST);
    if ((inst == EMPTY))
        inst = app->instrument;
    inst = util_clamp(inst, 0, (INSTRUMENT_COUNT - 1));
    if ((note == NOTE_EMPTY)) {
        note = 60;
    } else if ((note == NOTE_OFF)) {
        if ((!app->player.playing))
            audio_note_off(app->track);
        return;
    }
    app_preview_note(app, app->track, note, inst);
}

static void cancel_preview(App *app) {
    if ((app->preview_ch >= 0)) {
        audio_note_off(app->preview_ch);
        app->preview_ch = -1;
    }
}

// ---------------------------------------------------------------------------
// Playback
// ---------------------------------------------------------------------------
static void play_song(App *app) {
    cancel_preview(app);
    player_play_song((&app->player), (&app->song), app->order_pos, 0);
    app->row = 0;
    app->pattern = app->player.pattern_index;
    ensure_visible(app);
    app->meter_until = ((app->now + 1800));
    app_set_message(app, "Playing song", false, 4200);
}

static void play_pattern(App *app) {
    cancel_preview(app);
    player_play_pattern((&app->player), (&app->song), app->pattern, 0);
    app->row = 0;
    ensure_visible(app);
    app->meter_until = ((app->now + 1800));
    char dec[3];
    util_dec2(app->pattern, dec);
    char msg[64];
    snprintf(msg, sizeof msg, app_tr("Playing pattern %s"), dec);
    app_set_message(app, msg, false, 4200);
}

static void stop_playback(App *app) {
    player_stop((&app->player));
    app->meter_until = ((app->now + 1000));
    app_set_message(app, "Stopped", false, 4200);
}

// ---------------------------------------------------------------------------
// File actions
// ---------------------------------------------------------------------------
static void ask_confirm(App *app, const char *text, ConfirmAction action,
                        AppMode return_mode) {
    copy_str(app->confirm_text, sizeof app->confirm_text,
             app_tr(text)); // translated before draw_confirm wraps it
    app->confirm_action = action;
    app->confirm_return = return_mode;
    app->mode = MODE_CONFIRM;
    app->needs_draw = true;
}

static void new_song(App *app) {
    cancel_preview(app);
    player_stop((&app->player));
    song_init((&app->song));
    player_init((&app->player), (&app->song));
    app->pattern = 0;
    app->order_pos = 0;
    app->row = 0;
    app->top_row = 0;
    app->track = 0;
    app->field = 0;
    app->undo_count = 0;
    app->has_path = false;
    app->path[0] = '\0';
    copy_str(app->file_label, sizeof app->file_label, "(untitled)");
    copy_str(app->file_dir, sizeof app->file_dir, safe_pwd());
    app->dirty = false;
    app->mode = MODE_PATTERN;
    app_set_message(app, "New song", false, 4200);
}

static void request_new(App *app) {
    if (app->dirty) {
        ask_confirm(app, "Discard unsaved changes and start a new song? (Y/N)",
                    CONFIRM_NEW_SONG, MODE_PATTERN);
    } else {
        new_song(app);
    }
}

static void open_save_as(App *app) {
    copy_str(app->save_dir, sizeof app->save_dir, app->file_dir);
    if ((!app->has_path)) {
        copy_str(app->save_name, sizeof app->save_name, DEFAULT_SONG_FILE);
    } else {
        path_basename(app->path, app->save_name, sizeof app->save_name);
    }
    app_clear_message(app);
    app->mode = MODE_SAVE;
    app->needs_draw = true;
}

static bool save_to(App *app, const char *path) {
    char err[128];
    if ((!storage_song_save((&app->song), path, err, sizeof err))) {
        app->mode = MODE_PATTERN;
        char msg[160];
        snprintf(msg, sizeof msg, app_tr("SAVE ERROR: %s"), app_tr(err));
        app_set_message(app, msg, true, 7000);
        return false;
    }
    copy_str(app->path, sizeof app->path, path);
    app->has_path = true;
    path_dirname(path, app->file_dir, sizeof app->file_dir);
    path_basename(path, app->file_label, sizeof app->file_label);
    app->dirty = false;
    app->mode = MODE_PATTERN;
    char msg[96];
    snprintf(msg, sizeof msg, app_tr("Saved %s"), app->file_label);
    app_set_message(app, msg, false, 4200);
    return true;
}

static void save_current(App *app) {
    if ((!app->has_path)) {
        open_save_as(app);
    } else {
        save_to(app, app->path);
    }
}

static void refresh_browser(App *app);

static void open_browser(App *app) {
    cancel_preview(app);
    player_stop((&app->player));
    copy_str(app->browser_dir, sizeof app->browser_dir, app->file_dir);
    refresh_browser(app);
    app->mode = MODE_OPEN;
    app->needs_draw = true;
}

bool app_load_song(App *app, const char *path) {
    char err[128];
    if ((!storage_song_load(path, (&app->song), err, sizeof err))) {
        app->mode = MODE_PATTERN;
        char msg[160];
        snprintf(msg, sizeof msg, app_tr("LOAD ERROR: %s"), app_tr(err));
        app_set_message(app, msg, true, 7000);
        return false;
    }
    cancel_preview(app);
    player_stop((&app->player));
    player_init((&app->player), (&app->song));
    copy_str(app->path, sizeof app->path, path);
    app->has_path = true;
    path_dirname(path, app->file_dir, sizeof app->file_dir);
    path_basename(path, app->file_label, sizeof app->file_label);
    app->pattern = song_order_pattern((&app->song), 0);
    app->order_pos = 0;
    app->row = 0;
    app->top_row = 0;
    app->track = 0;
    app->field = 0;
    app->undo_count = 0;
    app->dirty = false;
    app->mode = MODE_PATTERN;
    char msg[96];
    snprintf(msg, sizeof msg, app_tr("Loaded %s"), app->file_label);
    app_set_message(app, msg, false, 4200);
    return true;
}

static void request_open(App *app) {
    if (app->dirty) {
        ask_confirm(app, "Discard unsaved changes and open a song? (Y/N)",
                    CONFIRM_OPEN_SONG, MODE_PATTERN);
    } else {
        open_browser(app);
    }
}

static void quit_now(App *app) {
    cancel_preview(app);
    player_stop((&app->player));
    app->running = false;
}

static void request_quit(App *app) {
    if (app->dirty) {
        ask_confirm(app, "Discard unsaved changes and quit? (Y/N)",
                    CONFIRM_QUIT_NOW, MODE_PATTERN);
    } else {
        quit_now(app);
    }
}

static int browser_compare(const void *a, const void *b) {
    const BrowserEntry *ea = a;
    const BrowserEntry *eb = b;
    return strcmp(ea->name, eb->name);
}

static void browser_list_cb(const sgx_dirent_t *e, void *user) {
    App *app = user;
    if ((((!e) || (e->name_len == 0)) || (e->name[0] == '.')))
        return;
    if ((app->browser_count >= MAX_BROWSER_ENTRIES))
        return;
    if (((!e->is_dir) && (!util_name_has_song_ext(e->name, e->name_len))))
        return;

    BrowserEntry *be = (&app->browser_entries[app->browser_count]);
    size_t n = e->name_len;
    if ((n >= sizeof be->name))
        n = ((sizeof be->name - 1));
    memcpy(be->name, e->name, n);
    be->name[n] = '\0';
    path_join(be->path, sizeof be->path, app->browser_dir, be->name);
    be->is_dir = e->is_dir;
    be->slash = e->is_dir;
    app->browser_count++;
}

static void refresh_browser(App *app) {
    app->browser_count = 0;
    app->browser_error[0] = '\0';

    char parent[TRK_PATH_MAX];
    path_parent(app->browser_dir, parent, sizeof parent);
    if ((strcmp(parent, app->browser_dir) != 0)) {
        BrowserEntry *be = (&app->browser_entries[(app->browser_count++)]);
        copy_str(be->name, sizeof be->name, "..");
        copy_str(be->path, sizeof be->path, parent);
        be->is_dir = true;
        be->slash = false;
    }

    const int first = app->browser_count;
    const int rc = sgx->list(app->browser_dir, browser_list_cb, app);
    if ((rc != SGX_OK)) {
        copy_str(app->browser_error, sizeof app->browser_error,
                 storage_error(rc));
    }
    if ((app->browser_count > (first + 1))) {
        qsort((&app->browser_entries[first]),
              (size_t)(app->browser_count - first), sizeof(BrowserEntry),
              browser_compare);
    }
    app->browser_index = 0;
    app->browser_top = 0;
}

bool app_find_browser_entry(const App *app, const char *name, int *index) {
    for (int i = 0; (i < app->browser_count); (i++)) {
        if ((strcmp(app->browser_entries[i].name, name) == 0)) {
            if (index)
                *index = i;
            return true;
        }
    }
    if (index)
        *index = -1;
    return false;
}

int app_browser_page_size(void) {
    return 18;
}

static void browser_ensure_visible(App *app) {
    const int page = 18;
    if ((app->browser_index < app->browser_top)) {
        app->browser_top = app->browser_index;
    } else if ((app->browser_index >= (app->browser_top + page))) {
        app->browser_top = (((app->browser_index - page) + 1));
    }
    int max_top = ((app->browser_count - page));
    if ((max_top < 0))
        max_top = 0;
    app->browser_top = util_clamp(app->browser_top, 0, max_top);
}

// ---------------------------------------------------------------------------
// Modal key handling
// ---------------------------------------------------------------------------
static void open_help(App *app) {
    app->help_page = 0;
    app->mode = MODE_HELP;
    app->needs_draw = true;
}

static void handle_help_key(App *app, int k) {
    if (((k == KEY_F1) || (k == KEY_ENTER))) {
        app->mode = MODE_PATTERN;
    } else if ((((k == KEY_LEFT) || (k == KEY_UP)) || (k == KEY_PGUP))) {
        app->help_page--;
        if ((app->help_page < 0))
            app->help_page = 0;
    } else if ((((k == KEY_RIGHT) || (k == KEY_DOWN)) || (k == KEY_PGDN))) {
        app->help_page++;
        if ((app->help_page > 1))
            app->help_page = 1;
    } else if ((k == KEY_HOME)) {
        app->help_page = 0;
    } else if ((k == KEY_END)) {
        app->help_page = 1;
    }
}

static void open_settings(App *app) {
    app->settings_field = 0;
    app->mode = MODE_SETTINGS;
    app->needs_draw = true;
}

static void append_title(App *app, char ch) {
    const size_t len = strlen(app->song.title);
    if ((len >= MAX_TITLE))
        return;
    char title[MAX_TITLE + 2];
    copy_str(title, sizeof title, app->song.title);
    title[len] = ch;
    title[(len + 1)] = '\0';
    song_set_title((&app->song), title);
    app->dirty = true;
}

static void backspace_title(App *app) {
    const size_t len = strlen(app->song.title);
    if ((len == 0))
        return;
    app->song.title[(len - 1)] = '\0';
    app->dirty = true;
}

static void adjust_setting(App *app, int delta) {
    if ((app->settings_field == 1)) {
        song_set_bpm((&app->song), (app->song.bpm + delta));
        app->dirty = true;
        char msg[64];
        snprintf(msg, sizeof msg, app_tr("BPM %d"), app->song.bpm);
        app_set_message(app, msg, false, 4200);
    } else if ((app->settings_field == 2)) {
        song_set_speed((&app->song), (app->song.speed + delta));
        app->dirty = true;
        char msg[64];
        snprintf(msg, sizeof msg, app_tr("Speed %d"), app->song.speed);
        app_set_message(app, msg, false, 4200);
    }
}

static void handle_settings_key(App *app, int k) {
    if (((k == KEY_F2) || (k == KEY_ENTER))) {
        app->mode = MODE_PATTERN;
        app_set_message(app, "Song settings updated", false, 4200);
    } else if ((k == KEY_UP)) {
        app->settings_field--;
        if ((app->settings_field < 0))
            app->settings_field = 2;
    } else if ((k == KEY_DOWN)) {
        app->settings_field++;
        if ((app->settings_field > 2))
            app->settings_field = 0;
    } else if (((k == KEY_LEFT) || (k == KEY_RIGHT))) {
        adjust_setting(app, ((k == KEY_RIGHT) ? 1 : -1));
    } else if (((k == '+') || (k == '-'))) {
        if ((app->settings_field == 0))
            append_title(app, (char)k);
        else
            adjust_setting(app, ((k == '+') ? 5 : -5));
    } else if (((k == KEY_BS) || (k == KEY_DEL))) {
        if ((app->settings_field == 0))
            backspace_title(app);
    } else if ((util_printable(k) && (app->settings_field == 0))) {
        append_title(app, (char)k);
    }
}

static void open_instruments(App *app) {
    app->instr_sel = app->instrument;
    app->mode = MODE_INSTRUMENTS;
    app->needs_draw = true;
}

static void handle_instruments_key(App *app, int k) {
    if ((k == KEY_UP)) {
        app->instr_sel--;
        if ((app->instr_sel < 0))
            app->instr_sel = ((INSTRUMENT_COUNT - 1));
    } else if ((k == KEY_DOWN)) {
        app->instr_sel++;
        if ((app->instr_sel >= INSTRUMENT_COUNT))
            app->instr_sel = 0;
    } else if (((k >= '1') && (k <= '9'))) {
        app->instr_sel = ((k - '1'));
    } else if ((k == KEY_SPACE)) {
        app_preview_note(app, app->track, 60, app->instr_sel);
        char msg[64];
        snprintf(msg, sizeof msg, app_tr("Preview %s"),
                 INSTRUMENTS[app->instr_sel].name);
        app_set_message(app, msg, false, 4200);
    } else if ((k == KEY_ENTER)) {
        app->instrument = app->instr_sel;
        app->mode = MODE_PATTERN;
        char dec[3];
        util_dec2((app->instrument + 1), dec);
        char msg[64];
        snprintf(msg, sizeof msg, app_tr("Instrument %s %s"), dec,
                 INSTRUMENTS[app->instrument].name);
        app_set_message(app, msg, false, 4200);
    } else if (((k == KEY_F3) || (k == KEY_CTRL_C))) {
        app->mode = MODE_PATTERN;
    }
}

static bool save_name_char_ok(int k) {
    if (((k < 32) || (k > 126)))
        return false;
    return ((strchr("/\\:*?\"<>|", k) == NULL));
}

static void handle_save_key(App *app, int k) {
    if ((k == KEY_ENTER)) {
        char cleaned[64];
        util_clean_filename(app->save_name, cleaned, sizeof cleaned);
        if ((cleaned[0] == '\0')) {
            app_set_message(app, "Filename is empty", true, 4200);
            return;
        }
        char name[80];
        util_with_song_ext(cleaned, name, sizeof name);
        char target[TRK_PATH_MAX];
        path_join(target, sizeof target, app->save_dir, name);

        sgx_stat_t st;
        if ((sgx->stat(target, (&st)) == SGX_OK)) {
            copy_str(app->pending_save_path, sizeof app->pending_save_path,
                     target);
            app->has_pending_save = true;
            char msg[128];
            snprintf(msg, sizeof msg, app_tr("Overwrite %s? (Y/N)"), name);
            ask_confirm(app, msg, CONFIRM_SAVE_OVERWRITE, MODE_SAVE);
        } else {
            save_to(app, target);
        }
    } else if (((k == KEY_BS) || (k == KEY_DEL))) {
        const size_t n = strlen(app->save_name);
        if ((n > 0))
            app->save_name[(n - 1)] = '\0';
    } else if ((k == KEY_CTRL_C)) {
        app->mode = MODE_PATTERN;
        app_set_message(app, "Save cancelled", false, 4200);
    } else if ((k == KEY_F4)) {
        app->mode = MODE_PATTERN;
        app_clear_message(app);
    } else if (util_printable(k)) {
        const size_t n = strlen(app->save_name);
        if ((save_name_char_ok(k) && (n < 40))) {
            app->save_name[n] = (char)k;
            app->save_name[(n + 1)] = '\0';
        }
    }
}

static void handle_open_key(App *app, int k) {
    if ((k == KEY_UP)) {
        app->browser_index--;
        if ((app->browser_index < 0))
            app->browser_index = 0;
        browser_ensure_visible(app);
    } else if ((k == KEY_DOWN)) {
        app->browser_index++;
        if ((app->browser_index >= app->browser_count))
            app->browser_index = ((app->browser_count - 1));
        if ((app->browser_index < 0))
            app->browser_index = 0;
        browser_ensure_visible(app);
    } else if ((k == KEY_PGUP)) {
        app->browser_index -= 10;
        if ((app->browser_index < 0))
            app->browser_index = 0;
        browser_ensure_visible(app);
    } else if ((k == KEY_PGDN)) {
        app->browser_index += 10;
        if ((app->browser_index >= app->browser_count))
            app->browser_index = ((app->browser_count - 1));
        if ((app->browser_index < 0))
            app->browser_index = 0;
        browser_ensure_visible(app);
    } else if ((k == KEY_HOME)) {
        app->browser_index = 0;
        browser_ensure_visible(app);
    } else if ((k == KEY_END)) {
        app->browser_index = ((app->browser_count - 1));
        if ((app->browser_index < 0))
            app->browser_index = 0;
        browser_ensure_visible(app);
    } else if ((k == KEY_ENTER)) {
        if ((app->browser_count <= 0))
            return;
        if (((app->browser_index < 0) ||
             (app->browser_index >= app->browser_count)))
            return;
        const BrowserEntry *entry = (&app->browser_entries[app->browser_index]);
        if (entry->is_dir) {
            copy_str(app->browser_dir, sizeof app->browser_dir, entry->path);
            refresh_browser(app);
        } else {
            app_load_song(app, entry->path);
        }
    } else if ((k == KEY_BS)) {
        char parent[TRK_PATH_MAX];
        path_parent(app->browser_dir, parent, sizeof parent);
        if ((strcmp(parent, app->browser_dir) != 0)) {
            copy_str(app->browser_dir, sizeof app->browser_dir, parent);
            refresh_browser(app);
        }
    } else if (((k == KEY_CTRL_C) || (k == KEY_CTRL_O))) {
        app->mode = MODE_PATTERN;
        app_set_message(app, "Open cancelled", false, 4200);
    }
}

static void handle_confirm_key(App *app, int k) {
    if (((k == 'y') || (k == 'Y'))) {
        const ConfirmAction action = app->confirm_action;
        app->confirm_action = CONFIRM_NONE;
        app->mode = MODE_PATTERN;
        if ((action == CONFIRM_QUIT_NOW)) {
            quit_now(app);
        } else if ((action == CONFIRM_NEW_SONG)) {
            new_song(app);
        } else if ((action == CONFIRM_OPEN_SONG)) {
            open_browser(app);
        } else if ((action == CONFIRM_SAVE_OVERWRITE)) {
            if (app->has_pending_save)
                save_to(app, app->pending_save_path);
        }
    } else if (((((k == 'n') || (k == 'N')) || (k == KEY_CTRL_C)) ||
                (k == KEY_ENTER))) {
        app->confirm_action = CONFIRM_NONE;
        app->mode = app->confirm_return;
        app_set_message(app, "Cancelled", false, 4200);
    }
}

// ---------------------------------------------------------------------------
// Pattern-screen key handling
// ---------------------------------------------------------------------------
static void handle_pattern_key(App *app, int k) {
    switch (k) {
    case KEY_F1:
        open_help(app);
        break;
    case KEY_F2:
        open_settings(app);
        break;
    case KEY_F3:
        open_instruments(app);
        break;
    case KEY_F4:
        open_save_as(app);
        break;
    case KEY_F5:
        play_song(app);
        break;
    case KEY_F6:
        play_pattern(app);
        break;
    case KEY_F7:
        stop_playback(app);
        break;
    case KEY_F8:
        app->edit = (!app->edit);
        app_set_message(app, (app->edit ? "Edit ON" : "Edit OFF"), false, 4200);
        break;
    case KEY_F9:
        change_octave(app, -1);
        break;
    case KEY_F10:
        change_octave(app, 1);
        break;
    case KEY_F11:
        app->follow = (!app->follow);
        app_set_message(app, (app->follow ? "Follow ON" : "Follow OFF"), false,
                        4200);
        break;
    case KEY_F12:
        request_quit(app);
        break;
    case KEY_CTRL_S:
        save_current(app);
        break;
    case KEY_CTRL_O:
        request_open(app);
        break;
    case KEY_CTRL_N:
        request_new(app);
        break;
    case KEY_CTRL_Z:
        undo(app);
        break;
    case KEY_CTRL_C:
        stop_playback(app);
        break;
    case KEY_SPACE:
        if (app->player.playing)
            stop_playback(app);
        else
            play_song(app);
        break;
    case KEY_UP:
        move_row(app, -1);
        break;
    case KEY_DOWN:
        move_row(app, 1);
        break;
    case KEY_LEFT:
        move_field(app, -1);
        break;
    case KEY_RIGHT:
        move_field(app, 1);
        break;
    case KEY_PGUP:
        move_row(app, -16);
        break;
    case KEY_PGDN:
        move_row(app, 16);
        break;
    case KEY_HOME:
        move_row(app, -999);
        break;
    case KEY_END:
        move_row(app, 999);
        break;
    case KEY_TAB:
        break_follow(app);
        app->track = (((app->track + 1) % TRACKS));
        app->field = 0;
        break;
    case '[':
        change_order(app, -1);
        break;
    case ']':
        change_order(app, 1);
        break;
    case '{':
        insert_order(app);
        break;
    case '}':
        delete_order(app);
        break;
    case '-':
        change_order_pattern(app, -1);
        break;
    case '+':
        change_order_pattern(app, 1);
        break;
    case KEY_ENTER:
        if (app->edit)
            preview_current_note(app);
        break;
    case KEY_BS:
    case KEY_DEL:
        if (app->edit)
            app_clear_current_field(app);
        break;
    default:
        if (app->edit) {
            handle_edit_key(app, k);
        } else if (util_printable(k)) {
            app_set_message(app, "Edit is OFF. Press F8 to edit.", false, 4200);
        }
        break;
    }
}

void app_handle_key(App *app, int k) {
    if ((k < 0))
        return;
    switch (app->mode) {
    case MODE_PATTERN:
        handle_pattern_key(app, k);
        break;
    case MODE_HELP:
        handle_help_key(app, k);
        break;
    case MODE_SETTINGS:
        handle_settings_key(app, k);
        break;
    case MODE_INSTRUMENTS:
        handle_instruments_key(app, k);
        break;
    case MODE_SAVE:
        handle_save_key(app, k);
        break;
    case MODE_OPEN:
        handle_open_key(app, k);
        break;
    case MODE_CONFIRM:
        handle_confirm_key(app, k);
        break;
    default:
        break;
    }
    app->needs_draw = true;
}
