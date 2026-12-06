// ファイラーとビュアーの共通の枠（2026-10-17）。説明は fchrome.h
#include "filer/fchrome.h"
#include "filer/fstr.h"
#include "input/usbkbd.h"
#include <stdio.h>
#include <string.h>

// フルパスを 0 行目の左 56 桁 -> 1 行目の 80 桁へ流して置く（pos は 0..135）。全角が行の境にかかるなら次の行へ。入りきらない分は捨てる
static unsigned head_put(unsigned pos, const char *s, uint32_t attr) {
    const unsigned w0 = ((TEXT_COLS - CH_HEAD_RIGHT)),
                   total = ((w0 + TEXT_COLS));
    while (((*s) && (pos < total))) {
        uint32_t cp;
        const uint8_t c = (uint8_t)(*s);
        unsigned nb =
            (((c < 0x80) ? 1u
                         : (((c & 0xE0) == 0xC0)
                                ? 2u
                                : (((c & 0xF0) == 0xE0)
                                       ? 3u
                                       : (((c & 0xF8) == 0xF0) ? 4u : 1u)))));
        cp = ((
            (nb == 1u)
                ? c
                : (uint32_t)(c & ((nb == 2u) ? 0x1Fu
                                             : ((nb == 3u) ? 0x0Fu : 0x07u)))));
        for (unsigned k = 1; (k < nb); (k++)) {
            if ((((uint8_t)s[k] & 0xC0) != 0x80)) {
                nb = k;
                break;
            }
            cp = (((cp << 6) | ((uint8_t)s[k] & 0x3Fu)));
        }
        s += nb;
        if ((cp == '/'))
            cp = '\\';
        const unsigned w = (((cp < 0x80u) ? 1u : text_cell_width(cp)));
        if (((pos < w0) && ((pos + w) > w0)))
            pos = w0; // 全角が 0 行目の終わりにかかる: 1 行目の頭へ
        if (((pos + w) > total))
            break;
        if ((pos < w0))
            text_put(pos, 0, cp, attr);
        else
            text_put((pos - w0), 1, cp, attr);
        pos += w;
    }
    return pos;
}

void chrome_header(char drive, const char *dir, const char *name,
                   const char *right) {
    for (unsigned r = 0; (r < 2u); (r++))
        for (unsigned k = 0; (k < TEXT_COLS); (k++))
            text_put(k, r, ' ', CH_C_TITLE);
    if ((((!drive) && name) && name[0]))
        head_put(
            1, name,
            CH_C_FNAME); // ドライブの無い中身（フォント ROM のライセンスなど、2026-10-24）
    else if ((!drive))
        text_puts(1, 0, "(no drive)", CH_C_TITLE);
    else {
        const char d[3] = {drive, ':', 0};
        unsigned pos = head_put(1, d, CH_C_DRIVE);
        pos = head_put(pos, "\\", CH_C_TITLE);
        if ((dir && dir[0])) {
            pos = head_put(pos, dir, CH_C_TITLE);
            pos = head_put(pos, "\\", CH_C_TITLE);
        }
        if ((name && name[0]))
            head_put(pos, name, CH_C_FNAME);
    }
    if ((right && right[0])) {
        const unsigned l = ((((unsigned)strlen(right) < CH_HEAD_RIGHT)
                                 ? (unsigned)strlen(right)
                                 : CH_HEAD_RIGHT));
        text_puts_clip((TEXT_COLS - l), 0, right, l, CH_C_TITLE);
    }
}

static void
fkey(unsigned x, unsigned y,
     const char *
         label) { // 8 桁を黄地で塗ってから名前を置く（桁で数える。全角は 2 桁）
    for (unsigned k = 0; (k < 8u); (k++))
        text_put((x + k), y, ' ', CH_C_FKEY);
    if (label)
        text_puts_clip(x, y, L(label), 8u,
                       CH_C_FKEY); // いまの言語で（2026-10-25）
}

void chrome_fkeys(const char *const labels[CH_MODS][12], unsigned mods) {
    const char *const *l = labels[(mods & (CH_MODS - 1u))];
    static const char *const none[12];
    if (((!l) || (!l[0])))
        l = none; // その組み合わせの表が無い: 番号だけも出さず空き
    for (unsigned r = CH_ROW_B1; (r <= CH_ROW_B2); (r++))
        for (unsigned k = 0; (k < TEXT_COLS); (k++))
            text_put(k, r, ' ', CH_C_BAR);
    for (unsigned i = 0; (i < 4u); (i++))
        fkey((i * 9u), CH_ROW_B1, l[i]); // F1〜F4: 0, 9, 18, 27 桁
    for (unsigned i = 0; (i < 4u); (i++))
        fkey(((TEXT_COLS - 8u) - ((3u - i) * 9u)), CH_ROW_B1,
             l[(8 + i)]); // F9〜F12: 右詰め
    const unsigned x5 = (((TEXT_COLS - ((((8u * 4u) + 1u) + 2u) + 1u)) /
                          2u)); // F5〜F8 は真ん中（幅 36 桁）
    fkey(x5, CH_ROW_B2, l[4]);
    fkey((x5 + 9u), CH_ROW_B2, l[5]);
    fkey((x5 + 19u), CH_ROW_B2, l[6]);
    fkey((x5 + 28u), CH_ROW_B2, l[7]);
    unsigned x =
        0; // 押している修飾キー（左から。合わせて 19 桁、F5 の手前に収まる）
    if ((mods & 1u)) {
        text_puts(x, CH_ROW_B2, "[SHIFT]", CH_C_SHIFT);
        x += 7u;
    }
    if ((mods & 2u)) {
        text_puts(x, CH_ROW_B2, "[CTRL]", CH_C_SHIFT);
        x += 6u;
    }
    if ((mods & 4u)) {
        text_puts(x, CH_ROW_B2, "[ALT]", CH_C_SHIFT);
    }
}

unsigned chrome_mods(void) {
    return ((((usbkbd_key_down(USBKBD_MOD_SHIFT) ? 1u : 0u) |
              (usbkbd_key_down(USBKBD_MOD_CTRL) ? 2u : 0u)) |
             (usbkbd_key_down(USBKBD_MOD_ALT) ? 4u : 0u)));
}

void chrome_b3(const char *text, uint32_t attr) {
    for (unsigned k = 0; (k < CH_B3_LEFT); (k++))
        text_put(k, CH_ROW_B3, ' ', CH_C_BAR);
    if ((text && text[0]))
        text_puts_clip(1, CH_ROW_B3, text, (CH_B3_LEFT - 2u), attr);
}

void chrome_rev(void) {
    char v[32];
    snprintf(v, sizeof v, "SGNANO FILER Rev%02d.%03d", FILER_REV_MAJOR,
             FILER_REV_MINOR);
    const unsigned l = (unsigned)strlen(v);
    for (unsigned k = CH_B3_LEFT; (k < TEXT_COLS); (k++))
        text_put(k, CH_ROW_B3, ' ', CH_C_BAR);
    text_puts((TEXT_COLS - l), CH_ROW_B3, v, CH_C_REV);
}
