// sgcurses: sgnano 向け軽量 ncurses 互換ライブラリ + sgnano 拡張（2026-12-14）
// MIT License (part of sgnano SGX SDK)
#ifndef SGNANO_CURSES_H
#define SGNANO_CURSES_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef OK
#define OK 0
#endif
#ifndef ERR
#define ERR (-1)
#endif

typedef uint32_t chtype;
typedef uint32_t attr_t;
typedef struct _sg_win WINDOW;

extern WINDOW *stdscr;
extern WINDOW *curscr;
extern int LINES;
extern int COLS;
extern int COLORS;
extern int COLOR_PAIRS;

// ---- PC-98 互換 16 色パレット ----
// sgnano テキスト面のパレット 0..15（0=黒 1=青 2=赤 3=紫 4=緑 5=水 6=黄 7=白、8..15=高輝度）
#define COLOR_BLACK   0
#define COLOR_BLUE    1
#define COLOR_RED     2
#define COLOR_MAGENTA 3
#define COLOR_GREEN   4
#define COLOR_CYAN    5
#define COLOR_YELLOW  6
#define COLOR_WHITE   7

#define COLOR_BRIGHT_BLACK   8
#define COLOR_BRIGHT_BLUE    9
#define COLOR_BRIGHT_RED     10
#define COLOR_BRIGHT_MAGENTA 11
#define COLOR_BRIGHT_GREEN   12
#define COLOR_BRIGHT_CYAN    13
#define COLOR_BRIGHT_YELLOW  14
#define COLOR_BRIGHT_WHITE   15

// ---- 属性ビット（下位 8bit = カラーペア番号 0..63、上位 = 属性フラグ）----
#define A_NORMAL      0x00000000u
#define A_COLOR       0x000000FFu
#define COLOR_PAIR(n) ((attr_t)((n) & 0xFFu))
#define PAIR_NUMBER(a) ((int)((a) & 0xFFu))

// 標準 ncurses 属性
#define A_STANDOUT    0x00000100u
#define A_UNDERLINE   0x00000200u
#define A_REVERSE     0x00000400u
#define A_BLINK       0x00000800u
#define A_DIM         0x00001000u
#define A_BOLD        0x00002000u
#define A_ALTCHARSET  0x00004000u
#define A_INVIS       0x00008000u
#define A_PROTECT     0x00000000u

// ---- sgnano 独自拡張属性（SGX_T_* へ直接マップ）----
#define A_SG_OVERLINE  0x00010000u // 上線
#define A_SG_STRIKE    0x00020000u // 打ち消し線
#define A_SG_LEFTLINE  0x00040000u // 左縦線（文字を潰さない枠線）
#define A_SG_RIGHTLINE 0x00080000u // 右縦線
#define A_SG_DH        0x00100000u // 縦倍角
#define A_SG_DW        0x00200000u // 横倍角
#define A_SG_DOUBLE    (A_SG_DH | A_SG_DW) // 4 倍角
#define A_SG_ROT90     0x00400000u // 90 度回転
#define A_SG_ROT180    0x00800000u // 180 度回転
#define A_SG_ROT270    0x00C00000u // 270 度回転
#define A_SG_ROT_MASK  0x00C00000u
#define A_SG_FG_TRANS  0x01000000u // 文字色透過
#define A_SG_BG_TRANS  0x02000000u // 背景色透過（裏の FB / ローレゾを透過表示）

// ---- ACS 罫線文字（Unicode Box Drawing）----
#define ACS_HLINE     0x2500u // ─
#define ACS_VLINE     0x2502u // │
#define ACS_ULCORNER  0x250Cu // ┌
#define ACS_URCORNER  0x2510u // ┐
#define ACS_LLCORNER  0x2514u // └
#define ACS_LRCORNER  0x2518u // ┘
#define ACS_LTEE      0x251Cu // ├
#define ACS_RTEE      0x2524u // ┤
#define ACS_TTEE      0x252Cu // ┬
#define ACS_BTEE      0x2534u // ┴
#define ACS_PLUS      0x253Cu // ┼
#define ACS_BLOCK     0x2588u // █
#define ACS_DIAMOND   0x25C6u // ◆
#define ACS_CKBOARD   0x2592u // ▒
#define ACS_BULLET    0x2022u // •

