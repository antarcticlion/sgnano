// sgmod 基盤: 名前で引ける再配置可能モジュール目録・動的 SRAM ローダー（2026-11-27）。
#include "mod/sgmod.h"

#include <stddef.h>
#include <string.h>

typedef struct {
    bool used;
    const uint8_t *blob;
    uint32_t blob_size;
    sgmod_hdr_t hdr;
    sgmod_init_fn fallback_init;
    bool loaded;
    bool in_sram;
    void *base;
    uint32_t alloc_size;
    uint16_t ref_count;
} sgmod_slot_t;

static sgmod_slot_t slots[SGMOD_MAX_MODULES];
static sgmod_alloc_t alloc_ops;

// 標準 IEEE 802.3 CRC32（ニブル表 16 項 = 64 B、SRAM 消費を最小化）
static const uint32_t crc_nib[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
    0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
    0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
};

static uint32_t crc_step(uint32_t c, const uint8_t *p, uint32_t n) {
    while ((n--)) {
        c ^= (*(p++));
        c = (((c >> 4) ^ crc_nib[(c & 15u)]));
        c = (((c >> 4) ^ crc_nib[(c & 15u)]));
    }
    return c;
}

uint32_t sgmod_crc32(const void *data, uint32_t len) {
    return ((crc_step(0xFFFFFFFFu, (const uint8_t *)data, len) ^ 0xFFFFFFFFu));
}

static uint32_t calc_mod_crc(const uint8_t *blob, uint32_t total_len) {
    const uint32_t crc_off = (uint32_t)offsetof(sgmod_hdr_t, crc32);
    const uint8_t zero4[4] = {0, 0, 0, 0};
    uint32_t c = 0xFFFFFFFFu;
    c = crc_step(c, blob, crc_off);
    c = crc_step(c, zero4, 4u);
    if ((total_len > (crc_off + 4u)))
        c = crc_step(c, ((blob + crc_off) + 4u), (total_len - (crc_off + 4u)));
    return ((c ^ 0xFFFFFFFFu));
}

// 【2026-12-05、監査 M2-22】区画の表を書き換える口（登録・外す・結ぶ・解く）は 1 度に 1 つ。
// 取れなければ SGMOD_EBUSY（呼び手は音楽のタスクで、重なるのは遠隔の試しなど。待たずに断る）
static volatile bool slots_busy;
static bool slots_take(void) {
    return (!__atomic_test_and_set((&slots_busy), __ATOMIC_ACQUIRE));
}
static void slots_give(void) {
    __atomic_clear((&slots_busy), __ATOMIC_RELEASE);
}

void sgmod_init(const sgmod_alloc_t *alloc) {
    // 載せていた SRAM を返してから消す（作り直しで漏れていた。監査 M2-22）
    for (unsigned i = 0; (i < SGMOD_MAX_MODULES); (i++))
        if ((((slots[i].loaded && slots[i].in_sram) && slots[i].base) &&
             alloc_ops.free_sram))
            alloc_ops.free_sram(slots[i].base);
    memset(slots, 0, sizeof slots);
    if (alloc)
        alloc_ops = (*alloc);
    else
        memset((&alloc_ops), 0, sizeof alloc_ops);
}

int sgmod_validate(const void *blob, uint32_t blob_size, sgmod_hdr_t *out_hdr) {
    if (((!blob) || (blob_size < sizeof(sgmod_hdr_t))))
        return SGMOD_EINVAL;
    sgmod_hdr_t h;
    memcpy((&h), blob, sizeof h);
    if ((h.magic != SGMOD_MAGIC))
        return SGMOD_EINVAL;
    if ((h.version != SGMOD_VERSION))
        return SGMOD_ENOTSUP;
    if (((h.image_size < sizeof(sgmod_hdr_t)) || (h.image_size & 3u)))
        return SGMOD_EINVAL;
    if ((((uint64_t)h.image_size + (uint64_t)h.bss_size) > 0xFFFFFFFFull))
        return SGMOD_EINVAL;
    if (((!h.name[0]) || (h.name[(SGMOD_NAME_MAX - 1u)] != '\0')))
        return SGMOD_EINVAL;
    const uint64_t total =
        (((uint64_t)h.image_size + ((uint64_t)h.reloc_count * 4u)));
    if ((total > (uint64_t)blob_size))
        return SGMOD_EINVAL;
    if ((!(h.entry_off & 1u))) // 入口は Thumb（奇数）でなければ呼べない（監査・低）
        return SGMOD_EINVAL;
    const uint32_t entry_addr = ((h.entry_off & (~1u)));
    if (((entry_addr < sizeof(sgmod_hdr_t)) || (entry_addr >= h.image_size)))
        return SGMOD_EINVAL;
    if ((calc_mod_crc((const uint8_t *)blob, (uint32_t)total) != h.crc32))
        return SGMOD_ECRC;
    if (out_hdr)
        *out_hdr = h;
    return SGMOD_OK;
}

