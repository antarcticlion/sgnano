/* SGCALC — file browser, import and export. */
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_ENTRIES 512
#define BROWSER_ROWS 24

typedef struct {
    char name[128];
    bool dir;
    uint32_t size;
} FEnt;

typedef struct {
    FEnt *v;
    int n, cap;
} FList;

static uint32_t ATTR_BASE(void) {
    return ((SGX_T_FG(15) | SGX_T_BG(0)));
}
static uint32_t ATTR_MENU(void) {
    return ((SGX_T_FG(0) | SGX_T_BG(13)));
}
static uint32_t ATTR_HEAD(void) {
    return ((SGX_T_FG(0) | SGX_T_BG(13)));
}
static uint32_t ATTR_SEL(void) {
    return ((SGX_T_FG(0) | SGX_T_BG(15)));
}
static uint32_t ATTR_DIM(void) {
    return ((SGX_T_FG(7) | SGX_T_BG(0)));
}
static uint32_t ATTR_ACCENT(void) {
    return ((SGX_T_FG(14) | SGX_T_BG(0)));
}
static uint32_t ATTR_STATUS(void) {
    return ((SGX_T_FG(0) | SGX_T_BG(11)));
}

static void norm_slash(char *s) {
    for (char *p = s; (*p); (p++))
        if (((*p) == '\\'))
            *p = '/';
}

static bool path_root(const char *p) {
    return ((((p && p[0]) && (p[1] == ':')) &&
             ((p[2] == 0) || ((p[2] == '/') && (p[3] == 0)))));
}

static void path_parent(const char *dir, char *out, size_t n) {
    snprintf(out, n, "%s", ((dir && (*dir)) ? dir : "S:/"));
    size_t l = strlen(out);
    while (((l > 0) && (out[(l - 1)] == '/')))
        out[(--l)] = 0;
    if (((l == 2) && (out[1] == ':'))) {
        if ((n > 3)) {
            out[2] = '/';
            out[3] = 0;
        }
        return;
    }
    char *slash = strrchr(out, '/');
    if ((!slash))
        return;
    if (((slash == (out + 2)) && (out[1] == ':'))) {
        if ((n > 3)) {
            out[2] = '/';
            out[3] = 0;
        }
        return;
    }
    if ((slash == out)) {
        if ((n > 1)) {
            out[0] = '/';
            out[1] = 0;
        }
        return;
    }
    *slash = 0;
}

static void path_join(const char *dir, const char *name, char *out, size_t n) {
    if (((!name) || (!(*name)))) {
        snprintf(out, n, "%s", (dir ? dir : "S:/"));
        return;
    }
    if (((name[0] == '/') || (name[0] && (name[1] == ':')))) {
        snprintf(out, n, "%s", name);
        norm_slash(out);
        return;
    }
    if (((!dir) || (!(*dir)))) {
        snprintf(out, n, "%s", name);
        norm_slash(out);
        return;
    }
    const size_t l = strlen(dir);
    if ((l && (dir[(l - 1)] == '/')))
        snprintf(out, n, "%s%s", dir, name);
    else
        snprintf(out, n, "%s/%s", dir, name);
    norm_slash(out);
}

static void path_split(const char *path, char *dir, size_t dn, char *base,
                       size_t bn) {
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s", ((path && (*path)) ? path : ""));
    norm_slash(tmp);
    char *slash = strrchr(tmp, '/');
    if ((!slash)) {
        snprintf(dir, dn, "%s", app.api->program_dir());
        snprintf(base, bn, "%.*s", (int)(bn ? (bn - 1) : 0), tmp);
        return;
    }
    if (((slash == (tmp + 2)) && (tmp[1] == ':'))) {
        snprintf(dir, dn, "%.*s/", 3, tmp);
    } else {
        *slash = 0;
        snprintf(dir, dn, "%s", tmp);
    }
    snprintf(base, bn, "%.*s", (int)(bn ? (bn - 1) : 0), (slash + 1));
}

