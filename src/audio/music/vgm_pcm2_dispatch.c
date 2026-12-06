// 動的 SRAM ローダブルドライバー第 5 号: vgm.pcm2（OKIM6295 / K054539 / C352）のファーム側ディスパッチャ（2026-11-27）。
#include "audio/music/vgm_pcm2_mod.h"
#include "audio/music/vgm_chips.h"
#include "mod/sgmod.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

extern const uint8_t sgmod_vgm_pcm2_blob[];
extern const uint32_t sgmod_vgm_pcm2_blob_size;

extern void mb_gate_clear_qmi_self(void);

extern bool vgm_pcm2_fb_oki6295_open(uint32_t clock, bool pin7);
extern void vgm_pcm2_fb_oki6295_rom(uint32_t rom_size, uint32_t start,
                                    const uint8_t *data, uint32_t len);
extern void vgm_pcm2_fb_oki6295_write(uint8_t reg, uint8_t data);
extern void vgm_pcm2_fb_oki6295_render(int32_t *mix, unsigned frames);
extern bool vgm_pcm2_fb_k054539_open(uint32_t clock, uint8_t flags);
extern void vgm_pcm2_fb_k054539_rom(uint32_t rom_size, uint32_t start,
                                    const uint8_t *data, uint32_t len);
extern void vgm_pcm2_fb_k054539_write(uint16_t offset, uint8_t data);
extern void vgm_pcm2_fb_k054539_render(int32_t *mix, unsigned frames);
extern bool vgm_pcm2_fb_c352_open(uint32_t clock, bool mute_rear);
extern void vgm_pcm2_fb_c352_rom(uint32_t rom_size, uint32_t start,
                                 const uint8_t *data, uint32_t len);
extern void vgm_pcm2_fb_c352_write(uint16_t offset, uint16_t data);
extern void vgm_pcm2_fb_c352_render(int32_t *mix, unsigned frames);
extern void vgm_pcm2_fb_close(void);

static int vgm_pcm2_flash_init(const sgmod_ctx_t *ctx, void *iface,
                               uint32_t iface_size) {
    (void)ctx;
    if (((!iface) || (iface_size < sizeof(vgm_pcm2_api_t))))
        return SGMOD_EINVAL;
    vgm_pcm2_api_t *a = (vgm_pcm2_api_t *)iface;
    a->oki6295_open = vgm_pcm2_fb_oki6295_open;
    a->oki6295_rom = vgm_pcm2_fb_oki6295_rom;
    a->oki6295_write = vgm_pcm2_fb_oki6295_write;
    a->oki6295_render = vgm_pcm2_fb_oki6295_render;
    a->k054539_open = vgm_pcm2_fb_k054539_open;
    a->k054539_rom = vgm_pcm2_fb_k054539_rom;
    a->k054539_write = vgm_pcm2_fb_k054539_write;
    a->k054539_render = vgm_pcm2_fb_k054539_render;
    a->c352_open = vgm_pcm2_fb_c352_open;
    a->c352_rom = vgm_pcm2_fb_c352_rom;
    a->c352_write = vgm_pcm2_fb_c352_write;
    a->c352_render = vgm_pcm2_fb_c352_render;
    a->close = vgm_pcm2_fb_close;
    return SGMOD_OK;
}

static vgm_pcm2_api_t cur_api;
static sgmod_handle_t cur_handle = {.slot = -1};
static bool registered;

void vgm_pcm2_mod_register(void) {
    if (registered)
        return;
    vgm_sgmod_ensure_init();
    const int rc = sgmod_register_rom(
        sgmod_vgm_pcm2_blob, sgmod_vgm_pcm2_blob_size, vgm_pcm2_flash_init);
    if ((rc < 0))
        printf("[sgmod] register vgm.pcm2 failed (%d)\n", rc);
    else {
        printf(
            "[sgmod] registered vgm.pcm2 (%lu B blob, flash fallback ready)\n",
            (unsigned long)sgmod_vgm_pcm2_blob_size);
        registered = true;
    }
}

