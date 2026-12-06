// エディタ（fedit.c）と IME（ime.c）をホストで動かす（2026-10-10）。scripts/test_edit.py から使う。
//   edit <file|-> <keys>  -> ファイルを開き（- は空）、キーを流し、F2（\2）で保存した中身を標準出力へ（"SAVED n" の行のあとに生のバイト）
// キー: 字はそのまま。\n Enter  \b BS  \d Del  \L \R \U \D 矢印  \H Home  \E End  \x ESC  \2 F2  \I IME  \9 F9  \6 \7 F6 F7  \T Ctrl-T  \B Ctrl-B  \i Ins  \t Tab
// 読み込みは 7 バイトずつ塊で渡す（CRLF や Shift_JIS の 2 バイトが塊の境目で割れる場合も試す）
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
uint32_t host_time_us;
const char *L(const char *ja) { return ja; }        // 表示の言語は使わない（日本語のまま。2026-10-27）
#include "../../src/video/text.c"
#include "../../src/filer/ime.c"
#include "../../src/filer/imecand.c"
#include "../../src/filer/fsyntax.c"
#include "../../src/filer/fchrome.c"
#include "../../src/filer/fedit.c"


void *vmem_alloc(size_t bytes, size_t align, vmem_life_t life, const char *name) { (void)align; (void)life; (void)name; return calloc(1, bytes); }
bool vmem_free(void *p) { free(p); return true; }
bool usbkbd_key_down(int key) { (void)key; return false; }   // fchrome の修飾キー（ホストは押していない）
size_t vmem_free_largest(void) { return 1u << 20; }    // テキスト面の行の取り方（2026-11-13）が見る。ホストはいつも空いている
size_t vmem_free_total(void) { return 1u << 20; }
bool font_is_half(uint32_t cp) { return !((cp >= 0x2E80u && cp <= 0xA4CFu) || (cp >= 0xAC00u && cp <= 0xD7A3u) || (cp >= 0xFF01u && cp <= 0xFF60u) || cp == 0x2193u); }
bool font_get_glyph(uint32_t cp, uint16_t rows[FONT_CELL_HEIGHT], bool *half) { memset(rows, 0, FONT_CELL_HEIGHT * 2); *half = font_is_half(cp); return true; }
bool font_get_glyph_fallback(uint32_t cp, uint16_t rows[FONT_CELL_HEIGHT], bool *half) { return font_get_glyph(cp, rows, half); }
void *app_alloc(size_t n, size_t a, const char *nm) { (void)a; (void)nm; return calloc(1, n); }
bool app_free(void *p) { free(p); return true; }
void filer_frame(unsigned x, unsigned y, unsigned w, unsigned h) { (void)x; (void)y; (void)w; (void)h; }   // エディタのホスト試験では枠は見ない
void *app_alloc_psram(size_t n, size_t a, const char *nm) { (void)a; (void)nm; return calloc(1, n); }
bool app_free_psram(void *p) { free(p); return true; }
static bool fbv = true;
void vga_set_fb_visible(bool on) { fbv = on; }
bool vga_fb_visible(void) { return fbv; }
uint32_t video_app_us_left(void) { return 100000u; }
void fio_log(const char *l) { fprintf(stderr, "%s\n", l); }

// ---- fload の代わり ----
static uint8_t *fl_data; static uint32_t fl_size, fl_pos; static bool fl_on;
bool fload_open(const char *path, uint32_t max, const char **why) {
    FILE *f = fopen(path, "rb"); if (!f) { *why = "open"; return false; }
    fl_data = malloc(max + 1u); fl_size = (uint32_t)fread(fl_data, 1, max, f); fclose(f); fl_pos = 0; fl_on = true; return true;
}
bool fload_app_time(void (*chunk)(const uint8_t *, uint32_t, uint32_t, void *), void *user) {
    if (!fl_on) return false;
    const uint32_t n = fl_size - fl_pos < 7u ? fl_size - fl_pos : 7u;
    if (n) chunk(fl_data + fl_pos, n, fl_pos, user);
    fl_pos += n;
    if (fl_pos >= fl_size) fl_on = false;
    return true;
}
void fload_abort(void) { fl_on = false; }
bool fload_close(void) { return true; }
bool fload_active(void) { return fl_on; }
bool fload_failed(void) { return false; }

// ---- 書き込み先の代わり: 全部引き出して出す ----
static uint8_t saved[1 << 20]; static uint32_t saved_n; static int saves;
static bool writer(const char *p, uint32_t size, uint32_t (*pull)(uint8_t *, uint32_t), void (*done)(bool, const char *)) {
    (void)p;
    saved_n = 0;
    for (;;) { const uint32_t k = pull(saved + saved_n, 5u); if (!k) break; saved_n += k; }   // 5 バイトずつ（CRLF の境目も試す）
    saves++;
    done(saved_n == size, NULL);
    return true;
}

