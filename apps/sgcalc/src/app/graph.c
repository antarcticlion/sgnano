/* SGCALC — FB charts.
 *
 * Text-layer cells are used only as labels (transparent background); the
 * chart itself is drawn in the 640x480 CLUT8 frame buffer.  No lowres planes
 * are touched.
 */
#include "graph.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define GMAX_SERIES 8
#define GMAX_CATS 64
#define PLOT_X0 72
#define PLOT_X1 632
#define PLOT_Y0 48
#define PLOT_Y1 384

typedef struct {
    int ncat, nser;
    double val[GMAX_SERIES][GMAX_CATS];
    bool have[GMAX_SERIES][GMAX_CATS];
    char cat[GMAX_CATS][24];
    char ser[GMAX_SERIES][24];
} ChartData;

static const uint8_t SERIES_RGB[12][3] = {
    {255, 96, 96},   {96, 200, 255},  {255, 210, 96},  {128, 255, 128},
    {255, 128, 255}, {128, 168, 255}, {255, 160, 80},  {96, 255, 220},
    {210, 255, 96},  {200, 128, 255}, {255, 200, 200}, {160, 255, 160},
};

static uint32_t ATTR_LABEL(void) {
    return ((SGX_T_FG(15) | SGX_T_BG_TRANS));
}
static uint32_t ATTR_DIM(void) {
    return ((SGX_T_FG(7) | SGX_T_BG_TRANS));
}
static uint32_t ATTR_ACCENT(void) {
    return ((SGX_T_FG(14) | SGX_T_BG_TRANS));
}

static void palette(const sgx_api_t *api) {
    api->fb_palette(0, api->rgb(14, 18, 36));
    api->fb_palette(1, api->rgb(34, 58, 104));
    api->fb_palette(2, api->rgb(255, 255, 255));
    api->fb_palette(3, api->rgb(55, 74, 100));
    api->fb_palette(4, api->rgb(168, 188, 214));
    api->fb_palette(5, api->rgb(0, 0, 0));
    for (int j = 0; (j < 12); (j++))
        api->fb_palette((16 + j), api->rgb(SERIES_RGB[j][0], SERIES_RGB[j][1],
                                           SERIES_RGB[j][2]));
}

static bool is_text(ScSheet *s, int r, int c) {
    ScValue v = sc_cell_value(s, r, c);
    return (((v.type == SC_V_TEXT) && v.text[0]));
}

static void short_label(char *out, size_t n, const char *s) {
    snprintf(out, n, "%s", (s ? s : ""));
}

