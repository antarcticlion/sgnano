// 動的 SRAM ローダブルドライバー第 1 号: ymfm.opl (YM3526 / YM3812 / YMF262) の口（2026-11-27）。
#ifndef SGNANO_AUDIO_VGM_OPL_MOD_H
#define SGNANO_AUDIO_VGM_OPL_MOD_H

#include <stdbool.h>
#include <stdint.h>

// ファーム側からモジュールへ渡すホスト API
typedef struct {
    void *(*alloc_fast)(uint32_t bytes);
    void (*free_fast)(void *ptr);
} vgm_opl_host_t;

// モジュール（SRAM 再配置版 or フラッシュフォールバック版）が返す関数テーブル
typedef struct {
    bool (*ym3526_open)(uint32_t clock);
    void (*ym3526_write)(uint8_t reg, uint8_t data);
    void (*ym3526_render)(int32_t *mix, unsigned frames);
    bool (*ym3812_open)(uint32_t clock);
    void (*ym3812_write)(uint8_t reg, uint8_t data);
    void (*ym3812_render)(int32_t *mix, unsigned frames);
    bool (*ymf262_open)(uint32_t clock);
    void (*ymf262_write)(unsigned port, uint8_t reg, uint8_t data);
    void (*ymf262_render)(int32_t *mix, unsigned frames);
    const void *(*state)(unsigned which);
    void (*close)(void);
} vgm_opl_api_t;

// ファーム側の動的ロード制御（music.c から呼ぶ）
bool vgm_opl_mod_acquire(bool *in_sram);
void vgm_opl_mod_release(void);
void vgm_opl_mod_register(void);

#endif
