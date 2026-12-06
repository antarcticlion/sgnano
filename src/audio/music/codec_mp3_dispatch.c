// 動的 SRAM ローダブルドライバー第 4 号: codec.mp3（minimp3）のファーム側ディスパッチャ（2026-11-27）。
// - 起動時に sgmod 目録へ "codec.mp3"（SRAM 再配置版＋フラッシュフォールバック版）を登録。
// - MP3 再生時にコード（26.8 KB）を空き SRAM へ動的ロード（不足時はフラッシュ版へ自動フォールバック）。
// - mp3dec_scratch_t（16 KB）+ 入力バッファ（2 KB）も SRAM 優先・不足時は PSRAM へ自動フォールバック。
#include "audio/music/codec_mp3_mod.h"
#include "mod/sgmod.h"
#include "mem/vmem.h"
#include "minimp3.h"

#include <stdio.h>
#include <string.h>

extern const uint8_t sgmod_codec_mp3_blob[];
extern const uint32_t sgmod_codec_mp3_blob_size;

extern void mb_gate_clear_qmi_self(void);
extern void mp3dec_fb_init(mp3dec_t *dec);
extern int mp3dec_fb_decode_frame(mp3dec_t *dec, const uint8_t *mp3,
                                  int mp3_bytes, mp3d_sample_t *pcm,
                                  mp3dec_frame_info_t *info);
extern void mp3dec_fb_set_scratch(void *scratch);

#define MP3_SCRATCH_BYTES 16384u
#define MP3_INBUF_BYTES 2048u

static codec_mp3_api_t cur_api;
static sgmod_handle_t cur_handle = {.slot = -1};
static codec_mp3_host_t cur_host;
static uint8_t *cur_scratch;
static bool cur_scratch_sram;
static uint8_t *cur_inbuf;
static bool registered;

static void fb_init_wrap(void *dec) {
    mp3dec_fb_init((mp3dec_t *)dec);
}
static int fb_decode_wrap(void *dec, const uint8_t *mp3, int mp3_bytes,
                          int16_t *pcm, void *info) {
    return mp3dec_fb_decode_frame((mp3dec_t *)dec, mp3, mp3_bytes,
                                  (mp3d_sample_t *)pcm,
                                  (mp3dec_frame_info_t *)info);
}

static int codec_mp3_flash_init(const sgmod_ctx_t *ctx, void *iface,
                                uint32_t iface_size) {
    const codec_mp3_host_t *h =
        ((ctx ? (const codec_mp3_host_t *)ctx->host_api : NULL));
    if (((((!iface) || (iface_size < sizeof(codec_mp3_api_t))) || (!h)) ||
         (!h->scratch)))
        return SGMOD_EINVAL;
    mp3dec_fb_set_scratch(h->scratch);
    codec_mp3_api_t *a = (codec_mp3_api_t *)iface;
    a->init = fb_init_wrap;
    a->decode_frame = fb_decode_wrap;
    return SGMOD_OK;
}

void codec_mp3_mod_register(void) {
    if (registered)
        return;
    vgm_sgmod_ensure_init();
    const int rc = sgmod_register_rom(
        sgmod_codec_mp3_blob, sgmod_codec_mp3_blob_size, codec_mp3_flash_init);
    if ((rc < 0))
        printf("[sgmod] register codec.mp3 failed (%d)\n", rc);
    else {
        printf(
            "[sgmod] registered codec.mp3 (%lu B blob, flash fallback ready)\n",
            (unsigned long)sgmod_codec_mp3_blob_size);
        registered = true;
    }
}

bool codec_mp3_mod_acquire(bool *in_sram, uint8_t **in_buf_out,
                           uint32_t *in_cap_out) {
    if (in_sram)
        *in_sram = false;
    if (in_buf_out)
        *in_buf_out = NULL;
    if (in_cap_out)
        *in_cap_out = 0u;
    if ((!registered))
        codec_mp3_mod_register();
    if ((cur_handle.slot >= 0)) {
        if (in_sram)
            *in_sram = cur_handle.in_sram;
        if (in_buf_out)
            *in_buf_out = cur_inbuf;
        if (in_cap_out)
            *in_cap_out = ((cur_inbuf ? MP3_INBUF_BYTES : 0u));
        return true;
    }
    // 1. scratch（16 KB）は SRAM 優先、足りなければ PSRAM（非キャッシュでも動作）へ
    cur_scratch = (uint8_t *)vmem_alloc(MP3_SCRATCH_BYTES, 32u, VMEM_PLANE,
                                        "mp3 scratch");
    cur_scratch_sram = ((cur_scratch != NULL));
    if ((!cur_scratch)) {
        cur_scratch = (uint8_t *)pmem_alloc(MP3_SCRATCH_BYTES, 32u, VMEM_PLANE,
                                            "mp3 scratch");
        if ((!cur_scratch)) {
            printf("[sgmod] codec.mp3: no memory for scratch\n");
            return false;
        }
    }
    // 2. 入力バッファ（2 KB）は SRAM に余裕があれば確保（任意）
    cur_inbuf =
        (uint8_t *)vmem_alloc(MP3_INBUF_BYTES, 8u, VMEM_PLANE, "mp3 inbuf");

    cur_host.scratch = cur_scratch;
    cur_host.gate_clear_qmi_self = mb_gate_clear_qmi_self;
    memset((&cur_api), 0, sizeof cur_api);
    const int rc = sgmod_link("codec.mp3", (&cur_host), (&cur_api),
                              sizeof cur_api, (&cur_handle));
    if ((rc != SGMOD_OK)) {
        printf("[sgmod] link codec.mp3 failed (%d)\n", rc);
        if (cur_inbuf) {
            vmem_free(cur_inbuf);
            cur_inbuf = NULL;
        }
        if (cur_scratch_sram)
            vmem_free(cur_scratch);
        else
            pmem_free(cur_scratch);
        cur_scratch = NULL;
        cur_scratch_sram = false;
        return false;
    }
    if (in_sram)
        *in_sram = cur_handle.in_sram;
    if (in_buf_out)
        *in_buf_out = cur_inbuf;
    if (in_cap_out)
        *in_cap_out = ((cur_inbuf ? MP3_INBUF_BYTES : 0u));
    printf("[sgmod] codec.mp3 loaded in %s (%p, %lu B, scratch=%s)\n",
           (cur_handle.in_sram ? "SRAM" : "FLASH fallback"), cur_handle.base,
           (unsigned long)cur_handle.size,
           (cur_scratch_sram ? "SRAM" : "PSRAM"));
    return true;
}

void codec_mp3_mod_release(void) {
    if ((cur_handle.slot >= 0)) {
        (void)sgmod_unlink((&cur_handle));
    }
    memset((&cur_api), 0, sizeof cur_api);
    if (cur_inbuf) {
        vmem_free(cur_inbuf);
        cur_inbuf = NULL;
    }
    if (cur_scratch) {
        if (cur_scratch_sram)
            vmem_free(cur_scratch);
        else
            pmem_free(cur_scratch);
        cur_scratch = NULL;
        cur_scratch_sram = false;
    }
}

// sgn_codec.c からの既存 C 呼び出し口
void mp3dec_init(mp3dec_t *dec) {
    if (cur_api.init)
        cur_api.init(dec);
}
int mp3dec_decode_frame(mp3dec_t *dec, const uint8_t *mp3, int mp3_bytes,
                        mp3d_sample_t *pcm, mp3dec_frame_info_t *info) {
    return ((cur_api.decode_frame
                 ? cur_api.decode_frame(dec, mp3, mp3_bytes, pcm, info)
                 : 0));
}
