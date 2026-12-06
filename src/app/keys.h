// キーの表（2026-10-02 のリファクタリング）
//
// 【なぜ表にしたか】以前は main.c の `handle_key()` が約90キーを1つの switch で扱っていた
// （循環的複雑度 109、335行）。印字できるキーはすべて埋まっていて、機能を足すたびに
// 衝突を目で探していた（音源の f/t/T を移した件）。表にすると:
//   - 機能ごとのファイルに分けられる（映像・USB 入力・ストレージ・試験）
//   - **重複を起動時に機械的に検査できる**（app_keys_check）
//   - 引数だけ違うキー（usbufi_force(8, 0) など）を1つの処理関数で受けられる
//
// 表に無いキーは、従来どおりローレゾのデモ -> 音源の試験 の順に渡す（keys.c）。
#ifndef SGNANO_APP_KEYS_H
#define SGNANO_APP_KEYS_H

#include <stdbool.h>
#include <stdint.h>

// 処理関数。arg は表に書いた引数。表示経路を作り直したら true を返す
typedef bool (*app_key_fn)(int arg);

typedef struct {
    int16_t key; // 文字（Ctrl+英字は 0x01..0x1A）
    int16_t arg;
    app_key_fn fn;
} app_key_t;

typedef struct {
    const char *name; // 重複を報告するときに使う
    const app_key_t *keys;
    unsigned n;
} app_key_group_t;

// 機能ごとの表（それぞれのファイルが定義する）
extern const app_key_group_t app_keys_video;   // keys.c
extern const app_key_group_t app_keys_test;    // keys.c
extern const app_key_group_t app_keys_usb;     // keys_usb.c
extern const app_key_group_t app_keys_storage; // keys_usb.c

#endif
