// テスト用アプリの C 版（外部実行ファイル、2026-10-25）。samples/ruby/testapp/mode0.rb〜mode6.rb（scripts/make_testapp_rb.py）をそのまま写した。
// 画面モードごとに 1 つ（TESTAPP_MODE = 0〜6、apps/CMakeLists.txt で 7 つ組む）。モードは始めに 1 回決めるだけで、途中で替えない。
//   0 表示なし（毎秒 UART のログへ）・1 テキスト・2 テキスト + RGB555 の FB・3 テキスト + ローレゾ + CLUT8・4 テキスト + ローレゾ + CLUT4・
//   5 テキスト + ローレゾ・6 ローレゾだけ（BG0 にタイミング・モード・数）
// 同じフォルダの WTF4CH.mid をくり返し鳴らす（m で一時停止）。q で終わる（ESC はファームが止める）
#include "sgx_api.h"
#include "tdata.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#ifndef TESTAPP_MODE
#define TESTAPP_MODE 5
#endif
#ifndef TESTAPP_MODE_FLAGS
#if defined(TESTAPP_15K)
#define TESTAPP_MODE_FLAGS (SGX_MODE_FREQ_15K)
#elif defined(TESTAPP_24K)
#define TESTAPP_MODE_FLAGS (SGX_MODE_FREQ_24K)
#else
#define TESTAPP_MODE_FLAGS 0
#endif
#endif
#define MODE TESTAPP_MODE
#define HAS_TEXT (MODE >= 1 && MODE <= 5)
#define HAS_LR (MODE >= 3 && MODE <= 6)
#define HAS_PAT (MODE >= 2 && MODE <= 4)

extern const sgx_api_t *sgx; // sgx_crt0.c

// 端末へ（Ruby の puts と同じ。モード 0 では UART のログにだけ出る）
static void say(const char *fmt, ...) {
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    int n = sgx->vsnprintf(b, (sizeof b - 1u), fmt, ap);
    va_end(ap);
    if ((n < 0))
        return;
    if ((n > ((int)sizeof b - 2)))
        n = (((int)sizeof b - 2));
    b[(n++)] = '\n';
    sgx->term_write(b, (unsigned)n);
}

// ---- パッドの写し（Ruby の Machine.pad_* と同じ決まり。vsync ごとに写し、押した・離した瞬間は前の写しとの差）----
enum {
    PAD_X = 1,
    PAD_A,
    PAD_B,
    PAD_Y,
    PAD_LB,
    PAD_RB,
    PAD_LT,
    PAD_RT,
    PAD_BACK,
    PAD_START,
    PAD_LS,
    PAD_RS,
    PAD_UP = 29,
    PAD_DOWN,
    PAD_LEFT,
    PAD_RIGHT
};
#define STICK_DIR 64
static uint32_t pad_cur[SGX_PAD_MAX], pad_prev[SGX_PAD_MAX];
static uint32_t pad_bits(int i) {
    sgx_pad_t v;
    if ((!sgx->pad(i, (&v))))
        return 0;
    uint32_t b = ((v.buttons & 0x0FFFFFFFu));
    static const uint8_t hat_dir[8] = {1, ((1 | 8)), 8, ((2 | 8)), 2, ((2 | 4)),
                                       4, ((1 | 4))}; // 1 上 2 下 4 左 8 右
    unsigned d = (((v.hat < 8u) ? hat_dir[v.hat] : 0u));
    if ((v.axes_mask & 1u)) {
        if ((v.axis[0] <= -STICK_DIR))
            d |= 4u;
        else if ((v.axis[0] >= STICK_DIR))
            d |= 8u;
    }
    if ((v.axes_mask & 2u)) {
        if ((v.axis[1] <= -STICK_DIR))
            d |= 1u;
        else if ((v.axis[1] >= STICK_DIR))
            d |= 2u;
    }
    return ((b | ((uint32_t)d << 28)));
}
static void pad_snap(void) {
    for (int i = 0; (i < SGX_PAD_MAX); (i++)) {
        pad_prev[i] = pad_cur[i];
        pad_cur[i] = pad_bits(i);
    }
}
static bool pad_button(int i, int n) {
    return (((pad_cur[i] >> (n - 1)) & 1u));
}
static bool pad_pressed(int i, int n) {
    return ((((pad_cur[i] & (~pad_prev[i])) >> (n - 1)) & 1u));
}
static bool pad_released(int i, int n) {
    return (((((~pad_cur[i]) & pad_prev[i]) >> (n - 1)) & 1u));
}
static void pad_dir(int i, int *dx, int *dy) {
    const uint32_t d = ((pad_cur[i] >> 28));
    *dx = (((d & 8u) ? 1 : ((d & 4u) ? -1 : 0)));
    *dy = (((d & 2u) ? 1 : ((d & 1u) ? -1 : 0)));
}
static float axis_f(int i, int a) { // -1.0..1.0、遊び 0.15
    sgx_pad_t v;
    if (((!sgx->pad(i, (&v))) || (!(v.axes_mask & (1u << a)))))
        return 0.0f;
    float x = ((v.axis[a] / 127.0f));
    if ((x > 1.0f))
        x = 1.0f;
    if ((x < -1.0f))
        x = -1.0f;
    const float m = (((x < 0) ? (-x) : x));
    if ((m <= 0.15f))
        return 0.0f;
    const float r = (((m - 0.15f) / 0.85f));
    return (((x < 0) ? (-r) : r));
}
static void pad_stick(int i, bool right, float *x, float *y) {
    int ax = 0, ay = 1;
    if (right) {
        sgx_pad_t v;
        const bool zrz = (((sgx->pad(i, (&v)) && (v.axes_mask & 4u)) &&
                           (v.axes_mask & 32u)));
        ax = ((zrz ? 2 : 3));
        ay = ((zrz ? 5 : 4));
    }
    *x = axis_f(i, ax);
    *y = axis_f(i, ay);
}
static void vsync(void) {
    sgx->wait_frames(1);
    pad_snap();
}
static void upcase_copy(char *d, unsigned n, const char *s) {
    unsigned i = 0;
    for (; (s[i] && ((i + 1u) < n)); (i++))
        d[i] = ((((s[i] >= 'a') && (s[i] <= 'z')) ? (char)(s[i] - 32) : s[i]));
    d[i] = 0;
}

