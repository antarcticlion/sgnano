// フォントのインストール（2026-12-01、ユーザー指示）。
// フォントの cmap 形式 14 を全部たどり、基底字ごとの異体字の索引を作って、
// フォントの隣に <フォント名>.ivs と書く。異体字が 0 でも 40 B の「0 件」を書く
// （「調べたが 0 件」と「まだ調べていない」を分ける）。
// 索引が無いフォントは gfx の ABI（gfx_font_file）が使わない。
// 写し（フォントフォルダへのコピー）はファイラーが fjob で行い、ここは索引だけを作る。
//
// TTC（複数の face を持つファイル）は、2026-12-03 から **全部の face** の索引を
// 作る。face 0 は <フォント名>.ivs、face N は <フォント名>.N.ivs。使うときは
// Fonts.cfg の値の末尾に #N を付ける（例 A:/Fonts/NotoSansCJK.ttc#1）。
#include "filer/finstall.h"
#include "app/strclip.h"
#include "gfx/gfx.h"
#include "mem/appmem.h"
#include "ruby/rbfs.h"
#include "video/vga.h"

#include <stdio.h>
#include <string.h>

static bool install_read(void *ctx, uint32_t off, void *dst, uint32_t len) {
    rbfs_ra_t *ra = ctx;
    return ((rbfs_ra_read(ra, off, (uint8_t *)dst, len) == RBFS_OK));
}

