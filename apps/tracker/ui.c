// Screen rendering, ported from src/80_render.rb.
#include "tracker.h"

#include <stdio.h>
#include <string.h>

static const uint32_t ATTR_TITLE =
    T_ATTR(TEXT_BRIGHT_WHITE, TEXT_BLUE, SGX_T_BOLD);
static const uint32_t ATTR_INFO = T_ATTR(TEXT_BRIGHT_WHITE, TEXT_BLACK, 0);
static const uint32_t ATTR_HEAD =
    T_ATTR(TEXT_BRIGHT_CYAN, TEXT_BLACK, SGX_T_BOLD);
static const uint32_t ATTR_BLANK = T_ATTR(TEXT_WHITE, TEXT_BLACK, 0);
static const uint32_t ATTR_FIELD = T_ATTR(TEXT_BRIGHT_WHITE, TEXT_BLACK, 0);
static const uint32_t ATTR_EMPTY = T_ATTR(TEXT_BLUE, TEXT_BLACK, 0);
static const uint32_t ATTR_OFF =
    T_ATTR(TEXT_BRIGHT_RED, TEXT_BLACK, SGX_T_BOLD);
static const uint32_t ATTR_ROW = T_ATTR(TEXT_CYAN, TEXT_BLACK, 0);
static const uint32_t ATTR_ROW_CUR = T_ATTR(TEXT_BLACK, TEXT_WHITE, SGX_T_BOLD);

static const uint32_t ATTR_NOTE[TRACKS] = {
    T_ATTR(TEXT_BRIGHT_CYAN, TEXT_BLACK, SGX_T_BOLD),
    T_ATTR(TEXT_BRIGHT_GREEN, TEXT_BLACK, SGX_T_BOLD),
    T_ATTR(TEXT_BRIGHT_YELLOW, TEXT_BLACK, SGX_T_BOLD),
    T_ATTR(TEXT_BRIGHT_MAGENTA, TEXT_BLACK, SGX_T_BOLD)};
static const uint32_t ATTR_PLAY_NOTE[TRACKS] = {
    T_ATTR(TEXT_BRIGHT_CYAN, TEXT_BLUE, SGX_T_BOLD),
    T_ATTR(TEXT_BRIGHT_GREEN, TEXT_BLUE, SGX_T_BOLD),
    T_ATTR(TEXT_BRIGHT_YELLOW, TEXT_BLUE, SGX_T_BOLD),
    T_ATTR(TEXT_BRIGHT_MAGENTA, TEXT_BLUE, SGX_T_BOLD)};
static const uint32_t ATTR_CURSOR[TRACKS] = {
    T_ATTR(TEXT_BLACK, TEXT_CYAN, SGX_T_BOLD),
    T_ATTR(TEXT_BLACK, TEXT_GREEN, SGX_T_BOLD),
    T_ATTR(TEXT_BLACK, TEXT_YELLOW, SGX_T_BOLD),
    T_ATTR(TEXT_BLACK, TEXT_MAGENTA, SGX_T_BOLD)};

static const uint32_t ATTR_PLAY_FIELD = T_ATTR(TEXT_BRIGHT_WHITE, TEXT_BLUE, 0);
static const uint32_t ATTR_PLAY_EMPTY = T_ATTR(TEXT_WHITE, TEXT_BLUE, 0);
static const uint32_t ATTR_PLAY_OFF =
    T_ATTR(TEXT_BRIGHT_RED, TEXT_BLUE, SGX_T_BOLD);
static const uint32_t ATTR_SIDE_HEAD =
    T_ATTR(TEXT_BRIGHT_CYAN, TEXT_BLACK, SGX_T_BOLD);
static const uint32_t ATTR_SIDE = T_ATTR(TEXT_WHITE, TEXT_BLACK, 0);
static const uint32_t ATTR_STATUS =
    T_ATTR(TEXT_BRIGHT_WHITE, TEXT_BLUE, SGX_T_BOLD);
static const uint32_t ATTR_STATUS_ERR =
    T_ATTR(TEXT_BRIGHT_WHITE, TEXT_RED, SGX_T_BOLD);

static const uint32_t ATTR_BORDER =
    T_ATTR(TEXT_BRIGHT_CYAN, TEXT_BLACK, SGX_T_BOLD);