// ---- 音楽（WTF4CH.mid。TESTAPP_MUSIC = 1 は MP3、2 は VGM: tmusic.h、2026-11-13）----
#ifndef TESTAPP_MUSIC
#define TESTAPP_MUSIC 0
#endif
#if TESTAPP_MUSIC
#include "tmusic.h"
static void music_start(void) {
    tm_start();
}
static void music_key(int c) {
    tm_key(c);
}
#else
static const char SONG[] = "WTF4CH.mid";
static void music_start(void) {
    sgx_stat_t st;
    if (((sgx->stat(SONG, (&st)) != SGX_OK) || st.is_dir)) {
        say("music: %s is not in %s -- no music", SONG, sgx->program_dir());
        return;
    }
    void *buf = sgx->psram_alloc((st.size ? st.size : 1u), 4);
    uint32_t got = 0;
    const char *why = NULL;
    if (((!buf) || (sgx->read_file(SONG, buf, st.size, (&got)) != SGX_OK))) {
        say("music: could not read %s", SONG);
        if (buf)
            sgx->psram_free(buf);
        return;
    }
    sgx->snd_open();
    if ((!sgx->seq_play(buf, got, true, (&why))))
        say("music: %s", (why ? why : "could not play"));
    else {
        const uint32_t ms = sgx->seq_length_ms();
        say("music: %s (%lu.%03lu s, repeated; m pauses)", SONG,
            (unsigned long)(ms / 1000u), (unsigned long)(ms % 1000u));
    }
    sgx->psram_free(buf); // シーケンサーが写して持つ
}
static void music_key(int c) {
    if (((c != 'm') || (!sgx->seq_playing())))
        return;
    sgx->seq_pause((!sgx->seq_paused()));
}
#endif

#if HAS_TEXT
// ---- テキスト面のデモとステータス行（src/app/status.c、Ruby 版と同じ行の割り当て）----
#define TA(fg) ((uint32_t)(fg) | SGX_T_BG_TRANS)
static void tput(
    unsigned row, const char *s,
    unsigned
        fg) { // 2 桁目から、76 桁目まで空白で埋める（前のフレームの字を残さない）
    char b[75];
    snprintf(b, sizeof b, "%-74.74s", s);
    sgx->text_puts(2, row, b, TA(fg));
}
static void text_demo(const char *help) {
    sgx->text_clear(SGX_T_BG_TRANS); // 透過: 絵が透けて見える
    sgx->text_puts(2, 0, "sgnano  ABCabc012  ｱｲｳｴｵ  あいう漢字ＡＢＣ", TA(15));
    for (unsigned i = 0; (i < 16u); (i++))
        sgx->text_put((2 + i), 1, ' ',
                      (SGX_T_FG(0) | SGX_T_BG(i))); // 16 色を空白のセルの背景で
    char h[60];
    snprintf(h, sizeof h, "%.59s", help);
    sgx->text_puts(19, 1, h, TA(7));
}
enum {
    ROW_VIDEO = 3,
    ROW_FRAME = 4,
    ROW_SYS = 5,
    ROW_USB = 6,
    ROW_KBD = 8,
    ROW_ECHO = 9,
    ROW_MOUSE = 10,
    ROW_MSC = 12,
    ROW_PAD = 16,
    ROW_PADUI = 20
};
static char echo_buf[61];
static unsigned keys_n;
static void status_video(const sgx_video_info_t *v) {
    char l[120];
    snprintf(l, sizeof l, "%-22s mode %-16s fb %-6s %lu.%03lukHz %lu.%02luHz",
             v->timing, v->mode_name, v->fb_name,
             (unsigned long)(v->line_hz / 1000u),
             (unsigned long)(v->line_hz % 1000u),
             (unsigned long)(v->frame_hz_x100 / 100u),
             (unsigned long)(v->frame_hz_x100 % 100u));
    tput(ROW_VIDEO, l, 11);
}
static void status_frame(const sgx_video_info_t *v) {
    char l[120];
    snprintf(l, sizeof l,
             "f%-8lu ur%-5lu st%-5lu rc%-3lu lt%lu/%lu  pair %lu/%luus",
             (unsigned long)v->frames, (unsigned long)v->underrun,
             (unsigned long)v->fifo_stall, (unsigned long)v->recover,
             (unsigned long)v->late_start, (unsigned long)v->late_render,
             (unsigned long)v->pair_us[0], (unsigned long)v->pair_us[1]);
    tput(ROW_FRAME, l, 11);
}
static void status_sys(const sgx_sys_info_t *s) {
    char l[100];
    snprintf(l, sizeof l, "up %lus  mem free %luK (max %luK)  sgx",
             (unsigned long)s->uptime_s, (unsigned long)(s->mem_free / 1024u),
             (unsigned long)(s->mem_largest / 1024u));
    tput(ROW_SYS, l, 10);
}
static void status_usb(const sgx_sys_info_t *s) {
    char l[100];
    snprintf(l, sizeof l, "usb dev %lu hub %lu  pad %lu  reinit %lu wedged %lu",
             (unsigned long)s->usb_devices, (unsigned long)s->hubs,
             (unsigned long)s->pads, (unsigned long)s->usb_reinit,
             (unsigned long)s->usb_wedged);
    tput(ROW_USB, l, 10);
}
static void status_kbd(const sgx_sys_info_t *s) {
    char l[100];
    const unsigned e = s->kbd_leds;
    snprintf(l, sizeof l, "kbd %s %04X:%04X n=%-5u led %s%s%s",
             (s->kbd ? "ok " : "-- "), s->kbd_vid, s->kbd_pid, keys_n,
             ((e & 1u) ? "N" : "-"), ((e & 2u) ? "C" : "-"),
             ((e & 4u) ? "S" : "-"));
    tput(ROW_KBD, l, 14);
    tput(ROW_ECHO, echo_buf, 15);
}
static long clampl(long v) {
    return (((v < -999999) ? -999999 : ((v > 999999) ? 999999 : v)));
}
static void status_mouse(void) {
    sgx_mouse_t m;
    sgx->mouse((&m));
    char l[100];
    snprintf(l, sizeof l, "mouse %s  btn %s%s%s", (m.connected ? "ok" : "--"),
             ((m.buttons & 1u) ? "L" : "-"), ((m.buttons & 4u) ? "M" : "-"),
             ((m.buttons & 2u) ? "R" : "-"));
    tput(ROW_MOUSE, l, 14);
    snprintf(l, sizeof l, "x %+7ld  y %+7ld  wheel %+5ld", clampl(m.x),
             clampl(m.y), clampl(m.wheel));
    tput((ROW_MOUSE + 1), l, 15);
}
static void status_msc(int k) {
    sgx_storage_t d;
    char l[100];
    if (sgx->storage(k, (&d)))
        snprintf(l, sizeof l, "msc%d %s %s %luMB", k, d.vendor, d.product,
                 (unsigned long)d.mb);
    else
        snprintf(l, sizeof l, "msc%d --", k);
    tput((ROW_MSC + (unsigned)k), l, 10);
}
static const char *const AXIS[SGX_PAD_AXES] = {"X", "Y", "Z", "Rx", "Ry", "Rz"};
static void status_pad(int k, const sgx_pad_t *pd) {
    char l[160];
    if ((!pd)) {
        snprintf(l, sizeof l, "p%d --", k);
        tput((ROW_PAD + (unsigned)k), l, 14);
        return;
    }
    unsigned p = (unsigned)snprintf(l, sizeof l, "p%d %04X:%04X h%u", k,
                                    pd->vid, pd->pid, pd->hat);
    for (int i = 0; ((i < SGX_PAD_AXES) && (p < sizeof l)); (i++))
        if ((pd->axes_mask & (1u << i)))
            p += (unsigned)snprintf((l + p), (sizeof l - p), " %s%+4d", AXIS[i],
                                    pd->axis[i]);
    const unsigned n = pd->buttons_n;
    if ((n && ((p + 22u) < sizeof l))) {
        l[(p++)] = ' ';
        for (unsigned i = 0; ((i < n) && (i < 20u)); (i++))
            l[(p++)] =
                ((((pd->buttons >> i) & 1u) ? (char)('1' + (i % 9u)) : '.'));
        l[p] = 0;
    }
    tput((ROW_PAD + (unsigned)k), l, 14);
}
static unsigned slow;
static void status_tick(
    void) { // ゆっくり変わる行は 1 フレームに 1 つずつ、フレーム・キーボード・マウス・パッドは毎フレーム
    const unsigned k = ((slow % 11u));
    slow++;
    sgx_video_info_t v;
    sgx->video_info((&v));
    sgx_sys_info_t s;
    sgx->sys_info((&s));
    if ((k == 0))
        status_video((&v));
    else if ((k == 1))
        status_sys((&s));
    else if ((k == 2))
        status_usb((&s));
    else if ((k < 7))
        status_msc(((int)k - 3));
    status_frame((&v));
    status_kbd((&s));
    status_mouse();
    if (((s.pads > 0) || (k >= 7)))
        for (int p = 0; (p < 4); (p++)) {
            sgx_pad_t pd;
            const bool on = sgx->pad(p, (&pd));
            if ((on || ((int)k == (7 + p))))
                status_pad(p, (on ? (&pd) : NULL));
        }
}
static void key_echo(int c) { // 打ったキーをキーボードの行の下に
    keys_n++;
    size_t l = strlen(echo_buf);
    if ((l >= 60u)) {
        memmove(echo_buf, (echo_buf + 1), l);
        l--;
    }
    echo_buf[l] = ((((c >= 0x20) && (c < 0x7F)) ? (char)c : '.'));
    echo_buf[(l + 1u)] = 0;
}
#endif

