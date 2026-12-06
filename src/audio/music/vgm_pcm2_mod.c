// 動的 SRAM ローダブルドライバー第 5 号: "vgm.pcm2"（OKIM6295 / K054539 / C352）モジュール本体（2026-11-27）。
// - vgm_extra2.c を SGNANO_PCM2_MOD=1 で取り込み、コード重複ゼロで再配置可能モジュール化する。
#include "mod/sgmod.h"
#include "vgm_pcm2_mod.h"

#include <stddef.h>
#include <stdint.h>

static const vgm_pcm2_host_t *g_host;

__attribute__((optimize("no-tree-loop-distribute-patterns"))) void *
memset(void *dst, int c, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    while ((n--)) {
        *p++ = (uint8_t)c;
        __asm__ volatile("" ::: "memory");
    }
    return dst;
}
__attribute__((optimize("no-tree-loop-distribute-patterns"))) void *
memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while ((n--)) {
        *d++ = (*(s++));
        __asm__ volatile("" ::: "memory");
    }
    return dst;
}

void *vgm_alloc(uint32_t bytes) {
    return (((g_host && g_host->alloc) ? g_host->alloc(bytes) : NULL));
}
void vgm_free(void *p) {
    if ((g_host && g_host->free))
        g_host->free(p);
}
void *vgm_alloc_fast(uint32_t bytes) {
    return (
        ((g_host && g_host->alloc_fast) ? g_host->alloc_fast(bytes) : NULL));
}
void vgm_free_fast(void *p) {
    if ((g_host && g_host->free_fast))
        g_host->free_fast(p);
}
uint8_t vgm_page_byte(uint32_t off) {
    return (((g_host && g_host->page_byte) ? g_host->page_byte(off) : 0xFFu));
}
void mb_gate_clear_qmi_self(void) {
    if ((g_host && g_host->gate_clear_qmi_self))
        g_host->gate_clear_qmi_self();
}

static double mod_pow(double x, double y) {
    return (((g_host && g_host->pow_d) ? g_host->pow_d(x, y) : 0.0));
}
static double mod_sqrt(double x) {
    return (((g_host && g_host->sqrt_d) ? g_host->sqrt_d(x) : 0.0));
}
static double mod_floor(double x) {
    return (((g_host && g_host->floor_d) ? g_host->floor_d(x) : 0.0));
}

#define SGNANO_PCM2_MOD 1
#define pow(x, y) mod_pow((x), (y))
#define sqrt(x) mod_sqrt((x))
#define floor(x) mod_floor((x))

#include "vgm_extra2.c"

#undef pow
#undef sqrt
#undef floor

int vgm_pcm2_mod_init(const sgmod_ctx_t *ctx, void *iface,
                      uint32_t iface_size) {
    if ((((!ctx) || (!iface)) || (iface_size < sizeof(vgm_pcm2_api_t))))
        return SGMOD_EINVAL;
    g_host = (const vgm_pcm2_host_t *)ctx->host_api;
    if ((!g_host))
        return SGMOD_EINVAL;
    vgm_pcm2_api_t *a = (vgm_pcm2_api_t *)iface;
    a->oki6295_open = vgm_oki6295_open;
    a->oki6295_rom = vgm_oki6295_rom;
    a->oki6295_write = vgm_oki6295_write;
    a->oki6295_render = vgm_oki6295_render;
    a->k054539_open = vgm_k054539_open;
    a->k054539_rom = vgm_k054539_rom;
    a->k054539_write = vgm_k054539_write;
    a->k054539_render = vgm_k054539_render;
    a->c352_open = vgm_c352_open;
    a->c352_rom = vgm_c352_rom;
    a->c352_write = vgm_c352_write;
    a->c352_render = vgm_c352_render;
    a->close = vgm_extra2_close;
    return SGMOD_OK;
}

__attribute__((section(".sgmod_header"), used))
const sgmod_hdr_t sgmod_header = {
    SGMOD_MAGIC,
    SGMOD_VERSION,
    SGMOD_KIND_AUDIO,
    (((SGMOD_F_SRAM_PREFER | SGMOD_F_FLASH_OK) | SGMOD_F_REENTRANT)),
    "vgm.pcm2",
    0u,
    0u,
    0u,
    (uint32_t)(uintptr_t)(&vgm_pcm2_mod_init),
    {0u, 0u},
    0u,
};
