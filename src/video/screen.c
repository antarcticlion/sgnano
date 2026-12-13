// 画面モードの切り替え（video/screen.h の表を実装する）。
// モード番号 -> FB 形式・テキスト面・ローレゾ面・ビットマップ面の組み合わせを 1 か所で決め、
// screen_set_mode() で表示経路を作り直す。ローレゾ面は入る大きさを探して開く
// （SGX の mode3〜6 は machine_app_time を通らないため、ここでも面を開ける）。
// モード切り替えはアプリ時間の外（描画が止まっている間）に行う。関連: docs/notes/video.md。
#include "video/screen.h"
#include "video/vga.h"
#include "video/render.h"
#include "video/text.h"
#include "video/lowres.h"
#include "video/lowres_m7.h"
#include "video/bitmap8.h"
#include "video/timing.h"
#include "mem/vmem.h"
#include "app/app.h"

#include <stdio.h>

// モードごとの中身。`fb` はフレームバッファ形式、`text`/`lr` は面の有効/無効
typedef struct {
    const char *name;
    vga_mode_t fb;
    bool text, lr, blank, bm, m7;
} screen_def_t;

static const screen_def_t defs[SCREEN_MODE_COUNT] = {
    [SCREEN_OFF] = {"0: off (sync only)", VGA_MODE_NONE, false, false, true,
                    false, false},
    [SCREEN_TEXT] = {"1: text", VGA_MODE_NONE, true, false, false, false,
                     false},
    [SCREEN_TEXT_FB] = {"2: text + RGB555", VGA_MODE_RGB555, true, false, false,
                        false, false},
    [SCREEN_TEXT_LR_C8] = {"3: text + lowres + CLUT8", VGA_MODE_CLUT8, true,
                           true, false, false, false},
    [SCREEN_TEXT_LR_C4] = {"4: text + lowres + CLUT4", VGA_MODE_CLUT4, true,
                           true, false, false, false},
    [SCREEN_TEXT_LR] = {"5: text + lowres", VGA_MODE_NONE, true, true, false,
                        false, false},
    [SCREEN_LR] = {"6: lowres only", VGA_MODE_NONE, false, true, false, false,
                   false},
    [SCREEN_TEXT_BM8] = {"7: text + 320x200/240x8 bitmap", VGA_MODE_NONE, true,
                         false, false, true, false},
    [SCREEN_TEXT_LR_M7] = {"8: text + lowres M7", VGA_MODE_NONE, true, true,
                           false, false, true},
    [SCREEN_LR_M7] = {"9: lowres M7", VGA_MODE_NONE, false, true, false, false,
                      true},
};

static void (*fb_prepare)(vga_mode_t);
void screen_set_fb_prepare(void (*fn)(vga_mode_t)) {
    fb_prepare = fn;
}

// lowres 面を、入る大きさで開く（SGX の mode3〜6 用。2026-11-03）。Ruby/Python は
// machine_app_time が先に同じことをするが、SGX にはその道が無く、既定の 128KB が
// 取れないと mode3/4 が始まらなかった。パターン 128→96→64→32→16KB、パレット 64→…→5 本。
static const char *lr_open_best(bool small) {
    static const uint32_t kb[] = {128u, 96u, 64u, 32u, 16u};
    static const uint8_t pals[] = {LR_PALETTES, 32u, 16u, 8u, 5u};
    const unsigned first = ((small ? 3u : 0u)); // Python は小さい所から
    // 【2026-11-13】1 周目は貸せる区画（VGM の合成）を借りない。どれも入らなければ 2 周目で借りる
    for (unsigned pass = 0; (pass < 2u); (pass++)) {
        vmem_lend_hold((pass == 0u));
        for (unsigned i = first; (i < (sizeof kb / sizeof kb[0])); (i++))
            for (unsigned j = 0; (j < (sizeof pals / sizeof pals[0])); (j++)) {
                if ((((pass == 0u) && (!screen_lowres_allow_small)) &&
                     ((kb[i] < 32u) || (pals[j] < 16u))))
                    continue; // 1 周目は 32KB・16 本以上だけ（rbrun.c と同じ。lowres_small なら 16KB も、2026-11-13）
                const uint8_t pl = ((((screen_lowres_planes >= 1u) &&
                                      (screen_lowres_planes <= LR_MAX_PLANES))
                                         ? screen_lowres_planes
                                         : 2u));
                const lr_config_t c = {((kb[i] * 1024u)), pl, pals[j]};
                if ((!lr_open((&c)))) {
                    // 1 周目で、テキスト面があるのにグリフの行（1,280 B ずつ）を出す空きが 16KB 残らない形は採らない（2026-11-13、rbrun.c と同じ）
                    if ((((pass == 0u) && text_is_open()) &&
                         (vmem_free_total() < (16u * 1024u)))) {
                        (void)lr_close();
                        continue;
                    }
                    vmem_lend_hold(false);
                    return NULL;
                }
            }
    }
    vmem_lend_hold(false);
    return "not enough memory for the lowres plane";
}

