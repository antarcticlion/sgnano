// 辞書の読み出し。メモリ上の像を直接指すモードと、USB/SD の
// ランダム読み出し（ページキャッシュ）モードを持つ。
#include "sgime_internal.h"

#define DICT_MAGIC "SGNIME1"
#define DICT_HEADER_MIN 72u
#define DICT_HEADER_REV 96u

static inline uint16_t rd16(const void *p) {
    uint16_t v;
    memcpy((&v), p, 2);
    return v;
}

static inline uint32_t rd32(const void *p) {
    uint32_t v;
    memcpy((&v), p, 4);
    return v;
}

static inline int16_t rdi16(const void *p) {
    int16_t v;
    memcpy((&v), p, 2);
    return v;
}

static uint32_t align4(uint32_t v) {
    return (((v + 3u) & (~3u)));
}

// ---- ページキャッシュ ----

static sgime_dict_page_t *dict_page(sgime_dict_t *d, uint32_t page_no) {
    if ((((!d) || (!d->pages)) || (!d->storage)))
        return NULL;
    const uint32_t page_count =
        (uint32_t)(((d->size + SGIME_DICT_PAGE_SIZE) - 1u) /
                   SGIME_DICT_PAGE_SIZE);
    if ((page_no >= page_count))
        return NULL;

    if ((d->slot_of && d->slot_of[page_no])) { // 当たり（表で引く）
        sgime_dict_page_t *p = (&d->pages[(d->slot_of[page_no] - 1u)]);
        if ((p->valid && (p->page == page_no))) {
            p->used = (++d->page_clock);
            return p;
        }
    }
    sgime_dict_page_t *victim = NULL;
    for (uint32_t i = 0; (i < d->n_pages); (i++)) {
        sgime_dict_page_t *p = (&d->pages[i]);
        if ((p->valid && (p->page == page_no))) {
            p->used = (++d->page_clock);
            return p;
        }
        if ((!p->valid)) {
            if (((!victim) || victim->valid))
                victim = p;
        } else if (((!victim) || (victim->valid && (p->used < victim->used)))) {
            victim = p;
        }
    }
    if ((!victim))
        return NULL;

    const uint32_t off = ((page_no * SGIME_DICT_PAGE_SIZE));
    uint32_t n = ((d->size - off));
    if ((n > SGIME_DICT_PAGE_SIZE))
        n = SGIME_DICT_PAGE_SIZE;
    if (((d->slot_of && victim->valid) && (victim->page < page_count)))
        d->slot_of[victim->page] = 0; // 読み損ねても古い対応を残さない
    victim->valid = false;
    if ((d->storage->read_at(d->storage->ctx, off, victim->data, n) != 0))
        return NULL;
    if ((n < SGIME_DICT_PAGE_SIZE))
        memset((victim->data + n), 0, (SGIME_DICT_PAGE_SIZE - n));
    if (d->slot_of) {
        if ((victim->valid && (victim->page < page_count)))
            d->slot_of[victim->page] = 0;
        d->slot_of[page_no] = (uint16_t)((victim - d->pages) + 1);
    }
    victim->page = page_no;
    victim->used = (++d->page_clock);
    victim->valid = true;
    return victim;
}

static bool dict_read(const sgime_dict_t *cd, uint32_t offset, void *buf,
                      uint32_t len) {
    sgime_dict_t *d = (sgime_dict_t *)cd;
    if (((!d) || ((!d->data) && (!d->storage))))
        return false;
    if ((!len))
        return true;
    if (((offset > d->size) || (len > (d->size - offset))))
        return false;
    if (d->data) {
        memcpy(buf, (d->data + offset), len);
        return true;
    }
    uint8_t *out = (uint8_t *)buf;
    while (len) {
        const uint32_t page_no = ((offset / SGIME_DICT_PAGE_SIZE));
        const uint32_t poff = ((offset % SGIME_DICT_PAGE_SIZE));
        uint32_t chunk = ((SGIME_DICT_PAGE_SIZE - poff));
        if ((chunk > len))
            chunk = len;
        const sgime_dict_page_t *p = dict_page(d, page_no);
        if ((!p))
            return false;
        memcpy(out, (p->data + poff), chunk);
        out += chunk;
        offset += chunk;
        len -= chunk;
    }
    return true;
}

