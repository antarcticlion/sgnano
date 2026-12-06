// IME（sgnanoime）の置き場（2026-11-15）。IME は小さな塊を数多く取る（ふだん 81 個・約 265KB、変換の途中はもっと）。
// 1 つずつ app_alloc_psram で取ると、アプリの作業領域の数の上限（APPMEM_MAX 96）を使い切り、文節の候補を作る途中で
// 「cannot allocate sgnanoime」になって候補が 1 個しか出なかった。そこで、大きな塊（IMEH_CHUNK）を必要なだけ取り、その中で配る。
// 塊は空になったら返す。IMEH_CHUNK より大きい頼みは、そのまま下回りから取る。
// 下回り（塊を取る・返す）は呼び手が渡す（実機は PSRAM のキャッシュの窓、ホストの試しは calloc）。
#ifndef IMEHEAP_H
#define IMEHEAP_H

#include <stddef.h>
#include <stdint.h>

#define IMEH_CHUNK (256u * 1024u)
#define IMEH_CHUNKS 12u // 3MB まで（ふだんは 2 個ほど）
#define IMEH_BIG 8u     // 塊より大きい頼みを同時に持てる数

typedef struct {
    void *(*get)(size_t n); // n バイトを取る（8 の倍数の頭）。取れなければ NULL
    void (*put)(void *p, size_t n); // 返す
} imeh_backend_t;

void imeh_init(const imeh_backend_t *b);
void *imeh_alloc(size_t n);
void imeh_free(void *p);
size_t imeh_chunks(void); // いま持っている塊の数（試し・ログ用）
size_t imeh_used(void);   // 配っているバイト数（頭を含む）

#endif
