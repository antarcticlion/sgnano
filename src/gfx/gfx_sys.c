// gfx のファームのつなぎ（2026-11-13）。gfx_sys.h の説明を先に。
// 確保は PSRAM のキャッシュの窓（音楽の口と同じ作法: pmem_alloc の 0x15... を取り、行を捨てて 0x11... を渡す。返すときは
// 書き戻して捨てる）。描く・読み込むのは言語・SGX のタスクなので、コードはフラッシュでよい（ld/placement.cmake）。
#include "gfx/gfx_sys.h"
#include "gfx/gfx_int.h"

#include <stdio.h>
#include <string.h>

#include "app/strclip.h"

#include "ruby/rbfs.h"
#include "ruby/rbmach.h"

#ifdef SGNANO_HOST_TEST // ホストの Ruby の試し（scripts/test_mruby.py）: malloc で、後ろのページは無い
#include <stdlib.h>
static void *g_alloc(uint32_t n) {
    return malloc(n);
}
static void g_free(void *p) {
    free(p);
}
static uint8_t *bm8_back_page(void) {
    return NULL;
}
static int sgx_current_program_id(void) {
    return -1;
}
#else
#include "hardware/xip_cache.h"
#include "mem/vmem.h"
#include "video/vga.h"
#include "psram/psram.h"
#include "sgx/sgx.h"
#include "video/bitmap8.h"