static bool dict_read_record(const sgime_dict_t *d, uint32_t base, uint32_t idx,
                             uint32_t *a, uint32_t *b) {
    uint8_t rec[8];
    if ((!dict_read(d, (base + (idx * 8u)), rec, sizeof rec)))
        return false;
    *a = rd32(rec);
    *b = rd32((rec + 4));
    return true;
}

static bool dict_read_reading(const sgime_dict_t *d, uint32_t off, uint32_t len,
                              const uint8_t **out) {
    if (d->data) {
        *out = ((d->reading_pool + off));
        return true;
    }
    if ((len > sizeof d->scratch_reading))
        return false;
    if ((!dict_read(d, (d->off_reading_pool + off), (void *)d->scratch_reading,
                    len)))
        return false;
    *out = (const uint8_t *)d->scratch_reading;
    return true;
}

static uint16_t dict_class_kind(const char *name) {
    uint16_t k = 0;
    if ((!strncmp(name, "名詞/", 6)))
        k |= SGIME_KIND_NOUN;
    if ((!strncmp(name, "名詞/数詞", 9)))
        k |= SGIME_KIND_NUMERAL;
    if ((!strncmp(name, "動詞/", 6)))
        k |= SGIME_KIND_VERB;
    if ((!strncmp(name, "形容詞/", 9)))
        k |= SGIME_KIND_ADJ;
    if ((!strncmp(name, "形状詞/", 9)))
        k |= SGIME_KIND_KEIYOUSHI;
    if ((!strncmp(name, "副詞/", 6)))
        k |= SGIME_KIND_ADVERB;
    if ((!strncmp(name, "連体詞/", 9)))
        k |= SGIME_KIND_RENTAISHI;
    if ((!strncmp(name, "助詞/", 6)))
        k |= SGIME_KIND_PARTICLE;
    if ((!strncmp(name, "助詞/終助詞", 15)))
        k |= SGIME_KIND_SHUJOSHI;
    if ((!strncmp(name, "助動詞/", 9)))
        k |= SGIME_KIND_AUX;
    if (((!strncmp(name, "記号/", 6)) || (!strncmp(name, "補助記号/", 12))))
        k |= SGIME_KIND_PUNCT;
    if ((!strncmp(name, "接続詞/", 9)))
        k |= SGIME_KIND_CONJ;
    if ((!strncmp(name, "接頭辞/", 9)))
        k |= SGIME_KIND_PREFIX;
    if ((!strncmp(name, "接尾辞/", 9)))
        k |= SGIME_KIND_SUFFIX;
    if ((!strncmp(name, "感動詞/", 9)))
        k |= SGIME_KIND_INTERJ;
    if ((!strncmp(name, "代名詞/", 9)))
        k |= SGIME_KIND_PRONOUN;
    return k;
}

static bool dict_build_class_kind(sgime_dict_t *d, const char *names,
                                  const uint32_t *offsets) {
    d->class_kind = (uint16_t *)d->alloc.alloc(
        d->alloc.ctx, ((size_t)d->n_classes * sizeof(uint16_t)));
    if ((!d->class_kind))
        return false;
    for (uint32_t i = 0; (i < d->n_classes); (i++)) {
        d->class_kind[i] = dict_class_kind((names + offsets[i]));
    }
    return true;
}

