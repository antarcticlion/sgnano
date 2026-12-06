// Taiwan Traditional Chinese, Zhuyin (Bopomofo) input.
//
// The key sequence is replayed from a small history so Backspace can undo one
// key.  A tone closes a syllable; the completed reading is matched against a
// starter Traditional Chinese word list, then segmented into words when there
// is no whole-reading match.
#include "sgime_internal.h"

#include <string.h>

typedef struct {
    const char *reading;
    const char *surface;
    uint16_t syllables;
} zh_word_t;

static const zh_word_t kZhWords[] = {
#include "zh_tw_words.inc"
};

typedef struct {
    uint16_t prev;
    uint16_t next;
    int16_t bonus;
} zh_bigram_t;

static const zh_bigram_t kZhBigrams[] = {
#include "zh_tw_bigrams.inc"
};

#define ZH_WORD_COUNT ((uint32_t)(sizeof kZhWords / sizeof kZhWords[0]))
#define ZH_BIGRAM_COUNT ((uint32_t)(sizeof kZhBigrams / sizeof kZhBigrams[0]))
#define ZH_PREDICT_MAX 8u
#define ZH_SYLLABLE_MAX 32u
#define ZH_SURFACE_MAX 256u
#define ZH_SEG_NODE_MAX 4096u
#define ZH_PATH_MAX 64u
#define ZH_PATH_WORDS 32u

typedef struct {
    int32_t score;
    uint8_t nwords;
    int16_t words[ZH_PATH_WORDS];
} zh_path_t;

typedef struct {
    uint32_t start;
    uint32_t end;
} zh_syllable_t;

typedef struct {
    sgime_t *ime;
    const char *reading;
    zh_syllable_t syl[ZH_SYLLABLE_MAX];
    uint32_t nsyl;
    int16_t seg[ZH_SYLLABLE_MAX];
    uint32_t nseg;
    int32_t score;
    uint32_t made;
    uint32_t made_paths;
    uint32_t max;
    uint32_t nodes;
    bool oom;
    bool reachable[ZH_SYLLABLE_MAX + 1];
    zh_path_t *paths;
    sgime_cand_t *out[ZH_PREDICT_MAX];
} zh_seg_t;

static const char *zh_symbol(uint32_t key) {
    switch (key) {
    case '1':
        return "ㄅ";
    case 'q':
        return "ㄆ";
    case 'a':
        return "ㄇ";
    case 'z':
        return "ㄈ";
    case '2':
        return "ㄉ";
    case 'w':
        return "ㄊ";
    case 's':
        return "ㄋ";
    case 'x':
        return "ㄌ";
    case 'e':
        return "ㄍ";
    case 'd':
        return "ㄎ";
    case 'c':
        return "ㄏ";
    case 'r':
        return "ㄐ";
    case 'f':
        return "ㄑ";
    case 'v':
        return "ㄒ";
    case '5':
        return "ㄓ";
    case 't':
        return "ㄔ";
    case 'g':
        return "ㄕ";
    case 'b':
        return "ㄖ";
    case 'y':
        return "ㄗ";
    case 'h':
        return "ㄘ";
    case 'n':
        return "ㄙ";
    case 'u':
        return "ㄧ";
    case 'j':
        return "ㄨ";
    case 'm':
        return "ㄩ";
    case '8':
        return "ㄚ";
    case 'i':
        return "ㄛ";
    case 'k':
        return "ㄜ";
    case ',':
        return "ㄝ";
    case '9':
        return "ㄞ";
    case 'o':
        return "ㄟ";
    case 'l':
        return "ㄠ";
    case '.':
        return "ㄡ";
    case '0':
        return "ㄢ";
    case 'p':
        return "ㄣ";
    case ';':
        return "ㄤ";
    case '/':
        return "ㄥ";
    case '-':
        return "ㄦ";
    default:
        return NULL;
    }
}

static int zh_tone(uint32_t key) {
    if ((key == ' '))
        return 1; // 一声
    if ((key == '6'))
        return 2; // 二声
    if ((key == '3'))
        return 3; // 三声
    if ((key == '4'))
        return 4; // 四声
    if ((key == '7'))
        return 5; // 轻声
    return 0;
}

