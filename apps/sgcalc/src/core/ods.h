/* SGCALC — LibreOffice Calc import/export (.ods and flat .fods). */
#ifndef SGCALC_ODS_H
#define SGCALC_ODS_H

#include "buf.h"
#include "sheet.h"

/* flat=false writes a ZIP .ods; flat=true writes flat XML .fods. */
int ods_save(ScSheet *s, Buf *out, bool flat);
/* Detects ZIP (.ods) or flat XML (.fods) automatically. */
int ods_load(ScSheet *s, const uint8_t *data, size_t len);

#endif
