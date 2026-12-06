// ファイラーのコピー・移動の行き先を選ぶ窓（2026-10-18）。説明は ftree.c
#ifndef SGNANO_FILER_FTREE_H
#define SGNANO_FILER_FTREE_H

#include <stdbool.h>
#include <stdint.h>

#define FTREE_DRIVES 20u

// 行き先にできるドライブ（ファイラーが渡す）
typedef struct {
    char letter;    // 'A'..（ファイラーのドライブ文字）
    uint8_t kind;   // FCOPY_DST_FAT / FCOPY_DST_FDD / FCOPY_DST_FS（fcopy.h）
    uint8_t idx;    // usbmsc の番号（FAT・FS）
    uint8_t fstype; // FCOPY_DST_FS のとき FSV_EXFAT / FSV_NTFS
    uint32_t plba;  // 区画の先頭
} ftree_drive_t;

// 開く（アプリ時間に）。drv[0..n-1] = 行き先にできるドライブ、first = はじめに出すドライブ（drv の添字）、title = 窓の表題（「コピー先」など）
bool ftree_open(const ftree_drive_t *drv, unsigned n, unsigned first,
                const char *title);
bool ftree_active(void);
bool ftree_key(int key);   // キーを受けた（窓が開いている間はどのキーも受ける）
void ftree_app_time(void); // 木を読み進める（アプリ時間に毎フレーム）
bool ftree_take_dirty(void); // 描き直しが要る（読んだら下ろす）
void ftree_draw(void); // 一覧の場所（2〜26 行目）に描く（text_compose の中で）
// 決めた・やめた: 1 度だけ true。決めたら *drive = drv の添字・path = ドライブの中のフォルダ（"" = ルート、"A/B"）、やめたら *drive = -1
bool ftree_result(int *drive, char *path, unsigned n);

#endif
