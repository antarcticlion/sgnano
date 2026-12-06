#pragma once
#include <stdbool.h>
static inline bool vga_fb_visible(void) { return false; }
static inline void vga_set_fb_visible(bool v) { (void)v; }