static void dict_free(sgime_dict_t *d) {
    if ((!d))
        return;
    sgime_alloc_t a = d->alloc;
    if (d->class_kind)
        a.free(a.ctx, d->class_kind);
    if (d->storage) {
        if (d->buckets)
            a.free(a.ctx, (void *)d->buckets);
        if (d->matrix)
            a.free(a.ctx, (void *)d->matrix);
        if (d->class_meta)
            a.free(a.ctx, (void *)d->class_meta);
        if (d->class_names)
            a.free(a.ctx, (void *)d->class_names);
        if (d->class_name_offsets)
            a.free(a.ctx, (void *)d->class_name_offsets);
        if (d->pages)
            a.free(a.ctx, d->pages);
        if (d->slot_of)
            a.free(a.ctx, d->slot_of);
    }
    if ((d->owns_data && d->data))
        a.free(a.ctx, (void *)d->data);
    a.free(a.ctx, d);
}

sgime_dict_t *sgime_dict_open_memory_internal(const void *data, size_t size,
                                              const sgime_alloc_t *alloc,
                                              bool copy) {
    if (((!data) || (size < DICT_HEADER_MIN)))
        return NULL;
    const uint8_t *p = (const uint8_t *)data;
    if ((memcmp(p, DICT_MAGIC, 7) != 0))
        return NULL;
    uint16_t version = rd16((p + 8));
    uint16_t hsize = rd16((p + 10));
    if ((((version != 1) || (hsize < DICT_HEADER_MIN)) || (hsize > size)))
        return NULL;

    uint32_t n_entries = rd32((p + 12));
    uint32_t n_classes = rd32((p + 16));
    uint32_t n_readings = rd32((p + 20));
    uint32_t n_surfaces = rd32((p + 24));
    uint32_t off_entries = rd32((p + 28));
    uint32_t off_reading_idx = rd32((p + 32));
    uint32_t off_bucket = rd32((p + 36));
    uint32_t off_reading_pool = rd32((p + 40));
    uint32_t off_surface_pool = rd32((p + 44));
    uint32_t off_matrix = rd32((p + 48));
    uint32_t off_class_meta = rd32((p + 52));
    uint32_t off_class_names = rd32((p + 56));
    uint32_t off_class_name_offsets = rd32((p + 60));
    uint32_t total = rd32((p + 64));
    uint32_t unknown_class = rd32((p + 68));

    if (((n_classes == 0) || (n_classes > SGIME_MAX_CLASSES)))
        return NULL;
    if (((total > size) || (total < hsize)))
        return NULL;
    if (((n_entries > 0) && ((off_entries + ((size_t)n_entries * 8u)) > total)))
        return NULL;
    if (((n_readings > 0) &&
         ((off_reading_idx + ((size_t)n_readings * 8u)) > total)))
        return NULL;
    if (((off_bucket + (257u * 4u)) > total))
        return NULL;
    if (((off_matrix + (((size_t)n_classes * n_classes) * 2u)) > total))
        return NULL;
    if (((off_class_meta + n_classes) > total))
        return NULL;
    if (((off_class_name_offsets + (n_classes * 4u)) > total))
        return NULL;
    if (((off_class_names >= total) ||
         (off_class_name_offsets <= off_class_names)))
        return NULL;

    char revision[16];
    memset(revision, 0, sizeof revision);
    if ((hsize >= DICT_HEADER_REV)) {
        size_t rn = 0;
        while (((rn < sizeof revision) && p[(72 + rn)]))
            rn++;
        if ((rn >= sizeof revision))
            return NULL;
        memcpy(revision, (p + 72), rn);
    } else {
        memcpy(revision, "unknown", 7);
    }

    sgime_dict_t *d = (sgime_dict_t *)alloc->alloc(alloc->ctx, sizeof *d);
    if ((!d))
        return NULL;
    memset(d, 0, sizeof *d);
    d->alloc = (*alloc);
    memcpy(d->revision, revision, sizeof d->revision);
    d->owns_data = false;
    if (copy) {
        uint8_t *dup = (uint8_t *)alloc->alloc(alloc->ctx, total);
        if ((!dup)) {
            alloc->free(alloc->ctx, d);
            return NULL;
        }
        memcpy(dup, data, total);
        d->data = dup;
        d->owns_data = true;
        p = dup;
    } else {
        d->data = p;
    }
    d->storage = NULL;
    d->pages = NULL;
    d->size = total;
    d->n_entries = n_entries;
    d->n_classes = n_classes;
    d->n_readings = n_readings;
    d->n_surfaces = n_surfaces;
    d->unknown_class = (((unknown_class < n_classes) ? unknown_class : 0));
    d->entries = ((p + off_entries));
    d->reading_idx = ((p + off_reading_idx));
    d->buckets = (const uint32_t *)(const void *)(p + off_bucket);
    d->reading_pool = ((p + off_reading_pool));
    d->surface_pool = ((p + off_surface_pool));
    d->matrix = (const int16_t *)(const void *)(p + off_matrix);
    d->class_meta = ((p + off_class_meta));
    d->class_names = (const char *)(p + off_class_names);
    d->class_name_offsets =
        (const uint32_t *)(const void *)(p + off_class_name_offsets);
    d->off_entries = off_entries;
    d->off_reading_idx = off_reading_idx;
    d->off_reading_pool = off_reading_pool;
    d->off_surface_pool = off_surface_pool;
    d->off_class_meta = off_class_meta;
    d->off_class_names = off_class_names;
    d->off_class_name_offsets = off_class_name_offsets;
    for (uint32_t i = 0; (i < n_classes); (i++)) {
        uint32_t noff = rd32(((p + off_class_name_offsets) + (i * 4u)));
        if (((noff >= (total - off_class_names)) ||
             (!memchr(((p + off_class_names) + noff), 0,
                      ((total - off_class_names) - noff))))) {
            dict_free(d);
            return NULL;
        }
    }
    if ((!dict_build_class_kind(d, d->class_names, d->class_name_offsets))) {
        dict_free(d);
        return NULL;
    }
    (void)align4;
    return d;
}