static bool zh_append(char *out, size_t cap, size_t *len, const char *s) {
    if ((!s))
        return true;
    const size_t n = strlen(s);
    if ((((*len) + n) >= cap))
        return false;
    memcpy((out + (*len)), s, n);
    *len += n;
    out[(*len)] = '\0';
    return true;
}

static const char *zh_tone_mark(int tone) {
    switch (tone) {
    case 2:
        return "\xCB\x8A"; // ˊ
    case 3:
        return "\xCB\x87"; // ˇ
    case 4:
        return "\xCB\x8B"; // ˋ
    case 5:
        return "\xCB\x99"; // ˙
    default:
        return "";
    }
}

static void zh_rebuild(sgime_t *ime) {
    sgime_zh_t *z = (&ime->zh);
    char cur[32];
    size_t cur_len = 0;
    size_t dlen = 0, rlen = 0;
    bool closed = false;
    z->open = false;
    z->display[0] = '\0';
    z->reading[0] = '\0';

    for (uint32_t i = 0; (i < z->n); (i++)) {
        const uint32_t key = z->keys[i];
        const char *sym = zh_symbol(key);
        if (sym) {
            if (closed) {
                cur_len = 0;
                closed = false;
            }
            if (((cur_len + strlen(sym)) >= sizeof cur))
                continue;
            memcpy((cur + cur_len), sym, strlen(sym));
            cur_len += strlen(sym);
            cur[cur_len] = '\0';
            continue;
        }
        const int tone = zh_tone(key);
        if ((tone && cur_len)) {
            zh_append(z->display, sizeof z->display, (&dlen), cur);
            zh_append(z->display, sizeof z->display, (&dlen),
                      zh_tone_mark(tone));
            zh_append(z->reading, sizeof z->reading, (&rlen), cur);
            const char t[2] = {(char)('0' + tone), '\0'};
            zh_append(z->reading, sizeof z->reading, (&rlen), t);
            cur_len = 0;
            closed = true;
        }
    }
    if ((cur_len && (!closed))) {
        zh_append(z->display, sizeof z->display, (&dlen), cur);
        zh_append(z->reading, sizeof z->reading, (&rlen), cur);
        zh_append(z->reading, sizeof z->reading, (&rlen), "1");
        z->open = true;
    }
}

static void zh_clear_candidates(sgime_t *ime) {
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);
    ime->converting = false;
}

static void zh_clear(sgime_t *ime) {
    ime->zh.n = 0;
    ime->zh.display[0] = '\0';
    ime->zh.reading[0] = '\0';
    ime->zh.open = false;
    zh_clear_candidates(ime);
}

// 読みを音節に分ける。各音節は注音記号の並び + 声調数字 1 つ。
static int zh_split_reading(const char *reading, zh_syllable_t *out,
                            uint32_t cap) {
    const size_t len = strlen(reading);
    size_t i = 0, start = 0;
    uint32_t n = 0;
    while ((i < len)) {
        const unsigned char c = (unsigned char)reading[i];
        if ((c < 0x80)) {
            if ((((c < '1') || (c > '5')) || (i == start)))
                return 0;
            i++;
            if ((n >= cap))
                return 0;
            out[n].start = (uint32_t)start;
            out[n].end = (uint32_t)i;
            n++;
            start = i;
        } else {
            size_t used = 0;
            (void)sgime_utf8_decode((reading + i), (len - i), (&used));
            if ((!used))
                return 0;
            i += used;
        }
    }
    if (((start != len) || (n == 0)))
        return 0;
    return (int)n;
}

static bool zh_entry_matches(const zh_word_t *w, const zh_seg_t *d,
                             uint32_t pos, uint32_t wl) {
    if (((wl == 0) || ((pos + wl) > d->nsyl)))
        return false;
    const uint32_t off = d->syl[pos].start;
    const uint32_t end = d->syl[((pos + wl) - 1)].end;
    const size_t len = ((end - off));
    return (((strlen(w->reading) == len) &&
             (memcmp(w->reading, (d->reading + off), len) == 0)));
}

