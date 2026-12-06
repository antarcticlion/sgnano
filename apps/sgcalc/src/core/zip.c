/* SGCALC — minimal ZIP writer/reader. */
#include "zip.h"
#include "inflate.h"
#include "sheet.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t crc_table[256];
static bool crc_ready;

static void crc_init(void) {
    if (crc_ready)
        return;
    for (uint32_t i = 0; (i < 256); (i++)) {
        uint32_t c = i;
        for (int k = 0; (k < 8); (k++))
            c = (((c & 1u) ? (0xedb88320u ^ (c >> 1)) : (c >> 1)));
        crc_table[i] = c;
    }
    crc_ready = true;
}

static uint32_t crc32_calc(const uint8_t *p, size_t n) {
    crc_init();
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; (i < n); (i++))
        c = ((crc_table[((c ^ p[i]) & 0xffu)] ^ (c >> 8)));
    return ((c ^ 0xffffffffu));
}

static bool put16(Buf *b, uint16_t v) {
    const uint8_t x[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
    return buf_write(b, x, 2);
}
static bool put32(Buf *b, uint32_t v) {
    const uint8_t x[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16),
                          (uint8_t)(v >> 24)};
    return buf_write(b, x, 4);
}
static uint16_t get16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t get32(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}

void zip_writer_init(ZipWriter *z) {
    memset(z, 0, sizeof *z);
    buf_init((&z->out));
}

void zip_writer_free(ZipWriter *z) {
    if ((!z))
        return;
    buf_free((&z->out));
    memset(z, 0, sizeof *z);
}

static bool local_header(ZipWriter *z, const char *name, uint32_t *data_off) {
    const size_t nlen = strlen(name);
    if (((nlen > 60) || (z->n >= ZIP_MAX_ENTRIES)))
        return false;
    *data_off = ((((uint32_t)z->out.len + 30u) + (uint32_t)nlen));
    z->header_start = (uint32_t)z->out.len;
    z->entry_start = (*data_off);
    return ((((((((((((put32((&z->out), 0x04034b50u) && put16((&z->out), 20)) &&
                      put16((&z->out), 0x0800u)) &&
                     put16((&z->out), 0)) &&
                    put16((&z->out), 0)) &&
                   put16((&z->out), 0x4c21u)) &&
                  put32((&z->out), 0)) &&
                 put32((&z->out), 0)) &&
                put32((&z->out), 0)) &&
               put16((&z->out), (uint16_t)nlen)) &&
              put16((&z->out), 0)) &&
             buf_write((&z->out), name, nlen)));
}

bool zip_begin_entry(ZipWriter *z, const char *name) {
    if ((((!z) || z->in_entry) || z->err))
        return false;
    uint32_t off;
    if ((!local_header(z, name, (&off)))) {
        z->err = true;
        return false;
    }
    strncpy(z->entries[z->n].name, name, (sizeof z->entries[z->n].name - 1u));
    z->in_entry = true;
    return true;
}

bool zip_end_entry(ZipWriter *z) {
    if ((((!z) || (!z->in_entry)) || z->err))
        return false;
    if ((((!z->out.p) || (z->entry_start > z->out.len)) ||
         ((z->header_start + 26u) > z->out.len))) {
        z->err = true;
        return false;
    }
    const uint32_t usize = (((uint32_t)z->out.len - z->entry_start));
    const uint32_t crc =
        crc32_calc(((const uint8_t *)z->out.p + z->entry_start), usize);
    ZipEntry *e = (&z->entries[z->n]);
    e->crc = crc;
    e->csize = ((e->usize = usize));
    e->offset = z->header_start;
    uint8_t *p = (((uint8_t *)z->out.p + z->header_start));
    p[14] = (uint8_t)crc;
    p[15] = (uint8_t)(crc >> 8);
    p[16] = (uint8_t)(crc >> 16);
    p[17] = (uint8_t)(crc >> 24);
    p[18] = (uint8_t)usize;
    p[19] = (uint8_t)(usize >> 8);
    p[20] = (uint8_t)(usize >> 16);
    p[21] = (uint8_t)(usize >> 24);
    p[22] = p[18];
    p[23] = p[19];
    p[24] = p[20];
    p[25] = p[21];
    z->n++;
    z->in_entry = false;
    return true;
}

bool zip_add(ZipWriter *z, const char *name, const void *data, size_t n) {
    if ((!zip_begin_entry(z, name)))
        return false;
    if ((n && (!buf_write((&z->out), data, n)))) {
        z->err = true;
        return false;
    }
    return zip_end_entry(z);
}

bool zip_finish(ZipWriter *z) {
    if ((((!z) || z->in_entry) || z->err))
        return false;
    const uint32_t cd_start = (uint32_t)z->out.len;
    for (int i = 0; (i < z->n); (i++)) {
        const ZipEntry *e = (&z->entries[i]);
        const size_t nlen = strlen(e->name);
        if (((((((((((((((((((!put32((&z->out), 0x02014b50u)) ||
                             (!put16((&z->out), 20))) ||
                            (!put16((&z->out), 20))) ||
                           (!put16((&z->out), 0x0800u))) ||
                          (!put16((&z->out), 0))) ||
                         (!put16((&z->out), 0))) ||
                        (!put16((&z->out), 0x4c21u))) ||
                       (!put32((&z->out), e->crc))) ||
                      (!put32((&z->out), e->csize))) ||
                     (!put32((&z->out), e->usize))) ||
                    (!put16((&z->out), (uint16_t)nlen))) ||
                   (!put16((&z->out), 0))) ||
                  (!put16((&z->out), 0))) ||
                 (!put16((&z->out), 0))) ||
                (!put16((&z->out), 0))) ||
               (!put32((&z->out), 0))) ||
              (!put32((&z->out), e->offset))) ||
             (!buf_write((&z->out), e->name, nlen))))
            return false;
    }
    const uint32_t cd_size = (((uint32_t)z->out.len - cd_start));
    return ((((((((put32((&z->out), 0x06054b50u) && put16((&z->out), 0)) &&
                  put16((&z->out), 0)) &&
                 put16((&z->out), (uint16_t)z->n)) &&
                put16((&z->out), (uint16_t)z->n)) &&
               put32((&z->out), cd_size)) &&
              put32((&z->out), cd_start)) &&
             put16((&z->out), 0)));
}

