// SGX のブロックストア（ABI 4.0、2026-11-06、docs/sgx_abi.md §5.16）。
// ファイル 1 つを block_size のブロックの並びとして、PSRAM のキャッシュ（cache_blocks 個）に必要な分だけ載せる。
// 読むのは置き場の一覧からの直読み（rbfs_ra_read）、書くのはファイルの中のセクタのその場の書き換え（rbfs_ra_write）。
// ファイルの大きさ・置き場・ディレクトリの項目は変えない（作るときだけ 0 で埋めて流し書き）。
//
// 決まり:
// - 口はすべてプログラムのタスクから（sgx.c の a_store_*）。usb_lock を持って順番に並べる（rbfs も中で取る。入れ子でよい）
// - キャッシュは pmem（キャッシュを通らない窓で取る）。プログラムにはキャッシュを通る窓の番地を渡すので、
//   書き戻す前に XIP のキャッシュを書き出し（clean）、読み込んだあとは捨てる（invalidate）。a_psram_alloc と同じ扱い
// - 書き戻すのは 追い出すとき・flush・close・プログラムがふつうに終わるとき（sgx_store_close_owner）。
//   止められた（SIGKILL）・後片づけで捨てるとき（sgx_store_drop_owner）は書き戻さない
// - コードはフラッシュ（sgx.c と同じ）。0 で埋める流し書きの引き取り（zero_pull）だけは USB のタスクから呼ばれるので SRAM
#include "sgx/sgx_store.h"

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "hardware/xip_cache.h"
#include "mem/vmem.h"
#include "input/usbkbd.h" // usb_lock
#include "ruby/rbfs.h"
#include "ruby/rbpath.h"
#include "psram/psram.h" // PSRAM_CACHED_BASE / PSRAM_NOCACHE_BASE
#include "filer/filer.h" // app_is_app_task / app_yield
#include "rtos/m33beatos.h"

typedef struct {
    uint32_t block; // 載っているブロック（valid のとき）
    uint32_t lru;   // 最後に使った順（大きいほど新しい）
    uint16_t pin;   // get の数 - release の数
    bool valid, dirty;
} slot_t;

typedef struct {
    int owner; // プログラムの番号（sgx.c）
    bool ro;   // 読むだけ
    int err;   // 最後の誤り（-SGX_E*）。媒体の誤りのあとは failed
    bool failed;
    uint32_t bs, count, ncache;
    uint8_t *cache; // キャッシュ（pmem、キャッシュを通らない窓）
    slot_t *slot;   // ncache 個（pmem）
    uint32_t tick;
    rbfs_ra_t ra; // 置き場の一覧と受け場（この構造ごと pmem）
    sgx_store_stats_t st;
} store_t;

static store_t
    *stores[SGX_STORE_MAX]; // 空きは NULL（中身は PSRAM。ここは番地だけ）

