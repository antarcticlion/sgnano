/* SGCALC — CSV import/export. */
#ifndef SGCALC_CSV_H
#define SGCALC_CSV_H

#include "buf.h"
#include "sheet.h"

/* Export the used area.  Formula cells are written as =FORMULA (quoted when
 * needed), so the file round-trips through SGCALC.  Text that starts with '='
 * is prefixed with an apostrophe. */
int csv_save(ScSheet *s, Buf *out);

/* Load comma/semicolon/tab separated text into s.  The sheet is cleared first. */
int csv_load(ScSheet *s, const char *data, size_t len);

#endif
