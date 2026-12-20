// ファイラーの表示の言語（2026-10-25）。説明は fstr.h
//
// 文字列のファイル（S:/SystemFiles/Locale/<lang>.txt、UTF-8、1 行 1 つ、欄はタブで区切る）:
//   @lang ko                    言語の符号（ファイルの名前と同じ）
//   @name 한국어                 設定の窓に出す名前
//   ui <TAB> 日本語の文 <TAB> 訳          画面の文（L() の鍵は日本語の文）
//   msg.phrase <TAB> 英語 <TAB> 訳        知らせ（fja.c と同じ 4 つの表: phrase・prefix・pattern・word）
//   # で始まる行と空の行は読まない。文の中の \n \t \\ は改行・タブ・逆斜線
// 置き場は PSRAM（読み込んだファイルをその場で区切り、指し示す表を作る）。L() は 32 ビットのハッシュで二分探索
// 【2026-11-17】言語ファイルは全部を 1 つの 7z（S:/SystemFiles/Locale/locales.7z、LZMA のソリッド、辞書 512KB）にまとめて置き、
// 選んだ言語だけを平文の <lang>.txt に展開して読む（ユーザー決定: 平文のままだと 64 言語で S: に入らない）。書庫の中身と大きさが
// 違えば展開し直す（書庫を入れ替えたとき）。切り替えたら、前の言語の平文は消す（書庫にあるものだけ。手で置いたものは残す）。
// 選べる言語の一覧は、書庫の目次と S: の平文の両方から作る
#include "filer/fstr.h"
#include "filer/fja.h"
#include "archive/arcfw.h"
#include "mem/vmem.h"
#include "ruby/rbfs.h"
#include "video/vga.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define LOC_DIR "S:/SystemFiles/Locale"
#define FILE_MAX (256u * 1024u)
#define LOC_ARC LOC_DIR "/locales.7z"

typedef struct {
    uint32_t h;
    const char *ja, *tr;
} ui_t;
typedef struct {
    char *buf; // ファイルの中身（PSRAM、区切ってある）
    ui_t *ui;
    unsigned ui_n;
    pair_t *msg; // 4 つの表をこの順に並べる
    fja_tables_t tabs;
    bool has_msg;
} loc_t;

static loc_t cur; // 読み込んだ言語（buf が NULL ならファームの日本語）
static char lang[8] = "ja", lang_name[32] = "日本語";
static bool want, changed, want_scan, scanned;
static bool
    working; // fstr_work が実際に読んでいる間（2026-11-17、切り替えの窓のため）
static char want_lang[8];
static const char *last_err;
static fstr_lang_t *langs; // PSRAM（scan_langs で取る。2026-10-30）
static unsigned n_langs;

static uint32_t fnv(const char *s) {
    uint32_t h = 2166136261u;
    while ((*s)) {
        h ^= (uint8_t)(*(s++));
        h *= 16777619u;
    }
    return h;
}

const char *L(const char *ja) {
    if (((!cur.ui_n) || (!ja)))
        return ja;
    const uint32_t h = fnv(ja);
    unsigned lo = 0, hi = cur.ui_n;
    while ((lo < hi)) {
        const unsigned m = (((lo + hi) / 2u));
        if ((cur.ui[m].h < h))
            lo = ((m + 1u));
        else
            hi = m;
    }
    for (; ((lo < cur.ui_n) && (cur.ui[lo].h == h)); (lo++))
        if ((!strcmp(cur.ui[lo].ja, ja)))
            return cur.ui[lo].tr;
    return ja;
}

void fstr_msg(const char *en, char *out, unsigned n) {
    if ((!n))
        return;
    if (cur.has_msg)
        fja_with((&cur.tabs), en, out, n); // ファイルの表
    else if ((!strcmp(lang, "ja")))
        fja(en, out, n); // ファームの日本語の表
    else
        snprintf(out, n, "%s", en); // 表の無い言語（英語など）: そのまま
}