static const uint32_t ATTR_MODAL_TITLE =
    T_ATTR(TEXT_BRIGHT_YELLOW, TEXT_BLACK, SGX_T_BOLD);
static const uint32_t ATTR_MODAL_FOOTER =
    T_ATTR(TEXT_BRIGHT_YELLOW, TEXT_BLACK, 0);
static const uint32_t ATTR_MODAL_TEXT = T_ATTR(TEXT_WHITE, TEXT_BLACK, 0);
static const uint32_t ATTR_MODAL_DIM = T_ATTR(TEXT_CYAN, TEXT_BLACK, 0);
static const uint32_t ATTR_MODAL_HEAD =
    T_ATTR(TEXT_BRIGHT_CYAN, TEXT_BLACK, SGX_T_BOLD);
static const uint32_t ATTR_MODAL_ERR =
    T_ATTR(TEXT_BRIGHT_RED, TEXT_BLACK, SGX_T_BOLD);
static const uint32_t ATTR_SEL =
    T_ATTR(TEXT_BLACK, TEXT_BRIGHT_CYAN, SGX_T_BOLD);

// 表示言語へ（組み込みアプリの translate。ABI 3.3）。書式の % は訳す前の文と揃えてある。
static const char *ui_tr(const char *s) {
    return (((sgx && sgx->translate) ? sgx->translate(s) : s));
}

static void put(int x, int y, const char *s, uint32_t attr) {
    sgx->text_puts((unsigned)x, (unsigned)y, s, attr);
}

static void fill_screen(uint32_t attr) {
    char blank[SCREEN_COLS + 1];
    memset(blank, ' ', SCREEN_COLS);
    blank[SCREEN_COLS] = '\0';
    for (int y = 0; (y < SCREEN_ROWS); (y++))
        put(0, y, blank, attr);
}

// ---------------------------------------------------------------------------
// Main screen
// ---------------------------------------------------------------------------
static void draw_title_bar(App *app) {
    char right[32];
    char speed[3];
    char bpm_src[8];
    char bpm[4];
    util_dec2(app->song.speed, speed);
    snprintf(bpm_src, sizeof bpm_src, "%d", app->song.bpm);
    util_pad(bpm, sizeof bpm, bpm_src, 3, ' ');
    snprintf(right, sizeof right, " | BPM %s SPD %s ", bpm, speed);

    const int left_len = (int)strlen(" SGNO TRACKER 1.0 | ");
    int middle_width = (((SCREEN_COLS - left_len) - (int)strlen(right)));
    if ((middle_width < 0))
        middle_width = 0;

    char label[48];
    snprintf(label, sizeof label, "%s%s", (app->dirty ? "*" : " "),
             app->song.title);
    char middle[SCREEN_COLS + 1];
    util_pad(middle, sizeof middle, label, middle_width, ' ');

    char line[SCREEN_COLS + 1];
    StrBuf sb;
    sb_init((&sb), line, sizeof line);
    sb_add((&sb), " SGNO TRACKER 1.0 | ");
    sb_add((&sb), middle);
    sb_add((&sb), right);
    sb_pad((&sb), SCREEN_COLS, ' ');
    put(0, 0, line, ATTR_TITLE);
}

static void draw_info_bar(App *app) {
    const Instrument *ins =
        (&INSTRUMENTS[util_clamp(app->instrument, 0, (INSTRUMENT_COUNT - 1))]);
    char pat[3];
    char ins_no[3];
    util_dec2(app->pattern, pat);
    util_dec2((app->instrument + 1), ins_no);

    char line[SCREEN_COLS + 1];
    StrBuf sb;
    sb_init((&sb), line, sizeof line);
    sb_add((&sb), ui_tr("FILE "));
    if ((sb.len && (sb.buf[(sb.len - 1)] != ' ')))
        sb_add((&sb), " ");
    char label[64];
    util_pad(label, sizeof label, app->file_label, 14, ' ');
    sb_add((&sb), label);
    sb_addf((&sb), ui_tr(" PAT %s"), pat);
    sb_addf((&sb), ui_tr(" ORD %d/%d"), app->order_pos, app->song.order_len);
    sb_addf((&sb), ui_tr(" INS %s "), ins_no);
    if ((sb.len && (sb.buf[(sb.len - 1)] != ' ')))
        sb_add((&sb), " ");
    char iname[16];
    util_pad(iname, sizeof iname, ins->name, 8, ' ');
    sb_add((&sb), iname);
    sb_addf((&sb), ui_tr(" OCT %d"), app->octave);
    sb_addf((&sb), ui_tr(" EDIT %s"), (app->edit ? "ON " : "OFF"));
    sb_addf((&sb), ui_tr(" FOL %s"), (app->follow ? "ON" : "OFF"));
    sb_pad((&sb), SCREEN_COLS, ' ');
    put(0, 1, line, ATTR_INFO);
}

