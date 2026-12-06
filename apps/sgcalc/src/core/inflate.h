/* SGCALC — raw DEFLATE decompressor (for ODS ZIP entries). */
#ifndef SGCALC_INFLATE_H
#define SGCALC_INFLATE_H

#include <stddef.h>
#include <stdint.h>

/* Decompress a raw DEFLATE stream.  dst must have room for dst_cap bytes.
 * Returns 0 on success and stores the produced size in *out_len. */
int inflate_raw(const uint8_t *src, size_t src_len, uint8_t *dst,
                size_t dst_cap, size_t *out_len);

#endif
