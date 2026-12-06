// ファイラーの壁紙読み込み・描画（2026-11-24）。説明は fwallpaper.h。
#include "filer/fwallpaper.h"
#include "filer/settings.h"
#include "filer/fview.h"
#include "app/app.h"
#include "image/png.h"
#include "mem/vmem.h"
#include "psram/psram.h"
#include "ruby/rbfs.h"
#include "ruby/rbrun.h"
#include "python/pyrun.h"
#include "video/vga.h"
#include "video/screen.h"
#include "hardware/watchdog.h"
#include "hardware/xip_cache.h"
#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

#define WP_OUT_W VGA_H_ACTIVE
#define WP_OUT_H VGA_V_ACTIVE
#define WP_FILE_MAX (3u * 1024u * 1024u) // 壁紙 PNG の最大サイズ（3MB）

static volatile bool
    wp_req; // 明示的な再描画要求（設定変更・起動ロード完了など）
static volatile bool
    wp_retry_pending; // ドライブ未接続で失敗したため、ドライブ追加時に再試行する
static bool wp_loaded_once; // 起動後の初回処理が済んだか

void fwp_request(void) {
    wp_req = true;
    wp_retry_pending = false;
}

void fwp_on_drive_change(void) {
    if (wp_retry_pending) {
        wp_req = true;
        wp_retry_pending = false;
    }
}

bool fwp_want(void) {
    if ((!app_fb_is_allocated()))
        return false;
    if (((rb_active() || py_active()) || fpng_active()))
        return false;
    if ((screen_get_mode() != SCREEN_TEXT_FB))
        return false;
    return ((wp_req || app_fb_needs_wallpaper));
}