static void draw_pattern_header(void) {
    char blank[SCREEN_COLS + 1];
    memset(blank, ' ', SCREEN_COLS);
    blank[SCREEN_COLS] = '\0';
    put(0, 2, blank, ATTR_BLANK);
    put(0, 2, "ROW", ATTR_HEAD);
    for (int t = 0; (t < TRACKS); (t++)) {
        char text[16];
        snprintf(text, sizeof text, ui_tr("TRACK %d"), (t + 1));
        put(TRACK_X[t], 2, text, ATTR_NOTE[t]);
    }
    put(SIDEBAR_X, 2, "CHAN LEVEL", ATTR_SIDE_HEAD);
}

static void cell_text(const Pattern *pat, int row, int track, char out[16]) {
    const int note = pattern_get(pat, row, track, FIELD_NOTE);
    const int inst = pattern_get(pat, row, track, FIELD_INST);
    const int vol = pattern_get(pat, row, track, FIELD_VOL);
    const int fx = pattern_get(pat, row, track, FIELD_FX);
    const int prm = pattern_get(pat, row, track, FIELD_PARAM);

    char note_s[4];
    char inst_s[3];
    char vol_s[3];
    char fx_s[4];
    util_note_text(note, note_s);
    if ((inst == EMPTY)) {
        memcpy(inst_s, "..", 3);
    } else {
        util_dec2((inst + 1), inst_s);
    }
    if ((vol == EMPTY)) {
        memcpy(vol_s, "..", 3);
    } else {
        util_dec2(vol, vol_s);
    }
    if ((((fx == EMPTY) || (fx < 65)) || (fx > 90))) {
        memcpy(fx_s, "...", 4);
    } else {
        char hex[3];
        util_hex2(prm, hex);
        snprintf(fx_s, sizeof fx_s, "%c%s", (char)fx, hex);
    }
    snprintf(out, 16, "%s %s %s %s", note_s, inst_s, vol_s, fx_s);
}

static bool playing_row(const App *app, int row) {
    return (
        ((app->player.playing && (app->player.pattern_index == app->pattern)) &&
         (app->player.row == row)));
}

static void draw_pattern_line(App *app, int y, int row, const Pattern *pat) {
    char blank[65];
    memset(blank, ' ', 64);
    blank[64] = '\0';
    put(0, y, blank, ATTR_BLANK);

    char row_s[4];
    util_dec2(row, row_s);
    char row_text[8];
    snprintf(row_text, sizeof row_text, "%s ", row_s);
    put(0, y, row_text, ((row == app->row) ? ATTR_ROW_CUR : ATTR_ROW));

    const bool playing = playing_row(app, row);
    for (int t = 0; (t < TRACKS); (t++)) {
        const int x = TRACK_X[t];
        const int note = pattern_get(pat, row, t, FIELD_NOTE);
        char text[16];
        cell_text(pat, row, t, text);

        uint32_t note_attr;
        uint32_t field_attr;
        if (playing) {
            if ((note == NOTE_EMPTY))
                note_attr = ATTR_PLAY_EMPTY;
            else if ((note == NOTE_OFF))
                note_attr = ATTR_PLAY_OFF;
            else
                note_attr = ATTR_PLAY_NOTE[t];
            field_attr = ATTR_PLAY_FIELD;
        } else {
            if ((note == NOTE_EMPTY))
                note_attr = ATTR_EMPTY;
            else if ((note == NOTE_OFF))
                note_attr = ATTR_OFF;
            else
                note_attr = ATTR_NOTE[t];
            field_attr = ATTR_FIELD;
        }

        char note_part[4];
        memcpy(note_part, text, 3);
        note_part[3] = '\0';
        put(x, y, note_part, note_attr);
        put((x + 3), y, (text + 3), field_attr);

        if (((row == app->row) && (t == app->track))) {
            const int off = FIELD_OFFSET[app->field];
            const int len = FIELD_WIDTH[app->field];
            char cursor[8];
            memcpy(cursor, (text + off), (size_t)len);
            cursor[len] = '\0';
            put((x + off), y, cursor, ATTR_CURSOR[t]);
        }
    }
}