void fstr_msg_exact(const char *en, char *out, unsigned n) {
    if ((!n))
        return;
    const fja_tab_t *t =
        ((cur.has_msg ? (&cur.tabs.phrase)
                      : ((!strcmp(lang, "ja")) ? (&fja_ja.phrase) : NULL)));
    if (t) {
        for (unsigned i = 0; (i < t->n); (i++))
            if ((!strcmp(t->t[i].en, en))) {
                snprintf(out, n, "%s", t->t[i].ja);
                return;
            }
    }
    if (((!cur.has_msg) &&
         (!strcmp(
             lang,
             "ja")))) { // 日本語: 組み込みアプリの UI の表も（2026-11-21。SGCALC が英語のままだった）
        const char *j = fja_app(en);
        if (j) {
            snprintf(out, n, "%s", j);
            return;
        }
    }
    snprintf(out, n, "%s", en);
}

const char *fstr_lang(void) {
    return lang;
}
const char *fstr_lang_name(void) {
    return lang_name;
}
void fstr_request(const char *l) {
    snprintf(want_lang, sizeof want_lang, "%s", (l ? l : ""));
    want = true;
}
bool fstr_want(void) {
    return ((want || want_scan));
}
bool fstr_working(void) {
    return working;
}
void fstr_rescan(void) {
    want_scan = true;
}
bool fstr_take_scanned(void) {
    const bool s = scanned;
    scanned = false;
    return s;
}
bool fstr_take_changed(void) {
    const bool c = changed;
    changed = false;
    return c;
}
const char *fstr_last_error(void) {
    return last_err;
}
unsigned fstr_langs(fstr_lang_t *out, unsigned max) {
    if ((!langs))
        return 0;
    const unsigned n = (((n_langs < max) ? n_langs : max));
    memcpy(out, langs, (n * sizeof *out));
    return n;
}

// printf の % の並び（変換の文字だけ、%% は数えない）
static void spec_sig(const char *s, char *sig, unsigned n) {
    unsigned k = 0;
    for (; (*s); (s++)) {
        if (((*s) != '%'))
            continue;
        s++;
        if (((*s) == '%'))
            continue;
        while (((*s) && strchr("-+ #0123456789.*hlzjt", (*s))))
            s++;
        if ((!(*s)))
            break;
        if (((k + 1u) < n))
            sig[(k++)] = (*s);
    }
    sig[k] = 0;
}
static bool same_specs(const char *a, const char *b) {
    char x[24], y[24];
    spec_sig(a, x, sizeof x);
    spec_sig(b, y, sizeof y);
    return (!strcmp(x, y));
}

static void unescape(char *s) {
    char *d = s;
    for (; (*s); (s++)) {
        if ((((*s) == '\\') && s[1])) {
            s++;
            *d++ = ((((*s) == 'n') ? '\n' : (((*s) == 't') ? '\t' : (*s))));
        } else
            *d++ = (*s);
    }
    *d = 0;
}

static void loc_free(loc_t *l) {
    if (l->buf)
        pmem_free(l->buf);
    if (l->ui)
        pmem_free(l->ui);
    if (l->msg)
        pmem_free(l->msg);
    memset(l, 0, sizeof *l);
}

static void ui_sort(ui_t *u,
                    unsigned n) { // 挿入の並べ替え（数百個、読み込むときだけ）
    for (unsigned i = 1; (i < n); (i++)) {
        const ui_t t = u[i];
        unsigned j = i;
        while ((j && (u[(j - 1u)].h > t.h))) {
            u[j] = u[(j - 1u)];
            j--;
        }
        u[j] = t;
    }
}

static const char *const KINDS[4] = {"msg.phrase", "msg.prefix", "msg.pattern",
                                     "msg.word"};

