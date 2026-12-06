// English predictive completion.
//
// English is a direct-input language: the composition is the word being
// typed.  While it is at least two characters long, a short list of
// frequency-ordered words with the same prefix is shown.  The user can
// accept the typed word (Enter/Space) or pick a completion (Tab/Up/Down).
// There is no automatic spelling correction and no Japanese-style bunsetsu
// conversion.
#include "sgime_internal.h"

#include <ctype.h>
#include <string.h>

static const char *const g_en_words[] = {
#include "en_words.inc"
};

#define EN_WORD_COUNT ((uint32_t)(sizeof g_en_words / sizeof g_en_words[0]))
#define EN_MAX_PREFIX 64u
#define EN_MAX_CANDIDATES 8u

static void en_clear(sgime_t *ime) {
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);
    sgime_comp_clear(ime);
    ime->converting = false;
}

static bool en_prefix_ci(const char *word, const char *prefix, size_t plen) {
    size_t i = 0;
    for (; (i < plen); (i++)) {
        unsigned char a = (unsigned char)word[i];
        unsigned char b = (unsigned char)prefix[i];
        if ((!a))
            return false;
        if ((tolower(a) != tolower(b)))
            return false;
    }
    return ((word[i] != '\0'));
}

// 0 = lowercase, 1 = capitalize first letter, 2 = uppercase.
static int en_case_mode(const char *s, size_t n) {
    bool any = false;
    bool all_upper = true;
    bool first_upper = false;
    for (size_t i = 0; (i < n); (i++)) {
        const unsigned char c = (unsigned char)s[i];
        if ((!isalpha(c)))
            continue;
        if ((!any))
            first_upper = ((isupper(c) != 0));
        any = true;
        if ((!isupper(c)))
            all_upper = false;
    }
    if ((!any))
        return 0;
    if ((all_upper && (n > 1)))
        return 2;
    if (first_upper)
        return 1;
    return 0;
}

static void en_apply_case(const char *word, int mode, char *out, size_t cap) {
    size_t i = 0;
    bool first = true;
    for (; (word[i] && ((i + 1) < cap)); (i++)) {
        unsigned char c = (unsigned char)word[i];
        if ((isalpha(c) && ((mode == 2) || ((mode == 1) && first))))
            c = (unsigned char)toupper(c);
        else if (isalpha(c))
            c = (unsigned char)tolower(c);
        out[i] = (char)c;
        if (isalpha(c))
            first = false;
    }
    out[i] = '\0';
}

static void en_free_candidates(sgime_t *ime, sgime_cand_t **arr, uint32_t n) {
    for (uint32_t i = 0; (i < n); (i++))
        sgime_cand_free(ime, arr[i]);
    ime->alloc.free(ime->alloc.ctx, arr);
}

static int en_rebuild(sgime_t *ime) {
    sgime_clear_candidates(ime);
    ime->converting = false;
    if ((((!ime->comp) || (ime->comp_len < 2)) ||
         (ime->comp_len >= EN_MAX_PREFIX)))
        return 0;

    char prefix[EN_MAX_PREFIX];
    memcpy(prefix, ime->comp, ime->comp_len);
    prefix[ime->comp_len] = '\0';
    const int mode = en_case_mode(prefix, ime->comp_len);

    uint32_t max =
        ((ime->max_candidates ? ime->max_candidates : EN_MAX_CANDIDATES));
    if ((max > EN_MAX_CANDIDATES))
        max = EN_MAX_CANDIDATES;
    sgime_cand_t **arr = (sgime_cand_t **)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)max * sizeof *arr));
    if ((!arr)) {
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }

    uint32_t n = 0;
    for (uint32_t i = 0; ((i < EN_WORD_COUNT) && (n < max)); (i++)) {
        const char *word = g_en_words[i];
        if ((!en_prefix_ci(word, prefix, ime->comp_len)))
            continue;
        char surface[128];
        en_apply_case(word, mode, surface, sizeof surface);
        const size_t slen = strlen(surface);
        const size_t rlen = strlen(word);
        sgime_cand_t *c = sgime_cand_new(ime, 1);
        if ((!c)) {
            en_free_candidates(ime, arr, n);
            ime->last_error = SGIME_ERR_MEMORY;
            return SGIME_ERR_MEMORY;
        }
        if ((!sgime_cand_add_word(ime, c, surface, (uint32_t)slen, word,
                                  (uint32_t)rlen, 0, ime->comp_len, 0,
                                  SGIME_FLAG_CONTENT, (int16_t)n))) {
            sgime_cand_free(ime, c);
            en_free_candidates(ime, arr, n);
            ime->last_error = SGIME_ERR_MEMORY;
            return SGIME_ERR_MEMORY;
        }
        sgime_cand_finish(ime, c);
        arr[(n++)] = c;
    }

    if ((n == 0)) {
        ime->alloc.free(ime->alloc.ctx, arr);
        return 0;
    }
    ime->cands = arr;
    ime->n_cands = (uint16_t)n;
    ime->cap_cands = (uint16_t)max;
    ime->selected = -1;
    ime->selected_bunsetsu = -1;
    ime->converting = true;
    return (int)n;
}

