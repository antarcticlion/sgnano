// 動的 SRAM ローダブルドライバー第 3 号: ymfm.opn のファーム側ディスパッチャ（2026-11-27）。
// - 起動時／初回再生時に sgmod 目録へ "ymfm.opn"（SRAM 再配置版＋フラッシュフォールバック版）を登録。
// - OPN/SSG 曲再生時に vgm_opn_mod_acquire() で空き SRAM のどこへでもロード（不足時はフラッシュ版で実行）。
#include "audio/music/vgm_opn_mod.h"
#include "audio/music/vgm_chips.h"
#include "audio/music/ym2608_rhythm_rom.h"
#include "mod/sgmod.h"

#include <stdio.h>
#include <string.h>

extern const uint8_t sgmod_ymfm_opn_blob[];
extern const uint32_t sgmod_ymfm_opn_blob_size;

extern bool vgm_opn_fb_open(unsigned i, uint32_t clock);
extern void vgm_opn_fb_write(unsigned i, uint8_t reg, uint8_t data);
extern void vgm_opn_fb_render(unsigned i, int32_t *mix, unsigned frames);
extern void vgm_opn_fb_set_ssg_pct(unsigned pct);
extern unsigned vgm_opn_fb_ssg_pct(void);
extern bool vgm_opn_fb_ssg_open(unsigned i, uint32_t clock);
extern void vgm_opn_fb_ssg_write(unsigned i, uint8_t reg, uint8_t data);
extern void vgm_opn_fb_ssg_set_stereo(unsigned i, uint8_t mask);
extern void vgm_opn_fb_ssg_render(int32_t *mix, unsigned frames);
extern bool vgm_opn_fb_ym2612_open(unsigned i, uint32_t clock);
extern void vgm_opn_fb_ym2612_write(unsigned i, unsigned port, uint8_t reg,
                                    uint8_t data);
extern void vgm_opn_fb_ym2612_dac(unsigned i, uint8_t data);
extern void vgm_opn_fb_ym2612_render(unsigned i, int32_t *mix, unsigned frames);
extern bool vgm_opn_fb_ym2610_open(uint32_t clock, bool is_b);
extern void vgm_opn_fb_ym2610_write(unsigned port, uint8_t reg, uint8_t data);
extern void vgm_opn_fb_ym2610_rom(uint8_t type, uint32_t rom_size,
                                  uint32_t start, const uint8_t *data,
                                  uint32_t len);
extern void vgm_opn_fb_ym2610_render(int32_t *mix, unsigned frames);
extern bool vgm_opn_fb_ym2608_open(uint32_t clock);
extern void vgm_opn_fb_ym2608_write(unsigned port, uint8_t reg, uint8_t data);
extern void vgm_opn_fb_ym2608_rom(uint8_t type, uint32_t rom_size,
                                  uint32_t start, const uint8_t *data,
                                  uint32_t len);
extern void vgm_opn_fb_ym2608_render(int32_t *mix, unsigned frames);
extern const void *vgm_opn_fb_state(unsigned which);
extern void vgm_opn_fb_close(void);