static bool collect(const App *a, ChartData *d, char *err, size_t errn) {
    memset(d, 0, sizeof *d);
    int r0 = (((a->anchor_row < a->row) ? a->anchor_row : a->row));
    int r1 = (((a->anchor_row > a->row) ? a->anchor_row : a->row));
    int c0 = (((a->anchor_col < a->col) ? a->anchor_col : a->col));
    int c1 = (((a->anchor_col > a->col) ? a->anchor_col : a->col));
    if (((r0 == r1) && (c0 == c1))) {
        int u0, v0, u1, v1;
        if ((!sc_bounds((&a->sheet), (&u0), (&v0), (&u1), (&v1)))) {
            snprintf(err, errn, "The sheet is empty.");
            return false;
        }
        r0 = u0;
        c0 = v0;
        r1 = u1;
        c1 = v1;
    }
    if ((r0 < 0))
        r0 = 0;
    if ((c0 < 0))
        c0 = 0;
    if ((r1 >= SC_MAX_ROWS))
        r1 = ((SC_MAX_ROWS - 1));
    if ((c1 >= SC_MAX_COLS))
        c1 = ((SC_MAX_COLS - 1));
    ScSheet *s = (ScSheet *)&a->sheet;
    int rows = (((r1 - r0) + 1)), cols = (((c1 - c0) + 1));
    bool top = (((((rows > 1) && (cols > 1)) && is_text(s, r0, c0)) &&
                 is_text(s, r0, (c0 + 1))));
    bool left = (((((rows > 1) && (cols > 1)) && is_text(s, r0, c0)) &&
                  is_text(s, (r0 + 1), c0)));
    if ((top && (rows < 2)))
        top = false;
    if ((left && (cols < 2)))
        left = false;
    int dr = ((top ? 1 : 0)), dc = ((left ? 1 : 0));
    if ((((rows - dr) < 1) || ((cols - dc) < 1))) {
        top = ((left = false));
        dr = ((dc = 0));
    }
    int nrows = ((rows - dr)), ncols = ((cols - dc));
    if ((ncols > GMAX_SERIES))
        ncols = GMAX_SERIES;
    int step = 1;
    if ((nrows > GMAX_CATS))
        step = ((((nrows + GMAX_CATS) - 1) / GMAX_CATS));
    int ncat = 0;
    for (int i = 0; ((i < nrows) && (ncat < GMAX_CATS)); (i += step)) {
        if (left) {
            ScValue v = sc_cell_value(s, ((r0 + dr) + i), c0);
            if ((v.type == SC_V_TEXT))
                short_label(d->cat[ncat], sizeof d->cat[ncat], v.text);
            else
                snprintf(d->cat[ncat], sizeof d->cat[ncat], "%d",
                         (((r0 + dr) + i) + 1));
        } else
            snprintf(d->cat[ncat], sizeof d->cat[ncat], "%d",
                     (((r0 + dr) + i) + 1));
        ncat++;
    }
    int ns = 0;
    for (int j = 0; (j < ncols); (j++)) {
        bool any = false;
        for (int i = 0, k = 0; ((i < nrows) && (k < ncat));
             (i += step), (k++)) {
            ScValue v = sc_cell_value(s, ((r0 + dr) + i), ((c0 + dc) + j));
            if ((v.type == SC_V_NUMBER)) {
                d->val[ns][k] = v.num;
                d->have[ns][k] = true;
                any = true;
            }
        }
        if ((!any))
            continue;
        if (top) {
            ScValue v = sc_cell_value(s, r0, ((c0 + dc) + j));
            if ((v.type == SC_V_TEXT))
                short_label(d->ser[ns], sizeof d->ser[ns], v.text);
            else
                sc_col_name(((c0 + dc) + j), d->ser[ns], sizeof d->ser[ns]);
        } else {
            sc_col_name(((c0 + dc) + j), d->ser[ns], sizeof d->ser[ns]);
        }
        ns++;
    }
    if (((!ns) || (!ncat))) {
        snprintf(err, errn, "No numeric data in the selected range.");
        return false;
    }
    d->nser = ns;
    d->ncat = ncat;
    return true;
}

static void right_text(int x, int y, int w, const char *s, uint32_t attr) {
    int n = (int)strlen(s);
    if ((n > w))
        n = w;
    scr_fill(x, y, w, ' ', attr);
    scr_puts(((x + w) - n), y, ((s + strlen(s)) - (size_t)n), attr);
}

static double nice_step(double raw) {
    if ((!(raw > 0)))
        return 1.0;
    const double mag = pow(10.0, floor(log10(raw)));
    const double n = ((raw / mag));
    const double m =
        (((n <= 1.0) ? 1.0 : ((n <= 2.0) ? 2.0 : ((n <= 5.0) ? 5.0 : 10.0))));
    return ((m * mag));
}

static void tick_text(double v, char *out, size_t n) {
    if ((fabs(v) < 1e-12)) {
        snprintf(out, n, "0");
        return;
    }
    const double av = fabs(v);
    if (((av >= 1e7) || (av < 1e-3)))
        snprintf(out, n, "%.2g", v);
    else
        snprintf(out, n, "%.6g", v);
}