static screen_mode_t cur = SCREEN_TEXT_LR; // 起動時は「テキスト + ローレゾ」
// 表示経路を作り直した回数。**0 <-> 1 <-> 5 <-> 6 の行き来では増えない**ことが
// 「モニタが同期を取り直さない」ことの機械的な裏づけになる（T5 の完了条件）
static uint32_t restarts;

const char *screen_mode_name(screen_mode_t m) {
    return (((m < SCREEN_MODE_COUNT) ? defs[m].name : "?"));
}

screen_mode_t screen_get_mode(void) {
    return cur;
}

// ---- モードとタイミングの対応（T6 の仕上げ）----
// モード1〜5 は 640 幅のスロットで作る（テキスト面とフレームバッファが 640 幅なので）。
// モード6 は**ローレゾ専用のタイミング**（320幅・256幅ネイティブ）で出す。
// 31kHz のモード6 は水平タイミングがモード0〜5 と完全に同じ（PIO で横2倍するだけ）なので、
// モニタから見て信号は変わらない。ただし PIO を載せ直すので表示経路は作り直す。
// モード0 はいまのタイミングのまま（同期だけ出し続ける）。

// モード6 で使う解像度。`D` でローレゾ専用の行を選ぶと覚え直す
static uint16_t lr6_w = 320, lr6_h = 240;

static bool mode_wants_native(screen_mode_t m) {
    return (((m == SCREEN_LR) || (m == SCREEN_LR_M7)));
}

// いまの周波数で、そのモードに使うタイミング。無ければ NULL（理由は *why）
static const vga_timing_t *timing_for(screen_mode_t m, const char **why) {
    const vga_timing_t *t = vga_timing_current();
    if ((m == SCREEN_OFF))
        return t; // 同期を変えない
    const vga_freq_t f = t->freq;
    if (mode_wants_native(m)) {
        if (vga_timing_is_native_lowres(t))
            return t;
        // 【2026-11-04】31kHz/24kHz では mode 6 も 640 幅のタイミングのままにする。
        // 320x240 x2 のネイティブ行は水平同期が同じで、PIO の RGB 側だけが違う。
        // タイミングを替えると display_stop/start で HSYNC が数秒止まり、5 <-> 6 の
        // 切り替えでモニタがブラックアウトしていた。ローレゾは 640 幅へ倍化して出す
        // （見た目は同じ）。15kHz は 640 幅が無いので従来どおりネイティブを使う。
        if ((f != VGA_FREQ_15K))
            return t;
        // 覚えている解像度 -> その周波数の最初のローレゾ専用の行、の順に探す
        const uint16_t want_w = ((screen_lr_256 ? 256u : lr6_w));
        const uint16_t want_h = ((screen_lr_256 ? 224u : lr6_h));
        const vga_timing_t *n = vga_timing_find(f, want_w, want_h);
        if (((n && vga_timing_is_native_lowres(n)) && n->implemented))
            return n;
        for (unsigned i = 0; (i < vga_timing_count()); (i++)) {
            n = vga_timing_get(i);
            if ((((n->freq == f) && vga_timing_is_native_lowres(n)) &&
                 n->implemented))
                return n;
        }
        *why = "no lowres-only timing at this frequency";
        return NULL;
    }
    if ((!vga_timing_is_native_lowres(t)))
        return t;
    for (unsigned i = 0; (i < vga_timing_count());
         (i++)) { // 同じ周波数の 640 幅の行
        const vga_timing_t *n = vga_timing_get(i);
        if ((((n->freq == f) && (!vga_timing_is_native_lowres(n))) &&
             n->implemented))
            return n;
    }
    *why = "this mode needs a 640-wide timing (31kHz or 24kHz); 15kHz has none";
    return NULL;
}

