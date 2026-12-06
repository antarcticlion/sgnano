// 動的 SRAM ローダブルドライバー第 4 号: "codec.mp3"（minimp3 デコーダ）のインターフェース（2026-11-27）。
#ifndef CODEC_MP3_MOD_H
#define CODEC_MP3_MOD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *scratch;
    void (*gate_clear_qmi_self)(void);
} codec_mp3_host_t;

typedef struct {
    void (*init)(void *dec);
    int (*decode_frame)(void *dec, const uint8_t *mp3, int mp3_bytes,
                        int16_t *pcm, void *info);
} codec_mp3_api_t;

// ファーム側の登録・ロード・解放（codec_mp3_dispatch.c）
void codec_mp3_mod_register(void);
bool codec_mp3_mod_acquire(bool *in_sram, uint8_t **in_buf_out,
                           uint32_t *in_cap_out);
void codec_mp3_mod_release(void);

// 共通 sgmod 初期化（vgm_opl_dispatch.c）
void vgm_sgmod_ensure_init(void);

#ifdef __cplusplus
}
#endif
#endif