// 読み込んだ中身（buf、0 で終わる）を区切って表を作る。名前は name へ
static bool parse(loc_t *l, char *name, unsigned name_n) {
    unsigned n_ui = 0, n_msg = 0;
    for (const char *p = l->buf; (*p);) { // 1 回目: 数える
        const char *e = strchr(p, '\n');
        if ((!e))
            e = ((p + strlen(p)));
        if ((!strncmp(p, "ui\t", 3)))
            n_ui++;
        else if ((!strncmp(p, "msg.", 4)))
            n_msg++;
        p = (((*e) ? (e + 1) : e));
    }
    l->ui = ((
        n_ui ? pmem_alloc((n_ui * sizeof(ui_t)), 4, VMEM_HEAP_HIGH, "locale ui")
             : NULL));
    l->msg = ((n_msg ? pmem_alloc((n_msg * sizeof(pair_t)), 4, VMEM_HEAP_HIGH,
                                  "locale msg")
                     : NULL));
    if (((n_ui && (!l->ui)) || (n_msg && (!l->msg)))) {
        last_err = "no memory for the strings";
        return false;
    }
    unsigned cnt[4] = {0}, bad = 0;
    pair_t *tmp[4];
    unsigned base = 0;
    // 2 回目: 種類ごとに数えて、表の中の場所を決める
    for (int k = 0; (k < 4); (k++)) {
        const size_t kl = strlen(KINDS[k]);
        for (const char *p = l->buf; (*p);) {
            const char *e = strchr(p, '\n');
            if ((!e))
                e = ((p + strlen(p)));
            if (((!strncmp(p, KINDS[k], kl)) && (p[kl] == '\t')))
                cnt[k]++;
            p = (((*e) ? (e + 1) : e));
        }
        tmp[k] = ((l->msg ? (l->msg + base) : NULL));
        base += cnt[k];
    }
    unsigned put[4] = {0};
    for (char *p = l->buf; (*p);) { // 3 回目: 区切って入れる
        char *e = strchr(p, '\n');
        char *next = ((e ? (e + 1) : (p + strlen(p))));
        if (e) {
            *e = 0;
            if (((e > p) && (e[-1] == '\r')))
                e[-1] = 0;
        }
        if (((*p) == '@')) {
            if ((!strncmp(p, "@name ", 6)))
                snprintf(name, name_n, "%s", (p + 6));
        } else if (((*p) && ((*p) != '#'))) {
            char *t1 = strchr(p, '\t');
            char *t2 = ((t1 ? strchr((t1 + 1), '\t') : NULL));
            if ((t1 && t2)) {
                *t1 = 0;
                *t2 = 0;
                char *a = ((t1 + 1)), *b = ((t2 + 1));
                unescape(a);
                unescape(b);
                if ((!strcmp(p, "ui"))) {
                    if ((same_specs(a, b) && (*b)))
                        l->ui[(l->ui_n++)] = (ui_t){fnv(a), a, b};
                    else
                        bad++;
                } else
                    for (int k = 0; (k < 4); (k++)) {
                        if (strcmp(p, KINDS[k]))
                            continue;
                        // pattern は訳に %s を 1 つ、word（言葉の置き換え）は書式ではないので確かめない、phrase・prefix は % の並びが同じ
                        const bool ok =
                            (((k == 2) ? ((strstr(b, "%s") != NULL) &&
                                          (!strstr((strstr(b, "%s") + 2), "%")))
                                       : ((k == 3) ? true : same_specs(a, b))));
                        if (ok)
                            tmp[k][(put[k]++)] = (pair_t){a, b};
                        else
                            bad++;
                    }
            }
        }
        p = next;
    }
    ui_sort(l->ui, l->ui_n);
    l->tabs.phrase = (fja_tab_t){tmp[0], put[0]};
    l->tabs.prefix = (fja_tab_t){tmp[1], put[1]};
    l->tabs.pattern = (fja_tab_t){tmp[2], put[2]};
    l->tabs.words = (fja_tab_t){tmp[3], put[3]};
    l->has_msg = (((((put[0] + put[1]) + put[2]) + put[3]) > 0));
    printf(
        "[locale] %u strings, %u messages%s\n", l->ui_n,
        (((put[0] + put[1]) + put[2]) + put[3]),
        (bad ? " (some lines did not match the %% of the original and were skipped)"
             : ""));
    if (bad)
        printf("[locale] skipped %u lines\n", bad);
    return true;
}

