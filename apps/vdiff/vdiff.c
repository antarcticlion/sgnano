// vdiff.c — 左右 2 ペイン差分ビューア (sgcurses 製、MIT License)
// 2026-12-14
//   2 つのファイルを左右並べて色分け比較・文字単位差分ハイライト・ハンクジャンプ・
//   同期縦横スクロール・差分のみ表示トグル・-i/-w ライブ切替に対応。
//   sg_box_lines() の 1px セル属性枠により 80 桁を文字消費なしで左右 40/40 に分割。

#include <curses.h>
#ifndef VDIFF_HOST_TEST
#include <sgx_api.h>
extern const sgx_api_t *sgx;
#endif
#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VDIFF_MAX_FILE (1024u * 1024u)
#define VDIFF_LCS_CELL_LIMIT (160000u) // 約 400x400 まで厳密 LCS、超過時は貪欲照合

enum {
    ROW_EQ = 0,
    ROW_MOD,
    ROW_DEL,
    ROW_ADD
};

typedef struct {
    const char *ptr;
    size_t len;
    uint32_t hash;
} vline_t;

typedef struct {
    int kind;   // ROW_EQ / ROW_MOD / ROW_DEL / ROW_ADD
    int l_idx;  // 左ファイル行インデックス (0-based, -1 = なし)
    int r_idx;  // 右ファイル行インデックス (0-based, -1 = なし)
} diff_row_t;

typedef struct {
    char *buf;
    size_t buf_len;
    vline_t *lines;
    int n_lines;
} vfile_t;

typedef struct {
    diff_row_t *rows;
    int n_rows;
    int n_eq, n_mod, n_del, n_add;
    int *hunks;
    int n_hunks;
} diff_result_t;

// ---- 端末出力ラッパ ----
static void vd_write(const char *s, size_t n) {
    if (n == 0) return;
#ifndef VDIFF_HOST_TEST
    if (sgx && sgx->term_write) sgx->term_write(s, (uint32_t)n);
#else
    fwrite(s, 1, n, stdout);
#endif
}

static void vd_puts(const char *s) {
    if (s) vd_write(s, strlen(s));
}

static void vd_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void vd_printf(const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t len = ((size_t)n < sizeof(tmp)) ? (size_t)n : (sizeof(tmp) - 1);
        vd_write(tmp, len);
    }
}

static void vd_errf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void vd_errf(const char *fmt, ...) {
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = ((size_t)n < sizeof(tmp)) ? (size_t)n : (sizeof(tmp) - 1);
#ifndef VDIFF_HOST_TEST
    if (sgx && sgx->term_write_err) sgx->term_write_err(tmp, (uint32_t)len);
    else if (sgx && sgx->term_write) sgx->term_write(tmp, (uint32_t)len);
#else
    fwrite(tmp, 1, len, stderr);
#endif
}

// ---- ファイル読み込み & 行分割 ----
static bool load_vfile(const char *path, vfile_t *vf) {
    memset(vf, 0, sizeof(*vf));
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { fclose(fp); return false; }
    for (;;) {
        if (len + 4096 > cap) {
            if (cap >= VDIFF_MAX_FILE) break;
            size_t ncap = cap * 2;
            if (ncap > VDIFF_MAX_FILE) ncap = VDIFF_MAX_FILE;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb) { free(buf); fclose(fp); return false; }
            buf = nb;
            cap = ncap;
        }
        size_t got = fread(buf + len, 1, cap - len - 1, fp);
        len += got;
        if (got == 0) break;
    }
    fclose(fp);
    buf[len] = '\0';

    int lcap = 128, nl = 0;
    vline_t *lines = (vline_t *)malloc((size_t)lcap * sizeof(vline_t));
    if (!lines) { free(buf); return false; }

    size_t pos = 0;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        size_t llen = pos - start;
        if (llen > 0 && buf[start + llen - 1] == '\r') llen--;
        if (pos < len && buf[pos] == '\n') pos++;

        if (nl >= lcap) {
            lcap *= 2;
            vline_t *nl_arr = (vline_t *)realloc(lines, (size_t)lcap * sizeof(vline_t));
            if (!nl_arr) { free(lines); free(buf); return false; }
            lines = nl_arr;
        }
        lines[nl].ptr = buf + start;
        lines[nl].len = llen;
        lines[nl].hash = 0;
        nl++;
    }
    vf->buf = buf;
    vf->buf_len = len;
    vf->lines = lines;
    vf->n_lines = nl;
    return true;
}