static void meter_bar(int value, int maximum, char out[9]) {
    if ((maximum <= 0))
        maximum = 1;
    int n = ((((value * 8) + (maximum / 2)) / maximum));
    n = util_clamp(n, 0, 8);
    for (int i = 0; (i < 8); (i++))
        out[i] = (((i < n) ? '#' : '.'));
    out[8] = '\0';
}

static void meter_line(App *app, int ch, char *out, size_t cap) {
    const int note =
        ((app->player.playing ? player_channel_note((&app->player), ch) : -1));
    char note_s[4];
    if ((note < 0))
        memcpy(note_s, "---", 4);
    else
        util_note_name(note, note_s);

    char bar[9];
    if (app->player.playing) {
        meter_bar(audio_level(ch), 255, bar);
    } else {
        memcpy(bar, "........", 9);
    }
    snprintf(out, cap, "%d %s %s", (ch + 1), note_s, bar);
}

static void draw_sidebar(App *app) {
    for (int i = 0; (i < VISIBLE_ROWS); (i++)) {
        char text[64];
        uint32_t attr = ATTR_SIDE;
        if (((i >= 0) && (i <= 3))) {
            meter_line(app, i, text, sizeof text);
            attr = ATTR_NOTE[i];
        } else if ((i == 5)) {
            snprintf(text, sizeof text, ui_tr("ORDER %d/%d"), app->order_pos,
                     app->song.order_len);
        } else if ((i == 6)) {
            char dec[3];
            util_dec2(app->pattern, dec);
            snprintf(text, sizeof text, ui_tr("PAT   %s"), dec);
        } else if ((i == 7)) {
            char dec[3];
            char name[16];
            util_dec2((app->instrument + 1), dec);
            util_pad(name, sizeof name,
                     INSTRUMENTS[util_clamp(app->instrument, 0,
                                            (INSTRUMENT_COUNT - 1))]
                         .name,
                     8, ' ');
            snprintf(text, sizeof text, ui_tr("INS %s %s"), dec, name);
        } else if ((i == 8)) {
            snprintf(text, sizeof text, ui_tr("OCT %d  EDIT %s"), app->octave,
                     (app->edit ? "ON" : "OFF"));
        } else if ((i == 9)) {
            snprintf(text, sizeof text, ui_tr("FOLLOW %s"),
                     (app->follow ? "ON" : "OFF"));
        } else if ((i == 11)) {
            snprintf(text, sizeof text, ui_tr("F1 HELP F2 SONG"));
        } else if ((i == 12)) {
            snprintf(text, sizeof text, ui_tr("F3 INS  F4 SAVE"));
        } else if ((i == 13)) {
            snprintf(text, sizeof text, ui_tr("F5 PLAY F6 PAT"));
        } else if ((i == 14)) {
            snprintf(text, sizeof text, ui_tr("F7 STOP F8 EDIT"));
        } else if ((i == 15)) {
            snprintf(text, sizeof text, ui_tr("F9/F10 OCTAVE"));
        } else if ((i == 16)) {
            snprintf(text, sizeof text, ui_tr("F11 FOLLOW"));
        } else if ((i == 17)) {
            snprintf(text, sizeof text, ui_tr("F12 QUIT"));
        } else if ((i == 18)) {
            snprintf(text, sizeof text, ui_tr("SPACE PLAY/STOP"));
        } else if ((i == 19)) {
            snprintf(text, sizeof text, ui_tr("CTRL-S SAVE"));
        } else if ((i == 20)) {
            snprintf(text, sizeof text, ui_tr("CTRL-O OPEN"));
        } else if ((i == 21)) {
            snprintf(text, sizeof text, ui_tr("C-N NEW C-Z UNDO"));
        } else if ((i == 22)) {
            snprintf(text, sizeof text, ui_tr("C-C STOP"));
        } else {
            text[0] = '\0';
        }
        char padded[17];
        util_pad(padded, sizeof padded, text, 16, ' ');
        put(SIDEBAR_X, (3 + i), padded, attr);
    }
}

