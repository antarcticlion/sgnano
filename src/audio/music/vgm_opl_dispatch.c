// 動的 SRAM ローダブルドライバー第 1 号: ymfm.opl のファーム側ディスパッチャ（2026-11-27）。
// - 起動時に sgmod 目録へ "ymfm.opl"（SRAM 再配置版＋フラッシュフォールバック版）を登録。
// - OPL 曲再生時に vgm_opl_mod_acquire() で空き SRAM のどこへでもロード（不足時はフラッシュ版で実行）。
// - vgm_engine.c からの既存の vgm_ym3526_* / vgm_ym3812_* / vgm_ymf262_* 呼び出しをそのまま中継する。
#include "audio/music/vgm_opl_mod.h"
#include "audio/music/vgm_chips.h"
#include "mod/sgmod.h"
#include "mem/vmem.h"

#include <stdio.h>
#include <string.h>

// 自動生成されたフラッシュ上の再配置可能モジュールバイナリ（build/generated/sgmod_ymfm_opl.c）
extern const uint8_t sgmod_ymfm_opl_blob[];
extern const uint32_t sgmod_ymfm_opl_blob_size;

// フラッシュフォールバック版（vgm_ymfm_opl.cpp を SGNANO_OPL_FLASH_FALLBACK=1 でコンパイル）
extern bool vgm_opl_fb_ym3526_open(uint32_t clock);
extern void vgm_opl_fb_ym3526_write(uint8_t reg, uint8_t data);
extern void vgm_opl_fb_ym3526_render(int32_t *mix, unsigned frames);
extern bool vgm_opl_fb_ym3812_open(uint32_t clock);
extern void vgm_opl_fb_ym3812_write(uint8_t reg, uint8_t data);
extern void vgm_opl_fb_ym3812_render(int32_t *mix, unsigned frames);
extern bool vgm_opl_fb_ymf262_open(uint32_t clock);
extern void vgm_opl_fb_ymf262_write(unsigned port, uint8_t reg, uint8_t data);
extern void vgm_opl_fb_ymf262_render(int32_t *mix, unsigned frames);
extern const void *vgm_opl_fb_state(unsigned which);
extern void vgm_opl_fb_close(void);

static int vgm_opl_flash_init(const sgmod_ctx_t *ctx, void *iface,
                              uint32_t iface_size) {
    (void)ctx;
    if (((!iface) || (iface_size < sizeof(vgm_opl_api_t))))
        return SGMOD_EINVAL;
    vgm_opl_api_t *a = (vgm_opl_api_t *)iface;
    a->ym3526_open = vgm_opl_fb_ym3526_open;
    a->ym3526_write = vgm_opl_fb_ym3526_write;
    a->ym3526_render = vgm_opl_fb_ym3526_render;
    a->ym3812_open = vgm_opl_fb_ym3812_open;
    a->ym3812_write = vgm_opl_fb_ym3812_write;
    a->ym3812_render = vgm_opl_fb_ym3812_render;
    a->ymf262_open = vgm_opl_fb_ymf262_open;
    a->ymf262_write = vgm_opl_fb_ymf262_write;
    a->ymf262_render = vgm_opl_fb_ymf262_render;
    a->state = vgm_opl_fb_state;
    a->close = vgm_opl_fb_close;
    return SGMOD_OK;
}

static vgm_opl_api_t cur_api;
static sgmod_handle_t cur_handle = {.slot = -1};
static bool registered;

static void *sram_alloc_cb(size_t bytes, size_t align, const char *tag) {
    return vmem_alloc(bytes, align, VMEM_PLANE, tag);
}
static void sram_free_cb(void *p) {
    vmem_free(p);
}

void vgm_sgmod_ensure_init(void) {
    static bool mod_inited;
    if ((!mod_inited)) {
        const sgmod_alloc_t ops = {sram_alloc_cb, sram_free_cb, NULL, NULL};
        sgmod_init((&ops));
        mod_inited = true;
    }
}

void vgm_opl_mod_register(void) {
    if (registered)
        return;
    vgm_sgmod_ensure_init();
    const int rc = sgmod_register_rom(
        sgmod_ymfm_opl_blob, sgmod_ymfm_opl_blob_size, vgm_opl_flash_init);
    if ((rc < 0))
        printf("[sgmod] register ymfm.opl failed (%d)\n", rc);
    else {
        printf(
            "[sgmod] registered ymfm.opl (%lu B blob, flash fallback ready)\n",
            (unsigned long)sgmod_ymfm_opl_blob_size);
        registered = true;
    }
}

bool vgm_opl_mod_acquire(bool *in_sram) {
    if (in_sram)
        *in_sram = false;
    if ((!registered))
        vgm_opl_mod_register();
    if ((cur_handle.slot >= 0)) {
        if (in_sram)
            *in_sram = cur_handle.in_sram;
        return true;
    }
    static const vgm_opl_host_t host = {vgm_alloc_fast, vgm_free_fast};
    memset((&cur_api), 0, sizeof cur_api);
    const int rc = sgmod_link("ymfm.opl", (&host), (&cur_api), sizeof cur_api,
                              (&cur_handle));
    if ((rc != SGMOD_OK)) {
        printf("[sgmod] link ymfm.opl failed (%d)\n", rc);
        return false;
    }
    if (in_sram)
        *in_sram = cur_handle.in_sram;
    printf("[sgmod] ymfm.opl loaded in %s (%p, %lu B)\n",
           (cur_handle.in_sram ? "SRAM" : "FLASH fallback"), cur_handle.base,
           (unsigned long)cur_handle.size);
    return true;
}

void vgm_opl_mod_release(void) {
    if ((cur_handle.slot < 0))
        return;
    if (cur_api.close)
        cur_api.close();
    (void)sgmod_unlink((&cur_handle));
    memset((&cur_api), 0, sizeof cur_api);
}

// vgm_engine.c / vgm_ymfm.cpp からの既存 C 呼び出し口
bool vgm_ym3526_open(uint32_t clock) {
    return ((cur_api.ym3526_open ? cur_api.ym3526_open(clock) : false));
}
void vgm_ym3526_write(uint8_t reg, uint8_t data) {
    if (cur_api.ym3526_write)
        cur_api.ym3526_write(reg, data);
}
void vgm_ym3526_render(int32_t *mix, unsigned n) {
    if (cur_api.ym3526_render)
        cur_api.ym3526_render(mix, n);
}
bool vgm_ym3812_open(uint32_t clock) {
    return ((cur_api.ym3812_open ? cur_api.ym3812_open(clock) : false));
}
void vgm_ym3812_write(uint8_t reg, uint8_t data) {
    if (cur_api.ym3812_write)
        cur_api.ym3812_write(reg, data);
}
void vgm_ym3812_render(int32_t *mix, unsigned n) {
    if (cur_api.ym3812_render)
        cur_api.ym3812_render(mix, n);
}
bool vgm_ymf262_open(uint32_t clock) {
    return ((cur_api.ymf262_open ? cur_api.ymf262_open(clock) : false));
}
void vgm_ymf262_write(unsigned p, uint8_t r, uint8_t d) {
    if (cur_api.ymf262_write)
        cur_api.ymf262_write(p, r, d);
}
void vgm_ymf262_render(int32_t *mix, unsigned n) {
    if (cur_api.ymf262_render)
        cur_api.ymf262_render(mix, n);
}
const void *vgm_ymfm_opl_state(unsigned which) {
    return ((cur_api.state ? cur_api.state(which) : NULL));
}
void vgm_ymfm_opl_close(void) {
    if (cur_api.close)
        cur_api.close();
}