static bool load_file(const char *code, loc_t *l, char *name, unsigned name_n) {
    char path[64];
    snprintf(path, sizeof path, LOC_DIR "/%s.txt", code);
    bool dir = false;
    uint32_t size = 0;
    if ((rbfs_stat(path, (&dir), (&size)) || dir)) {
        last_err = "the language file is not on S:";
        return false;
    }
    if ((size > FILE_MAX)) {
        last_err = "the language file is too large";
        return false;
    }
    l->buf = pmem_alloc((size + 1u), 4, VMEM_HEAP_HIGH, "locale file");
    if ((!l->buf)) {
        last_err = "no memory for the language file";
        return false;
    }
    uint32_t got = 0;
    if ((rbfs_read(path, (uint8_t *)l->buf, size, (&got)) || (got != size))) {
        last_err = "could not read the language file";
        return false;
    }
    l->buf[size] = 0;
    return parse(l, name, name_n);
}

static void known_name(const char *code, char *out, unsigned n) {
    static const struct {
        const char *c, *n;
    } K[] = {
        // 設定の窓に出す名前（その言語の書き方。ファイルの @name より先に、読まずに分かるように）
        {"ja", "日本語"},
        {"en", "English"},
        {"ko", "한국어"},
        {"zh", "中文"},
        {"zh_TW", "繁體中文"},
        {"zh_CN", "简体中文"},
        {"fr", "Français"},
        {"de", "Deutsch"},
        {"es", "Español"},
        {"pt", "Português"},
        {"it", "Italiano"},
        {"sv", "Svenska"},
        {"fi", "Suomi"},
        {"tr", "Türkçe"},
        {"el", "Ελληνικά"},
        {"uk", "Українська"},
        {"id", "Bahasa Indonesia"},
        {"ms", "Bahasa Melayu"},
        {"vi", "Tiếng Việt"},
        {"sw", "Kiswahili"},
        {"tl", "Filipino"},
        {"ha", "Hausa"},
        {"yo", "Yorùbá"},
        {"ig", "Igbo"},
        {"om", "Afaan Oromoo"},
        {"so", "Soomaali"},
        {"zu", "isiZulu"},
        {"xh", "isiXhosa"},
        {"uz", "Oʻzbekcha"}, // 2026-11-16
        {"nl", "Nederlands"},
        {"da", "Dansk"},
        {"pl", "Polski"},
        {"cs", "Čeština"},
        {"sk", "Slovenčina"},
        {"hu", "Magyar"},
        {"ro", "Română"},
        {"bg", "Български"},
        {"hr", "Hrvatski"},
        {"sl", "Slovenščina"},
        {"et", "Eesti"},
        {"lv", "Latviešu"},
        {"lt", "Lietuvių"},
        {"mt", "Malti"},
        {"ga", "Gaeilge"},
        {"nb", "Norsk bokmål"},
        {"nn", "Norsk nynorsk"},
        {"is", "Íslenska"},
        {"sr", "Српски"},
        {"mk", "Македонски"},
        {"bs", "Bosanski"},
        {"sq", "Shqip"},
        {"lb", "Lëtzebuergesch"},
        {"ca", "Català"},
        {"eu", "Euskara"},
        {"gl", "Galego"},
        {"cy", "Cymraeg"},
        {"gd", "Gàidhlig"},
        {"br", "Brezhoneg"},
        {"fy", "Frysk"},
        {"fo", "Føroyskt"},
        {"se", "Davvisámegiella"},
        {"rm", "Rumantsch"},
        {"ka", "ქართული"},
        {"hy", "Հայերեն"},
        {"az", "Azərbaycanca"}, // 2026-11-17
    };
    for (unsigned i = 0; (i < (sizeof K / sizeof K[0])); (i++))
        if ((!strcmp(code, K[i].c))) {
            snprintf(out, n, "%s", K[i].n);
            return;
        }
    snprintf(out, n, "%s", code);
}