static int key_of(const char **pp) {
    const char *p = *pp;
    if (*p != '\\' || !p[1]) { (*pp)++; return (unsigned char)*p; }
    *pp += 2;
    switch (p[1]) {
    case 'n': return KEY_ENTER; case 'b': return KEY_BS; case 'd': return KEY_DEL;
    case 'L': return KEY_LEFT; case 'R': return KEY_RIGHT; case 'U': return KEY_UP; case 'D': return KEY_DOWN;
    case 'H': return KEY_HOME; case 'E': return KEY_END; case 'x': return KEY_ESC; case '2': return KEY_F(2);
    case 'I': return KEY_IME; case '9': return KEY_F(9); case '6': return KEY_F(6); case '7': return KEY_F(7); case 'T': return 0x14; case 'B': return 0x02;
    case '<': return KEY_MOD_SHIFT | KEY_LEFT; case '>': return KEY_MOD_SHIFT | KEY_RIGHT;   // Shift+← → （文節の区切り）
    case 'h': return KEY_SHIFT_F(6); case 'k': return KEY_SHIFT_F(7);   // 半角ひらがな・半角カタカナ
    case '5': return KEY_F(5); case 'i': return KEY_INS; case 't': return KEY_TAB; default: return p[1];
    }
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    { static char sdbuf[512]; const char *sd = getenv("SGNANOIME_SD"); if (!sd) { const char *h = getenv("HOME"); snprintf(sdbuf, sizeof sdbuf, "%s/Project/sgnano_textsim/sd", h ? h : "."); sd = sdbuf; } ime_set_sd_root(sd); }
    text_open();
    const char *why = NULL;
    uint32_t size = 0;
    if (strcmp(argv[1], "-")) { FILE *f = fopen(argv[1], "rb"); if (!f) return 3; fseek(f, 0, SEEK_END); size = (uint32_t)ftell(f); fclose(f); }
    const char *nm = getenv("SGNANO_EDIT_NAME");           // 色分けの試し: 名前で言語を決める（2026-11-13）
    if (!fedit_open(strcmp(argv[1], "-") ? argv[1] : "new.txt", nm ? nm : "T", size, true, writer, &why)) { fprintf(stderr, "open: %s\n", why); return 4; }
    for (int i = 0; i < 100000 && E.loading; i++) fedit_app_time();
    for (const char *p = argv[2]; *p; ) {
        const int k = key_of(&p);
        fedit_key(k);
        for (int i = 0; i < 50; i++) { host_time_us += 1000; fedit_app_time(); }
    }
    if (getenv("SGNANO_EDIT_ATTR")) {                       // 本文の行ごとに字の前景色（16 進 1 桁）を出す
        for (unsigned r = 2; r < 12; r++) {
            printf("ATTR ");
            for (unsigned x = 6; x < TEXT_COLS; x++) { uint16_t c; uint32_t a; text_get_raw(x, r, &c, &a); putchar("0123456789abcdef"[a & 15u]); }
            putchar('\n');
        }
    }
    if (getenv("SGNANO_EDIT_SCREEN")) {                     // 画面の字を行ごとに（反転は [ ] で囲む、右の枠線の付いた字のあとに |。候補の窓の試し、2026-11-15）
        for (unsigned r = 0; r < TEXT_ROWS; r++) {
            printf("SCR %2u ", r);
            bool rev = false;
            for (unsigned x = 0; x < TEXT_COLS; x++) {
                uint16_t c; uint32_t at; text_get_raw(x, r, &c, &at);
                const bool rv = (at & TATTR_REVERSE) != 0;
                if (rv != rev) { putchar(rv ? '[' : ']'); rev = rv; }
                if (at & TATTR_RIGHT) continue;
                uint32_t cp = c ? c : ' ';
                if (cp < 0x80) putchar((int)cp);
                else if (cp < 0x800) { putchar(0xC0 | (cp >> 6)); putchar(0x80 | (cp & 0x3F)); }
                else { putchar(0xE0 | (cp >> 12)); putchar(0x80 | ((cp >> 6) & 0x3F)); putchar(0x80 | (cp & 0x3F)); }
                if (at & TATTR_RIGHT_LINE) putchar('|');   // 右の枠線（入力中の区切り）
            }
            if (rev) putchar(']');
            putchar('\n');
        }
    }
    printf("LINES %lu CUR %lu:%u SAVES %d\n", (unsigned long)E.lines, (unsigned long)E.cur_line + 1u, col_of(E.cur) + 1u, saves);
    printf("SAVED %lu\n", (unsigned long)saved_n);
    fwrite(saved, 1, saved_n, stdout);
    return 0;
}