static const char *base_name(const char *path) {
    const char *slash = strrchr((path ? path : ""), '/');
    return ((slash ? (slash + 1) : (path ? path : "")));
}

static bool has_ext(const char *path) {
    const char *base = base_name(path);
    const char *dot = strrchr(base, '.');
    return ((dot && (dot != base)));
}

static void ensure_ext(char *path, size_t n, ScFormat fmt) {
    if (((!has_ext(path)) && (fmt != SC_FMT_UNKNOWN))) {
        const size_t l = strlen(path);
        snprintf((path + l), ((n > l) ? (n - l) : 0), "%s", sc_format_ext(fmt));
    }
}

static void list_cb(const sgx_dirent_t *e, void *user) {
    FList *l = (FList *)user;
    if (((!e) || (l->n >= l->cap)))
        return;
    if ((e->attr & (SGX_ATTR_HID | SGX_ATTR_SYS)))
        return;
    const size_t nl = (((e->name_len < (sizeof l->v[l->n].name - 1u))
                            ? e->name_len
                            : (sizeof l->v[l->n].name - 1u)));
    memcpy(l->v[l->n].name, e->name, nl);
    l->v[l->n].name[nl] = 0;
    l->v[l->n].dir = e->is_dir;
    l->v[l->n].size = e->size;
    if (((!e->is_dir) &&
         (sc_format_for_path(l->v[l->n].name) == SC_FMT_UNKNOWN)))
        return;
    l->n++;
}

static int cmp_ent(const void *aa, const void *bb) {
    const FEnt *a = (const FEnt *)aa, *b = (const FEnt *)bb;
    if ((a->dir != b->dir))
        return ((a->dir ? -1 : 1));
    return strcasecmp(a->name, b->name);
}

static int reload(const char *cwd, FList *l, int *sel, int *top) {
    l->n = 0;
    if (((!path_root(cwd)) && (l->cap > l->n))) {
        snprintf(l->v[l->n].name, sizeof l->v[l->n].name, "..");
        l->v[l->n].dir = true;
        l->v[l->n].size = 0;
        l->n++;
    }
    const int before = l->n;
    const int e = app.api->list(cwd, list_cb, l);
    if ((e != SGX_OK)) {
        app_alert("Folder", "Cannot read %s\n%s", cwd, app.api->strerror(e));
        l->n = before;
    } else {
        qsort((l->v + before), (size_t)(l->n - before), sizeof l->v[0],
              cmp_ent);
    }
    *sel = 0;
    *top = 0;
    return e;
}

