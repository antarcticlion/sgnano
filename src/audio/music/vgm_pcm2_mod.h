// 動的 SRAM ローダブルドライバー第 5 号: "vgm.pcm2"（OKIM6295 / K054539 / C352）のインターフェース（2026-11-27）。
#ifndef VGM_PCM2_MOD_H
#define VGM_PCM2_MOD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *(*alloc)(uint32_t bytes);
    void (*free)(void *p);
    void *(*alloc_fast)(uint32_t bytes);
    void (*free_fast)(void *p);
    uint8_t (*page_byte)(uint32_t off);
    void (*gate_clear_qmi_self)(void);
    double (*pow_d)(double x, double y);
    double (*sqrt_d)(double x);
    double (*floor_d)(double x);
} vgm_pcm2_host_t;

typedef struct {
    bool (*oki6295_open)(uint32_t clock, bool pin7);
    void (*oki6295_rom)(uint32_t rom_size, uint32_t start, const uint8_t *data,
                        uint32_t len);
    void (*oki6295_write)(uint8_t reg, uint8_t data);
    void (*oki6295_render)(int32_t *mix, unsigned frames);
    bool (*k054539_open)(uint32_t clock, uint8_t flags);
    void (*k054539_rom)(uint32_t rom_size, uint32_t start, const uint8_t *data,
                        uint32_t len);
    void (*k054539_write)(uint16_t offset, uint8_t data);
    void (*k054539_render)(int32_t *mix, unsigned frames);
    bool (*c352_open)(uint32_t clock, bool mute_rear);
    void (*c352_rom)(uint32_t rom_size, uint32_t start, const uint8_t *data,
                     uint32_t len);
    void (*c352_write)(uint16_t offset, uint16_t data);
    void (*c352_render)(int32_t *mix, unsigned frames);
    void (*close)(void);
} vgm_pcm2_api_t;

void vgm_pcm2_mod_register(void);
bool vgm_pcm2_mod_acquire(bool *in_sram);
void vgm_pcm2_mod_release(void);

void vgm_sgmod_ensure_init(void);

#ifdef __cplusplus
}
#endif
#endif