static int32_t zh_bigram_bonus(int prev, int next) {
    if ((prev < 0))
        return 0;
    for (uint32_t i = 0; (i < ZH_BIGRAM_COUNT); (i++)) {
        if (((kZhBigrams[i].prev == (uint16_t)prev) &&
             (kZhBigrams[i].next == (uint16_t)next)))
            return kZhBigrams[i].bonus;
    }
    return 0;
}

static int32_t zh_word_cost(const zh_word_t *w) {
    return ((100 - (20 * ((int32_t)w->syllables - 1))));
}

static void zh_seg_emit(zh_seg_t *d) {
    char surface[ZH_SURFACE_MAX];
    size_t slen = 0;
    for (uint32_t i = 0; (i < d->nseg); (i++)) {
        const char *s = kZhWords[d->seg[i]].surface;
        const size_t n = strlen(s);
        if (((slen + n) >= sizeof surface))
            return;
        memcpy((surface + slen), s, n);
        slen += n;
    }
    surface[slen] = '\0';
    for (uint32_t i = 0; (i < d->made); (i++)) {
        if ((strcmp(d->out[i]->surface, surface) == 0))
            return;
    }

    sgime_cand_t *c = sgime_cand_new(d->ime, (uint16_t)d->nseg);
    if ((!c)) {
        d->oom = true;
        return;
    }
    uint32_t pos = 0;
    for (uint32_t i = 0; (i < d->nseg); (i++)) {
        const zh_word_t *w = (&kZhWords[d->seg[i]]);
        const uint32_t wl = w->syllables;
        const uint32_t off = d->syl[pos].start;
        const uint32_t rlen = ((d->syl[((pos + wl) - 1)].end - off));
        if ((!sgime_cand_add_word(d->ime, c, w->surface,
                                  (uint32_t)strlen(w->surface),
                                  (d->reading + off), rlen, pos, (pos + wl), 0,
                                  SGIME_FLAG_CONTENT, (int16_t)i))) {
            sgime_cand_free(d->ime, c);
            d->oom = true;
            return;
        }
        pos += wl;
    }
    sgime_cand_finish(d->ime, c);
    c->cost = d->score;
    d->out[(d->made++)] = c;
}

// 音節列を単語で区切り、直前の語との共起も含めて点数を付ける。
static void zh_seg_dfs(zh_seg_t *d, uint32_t pos) {
    if (((d->oom || (d->made_paths >= ZH_PATH_MAX)) ||
         ((d->nodes++) >= ZH_SEG_NODE_MAX)))
        return;
    if ((pos == d->nsyl)) {
        if ((d->nseg > ZH_PATH_WORDS))
            return;
        zh_path_t *p = (&d->paths[(d->made_paths++)]);
        p->score = d->score;
        p->nwords = (uint8_t)d->nseg;
        memcpy(p->words, d->seg, (d->nseg * sizeof p->words[0]));
        return;
    }

    const uint32_t remaining = ((d->nsyl - pos));
    for (uint32_t wl = remaining; (wl >= 1); (wl--)) {
        for (uint32_t k = 0; (k < ZH_WORD_COUNT); (k++)) {
            const zh_word_t *w = (&kZhWords[k]);
            if (((w->syllables != wl) || (!zh_entry_matches(w, d, pos, wl))))
                continue;
            if ((!d->reachable[(pos + wl)]))
                continue;
            const int prev = ((d->nseg ? d->seg[(d->nseg - 1)] : -1));
            const int32_t add =
                ((zh_word_cost(w) - zh_bigram_bonus(prev, (int)k)));
            d->seg[(d->nseg++)] = (int16_t)k;
            d->score += add;
            zh_seg_dfs(d, (pos + wl));
            d->score -= add;
            d->nseg--;
            if (((d->oom || (d->made_paths >= ZH_PATH_MAX)) ||
                 (d->nodes >= ZH_SEG_NODE_MAX)))
                return;
        }
    }
}