static void draw_browser(bool save, const char *cwd, const char *name,
                         const FList *l, int sel, int top, ScFormat fmt) {
    scr_begin(ATTR_BASE());
    scr_fill(0, 0, SCR_W, ' ', ATTR_MENU());
    scr_puts(2, 0, (save ? "SAVE AS" : "OPEN FILE"), ATTR_MENU());
    scr_puts((SCR_W - 30), 0, (save ? "LibreOffice / CSV" : "ODS  FODS  CSV"),
             ATTR_MENU());

    char b[256];
    snprintf(b, sizeof b, app_tr("Folder: %s"), cwd);
    scr_fill(0, 1, SCR_W, ' ', ATTR_BASE());
    scr_puts_raw(1, 1, b, ATTR_ACCENT());

    scr_fill(0, 2, SCR_W, ' ', ATTR_BASE());
    scr_puts(1, 2, "Name:", ATTR_DIM());
    scr_fill(7, 2, 70, ' ', ATTR_SEL());
    scr_puts_raw_limited(8, 2, name, 68, ATTR_SEL());
    if (name[0]) {
        char tmp[72];
        snprintf(tmp, sizeof tmp, "%s", name);
        const int pos = ((8 + (int)strlen(tmp)));
        if ((pos < SCR_W))
            scr_put(pos, 2, ' ', ATTR_SEL());
    } else {
        scr_puts(8, 2, "(type a name, or choose below)", ATTR_DIM());
    }
    scr_fill(0, 3, SCR_W, ' ', ATTR_HEAD());
    scr_puts(2, 3, "Name", ATTR_HEAD());
    scr_puts(64, 3, "Size", ATTR_HEAD());

    for (int i = 0; (i < BROWSER_ROWS); (i++)) {
        const int idx = ((top + i));
        const int y = ((4 + i));
        if ((idx >= l->n)) {
            scr_fill(0, y, SCR_W, ' ', ATTR_BASE());
            continue;
        }
        const uint32_t at = (((idx == sel) ? ATTR_SEL() : ATTR_BASE()));
        scr_fill(0, y, SCR_W, ' ', at);
        const FEnt *e = (&l->v[idx]);
        char nb[180];
        if ((!strcmp(e->name, "..")))
            snprintf(nb, sizeof nb, "[..]");
        else if (e->dir)
            snprintf(nb, sizeof nb, "[DIR] %s", e->name);
        else
            snprintf(nb, sizeof nb, "      %s", e->name);
        scr_puts_raw_limited(2, y, nb, 60, at);
        if ((!e->dir)) {
            char sz[24];
            if ((e->size >= (1024u * 1024u)))
                snprintf(sz, sizeof sz, "%lu.%luM",
                         (unsigned long)(e->size / (1024u * 1024u)),
                         (unsigned long)((((e->size / 1024u) % 1024u) * 10u) /
                                         1024u));
            else if ((e->size >= 1024u))
                snprintf(sz, sizeof sz, "%luK",
                         (unsigned long)(e->size / 1024u));
            else
                snprintf(sz, sizeof sz, "%luB", (unsigned long)e->size);
            scr_puts_raw(65, y, sz, at);
        }
    }
    scr_fill(0, 29, SCR_W, ' ', ATTR_STATUS());
    if (save)
        scr_puts(
            1, 29,
            "Enter=save  Left=up  Right/Enter on [DIR]=open  Tab=drive  Esc=cancel",
            ATTR_STATUS());
    else
        scr_puts(
            1, 29,
            "Enter=open  Left=up  Right/Enter on [DIR]=open  Tab=drive  Esc=cancel",
            ATTR_STATUS());
    scr_puts_raw(
        ((SCR_W - (int)strlen(sc_format_ext((fmt ? fmt : SC_FMT_ODS)))) - 1),
        29, sc_format_ext((fmt ? fmt : SC_FMT_ODS)), ATTR_STATUS());
    scr_flush();
}

static bool is_dir_path(const char *path) {
    sgx_stat_t st;
    if ((app.api->stat(path, (&st)) != SGX_OK))
        return false;
    return st.is_dir;
}

