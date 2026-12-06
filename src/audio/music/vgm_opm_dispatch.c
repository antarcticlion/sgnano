// 動的 SRAM ローダブルドライバー第 2 号: ymfm.opm（YM2151）のファーム側ディスパッチャ（2026-11-27）。
// - 起動時／初回再生時に sgmod 目録へ "ymfm.opm"（SRAM 再配置版＋フラッシュフォールバック版）を登録。
// - OPM 曲再生時に vgm_opm_mod_acquire() で空き SRAM のどこへでもロード（不足時はフラッシュ版で実行）。
#include "audio/music/vgm_opm_mod.h"
#include "audio/music/vgm_chips.h"
#include "mod/sgmod.h"

#include <stdio.h>
#include <string.h>

extern const uint8_t sgmod_ymfm_opm_blob[];
extern const uint32_t sgmod_ymfm_opm_blob_size;

extern bool vgm_opm_fb_open(uint32_t clock);
extern void vgm_opm_fb_write(uint8_t reg, uint8_t data);
extern void vgm_opm_fb_render(int32_t *mix, unsigned frames);
extern const void *vgm_opm_fb_state(void);
extern void vgm_opm_fb_close(void);

static int vgm_opm_flash_init(const sgmod_ctx_t *ctx, void *iface,
                              uint32_t iface_size) {
    (void)ctx;
    if (((!iface) || (iface_size < sizeof(vgm_opm_api_t))))
        return SGMOD_EINVAL;
    vgm_opm_api_t *a = (vgm_opm_api_t *)iface;
    a->opm_open = vgm_opm_fb_open;
    a->opm_write = vgm_opm_fb_write;
    a->opm_render = vgm_opm_fb_render;
    a->state = vgm_opm_fb_state;
    a->close = vgm_opm_fb_close;
    return SGMOD_OK;
}

static vgm_opm_api_t cur_api;
static sgmod_handle_t cur_handle = {.slot = -1};
static bool registered;

void vgm_opm_mod_register(void) {
    if (registered)
        return;
    vgm_sgmod_ensure_init();
    const int rc = sgmod_register_rom(
        sgmod_ymfm_opm_blob, sgmod_ymfm_opm_blob_size, vgm_opm_flash_init);
    if ((rc < 0))
        printf("[sgmod] register ymfm.opm failed (%d)\n", rc);
    else {
        printf(
            "[sgmod] registered ymfm.opm (%lu B blob, flash fallback ready)\n",
            (unsigned long)sgmod_ymfm_opm_blob_size);
        registered = true;
    }
}

bool vgm_opm_mod_acquire(bool *in_sram) {
    if (in_sram)
        *in_sram = false;
    if ((!registered))
        vgm_opm_mod_register();
    if ((cur_handle.slot >= 0)) {
        if (in_sram)
            *in_sram = cur_handle.in_sram;
        return true;
    }
    static const vgm_opm_host_t host = {vgm_alloc_fast, vgm_free_fast};
    memset((&cur_api), 0, sizeof cur_api);
    const int rc = sgmod_link("ymfm.opm", (&host), (&cur_api), sizeof cur_api,
                              (&cur_handle));
    if ((rc != SGMOD_OK)) {
        printf("[sgmod] link ymfm.opm failed (%d)\n", rc);
        return false;
    }
    if (in_sram)
        *in_sram = cur_handle.in_sram;
    printf("[sgmod] ymfm.opm loaded in %s (%p, %lu B)\n",
           (cur_handle.in_sram ? "SRAM" : "FLASH fallback"), cur_handle.base,
           (unsigned long)cur_handle.size);
    return true;
}

void vgm_opm_mod_release(void) {
    if ((cur_handle.slot < 0))
        return;
    if (cur_api.close)
        cur_api.close();
    (void)sgmod_unlink((&cur_handle));
    memset((&cur_api), 0, sizeof cur_api);
}

// vgm_engine.c / vgm_ymfm.cpp からの既存 C 呼び出し口
bool vgm_opm_open(uint32_t clock) {
    return ((cur_api.opm_open ? cur_api.opm_open(clock) : false));
}
void vgm_opm_write(uint8_t reg, uint8_t data) {
    if (cur_api.opm_write)
        cur_api.opm_write(reg, data);
}
void vgm_opm_render(int32_t *mix, unsigned n) {
    if (cur_api.opm_render)
        cur_api.opm_render(mix, n);
}
const void *vgm_ymfm_opm_state(void) {
    return ((cur_api.state ? cur_api.state() : NULL));
}
void vgm_ymfm_opm_close(void) {
    if (cur_api.close)
        cur_api.close();
}