// タイミングとフレームバッファ形式を、表示を止めた状態でまとめて差し替える。
// **順番に注意**: ローレゾ専用のタイミングではフレームバッファを出せないので、
// そちらへ行くときは先に FB を NONE にし、戻るときはタイミングを先に戻す。
static const char *apply(const vga_timing_t *tt, vga_mode_t fb) {
    const bool t_change = ((tt != vga_timing_current()));
    const bool fb_change = ((vga_get_mode() != fb));
    if (((!t_change) && (!fb_change)))
        return NULL;
    restarts++;
    vga_stop();
    const char *e = NULL;
    // FB のページをモードの大きさに合わせる（2026-12-08）。表示は止めてある。
    // モード 2 = RGB555 600KB、モード 3 = CLUT8 300KB、モード 4 = CLUT4 150KB。
    if ((fb != VGA_MODE_NONE)) {
        const size_t need = (size_t)vga_mode_fb_bytes(fb);
        // 大きくなるときだけ取り直す（小さくするときはそのまま使う。
        // PEGC のモード 3（300KB）と 16色のモード 4（150KB）を行き来しても
        // ページを共有でき、pc98emu の pegc_fb の番地が変わらない）。
        if (((app_fb_is_allocated()) && (app_fb_page_bytes() < need))) {
            vga_set_mode(VGA_MODE_NONE); // app_fb_free の前提を満たす
            if ((!app_fb_free())) {
                vga_start();
                return "the framebuffer is in use (cannot resize)";
            }
        }
        if (((!app_fb_is_allocated()) && (!app_fb_alloc(0u, need)))) {
            vga_start();
            return "not enough PSRAM for framebuffer";
        }
    }
    if (vga_timing_is_native_lowres(tt)) {
        if (fb_change)
            vga_set_mode(VGA_MODE_NONE);
        if (t_change)
            e = vga_set_timing(tt);
    } else {
        if (t_change)
            e = vga_set_timing(tt);
        if (((!e) && fb_change)) {
            // 止めている間に中身を用意する（表示中に PSRAM へ書かないため）
            if ((fb_prepare && (fb != VGA_MODE_NONE)))
                fb_prepare(fb);
            vga_set_mode(fb);
        }
    }
    vga_start();
    return e;
}

bool screen_no_text;
bool
    screen_no_lowres; // 立っている間、ローレゾのあるモード（3〜5）でもローレゾ面を開かず出さない（SGCALC。2026-11-15）
static bool
    cur_no_lr; // いまのモードをローレゾ面なしで開いた（タイミングを替えて開き直すときも守る）
bool screen_lowres_small;
bool screen_lowres_allow_small;
uint8_t screen_lowres_planes;
bool screen_lr_256;
static bool cur_lr_256;
bool screen_is_lr_256(void) {
    return cur_lr_256;
}
bool screen_text_small;
// 次の screen_set_mode のモード 7 を 320x240x8 にする
// （2026-12-07、SGX_MODE_BM240）
bool screen_bm240;
// 望む大きさのテキスト面を開く。小さい面（25 行・グリフ 19 行）が駄目なら大きい面へ落とす
static const char *open_text_layout(bool small) {
    const char *e = ((small ? text_open_small() : text_open()));
    if ((!e))
        return NULL;
    const char *e2 = ((small ? text_open() : text_open_small()));
    if (e2)
        return e;
    printf("[scr] the %s text plane failed (%s); using the %s plane\n",
           (small ? "small" : "30-row"), e, (small ? "30-row" : "small"));
    return NULL;
}
// 面を開けなかったとき、元のモードへ戻す
static void back_to(screen_mode_t before, screen_mode_t m) {
    if ((before != m))
        (void)screen_set_mode(before);
}

// モード 7 の mplay 用に、テキスト面の大きさを切り替える（2026-11-10）。
// 小さい面（25 行・グリフ 19 行）は 29KB ほどで、64KB のビットマップを SRAM に置ける。
// 320x240 では 30 行の面にする（2026-12-07）。
// 入れ替えは表示を止めてから（文字のグリフを表示中に返さない）。
static const char *swap_text_layout(bool text_small) {
    const bool running = vga_running();
    if (running)
        vga_stop();
    text_enable(false);
    const char *e = text_close();
    if ((!e))
        e = open_text_layout(text_small);
    if ((!e))
        text_enable(true);
    if (running)
        vga_start();
    return e;
}