// ---- キーコード（256 以上）----
#define KEY_MIN       0x101
#define KEY_DOWN      0x102
#define KEY_UP        0x103
#define KEY_LEFT      0x104
#define KEY_RIGHT     0x105
#define KEY_HOME      0x106
#define KEY_BACKSPACE 0x107
#define KEY_F0        0x108
#define KEY_F(n)      (KEY_F0 + (n))
#define KEY_DC        0x14A
#define KEY_IC        0x14B
#define KEY_NPAGE     0x152
#define KEY_PPAGE     0x153
#define KEY_ENTER     0x157
#define KEY_END       0x168
#define KEY_MOUSE     0x199
#define KEY_RESIZE    0x19A

// sgnano 拡張キー: ゲームパッド入力（sg_pad_enable(true) 時）
#define KEY_PAD_UP     0x1B0
#define KEY_PAD_DOWN   0x1B1
#define KEY_PAD_LEFT   0x1B2
#define KEY_PAD_RIGHT  0x1B3
#define KEY_PAD_A      0x1B4
#define KEY_PAD_B      0x1B5
#define KEY_PAD_X      0x1B6
#define KEY_PAD_Y      0x1B7
#define KEY_PAD_L      0x1B8
#define KEY_PAD_R      0x1B9
#define KEY_PAD_START  0x1BA
#define KEY_PAD_SELECT 0x1BB

// ---- マウスイベント ----
typedef uint32_t mmask_t;
#define BUTTON1_PRESSED  0x0001u
#define BUTTON1_RELEASED 0x0002u
#define BUTTON1_CLICKED  0x0004u
#define BUTTON2_PRESSED  0x0010u
#define BUTTON2_RELEASED 0x0020u
#define BUTTON3_PRESSED  0x0100u
#define BUTTON3_RELEASED 0x0200u
#define BUTTON4_PRESSED  0x1000u // Wheel Up
#define BUTTON5_PRESSED  0x2000u // Wheel Down
#define REPORT_MOUSE_POSITION 0x8000u
#define ALL_MOUSE_EVENTS 0xFFFFu

typedef struct {
    short id;
    int x, y, z;
    mmask_t bstate;
} MEVENT;

// ---- 基本ライフサイクル ----
WINDOW *initscr(void);
int endwin(void);
bool isendwin(void);

// ---- ウィンドウ管理 ----
WINDOW *newwin(int nlines, int ncols, int begin_y, int begin_x);
WINDOW *subwin(WINDOW *orig, int nlines, int ncols, int begin_y, int begin_x);
WINDOW *derwin(WINDOW *orig, int nlines, int ncols, int begin_y, int begin_x);
int delwin(WINDOW *win);
int mvwin(WINDOW *win, int y, int x);
int touchwin(WINDOW *win);

// ---- 描画・更新 ----
int wnoutrefresh(WINDOW *win);
int doupdate(void);
int wrefresh(WINDOW *win);
int refresh(void);

int werase(WINDOW *win);
int erase(void);
int wclear(WINDOW *win);
int clear(void);
int wclrtoeol(WINDOW *win);
int clrtoeol(void);
int wclrtobot(WINDOW *win);
int clrtobot(void);

int wmove(WINDOW *win, int y, int x);
int move(int y, int x);
int getcury(const WINDOW *win);
int getcurx(const WINDOW *win);
int getmaxy(const WINDOW *win);
int getmaxx(const WINDOW *win);
int getbegy(const WINDOW *win);
int getbegx(const WINDOW *win);
#define getyx(win, y, x)    do { (y) = getcury(win); (x) = getcurx(win); } while (0)
#define getmaxyx(win, y, x) do { (y) = getmaxy(win); (x) = getmaxx(win); } while (0)
#define getbegyx(win, y, x) do { (y) = getbegy(win); (x) = getbegx(win); } while (0)

int waddch(WINDOW *win, chtype ch);
int addch(chtype ch);
int mvwaddch(WINDOW *win, int y, int x, chtype ch);
int mvaddch(int y, int x, chtype ch);

