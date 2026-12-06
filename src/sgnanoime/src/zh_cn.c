// Mainland Simplified Chinese, Pinyin input.
//
// Pinyin is entered as lower-case ASCII.  Tone digits 1-5 are optional and
// used to rank homophones.  The letters are matched against tone-less readings
// in a starter word list, then segmented into words when there is no whole
// word match.  Fuzzy Pinyin is tried when the exact match finds nothing.
#include "sgime_internal.h"

#include <string.h>

typedef struct {
    const char *reading;
    const char *fuzzy;
    const char *soft;
    const char *fuzzy_soft;
    const char *surface;
    const char *tones;
    uint16_t len;
    uint16_t flen;
} zh_cn_word_t;

static const zh_cn_word_t kZhCnWords[] = {
#include "zh_cn_words.inc"
};

typedef struct {
    uint16_t prev;
    uint16_t next;
    int16_t bonus;
} zh_cn_bigram_t;

static const zh_cn_bigram_t kZhCnBigrams[] = {
#include "zh_cn_bigrams.inc"
};

#define ZH_CN_WORD_COUNT ((uint32_t)(sizeof kZhCnWords / sizeof kZhCnWords[0]))
#define ZH_CN_BIGRAM_COUNT                                                     \
    ((uint32_t)(sizeof kZhCnBigrams / sizeof kZhCnBigrams[0]))
#define ZH_CN_PREDICT_MAX 8u
#define ZH_CN_INPUT_MAX 128u
#define ZH_CN_SURFACE_MAX 256u
#define ZH_CN_NODE_MAX 4096u
#define ZH_CN_PATH_MAX 64u
#define ZH_CN_PATH_WORDS 64u

typedef struct {
    int32_t score;
    uint8_t nwords;
    int16_t words[ZH_CN_PATH_WORDS];
} zh_cn_path_t;

typedef struct {
    sgime_t *ime;
    const char *input;
    uint32_t n;
    int16_t seg[ZH_CN_INPUT_MAX];
    uint32_t nseg;
    int32_t score;
    uint32_t made;
    uint32_t made_paths;
    uint32_t max;
    uint32_t nodes;
    const char *tones;
    bool fuzzy;
    bool oom;
    bool reachable[ZH_CN_INPUT_MAX + 1];
    zh_cn_path_t *paths;
    char tone_keys[ZH_CN_PREDICT_MAX][ZH_CN_INPUT_MAX];
    sgime_cand_t *out[ZH_CN_PREDICT_MAX];
} zh_cn_seg_t;

static void zh_cn_clear_candidates(sgime_t *ime) {
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);
    ime->converting = false;
}

static void zh_cn_clear(sgime_t *ime) {
    ime->zh_cn.n = 0;
    ime->zh_cn.input[0] = '\0';
    zh_cn_clear_candidates(ime);
}

static int32_t zh_cn_bigram_bonus(int prev, int next) {
    if ((prev < 0))
        return 0;
    for (uint32_t i = 0; (i < ZH_CN_BIGRAM_COUNT); (i++)) {
        if (((kZhCnBigrams[i].prev == (uint16_t)prev) &&
             (kZhCnBigrams[i].next == (uint16_t)next)))
            return kZhCnBigrams[i].bonus;
    }
    return 0;
}

// 1 語ごとの基本コスト。小さいほどよい。長い語を有利にし、
// n/l/r の置き換えは少し不利にする。
static int32_t zh_cn_word_cost(const zh_cn_word_t *w, bool soft) {
    const int32_t syllables = (int32_t)strlen(w->tones);
    return (((100 - (20 * (syllables - 1))) + (soft ? 40 : 0)));
}

