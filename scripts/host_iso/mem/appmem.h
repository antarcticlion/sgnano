// ホスト試験用の差し替え
#include <stddef.h>
#include <stdbool.h>
void *app_alloc(size_t bytes, size_t align, const char *name);
bool app_free(void *p);
void *app_alloc_psram(size_t bytes, size_t align, const char *name);   // 2026-11-28: isofs の受け場は SRAM が無ければ PSRAM
bool app_free_psram(void *p);
