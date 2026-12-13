// IME の置き場（2026-11-15）。仕組みは imeheap.h。
// 塊の中は「頭（8 バイト: 大きさと使っているか）+ 中身」の並び。取るときは塊ごとに頭から見て、最初に入る空きを使う
// （残りが 16 バイト以上なら分ける）。返すときは、その塊の中の続いた空きをまとめる。塊が全部空いたら下回りへ返す。
// 塊は PSRAM のキャッシュの窓に置くので、頭を順にたどっても遅くない。
#include "filer/imeheap.h"

#include <string.h>

typedef struct {
    uint32_t size, used;
} hdr_t; // size は頭を含む（8 の倍数）

static imeh_backend_t B;
static uint8_t *chunk[IMEH_CHUNKS];
// 塊ごとの、いちばん前の空きの位置（それより前は全部使っている）。頭から
// たどると、小さい区画が数千あるとき（ユーザー辞書）に 1 回の確保が遅い
static uint32_t first_free[IMEH_CHUNKS];
static struct {
    void *p;
    size_t n;
} big[IMEH_BIG];
static size_t used_bytes;

void imeh_init(const imeh_backend_t *b) {
    B = (*b);
}
size_t imeh_used(void) {
    return used_bytes;
}
size_t imeh_chunks(void) {
    size_t n = 0;
    for (unsigned i = 0; (i < IMEH_CHUNKS); (i++))
        n += ((chunk[i] != NULL));
    return n;
}

static void *take_from(unsigned i, uint32_t need) {
    uint8_t *c = chunk[i];
    for (uint32_t off = first_free[i]; (off < IMEH_CHUNK);) {
        hdr_t *h = (hdr_t *)(c + off);
        if (((!h->used) && (h->size >= need))) {
            if (((h->size - need) >= 16u)) { // 残りを空きとして分ける
                hdr_t *r = (hdr_t *)((c + off) + need);
                r->size = ((h->size - need));
                r->used = 0;
                h->size = need;
            }
            h->used = 1;
            used_bytes += h->size;
            if ((off == first_free[i]))
                first_free[i] = ((off + h->size));
            return ((h + 1));
        }
        off += h->size;
    }
    return NULL;
}

void *imeh_alloc(size_t n) {
    if ((!n))
        n = 1;
    const size_t need = ((((n + 7u) & (~(size_t)7u)) + sizeof(hdr_t)));
    if ((need > IMEH_CHUNK)) { // 大きな頼み: そのまま下回りから
        for (unsigned i = 0; (i < IMEH_BIG); (i++)) {
            if (big[i].p)
                continue;
            void *p = B.get(n);
            if ((!p))
                return NULL;
            big[i].p = p;
            big[i].n = n;
            used_bytes += n;
            return p;
        }
        return NULL;
    }
    for (unsigned i = 0; (i < IMEH_CHUNKS); (i++)) {
        if ((!chunk[i]))
            continue;
        void *p = take_from(i, (uint32_t)need);
        if (p)
            return p;
    }
    for (unsigned i = 0; (i < IMEH_CHUNKS); (i++)) { // 入らない: 塊を足す
        if (chunk[i])
            continue;
        uint8_t *c = B.get(IMEH_CHUNK);
        if ((!c))
            return NULL;
        hdr_t *h = (hdr_t *)c;
        h->size = IMEH_CHUNK;
        h->used = 0;
        chunk[i] = c;
        first_free[i] = 0;
        return take_from(i, (uint32_t)need);
    }
    return NULL;
}

void imeh_free(void *p) {
    if ((!p))
        return;
    for (unsigned i = 0; (i < IMEH_BIG); (i++)) {
        if ((big[i].p != p))
            continue;
        used_bytes -= big[i].n;
        B.put(p, big[i].n);
        big[i].p = NULL;
        big[i].n = 0;
        return;
    }
    for (unsigned i = 0; (i < IMEH_CHUNKS); (i++)) {
        uint8_t *c = chunk[i];
        if ((((!c) || ((uint8_t *)p < c)) ||
             ((uint8_t *)p >= (c + IMEH_CHUNK))))
            continue;
        hdr_t *h = (((hdr_t *)p - 1));
        if ((!h->used))
            return; // 二重に返した: 何もしない
        h->used = 0;
        used_bytes -= h->size;
        const uint32_t at = (uint32_t)((uint8_t *)h - c);
        if ((at < first_free[i]))
            first_free[i] = at;
        // 続いた空きをまとめる（いちばん前の空きから 1 回たどる）
        for (uint32_t off = first_free[i]; (off < IMEH_CHUNK);) {
            hdr_t *a = (hdr_t *)(c + off);
            if ((!a->used)) {
                while (((off + a->size) < IMEH_CHUNK)) {
                    const hdr_t *b = (const hdr_t *)((c + off) + a->size);
                    if (b->used)
                        break;
                    a->size += b->size;
                }
            }
            off += a->size;
        }
        const hdr_t *first = (const hdr_t *)c;
        if (((!first->used) && (first->size == IMEH_CHUNK))) {
            B.put(c, IMEH_CHUNK);
            chunk[i] = NULL;
        } // 全部空いた: 返す
        return;
    }
}
