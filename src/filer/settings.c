// ファイラーの設定。説明は settings.h。
#include "filer/settings.h"
#include "filer/fwallpaper.h"
#include "audio/music/music_cfg.h"
#include "filer/fstr.h"
#include "filer/ime.h"
#include "filer/kbdcfg.h"
#include "mem/appmem.h"
#include "ruby/rbfs.h"
#include "video/vga.h"
#include "gfx/gfx_sys.h"

#include <stdio.h>
#include <string.h>

#define CFG_PATH "S:/SystemSettings/SystemSettings.cfg"
#define OLD_LOCALE "S:/SystemSettings/locale.cfg"
#define OLD_IME "S:/SystemSettings/ime.cfg"
#define OLD_KBD "S:/SystemSettings/kbd.cfg"

static char lang[16] = "ja", ime[16] = "ja", kbd[16] = "en";
static char wallpaper[264] = "";
static unsigned wallpaper_brightness = 50u;
// 起動バナーのあとに立ち上げる画面（2026-12-18 ユーザー指示）。false = ファイラー（既定）、true = シェル
static bool boot_shell;
// 起動して初めて設定を読んだときだけ、シェルを立ち上げる頼みを立てる（設定の窓で変えても今は開かない）
static bool boot_loaded, boot_shell_pending;
static volatile bool want_load, want_save;

// フォントの置き場（外部ストレージ）の設定。無ければ見本を書く（S: への書き込みはアプリ時間だけ）
static void fonts_cfg_ensure_default(void) {
    static const char path[] = "S:/SystemSettings/Fonts.cfg";
    bool dir = false;
    uint32_t size = 0;
    if ((!rbfs_stat(path, (&dir), (&size))))
        return; // 既にある
    static const char sample[] =
        "# Fonts.cfg: TrueType / OpenType fonts on external storage.\n"
        "# name=path: gfx_font_file(\"name\") / font_file(\"name\") で引く\n"
        "# dir=: 名前だけで指定したときに探すフォルダ（上から順）\n"
        "ipa_gothic=A:/Fonts/ipag.ttf\n"
        "ipa_mincho=A:/Fonts/ipam.ttf\n"
        "ipa_mj=A:/Fonts/ipamjm.ttf\n"
        "dir=A:/Fonts\n"
        "# fallback=: 主フォントに無い字（追加文字の私用面など）を描くフォント\n"
        "# fallback=A:/Fonts/acgjm.ttf\n"
        "# TTC の 2 面目以降: 名前の末尾に #1 を付ける（索引は <font>.1.ivs）\n"
        "# noto_cjk_1=A:/Fonts/NotoSansCJK-Regular.ttc#1\n";
    if ((rbfs_write(path, (const uint8_t *)sample,
                    (uint32_t)(sizeof sample - 1u))))
        printf("[settings] could not write S:/SystemSettings/Fonts.cfg\n");
    else {
        gfx_sys_font_cfg_reload();
        printf("[settings] wrote the sample S:/SystemSettings/Fonts.cfg\n");
    }
}

void settings_start(void) {
    want_load = true;
}
bool settings_want(void) {
    return ((want_load || want_save));
}
const char *settings_lang(void) {
    return lang;
}
const char *settings_ime(void) {
    return ime;
}
const char *settings_kbd(void) {
    return kbd;
}
const char *settings_wallpaper(void) {
    return wallpaper;
}
unsigned settings_wallpaper_brightness(void) {
    return wallpaper_brightness;
}
bool settings_boot_shell(void) {
    return boot_shell;
}
void settings_set_boot_shell(bool shell) {
    boot_shell = shell;
    want_save = true;
}
bool settings_boot_shell_pending(void) {
    return boot_shell_pending;
}
void settings_boot_shell_done(void) {
    boot_shell_pending = false;
}
void settings_set_lang(const char *code) {
    if (code) {
        snprintf(lang, sizeof lang, "%s", code);
        want_save = true;
    }
}
void settings_set_ime(const char *code) {
    if (code) {
        snprintf(ime, sizeof ime, "%s", code);
        want_save = true;
    }
}
void settings_set_kbd(const char *code) {
    if (code) {
        snprintf(kbd, sizeof kbd, "%s", code);
        want_save = true;
    }
}
void settings_set_wallpaper(const char *path) {
    snprintf(wallpaper, sizeof wallpaper, "%s", (path ? path : ""));
    want_save = true;
    fwp_request();
}
void settings_set_wallpaper_brightness(unsigned pct) {
    if ((pct > 100u))
        pct = 100u;
    wallpaper_brightness = pct;
    want_save = true;
    fwp_request();
}