// ローレゾ面を既定の大きさで開く（空きが足りなければコンパクション）
static const char *open_lowres_for(screen_mode_t m, bool want_text,
                                   bool want_m7) {
    lr_config_t def = LR_CONFIG_DEFAULT;
    if (((screen_lowres_planes >= 1u) &&
         (screen_lowres_planes <= LR_MAX_PLANES)))
        def.planes = screen_lowres_planes;
    if (screen_lowres_small) {
        def.pattern_bytes = ((32u * 1024u));
        def.palettes = 16u;
    }
    const size_t lr_need = (((lr_need_bytes((&def)) + 4096u) +
                             (want_m7 ? lr_m7_need_bytes() : 0u)));
    (void)text_trim(); // 字の無い行のグリフを返してから（2026-11-13）
    const char *e = lr_open_best(screen_lowres_small);
    if (e) {
        (void)screen_compact_rebuild(
            m, (lr_need + (want_text ? (56u * 1024u) : 0u)));
        e = lr_open_best(screen_lowres_small);
    }
    if (e) {
        printf(
            "[scr] lowres: %s (default pattern %u palettes %u free %u largest %u)\n",
            e, (unsigned)def.pattern_bytes, (unsigned)def.palettes,
            (unsigned)vmem_free_total(), (unsigned)vmem_free_largest());
        return e;
    }
    printf(
        "[scr] the lowres plane was closed -- opened it with %u KB / %u palettes (contents are blank)\n",
        (unsigned)(lr_pattern_bytes / 1024u), (unsigned)lr_palettes);
    return NULL;
}

// M7 のアフィン面を開く（ローレゾ面に BG が要る）
static const char *open_m7(void) {
    if (((!lr_is_open()) || (lr_planes == 0)))
        return "the lowres plane has no BG planes (reopen with 1..4)";
    return lr_m7_open();
}

// モード 7 のビットマップを高さ bm_h・bm_pages 枚で開く
static const char *open_bitmap_for(screen_mode_t m, unsigned bm_h,
                                   unsigned bm_pages, bool want_text) {
    // 高さ（200/240）が違うビットマップが開いていたら、
    // いったん返して開き直す（2026-12-07）。
    // 表示中に返さないよう、表示を止めてから。
    const bool geom_change = ((bm8_is_open() && (bm8_height() != bm_h)));
    bool stopped = false;
    const char *e = NULL;
    if (geom_change) {
        if (vga_running()) {
            vga_stop();
            stopped = true;
        }
        bm8_enable(false);
        e = bm8_close();
    }
    if (((!e) && (!bm8_is_open()))) {
        // 2 枚（153,600 B）を望むのに連続した空きが足りなければ、
        // 先にコンパクションしてから開く（vmem は分断されていることがある）
        const size_t bm_need = bm8_total_bytes(bm_h, bm_pages);
        const size_t room = ((bm_need + (want_text ? (56u * 1024u) : 0u)));
        if ((((bm_pages > 1u) && (vmem_free_largest() < bm_need)) &&
             (vmem_free_total() >= bm_need)))
            (void)screen_compact_rebuild(m, room);
        e = bm8_open_wh(BM8_W, bm_h, bm_pages);
        if (e) {
            (void)screen_compact_rebuild(m, room);
            e = bm8_open_wh(BM8_W, bm_h, bm_pages);
        }
    }
    if (stopped)
        vga_start();
    if (e)
        return e;
    // 320x240 でテキストなしは 2 枚を望む。開くときに 2 枚目が
    // 取れなかったら、ここで足しに行く
    if (((bm_pages > bm8_page_count()) && (!bm8_back_page())))
        printf("[scr] the second bitmap page is not available "
               "(one page)\n");
    // 高さを表示の幾何へ（timing/FB が同じなので apply は作り直さない）
    render_set_bm8_geometry();
    return NULL;
}

