// sgnanoime をエディタに繋ぐアダプタ。
//
// 旧 ime.c はローマ字 -> かなだけだった。ここでは ../sgnano_ime の
// libsgnanoime を呼び、連文節変換・文節選択・学習・ユーザー辞書を使う。
//
// ホスト（sgnano_textsim）では S: を SGNANOIME_SD_ROOT / --sd / 環境変数
// SGNANOIME_SD / 実行ファイルの隣の sd/ に写す。実機へ戻すときは
// SGNANOIME_SGNANO を定義し、sgime_dict_open_sgnano + sgime_io_sgnano を使う。
#if !defined(SGNANOIME_HOST)
#define SGNANOIME_SGNANO 1
#endif

#include "filer/ime.h"
#include "filer/filer.h"
#include "input/keycode.h"
#if defined(SGNANOIME_SGNANO)
#include "pico/stdlib.h"
#endif

#include "sgnanoime.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

#ifndef SGNANOIME_SD_ROOT
#define SGNANOIME_SD_ROOT "sd"
#endif

#if defined(SGNANOIME_SGNANO)
#include "mem/appmem.h"
#include "filer/imeheap.h"
#include "psram/psram.h"
#include "hardware/xip_cache.h"
#include "hardware/regs/addressmap.h"
#endif

static sgime_t *g_ime;
static sgime_dict_t *g_dict;
static sgime_io_t *g_io;
static int g_mode = IME_OFF;
static sgime_lang_t g_lang = SGIME_LANG_JA;
static bool g_no_dict;
static bool g_storage_dict;
static sgime_storage_t *g_storage;
static bool g_jp_prediction = true;
static bool g_init_wanted, g_init_busy;
static uint32_t g_saved_commits; // 前に保存したときの確定の回数
static uint32_t g_seen_commits;
#if defined(SGNANOIME_SGNANO)
static volatile bool g_saving;     // アプリのタスクが学習を保存している
static volatile uint32_t g_key_us; // 最後に IME へキーが来た時刻
#endif
// 辞書を引いている（2026-11-15）: 監督のタスクはファイラーのフレームを待つ間ウォッチドッグを 5 秒まで撫でる。長い文の変換で
// 辞書の読み出しが続くとそれを越えて再起動したので、この間は 30 秒まで撫でる（ftask.c）
static volatile int g_work;
bool ime_working(void) {
    return ((g_work > 0));
}
// 言語の切り替えを頼まれた（ファイラータスクから。2026-11-15）: 閉じるのもアプリタスクで（閉じるとき学習・ユーザー辞書を S: へ書く。
// S: の書き込みはアプリ時間に進むので、アプリ時間の中のファイラータスクで書くと待ち合って止まり、ウォッチドッグで再起動した）
static int g_lang_pending = -1;
static bool g_pending_on;
#if defined(SGNANOIME_SGNANO)
extern bool app_is_app_task(void);
extern void app_yield_any(void);
#endif
#define IME_PREEDIT_MAX 512u
#define IME_MSG_MAX 256u
static char *g_preedit;
static char *g_msg;
#if !defined(SGNANOIME_SGNANO)
static char g_sd_root[512];
static char g_resolved_sd[512];
#endif
static char g_domain[32] = "general";
static char g_learn_path[256];
static char g_user_path[256];

static void ime_buffers(void) {
    if ((!g_preedit)) {
#if defined(SGNANOIME_SGNANO)
        g_preedit =
            (char *)app_alloc_psram_high(IME_PREEDIT_MAX, 4, "ime preedit");
        g_msg = (char *)app_alloc_psram_high(IME_MSG_MAX, 4, "ime msg");
#else
        g_preedit = (char *)malloc(IME_PREEDIT_MAX);
        g_msg = (char *)malloc(IME_MSG_MAX);
#endif
        if (g_preedit)
            g_preedit[0] = 0;
        if (g_msg)
            g_msg[0] = 0;
    }
}