// ---- 使えるキー ----
typedef struct {
    const char *k, *d;
} keydesc_t;
static const keydesc_t KEYS[] = {
    {"m", "music pause / resume"},
#if HAS_TEXT
    {"t", "text plane on / off"},
#endif
#if HAS_LR
    {"pad", "move the objects (A: middle)"},
    {"v", "object speed 1/4, 1/2, 1"},
    {"l", "lowres on / off"},
    {"b", "BG planes (0, 1, both, none)"},
    {"o", "objects (24 .. 128, off)"},
    {"O", "object load test"},
    {"S", "scroll on / off"},
    {"F", "font table"},
    {"f", "bold font"},
#endif
    {"q / ESC", "quit"},
};
#define N_KEYS (sizeof KEYS / sizeof KEYS[0])
#if HAS_TEXT
#define KEY_ROW 21u // 21〜27 行目（ステータスは 19 行目まで、パッドは 20 行目）
static void key_help(void) {
    sgx->text_puts(
        2, KEY_ROW,
        "-- keys --------------------------------------------------------------------",
        TA(8));
    for (unsigned i = 0; (i < N_KEYS); (i++)) {
        const unsigned x = ((2u + ((i % 2u) * 38u))),
                       y = (((KEY_ROW + 1u) + (i / 2u)));
        char k[8], d[30];
        snprintf(k, sizeof k, "%7s", KEYS[i].k);
        snprintf(d, sizeof d, "%.29s", KEYS[i].d);
        sgx->text_puts(x, y, k, TA(14));
        sgx->text_puts((x + 8u), y, d, TA(7));
    }
}
static const char HELP_LINE[] = // Ruby 版と同じ: 各キーの最初の言葉
    "m=music"
#if HAS_TEXT
    " t=text"
#endif
#if HAS_LR
    " pad=move v=speed l=lowres b=BG o=objects O=object S=scroll F=font f=bold"
#endif
    " q=quit";
#endif

#if HAS_PAT
// ---- FB の試験模様（src/video/testpattern.c と同じ絵）----
// 上半分: 8 色の縦じま（80 ドットずつ）。下半分: R・G・B・灰色の 32 段（120 ライン、20 ドットずつ）。CLUT4 は 16 色（40 ドットずつ）。1 ドットの白い枠
static const uint8_t BARS[8][3] = {{31, 31, 31}, {31, 31, 0}, {0, 31, 31},
                                   {0, 31, 0},   {31, 0, 31}, {31, 0, 0},
                                   {0, 0, 31},   {0, 0, 0}};
