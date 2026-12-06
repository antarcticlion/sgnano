/* SGCALC — file format selection and dispatch. */
#include "filefmt.h"
#include "csv.h"
#include "ods.h"

#include <ctype.h>
#include <string.h>

static bool ext_is(const char *path, const char *ext) {
    const char *dot = strrchr(path, '.');
    if ((!dot))
        return false;
    while (((*dot) && (*ext))) {
        const char a = (char)tolower((unsigned char)(*dot));
        const char b = (char)tolower((unsigned char)(*ext));
        if ((a != b))
            return false;
        dot++;
        ext++;
    }
    return ((((*dot) == 0) && ((*ext) == 0)));
}

ScFormat sc_format_for_path(const char *path) {
    if ((!path))
        return SC_FMT_UNKNOWN;
    if (((ext_is(path, ".csv") || ext_is(path, ".tsv")) ||
         ext_is(path, ".txt")))
        return SC_FMT_CSV;
    if (ext_is(path, ".ods"))
        return SC_FMT_ODS;
    if ((ext_is(path, ".fods") || ext_is(path, ".xml")))
        return SC_FMT_FODS;
    return SC_FMT_UNKNOWN;
}

const char *sc_format_ext(ScFormat f) {
    switch (f) {
    case SC_FMT_CSV:
        return ".csv";
    case SC_FMT_ODS:
        return ".ods";
    case SC_FMT_FODS:
        return ".fods";
    default:
        return "";
    }
}

int sc_import(ScSheet *s, ScFormat f, const uint8_t *data, size_t len) {
    switch (f) {
    case SC_FMT_CSV:
        return csv_load(s, (const char *)data, len);
    case SC_FMT_ODS:
    case SC_FMT_FODS:
        return ods_load(s, data, len);
    default:
        return SC_ERR_UNSUPPORTED;
    }
}

int sc_export(ScSheet *s, ScFormat f, Buf *out) {
    switch (f) {
    case SC_FMT_CSV:
        return csv_save(s, out);
    case SC_FMT_ODS:
        return ods_save(s, out, false);
    case SC_FMT_FODS:
        return ods_save(s, out, true);
    default:
        return SC_ERR_UNSUPPORTED;
    }
}