#if defined(SGNANOIME_SGNANO)
// IME の置き場（2026-11-15、imeheap.c）: 1 つずつ app_alloc_psram で取ると、アプリの作業領域の数の上限（96）を使い切り、
// 文節の候補を作る途中で取れなくなった。256KB の塊を PSRAM のキャッシュの窓で持ち、その中で配る
// （music.c と同じ作法: 取ったらキャッシュの行を捨て、返すときは書き戻して捨ててから返す）
static uintptr_t ih_off(const void *c) {
    return (((uintptr_t)c - XIP_BASE));
}
static uint32_t ih_lines(size_t n) {
    return (((((uint32_t)n + XIP_CACHE_LINE_SIZE) - 1u) &
             (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
}
static void *ih_get(size_t n) {
    void *u = app_alloc_psram_high(n, 8, "sgnanoime");
    if ((!u))
        return NULL;
    void *c = (void *)(((uintptr_t)u - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE);
    xip_cache_invalidate_range(ih_off(c), ih_lines(n));
    return c;
}
static void ih_put(void *c, size_t n) {
    xip_cache_clean_range(ih_off(c), ih_lines(n));
    xip_cache_invalidate_range(ih_off(c), ih_lines(n));
    app_free_psram(
        (void *)(((uintptr_t)c - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE));
}
static void *sgnano_alloc(void *ctx, size_t n) {
    (void)ctx;
    static bool ready;
    if ((!ready)) {
        static const imeh_backend_t b = {ih_get, ih_put};
        imeh_init((&b));
        ready = true;
    }
    void *p = imeh_alloc(n);
    if ((!p))
        printf("[ime] out of memory (%lu bytes; %lu KB in %lu chunks)\n",
               (unsigned long)n, (unsigned long)(imeh_used() / 1024u),
               (unsigned long)imeh_chunks());
    return p;
}
static void sgnano_free(void *ctx, void *p) {
    (void)ctx;
    imeh_free(p);
}
static const sgime_alloc_t g_alloc = {sgnano_alloc, sgnano_free, NULL};
#endif

static const struct {
    uint16_t c;
    uint8_t m;
} HALF_KANA[0x56] = {
    // 全角カタカナ U+30A1.. -> 半角（基の字・濁点 1 / 半濁点 2。2026-11-15 に作った表）
    {0xFF67, 0}, {0xFF71, 0}, {0xFF68, 0}, {0xFF72, 0}, {0xFF69, 0},
    {0xFF73, 0}, {0xFF6A, 0}, {0xFF74, 0}, {0xFF6B, 0}, {0xFF75, 0},
    {0xFF76, 0}, {0xFF76, 1}, {0xFF77, 0}, {0xFF77, 1}, {0xFF78, 0},
    {0xFF78, 1}, {0xFF79, 0}, {0xFF79, 1}, {0xFF7A, 0}, {0xFF7A, 1},
    {0xFF7B, 0}, {0xFF7B, 1}, {0xFF7C, 0}, {0xFF7C, 1}, {0xFF7D, 0},
    {0xFF7D, 1}, {0xFF7E, 0}, {0xFF7E, 1}, {0xFF7F, 0}, {0xFF7F, 1},
    {0xFF80, 0}, {0xFF80, 1}, {0xFF81, 0}, {0xFF81, 1}, {0xFF6F, 0},
    {0xFF82, 0}, {0xFF82, 1}, {0xFF83, 0}, {0xFF83, 1}, {0xFF84, 0},
    {0xFF84, 1}, {0xFF85, 0}, {0xFF86, 0}, {0xFF87, 0}, {0xFF88, 0},
    {0xFF89, 0}, {0xFF8A, 0}, {0xFF8A, 1}, {0xFF8A, 2}, {0xFF8B, 0},
    {0xFF8B, 1}, {0xFF8B, 2}, {0xFF8C, 0}, {0xFF8C, 1}, {0xFF8C, 2},
    {0xFF8D, 0}, {0xFF8D, 1}, {0xFF8D, 2}, {0xFF8E, 0}, {0xFF8E, 1},
    {0xFF8E, 2}, {0xFF8F, 0}, {0xFF90, 0}, {0xFF91, 0}, {0xFF92, 0},
    {0xFF93, 0}, {0xFF6C, 0}, {0xFF94, 0}, {0xFF6D, 0}, {0xFF95, 0},
    {0xFF6E, 0}, {0xFF96, 0}, {0xFF97, 0}, {0xFF98, 0}, {0xFF99, 0},
    {0xFF9A, 0}, {0xFF9B, 0}, {0xFF9C, 0}, {0xFF9C, 0}, {0xFF72, 0},
    {0xFF74, 0}, {0xFF66, 0}, {0xFF9D, 0}, {0xFF73, 1}, {0xFF76, 0},
    {0xFF79, 0}};
// UTF-8 のひらがな・カタカナを半角にする（2026-11-15、ユーザー指示）。kata = 半角カタカナ（U+FF61..）、偽なら半角ひらがな
// （フォント ROM の U+F766..F79D。半角カタカナ U+FF66..FF9D から 0x800 引いた位置に同じ並び。長音 ｰ と ﾞ ﾟ は半角カタカナの字）。
// 濁点・半濁点は字のあとに ﾞ（U+FF9E）・ﾟ（U+FF9F）。半角の無い字（ゎ以外の ゐ ゑ は イ エ に）はそのまま
static size_t put_cp(char *dst, size_t n, size_t cap, uint32_t cp) {
    if (((n + 4) >= cap))
        return n;
    if ((cp < 0x80)) {
        dst[(n++)] = (char)cp;
        return n;
    }
    if ((cp < 0x800)) {
        dst[(n++)] = (char)(0xC0u | (cp >> 6));
        dst[(n++)] = (char)(0x80u | (cp & 0x3Fu));
        return n;
    }
    dst[(n++)] = (char)(0xE0u | (cp >> 12));
    dst[(n++)] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    dst[(n++)] = (char)(0x80u | (cp & 0x3Fu));
    return n;
}
static void kana_to_half(const char *src, char *dst, size_t cap, bool kata) {
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)src;
         ((*p) && ((n + 8) < cap));) {
        uint32_t cp;
        unsigned l;
        if ((p[0] < 0x80)) {
            cp = p[0];
            l = 1;
        } else if ((((p[0] & 0xE0) == 0xC0) && p[1])) {
            cp = ((((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F)));
            l = 2;
        } else if (((((p[0] & 0xF0) == 0xE0) && p[1]) && p[2])) {
            cp = (((((uint32_t)(p[0] & 0x0F) << 12) |
                    ((uint32_t)(p[1] & 0x3F) << 6)) |
                   (p[2] & 0x3F)));
            l = 3;
        } else {
            dst[(n++)] = (char)(*(p++));
            continue;
        }
        p += l;
        uint32_t k = ((((cp >= 0x3041u) && (cp <= 0x3096u))
                           ? (cp + 0x60u)
                           : cp)); // ひらがな -> カタカナにそろえる
        uint32_t out = 0, mark = 0;
        if ((((k >= 0x30A1u) && (k <= 0x30F6u)) &&
             HALF_KANA[(k - 0x30A1u)].c)) {
            out = HALF_KANA[(k - 0x30A1u)].c;
            mark = (((HALF_KANA[(k - 0x30A1u)].m == 1)
                         ? 0xFF9Eu
                         : ((HALF_KANA[(k - 0x30A1u)].m == 2) ? 0xFF9Fu : 0u)));
            if (((((!kata) && (out >= 0xFF66u)) && (out <= 0xFF9Du)) &&
                 (out != 0xFF70u)))
                out -= 0x800u; // 半角ひらがな
        } else if ((k == 0x30FCu))
            out = 0xFF70u; // ー
        else if ((k == 0x3002u))
            out = 0xFF61u;
        else if ((k == 0x300Cu))
            out = 0xFF62u;
        else if ((k == 0x300Du))
            out = 0xFF63u;
        else if ((k == 0x3001u))
            out = 0xFF64u;
        else if ((k == 0x30FBu))
            out = 0xFF65u;
        else if ((k == 0x309Bu))
            out = 0xFF9Eu;
        else if ((k == 0x309Cu))
            out = 0xFF9Fu;
        else
            out = cp;
        n = put_cp(dst, n, cap, out);
        if (mark)
            n = put_cp(dst, n, cap, mark);
    }
    dst[n] = '\0';
}

// UTF-8 のひらがなをカタカナにする（それ以外はそのまま）
static void hira_to_kata(const char *src, char *dst, size_t cap) {
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)src;
         ((*p) && ((n + 4) < cap));) {
        if ((((p[0] == 0xE3) && ((p[1] == 0x81) || (p[1] == 0x82))) && p[2])) {
            uint32_t cp = (((((uint32_t)(p[0] & 0x0F) << 12) |
                             ((uint32_t)(p[1] & 0x3F) << 6)) |
                            (p[2] & 0x3F)));
            if (((cp >= 0x3041u) && (cp <= 0x3096u)))
                cp += 0x60u;
            dst[(n++)] = (char)(0xE0u | (cp >> 12));
            dst[(n++)] = (char)(0x80u | ((cp >> 6) & 0x3F));
            dst[(n++)] = (char)(0x80u | (cp & 0x3F));
            p += 3;
            continue;
        }
        dst[(n++)] = (char)(*(p++));
    }
    dst[n] = '\0';
}

#if !defined(SGNANOIME_SGNANO)
void ime_set_sd_root(const char *path) {
    snprintf(g_sd_root, sizeof g_sd_root, "%s", (path ? path : ""));
}

const char *ime_sd_root(void) {
    if (g_resolved_sd[0])
        return g_resolved_sd;
    if (g_sd_root[0])
        return g_sd_root;
    return "";
}
#endif

void ime_set_domain(const char *domain) {
    const char *src = (((domain && domain[0]) ? domain : "general"));
    size_t n = 0;
    for (; (src[n] && ((n + 1) < sizeof g_domain)); (n++)) {
        const unsigned char c = (unsigned char)src[n];
        if ((((!isalnum(c)) && (c != '-')) && (c != '_')))
            break;
        g_domain[n] = (char)c;
    }
    g_domain[n] = '\0';
    if ((!g_domain[0]))
        snprintf(g_domain, sizeof g_domain, "general");
}

const char *ime_domain(void) {
    return g_domain;
}

static void build_domain_paths(void) {
    g_learn_path[0] = ((g_user_path[0] = '\0'));
    if ((strcmp(g_domain, "general") == 0))
        return;
    snprintf(g_learn_path, sizeof g_learn_path,
             "S:/SystemSettings/SgnanoIME/domains/%s/learn.dat", g_domain);
    snprintf(g_user_path, sizeof g_user_path,
             "S:/SystemSettings/SgnanoIME/domains/%s/user.tsv", g_domain);
}

static const ime_lang_info_t IME_LANGS[IME_LANG_COUNT] = {
    {"ja", "日本語"},
    {"en", "English"},
    {"ko", "한국어"},
};

int ime_language(void) {
    return (((g_lang == SGIME_LANG_EN)
                 ? IME_LANG_EN
                 : ((g_lang == SGIME_LANG_KO) ? IME_LANG_KO : IME_LANG_JA)));
}

bool ime_set_language(const char *code) {
    int target = -1;
    for (int i = 0; (i < IME_LANG_COUNT); (i++))
        if ((code && (!strcmp(code, IME_LANGS[i].code))))
            target = i;
    if ((target < 0))
        return false;
    const sgime_lang_t nl =
        (((target == IME_LANG_EN)
              ? SGIME_LANG_EN
              : ((target == IME_LANG_KO) ? SGIME_LANG_KO : SGIME_LANG_JA)));
    if ((nl == ((g_lang_pending >= 0) ? (sgime_lang_t)g_lang_pending : g_lang)))
        return true;
    const bool was_on =
        (((g_lang_pending >= 0) ? g_pending_on : (g_mode != IME_OFF)));
#if defined(SGNANOIME_SGNANO)
    const bool defer = (!app_is_app_task());
#else
    const bool defer = false;
#endif
    if ((defer && g_ime)) { // 閉じる・作るはアプリタスク（ime_work）で
        g_lang_pending = (int)nl;
        g_pending_on = was_on;
        g_mode = IME_OFF;
        g_init_wanted = true;
        return true;
    }
    g_lang_pending = -1;
    if (g_ime)
        ime_shutdown();
    g_lang = nl;
    g_mode = IME_OFF;
    g_init_wanted = false;
    if (was_on) {
        if (defer) { // ファイラータスクからは作らない
            g_mode = IME_HIRA;
            g_init_wanted = true;
            return true;
        }
        g_init_busy = true;
        const bool ok = ime_init();
        g_init_busy = false;
        if ((!ok))
            return false;
        g_mode = IME_HIRA;
        if ((g_ime && (g_lang == SGIME_LANG_JA)))
            sgime_set_prediction(g_ime, g_jp_prediction);
    }
    return true;
}

const char *ime_cycle_language(void) {
    const int next = (((ime_language() + 1) % IME_LANG_COUNT));
    ime_set_language(IME_LANGS[next].code);
    return ime_language_code();
}

unsigned ime_languages(ime_lang_info_t *out, unsigned max) {
    unsigned n = 0;
    for (unsigned i = 0; ((i < IME_LANG_COUNT) && (n < max)); (i++))
        out[(n++)] = IME_LANGS[i];
    return n;
}

const char *ime_state_label(void) {
    if ((g_mode == IME_OFF))
        return "A";
    if ((ime_language() == IME_LANG_KO))
        return "한";
    if ((ime_language() == IME_LANG_EN))
        return ((ime_predicting() ? "予" : "英"));
    if (ime_converting())
        return ((ime_predicting() ? "予" : "漢"));
    return (((g_mode == IME_HIRA)
                 ? "あ"
                 : ((g_mode == IME_KATA)
                        ? "カ"
                        : ((g_mode == IME_HKATA)
                               ? "ｶ"
                               : "\xEF\x9D\xB1")))); // 半角の ｶ / あ（U+F771）
}

const char *ime_language_code(void) {
    return sgime_language_code(g_lang);
}

const char *ime_language_name(void) {
    return IME_LANGS[ime_language()].name;
}

const char *ime_engine_name(void) {
    return sgime_engine_name(g_lang);
}

bool ime_kana_only(void) {
    return ((g_ime && sgime_kana_only(g_ime)));
}

void ime_set_no_dictionary(bool on) {
    g_no_dict = on;
}

void ime_set_storage_dictionary(bool on) {
    g_storage_dict = on;
}

#if !defined(SGNANOIME_SGNANO)
static bool host_dict_exists(const char *root) {
    char path[1200];
    snprintf(path, sizeof path, "%s/SystemFiles/SgnanoIME/sgnanoime.dic", root);
    FILE *f = fopen(path, "rb");
    if (f) {
        fclose(f);
        return true;
    }
    return false;
}

static bool host_exe_dir(char *out, size_t cap) {
#if defined(_WIN32)
    char buf[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)sizeof buf);
    if (((!n) || (n >= sizeof buf)))
        return false;
    char *slash = strrchr(buf, '\\');
    if ((!slash))
        slash = strrchr(buf, '/');
    if ((!slash))
        return false;
    *slash = '\0';
    snprintf(out, cap, "%s", buf);
    return true;
#elif defined(__linux__)
    char buf[1024];
    ssize_t n = readlink("/proc/self/exe", buf, (sizeof buf - 1));
    if ((n <= 0))
        return false;
    buf[n] = '\0';
    char *slash = strrchr(buf, '/');
    if ((!slash))
        return false;
    *slash = '\0';
    snprintf(out, cap, "%s", buf);
    return true;
#else
    (void)out;
    (void)cap;
    return false;
#endif
}

static bool host_resolve_sd(void) {
    if (g_no_dict)
        return false;
    const char *cand[8];
    int n = 0;
    if (g_sd_root[0])
        cand[(n++)] = g_sd_root;
    const char *env = getenv("SGNANOIME_SD");
    if ((env && (*env)))
        cand[(n++)] = env;
    cand[(n++)] = "sd";

    char exe[1024];
    static char exe_sd[1200];
    if (host_exe_dir(exe, sizeof exe)) {
        snprintf(exe_sd, sizeof exe_sd, "%s/sd", exe);
        cand[(n++)] = exe_sd;
    }
    cand[(n++)] = SGNANOIME_SD_ROOT;

    for (int i = 0; (i < n); (i++)) {
        if (((!cand[i]) || (!(*cand[i]))))
            continue;
        if (host_dict_exists(cand[i])) {
            snprintf(g_resolved_sd, sizeof g_resolved_sd, "%s", cand[i]);
            return true;
        }
    }
    snprintf(
        g_msg, IME_MSG_MAX,
        "辞書が見つかりません。SGNANOIME_SD か --sd で sd/ を指定してください"
        "（探した所: %.100s）",
        (g_sd_root[0] ? g_sd_root : SGNANOIME_SD_ROOT));
    return false;
}
#endif

bool ime_init(void) {
    if (g_ime)
        return true;
    ime_buffers();
    if (g_msg)
        g_msg[0] = '\0';
    bool storage_failed = false;

    if ((g_lang != SGIME_LANG_JA)) {
        sgime_config_t cfg = {0};
        cfg.language = g_lang;
        cfg.load_learning = false;
        cfg.autosave_learning = false;
#if defined(SGNANOIME_SGNANO)
        cfg.alloc = (&g_alloc);
#endif
        g_ime = sgime_create((&cfg));
        if ((!g_ime)) {
            snprintf(g_msg, IME_MSG_MAX, "IME を作れません (%s)",
                     sgime_language_code(g_lang));
            return false;
        }
        g_mode = IME_OFF;
        return true;
    }

#if defined(SGNANOIME_SGNANO)
    if ((!g_no_dict)) {
        // 辞書は USB の SgnanoIME フォルダを先に探す（S: は 4MB で 7.1MB の辞書が入らない）。
        // 2026-11-15: A: と B: だけでなく、つながっているドライブを A から順に全部（区画ごとに文字が付くので、
        // ドライブが増えると辞書の入った区画が G: などになる）。最後に S: の既定の場所
        static char dict_buf[27][32];
        const char *dict_paths[27];
        unsigned nd = 0;
        for (char l = 'A'; (l <= 'Z'); (l++)) {
            filer_drive_t d;
            if (((l == 'S') || (!filer_drive_lookup(l, (&d)))))
                continue;
            snprintf(dict_buf[nd], sizeof dict_buf[nd],
                     "%c:/SgnanoIME/sgnanoime.dic", l);
            dict_paths[nd] = dict_buf[nd];
            nd++;
        }
        dict_paths[(nd++)] = SGIME_DICT_DEFAULT_PATH;
        for (unsigned i = 0; ((i < nd) && (!g_dict)); (i++)) {
            const uint32_t t0 = time_us_32();
            printf("[ime] dict try %s\n", dict_paths[i]);
            g_storage = sgime_storage_sgnano_open(dict_paths[i], (&g_alloc));
            printf("[ime] storage %s in %lu ms\n",
                   (g_storage ? "ok" : "FAILED"),
                   (unsigned long)((time_us_32() - t0) / 1000u));
            if (g_storage) {
                const uint32_t t1 = time_us_32();
                g_dict = sgime_dict_open_storage(g_storage, (&g_alloc));
                printf("[ime] dict %s in %lu ms\n", (g_dict ? "ok" : "FAILED"),
                       (unsigned long)((time_us_32() - t1) / 1000u));
                if (g_dict)
                    break;
                sgime_storage_sgnano_close(g_storage);
                g_storage = NULL;
            }
            if ((!strcmp(dict_paths[i], SGIME_DICT_DEFAULT_PATH))) {
                const uint32_t t1 = time_us_32();
                g_dict = sgime_dict_open_sgnano(dict_paths[i], (&g_alloc));
                printf("[ime] map %s in %lu ms\n", (g_dict ? "ok" : "FAILED"),
                       (unsigned long)((time_us_32() - t1) / 1000u));
            }
        }
    }
    g_io = sgime_io_sgnano();
    build_domain_paths();
    sgime_config_t cfg = {0};
    cfg.dict = g_dict; // NULL なら Jinenjyo がかな入力へ落ちる
    cfg.alloc = (&g_alloc);
    cfg.io = g_io;
    cfg.learn_path = ((g_learn_path[0] ? g_learn_path : NULL));
    cfg.user_path = ((g_user_path[0] ? g_user_path : NULL));
    cfg.load_learning = true;
    cfg.autosave_learning = false; // 保存は autosave_due / ime_autosave で
    g_ime = sgime_create((&cfg));
    if (g_ime)
        sgime_set_preview(
            g_ime,
            true); // 打っている間に文節に区切っておく（2026-11-15。Space はそれを使う）
    if ((!g_ime)) {
        snprintf(g_msg, IME_MSG_MAX, "IME を作れません");
        if (g_dict)
            sgime_dict_close(g_dict);
        g_dict = NULL;
        return false;
    }
#else
    if (host_resolve_sd()) {
        g_io = sgime_io_host_open(g_resolved_sd);
        if ((g_io && g_storage_dict)) {
            char dict_path[1200];
            snprintf(dict_path, sizeof dict_path,
                     "%s/SystemFiles/SgnanoIME/sgnanoime.dic", g_resolved_sd);
            g_storage = sgime_storage_host_open(dict_path, NULL);
            if (g_storage)
                g_dict = sgime_dict_open_storage(g_storage, NULL);
            if (g_dict)
                fprintf(stderr, "[ime] dictionary: storage page cache\n");
            if (((!g_dict) && g_storage)) {
                sgime_storage_host_close(g_storage);
                g_storage = NULL;
            }
            if ((!g_dict))
                storage_failed = true;
        }
        if (((!g_dict) && g_io)) {
            g_dict = sgime_dict_open_io(g_io, SGIME_DICT_DEFAULT_PATH, NULL);
            if ((g_dict && g_storage_dict))
                fprintf(stderr, "[ime] dictionary: memory fallback\n");
        }
    }
    build_domain_paths();
    sgime_config_t cfg = {0};
    cfg.dict = g_dict; // NULL なら Jinenjyo がかな入力へ落ちる
    cfg.io = g_io;
    cfg.learn_path = ((g_learn_path[0] ? g_learn_path : NULL));
    cfg.user_path = ((g_user_path[0] ? g_user_path : NULL));
    cfg.load_learning = true;
    cfg.autosave_learning = true;
    g_ime = sgime_create((&cfg));
    if (g_ime)
        sgime_set_preview(g_ime,
                          true); // 入力中の区切り（ホストの試しも同じに）
    if ((!g_ime)) {
        snprintf(g_msg, IME_MSG_MAX, "IME を作れません");
        if (g_dict)
            sgime_dict_close(g_dict);
        if (g_io)
            sgime_io_host_dispose(g_io);
        g_dict = NULL;
        g_io = NULL;
        return false;
    }
#endif

    if (ime_kana_only()) {
        snprintf(g_msg, IME_MSG_MAX,
                 "辞書が見つかりません。ひらがな/カタカナ入力だけになります");
    } else if (storage_failed) {
        snprintf(
            g_msg, IME_MSG_MAX,
            "USB辞書のランダム読み出しに失敗しました。通常の読み出しを使います");
    }
    g_mode = IME_OFF;
    g_saved_commits = 0;
    g_seen_commits = 0;
    return true;
}

#if defined(SGNANOIME_SGNANO)
// 学習とユーザー辞書の保存（2026-12-11）。以前は 16 回目の確定の中で書いて
// いた。S: の書き込みはアプリのタスクがアプリ時間に進めるが、ファイラーの
// タスクの中で確定すると、アプリのタスクはその終わりを待っているので、
// 待ち合ってウォッチドッグで再起動した。ファイラーの分はアプリのタスクが
// （ime_work）、打つ手が止まったときに書く
#define SAVE_COMMITS 16u     // これだけ確定したら、手が 1 秒止まったとき
#define SAVE_PAUSE_MS 1000u
#define SAVE_IDLE_MS 60000u  // 少なくても、1 分触らなければ

static bool autosave_due(void) {
    if (((!g_ime) || (g_lang != SGIME_LANG_JA)))
        return false;
    const uint32_t n = sgime_commit_count(g_ime);
    if ((n == g_saved_commits))
        return false;
    const uint32_t idle = (((time_us_32() - g_key_us) / 1000u));
    if ((n != g_seen_commits)) {
        g_seen_commits = n;
        return false;
    }
    return (((((n - g_saved_commits) >= SAVE_COMMITS) &&
             (idle >= SAVE_PAUSE_MS)) ||
            (idle >= SAVE_IDLE_MS)));
}

// 失敗しても、次の確定までは試し直さない（毎フレームくり返さない）
static void ime_autosave(void) {
    g_saved_commits = sgime_commit_count(g_ime);
    g_saving = true;
    const int r = sgime_save_changes(g_ime);
    g_saving = false;
    if ((r != SGIME_OK))
        printf("[ime] autosave failed (%d)\n", r);
}
#endif

void ime_shutdown(void) {
    if (g_ime) {
        if ((g_lang == SGIME_LANG_JA)) {
            sgime_learn_save(g_ime);
            sgime_user_save(g_ime);
        }
        sgime_destroy(g_ime);
        g_ime = NULL;
    }
    if (g_dict) {
        sgime_dict_close(g_dict);
        g_dict = NULL;
    }
    if (g_storage) {
#if defined(SGNANOIME_SGNANO)
        sgime_storage_sgnano_close(g_storage);
#else
        sgime_storage_host_close(g_storage);
#endif
        g_storage = NULL;
    }
#if defined(SGNANOIME_SGNANO)
    g_io = NULL; // static
#else
    if (g_io) {
        sgime_io_host_dispose(g_io);
        g_io = NULL;
    }
#endif
    g_mode = IME_OFF;
}

bool ime_initializing(void) {
    return g_init_busy;
}

// アプリ（監督）タスクだけが IME を作る。ファイラータスクが F12 を押したときは
// ここで作らず、次の filer_work（アプリタスク）で作る（2026-11-03: USB 待ちで
// アプリのループが止まり、ウォッチドッグで再起動していた）。
bool ime_work(void) {
#if defined(SGNANOIME_SGNANO)
    // シェル・言語の画面の分は、確定したタスクが ime_key の終わりで書く
    if ((autosave_due() && (!filer_language_active())))
        ime_autosave();
#endif
    if ((!g_init_wanted))
        return false;
    g_init_wanted = false;
    if ((g_lang_pending >=
         0)) { // 言語の切り替え（ファイラータスクから頼まれた）: 閉じてから作る
        if (g_ime)
            ime_shutdown();
        g_lang = (sgime_lang_t)g_lang_pending;
        g_lang_pending = -1;
        if ((!g_pending_on))
            return true;
        g_mode = IME_HIRA;
    }
    if (g_ime)
        return true;
    const int want =
        g_mode; // ime_init は g_mode を OFF にするので、頼まれた状態を覚えておく
#if defined(SGNANOIME_SGNANO)
    const uint32_t t0 = time_us_32();
#endif
    g_init_busy = true;
    const bool ok = ime_init();
    g_init_busy = false;
#if defined(SGNANOIME_SGNANO)
    printf("[ime] init %s in %lu ms (%s)\n", (ok ? "ok" : "FAILED"),
           (unsigned long)((time_us_32() - t0) / 1000u), ime_last_message());
#endif
    if ((!ok)) {
        g_mode = IME_OFF;
        return false;
    }
    g_mode = want;
    if (g_ime)
        sgime_reset(g_ime);
    if ((g_lang == SGIME_LANG_JA))
        sgime_set_prediction(g_ime,
                             ((g_mode == IME_HIRA) ? g_jp_prediction : false));
    return true;
}

void ime_set_mode(int mode) {
#if defined(SGNANOIME_SGNANO)
    if ((((mode != IME_OFF) && (!g_ime)) && (!app_is_app_task()))) {
        g_mode = mode;
        g_init_wanted = true;
        return;
    }
#endif
    if (((mode != IME_OFF) && (!g_ime))) {
        g_init_busy = true;
        const bool ok = ime_init();
        g_init_busy = false;
        if ((!ok)) {
            g_mode = IME_OFF;
            return;
        }
    }
    if ((mode == IME_OFF))
        g_init_wanted = false;
    if (((g_mode == IME_OFF) && (mode != IME_OFF))) {
        if (g_ime)
            sgime_reset(g_ime);
    }
    if (((mode == IME_OFF) && g_ime))
        sgime_reset(g_ime);
    g_mode = mode;
    if ((g_ime && (g_lang == SGIME_LANG_JA))) {
        if ((mode == IME_HIRA))
            sgime_set_prediction(g_ime, g_jp_prediction);
        else
            sgime_set_prediction(g_ime, false);
    }
}

int ime_mode(void) {
    return g_mode;
}

bool ime_converting(void) {
    return ((g_ime && sgime_is_converting(g_ime)));
}

bool ime_predicting(void) {
    return ((g_ime && sgime_is_predicting(g_ime)));
}

bool ime_japanese_prediction(void) {
    return g_jp_prediction;
}

bool ime_toggle_japanese_prediction(void) {
    g_jp_prediction = (!g_jp_prediction);
    if (((g_ime && (g_lang == SGIME_LANG_JA)) && (g_mode == IME_HIRA)))
        sgime_set_prediction(g_ime, g_jp_prediction);
    return g_jp_prediction;
}

bool ime_composing(void) {
    return (
        (g_ime && ((sgime_is_converting(g_ime) || sgime_preedit(g_ime)[0]) ||
                   sgime_romaji_pending(g_ime)[0])));
}

static const char *raw_preedit(void) {
    return ((g_ime ? sgime_preedit(g_ime) : ""));
}

const char *ime_preedit(void) {
    if (((!g_ime) || (!g_preedit)))
        return "";
    const bool conv = sgime_is_converting(g_ime);
    const int sel = ((conv ? sgime_selected_candidate(g_ime) : -1));
    const char *s =
        (((conv && (sel >= 0)) ? sgime_candidate(g_ime, sel) : raw_preedit()));
    if ((!s))
        s = "";
    const char *r = ((conv ? "" : sgime_romaji_pending(g_ime)));
    if (((((g_mode == IME_KATA) || (g_mode == IME_HKATA)) ||
          (g_mode == IME_HHIRA)) &&
         ((!conv) || ime_kana_only()))) {
        if ((g_mode == IME_KATA))
            hira_to_kata(s, g_preedit, ((IME_PREEDIT_MAX - strlen(r)) - 1));
        else
            kana_to_half(s, g_preedit, ((IME_PREEDIT_MAX - strlen(r)) - 1),
                         (g_mode == IME_HKATA));
        const size_t n = strlen(g_preedit);
        snprintf((g_preedit + n), (IME_PREEDIT_MAX - n), "%s", r);
        return g_preedit;
    }
    if ((r && r[0])) {
        snprintf(g_preedit, IME_PREEDIT_MAX, "%s%s", s, r);
        return g_preedit;
    }
    return s;
}

const char *ime_reading(void) {
    return ((g_ime ? sgime_reading(g_ime) : ""));
}

static void copy_commit(char *commit, unsigned n) {
    if (((!commit) || (!n)))
        return;
    commit[0] = '\0';
    if ((!g_ime))
        return;
    // 注音の組成中（声調待ち）は、注音記号そのものを確定しない。
    if (((g_lang == SGIME_LANG_ZH) && (!sgime_is_converting(g_ime))))
        return;
    if ((g_lang == SGIME_LANG_JA))
        sgime_romaji_flush(g_ime);
    const char *s;
    if (ime_kana_only())
        s = ime_preedit();
    else if (sgime_is_converting(g_ime)) {
        const int sel = sgime_selected_candidate(g_ime);
        s = (((sel >= 0) ? sgime_candidate(g_ime, sel) : ime_preedit()));
    } else {
        s = ime_preedit();
    }
    if ((!s))
        return;
    // 呼び手の受け場に入りきらないときは、字の境目で切る。バイト数だけで
    // 切ると、UTF-8 の字の途中で終わって文書が化けた（2026-12-11）。
    size_t len = strlen(s);
    if ((len >= n)) {
        len = ((n - 1u));
        while (((len > 0u) && ((((unsigned char)s[len]) & 0xC0u) == 0x80u)))
            len--;
    }
    memcpy(commit, s, len);
    commit[len] = '\0';
}

void ime_flush(char *commit, unsigned n) {
    if (((!commit) || (!n)))
        return;
    if (((!g_ime) || (!ime_composing()))) {
        commit[0] = '\0';
        return;
    }
    copy_commit(commit, n);
    if (sgime_is_converting(g_ime))
        sgime_commit(g_ime, -1);
    else
        sgime_reset(g_ime);
}

void ime_cancel(void) {
    if (g_ime)
        sgime_reset(g_ime);
}

static bool en_word_char(int key) {
    if (((key >= 'a') && (key <= 'z')))
        return true;
    if (((key >= 'A') && (key <= 'Z')))
        return true;
    if (((key >= '0') && (key <= '9')))
        return true;
    return (((key == '\'') || (key == '-')));
}

static bool ime_key_inner(int key, char *commit, unsigned n);
bool ime_key(int key, char *commit, unsigned n) {
#if defined(SGNANOIME_SGNANO)
    const bool own = (((!app_is_app_task()) && (!filer_task_is_self())));
    while ((own && g_saving))
        app_yield_any(); // 保存の間は辞書の置き場を触らない
    g_key_us = time_us_32();
#endif
    g_work++;
    const bool r = ime_key_inner(key, commit, n);
    if (((g_ime && (g_lang == SGIME_LANG_JA)) &&
         ((!sgime_is_converting(g_ime)) || sgime_is_predicting(g_ime))))
        (void)sgime_preview_update(
            g_ime); // 入力中の区切り（予測を出している間も）
    g_work--;
#if defined(SGNANOIME_SGNANO)
    if (((own && g_ime) && (g_lang == SGIME_LANG_JA))) {
        if (((sgime_commit_count(g_ime) - g_saved_commits) >= SAVE_COMMITS))
            ime_autosave();
    }
#endif
    return r;
}
// 英語: 予測補完。語の区切りで確定して、区切りの字はエディタへ渡す
static bool key_en(int key, char *commit, unsigned n) {
    const bool comp = ime_composing();
    const bool conv = ime_converting();
    switch (key) {
    case KEY_TAB:
        if ((!conv))
            return false;
        sgime_key(g_ime, SGIME_KEY_NEXT);
        return true;
    case ((KEY_MOD_SHIFT | KEY_TAB)):
        if ((!conv))
            return false;
        sgime_key(g_ime, SGIME_KEY_PREV);
        return true;
    case KEY_DOWN:
        if ((!conv))
            return false;
        sgime_key(g_ime, SGIME_KEY_NEXT);
        return true;
    case KEY_UP:
        if ((!conv))
            return false;
        sgime_key(g_ime, SGIME_KEY_PREV);
        return true;
    case KEY_ENTER:
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false; // let the editor insert the newline
    case KEY_BS:
        if ((!comp))
            return false;
        sgime_key(g_ime, SGIME_KEY_BACKSPACE);
        return true;
    case KEY_ESC:
        if ((!comp))
            return false;
        sgime_reset(g_ime);
        return true;
    case KEY_LEFT:
    case KEY_RIGHT:
    case KEY_HOME:
    case KEY_END:
    case KEY_PGUP:
    case KEY_PGDN:
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    default:
        break;
    }
    if ((key >= 0x80)) {
        // Non-ASCII input is not a word character.  Commit the word and
        // let the editor insert the character.
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    }
    if (((key == ' ') ||
         (((key >= 0x20) && (key < 0x7F)) && (!en_word_char(key))))) {
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false; // let the editor insert the delimiter
    }
    if ((key >= 0x20)) {
        sgime_key(g_ime, (uint32_t)key);
        return true;
    }
    return false;
}

// 韓国語（2 ボル式）
static bool key_ko(int key, char *commit, unsigned n) {
    const bool comp = ime_composing();
    const bool conv = ime_converting();
    switch (key) {
    case KEY_ENTER:
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false; // let the editor insert the newline
    case KEY_BS:
        if ((!comp))
            return false;
        sgime_key(g_ime, SGIME_KEY_BACKSPACE);
        return true;
    case KEY_ESC:
        if (conv) {
            sgime_key(g_ime, SGIME_KEY_ESC);
            return true;
        }
        if ((!comp))
            return false;
        sgime_reset(g_ime);
        return true;
    case KEY_TAB:
        if (conv) {
            sgime_key(g_ime, SGIME_KEY_NEXT);
            return true;
        }
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    case ((KEY_MOD_SHIFT | KEY_TAB)):
        if (conv) {
            sgime_key(g_ime, SGIME_KEY_PREV);
            return true;
        }
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    case KEY_DOWN:
        if (conv) {
            sgime_key(g_ime, SGIME_KEY_NEXT);
            return true;
        }
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    case KEY_UP:
        if (conv) {
            sgime_key(g_ime, SGIME_KEY_PREV);
            return true;
        }
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    case KEY_LEFT:
    case KEY_RIGHT:
    case KEY_HOME:
    case KEY_END:
    case KEY_PGUP:
    case KEY_PGDN:
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    default:
        break;
    }
    if ((key >= 0x80)) {
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    }
    if ((((key >= 'A') && (key <= 'Z')) ||
         ((key >= 'a') && (key <= 'z')))) {
        sgime_key(g_ime, (uint32_t)key);
        return true;
    }
    if (((key == ' ') &&
         comp)) { // ハングルは確定だけ（区切りの空白を入れない）
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return true;
    }
    if (((key >= 0x20) && (key < 0x7F))) {
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false; // let the editor insert the delimiter
    }
    return false;
}

// 中国語（台灣）
static bool key_zh(int key, char *commit, unsigned n) {
    const bool comp = ime_composing();
    const bool conv = ime_converting();
    switch (key) {
    case KEY_ENTER:
        if ((!comp))
            return false;
        if (conv)
            copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false; // let the editor insert the newline
    case KEY_BS:
        if ((!comp))
            return false;
        sgime_key(g_ime, SGIME_KEY_BACKSPACE);
        return true;
    case KEY_ESC:
        if ((!comp))
            return false;
        sgime_reset(g_ime);
        return true;
    case KEY_TAB:
    case KEY_DOWN:
        if (conv) {
            sgime_key(g_ime, SGIME_KEY_NEXT);
            return true;
        }
        if (comp)
            sgime_reset(g_ime);
        return false;
    case ((KEY_MOD_SHIFT | KEY_TAB)):
    case KEY_UP:
        if (conv) {
            sgime_key(g_ime, SGIME_KEY_PREV);
            return true;
        }
        if (comp)
            sgime_reset(g_ime);
        return false;
    case KEY_LEFT:
    case KEY_RIGHT:
    case KEY_HOME:
    case KEY_END:
    case KEY_PGUP:
    case KEY_PGDN:
        if ((!comp))
            return false;
        if (conv)
            copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    case ' ':
        if (conv) {
            copy_commit(commit, n);
            sgime_commit(g_ime, -1);
            return true; // Space selects the candidate; no separator
        }
        if (comp) {
            sgime_key(g_ime, SGIME_KEY_SPACE);
            return true;
        }
        return false;
    default:
        break;
    }
    if ((key >= 0x80)) {
        if ((!comp))
            return false;
        if (conv)
            copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    }
    if (((key >= 0x20) && (key < 0x7F))) {
        const uint32_t c =
            ((((key >= 'A') && (key <= 'Z')) ? (uint32_t)((key - 'A') + 'a')
                                             : (uint32_t)key));
        sgime_key(g_ime, c);
        return true;
    }
    return false;
}

// 中国語（中国）
static bool key_zh_cn(int key, char *commit, unsigned n) {
    const bool comp = ime_composing();
    const bool conv = ime_converting();
    switch (key) {
    case KEY_ENTER:
        if ((!comp))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false; // let the editor insert the newline
    case KEY_BS:
        if ((!comp))
            return false;
        sgime_key(g_ime, SGIME_KEY_BACKSPACE);
        return true;
    case KEY_ESC:
        if ((!comp))
            return false;
        sgime_reset(g_ime);
        return true;
    case KEY_TAB:
    case KEY_DOWN:
        if (conv) {
            sgime_key(g_ime, SGIME_KEY_NEXT);
            return true;
        }
        if (comp)
            sgime_reset(g_ime);
        return false;
    case ((KEY_MOD_SHIFT | KEY_TAB)):
    case KEY_UP:
        if (conv) {
            sgime_key(g_ime, SGIME_KEY_PREV);
            return true;
        }
        if (comp)
            sgime_reset(g_ime);
        return false;
    case KEY_LEFT:
    case KEY_RIGHT:
    case KEY_HOME:
    case KEY_END:
    case KEY_PGUP:
    case KEY_PGDN:
        if ((!comp))
            return false;
        if (conv)
            copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    case ' ':
        if ((conv || comp)) {
            copy_commit(commit, n);
            sgime_commit(g_ime, -1);
            return true; // Space selects or commits; no separator
        }
        return false;
    default:
        break;
    }
    if ((key >= 0x80)) {
        if ((!comp))
            return false;
        if (conv)
            copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    }
    if (((((key >= 'a') && (key <= 'z')) ||
          ((key >= 'A') && (key <= 'Z'))) ||
         ((key >= '1') && (key <= '5')))) {
        sgime_key(g_ime, (uint32_t)key);
        return true;
    }
    if (((key == '\'') || (key == '`'))) {
        if ((!comp))
            return false;
        return true; // syllable separator; the core ignores it
    }
    if (((key >= 0x20) && (key < 0x7F))) {
        if ((!comp))
            return false;
        if (conv)
            copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false; // let the editor insert punctuation
    }
    return false;
}

// 中国語（香港）
static bool key_zh_hk(int key, char *commit, unsigned n) {
    const bool comp = ime_composing();
    const bool conv = ime_converting();
    switch (key) {
    case KEY_ENTER:
        if ((!comp))
            return false;
        if (conv)
            copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false; // let the editor insert the newline
    case KEY_BS:
        if ((!comp))
            return false;
        sgime_key(g_ime, SGIME_KEY_BACKSPACE);
        return true;
    case KEY_ESC:
        if ((!comp))
            return false;
        sgime_reset(g_ime);
        return true;
    case KEY_TAB:
    case KEY_DOWN:
        if (conv) {
            sgime_key(g_ime, SGIME_KEY_NEXT);
            return true;
        }
        if (comp)
            sgime_reset(g_ime);
        return false;
    case ((KEY_MOD_SHIFT | KEY_TAB)):
    case KEY_UP:
        if (conv) {
            sgime_key(g_ime, SGIME_KEY_PREV);
            return true;
        }
        if (comp)
            sgime_reset(g_ime);
        return false;
    case KEY_LEFT:
    case KEY_RIGHT:
    case KEY_HOME:
    case KEY_END:
    case KEY_PGUP:
    case KEY_PGDN:
        if ((!comp))
            return false;
        if (conv)
            copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    case ' ':
        if ((conv || comp)) {
            if (conv)
                copy_commit(commit, n);
            sgime_commit(g_ime, -1);
            return true;
        }
        return false;
    default:
        break;
    }
    if ((key >= 0x80)) {
        if ((!comp))
            return false;
        if (conv)
            copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    }
    if ((((key >= 'A') && (key <= 'Z')) ||
         ((key >= 'a') && (key <= 'z')))) {
        sgime_key(g_ime, (uint32_t)key);
        return true;
    }
    if (((key >= 0x20) && (key < 0x7F))) {
        if ((!comp))
            return false;
        if (conv)
            copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return false;
    }
    return false;
}

// 日本語以外で上に無い言語
static bool key_other(int key, char *commit, unsigned n) {
    switch (key) {
    case KEY_ENTER:
        if ((!ime_composing()))
            return false;
        copy_commit(commit, n);
        sgime_commit(g_ime, -1);
        return true;
    case KEY_BS:
        sgime_key(g_ime, SGIME_KEY_BACKSPACE);
        return true;
    case KEY_ESC:
        sgime_reset(g_ime);
        return true;
    default:
        break;
    }
    if (((key >= 0x20) && (key <= 0x10FFFF))) {
        sgime_key(g_ime, (uint32_t)key);
        return true;
    }
    return false;
}

// 日本語: ローマ字 -> かな -> 連文節のカナ漢字変換
static bool key_ja(int key, char *commit, unsigned n) {
    const bool conv = sgime_is_converting(g_ime);
    const bool comp = ime_composing();

    switch (key) {
    case KEY_ENTER:
        if ((!comp))
            return false;
        copy_commit(commit, n);
        if (conv)
            sgime_commit(g_ime, -1);
        else
            sgime_reset(g_ime);
        return true;
    case ' ':
        if ((!comp))
            return false;
        if (conv) {
            if ((sgime_bunsetsu_selected(g_ime) >= 0))
                sgime_bunsetsu_candidate_next(g_ime);
            else
                sgime_key(g_ime, SGIME_KEY_SPACE);
        } else {
            sgime_convert(g_ime);
        }
        return true;
    case KEY_BS:
        if ((!comp))
            return false;
        sgime_key(g_ime, SGIME_KEY_BACKSPACE);
        return true;
    case KEY_ESC:
        if ((!comp))
            return false;
        if (conv)
            sgime_key(g_ime, SGIME_KEY_ESC);
        else
            sgime_reset(g_ime);
        return true;
    case KEY_LEFT:
        if ((!conv))
            return false;
        sgime_bunsetsu_prev(g_ime);
        return true;
    case KEY_RIGHT:
        if ((!conv))
            return false;
        sgime_bunsetsu_next(g_ime);
        return true;
    case ((KEY_MOD_SHIFT | KEY_LEFT)):
        if ((!conv))
            return false;
        if ((sgime_bunsetsu_selected(g_ime) >= 0))
            sgime_bunsetsu_shrink_right(g_ime);
        else
            sgime_key(g_ime, SGIME_KEY_PREV);
        return true;
    case ((KEY_MOD_SHIFT | KEY_RIGHT)):
        if ((!conv))
            return false;
        if ((sgime_bunsetsu_selected(g_ime) >= 0))
            sgime_bunsetsu_extend_right(g_ime);
        else
            sgime_key(g_ime, SGIME_KEY_NEXT);
        return true;
    case KEY_UP:
        if ((!conv))
            return false;
        if (ime_predicting()) {
            sgime_key(g_ime, SGIME_KEY_PREV);
        } else if ((sgime_bunsetsu_selected(g_ime) >= 0)) {
            sgime_bunsetsu_candidate_prev(g_ime);
        }
        return true;
    case KEY_DOWN:
        if ((!conv))
            return false;
        if (ime_predicting()) {
            sgime_key(g_ime, SGIME_KEY_NEXT);
        } else if ((sgime_bunsetsu_selected(g_ime) >= 0)) {
            sgime_bunsetsu_candidate_next(g_ime);
        }
        return true;
    case KEY_TAB:
        // IME on: Tab never inserts a literal tab. Before conversion it starts
        // conversion; during conversion it advances the candidate.
        if ((!comp))
            return true;
        if (conv) {
            if ((sgime_bunsetsu_selected(g_ime) >= 0))
                sgime_bunsetsu_candidate_next(g_ime);
            else
                sgime_key(g_ime, SGIME_KEY_NEXT);
        } else {
            sgime_convert(g_ime);
        }
        return true;
    case ((KEY_MOD_SHIFT | KEY_TAB)):
        if ((!conv))
            return false;
        if ((sgime_bunsetsu_selected(g_ime) >= 0))
            sgime_bunsetsu_candidate_prev(g_ime);
        else
            sgime_key(g_ime, SGIME_KEY_PREV);
        return true;
    case KEY_F(6):
        g_mode = IME_HIRA;
        if (g_ime)
            sgime_set_prediction(g_ime, g_jp_prediction);
        return true;
    case KEY_F(7):
        g_mode = IME_KATA;
        if (g_ime)
            sgime_set_prediction(g_ime,
                                 false); // 予測の候補をやめ、かなをカタカナへ
        return true;
    case KEY_SHIFT_F(6): // 半角ひらがな（2026-11-15）
        g_mode = IME_HHIRA;
        if (g_ime)
            sgime_set_prediction(g_ime, false);
        return true;
    case KEY_SHIFT_F(7): // 半角カタカナ（2026-11-15）
        g_mode = IME_HKATA;
        if (g_ime)
            sgime_set_prediction(g_ime, false);
        return true;
    default:
        break;
    }

    if (((key >= 0x20) && (key < 0x7F))) {
        sgime_key(g_ime, (uint32_t)key);
        return true;
    }
    if (comp) {
        copy_commit(commit, n);
        sgime_reset(g_ime);
        return false;
    }
    return false;
}

static bool ime_key_inner(int key, char *commit, unsigned n) {
    if (((!commit) || (!n)))
        return false;
    commit[0] = '\0';
    if (((g_mode == IME_OFF) || (!g_ime)))
        return false;

    if ((g_lang == SGIME_LANG_EN))
        return key_en(key, commit, n);
    if ((g_lang == SGIME_LANG_KO))
        return key_ko(key, commit, n);
    if ((g_lang == SGIME_LANG_ZH))
        return key_zh(key, commit, n);
    if ((g_lang == SGIME_LANG_ZH_CN))
        return key_zh_cn(key, commit, n);
    if ((g_lang == SGIME_LANG_ZH_HK))
        return key_zh_hk(key, commit, n);
    if ((g_lang != SGIME_LANG_JA))
        return key_other(key, commit, n);
    return key_ja(key, commit, n);
}

int ime_candidate_count(void) {
    return ((g_ime ? sgime_candidate_count(g_ime) : 0));
}
const char *ime_candidate(int index) {
    return ((g_ime ? sgime_candidate(g_ime, index) : NULL));
}
const char *ime_candidate_reading(int index) {
    return ((g_ime ? sgime_candidate_reading(g_ime, index) : NULL));
}
int ime_candidate_cost(int index) {
    return ((g_ime ? sgime_candidate_cost(g_ime, index) : 0));
}
int ime_selected_candidate(void) {
    return ((g_ime ? sgime_selected_candidate(g_ime) : -1));
}
int ime_select_candidate(int index) {
    return ((g_ime ? sgime_select_candidate(g_ime, index) : -1));
}

int ime_bunsetsu_count(void) {
    return ((g_ime
                 ? sgime_bunsetsu_count(g_ime, sgime_selected_candidate(g_ime))
                 : 0));
}
int ime_bunsetsu_selected(void) {
    return ((g_ime ? sgime_bunsetsu_selected(g_ime) : -1));
}
const char *ime_bunsetsu_text(int index) {
    return ((g_ime ? sgime_bunsetsu_text(g_ime, sgime_selected_candidate(g_ime),
                                         index)
                   : NULL));
}
int ime_bunsetsu_next(void) {
    return ((g_ime ? sgime_bunsetsu_next(g_ime) : -1));
}
int ime_bunsetsu_prev(void) {
    return ((g_ime ? sgime_bunsetsu_prev(g_ime) : -1));
}
int ime_bunsetsu_extend_left(void) {
    return ((g_ime ? sgime_bunsetsu_extend_left(g_ime) : -1));
}
int ime_bunsetsu_extend_right(void) {
    return ((g_ime ? sgime_bunsetsu_extend_right(g_ime) : -1));
}
int ime_bunsetsu_candidate_count(void) {
    return ((g_ime ? sgime_bunsetsu_candidate_count(g_ime) : 0));
}
const char *ime_bunsetsu_candidate(int index) {
    return ((g_ime ? sgime_bunsetsu_candidate(g_ime, index) : NULL));
}
int ime_preview_count(void) {
    return (((((g_ime && (g_lang == SGIME_LANG_JA)) && (g_mode != IME_HKATA)) &&
              (g_mode != IME_HHIRA))
                 ? sgime_preview_count(g_ime)
                 : 0));
} // 半角は字の長さが変わるので区切りの線を引かない   // 入力中の区切り（2026-11-15）
int ime_preview_end(int i) {
    return ((g_ime ? sgime_preview_end(g_ime, i) : -1));
}
int ime_bunsetsu_prepare(
    void) { // 選んでいる文節の候補を作る（文には当てない。候補 0 = いまの文節。候補の窓、2026-11-15）
    if ((!g_ime))
        return -1;
    const int sb = sgime_bunsetsu_selected(g_ime);
    if ((sb < 0))
        return -1;
    g_work++;
    const int r =
        sgime_convert_bunsetsu(g_ime, sgime_selected_candidate(g_ime), sb);
    g_work--;
    return r;
}
int ime_bunsetsu_resize(
    int delta) { // 選んでいる文節の右端をかな delta 字ぶん動かす（Shift+← / →、2026-11-15）
    if ((!g_ime))
        return -1;
    g_work++;
    const int r = sgime_bunsetsu_resize(g_ime, delta);
    g_work--;
    return r;
}
int ime_bunsetsu_shrink_right(
    void) { // 選んでいる文節の右端を 1 語縮める（候補の窓の Shift+←、2026-11-15）
    return ((g_ime ? sgime_bunsetsu_shrink_right(g_ime) : -1));
}
int ime_bunsetsu_candidate_select(
    int index) { // 文節の候補を番号で選ぶ（候補の窓、2026-11-15）
    return ((g_ime ? sgime_bunsetsu_select(g_ime, index) : -1));
}
int ime_bunsetsu_candidate_selected(void) {
    return ((g_ime ? sgime_bunsetsu_candidate_selected(g_ime) : -1));
}
int ime_bunsetsu_candidate_next(void) {
    return ((g_ime ? sgime_bunsetsu_candidate_next(g_ime) : -1));
}
int ime_bunsetsu_candidate_prev(void) {
    return ((g_ime ? sgime_bunsetsu_candidate_prev(g_ime) : -1));
}

int ime_user_add_current(void) {
    if ((((!g_ime) || (g_lang != SGIME_LANG_JA)) || ime_kana_only()))
        return -1;
    const char *reading = sgime_reading(g_ime);
    const char *surface = NULL;
    if (sgime_is_converting(g_ime))
        surface = sgime_candidate(g_ime, sgime_selected_candidate(g_ime));
    else if (ime_composing())
        surface = ime_preedit();
    if (((((!reading) || (!reading[0])) || (!surface)) || (!surface[0])))
        return -1;
    int r = sgime_user_add(g_ime, reading, surface, "名詞/普通名詞", 3000);
    if ((r >= 0)) {
        sgime_user_save(g_ime);
        if (sgime_is_converting(g_ime))
            sgime_convert(g_ime);
        snprintf(g_msg, IME_MSG_MAX, "ユーザー辞書に追加: %s → %s", reading,
                 surface);
    } else {
        snprintf(g_msg, IME_MSG_MAX, "ユーザー辞書に追加できません (%s)",
                 sgime_strerror(r));
    }
    return r;
}

int ime_dict_class_count(void) {
    return ((g_dict ? (int)sgime_dict_class_count(g_dict) : 0));
}

const char *ime_dict_class_name(int index) {
    if ((((!g_dict) || (index < 0)) || (index >= ime_dict_class_count())))
        return "";
    return sgime_dict_class_name(g_dict, (uint32_t)index);
}

int ime_user_count(void) {
    return ((g_ime ? sgime_user_count(g_ime) : 0));
}
const char *ime_user_reading(int index) {
    return ((g_ime ? sgime_user_reading(g_ime, index) : NULL));
}
const char *ime_user_surface(int index) {
    return ((g_ime ? sgime_user_surface(g_ime, index) : NULL));
}
int ime_user_cost(int index) {
    return ((g_ime ? sgime_user_cost(g_ime, index) : 0));
}
const char *ime_user_pos(int index) {
    return ((g_ime ? sgime_user_pos(g_ime, index) : ""));
}
int ime_user_remove(int index) {
    if ((!g_ime))
        return -1;
    int r = sgime_user_remove(g_ime, index);
    if ((r == SGIME_OK))
        sgime_user_save(g_ime);
    return r;
}

int ime_user_remove_pair(const char *reading, const char *surface) {
    if ((((!g_ime) || (!reading)) || (!surface)))
        return -1;
    for (int i = (ime_user_count() - 1); (i >= 0); (i--)) {
        const char *r = ime_user_reading(i);
        const char *s = ime_user_surface(i);
        if ((((r && s) && (strcmp(r, reading) == 0)) &&
             (strcmp(s, surface) == 0))) {
            if ((ime_user_remove(i) == SGIME_OK))
                return i;
            return -1;
        }
    }
    return -1;
}

// ---- ホスト（textsim）専用の学習用の口 ----
int ime_feed_utf8(const char *text) {
    if (((!g_ime) || (!text)))
        return -1;
    return sgime_feed_utf8(g_ime, text);
}

int ime_convert_now(void) {
    return ((g_ime ? sgime_convert(g_ime) : -1));
}

int ime_commit_index(int index, char *commit, unsigned n) {
    if ((((!g_ime) || (!commit)) || (!n)))
        return -1;
    commit[0] = '\0';
    if ((index >= 0)) {
        int r = ime_select_candidate(index);
        if ((r != SGIME_OK))
            return r;
    }
    if ((!ime_converting())) {
        ime_flush(commit, n);
        return ((commit[0] ? 0 : -1));
    }
    return ((ime_key(KEY_ENTER, commit, n) ? 0 : -1));
}

int ime_user_add_pair(const char *reading, const char *surface, const char *pos,
                      int cost) {
    if ((((!g_ime) || (!reading)) || (!surface)))
        return -1;
    int r = sgime_user_add(g_ime, reading, surface, pos, cost);
    if ((r >= 0)) {
        sgime_user_save(g_ime);
        snprintf(g_msg, IME_MSG_MAX, "ユーザー辞書に追加: %s → %s", reading,
                 surface);
    } else {
        snprintf(g_msg, IME_MSG_MAX, "ユーザー辞書に追加できません (%s)",
                 sgime_strerror(r));
    }
    return r;
}

int ime_save_state(void) {
    if ((!g_ime))
        return -1;
    int a = sgime_learn_save(g_ime);
    int b = sgime_user_save(g_ime);
    if (((a != SGIME_OK) && (a != SGIME_ERR_UNSUPPORTED)))
        return a;
    if (((b != SGIME_OK) && (b != SGIME_ERR_UNSUPPORTED)))
        return b;
    return 0;
}

int ime_reject(int index) {
    return ((g_ime ? sgime_reject_candidate(g_ime, index) : -1));
}

int ime_feedback(const char *reading, const char *surface, int reward) {
    if ((((!g_ime) || (!reading)) || (!surface)))
        return -1;
    int r = sgime_learn_feedback(g_ime, reading, surface, reward);
    if ((r == SGIME_OK))
        sgime_learn_save(g_ime);
    return r;
}

uint32_t ime_learn_word_count(void) {
    return ((g_ime ? sgime_learn_word_count(g_ime) : 0));
}

uint32_t ime_learn_bigram_count(void) {
    return ((g_ime ? sgime_learn_bigram_count(g_ime) : 0));
}

const char *ime_version(void) {
    return sgime_version_string();
}

const char *ime_dict_revision(void) {
    return ((g_dict ? sgime_dict_revision(g_dict) : "unknown"));
}

const char *ime_last_message(void) {
    return ((g_msg ? g_msg : ""));
}