static unsigned c8(unsigned v) {
    return (((v * 255u) / 31u));
}
static uint32_t col5(unsigned r, unsigned g, unsigned b) {
    return sgx->rgb(c8(r), c8(g), c8(b));
}
static void draw_pattern(void) {
    const int bits = sgx->fb_bits();
    uint32_t bar[8], border;
    if ((bits == 16)) {
        for (int i = 0; (i < 8); (i++))
            bar[i] = col5(BARS[i][0], BARS[i][1], BARS[i][2]);
        border = col5(31, 31, 31);
    } else {
        for (int i = 0; (i < 8); (i++)) {
            sgx->fb_palette(i,
                            (uint16_t)col5(BARS[i][0], BARS[i][1], BARS[i][2]));
            bar[i] = (uint32_t)i;
        }
        if ((bits == 8)) {
            for (unsigned v = 0; (v < 32u); (v++)) {
                sgx->fb_palette((8 + (int)v), (uint16_t)col5(v, 0, 0));
                sgx->fb_palette((40 + (int)v), (uint16_t)col5(0, v, 0));
                sgx->fb_palette((72 + (int)v), (uint16_t)col5(0, 0, v));
                sgx->fb_palette((104 + (int)v), (uint16_t)col5(v, v, v));
            }
            sgx->fb_palette(136, sgx->rgb(255, 255, 255));
            border = 136;
        } else { // CLUT4: 8〜15 = 灰色 8 段（黒〜白）、枠は色 0（白）
            for (unsigned i = 0; (i < 8u); (i++)) {
                const unsigned v = c8(((i * 31u) / 7u));
                sgx->fb_palette((8 + (int)i), sgx->rgb(v, v, v));
            }
            border = 0;
        }
    }
    for (int i = 0; (i < 8); (i++))
        sgx->fb_fill_rect((i * 80), 0, 80, 240, bar[i]);
    if ((bits == 4))
        for (int i = 0; (i < 16); (i++))
            sgx->fb_fill_rect((i * 40), 240, 40, 240, (uint32_t)i);
    else
        for (unsigned band = 0; (band < 4u); (band++))
            for (unsigned v = 0; (v < 32u); (v++)) {
                uint32_t c;
                if ((bits == 16))
                    c = (((band == 0)
                              ? col5(v, 0, 0)
                              : ((band == 1) ? col5(0, v, 0)
                                             : ((band == 2) ? col5(0, 0, v)
                                                            : col5(v, v, v)))));
                else
                    c = (((8u + (band * 32u)) + v));
                sgx->fb_fill_rect(((int)v * 20), (240 + ((int)band * 60)), 20,
                                  60, c);
            }
    sgx->fb_rect(0, 0, 640, 480, border);
}
#endif

#if HAS_LR
// ---- ローレゾのデモ（src/video/lrdemo.c に倣う）----
// タイル: 0..255 = 字（1 字 1 タイル）、256.. = オブジェクトの円（64x64 は 256、32x32 は 320、16x16 は 336、8x8 は 340）
static uint8_t *pat;
static uint32_t pat_bytes;
static const uint16_t SPR[4] = {340, 336, 320,
                                256}; // 幅 8・16・32・64 の円のタイル
static void set_pattern(unsigned tile, const uint8_t *d, unsigned n) {
    if ((((tile * 64u) + n) <= pat_bytes))
        memcpy((pat + (tile * 64u)), d, n);
}
static void load_font(bool bold) {
    uint8_t t[64];
    memset(t, 128, sizeof t);
    set_pattern(0, t, 64); // タイル 0: 透過
    for (unsigned code = 0x20; (code <= 0x7E); (code++)) {
        for (unsigned y = 0; (y < 8u); (y++)) {
            unsigned r = FONT8[(((code - 0x20u) * 8u) + y)];
            if (bold)
                r |= ((r >> 1));
            for (unsigned x = 0; (x < 8u); (x++))
                t[((y * 8u) + x)] = ((
                    (r & (0x80u >> x))
                        ? 127
                        : 128)); // 字は色 127（段のいちばん明るい色）、ほかは透過
        }
        set_pattern(code, t, 64);
        for (unsigned y = 0; (y < 8u); (y++)) {
            unsigned r = FONT8[(((code - 0x20u) * 8u) + y)];
            if (bold)
                r |= ((r >> 1));
            for (unsigned x = 0; (x < 8u); (x++))
                t[((y * 8u) + x)] = ((
                    (r & (0x80u >> x))
                        ? 127
                        : 0)); // 不透明フォント（背景は色0=黒ベタ、2026-11-24）
        }
        set_pattern((code + 0x80u), t, 64);
    }
}
static void ramp(int pal, unsigned r, unsigned g,
                 unsigned b) { // 色 0〜127 を暗いほうから明るいほうへ
    uint16_t *p = sgx->lr_palette(pal);
    if ((!p))
        return;
    for (unsigned c = 0; (c < 128u); (c++))
        p[c] = sgx->rgb(((((r * 255u) / 31u) * c) / 127u),
                        ((((g * 255u) / 31u) * c) / 127u),
                        ((((b * 255u) / 31u) * c) / 127u));
}
static void disc(unsigned tile,
                 unsigned size) { // 真ん中が明るく、縁へ暗く、外は透過
    static uint8_t d[64 * 64];
    const int c = (((int)size / 2)), rr = ((c * c));
    for (unsigned i = 0; (i < (size * size)); (i++)) {
        const int x = (((int)(i % size) - c)), y = (((int)(i / size) - c)),
                  dd = (((x * x) + (y * y)));
        d[i] = (((dd >= rr) ? 128 : (uint8_t)(127 - ((dd * 127) / rr))));
    }
    set_pattern(tile, d, (size * size));
}
static void map_set(int plane, unsigned tx, unsigned ty, unsigned tile,
                    unsigned pal, bool hf, bool vf) {
    sgx->lr_map(plane)[((ty * SGX_LR_MAP_W) + tx)] =
        (uint16_t)((((tile & SGX_LR_ME_TILE) | (hf ? SGX_LR_ME_HFLIP : 0u)) |
                    (vf ? SGX_LR_ME_VFLIP : 0u)) |
                   ((pal & 15u)
                    << SGX_LR_ME_PAL_SHIFT)); // 16 ビット（ABI 3.0）
}
static unsigned grid_code(
    unsigned tx,
    unsigned
        ty) { // BG0: 8 タイルごとの格子（右半分は左右、下半分は上下を反転）
    if (((tx % 8u) == 0))
        return ((((ty % 8u) == 0) ? '+' : '|'));
    return ((((ty % 8u) == 0) ? '-' : ' '));
}
static void grid_row(unsigned ty) {
    for (unsigned tx = 0; (tx < 64u); (tx++))
        map_set(0, tx, ty, grid_code(tx, ty), 4, (tx >= 32u), (ty >= 32u));
}
typedef struct {
    int row, col;
    char text[6][32];
    unsigned n;
} label_t; // BG0 に書いた札（行・桁・中身、最大6行）
static label_t labels[3];
static void build_bg0(void) {
    for (unsigned ty = 0; (ty < 64u); (ty++))
        grid_row(ty);
    memset(labels, 0, sizeof labels);
}
static const char *const MSG[6] = {
    "SGNANO LOWRES BG PLANE  ", "320x240 CLUT7 128COLORS ",
    "64x64 TILEMAP 8x8 TILE  ", "SCROLL WRAPS AT 512PIX  ",
    "PALETTE 64 x 128 COLORS ", "TWO CORES RENDER PAIRS  "};