static void free_vfile(vfile_t *vf) {
    free(vf->lines);
    free(vf->buf);
    memset(vf, 0, sizeof(*vf));
}

// ---- 行比較 & ハッシュ ----
static uint32_t hash_line(const vline_t *l, bool ign_case, bool ign_space) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < l->len; i++) {
        unsigned char c = (unsigned char)l->ptr[i];
        if (ign_space && (c == ' ' || c == '\t')) continue;
        if (ign_case) c = (unsigned char)tolower(c);
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

static bool lines_equal(const vline_t *a, const vline_t *b, bool ign_case, bool ign_space) {
    if (a->hash != b->hash) return false;
    if (!ign_case && !ign_space) {
        return a->len == b->len && (a->len == 0 || memcmp(a->ptr, b->ptr, a->len) == 0);
    }
    size_t ia = 0, ib = 0;
    while (ia < a->len || ib < b->len) {
        if (ign_space) {
            while (ia < a->len && (a->ptr[ia] == ' ' || a->ptr[ia] == '\t')) ia++;
            while (ib < b->len && (b->ptr[ib] == ' ' || b->ptr[ib] == '\t')) ib++;
        }
        if (ia >= a->len || ib >= b->len) return ia >= a->len && ib >= b->len;
        unsigned char ca = (unsigned char)a->ptr[ia++];
        unsigned char cb = (unsigned char)b->ptr[ib++];
        if (ign_case) {
            ca = (unsigned char)tolower(ca);
            cb = (unsigned char)tolower(cb);
        }
        if (ca != cb) return false;
    }
    return true;
}

static void free_diff_result(diff_result_t *dr) {
    free(dr->rows);
    free(dr->hunks);
    memset(dr, 0, sizeof(*dr));
}

typedef struct {
    diff_row_t *v;
    int n, cap;
} row_vec_t;

static void rv_push(row_vec_t *rv, int kind, int l, int r) {
    if (rv->n >= rv->cap) {
        int ncap = rv->cap ? rv->cap * 2 : 128;
        diff_row_t *nv = (diff_row_t *)realloc(rv->v, (size_t)ncap * sizeof(diff_row_t));
        if (!nv) return;
        rv->v = nv;
        rv->cap = ncap;
    }
    rv->v[rv->n].kind = kind;
    rv->v[rv->n].l_idx = l;
    rv->v[rv->n].r_idx = r;
    rv->n++;
}

// 連続する DEL / ADD を MOD にペアリングして追加
static void flush_change_block(row_vec_t *rv, int l0, int l1, int r0, int r1) {
    int nl = l1 - l0;
    int nr = r1 - r0;
    int common = (nl < nr) ? nl : nr;
    for (int i = 0; i < common; i++) {
        rv_push(rv, ROW_MOD, l0 + i, r0 + i);
    }
    for (int i = common; i < nl; i++) {
        rv_push(rv, ROW_DEL, l0 + i, -1);
    }
    for (int i = common; i < nr; i++) {
        rv_push(rv, ROW_ADD, -1, r0 + i);
    }
}

static bool compute_diff(vfile_t *fa, vfile_t *fb, bool ign_case, bool ign_space, diff_result_t *out) {
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < fa->n_lines; i++) fa->lines[i].hash = hash_line(&fa->lines[i], ign_case, ign_space);
    for (int i = 0; i < fb->n_lines; i++) fb->lines[i].hash = hash_line(&fb->lines[i], ign_case, ign_space);

    // 1. 先頭・末尾の共通部分をトリミング
    int pre = 0;
    while (pre < fa->n_lines && pre < fb->n_lines &&
           lines_equal(&fa->lines[pre], &fb->lines[pre], ign_case, ign_space)) {
        pre++;
    }
    int suf = 0;
    while (suf < (fa->n_lines - pre) && suf < (fb->n_lines - pre) &&
           lines_equal(&fa->lines[fa->n_lines - 1 - suf],
                       &fb->lines[fb->n_lines - 1 - suf], ign_case, ign_space)) {
        suf++;
    }

    int ma = fa->n_lines - pre - suf;
    int mb = fb->n_lines - pre - suf;

    row_vec_t rv = {0};
    for (int i = 0; i < pre; i++) rv_push(&rv, ROW_EQ, i, i);

    if (ma == 0 || mb == 0) {
        flush_change_block(&rv, pre, pre + ma, pre, pre + mb);
    } else if ((uint64_t)(ma + 1) * (uint64_t)(mb + 1) <= VDIFF_LCS_CELL_LIMIT) {
        // 厳密 DP LCS
        int cols = mb + 1;
        uint16_t *dp = (uint16_t *)calloc((size_t)(ma + 1) * (size_t)cols, sizeof(uint16_t));
        if (!dp) { free(rv.v); return false; }

        for (int i = ma - 1; i >= 0; i--) {
            for (int j = mb - 1; j >= 0; j--) {
                if (lines_equal(&fa->lines[pre + i], &fb->lines[pre + j], ign_case, ign_space)) {
                    dp[i * cols + j] = (uint16_t)(dp[(i + 1) * cols + (j + 1)] + 1u);
                } else {
                    uint16_t d1 = dp[(i + 1) * cols + j];
                    uint16_t d2 = dp[i * cols + (j + 1)];
                    dp[i * cols + j] = (d1 >= d2) ? d1 : d2;
                }
            }
        }

        int i = 0, j = 0;
        while (i < ma || j < mb) {
            if (i < ma && j < mb &&
                lines_equal(&fa->lines[pre + i], &fb->lines[pre + j], ign_case, ign_space)) {
                rv_push(&rv, ROW_EQ, pre + i, pre + j);
                i++; j++;
            } else {
                int l0 = pre + i, r0 = pre + j;
                while (i < ma || j < mb) {
                    if (i < ma && j < mb &&
                        lines_equal(&fa->lines[pre + i], &fb->lines[pre + j], ign_case, ign_space)) {
                        break;
                    }
                    if (i < ma && (j >= mb || dp[(i + 1) * cols + j] >= dp[i * cols + (j + 1)])) {
                        i++;
                    } else {
                        j++;
                    }
                }
                flush_change_block(&rv, l0, pre + i, r0, pre + j);
            }
        }
        free(dp);
    } else {
        // 巨大ファイル向けウィンドウ付き貪欲照合
        int i = 0, j = 0;
        const int win = 64;
        while (i < ma || j < mb) {
            if (i < ma && j < mb &&
                lines_equal(&fa->lines[pre + i], &fb->lines[pre + j], ign_case, ign_space)) {
                rv_push(&rv, ROW_EQ, pre + i, pre + j);
                i++; j++;
                continue;
            }
            int best_di = -1, best_dj = -1, best_cost = 999999;
            for (int di = 0; di <= win && i + di < ma; di++) {
                for (int dj = 0; dj <= win && j + dj < mb; dj++) {
                    if (di == 0 && dj == 0) continue;
                    if (di + dj >= best_cost) break;
                    if (lines_equal(&fa->lines[pre + i + di], &fb->lines[pre + j + dj], ign_case, ign_space)) {
                        best_di = di; best_dj = dj; best_cost = di + dj;
                        break;
                    }
                }
            }
            if (best_di >= 0) {
                flush_change_block(&rv, pre + i, pre + i + best_di, pre + j, pre + j + best_dj);
                i += best_di;
                j += best_dj;
            } else {
                int step_a = (i < ma) ? 1 : 0;
                int step_b = (j < mb) ? 1 : 0;
                flush_change_block(&rv, pre + i, pre + i + step_a, pre + j, pre + j + step_b);
                i += step_a;
                j += step_b;
            }
        }
    }

    for (int i = 0; i < suf; i++) {
        rv_push(&rv, ROW_EQ, fa->n_lines - suf + i, fb->n_lines - suf + i);
    }

    // 統計とハンク開始位置を集計
    out->rows = rv.v;
    out->n_rows = rv.n;
    int hcap = 32;
    out->hunks = (int *)malloc((size_t)hcap * sizeof(int));
    if (!out->hunks) { free(rv.v); out->rows = NULL; out->n_rows = 0; return false; }

    bool in_hunk = false;
    for (int k = 0; k < rv.n; k++) {
        int kd = rv.v[k].kind;
        if (kd == ROW_EQ) {
            out->n_eq++;
            in_hunk = false;
        } else {
            if (kd == ROW_MOD) out->n_mod++;
            else if (kd == ROW_DEL) out->n_del++;
            else if (kd == ROW_ADD) out->n_add++;
            if (!in_hunk) {
                if (out->n_hunks >= hcap) {
                    hcap *= 2;
                    int *nh = (int *)realloc(out->hunks, (size_t)hcap * sizeof(int));
                    if (nh) out->hunks = nh;
                }
                if (out->n_hunks < hcap) out->hunks[out->n_hunks++] = k;
                in_hunk = true;
            }
        }
    }
    return true;
}

