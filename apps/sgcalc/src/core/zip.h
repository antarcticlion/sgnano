/* SGCALC — minimal ZIP writer/reader (stored entries on write, store/deflate on read). */
#ifndef SGCALC_ZIP_H
#define SGCALC_ZIP_H

#include "buf.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ZIP_MAX_ENTRIES 16

typedef struct {
    char name[64];
    uint32_t crc, csize, usize, offset;
} ZipEntry;

typedef struct {
    Buf out;
    ZipEntry entries[ZIP_MAX_ENTRIES];
    int n;
    uint32_t entry_start;
    uint32_t header_start;
    bool in_entry;
    bool err;
} ZipWriter;

void zip_writer_init(ZipWriter *z);
void zip_writer_free(ZipWriter *z);
bool zip_begin_entry(ZipWriter *z, const char *name);
bool zip_end_entry(ZipWriter *z);
bool zip_add(ZipWriter *z, const char *name, const void *data, size_t n);
bool zip_finish(ZipWriter *z);

typedef struct {
    char name[64];
    char name_full[128];
    uint16_t method;
    uint32_t crc, csize, usize, local_off;
} ZipInfo;

/* Find an entry in a ZIP archive.  Returns SC_OK or an SC_ERR_* value. */
int zip_find(const uint8_t *data, size_t len, const char *name, ZipInfo *out);
/* Read and decompress (store/deflate) one entry.  The result is NUL terminated. */
int zip_read(const uint8_t *data, size_t len, const ZipInfo *zi, uint8_t **out,
             size_t *outlen);

#endif