// 文の位置ごと: その字・言葉の中で鏡の位置の字・何番目の言葉か（-1 = 空白）
typedef struct {
    uint8_t ch, mirror;
    int8_t word;
} msgw_t;
static msgw_t MSGW[6][24];
static void build_msgw(void) {
    for (int m = 0; (m < 6); (m++)) {
        const char *line = MSG[m];
        const int len = (int)strlen(line);
        for (int p = 0; (p < len); (p++)) {
            if ((line[p] == ' ')) {
                MSGW[m][p] = (msgw_t){' ', ' ', -1};
                continue;
            }
            int s = p, e = p;
            while (((s > 0) && (line[(s - 1)] != ' ')))
                s--;
            while ((((e + 1) < len) && (line[(e + 1)] != ' ')))
                e++;
            int w = 0;
            for (int i = 0; (i < s); (i++))
                if (((line[i] != ' ') && ((i == 0) || (line[(i - 1)] == ' '))))
                    w++;
            MSGW[m][p] = (msgw_t){(uint8_t)line[p],
                                  (uint8_t)line[((s + e) - p)], (int8_t)w};
        }
    }
}
static void
build_map(void) { // BG1: 文。言葉ごとに順に そのまま / 鏡 / そのまま / 上下逆さ
    for (unsigned ty = 0; (ty < 64u); (ty++)) {
        const msgw_t *w = MSGW[(ty % 6u)];
        const unsigned len = (unsigned)strlen(MSG[(ty % 6u)]),
                       pal = ((ty % 4u));
        for (unsigned tx = 0; (tx < 64u); (tx++)) {
            const msgw_t *c = (&w[((tx + ty) % len)]);
            const int k =
                (((c->word < 0) ? 0 : ((int)((unsigned)c->word + ty) % 4)));
            if ((k == 1))
                map_set(1, tx, ty, c->mirror, pal, true, false); // 言葉ごと鏡に
            else
                map_set(1, tx, ty, c->ch, pal, false, (k == 3));
        }
    }
    build_bg0();
}
static void
build_font_table(void) { // BG1 に 16x16 の字の表（反転・スクロールなし）
    uint16_t *m = sgx->lr_map(1);
    for (unsigned i = 0; (i < (SGX_LR_MAP_W * SGX_LR_MAP_H)); (i++))
        m[i] = 0x20;
    static const char hex[] = "0123456789ABCDEF";
    for (unsigned n = 0; (n < 16u); (n++)) {
        map_set(1, (3 + (n * 2)), 1, (unsigned)hex[n], 1, false, false);
        map_set(1, 1, (3 + n), (unsigned)hex[n], 1, false, false);
    }
    for (unsigned r = 0; (r < 16u); (r++))
        for (unsigned c = 0; (c < 16u); (c++))
            map_set(1, (3 + (c * 2)), (3 + r), ((r * 16) + c), 0, false, false);
}
static int obj_demo,
    obj_count = 24; // 0 = オブジェクトなし、1 = デモ、2 = 負荷の試し