bool app_save_dialog(bool set_current, ScFormat default_fmt) {
    if ((default_fmt == SC_FMT_UNKNOWN))
        default_fmt = SC_FMT_ODS;
    char cwd[256], name[128], start_base[128];
    if (app.path[0]) {
        path_split(app.path, cwd, sizeof cwd, start_base, sizeof start_base);
        if (set_current) {
            snprintf(name, sizeof name, "%s", start_base);
        } else {
            char *dot = strrchr(start_base, '.');
            if (dot)
                *dot = 0;
            snprintf(name, sizeof name, "%s%s", start_base,
                     sc_format_ext(default_fmt));
        }
    } else {
        snprintf(cwd, sizeof cwd, "%s", app.api->program_dir());
        snprintf(name, sizeof name, "BOOK1%s", sc_format_ext(default_fmt));
    }
    FList l;
    l.cap = MAX_ENTRIES;
    l.v = (FEnt *)calloc((size_t)l.cap, sizeof *l.v);
    if ((!l.v)) {
        app_alert("Memory", "Not enough memory.");
        return false;
    }
    int sel = 0, top = 0;
    bool fresh = true;
    reload(cwd, (&l), (&sel), (&top));

    sgx_drive_t dr[26];
    const unsigned ndr = app.api->drives(dr, 26);

    bool done = false, ok = false;
    char out[256] = {0};
    ScFormat outfmt = default_fmt;
    while ((!done)) {
        draw_browser(true, cwd, name, (&l), sel, top, default_fmt);
        int k = app.api->key(true);
        if ((k < 0))
            continue;
        if (app.api->stop_requested())
            break;
        k &= 0xffff;
        if ((k == SGX_KEY_ESC))
            break;
        if ((k == SGX_KEY_UP)) {
            if ((sel > 0))
                sel--;
            if ((sel < top))
                top = sel;
            continue;
        }
        if ((k == SGX_KEY_DOWN)) {
            if (((sel + 1) < l.n))
                sel++;
            if ((sel >= (top + BROWSER_ROWS)))
                top = (((sel - BROWSER_ROWS) + 1));
            continue;
        }
        if ((k == SGX_KEY_PGUP)) {
            sel -= 10;
            if ((sel < 0))
                sel = 0;
            if ((sel < top))
                top = sel;
            continue;
        }
        if ((k == SGX_KEY_PGDN)) {
            sel += 10;
            if ((sel >= l.n))
                sel = ((l.n ? (l.n - 1) : 0));
            if ((sel >= (top + BROWSER_ROWS)))
                top = (((sel - BROWSER_ROWS) + 1));
            continue;
        }
        if ((k == SGX_KEY_LEFT)) {
            if ((!path_root(cwd))) {
                char parent[256];
                path_parent(cwd, parent, sizeof parent);
                snprintf(cwd, sizeof cwd, "%s", parent);
                reload(cwd, (&l), (&sel), (&top));
            }
            continue;
        }
        if ((k == SGX_KEY_TAB)) {
            if (ndr) {
                char cur = cwd[0];
                int idx = -1;
                for (unsigned i = 0; (i < ndr); (i++))
                    if ((dr[i].letter == cur))
                        idx = (int)i;
                idx = (((idx + 1) % (int)ndr));
                snprintf(cwd, sizeof cwd, "%c:/", dr[idx].letter);
                name[0] = 0;
                fresh = true;
                reload(cwd, (&l), (&sel), (&top));
            }
            continue;
        }
        if ((k == 0x15)) {
            name[0] = 0;
            fresh = false;
            continue;
        } /* Ctrl-U */
        if ((k == SGX_KEY_BS)) {
            size_t z = strlen(name);
            if (z)
                name[(z - 1)] = 0;
            fresh = false;
            continue;
        }
        if ((k == SGX_KEY_ENTER)) {
            if (name[0]) {
                char p[256];
                if (((name[0] == '/') || (name[1] == ':')))
                    path_join("", name, p, sizeof p);
                else
                    path_join(cwd, name, p, sizeof p);
                if (is_dir_path(p)) {
                    snprintf(cwd, sizeof cwd, "%s", p);
                    name[0] = 0;
                    fresh = true;
                    reload(cwd, (&l), (&sel), (&top));
                    continue;
                }
                ensure_ext(p, sizeof p, default_fmt);
                ScFormat f = sc_format_for_path(p);
                if ((f == SC_FMT_UNKNOWN)) {
                    app_alert(
                        "Save",
                        "Unsupported extension.\nUse .csv, .ods or .fods.");
                    continue;
                }
                sgx_stat_t st;
                if (((app.api->stat(p, (&st)) == SGX_OK) && (!st.is_dir))) {
                    if ((!app_confirm("Overwrite",
                                      "%s already exists.\nOverwrite it?",
                                      base_name(p))))
                        continue;
                }
                if ((!app.api->writable(p))) {
                    if ((!app_confirm(
                            "Save", "%s may not be writable.\nTry anyway?", p)))
                        continue;
                }
                snprintf(out, sizeof out, "%s", p);
                outfmt = f;
                ok = true;
                done = true;
                continue;
            }
            if (((sel >= 0) && (sel < l.n))) {
                const FEnt *e = (&l.v[sel]);
                if (e->dir) {
                    char p[256];
                    if ((!strcmp(e->name, "..")))
                        path_parent(cwd, p, sizeof p);
                    else
                        path_join(cwd, e->name, p, sizeof p);
                    snprintf(cwd, sizeof cwd, "%s", p);
                    name[0] = 0;
                    fresh = true;
                    reload(cwd, (&l), (&sel), (&top));
                    continue;
                }
                snprintf(name, sizeof name, "%s", e->name);
                fresh = true;
            }
            continue;
        }
        if (((k >= 0x20) && (k < 0x7f))) {
            if (fresh) {
                name[0] = 0;
                fresh = false;
            }
            size_t z = strlen(name);
            if (((z + 1u) < sizeof name)) {
                name[(z++)] = (char)k;
                name[z] = 0;
            }
            continue;
        }
        if ((k == SGX_KEY_RIGHT)) {
            if ((((sel >= 0) && (sel < l.n)) && l.v[sel].dir)) {
                char p[256];
                if ((!strcmp(l.v[sel].name, "..")))
                    path_parent(cwd, p, sizeof p);
                else
                    path_join(cwd, l.v[sel].name, p, sizeof p);
                snprintf(cwd, sizeof cwd, "%s", p);
                name[0] = 0;
                fresh = true;
                reload(cwd, (&l), (&sel), (&top));
            }
            continue;
        }
    }
    free(l.v);
    if ((!ok))
        return false;
    return ((app_save_file(out, outfmt, set_current) == SC_OK));
}