int sgmod_find(const char *name) {
    if (((!name) || (!name[0])))
        return SGMOD_EINVAL;
    for (unsigned i = 0; (i < SGMOD_MAX_MODULES); (i++)) {
        if ((slots[i].used &&
             (strncmp(slots[i].hdr.name, name, SGMOD_NAME_MAX) == 0)))
            return (int)i;
    }
    return SGMOD_ENOENT;
}

int sgmod_register_rom(const void *blob, uint32_t blob_size,
                       sgmod_init_fn fallback_init) {
    sgmod_hdr_t h;
    const int vr = sgmod_validate(blob, blob_size, (&h));
    if ((vr != SGMOD_OK))
        return vr;
    if ((sgmod_find(h.name) >= 0))
        return SGMOD_EEXIST;
    int free_i = -1;
    for (unsigned i = 0; (i < SGMOD_MAX_MODULES); (i++)) {
        if ((!slots[i].used)) {
            free_i = (int)i;
            break;
        }
    }
    if ((free_i < 0))
        return SGMOD_ENOMEM;
    sgmod_slot_t *s = (&slots[free_i]);
    memset(s, 0, sizeof *s);
    s->used = true;
    s->blob = (const uint8_t *)blob;
    s->blob_size = blob_size;
    s->hdr = h;
    s->fallback_init = fallback_init;
    return free_i;
}

static int unregister_locked(const char *name) {
    const int idx = sgmod_find(name);
    if ((idx < 0))
        return idx;
    sgmod_slot_t *s = (&slots[idx]);
    if ((s->ref_count > 0u))
        return SGMOD_EBUSY;
    memset(s, 0, sizeof *s);
    return SGMOD_OK;
}

static void sync_icache(void *base, uint32_t bytes) {
    if (alloc_ops.sync_code)
        alloc_ops.sync_code(base, bytes);
#if defined(__arm__)
    __asm volatile("dsb\n isb" ::: "memory");
#endif
}

static int invoke_entry(const sgmod_slot_t *s, const sgmod_ctx_t *ctx,
                        void *iface, uint32_t iface_size) {
    if (alloc_ops.invoke_relocated) {
        return alloc_ops.invoke_relocated(s->base, s->hdr.entry_off, ctx, iface,
                                          iface_size);
    }
    const uintptr_t fn_addr =
        (((uintptr_t)s->base + (uintptr_t)s->hdr.entry_off));
    sgmod_init_fn fn = (sgmod_init_fn)fn_addr;
    return fn(ctx, iface, iface_size);
}

