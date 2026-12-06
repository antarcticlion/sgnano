// SGNO TRACKER - C port for the sgnano SGX ABI 3.0.
// The original mruby implementation is kept in src/*.rb as the reference.
#ifndef TRACKER_H
#define TRACKER_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sgx_api.h"

// ---------------------------------------------------------------------------
// Song constants (same values as the mruby tracker)
// ---------------------------------------------------------------------------
#define SCREEN_COLS 80
#define SCREEN_ROWS 28

#define TRACKS 4
#define ROWS_PER_PATTERN 64
#define FIELDS_PER_CELL 5
#define PATTERN_BYTES (ROWS_PER_PATTERN * TRACKS * FIELDS_PER_CELL)

#define MAX_PATTERNS 64
#define MAX_ORDER 128
#define MAX_TITLE 32
#define UNDO_LIMIT 40
#define VISIBLE_ROWS 24

#define MAX_BROWSER_ENTRIES 256
#define TRK_PATH_MAX 320
#define TRK_NAME_MAX 256

#define DEFAULT_SONG_FILE "SONG.SGT"
#define SONG_EXT ".SGT"

#define NOTE_EMPTY 0xFF
#define NOTE_OFF 0xFE
#define EMPTY 0xFF

#define DEFAULT_BPM 120
#define DEFAULT_SPEED 6
#define MIN_BPM 32
#define MAX_BPM 255
#define MIN_SPEED 1
#define MAX_SPEED 31

#define FIELD_NOTE 0
#define FIELD_INST 1
#define FIELD_VOL 2
#define FIELD_FX 3
#define FIELD_PARAM 4

#define SIDEBAR_X 64
#define CELL_WIDTH 13
#define TRACK_COUNT 4
#define INSTRUMENT_COUNT 9

// .SGT worst case: header (170 bytes) + 64 * (1 + 1280) = 82155.
#define SONG_MAX_BYTES 82155
#define SMF_MAX_BYTES                                                          \
    (1024u * 1024u) // imported .MID/.SMF and exported song data

// Waveform numbers.
#define WAVE_SINE 0
#define WAVE_TRIANGLE 1
#define WAVE_SAW 2
#define WAVE_SQUARE 3
#define WAVE_PULSE25 4
#define WAVE_ORGAN 5
#define WAVE_NOISE 6

// Key codes delivered by the SGX API.  SGX_KEY_UART is masked by main.
#define KEY_ENTER SGX_KEY_ENTER
#define KEY_BS SGX_KEY_BS
#define KEY_TAB SGX_KEY_TAB
#define KEY_DEL SGX_KEY_DEL
#define KEY_SPACE 0x20
#define KEY_UP SGX_KEY_UP
#define KEY_DOWN SGX_KEY_DOWN
#define KEY_LEFT SGX_KEY_LEFT
#define KEY_RIGHT SGX_KEY_RIGHT
#define KEY_PGUP SGX_KEY_PGUP
#define KEY_PGDN SGX_KEY_PGDN
#define KEY_HOME SGX_KEY_HOME
#define KEY_END SGX_KEY_END
#define KEY_INS SGX_KEY_INS
#define KEY_F1 SGX_KEY_F(1)
#define KEY_F2 SGX_KEY_F(2)
#define KEY_F3 SGX_KEY_F(3)
#define KEY_F4 SGX_KEY_F(4)
#define KEY_F5 SGX_KEY_F(5)
#define KEY_F6 SGX_KEY_F(6)
#define KEY_F7 SGX_KEY_F(7)
#define KEY_F8 SGX_KEY_F(8)
#define KEY_F9 SGX_KEY_F(9)
#define KEY_F10 SGX_KEY_F(10)
#define KEY_F11 SGX_KEY_F(11)
#define KEY_F12 SGX_KEY_F(12)
#define KEY_CTRL_C 3
#define KEY_CTRL_N 14
#define KEY_CTRL_O 15
#define KEY_CTRL_S 19
#define KEY_CTRL_Z 26

// PC-98 text colours and attributes (SGX_T_* uses the same layout).
enum {
    TEXT_BLACK = 0,
    TEXT_BLUE = 1,
    TEXT_RED = 2,
    TEXT_MAGENTA = 3,
    TEXT_GREEN = 4,
    TEXT_CYAN = 5,
    TEXT_YELLOW = 6,
    TEXT_WHITE = 7,
    TEXT_BRIGHT_BLUE = 9,
    TEXT_BRIGHT_RED = 10,
    TEXT_BRIGHT_MAGENTA = 11,
    TEXT_BRIGHT_GREEN = 12,
    TEXT_BRIGHT_CYAN = 13,
    TEXT_BRIGHT_YELLOW = 14,
    TEXT_BRIGHT_WHITE = 15
};

#define T_ATTR(fg, bg, flags)                                                  \
    ((uint32_t)(fg) | ((uint32_t)(bg) << 4) | (uint32_t)(flags))

