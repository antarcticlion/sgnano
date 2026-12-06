// ホスト試験の代わり（2026-10-16）: Ruby の端末（src/ruby/rbterm.c）が使うテキスト面・PSRAM・アプリ時間の口。
// 字の幅は CJK などを 2 桁、ほかを 1 桁とみなす（実機はフォント ROM の半角の印で決める）
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stddef.h>
#include "video/text.h"
#include "mem/vmem.h"

unsigned text_cell_width(uint32_t cp) {
    if (cp >= 0xFF61 && cp <= 0xFF9F) return 1;         // 半角カナ
    return cp >= 0x1100 ? 2u : 1u;
}
void text_put_raw(unsigned col, unsigned row, uint16_t code, uint32_t attr) { (void)col; (void)row; (void)code; (void)attr; }
bool text_get_raw(unsigned col, unsigned row, uint16_t *code, uint32_t *attr) { (void)col; (void)row; (void)code; (void)attr; return false; }
uint32_t video_app_us_left(void) { return 100000u; }
// pmem_alloc / pmem_free は scripts/host_ruby/rbfs_host.c にある