static void setup_objects(bool heavy) {
    const int n = ((heavy ? 128 : obj_count));
    sgx_lr_obj_t *o = sgx->lr_oam();
    for (int i = 0; (i < 128); (i++)) {
        if ((i >= n)) {
            o[i].attr &= (uint16_t)(~SGX_LR_OBJ_SHOW);
            continue;
        }
        const unsigned k = ((heavy ? 3u : ((unsigned)i % 4u))), w = ((8u << k));
        o[i].x = 0;
        o[i].y = 0;
        o[i].pattern = SPR[k];
        o[i].attr = (uint16_t)(((((w - 1u) & 0xFFu) | (k << 8)) |
                                (((unsigned)i % 3u) << 10)) |
                               SGX_LR_OBJ_SHOW);
        o[i].attr2 = ((1u + ((unsigned)i % 5u)));
        if (heavy) {
            o[i].x = (int16_t)(96 + ((i % 8) * 4));
            o[i].y = (int16_t)(72 + (((i / 8) % 8) * 4));
        } // 負荷の試し: 64x64 を 128 個、同じ所に
    }
    sgx->lr_ctrl()->obj = true;
    sgx->lr_commit();
    obj_demo = ((heavy ? 2 : 1));
}
static float pox, poy; // パッドで動かすオブジェクトの真ん中
static int odiv = 4;   // オブジェクトの速さ 1 / odiv（v で 1/4 -> 1/2 -> 1）
static double oph;     // 小数の位相（2026-10-30。1/4 速さでも滑らかに）
static uint32_t olast;
static bool speed_key(int c) {
    if ((c != 'v'))
        return false;
    odiv = (((odiv == 1) ? 4 : (odiv / 2)));
    return true;
}
static float clampf(float v, float lo, float hi) {
    return (((v < lo) ? lo : ((v > hi) ? hi : v)));
}
static void pad_objects(void) {
    float lx, ly;
    pad_stick(0, false, (&lx), (&ly));
    int dx, dy;
    pad_dir(0, (&dx), (&dy));
    const float vx =
        ((((lx != 0.0f) ? (lx * 4) : (float)(dx * 3)) /
          (float)
              odiv)); // スティックは倒した分、十字キーは 1 フレーム 3（1 倍で）
    const float vy =
        ((((ly != 0.0f) ? (ly * 4) : (float)(dy * 3)) / (float)odiv));
    pox = clampf((pox + vx), -150, 150);
    poy = clampf((poy + vy), -110, 110);
    if (pad_pressed(0, PAD_A)) {
        pox = 0;
        poy = 0;
    } // A: 真ん中へ
}
static void move_objects(double ph) {
    const int ox = (int)pox, oy = (int)poy;
    sgx_lr_obj_t *o = sgx->lr_oam();
    for (int i = 0; (i < obj_count); (i++)) {
        const int w = ((8 << (i % 4)));
        // 小数の位相を SINT の間で線形に補間する（2026-10-30）。sin を毎フレーム呼ばず、
        // 1/4 速さでも 4 フレームごとの飛びにならない。位相と補間は double（DCP）で計算する
        const double a = ((((ph * (1.0 + (i & 3))) / 2.0) + (i * 5.0)));
        const double b = ((((ph * (1.0 + ((i >> 2) & 3))) / 3.0) + (i * 11.0)));
        const int ai = (int)a, bi = (int)b;
        const double af = ((a - (double)ai)), bf = ((b - (double)bi));
        const double sa =
            (((double)SINT[(ai & 63)] +
              ((double)(SINT[((ai + 1) & 63)] - SINT[(ai & 63)]) * af)));
        const double sb =
            (((double)SINT[(bi & 63)] +
              ((double)(SINT[((bi + 1) & 63)] - SINT[(bi & 63)]) * bf)));
        o[i].x =
            (int16_t)(((160 - (w / 2)) + ox) + (int)((sa * 140.0) / 127.0));
        o[i].y =
            (int16_t)(((120 - (w / 2)) + oy) + (int)((sb * 100.0) / 127.0));
    }
    sgx->lr_commit();
}
// 左上にタイミングとモード（BG0。モード 6 ではテキスト面が出ない）。BG0 は横にスクロールするので、動いたら見えている左端の桁から書き直す
#define LABEL_ROW 1
#define PADLAB_ROW 6 // モード 6: 札の下にパッド
static int sx0;
static unsigned line_palette(const char *line) {
    if ((strstr(line, "15kHz") || strstr(line, "15KHZ")))
        return 2; // 橙 (15kHz)
    if ((strstr(line, "24kHz") || strstr(line, "24KHZ")))
        return 1; // 緑 (24kHz)
    return 0;     // 白 (31kHz / 枠 / 情報)
}
static void label_update(const char *const *lines, unsigned n, int row) {
    const int col =
        1; // BG0 のスクロールに合わせて文字を横へずらす処理は外した（2026-10-30 ユーザー指示）
    label_t *l = NULL;
    for (unsigned i = 0; ((i < 3u) && (!l)); (i++))
        if ((labels[i].row == (row + 1)))
            l = (&labels[i]); // row + 1: 0 を「空き」に使う
    for (unsigned i = 0; ((i < 3u) && (!l)); (i++))
        if ((!labels[i].row))
            l = (&labels[i]);
    if ((!l))
        return;
    bool same = ((((l->row == (row + 1)) && (l->col == col)) && (l->n == n)));
    for (unsigned r = 0; (same && (r < n)); (r++))
        same = (!strncmp(l->text[r], lines[r], 31));
    if (same)
        return;
    for (unsigned r = 0; (r < n); (r++))
        grid_row(((unsigned)row + r));
    for (unsigned r = 0; (r < n); (r++)) {
        const unsigned pal = line_palette(lines[r]);
        for (unsigned i = 0; (lines[r][i] && (i < 31u)); (i++)) {
            const uint8_t ch = (uint8_t)lines[r][i];
            const unsigned tile =
                ((((ch >= 0x20) && (ch <= 0x7E)) ? (ch + 0x80u)
                                                 : ch)); // 不透明黒背景フォント
            map_set(0, (((unsigned)col + i) & 63u), ((unsigned)row + r), tile,
                    pal, false, false);
        }
    }
    l->row = ((row + 1));
    l->col = col;
    l->n = n;
    for (unsigned r = 0; ((r < n) && (r < 6u)); (r++))
        snprintf(l->text[r], sizeof l->text[r], "%.31s", lines[r]);
}
static bool lr_on, table_on, scroll_on, font_bold;
static int bg_sel;
static void show_bg(void) {
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->bg[0] = (((lr_on && (bg_sel & 1)) && (!table_on)));
    c->bg[1] = ((lr_on && (bg_sel & 2)));
    sgx->lr_commit();
}
static void lowres_init(bool light) {
    pat = sgx->lr_pattern((&pat_bytes));
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->bg[0] = ((c->bg[1] = false));
    c->obj = false;
    sgx->lr_commit(); // 作っている間は隠す（表示の負荷を下げる）
    ramp(0, 31, 31, 31);
    ramp(1, 8, 31, 12);
    ramp(2, 31, 22, 6);
    ramp(3, 10, 18, 31);
    ramp(4, 31, 10, 10); // 白・緑・橙・青・赤
    load_font(false);
    disc(256, 64);
    disc(320, 32);
    disc(336, 16);
    disc(340, 8);
    build_msgw();
    build_map();
    lr_on = true;
    table_on = false;
    scroll_on = true;
    sx0 = 0;
    if (light) {
        bg_sel = 1;
        show_bg();
        // モード 3: BG0 だけ、オブジェクトなし
    } else {
        bg_sel = 3;
        show_bg();
        setup_objects(false);
    }
}
static uint32_t lr_t0;
static int lr_ph;
static uint8_t
    wave0[512]; // BG0（グリッド）の波（raster.sgx と同じ、2026-10-30）
static int wphase;
static bool wave_on;
static const char *const *keylab;
static unsigned keylab_n;
static int keylab_row; // モード 6: 下にキーの一覧
static void lowres_tick(const char *const *label, unsigned label_n) {
    if ((scroll_on && (!table_on))) {
        lr_ph =
            (int)(((sgx->ms() - lr_t0) * 60u) /
                  1000u); // 1 秒に 60（1 フレームに 1 ではない: タイミングでフレームの速さが違う）
        sx0 = (((512 - (lr_ph / 4)) & 511));
        sgx_lr_ctrl_t *c = sgx->lr_ctrl();
        c->sx[1] = (uint16_t)(lr_ph & 511);
        c->sy[1] = (uint16_t)((lr_ph / 4) & 511);
        c->sx[0] = (uint16_t)sx0;
        c->sy[0] = 0;
        sgx->lr_commit();
        sgx->raster_wave(0, wave0, 512,
                         wphase); // BG0: raster.sgx と同じ波（2026-10-30）
        wphase = (((wphase + 1) % 512));
        wave_on = true;
    } else if (wave_on) {
        sgx->raster_clear(); // S / font table: stop the wave
        wave_on = false;
    }
    const uint32_t now = sgx->ms();
    oph += (((((double)(now - olast) * 60.0) / 1000.0) /
             (double)odiv)); // オブジェクトの時計: 1 倍で 1 秒に 60
    olast = now;
    if ((obj_demo == 1)) {
        pad_objects();
        move_objects(oph);
    }
    if ((!table_on)) {
        label_update(label, label_n, LABEL_ROW);
        if (keylab)
            label_update(keylab, keylab_n, keylab_row);
    }
}
static bool lowres_key(int c) { // lrdemo_key のキー（l b f F o O S）
    sgx_lr_ctrl_t *ct = sgx->lr_ctrl();
    switch (c) {
    case 'l':
        lr_on = (!lr_on);
        show_bg();
        ct->obj = ((lr_on && (obj_demo != 0)));
        sgx->lr_commit();
        break;
    case 'b':
        bg_sel = (((bg_sel + 1) % 4));
        show_bg();
        break; // BG0 だけ -> BG1 だけ -> 両方 -> なし
    case 'f':
        font_bold = (!font_bold);
        load_font(font_bold);
        break;
    case 'F':
        table_on = (!table_on);
        if (table_on) {
            build_font_table();
            ct->sx[1] = ((ct->sy[1] = 0));
            sgx->lr_commit();
        } else
            build_map();
        show_bg();
        break;
    case 'o':
        if ((obj_demo != 1)) {
            obj_count = 24;
            setup_objects(false);
        } else if ((obj_count >= 128)) {
            obj_demo = 0;
            ct->obj = false;
            sgx->lr_commit();
        } else {
            obj_count = ((((obj_count * 2) > 128) ? 128 : (obj_count * 2)));
            setup_objects(false);
        }
        break;
    case 'O':
        if ((obj_demo == 2)) {
            obj_demo = 0;
            ct->obj = false;
            sgx->lr_commit();
        } else
            setup_objects(true);
        break;
    case 'S':
        scroll_on = (!scroll_on);
        lr_t0 = ((sgx->ms() - (((uint32_t)lr_ph * 1000u) / 60u)));
        break;
    default:
        return false;
    }
    return true;
}
static void lr_clear(void) { // Ruby の LR.clear
    for (int p = 0; (p < sgx->lr_planes()); (p++)) {
        uint16_t *m = sgx->lr_map(p);
        memset(m, 0, ((SGX_LR_MAP_W * SGX_LR_MAP_H) * sizeof *m));
    }
    memset(sgx->lr_oam(), 0, (sizeof(sgx_lr_obj_t) * SGX_LR_OBJS));
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->sx[0] = ((c->sy[0] = ((c->sx[1] = ((c->sy[1] = 0))))));
    sgx->lr_commit();
}
#endif