bool vgm_pcm2_mod_acquire(bool *in_sram) {
    if (in_sram)
        *in_sram = false;
    if ((!registered))
        vgm_pcm2_mod_register();
    if ((cur_handle.slot >= 0)) {
        if (in_sram)
            *in_sram = cur_handle.in_sram;
        return true;
    }
    static const vgm_pcm2_host_t host = {
        vgm_alloc,     vgm_free,      vgm_alloc_fast,
        vgm_free_fast, vgm_page_byte, mb_gate_clear_qmi_self,
        pow,           sqrt,          floor,
    };
    memset((&cur_api), 0, sizeof cur_api);
    const int rc = sgmod_link("vgm.pcm2", (&host), (&cur_api), sizeof cur_api,
                              (&cur_handle));
    if ((rc != SGMOD_OK)) {
        printf("[sgmod] link vgm.pcm2 failed (%d)\n", rc);
        return false;
    }
    if (in_sram)
        *in_sram = cur_handle.in_sram;
    printf("[sgmod] vgm.pcm2 loaded in %s (%p, %lu B)\n",
           (cur_handle.in_sram ? "SRAM" : "FLASH fallback"), cur_handle.base,
           (unsigned long)cur_handle.size);
    return true;
}

void vgm_pcm2_mod_release(void) {
    if ((cur_handle.slot < 0))
        return;
    if (cur_api.close)
        cur_api.close();
    (void)sgmod_unlink((&cur_handle));
    memset((&cur_api), 0, sizeof cur_api);
}

// vgm_engine.c からの既存 C 呼び出し口
bool vgm_oki6295_open(uint32_t clock, bool pin7) {
    return ((cur_api.oki6295_open ? cur_api.oki6295_open(clock, pin7) : false));
}
void vgm_oki6295_rom(uint32_t rs, uint32_t st, const uint8_t *d, uint32_t l) {
    if (cur_api.oki6295_rom)
        cur_api.oki6295_rom(rs, st, d, l);
}
void vgm_oki6295_write(uint8_t r, uint8_t d) {
    if (cur_api.oki6295_write)
        cur_api.oki6295_write(r, d);
}
void vgm_oki6295_render(int32_t *m, unsigned n) {
    if (cur_api.oki6295_render)
        cur_api.oki6295_render(m, n);
}
bool vgm_k054539_open(uint32_t clock, uint8_t flags) {
    return (
        (cur_api.k054539_open ? cur_api.k054539_open(clock, flags) : false));
}
void vgm_k054539_rom(uint32_t rs, uint32_t st, const uint8_t *d, uint32_t l) {
    if (cur_api.k054539_rom)
        cur_api.k054539_rom(rs, st, d, l);
}
void vgm_k054539_write(uint16_t o, uint8_t d) {
    if (cur_api.k054539_write)
        cur_api.k054539_write(o, d);
}
void vgm_k054539_render(int32_t *m, unsigned n) {
    if (cur_api.k054539_render)
        cur_api.k054539_render(m, n);
}
bool vgm_c352_open(uint32_t clock, bool mute_rear) {
    return ((cur_api.c352_open ? cur_api.c352_open(clock, mute_rear) : false));
}
void vgm_c352_rom(uint32_t rs, uint32_t st, const uint8_t *d, uint32_t l) {
    if (cur_api.c352_rom)
        cur_api.c352_rom(rs, st, d, l);
}
void vgm_c352_write(uint16_t o, uint16_t d) {
    if (cur_api.c352_write)
        cur_api.c352_write(o, d);
}
void vgm_c352_render(int32_t *m, unsigned n) {
    if (cur_api.c352_render)
        cur_api.c352_render(m, n);
}
void vgm_extra2_close(void) {
    if (cur_api.close)
        cur_api.close();
}