static int link_locked(const char *name, const void *host_api, void *iface,
               uint32_t iface_size, sgmod_handle_t *out) {
    if (((!name) || (!out)))
        return SGMOD_EINVAL;
    out->slot = -1;
    out->in_sram = false;
    out->base = NULL;
    out->size = 0;
    const int idx = sgmod_find(name);
    if ((idx < 0))
        return idx;
    sgmod_slot_t *s = (&slots[idx]);

    // 既にロード済みなら参照カウントを増やして共有
    if (s->loaded) {
        // 共有してよいのは SGMOD_F_REENTRANT の区画だけ（状態を 1 組しか持たない区画を 2 人が
        // 使うと壊す。監査 M2-22）
        if ((!(s->hdr.flags & SGMOD_F_REENTRANT)))
            return SGMOD_EBUSY;
        if ((s->ref_count == 0xFFFFu))
            return SGMOD_ENOMEM;
        const sgmod_ctx_t ctx = {SGMOD_VERSION, s->in_sram, s->base,
                                 s->alloc_size, host_api};
        const int rc =
            ((s->in_sram ? invoke_entry(s, (&ctx), iface, iface_size)
                         : (s->fallback_init
                                ? s->fallback_init((&ctx), iface, iface_size)
                                : SGMOD_EINVAL)));
        if ((rc != 0))
            return rc;
        s->ref_count++;
        out->slot = idx;
        out->in_sram = s->in_sram;
        out->base = s->base;
        out->size = s->alloc_size;
        return SGMOD_OK;
    }

    // 1. SRAM への動的再配置ロードを試行
    const uint32_t need = ((s->hdr.image_size + s->hdr.bss_size));
    void *mem = (((alloc_ops.alloc_sram && (s->hdr.flags & SGMOD_F_SRAM_PREFER))
                      ? alloc_ops.alloc_sram(need, 32u, s->hdr.name)
                      : NULL));
    if (mem) {
        uint8_t *dst = (uint8_t *)mem;
        memcpy(dst, s->blob, s->hdr.image_size);
        const uint8_t *rel_p = ((s->blob + s->hdr.image_size));
        const uint32_t base32 = (uint32_t)(uintptr_t)dst;
        for (uint32_t i = 0; (i < s->hdr.reloc_count); (i++)) {
            uint32_t at = 0;
            memcpy((&at), (rel_p + (i * 4u)), 4u);
            if ((((at & 3u) || (at < sizeof(sgmod_hdr_t))) ||
                 (at > (s->hdr.image_size - 4u)))) {
                if (alloc_ops.free_sram)
                    alloc_ops.free_sram(mem);
                return SGMOD_EINVAL;
            }
            uint32_t w = 0;
            memcpy((&w), (dst + at), 4u);
            w += base32;
            memcpy((dst + at), (&w), 4u);
        }
        if (s->hdr.bss_size)
            memset((dst + s->hdr.image_size), 0, s->hdr.bss_size);
        sync_icache(dst, need);

        s->base = dst;
        s->alloc_size = need;
        const sgmod_ctx_t ctx = {SGMOD_VERSION, true, dst, need, host_api};
        const int rc = invoke_entry(s, (&ctx), iface, iface_size);
        if ((rc != 0)) {
            s->base = NULL;
            s->alloc_size = 0;
            if (alloc_ops.free_sram)
                alloc_ops.free_sram(mem);
            return rc;
        }
        s->loaded = true;
        s->in_sram = true;
        s->ref_count = 1u;
        out->slot = idx;
        out->in_sram = true;
        out->base = dst;
        out->size = need;
        return SGMOD_OK;
    }

    // 2. SRAM に置けないときはフラッシュのまま走らせる（フォールバック）
    if ((s->fallback_init && (s->hdr.flags & SGMOD_F_FLASH_OK))) {
        const sgmod_ctx_t ctx = {SGMOD_VERSION, false, NULL, 0u, host_api};
        const int rc = s->fallback_init((&ctx), iface, iface_size);
        if ((rc != 0))
            return rc;
        s->loaded = true;
        s->in_sram = false;
        s->base = NULL;
        s->alloc_size = 0u;
        s->ref_count = 1u;
        out->slot = idx;
        out->in_sram = false;
        out->base = NULL;
        out->size = 0u;
        return SGMOD_OK;
    }

    return SGMOD_ENOMEM;
}

static int unlink_locked(sgmod_handle_t *h) {
    if ((((!h) || (h->slot < 0)) || (h->slot >= (int)SGMOD_MAX_MODULES)))
        return SGMOD_EINVAL;
    sgmod_slot_t *s = (&slots[h->slot]);
    if ((((!s->used) || (!s->loaded)) || (s->ref_count == 0u)))
        return SGMOD_EINVAL;
    s->ref_count--;
    if ((s->ref_count == 0u)) {
        if (((s->in_sram && s->base) && alloc_ops.free_sram))
            alloc_ops.free_sram(s->base);
        s->loaded = false;
        s->in_sram = false;
        s->base = NULL;
        s->alloc_size = 0u;
    }
    h->slot = -1;
    h->in_sram = false;
    h->base = NULL;
    h->size = 0u;
    return SGMOD_OK;
}

unsigned sgmod_count(void) {
    unsigned n = 0;
    for (unsigned i = 0; (i < SGMOD_MAX_MODULES); (i++))
        if (slots[i].used)
            n++;
    return n;
}

bool sgmod_info(unsigned idx, sgmod_info_t *out) {
    if ((!out))
        return false;
    unsigned cur = 0;
    for (unsigned i = 0; (i < SGMOD_MAX_MODULES); (i++)) {
        if ((!slots[i].used))
            continue;
        if (((cur++) == idx)) {
            memset(out, 0, sizeof *out);
            memcpy(out->name, slots[i].hdr.name, SGMOD_NAME_MAX);
            out->kind = slots[i].hdr.kind;
            out->ref_count = slots[i].ref_count;
            out->flags = slots[i].hdr.flags;
            out->image_size = slots[i].hdr.image_size;
            out->bss_size = slots[i].hdr.bss_size;
            out->loaded = slots[i].loaded;
            out->in_sram = slots[i].in_sram;
            out->base = slots[i].base;
            return true;
        }
    }
    return false;
}

int sgmod_link(const char *name, const void *host_api, void *iface,
               uint32_t iface_size, sgmod_handle_t *out) {
    if ((!slots_take()))
        return SGMOD_EBUSY;
    const int rc = link_locked(name, host_api, iface, iface_size, out);
    slots_give();
    return rc;
}

int sgmod_unlink(sgmod_handle_t *h) {
    if ((!slots_take()))
        return SGMOD_EBUSY;
    const int rc = unlink_locked(h);
    slots_give();
    return rc;
}

int sgmod_unregister(const char *name) {
    if ((!slots_take()))
        return SGMOD_EBUSY;
    const int rc = unregister_locked(name);
    slots_give();
    return rc;
}