void sgime_en_reset(sgime_t *ime) {
    if ((!ime))
        return;
    en_clear(ime);
    ime->last_error = SGIME_OK;
}

sgime_event_t sgime_en_key(sgime_t *ime, uint32_t key) {
    if ((!ime))
        return SGIME_EVENT_ERROR;
    switch (key) {
    case SGIME_KEY_ESC:
    case SGIME_KEY_CANCEL:
        if (((!ime->comp_len) && (!ime->converting)))
            return SGIME_EVENT_NONE;
        en_clear(ime);
        return SGIME_EVENT_CANCELLED;
    case SGIME_KEY_BACKSPACE:
        if ((!ime->comp_len))
            return SGIME_EVENT_NONE;
        sgime_comp_backspace(ime);
        en_rebuild(ime);
        return SGIME_EVENT_UPDATED;
    case SGIME_KEY_TAB:
    case SGIME_KEY_NEXT:
        if ((!ime->n_cands))
            return SGIME_EVENT_NONE;
        ime->selected =
            (((ime->selected < 0) ? 0
                                  : ((ime->selected + 1) % (int)ime->n_cands)));
        return SGIME_EVENT_UPDATED;
    case SGIME_KEY_PREV:
        if ((!ime->n_cands))
            return SGIME_EVENT_NONE;
        ime->selected = (((ime->selected <= 0) ? ((int)ime->n_cands - 1)
                                               : (ime->selected - 1)));
        return SGIME_EVENT_UPDATED;
    case SGIME_KEY_ENTER:
    case SGIME_KEY_COMMIT:
        if ((!ime->comp_len))
            return SGIME_EVENT_NONE;
        en_clear(ime);
        return SGIME_EVENT_COMMITTED;
    case SGIME_KEY_SPACE:
        if ((!ime->comp_len))
            return SGIME_EVENT_NONE;
        en_clear(ime);
        return SGIME_EVENT_COMMITTED;
    default:
        break;
    }
    if (((key < 0x20u) || (key > 0x10FFFFu)))
        return SGIME_EVENT_NONE;
    if ((!sgime_comp_append_cp(ime, key, false))) {
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_EVENT_ERROR;
    }
    en_rebuild(ime);
    return SGIME_EVENT_UPDATED;
}

int sgime_en_feed_utf8(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    if ((!sgime_comp_append_utf8(ime, text, strlen(text))))
        return SGIME_ERR_MEMORY;
    en_rebuild(ime);
    return SGIME_OK;
}

int sgime_en_set_composition(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    en_clear(ime);
    return sgime_en_feed_utf8(ime, text);
}

const char *sgime_en_preedit(const sgime_t *ime) {
    if ((!ime))
        return "";
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface;
    return ((ime->comp ? ime->comp : ""));
}

size_t sgime_en_preedit_bytes(const sgime_t *ime) {
    if ((!ime))
        return 0;
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface_len;
    return ime->comp_len;
}

const char *sgime_en_reading(const sgime_t *ime) {
    return (((ime && ime->comp) ? ime->comp : ""));
}

bool sgime_en_is_converting(const sgime_t *ime) {
    return ((ime && ime->converting));
}

int sgime_en_convert(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    return en_rebuild(ime);
}

int sgime_en_commit(sgime_t *ime, int index) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if (((index >= 0) && (index < ime->n_cands)))
        ime->selected = index;
    en_clear(ime);
    return SGIME_OK;
}