// MOD 行内の異なるバイト範囲 [diff_start, diff_end) を算出
static void inline_diff_span(const vline_t *a, const vline_t *b, bool ign_case,
                             size_t *a0, size_t *a1, size_t *b0, size_t *b1) {
    size_t pre = 0;
    while (pre < a->len && pre < b->len) {
        unsigned char ca = (unsigned char)a->ptr[pre];
        unsigned char cb = (unsigned char)b->ptr[pre];
        if (ign_case) { ca = (unsigned char)tolower(ca); cb = (unsigned char)tolower(cb); }
        if (ca != cb) break;
        pre++;
    }
    size_t suf = 0;
    while (suf < (a->len - pre) && suf < (b->len - pre)) {
        unsigned char ca = (unsigned char)a->ptr[a->len - 1 - suf];
        unsigned char cb = (unsigned char)b->ptr[b->len - 1 - suf];
        if (ign_case) { ca = (unsigned char)tolower(ca); cb = (unsigned char)tolower(cb); }
        if (ca != cb) break;
        suf++;
    }
    *a0 = pre; *a1 = a->len - suf;
    *b0 = pre; *b1 = b->len - suf;
}

static void draw_pane_line(WINDOW *w, int y, int width, int lineno_1based, char tag,
                           const vline_t *ln, int xoff, attr_t base_attr,
                           bool has_span, size_t sp0, size_t sp1, attr_t span_attr) {
    wmove(w, y, 0);
    if (lineno_1based <= 0 || !ln) {
        wattrset(w, COLOR_PAIR(5));
        wprintw(w, "    %c", tag);
        for (int c = 5; c < width; c++) waddch(w, ' ');
        wattrset(w, A_NORMAL);
        return;
    }

    wattrset(w, COLOR_PAIR(5));
    wprintw(w, "%4d", lineno_1based % 10000);
    wattrset(w, base_attr | A_BOLD);
    waddch(w, (chtype)(unsigned char)tag);

    int text_w = width - 5;
    int col = 0;
    for (size_t i = (size_t)xoff; i < ln->len && col < text_w; i++) {
        bool in_sp = has_span && (i >= sp0 && i < sp1);
        wattrset(w, in_sp ? span_attr : base_attr);
        unsigned char c = (unsigned char)ln->ptr[i];
        if (c == '\t') {
            int sp = 4 - (col % 4);
            for (int k = 0; k < sp && col < text_w; k++, col++) waddch(w, ' ');
        } else if (c >= 0x80u) {
            size_t ulen = 1;
            if ((c & 0xE0u) == 0xC0u) ulen = 2;
            else if ((c & 0xF0u) == 0xE0u) ulen = 3;
            else if ((c & 0xF8u) == 0xF0u) ulen = 4;
            if (i + ulen > ln->len) ulen = ln->len - i;
            if (col + 2 <= text_w) {
                waddnstr(w, ln->ptr + i, (int)ulen);
            } else {
                waddch(w, ' ');
            }
            i += ulen - 1;
            col += 2;
        } else if (c >= 32 && c < 127) {
            waddch(w, c);
            col++;
        } else {
            waddch(w, '.');
            col++;
        }
    }
    wattrset(w, base_attr);
    for (; col < text_w; col++) waddch(w, ' ');
    wattrset(w, A_NORMAL);
}