sgime_dict_t *sgime_dict_open_memory(const void *data, size_t size,
                                     const sgime_alloc_t *alloc) {
    sgime_alloc_t a;
    if (alloc)
        a = (*alloc);
    else if ((!sgime_default_allocator((&a))))
        return NULL;
    return sgime_dict_open_memory_internal(data, size, (&a), false);
}

sgime_dict_t *sgime_dict_open_io(const sgime_io_t *io, const char *path,
                                 const sgime_alloc_t *alloc) {
    if ((((!io) || (!io->read)) || (!path)))
        return NULL;
    sgime_alloc_t a;
    if (alloc)
        a = (*alloc);
    else if ((!sgime_default_allocator((&a))))
        return NULL;
    alloc = (&a);
    size_t size = 0;
    if (((io->read(io->ctx, path, NULL, 0, (&size)) != 0) ||
         (size < DICT_HEADER_MIN)))
        return NULL;
    uint8_t *buf = (uint8_t *)alloc->alloc(alloc->ctx, size);
    if ((!buf))
        return NULL;
    size_t got = 0;
    if (((io->read(io->ctx, path, buf, size, (&got)) != 0) || (got < size))) {
        alloc->free(alloc->ctx, buf);
        return NULL;
    }
    sgime_dict_t *d = sgime_dict_open_memory_internal(buf, size, alloc, false);
    if ((!d)) {
        alloc->free(alloc->ctx, buf);
        return NULL;
    }
    d->owns_data = true;
    return d;
}