bool app_export_dialog(ScFormat fmt) {
    return app_save_dialog(false, fmt);
}

bool app_save_as(void) {
    return app_save_dialog(true, (app.path[0] ? app.format : SC_FMT_ODS));
}

bool app_save_current(void) {
    if ((!app.path[0]))
        return app_save_as();
    const ScFormat f = sc_format_for_path(app.path);
    if ((f == SC_FMT_UNKNOWN)) {
        app_alert("Save", "Unknown file type for %s", app.path);
        return false;
    }
    if ((app_save_file(app.path, f, true) != SC_OK))
        return false;
    return true;
}

bool app_open_dialog(void) {
    char cwd[256], name[128];
    if (app.path[0]) {
        char b[80];
        path_split(app.path, cwd, sizeof cwd, b, sizeof b);
    } else {
        snprintf(cwd, sizeof cwd, "%s", app.api->program_dir());
    }
    name[0] = 0;
    FList l;
    l.cap = MAX_ENTRIES;
    l.v = (FEnt *)calloc((size_t)l.cap, sizeof *l.v);
    if ((!l.v)) {
        app_alert("Memory", "Not enough memory.");
        return false;
    }
    int sel = 0, top = 0;
    bool fresh = true;
    reload(cwd, (&l), (&sel), (&top));
    sgx_drive_t dr[26];
    const unsigned ndr = app.api->drives(dr, 26);
    bool ok = false;
    char out[256] = {0};
    while ((!ok)) {
        draw_browser(false, cwd, name, (&l), sel, top, SC_FMT_ODS);
        int k = app.api->key(true);
        if ((k < 0))
            continue;
        if (app.api->stop_requested())
            break;
        k &= 0xffff;
        if ((k == SGX_KEY_ESC))
            break;
        if ((k == SGX_KEY_UP)) {
            if ((sel > 0))
                sel--;
            if ((sel < top))
                top = sel;
            continue;
        }
        if ((k == SGX_KEY_DOWN)) {
            if (((sel + 1) < l.n))
                sel++;
            if ((sel >= (top + BROWSER_ROWS)))
                top = (((sel - BROWSER_ROWS) + 1));
            continue;
        }
        if ((k == SGX_KEY_PGUP)) {
            sel -= 10;
            if ((sel < 0))
                sel = 0;
            if ((sel < top))
                top = sel;
            continue;
        }
        if ((k == SGX_KEY_PGDN)) {
            sel += 10;
            if ((sel >= l.n))
                sel = ((l.n ? (l.n - 1) : 0));
            if ((sel >= (top + BROWSER_ROWS)))
                top = (((sel - BROWSER_ROWS) + 1));
            continue;
        }
        if ((k == SGX_KEY_LEFT)) {
            if ((!path_root(cwd))) {
                path_parent(cwd, out, sizeof out);
                snprintf(cwd, sizeof cwd, "%s", out);
                reload(cwd, (&l), (&sel), (&top));
            }
            continue;
        }
        if ((k == SGX_KEY_TAB)) {
            if (ndr) {
                char cur = cwd[0];
                int idx = -1;
                for (unsigned i = 0; (i < ndr); (i++))
                    if ((dr[i].letter == cur))
                        idx = (int)i;
                idx = (((idx + 1) % (int)ndr));
                snprintf(cwd, sizeof cwd, "%c:/", dr[idx].letter);
                name[0] = 0;
                fresh = true;
                reload(cwd, (&l), (&sel), (&top));
            }
            continue;
        }
        if ((k == 0x15)) {
            name[0] = 0;
            fresh = false;
            continue;
        }
        if ((k == SGX_KEY_BS)) {
            size_t z = strlen(name);
            if (z)
                name[(z - 1)] = 0;
            fresh = false;
            continue;
        }
        if ((k == SGX_KEY_ENTER)) {
            if (name[0]) {
                char p[256];
                if (((name[0] == '/') || (name[1] == ':')))
                    path_join("", name, p, sizeof p);
                else
                    path_join(cwd, name, p, sizeof p);
                if (is_dir_path(p)) {
                    snprintf(cwd, sizeof cwd, "%s", p);
                    name[0] = 0;
                    fresh = true;
                    reload(cwd, (&l), (&sel), (&top));
                    continue;
                }
                if ((sc_format_for_path(p) == SC_FMT_UNKNOWN)) {
                    app_alert(
                        "Open",
                        "Unsupported file type.\nUse .csv, .ods or .fods.");
                    continue;
                }
                snprintf(out, sizeof out, "%s", p);
                ok = true;
                continue;
            }
            if (((sel >= 0) && (sel < l.n))) {
                const FEnt *e = (&l.v[sel]);
                if (e->dir) {
                    char p[256];
                    if ((!strcmp(e->name, "..")))
                        path_parent(cwd, p, sizeof p);
                    else
                        path_join(cwd, e->name, p, sizeof p);
                    snprintf(cwd, sizeof cwd, "%s", p);
                    name[0] = 0;
                    fresh = true;
                    reload(cwd, (&l), (&sel), (&top));
                    continue;
                }
                char p[256];
                path_join(cwd, e->name, p, sizeof p);
                snprintf(out, sizeof out, "%s", p);
                ok = true;
                continue;
            }
            continue;
        }
        if ((k == SGX_KEY_RIGHT)) {
            if ((((sel >= 0) && (sel < l.n)) && l.v[sel].dir)) {
                char p[256];
                if ((!strcmp(l.v[sel].name, "..")))
                    path_parent(cwd, p, sizeof p);
                else
                    path_join(cwd, l.v[sel].name, p, sizeof p);
                snprintf(cwd, sizeof cwd, "%s", p);
                name[0] = 0;
                fresh = true;
                reload(cwd, (&l), (&sel), (&top));
            }
            continue;
        }
        if (((k >= 0x20) && (k < 0x7f))) {
            if (fresh) {
                name[0] = 0;
                fresh = false;
            }
            size_t z = strlen(name);
            if (((z + 1u) < sizeof name)) {
                name[(z++)] = (char)k;
                name[z] = 0;
            }
        }
    }
    free(l.v);
    if ((!ok))
        return false;
    return app_load_path(out);
}