// ---- キャッシュ窓の一時確保（fpng.c と同じ作法）----
static uint32_t round_line(uint32_t n) {
    return ((((n + XIP_CACHE_LINE_SIZE) - 1u) &
             (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
}
static void *ps_take(uint32_t bytes, const char *name) {
    const uint32_t sz = round_line(bytes);
    void *u = pmem_alloc(sz, XIP_CACHE_LINE_SIZE, VMEM_PLANE, name);
    if ((!u))
        return NULL;
    uint8_t *c =
        (uint8_t *)(((uintptr_t)u - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE);
    xip_cache_invalidate_range(((uintptr_t)c - XIP_BASE), sz);
    return c;
}
static void ps_give(void *c, uint32_t bytes) {
    if ((!c))
        return;
    const uint32_t sz = round_line(bytes);
    xip_cache_clean_range(((uintptr_t)c - XIP_BASE), sz);
    xip_cache_invalidate_range(((uintptr_t)c - XIP_BASE), sz);
    pmem_free(
        (void *)(((uintptr_t)c - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE));
}

// ---- メモリ上の PNG ストリーム読み出し ----
typedef struct {
    const uint8_t *buf;
    uint32_t size, pos;
} mem_rd_t;

static uint32_t mem_read(void *u, uint8_t *dst, uint32_t max) {
    mem_rd_t *r = (mem_rd_t *)u;
    const uint32_t rem = ((r->size - r->pos));
    const uint32_t n = (((rem < max) ? rem : max));
    if (n) {
        memcpy(dst, (r->buf + r->pos), n);
        r->pos += n;
    }
    return n;
}

// ---- 640x480 縮小・減光・RGB555 描画 ----
typedef struct {
    uint32_t w, h, ow, oh, ox, oy;
    uint32_t scale; // 明るさ係数 0..100（= 100 - dim）
    uint32_t *acc, acc_rows, acc_y;
    bool acc_on;
    uint16_t *xs, *xn;
    uint8_t *hrow;
    uint16_t *line;
    uint16_t *fb;
    uint32_t rows_in;
} wp_scale_t;

static void wp_write_line(wp_scale_t *s, uint32_t y, const uint8_t *rgb) {
    if ((y >= s->oh))
        return;
    const uint32_t sc = s->scale;
    uint16_t *d = s->line;
    if ((sc >= 100u)) {
        for (uint32_t x = 0; (x < s->ow); (x++))
            d[x] = RGB((rgb[(x * 3u)] >> 3), (rgb[((x * 3u) + 1u)] >> 3),
                       (rgb[((x * 3u) + 2u)] >> 3));
    } else if ((sc == 0u)) {
        memset(d, 0, (s->ow * 2u));
    } else {
        for (uint32_t x = 0; (x < s->ow); (x++)) {
            const uint32_t r =
                (((((uint32_t)rgb[(x * 3u)] * sc) + 50u) / 100u));
            const uint32_t g =
                (((((uint32_t)rgb[((x * 3u) + 1u)] * sc) + 50u) / 100u));
            const uint32_t b =
                (((((uint32_t)rgb[((x * 3u) + 2u)] * sc) + 50u) / 100u));
            d[x] = RGB((r >> 3), (g >> 3), (b >> 3));
        }
    }
    uint16_t *dst = ((s->fb + ((s->oy + y) * WP_OUT_W)));
    if (s->ox)
        memset(dst, 0, (s->ox * 2u));
    memcpy((dst + s->ox), d, (s->ow * 2u));
    if (((s->ox + s->ow) < WP_OUT_W))
        memset(((dst + s->ox) + s->ow), 0, (((WP_OUT_W - s->ox) - s->ow) * 2u));
}

static void wp_hscale(const wp_scale_t *s, const uint8_t *src, uint8_t *dst) {
    for (uint32_t x = 0; (x < s->ow); (x++)) {
        const uint8_t *p = ((src + (s->xs[x] * 3u)));
        const uint32_t n = s->xn[x];
        if ((n == 1u)) {
            dst[(x * 3u)] = p[0];
            dst[((x * 3u) + 1u)] = p[1];
            dst[((x * 3u) + 2u)] = p[2];
            continue;
        }
        uint32_t r = 0, g = 0, b = 0;
        for (uint32_t i = 0; (i < n); (i++), (p += 3)) {
            r += p[0];
            g += p[1];
            b += p[2];
        }
        dst[(x * 3u)] = (uint8_t)(r / n);
        dst[((x * 3u) + 1u)] = (uint8_t)(g / n);
        dst[((x * 3u) + 2u)] = (uint8_t)(b / n);
    }
}

static void wp_acc_flush(wp_scale_t *s) {
    if ((!s->acc_on))
        return;
    for (uint32_t x = 0; (x < s->ow); (x++)) {
        const uint32_t n = ((s->xn[x] * s->acc_rows));
        for (unsigned c = 0; (c < 3); (c++))
            s->hrow[((x * 3u) + c)] = (uint8_t)(s->acc[((x * 3u) + c)] / n);
    }
    wp_write_line(s, s->acc_y, s->hrow);
    s->acc_on = false;
}

static void wp_on_row(uint32_t y, const uint8_t *rgb, void *user) {
    wp_scale_t *s = (wp_scale_t *)user;
    if ((((++s->rows_in) & 15u) == 0u)) {
#if SGNANO_WATCHDOG_MS
        watchdog_update();
#endif
    }
    if ((s->oh <= s->h)) {
        const uint32_t oy = (((y * s->oh) / s->h));
        if ((s->acc_on && (oy != s->acc_y)))
            wp_acc_flush(s);
        if ((!s->acc_on)) {
            memset(s->acc, 0, ((s->ow * 3u) * sizeof s->acc[0]));
            s->acc_rows = 0;
            s->acc_y = oy;
            s->acc_on = true;
        }
        uint32_t *a = s->acc;
        for (uint32_t x = 0; (x < s->ow); (x++), (a += 3)) {
            const uint8_t *p = ((rgb + (s->xs[x] * 3u)));
            uint32_t r = 0, g = 0, b = 0;
            for (uint32_t i = s->xn[x]; i; (i--), (p += 3)) {
                r += p[0];
                g += p[1];
                b += p[2];
            }
            a[0] += r;
            a[1] += g;
            a[2] += b;
        }
        s->acc_rows++;
    } else {
        wp_hscale(s, rgb, s->hrow);
        const uint32_t y0 = (((y * s->oh) / s->h)),
                       y1 = ((((y + 1u) * s->oh) / s->h));
        for (uint32_t oy = y0; ((oy < y1) && (oy < s->oh)); (oy++))
            wp_write_line(s, oy, s->hrow);
    }
}

static void clear_fb0_black(uint16_t *fb) {
    uint32_t *w = (uint32_t *)(void *)fb;
    const size_t words = ((((size_t)WP_OUT_W * WP_OUT_H) / 2u));
    for (size_t i = 0; (i < words); (i++)) {
        w[i] = 0u;
        if (((i & 0xFFFFu) == 0u)) {
#if SGNANO_WATCHDOG_MS
            watchdog_update();
#endif
        }
    }
}

void fwp_work(void) {
    if ((!fwp_want()))
        return;
    const bool explicit_req = wp_req;
    const bool fresh_fb = app_fb_needs_wallpaper;
    wp_req = false;
    app_fb_needs_wallpaper = false;

    uint16_t *fb0 = (uint16_t *)app_fb_page(0u);
    if ((!fb0))
        return;

    const char *path = settings_wallpaper();
    const unsigned bri = settings_wallpaper_brightness();

    const bool fb_was = vga_fb_visible();
    if (fb_was)
        vga_set_fb_visible(false);

    if (((!path) || (!path[0]))) {
        // 未設定時は黒地（新規確保直後はすでに黒クリア済みなので明示要求時のみ消す）
        if ((explicit_req && (!fresh_fb)))
            clear_fb0_black(fb0);
        wp_retry_pending = false;
        wp_loaded_once = true;
        if (fb_was)
            vga_set_fb_visible(true);
        return;
    }

    const uint32_t t0 = time_us_32();
    bool is_dir = false;
    uint32_t size = 0;
    const rbfs_err_t st_err = rbfs_stat(path, (&is_dir), (&size));
    if (((((st_err != RBFS_OK) || is_dir) || (size < 33u)) ||
         (size > WP_FILE_MAX))) {
        if ((st_err == RBFS_ENODEV)) {
            wp_retry_pending =
                true; // USB ドライブ未到達: マウントされたら再試行
            if ((!wp_loaded_once))
                printf("[wp] waiting for drive: %s\n", path);
        } else {
            printf("[wp] cannot load %s (%s)\n", path,
                   ((st_err != RBFS_OK) ? rbfs_strerror(st_err)
                                        : (is_dir ? "directory" : "bad size")));
        }
        rbfs_finish();
        if ((explicit_req && (!fresh_fb)))
            clear_fb0_black(fb0);
        wp_loaded_once = true;
        if (fb_was)
            vga_set_fb_visible(true);
        return;
    }

    uint8_t *file_buf = (uint8_t *)ps_take(size, "wp png file");
    if ((!file_buf)) {
        printf("[wp] no PSRAM for %s (%lu B)\n", path, (unsigned long)size);
        rbfs_finish();
        if (fb_was)
            vga_set_fb_visible(true);
        return;
    }
    uint32_t got = 0;
    const rbfs_err_t rd_err = rbfs_read(path, file_buf, size, (&got));
    rbfs_finish();
    if (((rd_err != RBFS_OK) || (got < 33u))) {
        printf("[wp] read failed %s (%s)\n", path, rbfs_strerror(rd_err));
        ps_give(file_buf, size);
        if (fb_was)
            vga_set_fb_visible(true);
        return;
    }

    png_info_t info;
    const char *pe = png_info(file_buf, got, (&info));
    if (pe) {
        printf("[wp] %s: %s\n", path, pe);
        ps_give(file_buf, size);
        if (fb_was)
            vga_set_fb_visible(true);
        return;
    }

    wp_scale_t s;
    memset((&s), 0, sizeof s);
    s.w = info.width;
    s.h = info.height;
    s.scale = (((bri <= 100u) ? bri : 100u));
    s.fb = fb0;
    if ((((uint64_t)s.w * WP_OUT_H) >= ((uint64_t)s.h * WP_OUT_W))) {
        s.ow = WP_OUT_W;
        s.oh = (uint32_t)((((uint64_t)s.h * WP_OUT_W) + (s.w / 2u)) / s.w);
    } else {
        s.oh = WP_OUT_H;
        s.ow = (uint32_t)((((uint64_t)s.w * WP_OUT_H) + (s.h / 2u)) / s.h);
    }
    if ((s.ow < 1u))
        s.ow = 1u;
    if ((s.oh < 1u))
        s.oh = 1u;
    if ((s.ow > WP_OUT_W))
        s.ow = WP_OUT_W;
    if ((s.oh > WP_OUT_H))
        s.oh = WP_OUT_H;
    s.ox = (((WP_OUT_W - s.ow) / 2u));
    s.oy = (((WP_OUT_H - s.oh) / 2u));

    const uint32_t pw = (((png_work_bytes((&info)) + 3u) & (~3u)));
    const uint32_t work_bytes =
        ((((((pw + ((s.ow * 3u) * 4u)) + (s.ow * 4u)) + (s.ow * 3u)) +
           (WP_OUT_W * 2u)) +
          64u));
    uint8_t *work = (uint8_t *)ps_take(work_bytes, "wp png work");
    if ((!work)) {
        printf("[wp] no PSRAM for decode (%lu KB)\n",
               (unsigned long)(work_bytes / 1024u));
        ps_give(file_buf, size);
        if (fb_was)
            vga_set_fb_visible(true);
        return;
    }
    s.acc = (uint32_t *)(void *)(work + pw);
    s.xs = (uint16_t *)(s.acc + (s.ow * 3u));
    s.xn = ((s.xs + s.ow));
    s.hrow = (uint8_t *)(s.xn + s.ow);
    s.line = (uint16_t *)(void *)(((uintptr_t)(s.hrow + (s.ow * 3u)) + 3u) &
                                  (~(uintptr_t)3u));
    for (uint32_t x = 0; (x < s.ow); (x++)) {
        const uint32_t x0 = (((x * s.w) / s.ow));
        uint32_t x1 = ((((x + 1u) * s.w) / s.ow));
        if ((x1 <= x0))
            x1 = ((x0 + 1u));
        s.xs[x] = (uint16_t)x0;
        s.xn[x] = (uint16_t)(x1 - x0);
    }

    // 上下の余白を黒クリア
    if (s.oy)
        memset(fb0, 0, ((s.oy * WP_OUT_W) * 2u));
    if (((s.oy + s.oh) < WP_OUT_H))
        memset((fb0 + ((s.oy + s.oh) * WP_OUT_W)), 0,
               ((((WP_OUT_H - s.oy) - s.oh) * WP_OUT_W) * 2u));

    mem_rd_t mr = {file_buf, got, 0u};
    pe = png_decode_stream(mem_read, (&mr), (&info), work, pw, wp_on_row, (&s));
    if ((!pe))
        wp_acc_flush((&s));

    ps_give(work, work_bytes);
    ps_give(file_buf, size);

    if (pe) {
        printf("[wp] decode failed %s: %s\n", path, pe);
    } else {
        wp_retry_pending = false;
        wp_loaded_once = true;
        printf(
            "[wp] loaded %s (%lux%lu -> %lux%lu, brightness=%u%%) in %lu ms\n",
            path, (unsigned long)s.w, (unsigned long)s.h, (unsigned long)s.ow,
            (unsigned long)s.oh, bri,
            (unsigned long)((time_us_32() - t0) / 1000u));
    }

    if (fb_was)
        vga_set_fb_visible(true);
}