sgime_dict_t *sgime_dict_open_storage(const sgime_storage_t *storage,
                                      const sgime_alloc_t *alloc) {
    if ((((!storage) || (!storage->read_at)) || (!storage->size)))
        return NULL;
    sgime_alloc_t a;
    if (alloc)
        a = (*alloc);
    else if ((!sgime_default_allocator((&a))))
        return NULL;

    uint64_t total64 = 0;
    if ((((storage->size(storage->ctx, (&total64)) != 0) ||
          (total64 < DICT_HEADER_MIN)) ||
         (total64 > 0xFFFFFFFFu)))
        return NULL;
    const uint32_t total = (uint32_t)total64;
    uint8_t hdr[DICT_HEADER_REV];
    memset(hdr, 0, sizeof hdr);
    const uint32_t hlen =
        (((total < sizeof hdr) ? total : (uint32_t)sizeof hdr));
    if ((storage->read_at(storage->ctx, 0, hdr, hlen) != 0))
        return NULL;
    if ((memcmp(hdr, DICT_MAGIC, 7) != 0))
        return NULL;
    const uint16_t version = rd16((hdr + 8));
    const uint16_t hsize = rd16((hdr + 10));
    if ((((version != 1) || (hsize < DICT_HEADER_MIN)) || (hsize > sizeof hdr)))
        return NULL;

    const uint32_t n_entries = rd32((hdr + 12));
    const uint32_t n_classes = rd32((hdr + 16));
    const uint32_t n_readings = rd32((hdr + 20));
    const uint32_t n_surfaces = rd32((hdr + 24));
    const uint32_t off_entries = rd32((hdr + 28));
    const uint32_t off_reading_idx = rd32((hdr + 32));
    const uint32_t off_bucket = rd32((hdr + 36));
    const uint32_t off_reading_pool = rd32((hdr + 40));
    const uint32_t off_surface_pool = rd32((hdr + 44));
    const uint32_t off_matrix = rd32((hdr + 48));
    const uint32_t off_class_meta = rd32((hdr + 52));
    const uint32_t off_class_names = rd32((hdr + 56));
    const uint32_t off_class_name_offsets = rd32((hdr + 60));
    const uint32_t unknown_class = rd32((hdr + 68));

    if (((n_classes == 0) || (n_classes > SGIME_MAX_CLASSES)))
        return NULL;
    if ((total < hsize))
        return NULL;
    if (((n_entries > 0) && ((off_entries + ((size_t)n_entries * 8u)) > total)))
        return NULL;
    if (((n_readings > 0) &&
         ((off_reading_idx + ((size_t)n_readings * 8u)) > total)))
        return NULL;
    if (((off_bucket + (257u * 4u)) > total))
        return NULL;
    if (((off_matrix + (((size_t)n_classes * n_classes) * 2u)) > total))
        return NULL;
    if (((off_class_meta + n_classes) > total))
        return NULL;
    if (((off_class_name_offsets + (n_classes * 4u)) > total))
        return NULL;
    if (((off_class_names >= total) ||
         (off_class_name_offsets <= off_class_names)))
        return NULL;

    char revision[16];
    memset(revision, 0, sizeof revision);
    if ((hsize >= DICT_HEADER_REV)) {
        size_t rn = 0;
        while (((rn < sizeof revision) && hdr[(72 + rn)]))
            rn++;
        if ((rn >= sizeof revision))
            return NULL;
        memcpy(revision, (hdr + 72), rn);
    } else {
        memcpy(revision, "unknown", 7);
    }

    sgime_dict_t *d = (sgime_dict_t *)a.alloc(a.ctx, sizeof *d);
    if ((!d))
        return NULL;
    memset(d, 0, sizeof *d);
    d->alloc = a;
    d->storage = storage;
    d->size = total;
    d->n_entries = n_entries;
    d->n_classes = n_classes;
    d->n_readings = n_readings;
    d->n_surfaces = n_surfaces;
    d->unknown_class = (((unknown_class < n_classes) ? unknown_class : 0));
    memcpy(d->revision, revision, sizeof d->revision);
    d->off_entries = off_entries;
    d->off_reading_idx = off_reading_idx;
    d->off_reading_pool = off_reading_pool;
    d->off_surface_pool = off_surface_pool;
    d->off_class_meta = off_class_meta;
    d->off_class_names = off_class_names;
    d->off_class_name_offsets = off_class_name_offsets;

    const uint32_t bucket_bytes = ((257u * 4u));
    uint32_t *buckets = (uint32_t *)a.alloc(a.ctx, bucket_bytes);
    if ((!buckets))
        goto fail;
    if ((storage->read_at(storage->ctx, off_bucket, buckets, bucket_bytes) !=
         0)) {
        a.free(a.ctx, buckets);
        goto fail;
    }
    d->buckets = buckets;

    const uint32_t matrix_bytes = (((n_classes * n_classes) * 2u));
    int16_t *matrix = (int16_t *)a.alloc(a.ctx, matrix_bytes);
    if ((!matrix))
        goto fail;
    if ((storage->read_at(storage->ctx, off_matrix, matrix, matrix_bytes) !=
         0)) {
        a.free(a.ctx, matrix);
        goto fail;
    }
    d->matrix = matrix;

    uint8_t *class_meta = (uint8_t *)a.alloc(a.ctx, n_classes);
    if ((!class_meta))
        goto fail;
    if ((storage->read_at(storage->ctx, off_class_meta, class_meta,
                          n_classes) != 0)) {
        a.free(a.ctx, class_meta);
        goto fail;
    }
    d->class_meta = class_meta;

    const uint32_t name_len = ((off_class_name_offsets - off_class_names));
    char *names = (char *)a.alloc(a.ctx, name_len);
    if ((!names))
        goto fail;
    if ((storage->read_at(storage->ctx, off_class_names, names, name_len) !=
         0)) {
        a.free(a.ctx, names);
        goto fail;
    }
    d->class_names = names;

    const uint32_t offsets_bytes = ((n_classes * 4u));
    uint32_t *offsets = (uint32_t *)a.alloc(a.ctx, offsets_bytes);
    if ((!offsets))
        goto fail;
    if ((storage->read_at(storage->ctx, off_class_name_offsets, offsets,
                          offsets_bytes) != 0)) {
        a.free(a.ctx, offsets);
        goto fail;
    }
    d->class_name_offsets = offsets;
    for (uint32_t i = 0; (i < n_classes); (i++)) {
        if (((offsets[i] >= name_len) ||
             (!memchr((names + offsets[i]), 0, (name_len - offsets[i])))))
            goto fail;
    }

    if ((!dict_build_class_kind(d, names, offsets)))
        goto fail;

    // 取れなければ小さくして試す（1MB -> 256KB -> 64KB）
    for ((d->n_pages = SGIME_DICT_CACHE_PAGES); (d->n_pages >= 16u);
         (d->n_pages /= 4u)) {
        d->pages = (sgime_dict_page_t *)a.alloc(
            a.ctx, ((size_t)d->n_pages * sizeof *d->pages));
        if (d->pages)
            break;
    }
    if ((!d->pages))
        goto fail;
    memset(d->pages, 0, ((size_t)d->n_pages * sizeof *d->pages));
    {
        const uint32_t page_count =
            (uint32_t)(((d->size + SGIME_DICT_PAGE_SIZE) - 1u) /
                       SGIME_DICT_PAGE_SIZE);
        d->slot_of = (uint16_t *)a.alloc(
            a.ctx, ((size_t)page_count * sizeof *d->slot_of));
        if (d->slot_of)
            memset(d->slot_of, 0,
                   ((size_t)page_count *
                    sizeof *d->slot_of)); // 無くても線形に探して動く
    }
    return d;

fail:
    dict_free(d);
    return NULL;
}