int waddnstr(WINDOW *win, const char *str, int n);
int waddstr(WINDOW *win, const char *str);
int addnstr(const char *str, int n);
int addstr(const char *str);
int mvwaddnstr(WINDOW *win, int y, int x, const char *str, int n);
int mvwaddstr(WINDOW *win, int y, int x, const char *str);
int mvaddnstr(int y, int x, const char *str, int n);
int mvaddstr(int y, int x, const char *str);

int vw_printw(WINDOW *win, const char *fmt, va_list ap);
int wprintw(WINDOW *win, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int printw(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int mvwprintw(WINDOW *win, int y, int x, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
int mvprintw(int y, int x, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

// ---- 属性・色 ----
int wattron(WINDOW *win, attr_t attrs);
int wattroff(WINDOW *win, attr_t attrs);
int wattrset(WINDOW *win, attr_t attrs);
int attron(attr_t attrs);
int attroff(attr_t attrs);
int attrset(attr_t attrs);
int wbkgd(WINDOW *win, chtype ch);
int bkgd(chtype ch);

bool has_colors(void);
int start_color(void);
int init_pair(short pair, short f, short b);
int pair_content(short pair, short *f, short *b);

// ---- 罫線・スクロール ----
int wborder(WINDOW *win, chtype ls, chtype rs, chtype ts, chtype bs,
            chtype tl, chtype tr, chtype bl, chtype br);
int box(WINDOW *win, chtype verch, chtype horch);
int whline(WINDOW *win, chtype ch, int n);
int hline(chtype ch, int n);
int mvwhline(WINDOW *win, int y, int x, chtype ch, int n);
int mvhline(int y, int x, chtype ch, int n);
int wvline(WINDOW *win, chtype ch, int n);
int vline(chtype ch, int n);
int mvwvline(WINDOW *win, int y, int x, chtype ch, int n);
int mvvline(int y, int x, chtype ch, int n);

int scrollok(WINDOW *win, bool bf);
int wscrl(WINDOW *win, int n);
int scroll(WINDOW *win);

// ---- 入力・端末モード ----
int cbreak(void);
int nocbreak(void);
int raw(void);
int noraw(void);
int echo(void);
int noecho(void);
int keypad(WINDOW *win, bool bf);
int nodelay(WINDOW *win, bool bf);
void wtimeout(WINDOW *win, int delay);
void timeout(int delay);
int halfdelay(int tenths);
int curs_set(int visibility);

int wgetch(WINDOW *win);
int getch(void);
int mvwgetch(WINDOW *win, int y, int x);
int mvgetch(int y, int x);
int ungetch(int ch);

int wgetnstr(WINDOW *win, char *str, int n);
int getnstr(char *str, int n);
int mvwgetnstr(WINDOW *win, int y, int x, char *str, int n);
int mvgetnstr(int y, int x, char *str, int n);

mmask_t mousemask(mmask_t newmask, mmask_t *oldmask);
int getmouse(MEVENT *event);

int beep(void);
int flash(void);
int napms(int ms);

// ---- sgnano 独自拡張 API ----
// 文字を潰さず 1 ピクセルのセル属性線（上線・下線・左線・右線）で枠を描く
int sg_box_lines(WINDOW *win);
// ウィンドウの透過背景モード（裏の FB / ローレゾを透過表示）を設定
int sg_set_transparent(WINDOW *win, bool on);
// ゲームパッド入力を getch() の KEY_PAD_* として受け取る設定
void sg_pad_enable(bool on);
// sgnano 内蔵 IME（かな漢字変換）対応の文字列入力（戻り値: OK / ERR）
int sg_getstr_ime(WINDOW *win, int y, int x, char *buf, int maxlen);
// 現在の IME 状態名（"A", "あ", "カ" 等）を返す
const char *sg_ime_state(void);
// PT8211 音源で指定 MIDI ノート番号・長さ(ms)のビープ音を鳴らす
int sg_beep_tone(int midi_note, int duration_ms);

#ifdef SGX_HOST_TEST
// ホスト試験用: 仮想 VRAM のセル読み取りとキー注入
bool sg_host_vram_get(int y, int x, uint32_t *cp, uint32_t *attr);
void sg_host_push_key(int key);
#endif

#ifdef __cplusplus
}
#endif

#endif
