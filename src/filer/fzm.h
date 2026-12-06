// ファイラーの ZMODEM（2026-10-16）。R = PC から受け取っていまのフォルダへ（PC は sz）、S = カーソルのファイルを PC へ（PC は rz）。
// PC の側は scripts/zm.sh（lrzsz）。説明は fzm.c
#ifndef SGNANO_FILER_FZM_H
#define SGNANO_FILER_FZM_H

#include <stdbool.h>
#include <stdint.h>

// 始める（アプリ時間に）。cwd = いまのフォルダ（"A:/dir"）、abs = 送るファイル。FB を隠す。走らせるのは fzm_work（開始後）
bool fzm_start_receive(const char *cwd, const char **why);
bool fzm_start_send(const char *abs, const char *name, uint32_t size,
                    uint32_t mtime, const char **why);
bool fzm_active(void);                  // 始めてから、結果を受け取るまで
void fzm_cancel(void);                  // ESC
void fzm_status(char *buf, unsigned n); // 画面の知らせの行
bool fzm_result(
    bool *ok, bool *received, char *text,
    unsigned
        n); // 終わったら 1 度だけ true（アプリ時間に。FB を戻して置き場を返す）
// 頼まれている印（SRAM の変数）。filer_work はこれを見てから fzm_work（フラッシュ）を呼ぶ（2026-10-17。毎周フラッシュの関数を
// 呼んでいて、FB の表示中にアプリ時間の外でフラッシュを読んでいた）
extern volatile bool fzm_want;
void fzm_work(
    void); // 開始後の長い仕事（filer_work から。終わるまで戻らない、中で app_yield）

#endif