static void zh_cn_emit(zh_cn_seg_t *d) {
    char surface[ZH_CN_SURFACE_MAX];
    char tones[ZH_CN_INPUT_MAX];
    size_t slen = 0, tlen = 0;
    bool tone_ok = true;
    tones[0] = '\0';
    for (uint32_t i = 0; (i < d->nseg); (i++)) {
        const zh_cn_word_t *w = (&kZhCnWords[d->seg[i]]);
        const size_t sn = strlen(w->surface);
        if (((slen + sn) >= sizeof surface))
            return;
        memcpy((surface + slen), w->surface, sn);
        slen += sn;
        const size_t tn = strlen(w->tones);
        if ((tone_ok && ((tlen + tn) < sizeof tones))) {
            memcpy((tones + tlen), w->tones, tn);
            tlen += tn;
            tones[tlen] = '\0';
        } else if (tone_ok) {
            tone_ok = false;
            tones[0] = '\0';
        }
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
        const zh_cn_word_t *w = (&kZhCnWords[d->seg[i]]);
        const uint32_t wl = ((d->fuzzy ? w->flen : w->len));
        if ((!sgime_cand_add_word(
                d->ime, c, w->surface, (uint32_t)strlen(w->surface), w->reading,
                w->len, pos, (pos + wl), 0, SGIME_FLAG_CONTENT, (int16_t)i))) {
            sgime_cand_free(d->ime, c);
            d->oom = true;
            return;
        }
        pos += wl;
    }
    sgime_cand_finish(d->ime, c);
    c->cost = d->score;
    size_t tk = strlen(tones);
    if ((tk >= sizeof d->tone_keys[0]))
        tk = ((sizeof d->tone_keys[0] - 1));
    memcpy(d->tone_keys[d->made], tones, tk);
    d->tone_keys[d->made][tk] = '\0';
    d->out[(d->made++)] = c;
}

static bool zh_cn_soft_initial(char c) {
    return ((((c == 'n') || (c == 'l')) || (c == 'r')));
}

// key と soft を比べ、n/l/r を入れ替えてよい位置を求める。
// soft は音節頭の n/r を l にしたものなので、差分と元の l が目印になる。
static uint64_t zh_cn_soft_mask(const char *key, const char *soft,
                                uint32_t len) {
    uint64_t mask = 0;
    for (uint32_t i = 0; ((i < len) && (i < 64)); (i++)) {
        if (((key[i] == 'l') || (key[i] != soft[i])))
            mask |= (((uint64_t)1u << i));
    }
    return mask;
}

static bool zh_cn_word_matches(const zh_cn_word_t *w, const char *input,
                               bool fuzzy, bool *used_soft) {
    const uint32_t len = ((fuzzy ? w->flen : w->len));
    const char *key = ((fuzzy ? w->fuzzy : w->reading));
    const char *soft = ((fuzzy ? w->fuzzy_soft : w->soft));
    const uint64_t mask = zh_cn_soft_mask(key, soft, len);
    bool used = false;
    for (uint32_t i = 0; (i < len); (i++)) {
        const char a = input[i];
        const char b = key[i];
        if ((a == b))
            continue;
        if (((((i < 64) && ((mask >> i) & 1u)) && zh_cn_soft_initial(a)) &&
             zh_cn_soft_initial(b))) {
            used = true;
            continue;
        }
        return false;
    }
    if (used_soft)
        *used_soft = used;
    return true;
}

// 単語の並びを集め、文脈（直前の語との共起）も含めて点数を付ける。
static void zh_cn_dfs(zh_cn_seg_t *d, uint32_t pos) {
    if (((d->oom || (d->made_paths >= ZH_CN_PATH_MAX)) ||
         ((d->nodes++) >= ZH_CN_NODE_MAX)))
        return;
    if ((pos == d->n)) {
        if ((d->nseg > ZH_CN_PATH_WORDS))
            return;
        zh_cn_path_t *p = (&d->paths[(d->made_paths++)]);
        p->score = d->score;
        p->nwords = (uint8_t)d->nseg;
        memcpy(p->words, d->seg, (d->nseg * sizeof p->words[0]));
        return;
    }

    const uint32_t remaining = ((d->n - pos));
    for (uint32_t wl = remaining; (wl >= 1); (wl--)) {
        for (uint32_t k = 0; (k < ZH_CN_WORD_COUNT); (k++)) {
            const zh_cn_word_t *w = (&kZhCnWords[k]);
            if (((d->fuzzy ? w->flen : w->len) != wl))
                continue;
            bool used = false;
            if ((!zh_cn_word_matches(w, (d->input + pos), d->fuzzy, (&used))))
                continue;
            if ((!d->reachable[(pos + wl)]))
                continue;
            const int prev = ((d->nseg ? d->seg[(d->nseg - 1)] : -1));
            const int32_t add =
                ((zh_cn_word_cost(w, used) - zh_cn_bigram_bonus(prev, (int)k)));
            d->seg[(d->nseg++)] = (int16_t)k;
            d->score += add;
            zh_cn_dfs(d, (pos + wl));
            d->score -= add;
            d->nseg--;
            if (((d->oom || (d->made_paths >= ZH_CN_PATH_MAX)) ||
                 (d->nodes >= ZH_CN_NODE_MAX)))
                return;
        }
    }
}