// モード m が使う面を開く（使わない面は閉じない。閉じるのはアプリ。
// 閉じると中身が消えるため。SPEC_vram_alloc.md §9-2）。
// 失敗したら元のモード before へ戻して理由を返す
static const char *open_planes(screen_mode_t m, screen_mode_t before,
                               const screen_def_t *d, bool want_text,
                               bool want_lr, bool text_small, unsigned bm_h,
                               unsigned bm_pages) {
    const char *e = NULL;
    if ((want_text && (!text_is_open()))) {
        e = open_text_layout(text_small);
        if (e) {
            (void)screen_compact_rebuild(m, (56u * 1024u));
            e = open_text_layout(text_small);
        }
    }
    if (((!e) && (want_lr && (!lr_is_open()))))
        e = open_lowres_for(m, want_text, d->m7);
    if (((!e) && d->m7))
        e = open_m7();
    if (((!e) && d->bm))
        e = open_bitmap_for(m, bm_h, bm_pages, want_text);
    // 大きな面のためにコンパクションしたときは、テキスト面もいったん閉じている。
    // 大きな面を先に開いてから、残りの空きでテキスト面を開き直す（モード 7 など）。
    if (((!e) && (want_text && (!text_is_open()))))
        e = open_text_layout(text_small);
    if (e)
        back_to(before, m);
    return e;
}

const char *screen_set_mode(screen_mode_t m) {
    if ((m >= SCREEN_MODE_COUNT))
        return "no such screen mode";
    const screen_mode_t before =
        cur; // 面を開けずに戻るときは、元のモードへ戻す
    const screen_def_t *d = (&defs[m]);
    // SGX_MODE_BM240: モード 7 のビットマップを
    // 320x240x8 にする（2026-12-07）。
    // テキストを出さないときは 2 枚（153,600 B）を一緒に取り、
    // 取れなければ 1 枚で開く。テキストを出すときは 30 行の面にして 1 枚
    const bool bm240 = ((screen_bm240 && d->bm));
    const unsigned bm_h = ((bm240 ? 240u : 200u));
    const bool want_text = ((d->text && (!screen_no_text)));
    const unsigned bm_pages =
        (((bm240 && (!want_text)) ? 2u : 1u));
    const bool text_small = ((screen_text_small && (!bm240)));
    const bool want_lr = ((d->lr && (!screen_no_lowres)));
    const bool want_m7 = d->m7;
    if ((want_m7 && (!want_lr)))
        return "mode 8/9 need the lowres plane";
#if !SGNANO_PSRAM_FB
    if ((d->fb != VGA_MODE_NONE))
        return "this build has no framebuffer (rebuild with -DSGNANO_PSRAM_FB=ON)";
#else
    // FB を使うモード（2/3/4）で FB が未確保なら、そのモードの大きさで確保する
    // （2026-12-08 からモード依存: RGB555 600KB / CLUT8 300KB / CLUT4 150KB）。
    // 既に別の大きさで確保済みのときは apply() が表示を止めて取り直す。
    if (((d->fb != VGA_MODE_NONE) && (!app_fb_is_allocated()))) {
        if ((!app_fb_alloc(0u, (size_t)vga_mode_fb_bytes(d->fb))))
            return "not enough PSRAM for framebuffer";
    }
#endif
    const char *why = NULL;
    const vga_timing_t *tt = timing_for(m, (&why));
    if ((!tt))
        return why;
    const bool want_256 = (((m == SCREEN_LR) && screen_lr_256));
    if (((want_256 && (!vga_timing_is_native_lowres(tt))) &&
         (vga_timing_v_visible(tt) < 448u)))
        return "256x224 mode requires 31kHz or 15kHz timing";
    if (((bm240) && (vga_timing_v_active(tt) < (BM8_H_MAX * 2u))))
        return "the 320x240 bitmap needs 31kHz (480 active lines)";
    if (((want_text && text_is_open()) && (text_is_small() != text_small))) {
        const char *e = swap_text_layout(text_small);
        if (e)
            return e;
    }
    const char *pe = open_planes(m, before, d, want_text, want_lr, text_small,
                                 bm_h, bm_pages);
    if (pe)
        return pe;
    // 【要点】タイミングもフレームバッファ形式も変わらないなら表示経路を作り直さない。
    // そのときは **PIO も同期も触らない**ので、モニタは同期を取り直さない
    // （0 <-> 1 <-> 5 は 31kHz ではすべて 640x480 / NONE なので、切り替えが目に見えない）。
    const char *e = apply(tt, d->fb);
    if (e)
        return e;
    // 31kHz の 640 幅タイミングのまま 256x224 / 320x240 を切り替える（HSYNC を止めない。ABI 5.22）
    render_set_lr_256(want_256);
    cur_lr_256 = want_256;
    // 面の有効/無効と消灯。いずれもライン表と合成の分岐だけで、タイミングには関わらない
    text_enable(want_text);
    lr_ctrl.enable = want_lr;
    lr_ctrl.m7 = want_m7;
    cur_no_lr = ((d->lr && (!want_lr)));
    bm8_enable(d->bm);
    vga_set_blank(d->blank);
    cur = m;
    return NULL;
}

