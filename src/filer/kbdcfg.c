// キーボードのロケール（配列）。説明は kbdcfg.h。
#include "filer/kbdcfg.h"

#include <stdio.h>
#include <string.h>

static const kbd_locale_t LOCALES[] = {
    {"en", "English AT104", USBKBD_LAYOUT_US},
    {"en_mac", "English Macintosh", USBKBD_LAYOUT_US},
    {"en_sun", "English SUN Type6/7", USBKBD_LAYOUT_US},
    {"en_hpux", "English HP-UX", USBKBD_LAYOUT_US},
    {"en_sgi", "English SGI", USBKBD_LAYOUT_US},
    {"ja", "日本語 OADG109", USBKBD_LAYOUT_JIS},
    {"ja_pc98", "日本語 PC98", USBKBD_LAYOUT_PC98},
    {"ja_pc88", "日本語 PC-8801mk2SR", USBKBD_LAYOUT_PC98},
    {"ja_x68k", "日本語 X68000Z", USBKBD_LAYOUT_PC98},
    {"ja_nicola", "日本語 親指シフト", USBKBD_LAYOUT_NICOLA},
    {"ja_mtron", "日本語 μTRONキーボード", USBKBD_LAYOUT_JIS},
    {"ja_ax", "日本語 AXキーボード", USBKBD_LAYOUT_JIS},
    {"ja_sun", "日本語 Sun日本語USBキーボード", USBKBD_LAYOUT_JIS},
    {"ko", "한국어 AT103/106", USBKBD_LAYOUT_US},
    {"zh_TW", "中文（台灣） AT104", USBKBD_LAYOUT_US},
    {"zh_CN", "中文（中国） AT104", USBKBD_LAYOUT_US},
    {"fr", "Français AZERTY", USBKBD_LAYOUT_FR},
    {"de", "Deutsch QWERTZ", USBKBD_LAYOUT_DE},
    {"es", "Español", USBKBD_LAYOUT_ES},
    {"pt", "Português", USBKBD_LAYOUT_PT},
    {"it", "Italiano", USBKBD_LAYOUT_IT},
};

static char cur_code[16] = "en";

// 選べるキーボードのロケールの一覧（設定の窓が並べる）
unsigned kbd_locales(kbd_locale_t *out, unsigned max) {
    unsigned n = 0;
    for (unsigned i = 0;
         ((i < (sizeof LOCALES / sizeof LOCALES[0])) && (n < max)); (i++))
        out[(n++)] = LOCALES[i];
    return n;
}

const char *kbd_locale_code(void) {
    return cur_code;
}

// いまのロケールの表示名（知らない値なら先頭の English AT104）
const char *kbd_locale_name(void) {
    for (unsigned i = 0; (i < (sizeof LOCALES / sizeof LOCALES[0])); (i++))
        if ((!strcmp(cur_code, LOCALES[i].code)))
            return LOCALES[i].name;
    return LOCALES[0].name;
}

// ロケールを選び、USB キーボードの配列を切り替える。知らない値なら false（呼び手が既定に戻す）
bool kbd_set_locale(const char *code) {
    if ((!code))
        return false;
    for (unsigned i = 0; (i < (sizeof LOCALES / sizeof LOCALES[0])); (i++)) {
        if (strcmp(code, LOCALES[i].code))
            continue;
        snprintf(cur_code, sizeof cur_code, "%s", LOCALES[i].code);
        usbkbd_set_layout(LOCALES[i].layout);
        printf("[kbd] locale %s (%s), layout %s\n", LOCALES[i].code,
               LOCALES[i].name, usbkbd_layout_name(LOCALES[i].layout));
        return true;
    }
    return false;
}
