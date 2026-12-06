// ホスト試験用の video/vga.h の差し替え。lowres.c が要るものだけを移植可能な形で定義する。
#ifndef HOST_VGA_H
#define HOST_VGA_H
#include <stdint.h>
#include <stdbool.h>

typedef enum { VGA_MODE_RGB555 = 0, VGA_MODE_CLUT8, VGA_MODE_CLUT4, VGA_MODE_NONE } vga_mode_t;

// ラスタオペレーションリスト（実機の src/video/vga.h と同じ形。2026-10-28）
#define VGA_V_ACTIVE         480u
#define VGA_RASTER_BACKDROP  0x01u
#define VGA_RASTER_LR0       0x02u
#define VGA_RASTER_LR1       0x04u
typedef struct {
    uint16_t backdrop;
    int16_t  sx[2];
    int16_t  sy[2];
    uint8_t  clut[2];
    uint8_t  flags;
} vga_raster_t;
extern vga_raster_t *volatile vga_raster;          // 2026-11-13: ファームと同じく使うときに取る表（試しは静的な表を指す）
static inline bool vga_raster_ensure(void) { return vga_raster != 0; }
// BG2・BG3 のラスタ（2026-11-29、実機の src/video/vga.h と同じ形）
#define VGA_RASTER_LR2       0x01u
#define VGA_RASTER_LR3       0x02u
typedef struct {
    int16_t  sx[2];
    int16_t  sy[2];
    uint8_t  clut[2];
    uint8_t  flags;
    uint8_t  pad;
} vga_raster_ext_t;
extern vga_raster_ext_t *volatile vga_raster_ext;
static inline bool vga_raster_ext_ensure(void) { return vga_raster != 0 && vga_raster_ext != 0; }
static inline const vga_raster_t *vga_raster_at(unsigned y) {
    vga_raster_t *t = vga_raster;
    return (t && y < VGA_V_ACTIVE) ? &t[y] : 0;
}

// 実機の src/video/vga.h と同じ（2026-10-03 の基板: R と B を入れ替えた RGB555）
static inline uint16_t rgb555_to_native(uint16_t c) {
    return (uint16_t)(((c >> 10) & 31u) | (c & (31u << 5)) | ((c & 31u) << 10));
}
#define RGB(r, g, b) \
    ((uint16_t)(((r) & 31u) | (((g) & 31u) << 5) | (((b) & 31u) << 10)))
#endif