// ---- パッド 0 の様子（画面に）----
static const struct {
    int n;
    const char *name;
} PAD_NAMES[] = {
    {PAD_X, "X"},         {PAD_A, "A"},       {PAD_B, "B"},
    {PAD_Y, "Y"},         {PAD_LB, "LB"},     {PAD_RB, "RB"},
    {PAD_LT, "LT"},       {PAD_RT, "RT"},     {PAD_BACK, "BACK"},
    {PAD_START, "START"}, {PAD_LS, "LS"},     {PAD_RS, "RS"},
    {PAD_UP, "UP"},       {PAD_DOWN, "DOWN"}, {PAD_LEFT, "LEFT"},
    {PAD_RIGHT, "RIGHT"}, // pad_events だけ
};
static bool pad_on;
static unsigned pad_chk;
static bool pad_connected(void) {
    sgx_pad_t p;
    return sgx->pad(0, (&p));
}
#if HAS_TEXT || MODE == 6
static void pad_line(bool shrt, char *out, unsigned n) {
    if ((((++pad_chk) % 30u) == 1u))
        pad_on = pad_connected(); // つながっているか（1 秒に 2 回）
    if ((!pad_on)) {
        snprintf(out, n, "%s",
                 (shrt ? "PAD --"
                       : "pad 0: not connected (the F310 needs the D switch)"));
        return;
    }
    int dx, dy;
    pad_dir(0, (&dx), (&dy));
    char held[80];
    unsigned p = 0;
    held[0] = 0;
    for (unsigned i = 0; (i < 12u); (i++))
        if (pad_button(0, PAD_NAMES[i].n))
            p += (unsigned)snprintf((held + p), (sizeof held - p), "%s%s",
                                    (p ? " " : ""), PAD_NAMES[i].name);
#if HAS_LR
    char sp[8];
    if ((odiv == 1))
        snprintf(sp, sizeof sp, "1");
    else
        snprintf(sp, sizeof sp, "1/%d", odiv);
#endif
    if (shrt) {
#if HAS_LR
        snprintf(out, n, "PAD %+d %+d %s V%s", dx, dy, held, sp);
#else
        snprintf(out, n, "PAD %+d %+d %s ", dx, dy, held);
#endif
        return;
    }
    float lx, ly, rx, ry;
    pad_stick(0, false, (&lx), (&ly));
    pad_stick(0, true, (&rx), (&ry));
#if HAS_LR
    snprintf(
        out, n,
        "pad 0: dir %+d %+d  left %+.2f %+.2f  right %+.2f %+.2f  %s  (speed %s)",
        dx, dy, (double)lx, (double)ly, (double)rx, (double)ry, held, sp);
#else
    snprintf(out, n,
             "pad 0: dir %+d %+d  left %+.2f %+.2f  right %+.2f %+.2f  %s", dx,
             dy, (double)lx, (double)ly, (double)rx, (double)ry, held);
#endif
}
#endif
#if MODE == 0
static void pad_events(void) { // モード 0: 押した・離した瞬間を UART のログへ
    if ((!pad_on)) {
        if ((((++pad_chk) % 30u) != 1u))
            return;
        pad_on = pad_connected();
        if ((!pad_on))
            return;
    }
    for (unsigned i = 0; (i < (sizeof PAD_NAMES / sizeof PAD_NAMES[0]));
         (i++)) {
        if (pad_pressed(0, PAD_NAMES[i].n))
            say("[testapp] pad 0 %s pressed", PAD_NAMES[i].name);
        if (pad_released(0, PAD_NAMES[i].n))
            say("[testapp] pad 0 %s released", PAD_NAMES[i].name);
    }
}
#endif

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    bool no_music = false;
    for (int i = 1; (i < argc); (i++))
        if ((!strcmp(argv[i], "--no-music")))
            no_music = true;
#if HAS_LR
    for (int i = 0; (i < 512);
         (i++)) // BG0（グリッド）の波（raster.sgx と同じ）
        wave0[i] =
            (uint8_t)(128.0 +
                      (96.0 *
                       sin((((2.0 * 3.14159265358979323846) * i) / 512.0))));
#endif
    const char *e = api->set_mode((MODE | TESTAPP_MODE_FLAGS));
    if (e) {
        say("testapp: screen mode %d: %s", MODE, e);
        return 1;
    }
    if ((!no_music))
        music_start();
#if HAS_TEXT
    api->set_text_visible(true);
    text_demo(HELP_LINE);
    for (int p = 0; (p < 4); (p++))
        status_pad(p, NULL);
    for (int k = 0; (k < 4); (k++))
        status_msc(k);
    key_help();
#endif
#if MODE == 0
    {
        char l[200];
        unsigned p = (unsigned)snprintf(l, sizeof l, "keys:");
        for (unsigned i = 0; ((i < N_KEYS) && (p < sizeof l)); (i++))
            p += (unsigned)snprintf((l + p), (sizeof l - p), "%s%s %s",
                                    (i ? "  " : " "), KEYS[i].k, KEYS[i].d);
        say("%s", l);
    }
