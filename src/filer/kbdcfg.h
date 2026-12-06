// キーボードのロケール（配列）（2026-11-03）。
// 対応するのは、このファームウェアが入力に使う英語（US 104）・日本語（109）・韓国語（103/106。英字は US と同じ）。
// 設定ファイルへの保存は settings.c がまとめて行う（S:/SystemSettings/SystemSettings.cfg の kbd=）。
#ifndef SGNANO_FILER_KBDCFG_H
#define SGNANO_FILER_KBDCFG_H

#include <stdbool.h>
#include "input/usbkbd.h"

#define KBD_LOCALES_MAX 32
typedef struct {
    const char *code;
    const char *name;
    usbkbd_layout_t layout;
} kbd_locale_t;

unsigned kbd_locales(kbd_locale_t *out, unsigned max); // 設定の窓に出す一覧
const char *kbd_locale_code(void);     // いまの符号（"en" "ja" "ko"）
const char *kbd_locale_name(void);     // いまの名前
bool kbd_set_locale(const char *code); // 選ぶ（usbkbd_set_layout も呼ぶ）

#endif