static int vgm_opn_flash_init(const sgmod_ctx_t *ctx, void *iface,
                              uint32_t iface_size) {
    (void)ctx;
    if (((!iface) || (iface_size < sizeof(vgm_opn_api_t))))
        return SGMOD_EINVAL;
    vgm_opn_api_t *a = (vgm_opn_api_t *)iface;
    a->opn_open = vgm_opn_fb_open;
    a->opn_write = vgm_opn_fb_write;
    a->opn_render = vgm_opn_fb_render;
    a->opn_set_ssg_pct = vgm_opn_fb_set_ssg_pct;
    a->opn_ssg_pct = vgm_opn_fb_ssg_pct;
    a->ssg_open = vgm_opn_fb_ssg_open;
    a->ssg_write = vgm_opn_fb_ssg_write;
    a->ssg_set_stereo = vgm_opn_fb_ssg_set_stereo;
    a->ssg_render = vgm_opn_fb_ssg_render;
    a->ym2612_open = vgm_opn_fb_ym2612_open;
    a->ym2612_write = vgm_opn_fb_ym2612_write;
    a->ym2612_dac = vgm_opn_fb_ym2612_dac;
    a->ym2612_render = vgm_opn_fb_ym2612_render;
    a->ym2610_open = vgm_opn_fb_ym2610_open;
    a->ym2610_write = vgm_opn_fb_ym2610_write;
    a->ym2610_rom = vgm_opn_fb_ym2610_rom;
    a->ym2610_render = vgm_opn_fb_ym2610_render;
    a->ym2608_open = vgm_opn_fb_ym2608_open;
    a->ym2608_write = vgm_opn_fb_ym2608_write;
    a->ym2608_rom = vgm_opn_fb_ym2608_rom;
    a->ym2608_render = vgm_opn_fb_ym2608_render;
    a->state = vgm_opn_fb_state;
    a->close = vgm_opn_fb_close;
    return SGMOD_OK;
}

static vgm_opn_api_t cur_api;
static sgmod_handle_t cur_handle = {.slot = -1};
static bool registered;
static uint32_t saved_ssg_pct = 76u;

void vgm_opn_mod_register(void) {
    if (registered)
        return;
    vgm_sgmod_ensure_init();
    const int rc = sgmod_register_rom(
        sgmod_ymfm_opn_blob, sgmod_ymfm_opn_blob_size, vgm_opn_flash_init);
    if ((rc < 0))
        printf("[sgmod] register ymfm.opn failed (%d)\n", rc);
    else {
        printf(
            "[sgmod] registered ymfm.opn (%lu B blob, flash fallback ready)\n",
            (unsigned long)sgmod_ymfm_opn_blob_size);
        registered = true;
    }
}

bool vgm_opn_mod_acquire(bool *in_sram) {
    if (in_sram)
        *in_sram = false;
    if ((!registered))
        vgm_opn_mod_register();
    if ((cur_handle.slot >= 0)) {
        if (in_sram)
            *in_sram = cur_handle.in_sram;
        return true;
    }
    static const vgm_opn_host_t host = {
        vgm_alloc_fast, vgm_free_fast,     vgm_alloc,
        vgm_free,       ym2608_rhythm_rom, (uint32_t)sizeof ym2608_rhythm_rom,
    };
    memset((&cur_api), 0, sizeof cur_api);
    const int rc = sgmod_link("ymfm.opn", (&host), (&cur_api), sizeof cur_api,
                              (&cur_handle));
    if ((rc != SGMOD_OK)) {
        printf("[sgmod] link ymfm.opn failed (%d)\n", rc);
        return false;
    }
    if (cur_api.opn_set_ssg_pct)
        cur_api.opn_set_ssg_pct(saved_ssg_pct);
    if (in_sram)
        *in_sram = cur_handle.in_sram;
    printf("[sgmod] ymfm.opn loaded in %s (%p, %lu B)\n",
           (cur_handle.in_sram ? "SRAM" : "FLASH fallback"), cur_handle.base,
           (unsigned long)cur_handle.size);
    return true;
}

void vgm_opn_mod_release(void) {
    if ((cur_handle.slot < 0))
        return;
    if (cur_api.close)
        cur_api.close();
    (void)sgmod_unlink((&cur_handle));
    memset((&cur_api), 0, sizeof cur_api);
}

