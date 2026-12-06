// ホスト試験用の差し替え（光学ドライブの読み出しの口だけ）
#include <stdbool.h>
#include <stdint.h>
bool usbufi_cd_ready(void);
bool usbufi_cd_io(uint32_t lba, uint32_t n, uint8_t *buf, void (*done)(bool ok));