static void zh_cn_sort_paths(zh_cn_seg_t *d) {
    for (uint32_t i = 1; (i < d->made_paths); (i++)) {
        zh_cn_path_t t = d->paths[i];
        uint32_t j = i;
        while (((j > 0) && (d->paths[(j - 1)].score > t.score))) {
            d->paths[j] = d->paths[(j - 1)];
            j--;
        }
        d->paths[j] = t;
    }
}

static void zh_cn_rank_tones(zh_cn_seg_t *d) {
    if (((!d->tones[0]) || (d->made < 2)))
        return;
    sgime_cand_t *sorted[ZH_CN_PREDICT_MAX];
    uint32_t n = 0;
    for (uint32_t i = 0; (i < d->made); (i++)) {
        if ((strcmp(d->tone_keys[i], d->tones) == 0))
            sorted[(n++)] = d->out[i];
    }
    for (uint32_t i = 0; (i < d->made); (i++)) {
        if ((strcmp(d->tone_keys[i], d->tones) != 0))
            sorted[(n++)] = d->out[i];
    }
    for (uint32_t i = 0; (i < d->made); (i++))
        d->out[i] = sorted[i];
}

static void zh_cn_free_candidates(sgime_t *ime, sgime_cand_t **cands,
                                  uint32_t n) {
    for (uint32_t i = 0; (i < n); (i++))
        sgime_cand_free(ime, cands[i]);
}

// あいまい拼音の正規化。zh/ch/sh の h を落とし、ang/eng/ing を an/en/in にする。
static void zh_cn_fuzzy(const char *src, char *dst, size_t cap) {
    char stage[ZH_CN_INPUT_MAX];
    size_t n = 0;
    for (size_t i = 0; (src[i] && ((n + 1) < sizeof stage));) {
        if (((src[i] == 'z') && (src[(i + 1)] == 'h'))) {
            stage[(n++)] = 'z';
            i += 2;
        } else if (((src[i] == 'c') && (src[(i + 1)] == 'h'))) {
            stage[(n++)] = 'c';
            i += 2;
        } else if (((src[i] == 's') && (src[(i + 1)] == 'h'))) {
            stage[(n++)] = 's';
            i += 2;
        } else {
            stage[(n++)] = src[(i++)];
        }
    }
    stage[n] = '\0';

    size_t m = 0;
    for (size_t i = 0; (stage[i] && ((m + 2) < cap));) {
        if ((((strncmp((stage + i), "ang", 3) == 0) ||
              (strncmp((stage + i), "eng", 3) == 0)) ||
             (strncmp((stage + i), "ing", 3) == 0))) {
            dst[(m++)] = stage[i];
            dst[(m++)] = 'n';
            i += 3;
        } else {
            dst[(m++)] = stage[(i++)];
        }
    }
    dst[m] = '\0';
}