// The SGX runtime provides this global (sgx_crt0.c on the device, fake_sgx.c
// in the host tests).
extern const sgx_api_t *sgx;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
typedef struct {
    char *buf;
    size_t cap;
    size_t len;
} StrBuf;

void sb_init(StrBuf *sb, char *buf, size_t cap);
void sb_clear(StrBuf *sb);
void sb_add(StrBuf *sb, const char *s);
void sb_addf(StrBuf *sb, const char *fmt, ...);
void sb_pad(StrBuf *sb, int width, char pad);

int util_clamp(int v, int lo, int hi);
void util_pad(char *dst, size_t cap, const char *src, int width, char pad);
void util_dec2(int v, char out[3]);
void util_dec3(int v, char out[4]);
void util_hex2(int v, char out[3]);
void util_note_name(int n, char out[4]);
void util_note_text(int n, char out[4]);
int util_hex_value(int k);
bool util_printable(int k);
int util_upper_char(int k);
void util_clean_filename(const char *s, char *out, size_t cap);
void util_clean_title(const char *s, char *out, size_t cap);
bool util_has_song_ext(const char *name);
bool util_has_smf_ext(const char *name);
void util_with_song_ext(const char *name, char *out, size_t cap);
bool util_name_has_song_ext(const char *name, size_t len);

void path_join(char *out, size_t cap, const char *dir, const char *name);
void path_parent(const char *path, char *out, size_t cap);
void path_basename(const char *path, char *out, size_t cap);
void path_dirname(const char *path, char *out, size_t cap);

// ---------------------------------------------------------------------------
// Instruments
// ---------------------------------------------------------------------------
typedef struct {
    const char *name;
    uint8_t wave;
    uint8_t attack;
    uint8_t decay;
    uint8_t sustain;
    uint8_t release;
    uint8_t volume;
} Instrument;

extern const Instrument INSTRUMENTS[INSTRUMENT_COUNT];
extern const int TRACK_X[TRACKS];
extern const int FIELD_OFFSET[FIELDS_PER_CELL];
extern const int FIELD_WIDTH[FIELDS_PER_CELL];

const char *instrument_wave_name(uint8_t wave);

// ---------------------------------------------------------------------------
// Pattern
// ---------------------------------------------------------------------------
typedef struct {
    uint8_t data[PATTERN_BYTES];
} Pattern;

void pattern_init(Pattern *pat);
bool pattern_init_data(Pattern *pat, const uint8_t *data, size_t len);
int pattern_index(int row, int track, int field);
uint8_t pattern_get(const Pattern *pat, int row, int track, int field);
void pattern_set(Pattern *pat, int row, int track, int field, uint8_t value);
void pattern_clear_field(Pattern *pat, int row, int track, int field);
void pattern_clear_cell(Pattern *pat, int row, int track);
bool pattern_empty(const Pattern *pat);

// ---------------------------------------------------------------------------
// Song and .SGT
// ---------------------------------------------------------------------------
typedef struct {
    char title[MAX_TITLE + 1];
    uint8_t bpm;
    uint8_t speed;
    uint8_t order[MAX_ORDER];
    int order_len;
    Pattern patterns[MAX_PATTERNS];
    bool pattern_used[MAX_PATTERNS];
} Song;

void song_init(Song *song);
void song_set_title(Song *song, const char *title);
void song_set_bpm(Song *song, int bpm);
void song_set_speed(Song *song, int speed);
void song_replace_order(Song *song, const uint8_t *order, int len);
void song_clear_patterns(Song *song);
Pattern *song_pattern(Song *song, int index, bool create);
Pattern *song_ensure_pattern(Song *song, int index);
void song_set_pattern(Song *song, int index, const Pattern *pat);
int song_pattern_count(const Song *song);
int song_order_pattern(const Song *song, int pos);
bool song_insert_order(Song *song, int pos);
bool song_delete_order(Song *song, int pos);
bool song_change_order_pattern(Song *song, int pos, int delta);
void song_normalize(Song *song);
bool song_to_bytes(Song *song, uint8_t *out, size_t cap, size_t *out_len,
                   char *err, size_t errlen);
bool song_from_bytes(const uint8_t *data, size_t len, Song *out, char *err,
                     size_t errlen);

// SGT <-> SMF (2026-10-29)
bool smf_to_song(const uint8_t *data, size_t len, Song *out, char *err,
                 size_t errlen);
bool song_to_smf(const Song *song, uint8_t *out, size_t cap, size_t *out_len,
                 char *err, size_t errlen);

bool storage_song_save(Song *song, const char *path, char *err, size_t errlen);
bool storage_song_load(const char *path, Song *out, char *err, size_t errlen);
const char *storage_error(int e);

// ---------------------------------------------------------------------------
// Audio
// ---------------------------------------------------------------------------
void audio_init(void);
void audio_configure(int ch, const Instrument *inst);
void audio_note_on(int ch, int note, int vel);
void audio_note_off(int ch);
void audio_volume(int ch, int v);
void audio_bend(int ch, int v, int range);
void audio_freq(int ch, double hz);
void audio_all_off(void);
int audio_level(int ch);