// 小さな設定ファイルを読む。buf は 0 で終わる。無い・読めないときは false
static bool read_cfg(const char *path, char *buf, unsigned cap) {
    bool dir = false;
    uint32_t size = 0;
    if (((rbfs_stat(path, (&dir), (&size)) || dir) || (!size)))
        return false;
    if ((size >= cap))
        size = ((cap - 1u));
    uint32_t got = 0;
    if (rbfs_read(path, (uint8_t *)buf, size, (&got)))
        return false;
    buf[got] = 0;
    return true;
}

// "key=" の後ろの英字（と _）を out へ。見つからなければ false
static bool key_value(const char *buf, const char *key, char *out, unsigned n) {
    const char *p = strstr(buf, key);
    if ((!p))
        return false;
    p += strlen(key);
    unsigned i = 0;
    while ((((i + 1u) < n) && ((((p[i] >= 'a') && (p[i] <= 'z')) ||
                                ((p[i] >= 'A') && (p[i] <= 'Z'))) ||
                               (p[i] == '_')))) {
        out[i] = p[i];
        i++;
    }
    out[i] = 0;
    return ((i != 0));
}

// 行頭一致の "key=" の後ろを行末（\r / \n）まで読む（パス用）。空でも見つかれば true
static bool line_value(const char *buf, const char *key, char *out,
                       unsigned n) {
    const size_t kl = strlen(key);
    for (const char *p = buf; (*p);) {
        if ((!strncmp(p, key, kl))) {
            p += kl;
            unsigned i = 0;
            while ((((((i + 1u) < n) && p[i]) && (p[i] != '\r')) &&
                    (p[i] != '\n'))) {
                out[i] = p[i];
                i++;
            }
            out[i] = 0;
            return true;
        }
        const char *nl = strchr(p, '\n');
        if ((!nl))
            break;
        p = ((nl + 1));
    }
    return false;
}

// 新しい設定ファイル（SystemSettings.cfg）の lang= / ime= / kbd= / wallpaper= / wallpaper_brightness= を読む。無い鍵は今の値のまま
static void parse_new(const char *buf) {
    char v[264];
    if (key_value(buf, "lang=", v, 16u))
        snprintf(lang, sizeof lang, "%s", v);
    if (key_value(buf, "ime=", v, 16u))
        snprintf(ime, sizeof ime, "%s", v);
    if (key_value(buf, "kbd=", v, 16u))
        snprintf(kbd, sizeof kbd, "%s", v);
    if (line_value(buf, "wallpaper=", v, sizeof v))
        snprintf(wallpaper, sizeof wallpaper, "%s", v);
    if (((line_value(buf, "wallpaper_brightness=", v, 16u) && (v[0] >= '0')) &&
         (v[0] <= '9'))) {
        unsigned b = 0;
        for (unsigned i = 0; (((v[i] >= '0') && (v[i] <= '9')) && (i < 4u));
             (i++))
            b = (((b * 10u) + (unsigned)(v[i] - '0')));
        wallpaper_brightness = (((b > 100u) ? 100u : b));
    } else if (((line_value(buf, "wallpaper_dim=", v, 16u) && (v[0] >= '0')) &&
                (v[0] <= '9'))) {
        unsigned d = 0;
        for (unsigned i = 0; (((v[i] >= '0') && (v[i] <= '9')) && (i < 4u));
             (i++))
            d = (((d * 10u) + (unsigned)(v[i] - '0')));
        wallpaper_brightness = (((d >= 100u) ? 0u : (100u - d)));
    }
    // boot=filer / boot=shell。知らない値はファイラー（既定）
    if (key_value(buf, "boot=", v, 16u))
        boot_shell = ((strcmp(v, "shell") == 0));
}