static uint32_t be32(const uint8_t *p) {
    return ((((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)) |
            (((uint32_t)p[2] << 8) | (uint32_t)p[3]));
}

// 失敗の知らせ。TTC のときは face の番号も入れる。
static void install_msg(char *msg, unsigned n, bool named, unsigned face,
                        const char *text) {
    if (named)
        snprintf_clip(msg, n, "font install: face %u: %s", face, text);
    else
        snprintf_clip(msg, n, "font install: %s", text);
}

// 開いた RA の 1 face の索引を作って書く。bases / variants は合計に足す。
static int install_one(rbfs_ra_t *ra, const char *font_abs, unsigned face,
                       uint32_t mtime, bool named, char *msg, unsigned n,
                       uint32_t *bases, uint32_t *variants) {
    char side[300];
    if ((face))
        snprintf_clip(side, sizeof side, "%s.%u.ivs", font_abs, face);
    else
        snprintf_clip(side, sizeof side, "%s.ivs", font_abs);
    // 【2026-12-05、監査 M2-24】パスが長くて切れると、「.ivs」が付かずフォントそのものへ
    // 索引を書いて壊すことがあった。名前が .ivs で終わっていなければ断る
    {
        const size_t L = strlen(side);
        if (((L < 4u) || strcmp(((side + L) - 4u), ".ivs"))) {
            install_msg(msg, n, named, face, "the path is too long");
            return -1;
        }
    }
    gfx_ttf_t *t = gfx_ttf_new_paged_face(install_read, ra, ra->size, face);
    if ((!t)) {
        install_msg(msg, n, named, face, "cannot read the font");
        return -1;
    }
    uint32_t size = 0;
    uint8_t *ix = gfx_ttf_ivs_build(t, ra->size, mtime, (&size));
    if ((!ix)) {
        gfx_ttf_free(t);
        install_msg(msg, n, named, face, "cannot make the index");
        return -1;
    }
    int rc = -1;
    if ((!gfx_ttf_ivs_set(t, ix, size, ra->size, mtime))) {
        install_msg(msg, n, named, face, "the index is broken");
        goto out;
    }
    const rbfs_err_t e = rbfs_write(side, ix, size);
    if ((e)) {
        const char *w = rbfs_last_why();
        char why[80];
        snprintf_clip(why, sizeof why, "cannot write the index (%s)",
                      (w ? w : rbfs_strerror(e)));
        install_msg(msg, n, named, face, why);
        goto out;
    }
    uint32_t nb = 0, nv = 0;
    (void)gfx_ttf_ivs_stats(t, (&nb), (&nv));
    *bases += nb;
    *variants += nv;
    rc = 0;
out:
    gfx_free(ix);
    gfx_ttf_free(t);
    return rc;
}

// 1 face だけ索引を作る（face 0 は font_install_make と同じ）。
int font_install_make_face(const char *font_abs, unsigned face, char *msg,
                           unsigned n) {
    if ((msg && n))
        msg[0] = 0;
    rbfs_st_t st;
    if ((((!font_abs) || (!font_abs[0])) ||
         (rbfs_stat_ex(font_abs, (&st)) != RBFS_OK)) ||
        (st.is_dir)) {
        snprintf_clip(msg, n, "font install: cannot read the font");
        return -1;
    }
    // フォントの読みと索引の書きの間は FB を隠す（S:・大きいファイルの作法と同じ）
    const bool fb = vga_fb_visible();
    if (fb)
        vga_set_fb_visible(false);
    rbfs_ra_t *ra = app_alloc_psram(sizeof *ra, 4, "font install");
    if ((!ra)) {
        snprintf_clip(msg, n, "font install: no memory");
        if (fb)
            vga_set_fb_visible(true);
        return -1;
    }
    int rc = -1;
    if ((rbfs_ra_open_psram(font_abs, ra) != RBFS_OK)) {
        snprintf_clip(msg, n, "font install: cannot open the font");
        goto out;
    }
    uint32_t bases = 0, variants = 0;
    rc = install_one(ra, font_abs, face, st.mtime, false, msg, n, (&bases),
                     (&variants));
    if ((!rc))
        snprintf_clip(msg, n, "font installed: %u bases, %u variants",
                      (unsigned)bases, (unsigned)variants);
out:
    rbfs_ra_close(ra);
    app_free_psram(ra);
    if (fb)
        vga_set_fb_visible(true);
    return rc;
}

// TTC は全部の face、それ以外は face 0 の索引を作る。
int font_install_make(const char *font_abs, char *msg, unsigned n) {
    if ((msg && n))
        msg[0] = 0;
    rbfs_st_t st;
    if ((((!font_abs) || (!font_abs[0])) ||
         (rbfs_stat_ex(font_abs, (&st)) != RBFS_OK)) ||
        (st.is_dir)) {
        snprintf_clip(msg, n, "font install: cannot read the font");
        return -1;
    }
    const bool fb = vga_fb_visible();
    if (fb)
        vga_set_fb_visible(false);
    rbfs_ra_t *ra = app_alloc_psram(sizeof *ra, 4, "font install");
    if ((!ra)) {
        snprintf_clip(msg, n, "font install: no memory");
        if (fb)
            vga_set_fb_visible(true);
        return -1;
    }
    int rc = -1;
    if ((rbfs_ra_open_psram(font_abs, ra) != RBFS_OK)) {
        snprintf_clip(msg, n, "font install: cannot open the font");
        goto out;
    }
    uint8_t hdr[12];
    if ((rbfs_ra_read(ra, 0, hdr, sizeof hdr) != RBFS_OK)) {
        snprintf_clip(msg, n, "font install: cannot read the font");
        goto out;
    }
    unsigned faces = 1;
    if ((!memcmp(hdr, "ttcf", 4))) {
        faces = be32((hdr + 8));
        if ((!faces)) { // 監査・低: 0 を「多すぎる」と知らせていた
            snprintf_clip(msg, n, "font install: the collection has no faces");
            goto out;
        }
        if ((faces > 64u)) {
            snprintf_clip(msg, n, "font install: too many faces");
            goto out;
        }
    }
    uint32_t bases = 0, variants = 0;
    for (unsigned f = 0; (f < faces); f++) {
        rc = install_one(ra, font_abs, f, st.mtime, (faces > 1u), msg, n,
                         (&bases), (&variants));
        if ((rc)) {
            // 途中の書体で失敗したら、それまでに書いた索引を消す（半分だけ入った形で残っていた。監査・低）
            for (unsigned k = 0; (k < f); k++) {
                char side[300];
                if ((k))
                    snprintf_clip(side, sizeof side, "%s.%u.ivs", font_abs, k);
                else
                    snprintf_clip(side, sizeof side, "%s.ivs", font_abs);
                (void)rbfs_delete(side);
            }
            goto out;
        }
    }
    snprintf_clip(msg, n, "font installed: %u face(s), %u bases, %u variants",
                  faces, (unsigned)bases, (unsigned)variants);
    rc = 0;
out:
    rbfs_ra_close(ra);
    app_free_psram(ra);
    if (fb)
        vga_set_fb_visible(true);
    return rc;
}
