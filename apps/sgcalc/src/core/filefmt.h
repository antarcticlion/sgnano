/* SGCALC — file format selection and import/export dispatch. */
#ifndef SGCALC_FILEFMT_H
#define SGCALC_FILEFMT_H

#include "buf.h"
#include "sheet.h"

typedef enum {
    SC_FMT_UNKNOWN = 0,
    SC_FMT_CSV,
    SC_FMT_ODS,
    SC_FMT_FODS,
} ScFormat;

ScFormat sc_format_for_path(const char *path);
const char *sc_format_ext(ScFormat f); /* ".csv", ".ods", ".fods" */
int sc_import(ScSheet *s, ScFormat f, const uint8_t *data, size_t len);
int sc_export(ScSheet *s, ScFormat f, Buf *out);

#endif
