// 動的 SRAM ローダブルドライバー第 2 号: "ymfm.opm"（YM2151）のインターフェース（2026-11-27）。
#ifndef VGM_OPM_MOD_H
#define VGM_OPM_MOD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ホスト（ファーム）からモジュールへ渡すサービス（最小限）
typedef struct {
    void *(*alloc_fast)(uint32_t bytes);
    void (*free_fast)(void *p);
} vgm_opm_host_t;

// モジュール（SRAM 再配置版 or フラッシュフォールバック版）が返す関数表
typedef struct {
    bool (*opm_open)(uint32_t clock);
    void (*opm_write)(uint8_t reg, uint8_t data);
    void (*opm_render)(int32_t *mix, unsigned frames);
    const void *(*state)(void);
    void (*close)(void);
} vgm_opm_api_t;

// ファーム側の登録・ロード・解放（vgm_opm_dispatch.c）
void vgm_opm_mod_register(void);
bool vgm_opm_mod_acquire(bool *in_sram);
void vgm_opm_mod_release(void);

// 共通 sgmod 初期化（vgm_opl_dispatch.c）
void vgm_sgmod_ensure_init(void);

#ifdef __cplusplus
}
#endif
#endif