void sgime_dict_close(sgime_dict_t *dict) {
    dict_free(dict);
}

bool sgime_dict_valid(const sgime_dict_t *d) {
    return (((d && (d->data || d->storage)) && (d->n_classes > 0)));
}

bool sgime_dict_reading_at(const sgime_dict_t *d, uint32_t idx,
                           sgime_reading_t *out) {
    if ((((!d) || (idx >= d->n_readings)) || (!out)))
        return false;
    uint32_t a, b;
    if (d->data) {
        const uint8_t *rec = ((d->reading_idx + ((size_t)idx * 8u)));
        a = rd32(rec);
        b = rd32((rec + 4));
    } else if ((!dict_read_record(d, d->off_reading_idx, idx, (&a), (&b)))) {
        return false;
    }
    out->len = ((a >> 24));
    out->start = ((b & 0xFFFFFFu));
    out->count = ((b >> 24));
    const uint8_t *text = NULL;
    if ((!dict_read_reading(d, (a & 0xFFFFFFu), out->len, (&text))))
        return false;
    out->text = text;
    return ((out->count > 0));
}

bool sgime_dict_entry_at(const sgime_dict_t *d, uint32_t idx,
                         sgime_entry_t *out) {
    if ((((!d) || (idx >= d->n_entries)) || (!out)))
        return false;
    uint32_t a;
    int16_t cost;
    uint8_t class_id, flags;
    if (d->data) {
        const uint8_t *rec = ((d->entries + ((size_t)idx * 8u)));
        a = rd32(rec);
        cost = rdi16((rec + 4));
        class_id = rec[6];
        flags = rec[7];
    } else {
        uint8_t rec[8];
        if ((!dict_read(d, (d->off_entries + (idx * 8u)), rec, sizeof rec)))
            return false;
        a = rd32(rec);
        cost = rdi16((rec + 4));
        class_id = rec[6];
        flags = rec[7];
    }
    const uint32_t len = ((a >> 24));
    const uint32_t off = ((a & 0xFFFFFFu));
    out->surface_len = len;
    out->cost = cost;
    out->class_id = class_id;
    out->flags = flags;
    if (d->data) {
        out->surface = (((const char *)d->surface_pool + off));
    } else {
        if ((len > sizeof d->scratch_surface))
            return false;
        if ((!dict_read(d, (d->off_surface_pool + off),
                        (void *)d->scratch_surface, len)))
            return false;
        ((char *)d->scratch_surface)[len] = '\0';
        out->surface = d->scratch_surface;
    }
    return ((out->class_id < d->n_classes));
}

