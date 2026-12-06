/* SGCALC — running macros (2026-11-15).  appmacro.c */
#ifndef SGCALC_APPMACRO_H
#define SGCALC_APPMACRO_H

#include <stdbool.h>

extern char macro_last_error[512];
bool macro_available(void);
void macro_run_current(void); /* the block at / above the cursor */
void macro_run_selection(
    int r0, int c0, int r1,
    int c1); /* the selected range; its top-left cell is the header */
void macro_run_all(
    void); /* every block, top-left to bottom-right (asks first) */

#endif