static void draw_status(App *app) {
    char text[SCREEN_COLS * 3 +
              1]; // UTF-8: a full-width character is 3 bytes (2026-11-21)
    uint32_t attr;
    if ((app->message[0] != '\0')) {
        snprintf(text, sizeof text, "%s", app->message);
        attr = ((app->message_error ? ATTR_STATUS_ERR : ATTR_STATUS));
    } else if (app->player.playing) {
        char pat[3];
        char row[3];
        char speed[3];
        util_dec2(app->player.pattern_index, pat);
        util_dec2(app->player.row, row);
        util_dec2(app->player.speed, speed);
        snprintf(
            text, sizeof text,
            ui_tr(
                "PLAYING  ORD %d/%d  PAT %s  ROW %s/%d  SPD %s  BPM %d  F7 STOP"),
            app->player.order_pos, app->song.order_len, pat, row,
            ROWS_PER_PATTERN, speed, app->player.bpm);
        attr = ATTR_STATUS;
    } else {
        snprintf(text, sizeof text,
                 ui_tr("READY  EDIT %s  OCT %d  F1 HELP  F5 PLAY  CTRL-S SAVE"),
                 (app->edit ? "ON" : "OFF"), app->octave);
        attr = ATTR_STATUS;
    }
    char padded[SCREEN_COLS + 1];
    util_pad(padded, sizeof padded, text, SCREEN_COLS, ' ');
    put(0, 27, padded, attr);
}

static void draw_main(App *app) {
    draw_title_bar(app);
    draw_info_bar(app);
    draw_pattern_header();
    Pattern *pat = song_ensure_pattern((&app->song), app->pattern);
    for (int i = 0; (i < VISIBLE_ROWS); (i++)) {
        draw_pattern_line(app, (3 + i), (app->top_row + i), pat);
    }
    draw_sidebar(app);
    draw_status(app);
}

// ---------------------------------------------------------------------------
// Modal helpers
// ---------------------------------------------------------------------------
static void modal_frame(const char *title, const char *footer) {
    fill_screen(ATTR_BLANK);
    char border[79];
    border[0] = '+';
    memset((border + 1), '-', 76);
    border[77] = '+';
    border[78] = '\0';
    put(1, 1, border, ATTR_BORDER);
    put(1, 26, border, ATTR_BORDER);
    for (int y = 2; (y <= 25); (y++)) {
        put(1, y, "|", ATTR_BORDER);
        put(78, y, "|", ATTR_BORDER);
    }
    char text[80];
    snprintf(text, sizeof text, " %s ", title);
    put(3, 1, text, ATTR_MODAL_TITLE);
    snprintf(text, sizeof text, " %s ", footer);
    put(3, 26, text, ATTR_MODAL_FOOTER);
}

static int cp_cols(uint32_t cp);
static const char *next_cp(const char *p, uint32_t *cp);
// One line of a modal box, padded to 74 columns (2026-11-21: by columns, not bytes -- a Japanese line was cut in the
// middle of a character and padded short)
static void modal_line(int y, const char *text, uint32_t attr) {
    char padded[74 * 3 + 1];
    size_t n = 0;
    int cols = 0;
    for (const char *p = text; (*p);) {
        uint32_t cp;
        const char *np = next_cp(p, (&cp));
        const int w = cp_cols(cp);
        if ((((cols + w) > 74) || ((n + (size_t)(np - p)) >= sizeof padded)))
            break;
        memcpy((padded + n), p, (size_t)(np - p));
        n += (size_t)(np - p);
        cols += w;
        p = np;
    }
    while (((cols < 74) && ((n + 1u) < sizeof padded))) {
        padded[(n++)] = ' ';
        cols++;
    }
    padded[n] = 0;
    put(3, y, padded, attr);
}