static void zh_sort_paths(zh_seg_t *d) {
    for (uint32_t i = 1; (i < d->made_paths); (i++)) {
        zh_path_t t = d->paths[i];
        uint32_t j = i;
        while (((j > 0) && (d->paths[(j - 1)].score > t.score))) {
            d->paths[j] = d->paths[(j - 1)];
            j--;
        }
        d->paths[j] = t;
    }
}

static void zh_free_candidates(sgime_t *ime, sgime_cand_t **cands, uint32_t n) {
    for (uint32_t i = 0; (i < n); (i++))
        sgime_cand_free(ime, cands[i]);
}

static int zh_predict(sgime_t *ime) {
    zh_clear_candidates(ime);
    if (((!ime->zh.reading[0]) || ime->zh.open))
        return 0;

    uint32_t max =
        ((ime->max_candidates ? ime->max_candidates : ZH_PREDICT_MAX));
    if ((max > ZH_PREDICT_MAX))
        max = ZH_PREDICT_MAX;

    zh_seg_t d = {0};
    d.ime = ime;
    d.reading = ime->zh.reading;
    d.max = max;
    const int nsyl = zh_split_reading(ime->zh.reading, d.syl, ZH_SYLLABLE_MAX);
    if ((nsyl <= 0))
        return 0;
    d.nsyl = (uint32_t)nsyl;

    // 後ろから、最後まで単語で覆える位置かを調べる。行き止まりを避ける。
    d.reachable[d.nsyl] = true;
    for (uint32_t i = d.nsyl; ((i--) > 0);) {
        for (uint32_t k = 0; (k < ZH_WORD_COUNT); (k++)) {
            const zh_word_t *w = (&kZhWords[k]);
            const uint32_t wl = w->syllables;
            if (((wl == 0) || ((i + wl) > d.nsyl)))
                continue;
            if ((d.reachable[(i + wl)] && zh_entry_matches(w, (&d), i, wl))) {
                d.reachable[i] = true;
                break;
            }
        }
    }
    if ((!d.reachable[0]))
        return 0;

    d.paths = (zh_path_t *)ime->alloc.alloc(ime->alloc.ctx,
                                            (ZH_PATH_MAX * sizeof *d.paths));
    if ((!d.paths)) {
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }
    zh_seg_dfs((&d), 0);
    if (d.oom) {
        ime->alloc.free(ime->alloc.ctx, d.paths);
        zh_free_candidates(ime, d.out, d.made);
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }
    if ((!d.made_paths)) {
        ime->alloc.free(ime->alloc.ctx, d.paths);
        return 0;
    }

    zh_sort_paths((&d));
    for (uint32_t i = 0; ((i < d.made_paths) && (d.made < d.max)); (i++)) {
        const zh_path_t *p = (&d.paths[i]);
        d.nseg = p->nwords;
        d.score = p->score;
        memcpy(d.seg, p->words, (p->nwords * sizeof d.seg[0]));
        zh_seg_emit((&d));
    }
    ime->alloc.free(ime->alloc.ctx, d.paths);
    d.paths = NULL;
    if (d.oom) {
        zh_free_candidates(ime, d.out, d.made);
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }
    if ((!d.made))
        return 0;

    sgime_cand_t **arr = (sgime_cand_t **)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)d.made * sizeof *arr));
    if ((!arr)) {
        zh_free_candidates(ime, d.out, d.made);
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }
    for (uint32_t i = 0; (i < d.made); (i++))
        arr[i] = d.out[i];
    ime->cands = arr;
    ime->n_cands = (uint16_t)d.made;
    ime->cap_cands = (uint16_t)d.made;
    ime->selected = 0;
    ime->selected_bunsetsu = -1;
    ime->converting = true;
    return (int)d.made;
}

void sgime_zh_reset(sgime_t *ime) {
    if ((!ime))
        return;
    zh_clear(ime);
    ime->last_error = SGIME_OK;
}