// ---------------------------------------------------------------------------
// Player
// ---------------------------------------------------------------------------
typedef enum { PLAYER_MODE_PATTERN = 0, PLAYER_MODE_SONG = 1 } PlayerMode;

typedef enum { FX_NONE = 0, FX_VOL, FX_ARP, FX_UP, FX_DOWN } RowFxKind;

typedef struct {
    RowFxKind kind;
    int prm;
} RowFx;

typedef struct {
    Song *song;
    PlayerMode mode;
    bool playing;
    int order_pos;
    int pattern_index;
    int row;
    int tick;
    int speed;
    int bpm;
    int acc;
    bool has_last_now;
    int last_now;
    int ch_note[TRACKS]; // -1 = none
    int ch_inst[TRACKS];
    int ch_vol[TRACKS];
    int ch_bend[TRACKS];
    RowFx row_fx[TRACKS];
    int ch_cut[TRACKS]; // -1 = none
} Player;

double player_note_hz(int note);
void player_init(Player *player, Song *song);
void player_reset_channels(Player *player);
int player_channel_note(const Player *player, int ch);
int player_channel_volume(const Player *player, int ch);
int player_channel_bend(const Player *player, int ch);
void player_play_song(Player *player, Song *song, int order_pos, int start_row);
void player_play_pattern(Player *player, Song *song, int pattern_index,
                         int start_row);
void player_start_play(Player *player, int start_row);
void player_stop(Player *player);
int player_tick_milli(const Player *player);
void player_update(Player *player, int now_ms);
void player_advance_tick(Player *player);
void player_advance_row(Player *player);
void player_trigger_row(Player *player);
int player_volume_to_127(int v);
void player_process_effect(Player *player, int ch, int fx, int prm);
void player_apply_tick_effects(Player *player);

// ---------------------------------------------------------------------------
// App
// ---------------------------------------------------------------------------
typedef enum {
    MODE_PATTERN = 0,
    MODE_HELP,
    MODE_SETTINGS,
    MODE_INSTRUMENTS,
    MODE_SAVE,
    MODE_OPEN,
    MODE_CONFIRM
} AppMode;

typedef enum {
    CONFIRM_NONE = 0,
    CONFIRM_NEW_SONG,
    CONFIRM_OPEN_SONG,
    CONFIRM_QUIT_NOW,
    CONFIRM_SAVE_OVERWRITE
} ConfirmAction;

typedef struct {
    char name[TRK_NAME_MAX];
    char path[TRK_PATH_MAX];
    bool is_dir;
    bool slash; // show a trailing "/" in the browser (".." does not)
} BrowserEntry;

typedef struct {
    int pattern_index;
    uint8_t data[PATTERN_BYTES];
    uint8_t order[MAX_ORDER];
    int order_len;
    int order_pos;
    int row;
    int track;
    int field;
    int top_row;
} UndoEntry;

typedef struct {
    Song song;
    Player player;
    bool running;
    AppMode mode;

    int pattern;
    int order_pos;
    int row;
    int track;
    int field;
    int top_row;
    int octave;
    int instrument;
    bool edit;
    bool follow;

    char path[TRK_PATH_MAX];
    bool has_path;
    char file_dir[TRK_PATH_MAX];
    char file_label[64];
    bool dirty;

    UndoEntry undo[UNDO_LIMIT];
    int undo_count;

    int help_page;
    int settings_field;
    int instr_sel;

    char save_name[64];
    char save_dir[TRK_PATH_MAX];

    char browser_dir[TRK_PATH_MAX];
    int browser_index;
    int browser_top;
    BrowserEntry browser_entries[MAX_BROWSER_ENTRIES];
    int browser_count;
    char browser_error[128];

    char confirm_text[160];
    ConfirmAction confirm_action;
    AppMode confirm_return;
    char pending_save_path[TRK_PATH_MAX];
    bool has_pending_save;

    uint32_t now;
    char message[160];
    uint32_t message_until;
    bool message_error;

    int preview_ch; // -1 = none
    uint32_t preview_until;
    uint32_t meter_until;
    uint32_t last_meter_draw;

    bool needs_draw;
    char last_play_key[80];
} App;

void app_init(App *app, const Song *song, const char *work_dir);
void app_tick(App *app, uint32_t now_ms);
void app_handle_key(App *app, int k);
void app_draw(App *app);
void app_set_message(App *app, const char *text, bool error, uint32_t duration);
// The UI text in the display language (2026-11-21). The result is copied into one of four buffers, so two
// calls can be used in one snprintf. Format strings are translated before the numbers are put in.
const char *app_tr(const char *s);
void app_clear_message(App *app);
void app_clear_current_field(App *app);
void app_preview_note(App *app, int ch, int note, int inst_index);

int app_browser_page_size(void);
bool app_find_browser_entry(const App *app, const char *name, int *index);
bool app_load_song(App *app, const char *path);

// ---------------------------------------------------------------------------
// UI
// ---------------------------------------------------------------------------
void ui_draw(App *app);

#endif