static void list_one(const char *nm, unsigned l, bool is_dir, uint32_t size,
                     void *user) {
    (void)user;
    (void)size;
    if ((((!langs) || is_dir) || (n_langs >= FSTR_LANGS)))
        return;
    if ((((l < 5u) || (l > 11u)) || (strncmp(((nm + l) - 4u), ".txt", 4) != 0)))
        return;
    char code[8];
    snprintf(code, sizeof code, "%.*s", (int)(l - 4u), nm);
    for (unsigned i = 0; (i < n_langs); (i++))
        if ((!strcmp(langs[i].code, code)))
            return;
    snprintf(langs[n_langs].code, sizeof langs[0].code, "%s", code);
    known_name(code, langs[n_langs].name, sizeof langs[0].name);
    n_langs++;
}

// 書庫の目次（言語の符号と大きさ）。scan のたびに読み直す（S: の 7z の頭だけなので軽い）
typedef struct {
    char code[8];
    uint32_t size;
    bool plain; // 展開した平文が S: にある
} arc_lang_t;
static arc_lang_t *arc_langs; // PSRAM（FSTR_LANGS 個）
static unsigned n_arc;
static int arc_list_one(void *u, const arcfw_entry_t *e) {
    (void)u;
    const size_t l = strlen(e->name);
    if ((((((e->is_dir || (l < 5u)) || (l > 11u)) ||
           strcmp(((e->name + l) - 4u), ".txt")) ||
          strchr(e->name, '/')) ||
         (n_arc >= FSTR_LANGS)))
        return 0;
    snprintf(arc_langs[n_arc].code, sizeof arc_langs[0].code, "%.*s",
             (int)(l - 4u), e->name);
    arc_langs[n_arc].size = (uint32_t)e->size;
    arc_langs[n_arc].plain = false;
    n_arc++;
    list_one(e->name, (unsigned)l, false, (uint32_t)e->size, NULL);
    return 0;
}
static const arc_lang_t *in_arc(const char *code) {
    for (unsigned i = 0; (i < n_arc); (i++))
        if ((!strcmp(arc_langs[i].code, code)))
            return (&arc_langs[i]);
    return NULL;
}
// S: の平文: 選べる言語に足し、書庫にもあるものには印を付ける（drop_plains が見る）
static void plain_one(const char *nm, unsigned l, bool is_dir, uint32_t size,
                      void *user) {
    list_one(nm, l, is_dir, size, user);
    if ((((is_dir || (l < 5u)) || (l > 11u)) ||
         (strncmp(((nm + l) - 4u), ".txt", 4) != 0)))
        return;
    for (unsigned i = 0; (i < n_arc); (i++))
        if (((strlen(arc_langs[i].code) == (l - 4u)) &&
             (!strncmp(arc_langs[i].code, nm, (l - 4u)))))
            arc_langs[i].plain = true;
}
static void scan_langs(
    void) { // 選べる言語: ファームの日本語と、S: の書庫・平文に入っているもの
    if ((!langs))
        langs = pmem_alloc((sizeof(fstr_lang_t) * FSTR_LANGS), 4,
                           VMEM_HEAP_HIGH, "fstr langs");
    if ((!arc_langs))
        arc_langs = pmem_alloc((sizeof(arc_lang_t) * FSTR_LANGS), 4,
                               VMEM_HEAP_HIGH, "fstr arc langs");
    n_langs = 0;
    n_arc = 0;
    if ((!langs))
        return;
    snprintf(langs[0].code, sizeof langs[0].code, "ja");
    known_name("ja", langs[0].name, sizeof langs[0].name);
    n_langs = 1;
    bool dir = false;
    uint32_t size = 0;
    if (((arc_langs && (!rbfs_stat(LOC_ARC, (&dir), (&size)))) && (!dir))) {
        const int e = arcfw_list(LOC_ARC, arc_list_one, NULL);
        if (e)
            printf("[locale] %s: %s\n", LOC_ARC,
                   (arcfw_last_why() ? arcfw_last_why() : arc_strerror(e)));
    }
    (void)rbfs_list(LOC_DIR, plain_one, NULL);
}
// 書庫にある言語の平文を用意する（無い・大きさが違えば展開する）
static void ensure_plain(const char *code) {
    const arc_lang_t *a = in_arc(code);
    if ((!a))
        return;
    char path[64];
    snprintf(path, sizeof path, LOC_DIR "/%s.txt", code);
    bool dir = false;
    uint32_t size = 0;
    if ((((!rbfs_stat(path, (&dir), (&size))) && (!dir)) && (size == a->size)))
        return;
    char only[16];
    snprintf(only, sizeof only, "%s.txt", code);
    unsigned files = 0;
    const int e = arcfw_extract(LOC_ARC, LOC_DIR, only, ARCFW_X_FLAT, NULL,
                                NULL, (&files));
    printf(
        "[locale] extracted %s from %s (%s)\n", only, LOC_ARC,
        (e ? (arcfw_last_why() ? arcfw_last_why() : arc_strerror(e)) : "ok"));
}
// 使っていない言語の平文（書庫にあるものだけ）を消す。前に選んでいた 1 つだけを消す作りだと、
// 設定ファイルを書き替えて起動し直したときなどに残った（2026-12-19。起動のときも通る）
static void drop_plains(const char *keep) {
    for (unsigned i = 0; (i < n_arc); (i++)) {
        arc_lang_t *a = (&arc_langs[i]);
        if ((((!a->plain) || (!strcmp(a->code, keep))) ||
             (!strcmp(a->code, "ja"))))
            continue;
        char path[64];
        snprintf(path, sizeof path, LOC_DIR "/%s.txt", a->code);
        const rbfs_err_t e = rbfs_delete(path);
        printf("[locale] removed %s.txt (%s)\n", a->code, rbfs_strerror(e));
        if ((e == RBFS_OK))
            a->plain = false;
    }
}