static int reading_cmp(const sgime_dict_t *d, uint32_t idx, const uint8_t *key,
                       uint32_t klen) {
    uint32_t a;
    if (d->data) {
        const uint8_t *rec = ((d->reading_idx + ((size_t)idx * 8u)));
        a = rd32(rec);
    } else {
        uint32_t b;
        if ((!dict_read_record(d, d->off_reading_idx, idx, (&a), (&b))))
            return 0;
    }
    const uint32_t rlen = ((a >> 24));
    const uint8_t *r = NULL;
    if ((!dict_read_reading(d, (a & 0xFFFFFFu), rlen, (&r))))
        return 0;
    const uint32_t n = (((rlen < klen) ? rlen : klen));
    int c = memcmp(r, key, n);
    if (c)
        return c;
    if ((rlen < klen))
        return -1;
    if ((rlen > klen))
        return 1;
    return 0;
}

bool sgime_dict_find(const sgime_dict_t *d, const uint8_t *kana, uint32_t len,
                     uint32_t *start, uint32_t *count) {
    if (((((((!d) || (!kana)) || (!len)) || (len > 255)) || (!start)) ||
         (!count)))
        return false;
    const uint32_t code = kana[0];
    if ((code >= 256))
        return false;
    uint32_t lo = ((d->buckets[code] / 8u));
    uint32_t hi = ((d->buckets[(code + 1)] / 8u));
    if ((lo >= hi))
        return false;
    while ((lo < hi)) {
        const uint32_t mid = ((lo + ((hi - lo) / 2)));
        const int c = reading_cmp(d, mid, kana, len);
        if ((c < 0))
            lo = ((mid + 1));
        else if ((c > 0))
            hi = mid;
        else {
            uint32_t a, b;
            if (d->data) {
                const uint8_t *rec = ((d->reading_idx + ((size_t)mid * 8u)));
                b = rd32((rec + 4));
            } else if ((!dict_read_record(d, d->off_reading_idx, mid, (&a),
                                          (&b)))) {
                return false;
            }
            *start = ((b & 0xFFFFFFu));
            *count = ((b >> 24));
            return (((*count) > 0));
        }
    }
    return false;
}