sgime_event_t sgime_zh_key(sgime_t *ime, uint32_t key) {
    if ((!ime))
        return SGIME_EVENT_ERROR;
    // 候補が出ているときの Space / Enter は確定。Space は一声とも重なるが、
    // 声調待ちの音節があるときだけ一声として扱う。
    if ((ime->converting &&
         (((key == SGIME_KEY_SPACE) || (key == SGIME_KEY_ENTER)) ||
          (key == SGIME_KEY_COMMIT)))) {
        zh_clear(ime);
        return SGIME_EVENT_COMMITTED;
    }
    const bool symbol = ((zh_symbol(key) != NULL));
    const int tone = zh_tone(key);
    if ((symbol || tone)) {
        if ((tone && (!ime->zh.open))) {
            // 声調は入力中の音節があるときだけ。
            return SGIME_EVENT_NONE;
        }
        if ((ime->zh.n >= (sizeof ime->zh.keys / sizeof ime->zh.keys[0])))
            return SGIME_EVENT_NONE;
        ime->zh.keys[(ime->zh.n++)] = key;
        zh_rebuild(ime);
        zh_predict(ime);
        return SGIME_EVENT_UPDATED;
    }
    if ((key == SGIME_KEY_BACKSPACE)) {
        if ((!ime->zh.n))
            return SGIME_EVENT_NONE;
        ime->zh.n--;
        zh_rebuild(ime);
        zh_predict(ime);
        return SGIME_EVENT_UPDATED;
    }
    if (((key == SGIME_KEY_ESC) || (key == SGIME_KEY_CANCEL))) {
        if (((!ime->zh.n) && (!ime->converting)))
            return SGIME_EVENT_NONE;
        zh_clear(ime);
        return SGIME_EVENT_CANCELLED;
    }
    if (((key == SGIME_KEY_NEXT) || (key == SGIME_KEY_TAB))) {
        if (((!ime->converting) || (!ime->n_cands)))
            return SGIME_EVENT_NONE;
        ime->selected =
            (((ime->selected < 0) ? 0
                                  : ((ime->selected + 1) % (int)ime->n_cands)));
        return SGIME_EVENT_CONVERTED;
    }
    if ((key == SGIME_KEY_PREV)) {
        if (((!ime->converting) || (!ime->n_cands)))
            return SGIME_EVENT_NONE;
        ime->selected = (((ime->selected <= 0) ? ((int)ime->n_cands - 1)
                                               : (ime->selected - 1)));
        return SGIME_EVENT_CONVERTED;
    }
    if (((key == SGIME_KEY_ENTER) || (key == SGIME_KEY_COMMIT))) {
        if (ime->converting) {
            zh_clear(ime);
            return SGIME_EVENT_COMMITTED;
        }
        if (ime->zh.n) {
            zh_clear(ime);
            return SGIME_EVENT_CANCELLED;
        }
        return SGIME_EVENT_NONE;
    }
    return SGIME_EVENT_NONE;
}

int sgime_zh_feed_utf8(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    for (const unsigned char *p = (const unsigned char *)text; (*p); (p++)) {
        if (((*p) < 0x80))
            sgime_zh_key(ime, (*p));
    }
    return SGIME_OK;
}

int sgime_zh_set_composition(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    zh_clear(ime);
    return sgime_zh_feed_utf8(ime, text);
}

const char *sgime_zh_preedit(const sgime_t *ime) {
    if ((!ime))
        return "";
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface;
    return ime->zh.display;
}

size_t sgime_zh_preedit_bytes(const sgime_t *ime) {
    if ((!ime))
        return 0;
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface_len;
    return strlen(ime->zh.display);
}

const char *sgime_zh_reading(const sgime_t *ime) {
    return ((ime ? ime->zh.display : ""));
}

bool sgime_zh_is_converting(const sgime_t *ime) {
    return ((ime && ime->converting));
}

int sgime_zh_convert(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    return zh_predict(ime);
}

int sgime_zh_commit(sgime_t *ime, int index) {
    (void)index;
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    zh_clear(ime);
    return SGIME_OK;
}
