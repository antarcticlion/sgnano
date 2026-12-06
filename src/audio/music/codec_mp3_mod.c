// 動的 SRAM ローダブルドライバー第 4 号: "codec.mp3"（minimp3）モジュール本体（2026-11-27）。
// - src/mod/sgmod.ld で番地 0 ベースにリンクし、scripts/sgmod_pack.py で再配置可能イメージ化する。
// - ホスト（ファーム）とのやり取りは codec_mp3_host_t / codec_mp3_api_t 経由のみ（外部シンボル参照ゼロ）。
#include "mod/sgmod.h"
#include "codec_mp3_mod.h"

#include <stddef.h>
#include <stdint.h>

static const codec_mp3_host_t *g_host;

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
__attribute__((optimize("no-tree-loop-distribute-patterns"))) void *
memmove(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if ((d < s)) {
        while ((n--)) {
            *d++ = (*(s++));
            __asm__ volatile("" ::: "memory");
        }
    } else if ((d > s)) {
        d += n;
        s += n;
        while ((n--)) {
            *--d = (*(--s));
            __asm__ volatile("" ::: "memory");
        }
    }
    return dst;
}

#define MINIMP3_EXTERNAL_SCRATCH
static inline void *minimp3_scratch_ptr(void) {
    return ((g_host ? g_host->scratch : NULL));
}
static inline void minimp3_sram_phase(const void *dec, const void *mp3,
                                      const void *pcm) {
    if ((((((g_host && g_host->gate_clear_qmi_self) &&
            (((uintptr_t)dec >> 28) == 2u)) &&
           (((uintptr_t)mp3 >> 28) == 2u)) &&
          ((!pcm) || (((uintptr_t)pcm >> 28) == 2u))) &&
         (((uintptr_t)g_host->scratch >> 28) == 2u))) {
        g_host->gate_clear_qmi_self();
    }
}

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

static void m_mp3_init(void *dec) {
    mp3dec_init((mp3dec_t *)dec);
}
static int m_mp3_decode_frame(void *dec, const uint8_t *mp3, int mp3_bytes,
                              int16_t *pcm, void *info) {
    return mp3dec_decode_frame((mp3dec_t *)dec, mp3, mp3_bytes,
                               (mp3d_sample_t *)pcm,
                               (mp3dec_frame_info_t *)info);
}

int codec_mp3_mod_init(const sgmod_ctx_t *ctx, void *iface,
                       uint32_t iface_size) {
    if ((((!ctx) || (!iface)) || (iface_size < sizeof(codec_mp3_api_t))))
        return SGMOD_EINVAL;
    g_host = (const codec_mp3_host_t *)ctx->host_api;
    if (((!g_host) || (!g_host->scratch)))
        return SGMOD_EINVAL;
    codec_mp3_api_t *a = (codec_mp3_api_t *)iface;
    a->init = m_mp3_init;
    a->decode_frame = m_mp3_decode_frame;
    return SGMOD_OK;
}

__attribute__((section(".sgmod_header"), used))
const sgmod_hdr_t sgmod_header = {
    SGMOD_MAGIC,
    SGMOD_VERSION,
    SGMOD_KIND_AUDIO,
    (((SGMOD_F_SRAM_PREFER | SGMOD_F_FLASH_OK) | SGMOD_F_REENTRANT)),
    "codec.mp3",
    0u,
    0u,
    0u,
    (uint32_t)(uintptr_t)(&codec_mp3_mod_init),
    {0u, 0u},
    0u,
};
