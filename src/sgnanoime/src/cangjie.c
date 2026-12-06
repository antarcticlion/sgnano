// Hong Kong Traditional Chinese, Cangjie input.
//
// Cangjie codes are 1-5 letters.  The table comes from Unicode Unihan
// kCangjie; candidates are characters whose code starts with the typed code.
#include "sgime_internal.h"

#include <string.h>

typedef struct {
    const char *code;
    const char *surface;
} cj_entry_t;

static const cj_entry_t kCangjie[] = {
#include "cangjie.inc"
};

#define CJ_COUNT ((uint32_t)(sizeof kCangjie / sizeof kCangjie[0]))
#define CJ_PREDICT_MAX 8u
#define CJ_CODE_MAX 5u

static void cj_clear_candidates(sgime_t *ime) {
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);
    ime->converting = false;
}

static void cj_clear(sgime_t *ime) {
    ime->cj.n = 0;
    ime->cj.code[0] = '\0';
    cj_clear_candidates(ime);
}

static int cj_predict(sgime_t *ime) {
    cj_clear_candidates(ime);
    if ((!ime->cj.n))
        return 0;

    uint32_t max =
        ((ime->max_candidates ? ime->max_candidates : CJ_PREDICT_MAX));
    if ((max > CJ_PREDICT_MAX))
        max = CJ_PREDICT_MAX;
    sgime_cand_t **arr = (sgime_cand_t **)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)max * sizeof *arr));
    if ((!arr)) {
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }

    const uint32_t nlen = ime->cj.n;
    uint32_t n = 0;
    // 表はコード順なので、完全一致が先、次に前方一致の長いコードが来る。
    for (uint32_t i = 0; ((i < CJ_COUNT) && (n < max)); (i++)) {
        if ((strncmp(kCangjie[i].code, ime->cj.code, nlen) != 0))
            continue;
        const char *surface = kCangjie[i].surface;
        sgime_cand_t *c = sgime_cand_new(ime, 1);
        if ((!c))
            break;
        if ((!sgime_cand_add_word(ime, c, surface, (uint32_t)strlen(surface),
                                  kCangjie[i].code,
                                  (uint32_t)strlen(kCangjie[i].code), 0, 0, 0,
                                  SGIME_FLAG_CONTENT, (int16_t)n))) {
            sgime_cand_free(ime, c);
            break;
        }
        sgime_cand_finish(ime, c);
        c->cost = (int32_t)n;
        arr[(n++)] = c;
    }
    if ((!n)) {
        ime->alloc.free(ime->alloc.ctx, arr);
        return 0;
    }
    ime->cands = arr;
    ime->n_cands = (uint16_t)n;
    ime->cap_cands = (uint16_t)max;
    ime->selected = 0;
    ime->selected_bunsetsu = -1;
    ime->converting = true;
    return (int)n;
}

void sgime_cj_reset(sgime_t *ime) {
    if ((!ime))
        return;
    cj_clear(ime);
    ime->last_error = SGIME_OK;
}

sgime_event_t sgime_cj_key(sgime_t *ime, uint32_t key) {
    if ((!ime))
        return SGIME_EVENT_ERROR;
    if (((key >= 'a') && (key <= 'z')))
        key = (((key - 'a') + 'A'));
    if (((key >= 'A') && (key <= 'Z'))) {
        if ((ime->cj.n >= CJ_CODE_MAX))
            return SGIME_EVENT_NONE;
        ime->cj.code[(ime->cj.n++)] = (char)key;
        ime->cj.code[ime->cj.n] = '\0';
        cj_predict(ime);
        return SGIME_EVENT_UPDATED;
    }
    if ((key == SGIME_KEY_BACKSPACE)) {
        if ((!ime->cj.n))
            return SGIME_EVENT_NONE;
        ime->cj.n--;
        ime->cj.code[ime->cj.n] = '\0';
        cj_predict(ime);
        return SGIME_EVENT_UPDATED;
    }
    if (((key == SGIME_KEY_ESC) || (key == SGIME_KEY_CANCEL))) {
        if (((!ime->cj.n) && (!ime->converting)))
            return SGIME_EVENT_NONE;
        cj_clear(ime);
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
        if (((!ime->converting) && (!ime->cj.n)))
            return SGIME_EVENT_NONE;
        cj_clear(ime);
        return SGIME_EVENT_COMMITTED;
    }
    return SGIME_EVENT_NONE;
}

int sgime_cj_feed_utf8(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    for (const unsigned char *p = (const unsigned char *)text; (*p); (p++)) {
        if (((((*p) >= 'A') && ((*p) <= 'Z')) ||
             (((*p) >= 'a') && ((*p) <= 'z'))))
            sgime_cj_key(ime, (*p));
    }
    return SGIME_OK;
}

int sgime_cj_set_composition(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    cj_clear(ime);
    for (const unsigned char *p = (const unsigned char *)text; (*p); (p++)) {
        uint32_t c = (*p);
        if (((c >= 'a') && (c <= 'z')))
            c = (((c - 'a') + 'A'));
        if (((c < 'A') || (c > 'Z')))
            continue;
        if ((ime->cj.n >= CJ_CODE_MAX))
            break;
        ime->cj.code[(ime->cj.n++)] = (char)c;
    }
    ime->cj.code[ime->cj.n] = '\0';
    cj_predict(ime);
    return SGIME_OK;
}

const char *sgime_cj_preedit(const sgime_t *ime) {
    if ((!ime))
        return "";
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface;
    return ime->cj.code;
}

size_t sgime_cj_preedit_bytes(const sgime_t *ime) {
    if ((!ime))
        return 0;
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface_len;
    return ime->cj.n;
}

const char *sgime_cj_reading(const sgime_t *ime) {
    return ((ime ? ime->cj.code : ""));
}

bool sgime_cj_is_converting(const sgime_t *ime) {
    return ((ime && ime->converting));
}

int sgime_cj_convert(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    return cj_predict(ime);
}

int sgime_cj_commit(sgime_t *ime, int index) {
    (void)index;
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    cj_clear(ime);
    return SGIME_OK;
}
