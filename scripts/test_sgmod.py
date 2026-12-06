#!/usr/bin/env python3
"""動的 SRAM ローダブルモジュール基盤（src/mod/sgmod.c）のホスト単体＆意地悪エッジケーステスト（2026-11-27）。"""
import os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REAL_OPL_C  = os.path.join(ROOT, "build", "generated", "sgmod_ymfm_opl.c")
REAL_OPM_C  = os.path.join(ROOT, "build", "generated", "sgmod_ymfm_opm.c")
REAL_OPN_C  = os.path.join(ROOT, "build", "generated", "sgmod_ymfm_opn.c")
REAL_MP3_C  = os.path.join(ROOT, "build", "generated", "sgmod_codec_mp3.c")
REAL_PCM2_C = os.path.join(ROOT, "build", "generated", "sgmod_vgm_pcm2.c")

HARNESS = r'''
#include "mod/sgmod.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_REAL_OPL_BLOB
extern const uint8_t  sgmod_ymfm_opl_blob[];
extern const uint32_t sgmod_ymfm_opl_blob_size;
#endif
#ifdef HAVE_REAL_OPM_BLOB
extern const uint8_t  sgmod_ymfm_opm_blob[];
extern const uint32_t sgmod_ymfm_opm_blob_size;
#endif
#ifdef HAVE_REAL_OPN_BLOB
extern const uint8_t  sgmod_ymfm_opn_blob[];
extern const uint32_t sgmod_ymfm_opn_blob_size;
#endif
#ifdef HAVE_REAL_MP3_BLOB
extern const uint8_t  sgmod_codec_mp3_blob[];
extern const uint32_t sgmod_codec_mp3_blob_size;
#endif
#ifdef HAVE_REAL_PCM2_BLOB
extern const uint8_t  sgmod_vgm_pcm2_blob[];
extern const uint32_t sgmod_vgm_pcm2_blob_size;
#endif

static int sram_budget = 65536;
static int live_allocs = 0;
static int alloc_count = 0, free_count = 0, sync_count = 0;
static int fail_invoke_rc = 0;
static int fail_fallback_rc = 0;
static int invoke_calls = 0;
static uintptr_t last_loaded_base = 0;

static void *mock_alloc(size_t bytes, size_t align, const char *tag) {
    (void)align; (void)tag;
    if ((int)bytes > sram_budget) return NULL;
    // 意図的に非ゼロのゴミ (0xAA) で埋めて BSS ゼロ初期化漏れを検出する
    void *p = malloc(bytes);
    if (p) {
        memset(p, 0xAA, bytes);
        sram_budget -= (int)bytes;
        alloc_count++;
        live_allocs++;
    }
    return p;
}
static void mock_free(void *ptr) {
    if (ptr) {
        free(ptr);
        free_count++;
        live_allocs--;
        assert(live_allocs >= 0);
    }
}
static void mock_sync(void *base, uint32_t bytes) {
    (void)base; (void)bytes;
    sync_count++;
}

typedef struct {
    int magic;
    bool from_sram;
    uintptr_t base;
} dummy_iface_t;

static int mock_invoke(void *base, uint32_t entry_off, const sgmod_ctx_t *ctx, void *iface, uint32_t iface_size) {
    invoke_calls++;
    assert(base != NULL);
    assert(ctx->in_sram == true);
    assert(ctx->base == base);
    if (fail_invoke_rc != 0) return fail_invoke_rc;
    last_loaded_base = (uintptr_t)base;
    if (iface && iface_size == sizeof(dummy_iface_t)) {
        dummy_iface_t *di = (dummy_iface_t *)iface;
        di->magic = 0x12345678;
        di->from_sram = true;
        di->base = (uintptr_t)base;
    }
    (void)entry_off;
    return 0;
}

static int fallback_init(const sgmod_ctx_t *ctx, void *iface, uint32_t iface_size) {
    assert(ctx->in_sram == false);
    assert(ctx->base == NULL);
    if (fail_fallback_rc != 0) return fail_fallback_rc;
    if (iface && iface_size == sizeof(dummy_iface_t)) {
        dummy_iface_t *di = (dummy_iface_t *)iface;
        di->magic = 0x55AA55AA;
        di->from_sram = false;
        di->base = 0;
    }
    return 0;
}

static uint32_t build_blob(uint8_t *buf, size_t cap, const char *name, uint32_t flags,
                           uint32_t image_size, uint32_t bss_size,
                           const uint32_t *relocs, uint32_t reloc_count,
                           uint32_t entry_off) {
    memset(buf, 0, cap);
    sgmod_hdr_t h = {0};
    h.magic = SGMOD_MAGIC;
    h.version = SGMOD_VERSION;
    h.kind = SGMOD_KIND_AUDIO;
    h.flags = flags;
    snprintf(h.name, sizeof h.name, "%s", name);
    h.image_size = image_size;
    h.bss_size = bss_size;
    h.reloc_count = reloc_count;
    h.entry_off = entry_off;
    memcpy(buf, &h, sizeof h);
    // テスト用再配置対象ワードを仕込む: offset 68 = 0x100 (データ), offset 72 = 0x41 (Thumb 関数), offset 76 = image_size (BSS 先頭)
    if (image_size >= 80u) {
        uint32_t v0 = 0x100u, v1 = 0x41u, v2 = image_size;
        memcpy(buf + 68u, &v0, 4u);
        memcpy(buf + 72u, &v1, 4u);
        memcpy(buf + 76u, &v2, 4u);
    }
    for (uint32_t i = 0; i < reloc_count; i++) {
        memcpy(buf + image_size + i * 4u, &relocs[i], 4u);
    }
    uint32_t total = image_size + reloc_count * 4u;
    h.crc32 = sgmod_crc32(buf, total);
    memcpy(buf, &h, sizeof h);
    return total;
}

static void resign_crc(uint8_t *buf, uint32_t total) {
    sgmod_hdr_t h;
    memcpy(&h, buf, sizeof h);
    h.crc32 = 0;
    memcpy(buf, &h, sizeof h);
    h.crc32 = sgmod_crc32(buf, total);
    memcpy(buf, &h, sizeof h);
}

int main(void) {
    sgmod_alloc_t a = { mock_alloc, mock_free, mock_sync, mock_invoke };
    sgmod_init(&a);

    uint8_t blob[256];
    const uint32_t rels3[3] = { 68u, 72u, 76u };
    uint32_t tot = build_blob(blob, sizeof blob, "ymfm.opl",
                              SGMOD_F_SRAM_PREFER | SGMOD_F_FLASH_OK | SGMOD_F_REENTRANT,
                              80u, 32u, rels3, 3u, 64u | 1u);

    // --- 1. ヘッダ破壊・境界エッジケース全網羅 ---
    assert(sgmod_validate(NULL, tot, NULL) == SGMOD_EINVAL);
    assert(sgmod_validate(blob, 63u, NULL) == SGMOD_EINVAL);

    // 1a. CRC 1bit 反転
    blob[70] ^= 0x01;
    assert(sgmod_register_rom(blob, tot, fallback_init) == SGMOD_ECRC);
    blob[70] ^= 0x01;

    // 1b. マジック不正
    uint8_t bad[256];
    memcpy(bad, blob, tot);
    bad[0] ^= 1;
    resign_crc(bad, tot);
    assert(sgmod_validate(bad, tot, NULL) == SGMOD_EINVAL);

    // 1c. バージョン不一致
    memcpy(bad, blob, tot);
    sgmod_hdr_t h;
    memcpy(&h, bad, sizeof h); h.version = SGMOD_VERSION + 1u; memcpy(bad, &h, sizeof h);
    resign_crc(bad, tot);
    assert(sgmod_validate(bad, tot, NULL) == SGMOD_ENOTSUP);

    // 1d. image_size < 64 / 非4B整列
    memcpy(bad, blob, tot);
    memcpy(&h, bad, sizeof h); h.image_size = 60u; memcpy(bad, &h, sizeof h);
    resign_crc(bad, tot);
    assert(sgmod_validate(bad, tot, NULL) == SGMOD_EINVAL);

    memcpy(bad, blob, tot);
    memcpy(&h, bad, sizeof h); h.image_size = 82u; memcpy(bad, &h, sizeof h);
    resign_crc(bad, tot);
    assert(sgmod_validate(bad, tot, NULL) == SGMOD_EINVAL);

    // 1e. image_size + bss_size の 32bit 整数オーバーフロー
    memcpy(bad, blob, tot);
    memcpy(&h, bad, sizeof h); h.bss_size = 0xFFFFFFC0u; memcpy(bad, &h, sizeof h);
    resign_crc(bad, tot);
    assert(sgmod_validate(bad, tot, NULL) == SGMOD_EINVAL);

    // 1f. 空名 / NUL 終端なし名
    memcpy(bad, blob, tot);
    memcpy(&h, bad, sizeof h); h.name[0] = '\0'; memcpy(bad, &h, sizeof h);
    resign_crc(bad, tot);
    assert(sgmod_validate(bad, tot, NULL) == SGMOD_EINVAL);

    memcpy(bad, blob, tot);
    memcpy(&h, bad, sizeof h); memset(h.name, 'A', SGMOD_NAME_MAX); memcpy(bad, &h, sizeof h);
    resign_crc(bad, tot);
    assert(sgmod_validate(bad, tot, NULL) == SGMOD_EINVAL);

    // 1g. blob_size 不足（再配置表が切れている）
    assert(sgmod_validate(blob, tot - 1u, NULL) == SGMOD_EINVAL);

    // 1h. entry_off がヘッダ内 / イメージ外
    memcpy(bad, blob, tot);
    memcpy(&h, bad, sizeof h); h.entry_off = 32u | 1u; memcpy(bad, &h, sizeof h);
    resign_crc(bad, tot);
    assert(sgmod_validate(bad, tot, NULL) == SGMOD_EINVAL);

    memcpy(bad, blob, tot);
    memcpy(&h, bad, sizeof h); h.entry_off = 80u | 1u; memcpy(bad, &h, sizeof h);
    resign_crc(bad, tot);
    assert(sgmod_validate(bad, tot, NULL) == SGMOD_EINVAL);

    // --- 2. 再配置表の意地悪エッジケース（リーク 0 確認付き）---
    const uint32_t bad_relocs[] = { 16u, 65u, 78u, 80u, 0xFFFFFFFCu };
    for (size_t i = 0; i < sizeof(bad_relocs)/sizeof(bad_relocs[0]); i++) {
        uint32_t r = bad_relocs[i];
        uint32_t bt = build_blob(bad, sizeof bad, "bad.rel",
                                 SGMOD_F_SRAM_PREFER | SGMOD_F_FLASH_OK,
                                 80u, 16u, &r, 1u, 64u | 1u);
        assert(sgmod_register_rom(bad, bt, fallback_init) >= 0);
        sgmod_handle_t hb;
        int before_live = live_allocs;
        assert(sgmod_link("bad.rel", NULL, NULL, 0, &hb) == SGMOD_EINVAL);
        assert(live_allocs == before_live); // 確保した SRAM が確実に解放されたこと
        assert(sgmod_unregister("bad.rel") == SGMOD_OK);
    }

    // --- 3. 正常登録・重複拒否・複数再配置（Thumb bit + BSS ゼロ化）検証 ---
    sram_budget = 65536;
    assert(sgmod_register_rom(blob, tot, fallback_init) == 0);
    assert(sgmod_register_rom(blob, tot, fallback_init) == SGMOD_EEXIST);
    assert(sgmod_count() == 1u);

    dummy_iface_t i1 = {0}, i2 = {0};
    sgmod_handle_t h1, h2;
    assert(sgmod_link("ymfm.opl", NULL, &i1, sizeof i1, &h1) == SGMOD_OK);
    assert(h1.in_sram == true && i1.from_sram == true && i1.magic == 0x12345678);
    // 3 つの再配置すべてと BSS 全 32 バイトのゼロ初期化を検証
    uint32_t w0 = 0, w1 = 0, w2 = 0;
    memcpy(&w0, (uint8_t *)h1.base + 68u, 4u);
    memcpy(&w1, (uint8_t *)h1.base + 72u, 4u);
    memcpy(&w2, (uint8_t *)h1.base + 76u, 4u);
    assert(w0 == (uint32_t)(uintptr_t)h1.base + 0x100u);
    assert(w1 == (uint32_t)(uintptr_t)h1.base + 0x41u); // Thumb bit 0 維持
    assert(w2 == (uint32_t)(uintptr_t)h1.base + 80u);   // BSS 先頭
    for (uint32_t b = 0; b < 32u; b++) assert(*((uint8_t *)h1.base + 80u + b) == 0u);

    // --- 4. 多重リンク共有・ビジー削除拒否・二重アンリンク拒否 ---
    assert(sgmod_link("ymfm.opl", NULL, &i2, sizeof i2, &h2) == SGMOD_OK);
    assert(h2.base == h1.base && live_allocs == 1);
    assert(sgmod_unregister("ymfm.opl") == SGMOD_EBUSY);
    assert(sgmod_unlink(&h1) == SGMOD_OK);
    assert(sgmod_unlink(&h1) == SGMOD_EINVAL); // 二重アンリンク拒否
    assert(live_allocs == 1);
    assert(sgmod_unlink(&h2) == SGMOD_OK);
    assert(live_allocs == 0);

    // --- 5. モジュール初期化失敗時のロールバック（リーク 0）---
    fail_invoke_rc = -42;
    sgmod_handle_t hf;
    assert(sgmod_link("ymfm.opl", NULL, &i1, sizeof i1, &hf) == -42);
    assert(live_allocs == 0);
    sgmod_info_t info;
    assert(sgmod_info(0, &info) && !info.loaded && info.ref_count == 0);
    fail_invoke_rc = 0;

    // --- 6. SRAM 枯渇 → フラッシュフォールバック → 回復後 SRAM 復帰 ---
    sram_budget = 0;
    fail_fallback_rc = -77;
    assert(sgmod_link("ymfm.opl", NULL, &i1, sizeof i1, &hf) == -77);
    assert(sgmod_info(0, &info) && !info.loaded && info.ref_count == 0);
    fail_fallback_rc = 0;

    dummy_iface_t i3 = {0};
    sgmod_handle_t h3;
    assert(sgmod_link("ymfm.opl", NULL, &i3, sizeof i3, &h3) == SGMOD_OK);
    assert(!h3.in_sram && h3.base == NULL && !i3.from_sram && i3.magic == 0x55AA55AA);
    assert(sgmod_unlink(&h3) == SGMOD_OK);

    // SRAM 回復 → 今度は SRAM に載る
    sram_budget = 65536;
    assert(sgmod_link("ymfm.opl", NULL, &i3, sizeof i3, &h3) == SGMOD_OK);
    assert(h3.in_sram && h3.base != NULL && i3.from_sram);
    assert(sgmod_unlink(&h3) == SGMOD_OK);
    assert(live_allocs == 0);

    // --- 7. フラグ制御: FLASH_OK なし (ENOMEM) / SRAM_PREFER なし (常に FLASH) / reloc_count=0 ---
    uint8_t b_sram_only[128], b_flash_only[128];
    uint32_t t_so = build_blob(b_sram_only, sizeof b_sram_only, "sram.only",
                               SGMOD_F_SRAM_PREFER, 80u, 8u, NULL, 0u, 64u | 1u);
    uint32_t t_fo = build_blob(b_flash_only, sizeof b_flash_only, "flash.only",
                               SGMOD_F_FLASH_OK, 80u, 0u, NULL, 0u, 64u | 1u);
    assert(sgmod_register_rom(b_sram_only, t_so, fallback_init) >= 0);
    assert(sgmod_register_rom(b_flash_only, t_fo, fallback_init) >= 0);

    sram_budget = 0;
    assert(sgmod_link("sram.only", NULL, &i3, sizeof i3, &h3) == SGMOD_ENOMEM);
    sram_budget = 65536;
    // reloc_count == 0 でも正常に SRAM ロード＆BSS ゼロ化
    assert(sgmod_link("sram.only", NULL, &i3, sizeof i3, &h3) == SGMOD_OK);
    assert(h3.in_sram);
    for (uint32_t b = 0; b < 8u; b++) assert(*((uint8_t *)h3.base + 80u + b) == 0u);
    assert(sgmod_unlink(&h3) == SGMOD_OK);

    // SRAM_PREFER なしなら SRAM 空きがあってもフラッシュ版で動く
    int prev_allocs = alloc_count;
    assert(sgmod_link("flash.only", NULL, &i3, sizeof i3, &h3) == SGMOD_OK);
    assert(!h3.in_sram && alloc_count == prev_allocs);
    assert(sgmod_unlink(&h3) == SGMOD_OK);

    // --- 8. 目録満杯 (SGMOD_MAX_MODULES) 境界 ---
    assert(sgmod_unregister("ymfm.opl") == SGMOD_OK);
    assert(sgmod_unregister("sram.only") == SGMOD_OK);
    assert(sgmod_unregister("flash.only") == SGMOD_OK);
    assert(sgmod_count() == 0u);

    uint8_t pool[SGMOD_MAX_MODULES + 1][128];
    for (unsigned i = 0; i < SGMOD_MAX_MODULES; i++) {
        char nm[16];
        snprintf(nm, sizeof nm, "mod.%02u", i);
        uint32_t ti = build_blob(pool[i], sizeof pool[i], nm, SGMOD_F_FLASH_OK, 80u, 0u, NULL, 0u, 64u | 1u);
        assert(sgmod_register_rom(pool[i], ti, fallback_init) >= 0);
    }
    assert(sgmod_count() == SGMOD_MAX_MODULES);
    uint32_t tex = build_blob(pool[SGMOD_MAX_MODULES], sizeof pool[0], "mod.overflow", SGMOD_F_FLASH_OK, 80u, 0u, NULL, 0u, 64u | 1u);
    assert(sgmod_register_rom(pool[SGMOD_MAX_MODULES], tex, fallback_init) == SGMOD_ENOMEM);
    assert(sgmod_unregister("mod.00") == SGMOD_OK);
    assert(sgmod_register_rom(pool[SGMOD_MAX_MODULES], tex, fallback_init) >= 0);

    // 不正検索・不正引数
    assert(sgmod_find(NULL) == SGMOD_EINVAL);
    assert(sgmod_find("") == SGMOD_EINVAL);
    assert(sgmod_find("no.such.mod") == SGMOD_ENOENT);
    assert(sgmod_link(NULL, NULL, NULL, 0, &h3) == SGMOD_EINVAL);
    assert(sgmod_link("mod.01", NULL, NULL, 0, NULL) == SGMOD_EINVAL);

    // --- 9. 実ビルド済み ymfm.opl モジュールバイナリの完全検証 ---
#ifdef HAVE_REAL_OPL_BLOB
    sgmod_init(&a);
    sram_budget = 65536;
    sgmod_hdr_t oh;
    assert(sgmod_validate(sgmod_ymfm_opl_blob, sgmod_ymfm_opl_blob_size, &oh) == SGMOD_OK);
    assert(strcmp(oh.name, "ymfm.opl") == 0);
    assert(oh.kind == SGMOD_KIND_AUDIO);
    assert(oh.reloc_count > 0u);
    assert((oh.entry_off & 1u) == 1u); // Cortex-M Thumb bit
    assert(sgmod_register_rom(sgmod_ymfm_opl_blob, sgmod_ymfm_opl_blob_size, fallback_init) == 0);
    sgmod_handle_t ho;
    assert(sgmod_link("ymfm.opl", NULL, NULL, 0, &ho) == SGMOD_OK);
    assert(ho.in_sram && ho.base != NULL && ho.size == oh.image_size + oh.bss_size);
    // 実バイナリの BSS 全バイトがゼロ初期化されていること
    for (uint32_t b = 0; b < oh.bss_size; b++) {
        assert(*((uint8_t *)ho.base + oh.image_size + b) == 0u);
    }
    assert(sgmod_unlink(&ho) == SGMOD_OK);
    assert(live_allocs == 0);
    printf("test_sgmod: real ymfm.opl blob verified (%u B + %u B bss, %u relocs)\n",
           oh.image_size, oh.bss_size, oh.reloc_count);
#endif

#ifdef HAVE_REAL_OPM_BLOB
    {
        sram_budget = 65536;
        sgmod_hdr_t mh;
        assert(sgmod_validate(sgmod_ymfm_opm_blob, sgmod_ymfm_opm_blob_size, &mh) == SGMOD_OK);
        assert(strcmp(mh.name, "ymfm.opm") == 0);
        assert(mh.kind == SGMOD_KIND_AUDIO);
        assert(mh.reloc_count > 0u);
        assert((mh.entry_off & 1u) == 1u);
        assert(sgmod_register_rom(sgmod_ymfm_opm_blob, sgmod_ymfm_opm_blob_size, fallback_init) >= 0);
        // OPL + OPM 同時ロード → 個別解放 → リーク 0 確認
        sgmod_handle_t hm;
        assert(sgmod_link("ymfm.opm", NULL, NULL, 0, &hm) == SGMOD_OK);
        assert(hm.in_sram && hm.base != NULL && hm.size == mh.image_size + mh.bss_size);
        for (uint32_t b = 0; b < mh.bss_size; b++) {
            assert(*((uint8_t *)hm.base + mh.image_size + b) == 0u);
        }
#ifdef HAVE_REAL_OPL_BLOB
        sgmod_handle_t ho2;
        assert(sgmod_link("ymfm.opl", NULL, NULL, 0, &ho2) == SGMOD_OK);
        assert(ho2.in_sram && ho2.base != hm.base);
        assert(sgmod_unlink(&ho2) == SGMOD_OK);
#endif
        assert(sgmod_unlink(&hm) == SGMOD_OK);
        assert(live_allocs == 0);
        printf("test_sgmod: real ymfm.opm blob verified (%u B + %u B bss, %u relocs)\n",
               mh.image_size, mh.bss_size, mh.reloc_count);
    }
#endif

#ifdef HAVE_REAL_OPN_BLOB
    {
        sram_budget = 65536;
        sgmod_hdr_t nh;
        assert(sgmod_validate(sgmod_ymfm_opn_blob, sgmod_ymfm_opn_blob_size, &nh) == SGMOD_OK);
        assert(strcmp(nh.name, "ymfm.opn") == 0);
        assert(nh.kind == SGMOD_KIND_AUDIO);
        assert(nh.reloc_count > 0u);
        assert((nh.entry_off & 1u) == 1u);
        assert(sgmod_register_rom(sgmod_ymfm_opn_blob, sgmod_ymfm_opn_blob_size, fallback_init) >= 0);
        sgmod_handle_t hn;
        assert(sgmod_link("ymfm.opn", NULL, NULL, 0, &hn) == SGMOD_OK);
        assert(hn.in_sram && hn.base != NULL && hn.size == nh.image_size + nh.bss_size);
        for (uint32_t b = 0; b < nh.bss_size; b++) {
            assert(*((uint8_t *)hn.base + nh.image_size + b) == 0u);
        }
        assert(sgmod_unlink(&hn) == SGMOD_OK);
        assert(live_allocs == 0);
        printf("test_sgmod: real ymfm.opn blob verified (%u B + %u B bss, %u relocs)\n",
               nh.image_size, nh.bss_size, nh.reloc_count);
    }
#endif

#ifdef HAVE_REAL_MP3_BLOB
    {
        sram_budget = 65536;
        sgmod_hdr_t mp;
        assert(sgmod_validate(sgmod_codec_mp3_blob, sgmod_codec_mp3_blob_size, &mp) == SGMOD_OK);
        assert(strcmp(mp.name, "codec.mp3") == 0);
        assert(mp.kind == SGMOD_KIND_AUDIO);
        assert(mp.reloc_count > 0u);
        assert((mp.entry_off & 1u) == 1u);
        assert(sgmod_register_rom(sgmod_codec_mp3_blob, sgmod_codec_mp3_blob_size, fallback_init) >= 0);
        sgmod_handle_t hmp;
        assert(sgmod_link("codec.mp3", NULL, NULL, 0, &hmp) == SGMOD_OK);
        assert(hmp.in_sram && hmp.base != NULL && hmp.size == mp.image_size + mp.bss_size);
        for (uint32_t b = 0; b < mp.bss_size; b++) {
            assert(*((uint8_t *)hmp.base + mp.image_size + b) == 0u);
        }
        assert(sgmod_unlink(&hmp) == SGMOD_OK);
        assert(live_allocs == 0);
        printf("test_sgmod: real codec.mp3 blob verified (%u B + %u B bss, %u relocs)\n",
               mp.image_size, mp.bss_size, mp.reloc_count);
    }
#endif

#ifdef HAVE_REAL_PCM2_BLOB
    {
        sram_budget = 65536;
        sgmod_hdr_t ph;
        assert(sgmod_validate(sgmod_vgm_pcm2_blob, sgmod_vgm_pcm2_blob_size, &ph) == SGMOD_OK);
        assert(strcmp(ph.name, "vgm.pcm2") == 0);
        assert(ph.kind == SGMOD_KIND_AUDIO);
        assert(ph.reloc_count > 0u);
        assert((ph.entry_off & 1u) == 1u);
        assert(sgmod_register_rom(sgmod_vgm_pcm2_blob, sgmod_vgm_pcm2_blob_size, fallback_init) >= 0);
        // OPM + PCM2 同時ロード（skyward_pulse.vgz の構成）→ 個別解放 → リーク 0 確認
        sgmod_handle_t hp;
        assert(sgmod_link("vgm.pcm2", NULL, NULL, 0, &hp) == SGMOD_OK);
        assert(hp.in_sram && hp.base != NULL && hp.size == ph.image_size + ph.bss_size);
        for (uint32_t b = 0; b < ph.bss_size; b++) {
            assert(*((uint8_t *)hp.base + ph.image_size + b) == 0u);
        }
#ifdef HAVE_REAL_OPM_BLOB
        sgmod_handle_t hm2;
        assert(sgmod_link("ymfm.opm", NULL, NULL, 0, &hm2) == SGMOD_OK);
        assert(hm2.in_sram && hm2.base != hp.base);
        assert(sgmod_unlink(&hm2) == SGMOD_OK);
#endif
        assert(sgmod_unlink(&hp) == SGMOD_OK);
        assert(live_allocs == 0);
        printf("test_sgmod: real vgm.pcm2 blob verified (%u B + %u B bss, %u relocs)\n",
               ph.image_size, ph.bss_size, ph.reloc_count);
    }
#endif

    printf("test_sgmod: all edge-case assertions passed\n");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as td:
    cpath = os.path.join(td, "test_sgmod.c")
    bpath = os.path.join(td, "test_sgmod")
    with open(cpath, "w") as f:
        f.write(HARNESS)
    cmd = ["gcc", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(ROOT, "src"),
           cpath, os.path.join(ROOT, "src/mod/sgmod.c")]
    if os.path.exists(REAL_OPL_C):
        cmd += ["-DHAVE_REAL_OPL_BLOB", REAL_OPL_C]
    if os.path.exists(REAL_OPM_C):
        cmd += ["-DHAVE_REAL_OPM_BLOB", REAL_OPM_C]
    if os.path.exists(REAL_OPN_C):
        cmd += ["-DHAVE_REAL_OPN_BLOB", REAL_OPN_C]
    if os.path.exists(REAL_MP3_C):
        cmd += ["-DHAVE_REAL_MP3_BLOB", REAL_MP3_C]
    if os.path.exists(REAL_PCM2_C):
        cmd += ["-DHAVE_REAL_PCM2_BLOB", REAL_PCM2_C]
    cmd += ["-o", bpath]
    subprocess.run(cmd, check=True)
    subprocess.run([bpath], check=True)