// VRAM を返してコンパクションし、元のモードを作り直す（2026-11-03）。表示は一瞬消える。
bool screen_compact_rebuild(screen_mode_t target, size_t need) {
    if ((target >= SCREEN_MODE_COUNT))
        return false;
    static bool busy;
    if (busy)
        return false;
    busy = true;
    (void)screen_set_mode(SCREEN_OFF); // 表示を止めてから VRAM を返す
    if (text_is_open())
        (void)text_close();
    if (lr_is_open())
        (void)lr_close();
    if (bm8_is_open())
        (void)bm8_close();
    const bool ok = vmem_compact_request(need);
    // ここではモードを戻さない。呼び手（screen_set_mode の中）が、このあと目的の面を開いて
    // モードを作り直す。戻すと、いま作った連続空きを自分で使ってしまう。
    busy = false;
    return ok;
}

// `D` キー: タイミングを選び、画面モードをそれに合わせる。
// ローレゾ専用の行を選んだらモード6（モード0 ならそのまま。モード9 はモード9 のまま）。
// 640 幅の行ならモードはそのまま（モード6 を 640 幅で出すのも正しい組み合わせ。ローレゾを倍幅で出す）。
const char *screen_set_timing(const vga_timing_t *t) {
    if ((!t))
        return "no timing";
    const char *e = vga_timing_check_pio(t);
    if ((!e))
        e = vga_timing_check_render(t);
    if (e)
        return e;
    // 320x240 のビットマップ（SGX_MODE_BM240）は
    // 31kHz の 480 ラインが要る（2026-12-07）
    if ((((cur == SCREEN_TEXT_BM8) && (bm8_height() > BM8_H)) &&
         (vga_timing_v_active(t) < (BM8_H_MAX * 2u))))
        return "the 320x240 bitmap needs 31kHz (480 active lines)";
    const bool native = vga_timing_is_native_lowres(t);
    screen_mode_t m = cur;
    if ((native && (m != SCREEN_OFF)))
        m = (((m == SCREEN_LR_M7) ? SCREEN_LR_M7 : SCREEN_LR));
    const screen_def_t *d = (&defs[m]);
    if ((d->m7 && cur_no_lr))
        return "mode 9 needs the lowres plane";
    if ((d->text && (!text_is_open()))) {
        e = open_text_layout(screen_text_small);
        if (e)
            return e;
    }
    if (((d->lr && (!cur_no_lr)) && (!lr_is_open()))) {
        e = lr_open_best(screen_lowres_small);
        if (e)
            return e;
    }
    if (d->m7) {
        if (((!lr_is_open()) || (lr_planes == 0)))
            return "the lowres plane has no BG planes (reopen with 1..4)";
        e = lr_m7_open();
        if (e)
            return e;
    }
    if ((d->bm && (!bm8_is_open()))) {
        e = bm8_open();
        if (e)
            return e;
    }
    e = apply(t, d->fb);
    if (e)
        return e;
    if (native) {
        lr6_w = t->src_w;
        lr6_h = t->src_h;
    }
    text_enable(d->text);
    lr_ctrl.enable = ((d->lr && (!cur_no_lr)));
    lr_ctrl.m7 = d->m7;
    bm8_enable(d->bm);
    vga_set_blank(d->blank);
    cur = m;
    return NULL;
}

const char *screen_next_mode(void) {
    for (unsigned i = 1; (i <= SCREEN_MODE_COUNT); (i++)) {
        const screen_mode_t m = (screen_mode_t)((cur + i) % SCREEN_MODE_COUNT);
        const char *e = screen_set_mode(m);
        if ((!e))
            return NULL;
    }
    return "no usable screen mode";
}

void screen_print(void) {
    const vga_timing_t *t = vga_timing_current();
    printf("[scr] mode %s  (%s %s, timing %s%s, display rebuilds=%u)\n",
           screen_mode_name(cur), vga_mode_name(vga_get_mode()),
           (vga_blanked() ? "blanked" : "shown"), t->name,
           (vga_csync_active() ? ", csync" : ""), (unsigned)restarts);
}