bool app_load_path(const char *path) {
    sgx_stat_t st;
    int e = app.api->stat(path, (&st));
    if ((e != SGX_OK)) {
        app_alert("Open", "Cannot open %s\n%s", path, app.api->strerror(e));
        return false;
    }
    if (st.is_dir) {
        app_alert("Open", "%s is a folder.", path);
        return false;
    }
    if ((st.size > ((8u * 1024u) * 1024u))) {
        app_alert("Open", "The file is too large (limit 8 MB).");
        return false;
    }
    uint8_t *data = (uint8_t *)malloc((st.size ? st.size : 1u));
    if ((!data)) {
        app_alert("Memory", "Not enough memory to read the file.");
        return false;
    }
    uint32_t got = 0;
    e = app.api->read_file(path, data, st.size, (&got));
    if ((e != SGX_OK)) {
        free(data);
        app_alert("Open", "Cannot read %s\n%s", path, app.api->strerror(e));
        return false;
    }
    ScFormat f = sc_format_for_path(path);
    if ((f == SC_FMT_UNKNOWN)) {
        if ((((got >= 4u) && (data[0] == 'P')) && (data[1] == 'K')))
            f = SC_FMT_ODS;
        else if ((got && (data[0] == '<')))
            f = SC_FMT_FODS;
        else
            f = SC_FMT_CSV;
    }
    ScSheet tmp;
    sc_init((&tmp));
    e = sc_import((&tmp), f, data, got);
    free(data);
    if ((e != SC_OK)) {
        sc_free((&tmp));
        const char *why =
            (((e == SC_ERR_ZIP)
                  ? "Bad ZIP/ODS data."
                  : ((e == SC_ERR_CRC) ? "CRC error in the ODS file."
                                       : "Unsupported or damaged file.")));
        char msg[96];
        snprintf(msg, sizeof msg, "%s", app_tr(why));
        app_alert("Open", "Cannot import %s\n%s", base_name(path), msg);
        return false;
    }
    sc_free((&app.sheet));
    app.sheet = tmp;
    snprintf(app.path, sizeof app.path, "%s", path);
    app.format = f;
    app.dirty = false;
    app.row = ((app.col = 0));
    app.anchor_row = ((app.anchor_col = 0));
    app.top_row = ((app.left_col = 0));
    app.graph_valid = false;
    app_status("Loaded %s", base_name(path));
    return true;
}