// 差分のみモード（前後 2 行コンテキスト付き）の表示行インデックス列を作成
static int build_visible_list(const diff_result_t *dr, bool diff_only, int *vis) {
    int n = 0;
    if (!diff_only) {
        for (int i = 0; i < dr->n_rows; i++) vis[n++] = i;
        return n;
    }
    for (int i = 0; i < dr->n_rows; i++) {
        bool near = false;
        int lo = (i - 2 > 0) ? (i - 2) : 0;
        int hi = (i + 2 < dr->n_rows - 1) ? (i + 2) : (dr->n_rows - 1);
        for (int j = lo; j <= hi; j++) {
            if (dr->rows[j].kind != ROW_EQ) { near = true; break; }
        }
        if (near) vis[n++] = i;
    }
    return n;
}

static void print_unified(const char *f1, const char *f2,
                          const vfile_t *fa, const vfile_t *fb,
                          const diff_result_t *dr) {
    vd_printf("--- %s\n+++ %s\n", f1, f2);
    for (int i = 0; i < dr->n_rows; i++) {
        const diff_row_t *r = &dr->rows[i];
        if (r->kind == ROW_EQ && r->l_idx >= 0) {
            vd_puts(" ");
            vd_write(fa->lines[r->l_idx].ptr, fa->lines[r->l_idx].len);
            vd_puts("\n");
        } else if (r->kind == ROW_DEL && r->l_idx >= 0) {
            vd_puts("-");
            vd_write(fa->lines[r->l_idx].ptr, fa->lines[r->l_idx].len);
            vd_puts("\n");
        } else if (r->kind == ROW_ADD && r->r_idx >= 0) {
            vd_puts("+");
            vd_write(fb->lines[r->r_idx].ptr, fb->lines[r->r_idx].len);
            vd_puts("\n");
        } else if (r->kind == ROW_MOD) {
            if (r->l_idx >= 0) {
                vd_puts("-");
                vd_write(fa->lines[r->l_idx].ptr, fa->lines[r->l_idx].len);
                vd_puts("\n");
            }
            if (r->r_idx >= 0) {
                vd_puts("+");
                vd_write(fb->lines[r->r_idx].ptr, fb->lines[r->r_idx].len);
                vd_puts("\n");
            }
        }
    }
}

