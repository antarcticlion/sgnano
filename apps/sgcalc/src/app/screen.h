/* SGCALC — 80x30 text-plane composer. */
#ifndef SGCALC_SCREEN_H
#define SGCALC_SCREEN_H

#include "sgx_api.h"
#include <stdint.h>

#define SCR_W 80
#define SCR_H 30

void scr_init(const sgx_api_t *api);
void scr_begin(uint32_t attr);
void scr_clear(uint32_t attr);
void scr_fill(int x, int y, int w, uint32_t cp, uint32_t attr);
void scr_put(int x, int y, uint32_t cp, uint32_t attr);
int scr_puts(int x, int y, const char *s, uint32_t attr);
int scr_puts_limited(int x, int y, const char *s, int max_w, uint32_t attr);
int scr_puts_raw(int x, int y, const char *s,
                 uint32_t attr); /* already translated / data */
int scr_puts_raw_limited(int x, int y, const char *s, int max_w, uint32_t attr);
void scr_flush(void);
void scr_invalidate(void);
/* Draw this cell first in the next scr_flush (the cursor / active menu item).
 * The rest of the batch is written afterwards, so the old cell is cleared
 * after the new one is visible (flicker, 2026-12-01). -1 = none. */
void scr_set_priority(int x, int y);

/* UTF-8 and display width (1 cell for half width, 2 for full width). */
int scr_utf8_next(const char **sp, uint32_t *cp);
int scr_char_width(uint32_t cp);

#endif