bool sgime_dict_prefix_begin(const sgime_dict_t *d, const uint8_t *kana,
                             uint32_t len, uint32_t *idx) {
    if ((((((!d) || (!kana)) || (!len)) || (len > 255)) || (!idx)))
        return false;
    const uint32_t code = kana[0];
    if ((code >= 256))
        return false;
    uint32_t lo = ((d->buckets[code] / 8u));
    uint32_t hi = ((d->buckets[(code + 1)] / 8u));
    while ((lo < hi)) {
        const uint32_t mid = ((lo + ((hi - lo) / 2)));
        if ((reading_cmp(d, mid, kana, len) < 0))
            lo = ((mid + 1));
        else
            hi = mid;
    }
    *idx = lo;
    return ((lo < d->n_readings));
}

bool sgime_dict_prefix_next(const sgime_dict_t *d, const uint8_t *kana,
                            uint32_t len, uint32_t *idx, sgime_reading_t *out) {
    if ((((((!d) || (!kana)) || (!len)) || (!idx)) || (!out)))
        return false;
    if (((*idx) >= d->n_readings))
        return false;
    sgime_reading_t r;
    if ((!sgime_dict_reading_at(d, (*idx), (&r))))
        return false;
    if (((r.len < len) || (memcmp(r.text, kana, len) != 0)))
        return false;
    *out = r;
    (*idx)++;
    return true;
}

const char *sgime_dict_class_name_of(const sgime_dict_t *d, uint8_t class_id) {
    if (((((!d) || (class_id >= d->n_classes)) || (!d->class_name_offsets)) ||
         (!d->class_names)))
        return "";
    const uint32_t off = d->class_name_offsets[class_id];
    return ((d->class_names + off));
}

int16_t sgime_dict_conn(const sgime_dict_t *d, uint8_t prev, uint8_t next) {
    if (((((!d) || (!d->matrix)) || (prev >= d->n_classes)) ||
         (next >= d->n_classes)))
        return 0;
    return d->matrix[(((size_t)prev * d->n_classes) + next)];
}

uint16_t sgime_dict_kind(const sgime_dict_t *d, uint8_t class_id) {
    if ((((!d) || (!d->class_kind)) || (class_id >= d->n_classes)))
        return 0;
    return d->class_kind[class_id];
}

bool sgime_dict_class_is(const sgime_dict_t *d, uint8_t class_id,
                         const char *name) {
    const char *s = sgime_dict_class_name_of(d, class_id);
    const size_t n = strlen(name);
    return (((strncmp(s, name, n) == 0) && ((s[n] == '\0') || (s[n] == '/'))));
}

uint32_t sgime_dict_entry_count(const sgime_dict_t *dict) {
    return ((dict ? dict->n_entries : 0));
}
uint32_t sgime_dict_reading_count(const sgime_dict_t *dict) {
    return ((dict ? dict->n_readings : 0));
}
uint32_t sgime_dict_class_count(const sgime_dict_t *dict) {
    return ((dict ? dict->n_classes : 0));
}
const char *sgime_dict_class_name(const sgime_dict_t *dict, uint32_t class_id) {
    return sgime_dict_class_name_of(dict, (uint8_t)class_id);
}

const char *sgime_dict_revision(const sgime_dict_t *dict) {
    return (((dict && dict->revision[0]) ? dict->revision : "unknown"));
}

// いまの SGNIME1 辞書は日本語だけ。IPA/MeCab/Sudachi の辞書を入れるときは、
// ヘッダに言語 ID を足してここで返す。
sgime_lang_t sgime_dict_language(const sgime_dict_t *dict) {
    (void)dict;
    return SGIME_LANG_JA;
}