static int run_vdiff_ui(const char *f1, const char *f2,
                        vfile_t *fa, vfile_t *fb,
                        bool ign_case, bool ign_space, bool selftest) {
    diff_result_t dr;
    if (!compute_diff(fa, fb, ign_case, ign_space, &dr)) return 2;

    if (!initscr()) { free_diff_result(&dr); return 3; }
    cbreak();
    noecho();
    keypad(stdscr, true);
    curs_set(0);
    mousemask(ALL_MOUSE_EVENTS, NULL);
    sg_pad_enable(true);

    if (has_colors()) {
        start_color();
        init_pair(1, COLOR_RED, COLOR_BLACK);     // DEL
        init_pair(2, COLOR_GREEN, COLOR_BLACK);   // ADD
        init_pair(3, COLOR_YELLOW, COLOR_BLACK);  // MOD
        init_pair(4, COLOR_WHITE, COLOR_BLACK);   // EQ
        init_pair(5, COLOR_CYAN, COLOR_BLACK);    // LineNo / Border
        init_pair(6, COLOR_WHITE, COLOR_BLUE);    // Header / Footer
    }

    int half_w = COLS / 2;
    int body_h = LINES - 3;
    if (body_h < 1) body_h = 1;

    WINDOW *w_left  = newwin(body_h, half_w, 2, 0);
    WINDOW *w_right = newwin(body_h, COLS - half_w, 2, half_w);
    if (!w_left || !w_right) {
        if (w_left) delwin(w_left);
        if (w_right) delwin(w_right);
        endwin();
        free_diff_result(&dr);
        return 4;
    }

    int *vis = (int *)malloc((size_t)(dr.n_rows ? dr.n_rows : 1) * sizeof(int));
    if (!vis) {
        delwin(w_left); delwin(w_right); endwin(); free_diff_result(&dr);
        return 5;
    }

    bool diff_only = false;
    int n_vis = build_visible_list(&dr, diff_only, vis);
    int top = 0;
    int xoff = 0;
    int cur_hunk = 0;

    for (;;) {
        int max_top = n_vis - body_h;
        if (max_top < 0) max_top = 0;
        if (top > max_top) top = max_top;
        if (top < 0) top = 0;

        // 1. ヘッダ (row 0)
        werase(stdscr);
        attrset(COLOR_PAIR(6) | A_BOLD);
        mvhline(0, 0, ' ', COLS);
        mvprintw(0, 1, "vdiff  =%d ~%d +%d -%d  hunks:%d%s%s%s",
                 dr.n_eq, dr.n_mod, dr.n_add, dr.n_del, dr.n_hunks,
                 diff_only ? " [DIFF]" : "",
                 ign_case ? " [-i]" : "",
                 ign_space ? " [-w]" : "");
        if (xoff > 0) mvprintw(0, COLS - 10, "col:+%-4d", xoff);

        // 2. ファイル名バー (row 1)
        attrset(COLOR_PAIR(5) | A_BOLD | A_UNDERLINE);
        mvhline(1, 0, ' ', COLS);
        mvprintw(1, 1, "L: %-35.35s", f1);
        mvprintw(1, half_w + 1, "R: %-35.35s", f2);
        attrset(A_NORMAL);

        // 3. 左右ペイン描画
        werase(w_left);
        werase(w_right);
        for (int r = 0; r < body_h; r++) {
            int vi = top + r;
            if (vi >= n_vis) {
                draw_pane_line(w_left, r, half_w, 0, '~', NULL, 0, A_NORMAL, false, 0, 0, A_NORMAL);
                draw_pane_line(w_right, r, COLS - half_w, 0, '~', NULL, 0, A_NORMAL, false, 0, 0, A_NORMAL);
                continue;
            }
            const diff_row_t *drw = &dr.rows[vis[vi]];
            const vline_t *la = (drw->l_idx >= 0) ? &fa->lines[drw->l_idx] : NULL;
            const vline_t *lb = (drw->r_idx >= 0) ? &fb->lines[drw->r_idx] : NULL;

            if (drw->kind == ROW_EQ) {
                draw_pane_line(w_left, r, half_w, drw->l_idx + 1, ' ', la, xoff,
                               COLOR_PAIR(4), false, 0, 0, A_NORMAL);
                draw_pane_line(w_right, r, COLS - half_w, drw->r_idx + 1, ' ', lb, xoff,
                               COLOR_PAIR(4), false, 0, 0, A_NORMAL);
            } else if (drw->kind == ROW_DEL) {
                draw_pane_line(w_left, r, half_w, drw->l_idx + 1, '-', la, xoff,
                               COLOR_PAIR(1) | A_BOLD, false, 0, 0, A_NORMAL);
                draw_pane_line(w_right, r, COLS - half_w, 0, '.', NULL, 0,
                               COLOR_PAIR(5), false, 0, 0, A_NORMAL);
            } else if (drw->kind == ROW_ADD) {
                draw_pane_line(w_left, r, half_w, 0, '.', NULL, 0,
                               COLOR_PAIR(5), false, 0, 0, A_NORMAL);
                draw_pane_line(w_right, r, COLS - half_w, drw->r_idx + 1, '+', lb, xoff,
                               COLOR_PAIR(2) | A_BOLD, false, 0, 0, A_NORMAL);
            } else {
                size_t a0 = 0, a1 = 0, b0 = 0, b1 = 0;
                if (la && lb) inline_diff_span(la, lb, ign_case, &a0, &a1, &b0, &b1);
                draw_pane_line(w_left, r, half_w, drw->l_idx + 1, '~', la, xoff,
                               COLOR_PAIR(3), true, a0, a1, COLOR_PAIR(1) | A_REVERSE | A_BOLD);
                draw_pane_line(w_right, r, COLS - half_w, drw->r_idx + 1, '~', lb, xoff,
                               COLOR_PAIR(3), true, b0, b1, COLOR_PAIR(2) | A_REVERSE | A_BOLD);
            }
        }

        // 1px セル属性枠（文字を潰さず左右ペインを明確に分離）
        wattrset(w_left, COLOR_PAIR(5));
        sg_box_lines(w_left);
        wattrset(w_right, COLOR_PAIR(5));
        sg_box_lines(w_right);
        wattrset(w_left, A_NORMAL);
        wattrset(w_right, A_NORMAL);

        // 4. フッタ (row LINES-1)
        attrset(COLOR_PAIR(6) | A_REVERSE);
        mvhline(LINES - 1, 0, ' ', COLS);
        mvprintw(LINES - 1, 1,
                 "Row %d/%d  [j/k]Scr [n/p]Hunk [h/l]HScr [d]Diff [i/w]Ign [q]Quit",
                 n_vis ? (top + 1) : 0, n_vis);
        attrset(A_NORMAL);

        wnoutrefresh(stdscr);
        wnoutrefresh(w_left);
        wnoutrefresh(w_right);
        doupdate();

        if (selftest) {
            napms(150);
            break;
        }

        int ch = getch();
        if (ch == ERR || ch == 'q' || ch == 'Q' || ch == 27 || ch == KEY_PAD_B) break;

        if (ch == 'j' || ch == KEY_DOWN || ch == '\n' || ch == KEY_PAD_DOWN) {
            if (top < max_top) top++;
        } else if (ch == 'k' || ch == KEY_UP || ch == KEY_PAD_UP) {
            if (top > 0) top--;
        } else if (ch == ' ' || ch == KEY_NPAGE || ch == 'f' || ch == KEY_PAD_R) {
            top += body_h;
        } else if (ch == 'b' || ch == KEY_PPAGE || ch == KEY_PAD_L) {
            top -= body_h;
        } else if (ch == 'g' || ch == KEY_HOME) {
            top = 0;
        } else if (ch == 'G' || ch == KEY_END) {
            top = max_top;
        } else if (ch == 'l' || ch == KEY_RIGHT || ch == KEY_PAD_RIGHT) {
            xoff += 4;
        } else if (ch == 'h' || ch == KEY_LEFT || ch == KEY_PAD_LEFT) {
            xoff -= 4;
            if (xoff < 0) xoff = 0;
        } else if (ch == 'n' || ch == KEY_PAD_A) {
            if (dr.n_hunks > 0) {
                if (cur_hunk >= dr.n_hunks) cur_hunk = 0;
                int target_row = dr.hunks[cur_hunk];
                cur_hunk = (cur_hunk + 1) % dr.n_hunks;
                for (int vi = 0; vi < n_vis; vi++) {
                    if (vis[vi] >= target_row) { top = vi; break; }
                }
            }
        } else if (ch == 'p' || ch == 'N' || ch == KEY_PAD_X) {
            if (dr.n_hunks > 0) {
                cur_hunk = (cur_hunk + dr.n_hunks - 1) % dr.n_hunks;
                int target_row = dr.hunks[cur_hunk];
                for (int vi = 0; vi < n_vis; vi++) {
                    if (vis[vi] >= target_row) { top = vi; break; }
                }
            }
        } else if (ch == 'd' || ch == 'D') {
            diff_only = !diff_only;
            n_vis = build_visible_list(&dr, diff_only, vis);
            top = 0;
        } else if (ch == 'i' || ch == 'I' || ch == 'w' || ch == 'W') {
            if (ch == 'i' || ch == 'I') ign_case = !ign_case;
            else ign_space = !ign_space;
            free_diff_result(&dr);
            if (!compute_diff(fa, fb, ign_case, ign_space, &dr)) break;
            int *nvis = (int *)realloc(vis, (size_t)(dr.n_rows ? dr.n_rows : 1) * sizeof(int));
            if (nvis) vis = nvis;
            n_vis = build_visible_list(&dr, diff_only, vis);
            top = 0;
            cur_hunk = 0;
        } else if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) == OK) {
                if (ev.bstate & BUTTON4_PRESSED) top -= 3;
                else if (ev.bstate & BUTTON5_PRESSED) top += 3;
            }
        }
    }

    int eq = dr.n_eq, mod = dr.n_mod, add = dr.n_add, del = dr.n_del;
    free(vis);
    delwin(w_left);
    delwin(w_right);
    endwin();
    free_diff_result(&dr);

    if (selftest) {
        vd_printf("vdiff: selftest OK (same=%d mod=%d add=%d del=%d)\n", eq, mod, add, del);
    }
    return 0;
}