static void draw_axes_text(const App *a, const ChartData *d, const char *title,
                           double tmin, double tmax, int ncat, bool pie,
                           bool mixed) {
    scr_put(2, 0, ' ', ATTR_LABEL());
    scr_puts(3, 0, title, ATTR_LABEL());
    if ((!pie)) {
        const double span = ((tmax - tmin));
        for (int i = 0; (i <= 7); (i++)) {
            const double v = ((tmax - ((span * (double)i) / 7.0)));
            const int row = ((3 + (i * 3)));
            char b[32];
            tick_text(v, b, sizeof b);
            right_text(0, row, 8, b, ATTR_DIM());
            scr_put(8, row, ' ', ATTR_DIM());
        }
        int shown = (((ncat < 8) ? ncat : 8));
        const int every = ((((ncat + shown) - 1) / shown));
        for (int i = 0; (i < ncat); (i += every)) {
            const int x =
                ((PLOT_X0 + (((int)((double)i + 0.5) * (PLOT_X1 - PLOT_X0)) /
                             (double)ncat)));
            const char *lab = d->cat[i];
            int lw = (int)strlen(lab);
            if ((lw > 8))
                lw = 8;
            scr_puts_raw_limited(((x / 8) - (lw / 2)), 25, lab, 8,
                                 ATTR_LABEL());
        }
        for (int j = 0; (j < d->nser); (j++)) {
            const int col = ((3 + ((j % 4) * 19)));
            const int row = ((1 + (j / 4)));
            const int y = (((row * 16) + 4));
            if ((mixed && (j > 0)))
                a->api->fb_fill_rect(((col - 1) * 8), (y + 3), 8, 2,
                                     (uint32_t)(16 + j));
            else
                a->api->fb_fill_rect(((col - 1) * 8), y, 8, 8,
                                     (uint32_t)(16 + j));
            scr_puts_raw_limited(col, row, d->ser[j], 16, ATTR_ACCENT());
        }
    }
    scr_puts_limited(2, 29, "Press any key to return", 40, ATTR_DIM());
    scr_flush();
}

static void draw_bar(const App *a, const ChartData *d, int j0, int j1,
                     double tmin, double tmax) {
    const double span = ((tmax - tmin));
    const int w = ((PLOT_X1 - PLOT_X0)), h = ((PLOT_Y1 - PLOT_Y0));
    const int zero = ((PLOT_Y0 + (int)(((tmax - 0.0) / span) * h)));
    const int nb = ((j1 - j0));
    if ((nb < 1))
        return;
    for (int i = 0; (i < d->ncat); (i++)) {
        const int sx0 = ((PLOT_X0 + ((i * w) / d->ncat)));
        const int sx1 = ((PLOT_X0 + (((i + 1) * w) / d->ncat)));
        const int group = ((sx1 - sx0));
        const int left = ((sx0 + (group / 10)));
        const int gw = ((group - (group / 5)));
        for (int j = j0; (j < j1); (j++)) {
            if ((!d->have[j][i]))
                continue;
            const int bx0 = ((left + ((gw * (j - j0)) / nb)));
            const int bx1 = ((left + ((gw * ((j - j0) + 1)) / nb)));
            int y = ((PLOT_Y0 + (int)(((tmax - d->val[j][i]) / span) * h)));
            if ((y < PLOT_Y0))
                y = PLOT_Y0;
            if ((y > PLOT_Y1))
                y = PLOT_Y1;
            const int top = (((y < zero) ? y : zero));
            int hh = (((y < zero) ? (zero - y) : (y - zero)));
            if ((hh < 1))
                hh = 1;
            a->api->fb_fill_rect(bx0, top,
                                 (((bx1 - bx0) > 0) ? ((bx1 - bx0) - 1) : 1),
                                 hh, (uint32_t)(16 + j));
        }
    }
}