void fstr_work(void) {
    working = false;
    if ((want_scan && (!want))) {
        want_scan = false;
        scan_langs();
        rbfs_finish();
        scanned = true;
        return;
    } // 設定の窓を開いた: 集め直すだけ
    if ((!want))
        return;
    want = false;
    want_scan = false;
    last_err = NULL;
    working = true;
    char code[8];
    snprintf(code, sizeof code, "%s", want_lang);
    if ((!code[0]))
        snprintf(code, sizeof code,
                 "ja"); // 設定は settings.c が持つ。空なら日本語
    scan_langs();
    scanned = true;
    const bool fb = vga_fb_visible();
    vga_set_fb_visible(
        false); // 読む間は FB を隠す（アプリ時間の外でフラッシュのコードを走らせるので）
    loc_t nl;
    memset((&nl), 0, sizeof nl);
    char name[32];
    known_name(code, name, sizeof name);
    bool ok = true;
    if ((strcmp(code, "ja") != 0)) {
        ensure_plain(code);
        ok = load_file(code, (&nl), name, sizeof name);
    } else { // 日本語: S: に ja.txt があればそれで上書き（無ければファームのもの）
        bool dir = false;
        uint32_t size = 0;
        if (!rbfs_stat(LOC_DIR "/ja.txt", &dir, &size) && !dir)
            ok = load_file("ja", (&nl), name, sizeof name);
    }
    if (ok) {
        drop_plains(code);
        loc_free((&cur));
        cur = nl;
        snprintf(lang, sizeof lang, "%s", code);
        snprintf(lang_name, sizeof lang_name, "%s", name);
        changed = true;
        printf("[locale] language %s (%s)\n", lang, lang_name);
    } else {
        loc_free((&nl));
        printf("[locale] %s: %s, keeping %s\n", code,
               (last_err ? last_err : "?"), lang);
    }
    rbfs_finish();
    if (fb)
        vga_set_fb_visible(true);
    working = false;
}