static int zh_cn_predict_mode(sgime_t *ime, const char *input, uint32_t n,
                              const char *tones, bool fuzzy, uint32_t max) {
    zh_cn_clear_candidates(ime);
    if ((!n))
        return 0;

    zh_cn_seg_t d = {0};
    d.ime = ime;
    d.input = input;
    d.n = n;
    d.tones = tones;
    d.fuzzy = fuzzy;
    d.max = max;

    // 後ろから、最後まで単語で覆える位置かを調べる。
    d.reachable[d.n] = true;
    for (uint32_t i = d.n; ((i--) > 0);) {
        for (uint32_t k = 0; (k < ZH_CN_WORD_COUNT); (k++)) {
            const zh_cn_word_t *w = (&kZhCnWords[k]);
            const uint32_t klen = ((d.fuzzy ? w->flen : w->len));
            if (((klen == 0) || ((i + klen) > d.n)))
                continue;
            if ((d.reachable[(i + klen)] &&
                 zh_cn_word_matches(w, (d.input + i), d.fuzzy, NULL))) {
                d.reachable[i] = true;
                break;
            }
        }
    }
    if ((!d.reachable[0]))
        return 0;

    d.paths = (zh_cn_path_t *)ime->alloc.alloc(
        ime->alloc.ctx, (ZH_CN_PATH_MAX * sizeof *d.paths));
    if ((!d.paths)) {
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }
    zh_cn_dfs((&d), 0);
    if (d.oom) {
        ime->alloc.free(ime->alloc.ctx, d.paths);
        zh_cn_free_candidates(ime, d.out, d.made);
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }
    if ((!d.made_paths)) {
        ime->alloc.free(ime->alloc.ctx, d.paths);
        return 0;
    }

    // 文脈を含む点数が高い順に候補にする。
    zh_cn_sort_paths((&d));
    for (uint32_t i = 0; ((i < d.made_paths) && (d.made < d.max)); (i++)) {
        const zh_cn_path_t *p = (&d.paths[i]);
        d.nseg = p->nwords;
        d.score = p->score;
        memcpy(d.seg, p->words, (p->nwords * sizeof d.seg[0]));
        zh_cn_emit((&d));
    }
    ime->alloc.free(ime->alloc.ctx, d.paths);
    d.paths = NULL;
    if (d.oom) {
        zh_cn_free_candidates(ime, d.out, d.made);
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }
    if ((!d.made))
        return 0;
    zh_cn_rank_tones((&d));

    sgime_cand_t **arr = (sgime_cand_t **)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)d.made * sizeof *arr));
    if ((!arr)) {
        zh_cn_free_candidates(ime, d.out, d.made);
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

static int zh_cn_predict(sgime_t *ime) {
    char letters[ZH_CN_INPUT_MAX];
    char tones[ZH_CN_INPUT_MAX];
    size_t ln = 0, tn = 0;
    for (uint32_t i = 0; (i < ime->zh_cn.n); (i++)) {
        const char c = ime->zh_cn.input[i];
        if (((c >= '1') && (c <= '5'))) {
            if (((tn + 1) < sizeof tones))
                tones[(tn++)] = c;
        } else if (((c >= 'a') && (c <= 'z'))) {
            if (((ln + 1) < sizeof letters))
                letters[(ln++)] = c;
        }
    }
    letters[ln] = '\0';
    tones[tn] = '\0';
    if ((!ln)) {
        zh_cn_clear_candidates(ime);
        return 0;
    }
    uint32_t max =
        ((ime->max_candidates ? ime->max_candidates : ZH_CN_PREDICT_MAX));
    if ((max > ZH_CN_PREDICT_MAX))
        max = ZH_CN_PREDICT_MAX;

    int r = zh_cn_predict_mode(ime, letters, (uint32_t)ln, tones, false, max);
    if ((r != 0))
        return r;

    char fuzzy[ZH_CN_INPUT_MAX];
    zh_cn_fuzzy(letters, fuzzy, sizeof fuzzy);
    // 入力がすでに正規形でも、辞書側の別綴り（zh/ch/sh など）と
    // 一致させるために、あいまい一致をもう一度試す。
    return zh_cn_predict_mode(ime, fuzzy, (uint32_t)strlen(fuzzy), tones, true,
                              max);
}

void sgime_zh_cn_reset(sgime_t *ime) {
    if ((!ime))
        return;
    zh_cn_clear(ime);
    ime->last_error = SGIME_OK;
}

sgime_event_t sgime_zh_cn_key(sgime_t *ime, uint32_t key) {
    if ((!ime))
        return SGIME_EVENT_ERROR;

    if (((key >= 'A') && (key <= 'Z')))
        key = (((key - 'A') + 'a'));
    if ((((key >= 'a') && (key <= 'z')) || ((key >= '1') && (key <= '5')))) {
        if (((ime->zh_cn.n + 1) >= ZH_CN_INPUT_MAX))
            return SGIME_EVENT_NONE;
        ime->zh_cn.input[(ime->zh_cn.n++)] = (char)key;
        ime->zh_cn.input[ime->zh_cn.n] = '\0';
        zh_cn_predict(ime);
        return SGIME_EVENT_UPDATED;
    }
    if (((key == '\'') || (key == '`')))
        return SGIME_EVENT_NONE; // 区切り

    if ((key == SGIME_KEY_BACKSPACE)) {
        if ((!ime->zh_cn.n))
            return SGIME_EVENT_NONE;
        ime->zh_cn.n--;
        ime->zh_cn.input[ime->zh_cn.n] = '\0';
        zh_cn_predict(ime);
        return SGIME_EVENT_UPDATED;
    }
    if (((key == SGIME_KEY_ESC) || (key == SGIME_KEY_CANCEL))) {
        if (((!ime->zh_cn.n) && (!ime->converting)))
            return SGIME_EVENT_NONE;
        zh_cn_clear(ime);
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
    if ((((key == SGIME_KEY_ENTER) || (key == SGIME_KEY_COMMIT)) ||
         (key == SGIME_KEY_SPACE))) {
        if (((!ime->converting) && (!ime->zh_cn.n)))
            return SGIME_EVENT_NONE;
        zh_cn_clear(ime);
        return SGIME_EVENT_COMMITTED;
    }
    return SGIME_EVENT_NONE;
}

int sgime_zh_cn_feed_utf8(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    for (const unsigned char *p = (const unsigned char *)text; (*p); (p++)) {
        if ((((((*p) >= 'a') && ((*p) <= 'z')) ||
              (((*p) >= 'A') && ((*p) <= 'Z'))) ||
             (((*p) >= '1') && ((*p) <= '5'))))
            sgime_zh_cn_key(ime, (*p));
    }
    return SGIME_OK;
}

int sgime_zh_cn_set_composition(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    zh_cn_clear(ime);
    for (const unsigned char *p = (const unsigned char *)text; (*p); (p++)) {
        uint32_t c = (*p);
        if (((c >= 'A') && (c <= 'Z')))
            c = (((c - 'A') + 'a'));
        if ((((c < 'a') || (c > 'z')) && ((c < '1') || (c > '5'))))
            continue;
        if (((ime->zh_cn.n + 1) >= ZH_CN_INPUT_MAX))
            break;
        ime->zh_cn.input[(ime->zh_cn.n++)] = (char)c;
    }
    ime->zh_cn.input[ime->zh_cn.n] = '\0';
    zh_cn_predict(ime);
    return SGIME_OK;
}

const char *sgime_zh_cn_preedit(const sgime_t *ime) {
    if ((!ime))
        return "";
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface;
    return ime->zh_cn.input;
}

size_t sgime_zh_cn_preedit_bytes(const sgime_t *ime) {
    if ((!ime))
        return 0;
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface_len;
    return ime->zh_cn.n;
}

const char *sgime_zh_cn_reading(const sgime_t *ime) {
    return ((ime ? ime->zh_cn.input : ""));
}

bool sgime_zh_cn_is_converting(const sgime_t *ime) {
    return ((ime && ime->converting));
}

int sgime_zh_cn_convert(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    return zh_cn_predict(ime);
}

int sgime_zh_cn_commit(sgime_t *ime, int index) {
    (void)index;
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    zh_cn_clear(ime);
    return SGIME_OK;
}