static const char *const HELP_PAGE1[] = {
    "#TRANSPORT AND FILES",
    "  F5          Play the song from the current order",
    "  F6          Play the current pattern",
    "  F7/Ctrl-C   Stop playback",
    "  Space       Play / stop",
    "",
    "  F4          Save as",
    "  Ctrl-S      Save (asks for a name if new)",
    "  Ctrl-O      Open a song",
    "  Ctrl-N      New song",
    "  F12         Quit (confirmation if modified)",
    "",
    "#ORDER LIST",
    "",
    "  [ ]         Previous / next order entry",
    "  { }         Insert / delete an order entry",
    "  - +         Change the pattern in the entry",
    "",
    "#DISPLAY",
    "",
    "  F11         Follow playback (turns off on manual move)",
    "  F1          Help; Left/Right changes page"};

static const char *const HELP_PAGE2[] = {
    "#EDITING",
    "  F8          Toggle edit mode",
    "  Arrows      Move the cursor",
    "  PgUp/PgDn   Jump 16 rows",
    "  Home/End    First / last row",
    "  F9/F10      Octave down / up",
    "  Z S X D C V G B H N J M      lower piano row",
    "  Q 2 W 3 E R 5 T 6 Y 7 U      upper piano row",
    "  1           Note off",
    "  0 / Del     0 clears note/inst/fx; Del clears any",
    "  Ctrl-Z      Undo the last pattern/order edit",
    "",
    "#EFFECTS (parameter is hexadecimal)",
    "  Axy   Volume slide: up x, down y",
    "  Cxx   Note cut after xx ticks",
    "  Dxx   Set volume (00..7F)",
    "  Fxx   Speed if xx < 20, otherwise BPM",
    "  Hxy   Arpeggio x, y semitones",
    "  Pxx   Pitch slide up",
    "  Qxx   Pitch slide down",
    "",
    "  F2 song settings, F3 instrument list"};

static void draw_help(App *app) {
    char title[32];
    snprintf(title, sizeof title, "HELP %d/2", (app->help_page + 1));
    modal_frame(title, "LEFT/RIGHT PAGE   ENTER OR F1 CLOSE");
    const char *const *lines =
        (((app->help_page == 0) ? HELP_PAGE1 : HELP_PAGE2));
    const int count = (((app->help_page == 0)
                            ? (int)(sizeof HELP_PAGE1 / sizeof HELP_PAGE1[0])
                            : (int)(sizeof HELP_PAGE2 / sizeof HELP_PAGE2[0])));
    for (int i = 0; ((i < count) && (i < 22)); (i++)) {
        const char *line = app_tr(
            lines[i]); // translate the whole line (the table keys keep the '#')
        uint32_t attr = ATTR_MODAL_TEXT;
        if ((line[0] == '#')) {
            attr = ATTR_MODAL_HEAD;
            line++;
        }
        modal_line((3 + i), line, attr);
    }
}

static void draw_settings(App *app) {
    modal_frame("SONG SETTINGS",
                "UP/DOWN SELECT   LEFT/RIGHT ADJUST   ENTER/F2 CLOSE");
    modal_line(3, "SONG SETTINGS", ATTR_MODAL_HEAD);
    modal_line(5, "  Title",
               ((app->settings_field == 0) ? ATTR_SEL : ATTR_MODAL_DIM));
    char line[96];
    snprintf(line, sizeof line, "  [%s_]", app->song.title);
    modal_line(6, line,
               ((app->settings_field == 0) ? ATTR_SEL : ATTR_MODAL_TEXT));
    snprintf(line, sizeof line,
             app_tr("  BPM   : %d     (left/right -1/+1, -/+ -5/+5)"),
             app->song.bpm);
    modal_line(8, line,
               ((app->settings_field == 1) ? ATTR_SEL : ATTR_MODAL_TEXT));
    snprintf(line, sizeof line, app_tr("  Speed : %d ticks/row"),
             app->song.speed);
    modal_line(9, line,
               ((app->settings_field == 2) ? ATTR_SEL : ATTR_MODAL_TEXT));
    snprintf(line, sizeof line, app_tr("  Rows  : %d (fixed)"),
             ROWS_PER_PATTERN);
    modal_line(11, line, ATTR_MODAL_TEXT);
    snprintf(line, sizeof line, app_tr("  Order : %d entries"),
             app->song.order_len);
    modal_line(12, line, ATTR_MODAL_TEXT);
    snprintf(line, sizeof line, app_tr("  Patterns in use : %d"),
             song_pattern_count((&app->song)));
    modal_line(13, line, ATTR_MODAL_TEXT);
    modal_line(16,
               "Type to edit the title. Backspace deletes the last character.",
               ATTR_MODAL_DIM);
    modal_line(18, "BPM range 32..255. Speed range 1..31.", ATTR_MODAL_DIM);
    modal_line(19,
               "Pattern effects can also change speed and BPM while playing.",
               ATTR_MODAL_DIM);
}