#endif
#if MODE == 6
    // テキスト面が無い: キーの一覧を BG0 の下に（1 行 31 桁）
    static char kl[8][32];
    static const char *klp[8];
    unsigned kn = 0;
    snprintf(kl[(kn++)], 32, "KEYS");
    char cur[64] = "";
    for (unsigned i = 0; (i < N_KEYS); (i++)) {
        char item[48];
        snprintf(item, sizeof item, "%s %s", KEYS[i].k, KEYS[i].d);
        char *paren = strstr(item, " (");
        if (paren)
            *paren = 0;
        if ((cur[0] && (((strlen(cur) + 2u) + strlen(item)) > 31u))) {
            snprintf(kl[(kn++)], 32, "%s", cur);
            snprintf(cur, sizeof cur, "%s", item);
        } else if (cur[0]) {
            size_t l = strlen(cur);
            snprintf((cur + l), (sizeof cur - l), "  %s", item);
        } else
            snprintf(cur, sizeof cur, "%s", item);
    }
    snprintf(kl[(kn++)], 32, "%s", cur);
    for (unsigned i = 0; (i < kn); (i++))
        klp[i] = kl[i];
    keylab = klp;
    keylab_n = kn;
    unsigned max_rows = 25;
    sgx_video_info_t v0;
    api->video_info((&v0));
    if ((strstr(v0.timing, "240") ||
         ((v0.line_hz > 14000) && (v0.line_hz < 18000))))
        max_rows = 30;
    keylab_row = (((int)max_rows - (int)kn));
    const char *fmode_str = "31kHz";
    if ((strstr(v0.timing, "15kHz") ||
         ((v0.line_hz > 14000) && (v0.line_hz < 18000))))
        fmode_str = "15kHz";
    else if ((strstr(v0.timing, "24kHz") ||
              ((v0.line_hz > 22000) && (v0.line_hz < 27000))))
        fmode_str = "24kHz";
    say("==================================================");
    say("[testapp] RUNNING IN %s MODE", fmode_str);
    say("[testapp] Timing: %s, Line: %lu.%02lukHz, Frame: %lu.%02luHz",
        v0.timing, (unsigned long)(v0.line_hz / 1000u),
        (unsigned long)((v0.line_hz % 1000u) / 10u),
        (unsigned long)(v0.frame_hz_x100 / 100u),
        (unsigned long)(v0.frame_hz_x100 % 100u));
    say("==================================================");
#endif
#if HAS_PAT
    draw_pattern();
#endif
#if HAS_LR
    lowres_init((MODE == 3));
    lr_t0 = api->ms();
    olast = lr_t0;
#endif
#if MODE == 0
    uint32_t next = api->ms();
#endif
#if HAS_LR
    char lab_s[6][32];
    const char *lab[6] = {lab_s[0], lab_s[1], lab_s[2],
                          lab_s[3], lab_s[4], lab_s[5]};
    unsigned lab_n = 0;
#if MODE == 6
    uint32_t lab_next = 0;
#else
    {
        sgx_video_info_t v;
        api->video_info((&v));
        upcase_copy(lab_s[0], 32, v.timing);
        char m[32];
        upcase_copy(m, sizeof m, v.mode_name);
        snprintf(lab_s[1], 32, "MODE %s", m);
        lab_n = 2;
    }
#endif
#endif
    bool quit = false;
    while ((!quit)) {
        int c;
        while (((c = api->key(false)) >= 0)) {
            c &= 0xFFFF;
            if ((c == 'q')) {
                quit = true;
                break;
            }
            music_key(c);
#if HAS_TEXT
            key_echo(c);
            if ((c == 't'))
                api->set_text_visible((!api->text_visible()));
#endif
#if HAS_LR
            if ((!speed_key(c)))
                lowres_key(c);
#endif
        }
#if MODE == 0
        if ((api->ms() >=
             next)) { // 1 秒に 1 回 UART のログへ（画面には何も出ない）
            next += 1000;
            sgx_video_info_t v;
            api->video_info((&v));
            say("[testapp] %s  f%lu ur%lu st%lu rc%lu  pair %lu/%luus",
                v.timing, (unsigned long)v.frames, (unsigned long)v.underrun,
                (unsigned long)v.fifo_stall, (unsigned long)v.recover,
                (unsigned long)v.pair_us[0], (unsigned long)v.pair_us[1]);
        }
        pad_events();
#endif
#if HAS_LR
#if MODE == 6
        if ((api->ms() >=
             lab_next)) { // モード 6 はテキスト面が無い: タイミング・モード・数を BG0 に、1 秒に 2 回
            lab_next = ((api->ms() + 500));
            sgx_video_info_t v;
            api->video_info((&v));
            const char *freq_title = "*** 31kHz MODE ***";
            if ((strstr(v.timing, "15kHz") ||
                 ((v.line_hz > 14000) && (v.line_hz < 18000))))
                freq_title = "*** 15kHz MODE ***";
            else if ((strstr(v.timing, "24kHz") ||
                      ((v.line_hz > 22000) && (v.line_hz < 27000))))
                freq_title = "*** 24kHz MODE ***";
            snprintf(lab_s[0], 32, "+----------------------------+");
            snprintf(lab_s[1], 32, "|  %-24s  |", freq_title);
            snprintf(
                lab_s[2], 32, "| H:%2lu.%02lukHz V:%2lu.%02luHz (%3uL) |",
                (unsigned long)(v.line_hz / 1000u),
                (unsigned long)((v.line_hz % 1000u) / 10u),
                (unsigned long)(v.frame_hz_x100 / 100u),
                (unsigned long)(v.frame_hz_x100 % 100u),
                (unsigned)(v.timing
                               ? (strstr(v.timing, "240")
                                      ? 240
                                      : (strstr(v.timing, "400")
                                             ? 400
                                             : (strstr(v.timing, "480") ? 480
                                                                        : 200)))
                               : 200));
            snprintf(lab_s[3], 32, "| F%-6lu UR%-2lu ST%-2lu P:%3luus |",
                     (unsigned long)v.frames, (unsigned long)v.underrun,
                     (unsigned long)v.fifo_stall, (unsigned long)v.pair_us[0]);
            snprintf(lab_s[4], 32, "+----------------------------+");
            lab_n = 5;
        }
#endif
        lowres_tick(lab, lab_n);
#endif
#if HAS_TEXT
        status_tick();
        {
            char l[160];
            pad_line(false, l, sizeof l);
            tput(ROW_PADUI, l, 11);
        }
#endif
#if MODE == 6
        {
            static char pl[64];
            pad_line(true, pl, sizeof pl);
            const char *pp[1] = {pl};
            label_update(pp, 1, PADLAB_ROW);
        }
#endif
        vsync();
    }
#if HAS_LR
    lr_clear();
#endif
    api->seq_stop();
    say("bye");
    return 0;
}
