// comrun の像（ビルド時に scripts/embed_sgx.py が作る。2026-12-15）
// ファームに埋め込み、.com を comrun.sgx が無くても実行する（シェル・ファイラー）。
#ifndef SGNANO_SGX_COMRUN_IMAGE_H
#define SGNANO_SGX_COMRUN_IMAGE_H

#include <stdint.h>

extern const uint8_t comrun_image[];
extern const uint32_t comrun_image_size;

#endif