static void draw_instruments(App *app) {
    modal_frame("INSTRUMENTS",
                "UP/DOWN SELECT   SPACE PREVIEW   ENTER USE   F3 CLOSE");
    modal_line(3, " #  NAME       WAVE       A   D   S   R  VOL",
               ATTR_MODAL_HEAD);
    for (int i = 0; (i < INSTRUMENT_COUNT); (i++)) {
        const Instrument *ins = (&INSTRUMENTS[i]);
        char text[96];
        snprintf(text, sizeof text, " %c %d  %-9s %-9s %3d %3d %3d %3d %4d",
                 ((i == app->instrument) ? '*' : ' '), (i + 1), ins->name,
                 instrument_wave_name(ins->wave), ins->attack, ins->decay,
                 ins->sustain, ins->release, ins->volume);
        modal_line((5 + i), text,
                   ((i == app->instr_sel) ? ATTR_SEL : ATTR_MODAL_TEXT));
    }
    modal_line(15, "All four channels use wavetable synthesis.",
               ATTR_MODAL_DIM);
    modal_line(16, "Preview plays C-4 on the track under the edit cursor.",
               ATTR_MODAL_DIM);
    char line[96];
    char dec[3];
    util_dec2((app->instrument + 1), dec);
    snprintf(line, sizeof line, app_tr("Current instrument: %s %s"), dec,
             INSTRUMENTS[util_clamp(app->instrument, 0, (INSTRUMENT_COUNT - 1))]
                 .name);
    modal_line(18, line, ATTR_MODAL_HEAD);
}

static void draw_save(App *app) {
    modal_frame("SAVE SONG AS", "ENTER SAVE   F4 OR CTRL-C CANCEL");
    modal_line(3, "Directory:", ATTR_MODAL_HEAD);
    char line[TRK_PATH_MAX + 8];
    snprintf(line, sizeof line, "  %s", app->save_dir);
    modal_line(4, line, ATTR_MODAL_TEXT);
    modal_line(7, "File name:", ATTR_MODAL_HEAD);
    snprintf(line, sizeof line, "  [%s_]", app->save_name);
    modal_line(8, line, ATTR_MODAL_TEXT);
    modal_line(11, "The extension .SGT is added automatically.",
               ATTR_MODAL_DIM);
    modal_line(12, "An existing file can be overwritten.", ATTR_MODAL_DIM);
    if ((app->message[0] != '\0')) {
        modal_line(15, app->message,
                   (app->message_error ? ATTR_MODAL_ERR : ATTR_MODAL_TEXT));
    }
}

static void draw_open(App *app) {
    modal_frame("OPEN SONG", "ENTER OPEN  BS PARENT  CTRL-O/CTRL-C CANCEL");
    char line[TRK_PATH_MAX + 8];
    snprintf(line, sizeof line, "DIR  %s", app->browser_dir);
    modal_line(3, line, ATTR_MODAL_HEAD);

    if ((app->browser_count == 0)) {
        modal_line(6, "(no .SGT files in this folder)", ATTR_MODAL_DIM);
    } else {
        const int page = app_browser_page_size();
        for (int i = 0; (i < page); (i++)) {
            const int idx = ((app->browser_top + i));
            if ((idx >= app->browser_count))
                break;
            const BrowserEntry *entry = (&app->browser_entries[idx]);
            char text[TRK_NAME_MAX + 8];
            snprintf(text, sizeof text, " %c %s%s",
                     ((idx == app->browser_index) ? '>' : ' '), entry->name,
                     ((entry->is_dir && entry->slash) ? "/" : ""));
            modal_line(
                (5 + i), text,
                ((idx == app->browser_index) ? ATTR_SEL : ATTR_MODAL_TEXT));
        }
    }
    if ((app->browser_error[0] != '\0')) {
        modal_line(23, app->browser_error, ATTR_MODAL_ERR);
    }
    snprintf(line, sizeof line, app_tr("Files: %d"), app->browser_count);
    modal_line(24, line, ATTR_MODAL_DIM);
}