static void draw_line(const App *a, const ChartData *d, int j0, int j1,
                      double tmin, double tmax) {
    const double span = ((tmax - tmin));
    const int w = ((PLOT_X1 - PLOT_X0)), h = ((PLOT_Y1 - PLOT_Y0));
    for (int j = j0; (j < j1); (j++)) {
        int px = 0, py = 0;
        bool has = false;
        const uint32_t c = (uint32_t)(16 + j);
        for (int i = 0; (i < d->ncat); (i++)) {
            if ((!d->have[j][i])) {
                has = false;
                continue;
            }
            const int x =
                ((PLOT_X0 + (int)((((double)i + 0.5) * w) / d->ncat)));
            int y = ((PLOT_Y0 + (int)(((tmax - d->val[j][i]) / span) * h)));
            if ((y < PLOT_Y0))
                y = PLOT_Y0;
            if ((y > PLOT_Y1))
                y = PLOT_Y1;
            if (has)
                a->api->fb_line(px, py, x, y, c);
            a->api->fb_fill_rect((x - 1), (y - 1), 3, 3, c);
            px = x;
            py = y;
            has = true;
        }
    }
}

static void draw_pie(const App *a, const ChartData *d) {
    double vals[12];
    char labels[12][24];
    double total = 0;
    int n = (((d->ncat > 11) ? 11 : d->ncat));
    for (int i = 0; (i < n); (i++)) {
        vals[i] = (((d->have[0][i] && (d->val[0][i] > 0)) ? d->val[0][i] : 0));
        snprintf(labels[i], sizeof labels[i], "%s", d->cat[i]);
        total += vals[i];
    }
    double other = 0;
    for (int i = n; (i < d->ncat); (i++))
        if ((d->have[0][i] && (d->val[0][i] > 0)))
            other += d->val[0][i];
    if ((other > 0)) {
        vals[n] = other;
        snprintf(labels[n], sizeof labels[n], "Other");
        total += other;
        n++;
    }
    if ((!(total > 0))) {
        scr_puts(8, 14, "No positive values for a pie chart", ATTR_LABEL());
        scr_flush();
        return;
    }
    const double cx = 232.0, cy = 224.0, rad = 148.0;
    double ang = ((-3.14159265358979323846 / 2.0));
    for (int i = 0; (i < n); (i++)) {
        const double v = vals[i];
        if ((v <= 0))
            continue;
        const double a0 = ang;
        const double a1 =
            ((ang + (((2.0 * 3.14159265358979323846) * v) / total)));
        const int steps =
            (((int)(((a1 - a0) * 180.0) / 3.14159265358979323846) + 1));
        for (int k = 0; (k < steps); (k++)) {
            const double aa = ((a0 + (((a1 - a0) * k) / steps)));
            const double ab = ((a0 + (((a1 - a0) * (k + 1)) / steps)));
            a->api->fb_fill_triangle(
                (int)cx, (int)cy, (int)(cx + (cos(aa) * rad)),
                (int)(cy + (sin(aa) * rad)), (int)(cx + (cos(ab) * rad)),
                (int)(cy + (sin(ab) * rad)), (uint32_t)(16 + i));
        }
        a->api->fb_line((int)cx, (int)cy, (int)(cx + (cos(a0) * rad)),
                        (int)(cy + (sin(a0) * rad)), 0);
        ang = a1;
    }
    for (int i = 0; (i < n); (i++)) {
        if ((vals[i] <= 0))
            continue;
        char b[40];
        snprintf(b, sizeof b, "%s  %.0f%%", labels[i],
                 ((100.0 * vals[i]) / total));
        scr_puts_raw_limited(52, (3 + i), b, 26, ATTR_ACCENT());
        a->api->fb_fill_rect(408, (((3 + i) * 16) + 4), 8, 8,
                             (uint32_t)(16 + i));
    }
}