// ---- 確保（PSRAM のキャッシュの窓） ----
#define GC_MAGIC 0x58464755u
static uintptr_t c_off(const void *c) {
    return (((uintptr_t)c - XIP_BASE));
}
static uint32_t c_lines(uint32_t n) {
    return ((((n + XIP_CACHE_LINE_SIZE) - 1u) &
             (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
}
static void *g_alloc(uint32_t n) {
    uint32_t *u = pmem_alloc((n + 8u), 8, VMEM_PLANE, "gfx");
    if ((!u))
        return NULL;
    u[0] = GC_MAGIC;
    u[1] = n;
    void *c = (void *)(((uintptr_t)u - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE);
    xip_cache_invalidate_range(c_off(c), c_lines((n + 8u)));
    return (((uint8_t *)c + 8u));
}
static void g_free(void *p) {
    if ((!p))
        return;
    uint32_t *c = (uint32_t *)((uint8_t *)p - 8u);
    const uint32_t n = ((c[1] + 8u));
    xip_cache_clean_range(c_off(c), c_lines(n));
    xip_cache_invalidate_range(c_off(c), c_lines(n));
    pmem_free(
        (void *)(((uintptr_t)c - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE));
}
#endif
void gfx_sys_init(void) {
    gfx_set_alloc(g_alloc, g_free);
}

// ---- 描く先 ----
typedef struct {
    gfx_dc_t dc;
    gfx_font_t font;
    bool ready;
    int owner;
    gfx_image_t *im;
    gfx_ttf_t *ttf; // ファイルから読んだフォント（NULL = ROM / 8x8）
    rbfs_ra_t *ra;  // そのファイルの読み出し（ttf と対で持つ）
    uint8_t *ivs;   // インストールで作った異体字の索引（ttf が借りる）
    char path[300]; // 開いているフォントの絶対パス（同じなら大きさだけ替える）
    char name[260]; // 呼び手が渡した名前（同じなら Fonts.cfg を読み直さない）
    gfx_ttf_t *fb_ttf; // 予備のフォント（主に無い字をここから描く）
    rbfs_ra_t *fb_ra;
    uint8_t *fb_ivs;
    char fb_path[300];
    // 直前に開いていたフォント。ipa_mj と ipa_gothic を行き来するときの
    // USB からの読み直し（1 回 1〜2 秒）を避ける（2026-12-04）。
    gfx_ttf_t *ttf_prev;
    rbfs_ra_t *ra_prev;
    uint8_t *ivs_prev;
    char path_prev[300];
    char name_prev[260];
} tgt_t;
// 状態の表とビットマップのパレットの写しは PSRAM（初めて使うときに取る。SRAM に置くと 8KB 増え、ローレゾ面が取れなくなる）
typedef struct {
    tgt_t t[GFX_T_IMAGE0 + GFX_IMAGES];
    uint16_t bm_pal[256];
} sys_t;
static sys_t *G;
#define T (G->t)
#define bm_pal (G->bm_pal)
static bool need(void) {
    if (G)
        return true;
    G = g_alloc(sizeof *G);
    if (G)
        memset(G, 0, sizeof *G);
    return ((G != NULL));
}

int gfx_sys_current_owner(void) {
    const int id = sgx_current_program_id();
    return (((id >= 0) ? id : -2));
}

static bool fill_surface(int target, gfx_surface_t *s) {
    memset(s, 0, sizeof *s);
    if ((!need()))
        return false;
    s->r_shift = 0;
    s->g_shift = 5;
    s->b_shift = 10; // sgnano のネイティブの画素（R が下位）
    if ((target == GFX_T_FB)) {
        const int bits = rbm_fb_bits();
        s->base = (uint8_t *)(void *)rbm_fb();
        if ((!s->base))
            return false;
        s->w = RBM_W;
        s->h = RBM_H;
        s->fmt =
            (((bits == 8) ? GFX_FMT_CLUT8
                          : ((bits == 4) ? GFX_FMT_CLUT4 : GFX_FMT_RGB555)));
        s->stride =
            (((bits == 8) ? RBM_W : ((bits == 4) ? (RBM_W / 2) : (RBM_W * 2))));
        s->palette = rbm_fb_palette_table();
        s->palette_n = (((bits == 4) ? 16u : 256u));
        return true;
    }
    if (((target == GFX_T_BM) || (target == GFX_T_BM_BACK))) {
        uint8_t *v = (((target == GFX_T_BM) ? rbm_bm8() : bm8_back_page()));
        if ((!v))
            return false;
        for (unsigned i = 0; (i < 256u); (i++))
            bm_pal[i] = rbm_bm8_palette_get((int)i);
        s->base = v;
        s->w = RBM_BM_W;
        s->h = RBM_BM_H;
        s->stride = RBM_BM_W;
        s->fmt = GFX_FMT_CLUT8;
        s->palette = bm_pal;
        s->palette_n = 256u;
        return true;
    }
    if ((((target >= GFX_T_IMAGE0) && (target < (GFX_T_IMAGE0 + GFX_IMAGES))) &&
         T[target].im)) {
        *s = T[target].im->s;
        return true;
    }
    return false;
}
gfx_dc_t *gfx_sys_dc(int target) {
    if (((target < 0) || (target >= (GFX_T_IMAGE0 + GFX_IMAGES))))
        return NULL;
    gfx_surface_t s;
    if ((!fill_surface(target, (&s))))
        return NULL;
    tgt_t *t = (&T[target]);
    if ((!t->ready)) {
        gfx_dc_init((&t->dc), (&s));
        gfx_font_init((&t->font), (&gfx_font_rom), 16, GFX_FW_NORMAL, 0, 0);
        gfx_set_font((&t->dc), (&t->font));
        t->ready = true;
        if ((target < GFX_T_IMAGE0))
            t->owner = gfx_sys_current_owner();
    } else {
        const uint8_t old = t->dc.s.fmt;
        gfx_dc_set_surface((&t->dc), (&s));
        if ((old !=
             s.fmt)) { // 形式が変わった（モードを替えた）: 色の値の意味が変わるので既定の色へ
            const uint32_t m = gfx_fmt_mask((&s));
            t->dc.pen_color &= m;
            t->dc.brush_color &= m;
            t->dc.bk_color &= m;
            t->dc.text_color &= m;
            t->dc.text_outline_color &= m; // 監査・低
            t->dc.text_shadow_color &= m;
        }
    }
    return (&t->dc);
}
const gfx_surface_t *gfx_sys_surface(int target) {
    gfx_dc_t *dc = gfx_sys_dc(target);
    return ((dc ? (&dc->s) : NULL));
}
// いま読み込んでいる TrueType のフォント（PDF のグリフ番号・サブセット用）
gfx_ttf_t *gfx_sys_ttf(int target) {
    if ((!G))
        return NULL; // まだ何も描いていない（状態の表が無い。2026-12-04、監査 H7）
    if (((target < 0) || (target >= (GFX_T_IMAGE0 + GFX_IMAGES))))
        return NULL;
    return T[target].ttf;
}
static void font_slot_free(gfx_ttf_t **ttf, rbfs_ra_t **ra, uint8_t **ivs,
                           char *path, char *name) {
#ifdef SGNANO_HOST_TEST
    *ttf = NULL;
    *ra = NULL;
#else
    gfx_ttf_free((*ttf));
    *ttf = NULL;
    if ((*ra)) {
        rbfs_ra_close((*ra));
        g_free((*ra));
        *ra = NULL;
    }
#endif
    if ((*ivs)) {
        g_free((*ivs));
        *ivs = NULL;
    }
    path[0] = 0;
    name[0] = 0;
}
static void font_file_free(tgt_t *t) {
    if ((!t))
        return;
    font_slot_free((&t->ttf), (&t->ra), (&t->ivs), t->path, t->name);
    font_slot_free((&t->ttf_prev), (&t->ra_prev), (&t->ivs_prev), t->path_prev,
                   t->name_prev);
}
static void font_swap_prev(tgt_t *t) {
    gfx_ttf_t *ttf = t->ttf;
    t->ttf = t->ttf_prev;
    t->ttf_prev = ttf;
    rbfs_ra_t *ra = t->ra;
    t->ra = t->ra_prev;
    t->ra_prev = ra;
    uint8_t *ivs = t->ivs;
    t->ivs = t->ivs_prev;
    t->ivs_prev = ivs;
    char tp[300];
    memcpy(tp, t->path, sizeof tp);
    memcpy(t->path, t->path_prev, sizeof t->path);
    memcpy(t->path_prev, tp, sizeof t->path_prev);
    char tn[260];
    memcpy(tn, t->name, sizeof tn);
    memcpy(t->name, t->name_prev, sizeof t->name);
    memcpy(t->name_prev, tn, sizeof t->name_prev);
}
// いまのフォントを「直前」へ移す（socket は空にする）。開き直しに失敗しても戻せる。
static void font_demote(tgt_t *t) {
    font_slot_free((&t->ttf_prev), (&t->ra_prev), (&t->ivs_prev), t->path_prev,
                   t->name_prev);
    t->ttf_prev = t->ttf;
    if (t->ttf_prev) // 予備はこのあと返すことがあるので、控えのフォントから外す（ぶら下がり。監査・低）
        gfx_ttf_set_fallback(t->ttf_prev, NULL);
    t->ra_prev = t->ra;
    t->ivs_prev = t->ivs;
    memcpy(t->path_prev, t->path, sizeof t->path_prev);
    memcpy(t->name_prev, t->name, sizeof t->name_prev);
    t->ttf = NULL;
    t->ra = NULL;
    t->ivs = NULL;
    t->path[0] = 0;
    t->name[0] = 0;
}

#ifdef SGNANO_HOST_TEST
static void font_fallback_free(tgt_t *t) {
    (void)t;
}
#else
static void font_fallback_free(tgt_t *t); // 実体は下（予備を返す）
#endif

void gfx_sys_reset(int target) {
    if ((((!G) || (target < 0)) || (target >= (GFX_T_IMAGE0 + GFX_IMAGES))))
        return;
    tgt_t *t = (&T[target]);
    if (t->ready)
        gfx_dc_release((&t->dc));
    font_file_free(t);
    font_fallback_free(t);
    t->ready = false;
}
void gfx_sys_font(int target, unsigned face, int32_t height, unsigned weight,
                  unsigned flags, unsigned escapement) {
    gfx_dc_t *dc = gfx_sys_dc(target);
    if ((!dc))
        return;
    tgt_t *t = (&T[target]);
    font_file_free(t); // ROM / 8x8 に戻すときは、ファイルのフォントを返す
    font_fallback_free(t); // 予備も返す（返し忘れていた。監査・低）
    gfx_font_init((&t->font),
                  ((face == GFX_FONT_8X8) ? (&gfx_font_8x8) : (&gfx_font_rom)),
                  height, weight, flags, escapement);
    gfx_set_font(dc, (&t->font));
}

#ifndef SGNANO_HOST_TEST
#define FONT_CFG_PATH "S:/SystemSettings/Fonts.cfg"
#define FONT_CFG_DIRS 4u
#define FONT_CFG_LEN 160u

static bool font_file_exists(const char *path) {
    bool dir = false;
    uint32_t size = 0;
    return (((((path && path[0]) &&
             (!rbfs_stat(path, (&dir), (&size)))) && (!dir)) && size));
}

static void trim_line(char **pp) {
    char *p = (*pp);
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    char *e = ((p + strlen(p)));
    while (((e > p) && (((e[-1] == ' ') || (e[-1] == '\t')) ||
                        (e[-1] == '\r'))))
        e--;
    *e = 0;
    *pp = p;
}

// ---- Fonts.cfg（S:/SystemSettings/Fonts.cfg）----
// 読むのは 1 か所にまとめる。S: を読む間は FB を隠し、受け場は PSRAM に取る
// （アプリのスタックは小さく、2KB を積むと STKOF になる。2026-12-02）。
typedef void (*font_cfg_visit_fn)(const char *key, const char *val, void *ctx);

static uint8_t *cfg_cache;
static uint32_t cfg_cache_len, cfg_cache_mtime;
static bool cfg_cache_valid;

// 設定を書き換えた側（インストーラ・設定）が呼ぶ。次の読みで読み直す
void gfx_sys_font_cfg_reload(void) {
    if ((cfg_cache))
        g_free(cfg_cache);
    cfg_cache = NULL;
    cfg_cache_len = 0;
    cfg_cache_valid = false;
}

// 変更（mtime・大きさ）が無ければ前回の写しを使う。読むときだけ hide_fb。
static const uint8_t *font_cfg_data(uint32_t *len, bool hide_fb) {
    rbfs_st_t st;
    if (((rbfs_stat_ex(FONT_CFG_PATH, (&st)) != RBFS_OK) || (st.is_dir))) {
        if ((cfg_cache_valid))
            gfx_sys_font_cfg_reload();
        return NULL;
    }
    if ((((cfg_cache_valid) && (st.size == cfg_cache_len)) &&
        (st.mtime == cfg_cache_mtime))) {
        *len = cfg_cache_len;
        return cfg_cache;
    }
    if (((!st.size) || (st.size >= 2048u))) {
        // 大きさがおかしいときは古い写しも捨てる（前の中身を使い続けていた。監査・低）
        if ((cfg_cache_valid))
            gfx_sys_font_cfg_reload();
        return NULL;
    }
    uint8_t *buf = g_alloc(2048u);
    if ((!buf))
        return NULL;
    // インストーラのときだけ FB を隠す。フォントの解決では隠さない
    // （1 ページ目でフォントを替えるたびに画面が消える。2026-12-02）
    const bool fb = (((hide_fb) && vga_fb_visible()));
    if (fb)
        vga_set_fb_visible(false);
    uint32_t got = 0;
    rbfs_err_t e = rbfs_read(FONT_CFG_PATH, buf, st.size, (&got));
    if (fb)
        vga_set_fb_visible(true);
    if (((e) || (got != st.size))) {
        g_free(buf);
        return NULL;
    }
    buf[got] = 0;
    gfx_sys_font_cfg_reload();
    cfg_cache = buf;
    cfg_cache_len = got;
    cfg_cache_mtime = st.mtime;
    cfg_cache_valid = true;
    *len = got;
    return cfg_cache;
}

static void font_cfg_scan(font_cfg_visit_fn visit, void *ctx, bool hide_fb) {
    if ((!visit))
        return;
    uint32_t len = 0;
    const uint8_t *data = font_cfg_data((&len), hide_fb);
    if ((!data))
        return;
    uint8_t *buf = g_alloc((len + 1u));
    if ((!buf))
        return;
    memcpy(buf, data, (size_t)len);
    buf[len] = 0;
    char *p = (char *)buf;
    while ((p && (*p))) {
        char *line = p;
        char *nl = strchr(p, '\n');
        if (nl) {
            *nl = 0;
            p = ((nl + 1));
        } else
            p = NULL;
        trim_line((&line));
        if (((!line[0]) || (line[0] == '#')))
            continue;
        char *eq = strchr(line, '=');
        if ((!eq))
            continue;
        *eq = 0;
        char *key = line, *val = ((eq + 1));
        trim_line((&key));
        trim_line((&val));
        if (((!key[0]) || (!val[0])))
            continue;
        visit(key, val, ctx);
    }
    g_free(buf);
}

// 名前（フォントのファイル名）→ 絶対パス。dir= と 名前= を見る。
typedef struct {
    char dirs[FONT_CFG_DIRS][FONT_CFG_LEN];
    unsigned nd;
    const char *name;
    char *out;
    unsigned n;
    bool hit;
} resolve_t;

static void resolve_visit(const char *key, const char *val, void *ctx) {
    resolve_t *r = ctx;
    if ((!strcmp(key, "dir"))) {
        if ((r->nd < FONT_CFG_DIRS))
            snprintf(r->dirs[(r->nd++)], FONT_CFG_LEN, "%s", val);
        return;
    }
    if (((!r->hit) && (!strcmp(key, r->name)))) {
        snprintf(r->out, r->n, "%s", val);
        r->hit = true;
    }
}

static bool font_cfg_resolve(const char *name, char *out, unsigned n) {
    if (((!name) || (!name[0])))
        return false;
    const bool absolute =
        (((((name[0] >= 'A') && (name[0] <= 'Z')) ||
          ((name[0] >= 'a') && (name[0] <= 'z'))) &&
         (name[1] == ':')));
    if ((absolute)) {
        snprintf(out, n, "%s", name);
        return true;
    }
    resolve_t *r = g_alloc(sizeof *r);
    if ((!r))
        return false;
    memset(r, 0, sizeof *r);
    r->name = name;
    r->out = out;
    r->n = n;
    font_cfg_scan(resolve_visit, r, false);
    bool ok = r->hit;
    if ((!ok))
        for (unsigned i = 0; (i < r->nd); (i++)) {
            snprintf_clip(out, n, "%s/%s", r->dirs[i], name);
            if (font_file_exists(out)) {
                ok = true;
                break;
            }
        }
    g_free(r);
    return ok;
}

// Fonts.cfg の dir=（無ければ A:/Fonts）。
typedef struct {
    char *out;
    unsigned n;
    bool hit;
} dir_t;

static void dir_visit(const char *key, const char *val, void *ctx) {
    dir_t *d = ctx;
    if (((!d->hit) && (!strcmp(key, "dir")))) {
        snprintf_clip(d->out, d->n, "%s", val);
        d->hit = true;
    }
}

bool gfx_sys_font_dir(char *out, unsigned n) {
    if (((!out) || (n < 3u)))
        return false;
    snprintf_clip(out, n, "A:/Fonts"); // 設定が無いときの置き場
    dir_t d = {out, n, false};
    font_cfg_scan(dir_visit, (&d), true);
    return true;
}

static bool font_read(void *ctx, uint32_t off, void *dst, uint32_t len) {
    rbfs_ra_t *ra = ctx;
    const int e = rbfs_ra_read(ra, off, (uint8_t *)dst, len);
    if ((e != RBFS_OK)) // 切り分けのため、読めなかった所を残す（2026-12-05）
        printf("[gfx] font read off=%lu len=%lu: rbfs %d\n", (unsigned long)off,
               (unsigned long)len, e);
    return ((e == RBFS_OK));
}

// ---- 予備のフォント（Fonts.cfg の fallback=、描く先ごと）----
static void font_fallback_free(tgt_t *t) {
    gfx_ttf_free(t->fb_ttf);
    t->fb_ttf = NULL;
    if (t->fb_ra) {
        rbfs_ra_close(t->fb_ra);
        g_free(t->fb_ra);
        t->fb_ra = NULL;
    }
    if (t->fb_ivs) {
        g_free(t->fb_ivs);
        t->fb_ivs = NULL;
    }
    t->fb_path[0] = 0;
}

// Fonts.cfg の fallback= を読む。無ければ空。
typedef struct {
    char *out;
    unsigned n;
    bool hit;
} fb_cfg_t;

static void fallback_visit(const char *key, const char *val, void *ctx) {
    fb_cfg_t *f = ctx;
    if (((!f->hit) && (!strcmp(key, "fallback")))) {
        snprintf_clip(f->out, f->n, "%s", val);
        f->hit = true;
    }
}

static void font_cfg_fallback(char *out, unsigned n) {
    out[0] = 0;
    fb_cfg_t f = {out, n, false};
    font_cfg_scan(fallback_visit, (&f), false);
}

static void font_face_split(const char *in, char *out, unsigned n,
                            unsigned *face);

// 予備のフォントを（変わっていれば）開く。索引が無い・読めないときは予備なし。
static void font_fallback_ensure(tgt_t *t) {
    char path[300];
    font_cfg_fallback(path, sizeof path);
    char real[300];
    unsigned face = 0;
    font_face_split(path, real, sizeof real, (&face));
    if ((!path[0])) {
        if (t->fb_ttf)
            font_fallback_free(t);
        return;
    }
    if (((t->fb_ttf) && (!strcmp(t->fb_path, path))))
        return;
    font_fallback_free(t);
    if ((!font_file_exists(real)))
        return;
    rbfs_st_t st;
    if ((rbfs_stat_ex(real, (&st)) != RBFS_OK))
        return;
    char side[304];
    if ((face))
        snprintf_clip(side, sizeof side, "%s.%u.ivs", real, face);
    else
        snprintf_clip(side, sizeof side, "%s.ivs", real);
    bool sdir = false;
    uint32_t ssize = 0;
    if (((((rbfs_stat(side, (&sdir), (&ssize)) != RBFS_OK) || sdir) ||
        (ssize < GFX_IVS_HEADER)) || (ssize > ((4u * 1024u) * 1024u))))
        return;
    rbfs_ra_t *ra = g_alloc(sizeof *ra);
    if ((!ra))
        return;
    if ((rbfs_ra_open_psram(real, ra) != RBFS_OK)) {
        g_free(ra);
        return;
    }
    gfx_ttf_t *ttf = gfx_ttf_new_paged_face(font_read, ra, ra->size, face);
    if ((!ttf)) {
        rbfs_ra_close(ra);
        g_free(ra);
        return;
    }
    uint8_t *ivs = g_alloc(ssize);
    uint32_t got = 0;
    if ((((!ivs) || (rbfs_read(side, ivs, ssize, (&got)) != RBFS_OK)) ||
        ((got != ssize) ||
         (!gfx_ttf_ivs_set(ttf, ivs, ssize, ra->size, st.mtime))))) {
        if (ivs)
            g_free(ivs);
        gfx_ttf_free(ttf);
        rbfs_ra_close(ra);
        g_free(ra);
        return;
    }
    t->fb_ttf = ttf;
    t->fb_ra = ra;
    t->fb_ivs = ivs;
    snprintf_clip(t->fb_path, sizeof t->fb_path, "%s", path);
    printf("[font] fallback %s\n", path);
}

// 主に無い字を描くときに、そのとき初めて予備を読む（2026-12-02）
static void font_fallback_load_for(gfx_ttf_t *ttf, void *ctx) {
    tgt_t *t = ctx;
    font_fallback_ensure(t);
    gfx_ttf_set_fallback(ttf, t->fb_ttf);
}

// 失敗の理由を残す（最初の読み込みが失敗する原因の調査。2026-12-03）
extern int gfx_ttf_fail_line;
static void font_open_log(const char *use, unsigned attempt, int rc,
                          const char *msg) {
    printf("[gfx] font open %s attempt %u: rc=%d (%s) ttf line %d, psram free %lu largest %lu\n",
           use, attempt, rc, msg, gfx_ttf_fail_line,
           (unsigned long)pmem_free_total(), (unsigned long)pmem_free_largest());
}

// "path#N" の末尾の face（0..63）を分ける。face が 0 なら ".ivs"、
// 1 以上なら "<path>.<N>.ivs" を索引に使う。
static void font_face_split(const char *in, char *out, unsigned n,
                            unsigned *face) {
    unsigned f = 0;
    bool valid = false;
    const char *hash = NULL;
    if (in) {
        for (const char *p = in; (*p); (p++))
            if (((*p) == '#'))
                hash = p;
        if ((hash && hash[1])) {
            unsigned v = 0;
            bool ok = true;
            for (const char *p = (hash + 1); (*p); (p++)) {
                if ((((*p) < '0') || ((*p) > '9'))) {
                    ok = false;
                    break;
                }
                v = (((v * 10u) + (unsigned)((*p) - '0')));
                if ((v > 63u)) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                f = v;
                valid = true;
            }
        }
    }
    if (valid) {
        const unsigned len = (unsigned)(hash - in);
        snprintf(out, n, "%.*s", (int)len, in);
    } else
        snprintf(out, n, "%s", (in ? in : ""));
    if (face)
        *face = f;
}

// インストール済みのフォントを開く。失敗したら一度だけやり直す
// （モードを替えた直後の最初の読み込みが失敗することがあった。2026-12-02）。
// 古いフォントと予備は先に返してから読む（同時に持つ量を減らす）。
// 成功したら t に ttf / ra / ivs を入れ、0 を返す。
static int font_open_installed(tgt_t *t, gfx_dc_t *dc, const char *use,
                               const char **why) {
    font_demote(t); // 開き直しに失敗しても、前のフォントへ戻せるように残す
    font_fallback_free(t);
    char path[300];
    unsigned face = 0;
    font_face_split(use, path, sizeof path, (&face));
    // 古いフォントを返したあと、DC が古い ttf を指したままにならないよう ROM に戻す
    gfx_font_init((&t->font), (&gfx_font_rom), 16, GFX_FW_NORMAL, 0, 0);
    gfx_set_font(dc, (&t->font));
    int rc = -2;
    const char *msg = "cannot read the font";
    for (unsigned attempt = 0; (attempt < 2u); (attempt++)) {
        rbfs_ra_t *ra = g_alloc(sizeof *ra);
        if ((!ra)) {
            rc = -1;
            msg = "not enough memory";
            font_open_log(use, (attempt + 1u), rc, msg);
            continue;
        }
        if ((rbfs_ra_open_psram(path, ra) != RBFS_OK)) {
            g_free(ra);
            rc = -3;
            msg = "cannot open the file";
            font_open_log(use, (attempt + 1u), rc, msg);
            continue;
        }
        gfx_ttf_t *ttf =
            gfx_ttf_new_paged_face(font_read, ra, ra->size, face);
        if ((!ttf)) {
            rbfs_ra_close(ra);
            g_free(ra);
            rc = -2;
            msg = "cannot read the font";
            font_open_log(use, (attempt + 1u), rc, msg);
            continue;
        }
        // インストールで作った索引（<フォント>.ivs）が無いフォントは使わない。
        // 索引が「0 件」でも、インストールを済ませた印として使える（2026-12-01 ユーザー指示）。
        char side[300];
        if ((face))
            snprintf_clip(side, sizeof side, "%s.%u.ivs", path, face);
        else
            snprintf_clip(side, sizeof side, "%s.ivs", path);
        // パスが長くて切れたら「.ivs」で終わらない。フォントそのものを索引と読まない（監査・低）
        const size_t sl = strlen(side);
        if (((sl < 4u) || strcmp(((side + sl) - 4u), ".ivs"))) {
            gfx_ttf_free(ttf);
            rbfs_ra_close(ra);
            g_free(ra);
            rc = -3;
            msg = "the font path is too long";
            break;
        }
        bool sdir = false;
        uint32_t ssize = 0;
        rbfs_st_t fst;
        if (((((rbfs_stat_ex(path, (&fst)) != RBFS_OK) ||
              (rbfs_stat(side, (&sdir), (&ssize)) != RBFS_OK)) ||
             (sdir || (ssize < GFX_IVS_HEADER))) ||
            (ssize > ((4u * 1024u) * 1024u)))) {
            gfx_ttf_free(ttf);
            rbfs_ra_close(ra);
            g_free(ra);
            rc = -4;
            msg = "the font is not installed";
            font_open_log(use, (attempt + 1u), rc, msg);
            continue;
        }
        uint8_t *ivs = g_alloc(ssize);
        uint32_t got = 0;
        if (((((!ivs) ||
              (rbfs_read(side, ivs, ssize, (&got)) != RBFS_OK))) ||
            ((got != ssize) ||
             (!gfx_ttf_ivs_set(ttf, ivs, ssize, ra->size, fst.mtime))))) {
            if (ivs)
                g_free(ivs);
            gfx_ttf_free(ttf);
            rbfs_ra_close(ra);
            g_free(ra);
            rc = -4;
            msg = "the font is not installed";
            font_open_log(use, (attempt + 1u), rc, msg);
            continue;
        }
        t->ttf = ttf;
        t->ra = ra;
        t->ivs = ivs;
        gfx_ttf_set_fallback(ttf, NULL);
        gfx_ttf_set_fallback_source(ttf, font_fallback_load_for, t);
        return 0;
    }
    if (why)
        *why = msg;
    return rc;
}
#endif

int gfx_sys_font_file(int target, const char *abs, const char *name,
                      int32_t height, unsigned weight, unsigned flags,
                      unsigned escapement, const char **why) {
    if (why)
        *why = NULL;
    gfx_dc_t *dc = gfx_sys_dc(target);
    if ((!dc)) {
        if (why)
            *why = "no such target";
        return -1;
    }
    tgt_t *t = (&T[target]);
#ifdef SGNANO_HOST_TEST
    (void)abs;
    (void)name;
    (void)height;
    (void)weight;
    (void)flags;
    (void)escapement;
    if (why)
        *why = "not on the host";
    return -3;
#else
    // 同じ名前・同じ絶対パスなら、Fonts.cfg を読み直さずに大きさだけ替える
    if ((((t->ttf) && (t->path[0])) &&
        (((((name) && (name[0])) && (t->name[0])) && (!strcmp(t->name, name))) ||
         ((abs) && (!strcmp(t->path, abs)))))) {
        gfx_ttf_set_fallback(t->ttf, t->fb_ttf);
        gfx_ttf_set_fallback_source(t->ttf, font_fallback_load_for, t);
        gfx_ttf_init((&t->font), t->ttf, height, weight, flags, escapement);
        gfx_set_font(dc, (&t->font));
        if ((target < GFX_T_IMAGE0))
            t->owner = gfx_sys_current_owner();
        return 0;
    }
    // 直前に開いていたフォントなら、USB から読み直さずに入れ替える
    if ((((t->ttf_prev) && (t->path_prev[0])) &&
        (((((name) && (name[0])) && (t->name_prev[0])) &&
          (!strcmp(t->name_prev, name))) ||
         ((abs) && (!strcmp(t->path_prev, abs)))))) {
        font_swap_prev(t);
        gfx_ttf_set_fallback(t->ttf, t->fb_ttf);
        gfx_ttf_set_fallback_source(t->ttf, font_fallback_load_for, t);
        gfx_ttf_init((&t->font), t->ttf, height, weight, flags, escapement);
        gfx_set_font(dc, (&t->font));
        if ((target < GFX_T_IMAGE0))
            t->owner = gfx_sys_current_owner();
        return 0;
    }
    // 絶対パスの末尾 #N（TTC の face）は、ファイルの存在確認の前に外す。
    char real[300];
    unsigned face = 0;
    font_face_split(abs, real, sizeof real, (&face));
    char find[300];
    char base[260];
    const char *use = abs;
    if ((!font_file_exists(real))) {
        unsigned nface = 0;
        font_face_split(name, base, sizeof base, (&nface));
        // 【2026-12-05、監査 M2-19】Fonts.cfg の値にも「#N」（TTC の書体）が付いていることがある。
        // ファイルがあるかは #N を外して見る。名前に #N が無ければ値の #N を使う
        char fpath[300];
        unsigned vface = 0;
        bool found = font_cfg_resolve(base, find, sizeof find);
        if (found) {
            font_face_split(find, fpath, sizeof fpath, (&vface));
            found = font_file_exists(fpath);
        }
        if ((!found)) {
            if (why)
                *why = "cannot find the font file";
            return -3;
        }
        if (((!nface) && vface))
            nface = vface;
        snprintf_clip(find, sizeof find, "%s", fpath);
        if ((nface)) {
            char with[300];
            snprintf_clip(with, sizeof with, "%s#%u", find, nface);
            snprintf_clip(find, sizeof find, "%s", with);
        }
        use = find;
    }
    // 解決したパスが「直前」と同じなら入れ替える
    if ((((t->ttf_prev) && (t->path_prev[0])) &&
        (!strcmp(t->path_prev, use)))) {
        font_swap_prev(t);
        gfx_ttf_set_fallback(t->ttf, t->fb_ttf);
        gfx_ttf_set_fallback_source(t->ttf, font_fallback_load_for, t);
        gfx_ttf_init((&t->font), t->ttf, height, weight, flags, escapement);
        gfx_set_font(dc, (&t->font));
        if ((target < GFX_T_IMAGE0))
            t->owner = gfx_sys_current_owner();
        return 0;
    }
    // 同じフォントをもう一度開くときは、大きさ・太さ・飾りだけ替える
    // （46MB のフォントを大きさのたびに読み直さない。2026-12-02）
    if ((((t->ttf) && (t->path[0])) && (!strcmp(t->path, use)))) {
        gfx_ttf_set_fallback_source(t->ttf, font_fallback_load_for, t);
        gfx_ttf_init((&t->font), t->ttf, height, weight, flags, escapement);
        gfx_set_font(dc, (&t->font));
        if ((target < GFX_T_IMAGE0))
            t->owner = gfx_sys_current_owner();
        return 0;
    }
    // 古いフォントと予備を返してから、新しいフォントを読む（必要なら一度やり直す）
    const int rc = font_open_installed(t, dc, use, why);
    if ((rc))
        return rc;
    snprintf_clip(t->path, sizeof t->path, "%s", use);
    snprintf_clip(t->name, sizeof t->name, "%s", ((name) ? name : ""));
    gfx_ttf_init((&t->font), t->ttf, height, weight, flags, escapement);
    gfx_set_font(dc, (&t->font));
    if ((target < GFX_T_IMAGE0))
        t->owner = gfx_sys_current_owner();
    return 0;
#endif
}

// ---- 画像 ----
static int put_image(gfx_image_t *im) {
    if ((!im))
        return -1;
    if ((!need())) {
        gfx_image_free(im);
        return -1;
    }
    for (int i = GFX_T_IMAGE0; (i < (GFX_T_IMAGE0 + GFX_IMAGES)); (i++))
        if ((!T[i].im)) {
            memset((&T[i]), 0, sizeof T[i]);
            T[i].im = im;
            T[i].owner = gfx_sys_current_owner();
            return i;
        }
    gfx_image_free(im);
    return -1;
}
int gfx_sys_image_new(int32_t w, int32_t h, unsigned fmt) {
    if ((((((w <= 0) || (h <= 0)) || (w > 4096)) || (h > 4096)) ||
         (fmt > GFX_FMT_CLUT4)))
        return -2;
    gfx_image_t *im = gfx_image_new(w, h, fmt);
    if ((im &&
         (fmt !=
          GFX_FMT_RGB555))) { // CLUT の画像のパレットは FB の今のパレットから
        const uint16_t *p = rbm_fb_palette_table();
        if (p)
            memcpy(im->pal, p, 512);
    }
    return put_image(im);
}
int gfx_sys_image_decode(const uint8_t *data, uint32_t size, unsigned as,
                         const char **why) {
    gfx_surface_t like;
    const bool have = fill_surface(GFX_T_FB, (&like));
    const unsigned flags = (as & GFX_LOAD_NO_ORIENT);
    as &= 0xFFu;
    if ((((as == GFX_FMT_CLUT8) && have) && (like.fmt != GFX_FMT_CLUT8))) {
        like.palette = rbm_fb_palette_table();
        like.palette_n = 256u;
    }
    gfx_image_t *im = gfx_image_decode(
        data, size, ((as == GFX_FMT_CLUT8) ? GFX_FMT_CLUT8 : GFX_FMT_RGB555) | flags,
        (have ? (&like) : NULL), why);
    if ((!im))
        return -3;
    return put_image(im);
}
int gfx_sys_image_load(const char *abs, unsigned as, const char **why) {
    bool dir = false;
    uint32_t size = 0;
    if (why)
        *why = NULL;
    if (((((!abs) || rbfs_stat(abs, (&dir), (&size))) || dir) || (!size))) {
        if (why)
            *why = "cannot open the file";
        return -3;
    }
    if ((size > ((16u * 1024u) * 1024u))) {
        if (why)
            *why = "the file is too big";
        return -2;
    }
    uint8_t *buf = g_alloc(size);
    if ((!buf)) {
        if (why)
            *why = "not enough memory to read the file";
        return -1;
    }
    uint32_t got = 0;
    const rbfs_err_t e = rbfs_read(abs, buf, size, (&got));
    if ((e || (got != size))) {
        g_free(buf);
        if (why)
            *why = "cannot read the file";
        return -3;
    }
    const int id = gfx_sys_image_decode(buf, size, as, why);
    g_free(buf);
    return id;
}
// ---- 書き出し・EXIF・変形（2026-12-05）----
// 描く先 src（FB・ビットマップ・画像）の (x, y, w, h)（w・h が 0 以下なら全体）を abs へ書く。
// kind < 0 なら拡張子から。0 = できた、-2 = 引数が悪い、-1 = 置き場が無い、-3 = 書けない
int gfx_sys_image_save(int src, const char *abs, int kind, int quality, int32_t x, int32_t y,
                       int32_t w, int32_t h, const char **why) {
    if (why)
        *why = NULL;
    if (kind < 0)
        kind = gfx_save_kind_of(abs);
    if (((!abs) || (kind < 0))) {
        if (why)
            *why = "unknown image format (use .png .jpg .gif .tif .webp .bmp)";
        return -2;
    }
    const gfx_surface_t *s = gfx_sys_surface(src);
    const gfx_image_t *im = gfx_sys_image(src);
    if ((!s)) {
        if (why)
            *why = "nothing to save";
        return -2;
    }
    uint32_t len = 0;
    uint8_t *out = gfx_surface_encode(s, ((im) ? im->alpha : NULL), x, y, w, h, (unsigned)kind,
                                      quality, (&len), why);
    if ((!out))
        return -1;
    const rbfs_err_t e = rbfs_write(abs, out, len);
    gfx_free(out);
    if ((e)) {
        if (why)
            *why = "cannot write the file";
        return -3;
    }
    return 0;
}
// abs の EXIF を読む（頭の 256KB だけ。EXIF はふつう先頭にある）。0 = 読めた（無ければ out->present = 0）、
// -1 = 置き場が無い、-3 = 読めない
int gfx_sys_image_exif(const char *abs, gfx_exif_t *out) {
    bool dir = false;
    uint32_t size = 0;
    memset(out, 0, sizeof *out);
    if ((((!abs) || rbfs_stat(abs, (&dir), (&size))) || dir) || (!size))
        return -3;
#ifdef SGNANO_HOST_TEST // ホストには好きな位置から読む口が無いので全部を読む
    const uint32_t n = size;
    uint8_t *buf = g_alloc(n);
    if ((!buf))
        return -1;
    uint32_t got = 0;
    const bool ok =
        ((rbfs_read(abs, buf, size, (&got)) == RBFS_OK) && (got == size));
#else
    const bool partial = ((size > (256u * 1024u)));
    uint32_t n = ((partial ? (256u * 1024u) : size));
    uint8_t *buf = g_alloc(n);
    if ((!buf))
        return -1;
    bool ok = false;
    if ((!partial)) {
        uint32_t got = 0;
        ok = ((rbfs_read(abs, buf, size, (&got)) == RBFS_OK) && (got == size));
    } else {
        rbfs_ra_t *h = g_alloc(sizeof *h);
        if (h) {
            if ((rbfs_ra_open_psram(abs, h) == RBFS_OK)) {
                ok = ((rbfs_ra_read(h, 0, buf, n) == RBFS_OK));
                rbfs_ra_close(h);
            }
            g_free(h);
        }
    }
    if ((ok && partial)) {
        // PNG の eXIf は IDAT の後ろのことがあるので、PNG で頭に無ければ全部を読む
        gfx_exif_t t;
        if ((((!gfx_exif_parse(buf, n, (&t))) && (buf[0] == 0x89)) &&
             (size <= (16u << 20)))) {
            g_free(buf);
            buf = g_alloc(size);
            if ((!buf))
                return -1;
            uint32_t got = 0;
            ok = ((rbfs_read(abs, buf, size, (&got)) == RBFS_OK) &&
                  (got == size));
            n = size;
        }
    }
#endif
    if (ok && (!gfx_exif_parse(buf, n, out)))
        memset(out, 0, sizeof *out);
    g_free(buf);
    return ((ok) ? 0 : -3);
}
// 描く先 src を変形して新しい画像を作る。番号か負
int gfx_sys_image_xform(int src, unsigned op, int32_t a, int32_t b, int32_t c, int32_t d) {
    const gfx_surface_t *s = gfx_sys_surface(src);
    const gfx_image_t *im = gfx_sys_image(src);
    if ((!s))
        return -2;
    gfx_image_t *r = gfx_image_xform(s, ((im) ? im->alpha : NULL), op, a, b, c, d);
    if ((!r))
        return ((op <= GFX_XF_ORIENT) ? -1 : -2);
    return put_image(r);
}

gfx_image_t *gfx_sys_image(int target) {
    if ((!G))
        return NULL;
    return (
        (((target >= GFX_T_IMAGE0) && (target < (GFX_T_IMAGE0 + GFX_IMAGES)))
             ? T[target].im
             : NULL));
}
void gfx_sys_image_free(int target) {
    gfx_image_t *im = gfx_sys_image(target);
    if ((!im))
        return;
    if (T[target].ready)
        gfx_dc_release((&T[target].dc));
    font_file_free((&T[target]));
    font_fallback_free((&T[target])); // 予備のフォントも返す（以前は漏れていた。2026-12-04、監査 M9）
    // 【2026-12-04、監査 H2-11】この画像を文字のテクスチャにしている描く先から外す
    // （返したあとに文字を描くと、返した画像を読み、幅 0 で割っていた）
    for (int i = 0; (i < (GFX_T_IMAGE0 + GFX_IMAGES)); (i++))
        if ((T[i].ready && (T[i].dc.text_tex == (&im->s))))
            T[i].dc.text_tex = NULL;
    gfx_image_free(im);
    memset((&T[target]), 0, sizeof T[target]);
}
bool gfx_sys_image_size(int target, int32_t *w, int32_t *h, unsigned *fmt) {
    gfx_image_t *im = gfx_sys_image(target);
    if ((!im))
        return false;
    if (w)
        *w = im->s.w;
    if (h)
        *h = im->s.h;
    if (fmt)
        *fmt = im->s.fmt;
    return true;
}
void gfx_sys_release_owner(int owner) {
    if (((!G) || (owner == -1))) // -1 = 持ち主なし（監査 M2-15）
        return;
    for (int i = 0; (i < (GFX_T_IMAGE0 + GFX_IMAGES)); (i++)) {
        if ((i >= GFX_T_IMAGE0)) {
            if ((T[i].im && (T[i].owner == owner)))
                gfx_sys_image_free(i);
            continue;
        }
        if ((T[i].ready && (T[i].owner == owner)))
            gfx_sys_reset(
                i); // FB・ビットマップの状態は既定へ（パスの置き場も返す）
    }
}