int zip_find(const uint8_t *data, size_t len, const char *name, ZipInfo *out) {
    if (((((!data) || (len < 22u)) || (!name)) || (!out)))
        return SC_ERR_ZIP;
    size_t eocd = SIZE_MAX;
    const size_t stop = (((len > 65557u) ? (len - 65557u) : 0u));
    for (size_t i = ((len - 22u) + 1u); ((i--) > stop);) {
        if ((get32((data + i)) == 0x06054b50u)) {
            eocd = i;
            break;
        }
    }
    if ((eocd == SIZE_MAX))
        return SC_ERR_ZIP;
    const uint16_t count = get16(((data + eocd) + 10));
    const uint32_t cd_size = get32(((data + eocd) + 12));
    const uint32_t cd_off = get32(((data + eocd) + 16));
    if ((((count == 0xffffu) || (cd_off == 0xffffffffu)) ||
         (cd_size == 0xffffffffu)))
        return SC_ERR_UNSUPPORTED;
    if ((((size_t)cd_off + cd_size) > len))
        return SC_ERR_ZIP;
    size_t p = cd_off;
    for (unsigned i = 0; (i < count); (i++)) {
        if ((((p + 46u) > len) || (get32((data + p)) != 0x02014b50u)))
            return SC_ERR_ZIP;
        const uint16_t method = get16(((data + p) + 10));
        const uint32_t crc = get32(((data + p) + 16));
        const uint32_t csize = get32(((data + p) + 20));
        const uint32_t usize = get32(((data + p) + 24));
        const uint16_t nlen = get16(((data + p) + 28));
        const uint16_t elen = get16(((data + p) + 30));
        const uint16_t clen = get16(((data + p) + 32));
        const uint32_t local = get32(((data + p) + 42));
        if ((((((p + 46u) + nlen) + elen) + clen) > len))
            return SC_ERR_ZIP;
        const char *nm = (const char *)((data + p) + 46u);
        if (((strlen(name) == nlen) && (memcmp(nm, name, nlen) == 0))) {
            memset(out, 0, sizeof *out);
            if ((nlen >= sizeof out->name_full))
                return SC_ERR_UNSUPPORTED;
            memcpy(out->name_full, nm, nlen);
            const char *slash = strrchr(out->name_full, '/');
            snprintf(out->name, sizeof out->name, "%.*s",
                     ((int)sizeof out->name - 1),
                     (slash ? (slash + 1) : out->name_full));
            out->method = method;
            out->crc = crc;
            out->csize = csize;
            out->usize = usize;
            out->local_off = local;
            return SC_OK;
        }
        p += ((((46u + nlen) + elen) + clen));
    }
    return SC_ERR_ZIP;
}

int zip_read(const uint8_t *data, size_t len, const ZipInfo *zi, uint8_t **out,
             size_t *outlen) {
    if (((((!data) || (!zi)) || (!out)) || (!outlen)))
        return SC_ERR_ZIP;
    if ((((zi->local_off + 30u) > len) ||
         (get32((data + zi->local_off)) != 0x04034b50u)))
        return SC_ERR_ZIP;
    const uint16_t nlen = get16(((data + zi->local_off) + 26));
    const uint16_t elen = get16(((data + zi->local_off) + 28));
    const size_t start = (((((size_t)zi->local_off + 30u) + nlen) + elen));
    if (((start + zi->csize) > len))
        return SC_ERR_ZIP;
    if ((zi->usize > ((8u * 1024u) * 1024u)))
        return SC_ERR_UNSUPPORTED;
    uint8_t *buf = (uint8_t *)malloc(((size_t)zi->usize + 1u));
    if ((!buf))
        return SC_ERR_NOMEM;
    size_t got = 0;
    if ((zi->method == 0)) {
        if ((zi->csize != zi->usize)) {
            free(buf);
            return SC_ERR_ZIP;
        }
        if (zi->usize)
            memcpy(buf, (data + start), zi->usize);
        got = zi->usize;
    } else if ((zi->method == 8)) {
        if (inflate_raw((data + start), zi->csize, buf, zi->usize, (&got))) {
            free(buf);
            return SC_ERR_ZIP;
        }
        if ((got != zi->usize)) {
            free(buf);
            return SC_ERR_ZIP;
        }
    } else {
        free(buf);
        return SC_ERR_UNSUPPORTED;
    }
    buf[got] = 0;
    if ((crc32_calc(buf, got) != zi->crc)) {
        free(buf);
        return SC_ERR_CRC;
    }
    *out = buf;
    *outlen = got;
    return SC_OK;
}
