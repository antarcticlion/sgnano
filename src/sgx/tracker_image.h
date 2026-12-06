// SGNO TRACKER の像（ビルド時に scripts/embed_sgx.py が作る。2026-11-04）
// ファームに埋め込み、ファイラーの Shift+F11 から起動する。
#ifndef SGNANO_SGX_TRACKER_IMAGE_H
#define SGNANO_SGX_TRACKER_IMAGE_H

#include <stdint.h>

extern const uint8_t tracker_image[];
extern const uint32_t tracker_image_size;

#endif