static void *cached(void *p) {
    return (
        (p ? (void *)(((uintptr_t)p - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE)
           : NULL));
}
static uintptr_t xoff(const void *c) {
    return (((uintptr_t)c - XIP_BASE));
}
static uint32_t lines(uint32_t n) {
    return ((((n + XIP_CACHE_LINE_SIZE) - 1u) &
             (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
}
static uint8_t *slot_nc(const store_t *s, unsigned i) {
    return ((s->cache + ((size_t)i * s->bs)));
} // キャッシュを通らない窓
static uint8_t *slot_c(const store_t *s, unsigned i) {
    return (uint8_t *)cached(slot_nc(s, i));
} // プログラムに渡す番地
static bool pow2(uint32_t v) {
    return ((v && (!(v & (v - 1u)))));
}

static store_t *get_store(int id) {
    if (((id < 0) || (id >= (int)SGX_STORE_MAX)))
        return NULL;
    return stores[id];
}
// 【2026-11-07】EIO は固定しない（一時的な USB の誤りのあとも使い続けられるように。POV-Ray の 02 で 1 回の誤りのあと最後まで
// チェックポイントが書けなかった）。固定するのは ENODEV（媒体が抜けた）だけ。書けなかったブロックは dirty のまま残り、次に書き直す
static int fail(store_t *s, int e) { // e は SGX_E*（正の数）。返すのは負の数
    if (s) {
        s->err = (-e);
        s->st.errors++;
        if ((e == SGX_ENODEV))
            s->failed = true;
    }
    return (-e);
}

// ---- 1 度に 1 つの操作（2026-11-07）----
// rbfs の読み書きの間は usb_lock が返るので、ほかのタスクが同じストアに入って、書き戻しの途中の場所を追い出し先に選ぶことがあった。
// ストアの口は始めから終わりまで store_mx を持つ（全部のストアで 1 つ。カーネルが触るので SRAM）。順番は store_mx -> rbfs の鍵 -> usb_lock
static mb_mutex_t store_mx;
void sgx_store_lock_init(void) {
    mb_mutex_init((&store_mx), "sgx store");
}
static void store_lock(void) {
    unsigned n = usb_unlock_all();
    if (app_is_app_task()) { // アプリ（後片づけ）は眠らずに回しながら試す（rbfs の鍵と同じ）
        while ((mb_mutex_lock((&store_mx), 0) != MB_OK)) {
            usb_relock(n);
            app_yield();
            n = usb_unlock_all();
        }
    } else
        mb_mutex_lock_always((&store_mx));
    usb_relock(n);
}
static void store_unlock(void) {
    (void)mb_mutex_unlock((&store_mx));
}

// ---- 作るとき 0 で埋める流し書き（USB のタスクの完了の中から呼ばれる: SRAM）----
static volatile uint32_t zero_left;
static uint32_t __not_in_flash_func(zero_pull)(uint8_t *dst, uint32_t max) {
    const uint32_t n = (((zero_left < max) ? zero_left : max));
    for (uint32_t i = 0; (i < n); (i++))
        dst[i] = 0; // memset はフラッシュかもしれないので自分で
    zero_left -= n;
    return n;
}
static rbfs_err_t create_zero(const char *abs, uint32_t bytes) {
    zero_left = bytes;
    rbfs_err_t e = rbfs_write_stream_begin(abs, bytes, zero_pull);
    if ((!e))
        e = rbfs_write_stream_end();
    return e;
}

// ---- 1 ブロックの読み書き（usb_lock の中）----
static int write_slot(store_t *s, unsigned i) {
    slot_t *sl = (&s->slot[i]);
    if (((!sl->valid) || (!sl->dirty)))
        return 0;
    xip_cache_clean_range(
        xoff(slot_c(s, i)),
        lines(s->bs)); // プログラムが書いた行をキャッシュから PSRAM へ
    const uint32_t t0 = time_us_32();
    rbfs_err_t e =
        rbfs_ra_write((&s->ra), (sl->block * s->bs), slot_nc(s, i), s->bs);
    if ((e == RBFS_EIO)) {
        s->st.errors++;
        e = rbfs_ra_write((&s->ra), (sl->block * s->bs), slot_nc(s, i), s->bs);
    } // 一時的な誤りに 1 回だけ
    const uint32_t dt = ((time_us_32() - t0));
    if ((dt > s->st.max_wait_us))
        s->st.max_wait_us = dt;
    if (e)
        return fail(s, (int)e);
    sl->dirty = false;
    s->st.writebacks++;
    s->st.bytes_written += s->bs;
    return 0;
}
static int read_slot(store_t *s, unsigned i, uint32_t block) {
    slot_t *sl = (&s->slot[i]);
    const uint32_t t0 = time_us_32();
    xip_cache_invalidate_range(
        xoff(slot_c(s, i)),
        lines(s->bs)); // 前のブロックの行を捨てる（書き戻しは済んでいる）
    rbfs_err_t e =
        rbfs_ra_read((&s->ra), (block * s->bs), slot_nc(s, i), s->bs);
    if ((e == RBFS_EIO)) {
        s->st.errors++;
        e = rbfs_ra_read((&s->ra), (block * s->bs), slot_nc(s, i), s->bs);
    } // 一時的な誤りに 1 回だけ
    xip_cache_invalidate_range(
        xoff(slot_c(s, i)),
        lines(s->bs)); // 読んでいる間に投機で入った行も捨てる
    const uint32_t dt = ((time_us_32() - t0));
    if ((dt > s->st.max_wait_us))
        s->st.max_wait_us = dt;
    if (e) {
        sl->valid = false;
        return fail(s, (int)e);
    }
    sl->valid = true;
    sl->dirty = false;
    sl->pin = 0;
    sl->block = block;
    s->st.misses++;
    s->st.bytes_read += s->bs;
    return 0;
}
// 載っている場所（無ければ -1）
static int find_slot(const store_t *s, uint32_t block) {
    for (unsigned i = 0; (i < s->ncache); (i++))
        if ((s->slot[i].valid && (s->slot[i].block == block)))
            return (int)i;
    return -1;
}
// 空いている場所か、取り出されていない中でいちばん古い場所（書いてあれば書き戻す）。無ければ -SGX_EBUSY
static int take_slot(store_t *s) {
    int best = -1;
    for (unsigned i = 0; (i < s->ncache); (i++)) {
        const slot_t *sl = (&s->slot[i]);
        if ((!sl->valid))
            return (int)i;
        if (sl->pin)
            continue;
        if (((best < 0) || (sl->lru < s->slot[best].lru)))
            best = (int)i;
    }
    if ((best < 0))
        return fail(s, SGX_EBUSY);
    const int e = write_slot(s, (unsigned)best);
    if (e)
        return e;
    s->slot[best].valid = false;
    s->st.evictions++;
    return best;
}

// ---- 口 ----
void sgx_store_reset(void) {
    memset(stores, 0, sizeof stores);
}

static void free_store(int id) {
    store_t *s = stores[id];
    if ((!s))
        return;
    stores[id] = NULL;
    if (s->ra.open)
        rbfs_ra_close((&s->ra));
    if (s->cache)
        pmem_free(s->cache);
    if (s->slot)
        pmem_free(s->slot);
    pmem_free(s);
}

int sgx_store_open(int owner, const char *abs, const sgx_store_config_t *cfg) {
    if (((!abs) || (!cfg)))
        return -SGX_EINVAL;
    const uint32_t f = cfg->flags;
    if ((f & (SGX_STORE_RAW | SGX_STORE_COMPRESS)))
        return -SGX_ENOTSUP;
    const bool ro = (((f & SGX_STORE_READONLY) != 0));
    if ((ro && (f & (SGX_STORE_CREATE | SGX_STORE_WRITEBACK))))
        return -SGX_EINVAL;
    if ((((!pow2(cfg->block_size)) ||
          (cfg->block_size < SGX_STORE_BLOCK_MIN)) ||
         (cfg->block_size > SGX_STORE_BLOCK_MAX)))
        return -SGX_EINVAL;
    if (((!cfg->cache_blocks) || (cfg->cache_blocks > SGX_STORE_CACHE_MAX)))
        return -SGX_EINVAL;
    if (((f & SGX_STORE_CREATE) && (!cfg->block_count)))
        return -SGX_EINVAL;
    if ((cfg->block_count > (UINT32_MAX / cfg->block_size)))
        return -SGX_EINVAL; // ファイルの大きさは 4GB 未満
    if (((!ro) && (rb_path_drive(abs) == 'S')))
        return -SGX_EROFS; // S: は読むだけ（その場の書き換えは消去の単位と合わない）

    store_lock();
    usb_lock();
    int id = -1;
    for (unsigned i = 0; (i < SGX_STORE_MAX); (i++))
        if ((!stores[i])) {
            id = (int)i;
            break;
        }
    if ((id < 0)) {
        usb_unlock();
        store_unlock();
        return -SGX_ENOMEM;
    }

    const uint32_t need = ((cfg->block_count * cfg->block_size));
    rbfs_st_t st;
    rbfs_err_t e = rbfs_stat_ex(abs, (&st));
    if (((e == RBFS_ENOENT) && (f & SGX_STORE_CREATE))) {
        e = create_zero(abs, need);
        if ((!e))
            e = rbfs_stat_ex(abs, (&st));
    }
    if (e) {
        usb_unlock();
        store_unlock();
        return (-(int)e);
    }
    if (st.is_dir) {
        usb_unlock();
        store_unlock();
        return -SGX_EISDIR;
    }
    if (((!ro) && (st.attr & USBFAT_ATTR_RO))) {
        usb_unlock();
        store_unlock();
        return -SGX_EACCES;
    }
    const uint32_t count =
        ((cfg->block_count ? cfg->block_count : (st.size / cfg->block_size)));
    if (((!count) || (((uint64_t)count * cfg->block_size) > st.size))) {
        usb_unlock();
        store_unlock();
        return -SGX_EINVAL;
    } // 足りない（CREATE は作り直さない: 先に消す）

    store_t *s = pmem_alloc(sizeof *s, 8, VMEM_HEAP_HIGH, "sgx store");
    if ((!s)) {
        usb_unlock();
        store_unlock();
        return -SGX_ENOMEM;
    }
    memset(s, 0, sizeof *s);
    stores[id] = s;
    s->owner = owner;
    s->ro = ro;
    s->bs = cfg->block_size;
    s->count = count;
    s->ncache = cfg->cache_blocks;
    s->slot = pmem_alloc((sizeof(slot_t) * s->ncache), 8, VMEM_HEAP_HIGH,
                         "sgx store slots");
    s->cache =
        pmem_alloc((s->bs * s->ncache), 32, VMEM_PLANE, "sgx store cache");
    if (((!s->slot) || (!s->cache))) {
        free_store(id);
        usb_unlock();
        store_unlock();
        return -SGX_ENOMEM;
    }
    memset(s->slot, 0, (sizeof(slot_t) * s->ncache));
    e = rbfs_ra_open_psram(
        abs,
        (&s->ra)); // 受け場は PSRAM（SRAM は USB の受け場と面に残す。msc512 が SRAM で区切って写す）
    if (e) {
        free_store(id);
        usb_unlock();
        store_unlock();
        return (-(int)e);
    }
    s->st.block_size = s->bs;
    s->st.block_count = s->count;
    s->st.cache_blocks = s->ncache;
    usb_unlock();
    store_unlock();
    printf("[sgx] store %d: %s (%lu x %lu B, cache %lu)\n", id, abs,
           (unsigned long)count, (unsigned long)s->bs,
           (unsigned long)s->ncache);
    return id;
}

void *sgx_store_get(int id, uint32_t block) {
    store_lock();
    usb_lock();
    store_t *s = get_store(id);
    void *r = NULL;
    if ((!s))
        goto out;
    if (s->failed) {
        s->err = -SGX_EIO;
        goto out;
    }
    if ((block >= s->count)) {
        (void)fail(s, SGX_EINVAL);
        goto out;
    }
    int i = find_slot(s, block);
    if ((i >= 0))
        s->st.hits++;
    else {
        // 失敗したら、どこでかをログへ（2026-11-07: POV-Ray の 02 で 317 行目から行のチェックポイントが書けなくなった。最初の数回だけ）
        static unsigned shown;
        i = take_slot(s);
        if ((i < 0)) {
            if (((shown++) < 4u))
                printf("[sgx] store %d: get block %lu: no cache slot (%d)\n",
                       id, (unsigned long)block, i);
            goto out;
        }
        const int re = read_slot(s, (unsigned)i, block);
        if (re) {
            if (((shown++) < 4u))
                printf("[sgx] store %d: get block %lu: read failed (%d)\n", id,
                       (unsigned long)block, re);
            goto out;
        }
    }
    s->slot[i].pin++;
    s->slot[i].lru = (++s->tick);
    r = slot_c(s, (unsigned)i);
out:
    usb_unlock();
    store_unlock();
    return r;
}

// p を含むブロック（キャッシュを通る窓でも通らない窓でもよい）
static bool locate(const void *p, store_t **ps, unsigned *pi, int *pid) {
    const uintptr_t a = (uintptr_t)p;
    for (unsigned k = 0; (k < SGX_STORE_MAX); (k++)) {
        store_t *s = stores[k];
        if ((!s))
            continue;
        const uintptr_t nc = (uintptr_t)s->cache,
                        c = (uintptr_t)cached(s->cache),
                        n = (((uintptr_t)s->bs * s->ncache));
        uintptr_t off;
        if (((a >= c) && (a < (c + n))))
            off = ((a - c));
        else if (((a >= nc) && (a < (nc + n))))
            off = ((a - nc));
        else
            continue;
        *ps = s;
        *pi = (unsigned)(off / s->bs);
        *pid = (int)k;
        return true;
    }
    return false;
}

int sgx_store_release(const void *p, int dirty) {
    store_lock();
    usb_lock();
    store_t *s;
    unsigned i;
    int id;
    int r = 0;
    if (((((!p) || (!locate(p, (&s), (&i), (&id)))) || (!s->slot[i].valid)) ||
         (!s->slot[i].pin))) {
        r = -SGX_EINVAL;
        goto out;
    }
    s->slot[i].pin--;
    if (dirty) {
        if (s->ro)
            r = fail(s, SGX_EROFS);
        else
            s->slot[i].dirty = true;
    }
out:
    usb_unlock();
    store_unlock();
    return r;
}

int sgx_store_prefetch(int id, uint32_t block, uint32_t count) {
    store_lock();
    usb_lock();
    store_t *s = get_store(id);
    int r = 0;
    if ((!s)) {
        r = -SGX_EINVAL;
        goto out;
    }
    if (s->failed) {
        r = -SGX_EIO;
        goto out;
    }
    for (uint32_t k = 0; ((k < count) && ((block + k) < s->count)); (k++)) {
        if ((find_slot(s, (block + k)) >= 0)) {
            r++;
            continue;
        }
        const int i = take_slot(s);
        if ((i < 0)) {
            if ((!r))
                r = i;
            break;
        } // 取り出し中ばかりで場所が無い: 読めた分だけ
        const int e = read_slot(s, (unsigned)i, (block + k));
        if (e) {
            if ((!r))
                r = e;
            break;
        }
        s->slot[i].lru = (++s->tick);
        r++;
    }
out:
    usb_unlock();
    store_unlock();
    return r;
}

static int flush_locked(store_t *s) {
    if (s->ro)
        return 0;
    if (s->failed)
        return -SGX_EIO;
    for (unsigned i = 0; (i < s->ncache); (i++)) {
        const int e = write_slot(s, i);
        if (e)
            return e;
    }
    return 0;
}
int sgx_store_flush(int id) {
    store_lock();
    usb_lock();
    store_t *s = get_store(id);
    const int r = ((s ? flush_locked(s) : -SGX_EINVAL));
    usb_unlock();
    store_unlock();
    return r;
}

int sgx_store_close(int id) {
    store_lock();
    usb_lock();
    store_t *s = get_store(id);
    int r = 0;
    if ((!s)) {
        r = -SGX_EINVAL;
        goto out;
    }
    for (unsigned i = 0; (i < s->ncache); (i++))
        if ((s->slot[i].valid && s->slot[i].pin)) {
            r = fail(s, SGX_EBUSY);
            goto out;
        }
    r = flush_locked(s);
    free_store(
        id); // 書き戻せなくても閉じる（媒体が抜けたなど。誤りは戻り値で知らせる）
out:
    usb_unlock();
    store_unlock();
    return r;
}

int sgx_store_stats(int id, sgx_store_stats_t *out) {
    if ((!out))
        return -SGX_EINVAL;
    store_lock();
    usb_lock();
    const store_t *s = get_store(id);
    int r = -SGX_EINVAL;
    if (s) {
        *out = s->st;
        out->resident_blocks =
            ((out->pinned_blocks = ((out->dirty_blocks = 0))));
        for (unsigned i = 0; (i < s->ncache); (i++)) {
            if ((!s->slot[i].valid))
                continue;
            out->resident_blocks++;
            if (s->slot[i].pin)
                out->pinned_blocks++;
            if (s->slot[i].dirty)
                out->dirty_blocks++;
        }
        r = 0;
    }
    usb_unlock();
    store_unlock();
    return r;
}

int sgx_store_error(int id) {
    store_lock();
    usb_lock();
    const store_t *s = get_store(id);
    const int r = ((s ? s->err : -SGX_EINVAL));
    usb_unlock();
    store_unlock();
    return r;
}

// プログラムがふつうに終わった（入口が戻った）: そのプログラムのストアを書き戻して閉じる（プログラムのタスクから）
void sgx_store_close_owner(int owner) {
    store_lock();
    usb_lock();
    for (unsigned k = 0; (k < SGX_STORE_MAX); (k++)) {
        store_t *s = stores[k];
        if (((!s) || (s->owner != owner)))
            continue;
        for (unsigned i = 0; (i < s->ncache); (i++))
            s->slot[i].pin = 0; // 返し忘れも書き戻す
        const int e = flush_locked(s);
        if (e)
            printf("[sgx] store %u: write back failed (%d)\n", k, e);
        free_store((int)k);
    }
    usb_unlock();
    store_unlock();
}
// 後片づけ（止められたプログラム・セッションの終わり。アプリのタスクから）: 書き戻さずに捨てる
void sgx_store_drop_owner(int owner) {
    store_lock();
    usb_lock();
    for (unsigned k = 0; (k < SGX_STORE_MAX); (k++)) {
        store_t *s = stores[k];
        if (((!s) || ((owner >= 0) && (s->owner != owner))))
            continue;
        bool dirty = false;
        for (unsigned i = 0; (i < s->ncache); (i++))
            dirty |= ((s->slot[i].valid && s->slot[i].dirty));
        if (dirty)
            printf(
                "[sgx] store %u: dropped with unsaved blocks (the program was stopped)\n",
                k);
        free_store((int)k);
    }
    usb_unlock();
    store_unlock();
}