int app_save_file(const char *path, ScFormat fmt, bool set_current) {
    Buf out;
    buf_init((&out));
    int e = sc_export((&app.sheet), fmt, (&out));
    if ((e != SC_OK)) {
        buf_free((&out));
        app_alert("Save", "Cannot build the %s file.", sc_format_ext(fmt));
        return e;
    }
    e = app.api->write_file(path, (out.p ? out.p : ""), (uint32_t)out.len);
    const size_t nbytes = out.len;
    buf_free((&out));
    if ((e != SGX_OK)) {
        app_alert("Save", "Cannot write %s\n%s", path, app.api->strerror(e));
        return e;
    }
    if (set_current) {
        snprintf(app.path, sizeof app.path, "%s", path);
        app.format = fmt;
        app.dirty = false;
    }
    app_status((set_current ? "Saved %s" : "Exported %s"), base_name(path));
    (void)nbytes;
    return SC_OK;
}

bool app_ask_save_changes(void) {
    if ((!app.dirty))
        return true;
    const int r = app_confirm3("Unsaved changes",
                               "Save the current sheet before continuing?");
    if ((r < 0))
        return false;
    if ((r == 0))
        return true;
    return app_save_current();
}

void app_new_sheet(void) {
    if ((!app_ask_save_changes()))
        return;
    sc_clear((&app.sheet));
    app.path[0] = 0;
    app.format = SC_FMT_ODS;
    app.dirty = false;
    app.row = ((app.col = 0));
    app.anchor_row = ((app.anchor_col = 0));
    app.top_row = ((app.left_col = 0));
    app.editing = false;
    app.graph_valid = false;
    app_status("New sheet");
}