// vgm_engine.c / music_cfg.c からの既存 C 呼び出し口
bool vgm_opn_open(unsigned i, uint32_t clock) {
    return ((cur_api.opn_open ? cur_api.opn_open(i, clock) : false));
}
void vgm_opn_write(unsigned i, uint8_t r, uint8_t d) {
    if (cur_api.opn_write)
        cur_api.opn_write(i, r, d);
}
void vgm_opn_render(unsigned i, int32_t *m, unsigned n) {
    if (cur_api.opn_render)
        cur_api.opn_render(i, m, n);
}
void vgm_opn_set_ssg_pct(unsigned pct) {
    saved_ssg_pct = (((pct > 200u) ? 200u : pct));
    if (cur_api.opn_set_ssg_pct)
        cur_api.opn_set_ssg_pct(saved_ssg_pct);
}
unsigned vgm_opn_ssg_pct(void) {
    return saved_ssg_pct;
}
bool vgm_ssg_open(unsigned i, uint32_t clock) {
    return ((cur_api.ssg_open ? cur_api.ssg_open(i, clock) : false));
}
void vgm_ssg_write(unsigned i, uint8_t r, uint8_t d) {
    if (cur_api.ssg_write)
        cur_api.ssg_write(i, r, d);
}
void vgm_ssg_set_stereo(unsigned i, uint8_t mask) {
    if (cur_api.ssg_set_stereo)
        cur_api.ssg_set_stereo(i, mask);
}
void vgm_ssg_render(int32_t *m, unsigned n) {
    if (cur_api.ssg_render)
        cur_api.ssg_render(m, n);
}
bool vgm_ym2612_open(unsigned i, uint32_t clock) {
    return ((cur_api.ym2612_open ? cur_api.ym2612_open(i, clock) : false));
}
void vgm_ym2612_write(unsigned i, unsigned p, uint8_t r, uint8_t d) {
    if (cur_api.ym2612_write)
        cur_api.ym2612_write(i, p, r, d);
}
void vgm_ym2612_dac(unsigned i, uint8_t d) {
    if (cur_api.ym2612_dac)
        cur_api.ym2612_dac(i, d);
}
void vgm_ym2612_render(unsigned i, int32_t *m, unsigned n) {
    if (cur_api.ym2612_render)
        cur_api.ym2612_render(i, m, n);
}
bool vgm_ym2610_open(uint32_t clock, bool is_b) {
    return ((cur_api.ym2610_open ? cur_api.ym2610_open(clock, is_b) : false));
}
void vgm_ym2610_write(unsigned p, uint8_t r, uint8_t d) {
    if (cur_api.ym2610_write)
        cur_api.ym2610_write(p, r, d);
}
void vgm_ym2610_rom(uint8_t t, uint32_t rs, uint32_t st, const uint8_t *d,
                    uint32_t l) {
    if (cur_api.ym2610_rom)
        cur_api.ym2610_rom(t, rs, st, d, l);
}
void vgm_ym2610_render(int32_t *m, unsigned n) {
    if (cur_api.ym2610_render)
        cur_api.ym2610_render(m, n);
}
bool vgm_ym2608_open(uint32_t clock) {
    return ((cur_api.ym2608_open ? cur_api.ym2608_open(clock) : false));
}
void vgm_ym2608_write(unsigned p, uint8_t r, uint8_t d) {
    if (cur_api.ym2608_write)
        cur_api.ym2608_write(p, r, d);
}
void vgm_ym2608_rom(uint8_t t, uint32_t rs, uint32_t st, const uint8_t *d,
                    uint32_t l) {
    if (cur_api.ym2608_rom)
        cur_api.ym2608_rom(t, rs, st, d, l);
}
void vgm_ym2608_render(int32_t *m, unsigned n) {
    if (cur_api.ym2608_render)
        cur_api.ym2608_render(m, n);
}
const void *vgm_ymfm_state(unsigned which) {
    if ((which == 2u))
        return vgm_ymfm_opm_state();
    if ((which >= 8u))
        return vgm_ymfm_opl_state(which);
    return ((cur_api.state ? cur_api.state(which) : NULL));
}
void vgm_ymfm_close(void) {
    if (cur_api.close)
        cur_api.close();
    vgm_ymfm_opm_close();
    vgm_ymfm_opl_close();
}
