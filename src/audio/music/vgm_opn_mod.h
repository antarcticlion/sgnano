// 動的 SRAM ローダブルドライバー第 3 号: "ymfm.opn"（YM2203 / YM2608 / YM2610 / YM2612 / YM2149 / AY-3-8910）のインターフェース（2026-11-27）。
#ifndef VGM_OPN_MOD_H
#define VGM_OPN_MOD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ホスト（ファーム）からモジュールへ渡すサービス
typedef struct {
    void *(*alloc_fast)(uint32_t bytes);
    void (*free_fast)(void *p);
    void *(*alloc)(uint32_t bytes);
    void (*free)(void *p);
    const uint8_t *ym2608_rhythm_rom;
    uint32_t ym2608_rhythm_rom_size;
} vgm_opn_host_t;

// モジュール（SRAM 再配置版 or フラッシュフォールバック版）が返す関数表
typedef struct {
    bool (*opn_open)(unsigned i, uint32_t clock);
    void (*opn_write)(unsigned i, uint8_t reg, uint8_t data);
    void (*opn_render)(unsigned i, int32_t *mix, unsigned frames);
    void (*opn_set_ssg_pct)(unsigned pct);
    unsigned (*opn_ssg_pct)(void);
    bool (*ssg_open)(unsigned i, uint32_t clock);
    void (*ssg_write)(unsigned i, uint8_t reg, uint8_t data);
    void (*ssg_set_stereo)(unsigned i, uint8_t mask);
    void (*ssg_render)(int32_t *mix, unsigned frames);
    bool (*ym2612_open)(unsigned i, uint32_t clock);
    void (*ym2612_write)(unsigned i, unsigned port, uint8_t reg, uint8_t data);
    void (*ym2612_dac)(unsigned i, uint8_t data);
    void (*ym2612_render)(unsigned i, int32_t *mix, unsigned frames);
    bool (*ym2610_open)(uint32_t clock, bool is_b);
    void (*ym2610_write)(unsigned port, uint8_t reg, uint8_t data);
    void (*ym2610_rom)(uint8_t type, uint32_t rom_size, uint32_t start,
                       const uint8_t *data, uint32_t len);
    void (*ym2610_render)(int32_t *mix, unsigned frames);
    bool (*ym2608_open)(uint32_t clock);
    void (*ym2608_write)(unsigned port, uint8_t reg, uint8_t data);
    void (*ym2608_rom)(uint8_t type, uint32_t rom_size, uint32_t start,
                       const uint8_t *data, uint32_t len);
    void (*ym2608_render)(int32_t *mix, unsigned frames);
    const void *(*state)(unsigned which);
    void (*close)(void);
} vgm_opn_api_t;

// ファーム側の登録・ロード・解放（vgm_opn_dispatch.c）
void vgm_opn_mod_register(void);
bool vgm_opn_mod_acquire(bool *in_sram);
void vgm_opn_mod_release(void);

// 共通 sgmod 初期化（vgm_opl_dispatch.c）
void vgm_sgmod_ensure_init(void);

#ifdef __cplusplus
}
#endif
#endif
