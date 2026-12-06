// SGCALC の像（ビルド時に scripts/embed_sgx.py が作る。2026-11-04）
// ファームに埋め込み、ファイラー・拡張子・シェルから起動する。
#ifndef SGNANO_SGX_SGCALC_IMAGE_H
#define SGNANO_SGX_SGCALC_IMAGE_H

#include <stdint.h>

extern const uint8_t sgcalc_image[];
extern const uint32_t sgcalc_image_size;

#endif
