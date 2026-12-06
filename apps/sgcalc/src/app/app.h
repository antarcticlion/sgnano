/* SGCALC — application state shared by the UI modules. */
#ifndef SGCALC_APP_H
#define SGCALC_APP_H

#include "filefmt.h"
#include "screen.h"
#include "sheet.h"
#include "sgx_api.h"

#include <stdbool.h>
#include <stddef.h>

#define APP_MAX_VISIBLE_ROWS                                                   \
    23 /* data rows that fit when all are one text row */
#define APP_ROW0 4
#define APP_GUTTER 5
#define APP_FKEY_ROW1 27  /* first function-key line (filer layout) */
#define APP_FKEY_ROW2 28  /* second function-key line */
#define APP_STATUS_ROW 29 /* status line */

typedef enum { GRAPH_LINE = 0, GRAPH_BAR, GRAPH_PIE, GRAPH_MIXED } GraphKind;

typedef struct App {
    const sgx_api_t *api;
    ScSheet sheet;
    int row, col;
    int anchor_row, anchor_col;
    int top_row, left_col;
    int vc[16], vx[16], vw[16], nvc;
    int vr[APP_MAX_VISIBLE_ROWS], vy[APP_MAX_VISIBLE_ROWS],
        vh[APP_MAX_VISIBLE_ROWS], nvr;
    char path[256];
    ScFormat format;
    bool dirty;
    char status[192];
    bool editing;
    char edit[SC_MAX_FORMULA + 1];
    int edit_len, edit_pos, edit_scroll;
    ScClipboard clip;
    bool clip_valid;
    GraphKind last_graph;
    int gr0, gc0, gr1, gc1;
    bool graph_valid;
    bool quit;
} App;

extern App app;

/* Drawing helpers (app.c). */
void app_draw_all(void);
void app_layout(void);
void app_ensure_visible(void);
void app_status(const char *fmt, ...);
const char *app_tr(const char *s);
void app_alert(const char *title, const char *fmt, ...);
bool app_confirm(const char *title, const char *fmt, ...);
int app_confirm3(const char *title, const char *fmt, ...);
bool app_prompt(const char *title, const char *label, char *buf, size_t n);
int app_save_file(const char *path, ScFormat fmt, bool set_current);

/* File helpers (files.c). */
bool app_save_as(void);
bool app_save_current(void);
bool app_load_path(const char *path);
bool app_open_dialog(void);
bool app_save_dialog(bool set_current, ScFormat default_fmt);
bool app_export_dialog(ScFormat fmt);
bool app_ask_save_changes(void);
void app_new_sheet(void);

#endif