// 昔の 3 つのファイルから読む（新しいファイルが無いときだけ）。読めたら true
static bool migrate_old(void) {
    char buf[128], v[16];
    bool any = false;
    if ((read_cfg(OLD_LOCALE, buf, sizeof buf) &&
         key_value(buf, "lang=", v, sizeof v))) {
        snprintf(lang, sizeof lang, "%s", v);
        any = true;
    }
    if ((read_cfg(OLD_IME, buf, sizeof buf) &&
         key_value(buf, "lang=", v, sizeof v))) {
        snprintf(ime, sizeof ime, "%s", v);
        any = true;
    }
    if ((read_cfg(OLD_KBD, buf, sizeof buf) &&
         key_value(buf, "locale=", v, sizeof v))) {
        snprintf(kbd, sizeof kbd, "%s", v);
        any = true;
    }
    return any;
}

// 読んだ設定を各所へ渡す。知らない値は日本語（IME）・英語（キーボード）に戻す
static void apply(void) {
    fstr_request(lang); // 表示の言語のファイルを読む（次の filer_work）
    if ((!ime_set_language(ime)))
        snprintf(ime, sizeof ime, "ja"); // 知らない値なら日本語へ
    if ((!kbd_set_locale(kbd))) {
        snprintf(kbd, sizeof kbd, "en");
        kbd_set_locale(kbd);
    } // 知らない値なら英語へ
}

// ファイラーの長い仕事から: 頼まれていれば設定を読む（古い 3 つのファイルからの引き継ぎも）・書く。読み書きの間は FB を隠す
void settings_work(void) {
    const bool load = ((want_load && (!want_save)));
    if (((!load) && (!want_save)))
        return;
    want_load = false;
    bool save = want_save;
    want_save = false;
    const bool fb = vga_fb_visible();
    if (fb)
        vga_set_fb_visible(false);
    if (load) {
        char buf[512];
        if (read_cfg(CFG_PATH, buf, sizeof buf)) {
            parse_new(buf);
        } else if (migrate_old()) { // 古い設定を引き継ぐ
            save = true;
            printf("[settings] migrated old locale.cfg / ime.cfg / kbd.cfg\n");
        }
        apply();
        fwp_request(); // 起動直後に壁紙を反映（未設定なら黒地のまま）
        music_cfg_ensure_default(); // S:/SystemSettings/Music.cfg（無ければ見本。S: の書き込みはアプリ時間だけ）
        fonts_cfg_ensure_default(); // S:/SystemSettings/Fonts.cfg（推奨フォントの置き場）
        if ((!boot_loaded)) {
            boot_loaded = true;
            boot_shell_pending = boot_shell;
        }
        printf(
            "[settings] lang=%s ime=%s kbd=%s wp='%s' brightness=%u%% boot=%s (S:/SystemSettings/SystemSettings.cfg)\n",
            lang, ime, kbd, wallpaper, wallpaper_brightness,
            (boot_shell ? "shell" : "filer"));
    }
    if (save) {
        char buf[400];
        const int n = snprintf(buf, sizeof buf,
                               "lang=%s\nime=%s\nkbd=%s\nwallpaper=%s\n"
                               "wallpaper_brightness=%u\nboot=%s\n",
                               lang, ime, kbd, wallpaper,
                               wallpaper_brightness,
                               (boot_shell ? "shell" : "filer"));
        rbfs_err_t e = rbfs_write(CFG_PATH, (const uint8_t *)buf, (uint32_t)n);
        if (e) { // 一覧・下書きの置き場を返して、もう一度だけ試す
            (void)app_sram_reclaim();
            e = rbfs_write(CFG_PATH, (const uint8_t *)buf, (uint32_t)n);
        }
        if (e)
            printf(
                "[settings] could not write S:/SystemSettings/SystemSettings.cfg (%s)\n",
                rbfs_strerror(e));
        else
            printf(
                "[settings] saved lang=%s ime=%s kbd=%s wp='%s' brightness=%u%%\n",
                lang, ime, kbd, wallpaper, wallpaper_brightness);
    }
    rbfs_finish();
    if (fb)
        vga_set_fb_visible(true);
}