int graph_show(const App *a, GraphKind kind, char *err, size_t errn) {
    ChartData d;
    if ((!collect(a, (&d), err, errn)))
        return SC_ERR_FORMAT;
    int r0 = (((a->anchor_row < a->row) ? a->anchor_row : a->row));
    int r1 = (((a->anchor_row > a->row) ? a->anchor_row : a->row));
    int c0 = (((a->anchor_col < a->col) ? a->anchor_col : a->col));
    int c1 = (((a->anchor_col > a->col) ? a->anchor_col : a->col));
    if (((r0 == r1) && (c0 == c1))) {
        int u0, v0, u1, v1;
        if (sc_bounds((ScSheet *)&a->sheet, &u0, &v0, &u1, &v1)) {
            r0 = u0;
            c0 = v0;
            r1 = u1;
            c1 = v1;
        }
    }
    char range[32], title[96], addr0[8], addr1[8];
    sc_col_name(c0, addr0, sizeof addr0);
    sc_col_name(c1, addr1, sizeof addr1);
    snprintf(range, sizeof range, "%s%d:%s%d", addr0, (r0 + 1), addr1,
             (r1 + 1));
    snprintf(title, sizeof title, "GRAPH  %s  %s",
             ((kind == GRAPH_LINE)
                  ? "LINE"
                  : ((kind == GRAPH_BAR)
                         ? "BAR"
                         : ((kind == GRAPH_MIXED) ? "MIXED" : "PIE"))),
             range);

    double vmin = 0, vmax = 0;
    bool first = true;
    for (int j = 0; (j < d.nser); (j++))
        for (int i = 0; (i < d.ncat); (i++))
            if (d.have[j][i]) {
                if (first) {
                    vmin = ((vmax = d.val[j][i]));
                    first = false;
                }
                if ((d.val[j][i] < vmin))
                    vmin = d.val[j][i];
                if ((d.val[j][i] > vmax))
                    vmax = d.val[j][i];
            }
    if ((vmin > 0))
        vmin = 0;
    if ((vmax < 0))
        vmax = 0;
    if ((vmax == vmin)) {
        vmax += 1;
        vmin -= 1;
    }
    double step = nice_step(((vmax - vmin) / 7.0));
    double tmin = ((floor((vmin / step)) * step));
    double tmax = ((tmin + (step * 7.0)));
    while ((tmax < vmax)) {
        tmin += step;
        tmax += step;
    }

    palette(a->api);
    a->api->fb_clear(0);
    a->api->fb_fill_rect(0, 0, 640, 32, 1);
    /* Plot background and grid. */
    a->api->fb_fill_rect(PLOT_X0, PLOT_Y0, (PLOT_X1 - PLOT_X0),
                         (PLOT_Y1 - PLOT_Y0), 0);
    if ((kind != GRAPH_PIE)) {
        for (int i = 0; (i <= 7); (i++)) {
            const int y = ((PLOT_Y0 + ((i * (PLOT_Y1 - PLOT_Y0)) / 7)));
            a->api->fb_line(PLOT_X0, y, PLOT_X1, y, 3);
        }
        a->api->fb_line(PLOT_X0, PLOT_Y0, PLOT_X0, PLOT_Y1, 4);
        a->api->fb_line(PLOT_X0, PLOT_Y1, PLOT_X1, PLOT_Y1, 4);
        if (((tmin < 0) && (tmax > 0))) {
            const int zy = ((
                PLOT_Y0 + (int)((tmax / (tmax - tmin)) * (PLOT_Y1 - PLOT_Y0))));
            a->api->fb_line(PLOT_X0, zy, PLOT_X1, zy, 4);
        }
    }
    scr_begin(ATTR_LABEL());
    if ((kind == GRAPH_BAR))
        draw_bar(a, (&d), 0, d.nser, tmin, tmax);
    else if ((kind == GRAPH_LINE))
        draw_line(a, (&d), 0, d.nser, tmin, tmax);
    else if ((kind == GRAPH_MIXED)) {
        draw_bar(a, (&d), 0, 1, tmin, tmax);       /* first series: bars */
        draw_line(a, (&d), 1, d.nser, tmin, tmax); /* remaining series: lines */
    } else
        draw_pie(a, (&d));

    draw_axes_text(a, (&d), title, tmin, tmax, d.ncat, (kind == GRAPH_PIE),
                   (kind == GRAPH_MIXED));
    if ((a->api->fb_pages() > 1)) {
        const int wp = a->api->write_page();
        if ((a->api->disp_page() != wp))
            a->api->set_disp_page(wp);
    }
    while ((!a->api->stop_requested())) {
        const int k = a->api->key(true);
        if ((k >= 0))
            break;
    }
    return SC_OK;
}