static int vdiff_main_impl(int argc, char **argv) {
    bool ign_case = false;
    bool ign_space = false;
    bool unified = false;
    bool selftest = false;
    const char *files[2] = {NULL, NULL};
    int nf = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!a) continue;
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            vd_puts("Usage: vdiff [OPTIONS] FILE1 FILE2\n"
                    "  -i, --ignore-case        Ignore case differences\n"
                    "  -w, --ignore-all-space   Ignore whitespace differences\n"
                    "  -u, --unified            Print unified diff to terminal\n"
                    "  --selftest               Render one frame and exit 0\n");
            return 0;
        }
        if (strcmp(a, "-i") == 0 || strcmp(a, "--ignore-case") == 0) ign_case = true;
        else if (strcmp(a, "-w") == 0 || strcmp(a, "--ignore-all-space") == 0) ign_space = true;
        else if (strcmp(a, "-u") == 0 || strcmp(a, "--unified") == 0) unified = true;
        else if (strcmp(a, "--selftest") == 0) selftest = true;
        else if (a[0] == '-' && a[1] != '\0') {
            vd_errf("vdiff: unknown option: %s\n", a);
            return 2;
        } else if (nf < 2) {
            files[nf++] = a;
        }
    }

    if (nf < 2) {
        vd_errf("Usage: vdiff [OPTIONS] FILE1 FILE2\n");
        return 2;
    }

    vfile_t fa, fb;
    if (!load_vfile(files[0], &fa)) {
        vd_errf("vdiff: cannot open '%s'\n", files[0]);
        return 2;
    }
    if (!load_vfile(files[1], &fb)) {
        free_vfile(&fa);
        vd_errf("vdiff: cannot open '%s'\n", files[1]);
        return 2;
    }

    int rc = 0;
    if (unified) {
        diff_result_t dr;
        if (compute_diff(&fa, &fb, ign_case, ign_space, &dr)) {
            print_unified(files[0], files[1], &fa, &fb, &dr);
            rc = (dr.n_mod + dr.n_add + dr.n_del > 0) ? 1 : 0;
            free_diff_result(&dr);
        } else {
            rc = 2;
        }
    } else {
        rc = run_vdiff_ui(files[0], files[1], &fa, &fb, ign_case, ign_space, selftest);
    }

    free_vfile(&fa);
    free_vfile(&fb);
    return rc;
}

#ifndef VDIFF_HOST_TEST
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return vdiff_main_impl(argc, argv);
}
#else
int main(int argc, char **argv) {
    return vdiff_main_impl(argc, argv);
}
#endif
