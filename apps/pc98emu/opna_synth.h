// 超軽量ネイティブ 22.05kHz YM2608B (OPNA) / YM2203 (OPN) 音源合成エンジン
// （2026-12-06）。4 オペレータ FM 6ch（全 8 アルゴリズム・ステレオパン）+
// SSG 3ch（トーン/ノイズ/ハードウェアエンベロープ）+ ADPCM-A リズム 6ch
// （Tetorica ROM）。ゼロウェイト SRAM 配置 + Core 0 非同期オフロード対応。
#ifndef SGNANO_PC98EMU_OPNA_SYNTH_H
#define SGNANO_PC98EMU_OPNA_SYNTH_H

#include "pc98.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct pc98_synth pc98_synth_t;

pc98_synth_t *pc98_synth_create(bool is_opna, uint32_t sample_rate,
                                void *(*alloc_fn)(uint32_t size),
                                void (*free_fn)(void *ptr));
void pc98_synth_destroy(pc98_synth_t *s);
void pc98_synth_attach(pc98_synth_t *s, pc98_opna_t *opna);

// Core 0 オフロード + サンプル同期クロック用
void pc98_synth_set_async(pc98_synth_t *s, bool async_on);
void pc98_synth_stop_async(pc98_synth_t *s);
bool pc98_synth_is_async(const pc98_synth_t *s);
void pc98_synth_advance(pc98_synth_t *s, uint32_t samples);
uint32_t pc98_synth_pcm_avail(const pc98_synth_t *s);
uint32_t pc98_synth_pipe_depth(const pc98_synth_t *s);
bool pc98_synth_worker_step(pc98_synth_t *s);

#endif