// The text width on the screen (full-width characters take 2 columns)
static int cp_cols(uint32_t cp) {
    return ((((cp >= 0x1100u) &&
              (((((((cp <= 0x115Fu) || ((cp >= 0x2E80u) && (cp <= 0xA4CFu))) ||
                   ((cp >= 0xAC00u) && (cp <= 0xD7A3u))) ||
                  ((cp >= 0xF900u) && (cp <= 0xFAFFu))) ||
                 ((cp >= 0xFE30u) && (cp <= 0xFE4Fu))) ||
                ((cp >= 0xFF00u) && (cp <= 0xFF60u))) ||
               ((cp >= 0xFFE0u) && (cp <= 0xFFE6u))))
                 ? 2
                 : 1));
}
static const char *next_cp(const char *p, uint32_t *cp) {
    const unsigned char c = (unsigned char)(*(p++));
    unsigned k =
        (((c >= 0xF0u) ? 3u : ((c >= 0xE0u) ? 2u : ((c >= 0xC0u) ? 1u : 0u))));
    uint32_t v =
        ((c & ((k == 3u) ? 0x07u
                         : ((k == 2u) ? 0x0Fu : ((k == 1u) ? 0x1Fu : 0x7Fu)))));
    while (((k--) && (((unsigned char)(*p) & 0xC0u) == 0x80u)))
        v = (((v << 6) | ((unsigned char)(*(p++)) & 0x3Fu)));
    *cp = v;
    return p;
}

// The confirmation box. The text is translated first, then wrapped at 68 columns: at a space when there is one,
// otherwise between characters (Japanese has no spaces). 2026-11-21: the old code wrapped the English words and
// looked up each piece, so a translation never matched
static void draw_confirm(App *app) {
    modal_frame("CONFIRM", "Y = YES   N / ENTER / CTRL-C = NO");
    const char *p = app->confirm_text; // already translated by app_confirm
    int row = 6;
    while (((*p) && (row < (6 + (6 * 2))))) {
        while (((*p) == ' '))
            p++;
        const char *line = p, *brk = NULL, *q = p;
        int cols = 0;
        while ((*q)) {
            uint32_t cp;
            const char *nq = next_cp(q, (&cp));
            const int w = cp_cols(cp);
            if (((cols + w) > 68))
                break;
            if ((cp == ' '))
                brk = q;
            cols += w;
            q = nq;
        }
        const char *end = (((((*q) && brk) && (brk > line)) ? brk : q));
        char cur[72 * 3 + 1];
        size_t n = (size_t)(end - line);
        if ((n >= sizeof cur))
            n = ((sizeof cur - 1u));
        memcpy(cur, line, n);
        cur[n] = 0;
        modal_line(row, cur, ATTR_MODAL_TEXT);
        row += 2;
        p = end;
        if ((end == line))
            break; // nothing fits (should not happen)
    }
    modal_line(18, "Y = yes        N = no", ATTR_MODAL_HEAD);
}

void ui_draw(App *app) {
    switch (app->mode) {
    case MODE_HELP:
        draw_help(app);
        break;
    case MODE_SETTINGS:
        draw_settings(app);
        break;
    case MODE_INSTRUMENTS:
        draw_instruments(app);
        break;
    case MODE_SAVE:
        draw_save(app);
        break;
    case MODE_OPEN:
        draw_open(app);
        break;
    case MODE_CONFIRM:
        draw_confirm(app);
        break;
    default:
        draw_main(app);
        break;
    }
}
