// libsgnanoime の入口。組成・候補・確定・学習・キー入力をまとめる。
#include "sgime_internal.h"

#define INF_COST 0x3FFFFFFF

const char *sgime_strerror(int err) {
    switch (err) {
    case SGIME_OK:
        return "ok";
    case SGIME_ERR_ARGUMENT:
        return "invalid argument";
    case SGIME_ERR_FORMAT:
        return "bad dictionary or learning file";
    case SGIME_ERR_MEMORY:
        return "out of memory";
    case SGIME_ERR_IO:
        return "I/O error";
    case SGIME_ERR_NOT_FOUND:
        return "not found";
    case SGIME_ERR_BUFFER:
        return "buffer too small";
    case SGIME_ERR_STATE:
        return "invalid state";
    case SGIME_ERR_UNSUPPORTED:
        return "unsupported";
    default:
        return "unknown error";
    }
}

const char *sgime_version_string(void) {
    return "sgnanoime " SGIME_VERSION " (" SGIME_ENGINE_JA ")";
}

bool sgime_kana_only(const sgime_t *ime) {
    return ((ime && ime->kana_only));
}

void sgime_set_error(sgime_t *ime, int err) {
    if (ime)
        ime->last_error = err;
}

int sgime_last_error(const sgime_t *ime) {
    return ((ime ? ime->last_error : SGIME_ERR_ARGUMENT));
}

const char *sgime_last_error_text(const sgime_t *ime) {
    return sgime_strerror(sgime_last_error(ime));
}

// ---- 伸びる置き場 ----

static bool grow_bytes(sgime_t *ime, char **p, uint32_t *cap, uint32_t need) {
    if (((*cap) >= need))
        return true;
    uint32_t ncap = (((*cap) ? (*cap) : 64));
    while ((ncap < need)) {
        if ((ncap > (UINT32_MAX / 2)))
            return false;
        ncap *= 2;
    }
    char *np = (char *)ime->alloc.alloc(ime->alloc.ctx, ncap);
    if ((!np))
        return false;
    if ((*p)) {
        memcpy(np, (*p), (*cap));
        ime->alloc.free(ime->alloc.ctx, (*p));
    }
    *p = np;
    *cap = ncap;
    return true;
}

bool sgime_comp_reserve(sgime_t *ime, uint32_t kana_need, uint32_t byte_need) {
    if ((!grow_bytes(ime, (&ime->comp), (&ime->comp_cap), byte_need)))
        return false;
    if ((!grow_bytes(ime, (&ime->reading), (&ime->reading_cap), byte_need)))
        return false;
    if ((ime->kana_cap < kana_need)) {
        uint32_t ncap = ((ime->kana_cap ? ime->kana_cap : 64));
        while ((ncap < kana_need))
            ncap *= 2;
        uint8_t *nk = (uint8_t *)ime->alloc.alloc(ime->alloc.ctx, ncap);
        uint32_t *no = (uint32_t *)ime->alloc.alloc(
            ime->alloc.ctx, (((size_t)ncap + 1) * sizeof(uint32_t)));
        uint32_t *nr = (uint32_t *)ime->alloc.alloc(
            ime->alloc.ctx, (((size_t)ncap + 1) * sizeof(uint32_t)));
        if ((((!nk) || (!no)) || (!nr))) {
            if (nk)
                ime->alloc.free(ime->alloc.ctx, nk);
            if (no)
                ime->alloc.free(ime->alloc.ctx, no);
            if (nr)
                ime->alloc.free(ime->alloc.ctx, nr);
            return false;
        }
        if (ime->kana) {
            memcpy(nk, ime->kana, ime->kana_cap);
            ime->alloc.free(ime->alloc.ctx, ime->kana);
        }
        if (ime->kana_off) {
            memcpy(no, ime->kana_off,
                   (((size_t)ime->kana_cap + 1) * sizeof(uint32_t)));
            ime->alloc.free(ime->alloc.ctx, ime->kana_off);
        }
        if (ime->read_off) {
            memcpy(nr, ime->read_off,
                   (((size_t)ime->kana_cap + 1) * sizeof(uint32_t)));
            ime->alloc.free(ime->alloc.ctx, ime->read_off);
        }
        ime->kana = nk;
        ime->kana_off = no;
        ime->read_off = nr;
        ime->kana_cap = ncap;
    }
    return true;
}

bool sgime_comp_append_cp(sgime_t *ime, uint32_t cp, bool normalized) {
    uint32_t app_cp = ((normalized ? sgime_kata_to_hira_cp(cp) : cp));
    char tmp[4];
    int n = sgime_utf8_encode(app_cp, tmp, sizeof tmp);
    if ((n < 0))
        return false;
    uint32_t rcp = sgime_kata_to_hira_cp(cp);
    char rt[4];
    int rn = sgime_utf8_encode(rcp, rt, sizeof rt);
    if ((rn < 0))
        return false;
    if ((!sgime_comp_reserve(ime, (ime->kana_len + 2),
                             ((ime->comp_len + (uint32_t)n) + 1))))
        return false;
    if ((((ime->reading_len + (uint32_t)rn) + 1) > ime->reading_cap)) {
        if ((!grow_bytes(ime, (&ime->reading), (&ime->reading_cap),
                         ((ime->reading_len + (uint32_t)rn) + 1))))
            return false;
    }
    uint32_t c0 = ime->comp_len;
    uint32_t r0 = ime->reading_len;
    memcpy((ime->comp + ime->comp_len), tmp, (size_t)n);
    ime->comp_len += (uint32_t)n;
    memcpy((ime->reading + ime->reading_len), rt, (size_t)rn);
    ime->reading_len += (uint32_t)rn;
    int code = sgime_kana_code(rcp);
    ime->kana[ime->kana_len] = ((code ? (uint8_t)code : 0));
    ime->kana_off[ime->kana_len] = c0;
    ime->read_off[ime->kana_len] = r0;
    ime->kana_len++;
    ime->kana_off[ime->kana_len] = ime->comp_len;
    ime->read_off[ime->kana_len] = ime->reading_len;
    ime->comp[ime->comp_len] = '\0';
    ime->reading[ime->reading_len] = '\0';
    return true;
}

bool sgime_comp_append_utf8(sgime_t *ime, const char *s, size_t len) {
    size_t i = 0;
    while ((i < len)) {
        size_t used = 0;
        uint32_t cp = sgime_utf8_decode((s + i), (len - i), (&used));
        if ((!used))
            return false;
        if ((!sgime_comp_append_cp(ime, cp, false)))
            return false;
        i += used;
    }
    return true;
}

void sgime_comp_clear(sgime_t *ime) {
    ime->comp_len = 0;
    ime->reading_len = 0;
    ime->kana_len = 0;
    if ((ime->comp && ime->comp_cap))
        ime->comp[0] = '\0';
    if ((ime->reading && ime->reading_cap))
        ime->reading[0] = '\0';
    if (ime->kana_off)
        ime->kana_off[0] = 0;
    if (ime->read_off)
        ime->read_off[0] = 0;
}

void sgime_comp_backspace(sgime_t *ime) {
    if (((!ime) || (!ime->kana_len)))
        return;
    ime->kana_len--;
    ime->comp_len = ime->kana_off[ime->kana_len];
    ime->reading_len = ime->read_off[ime->kana_len];
    if (ime->comp)
        ime->comp[ime->comp_len] = '\0';
    if (ime->reading)
        ime->reading[ime->reading_len] = '\0';
}

void sgime_comp_rebuild_reading(sgime_t *ime) {
    (void)ime;
}

// ---- 候補 ----

static bool cand_append(sgime_t *ime, char **buf, uint32_t *len, uint32_t *cap,
                        const char *p, uint32_t n) {
    if ((!n))
        return true;
    if ((((*len) + n) > (*cap))) {
        uint32_t ncap = (((*cap) ? (*cap) : 64));
        while ((ncap < ((*len) + n))) {
            if ((ncap > (UINT32_MAX / 2)))
                return false;
            ncap *= 2;
        }
        char *np = (char *)ime->alloc.alloc(ime->alloc.ctx, ncap);
        if ((!np))
            return false;
        if ((*buf)) {
            memcpy(np, (*buf), (*len));
            ime->alloc.free(ime->alloc.ctx, (*buf));
        }
        *buf = np;
        *cap = ncap;
    }
    memcpy(((*buf) + (*len)), p, n);
    *len += n;
    return true;
}

sgime_cand_t *sgime_cand_new(sgime_t *ime, uint32_t n_words) {
    sgime_cand_t *c =
        (sgime_cand_t *)ime->alloc.alloc(ime->alloc.ctx, sizeof *c);
    if ((!c))
        return NULL;
    memset(c, 0, sizeof *c);
    uint32_t wcap = ((n_words ? n_words : 1));
    c->words = (sgime_word_t *)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)wcap * sizeof *c->words));
    c->bunsetsu = (sgime_bunsetsu_t *)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)wcap * sizeof *c->bunsetsu));
    if (((!c->words) || (!c->bunsetsu))) {
        if (c->words)
            ime->alloc.free(ime->alloc.ctx, c->words);
        if (c->bunsetsu)
            ime->alloc.free(ime->alloc.ctx, c->bunsetsu);
        ime->alloc.free(ime->alloc.ctx, c);
        return NULL;
    }
    memset(c->words, 0, ((size_t)wcap * sizeof *c->words));
    c->cap_words = (uint16_t)wcap;
    c->cap_bunsetsu = (uint16_t)wcap;
    return c;
}

void sgime_cand_free(sgime_t *ime, sgime_cand_t *c) {
    if ((!c))
        return;
    if (c->words)
        ime->alloc.free(ime->alloc.ctx, c->words);
    if (c->bunsetsu)
        ime->alloc.free(ime->alloc.ctx, c->bunsetsu);
    if (c->surface)
        ime->alloc.free(ime->alloc.ctx, c->surface);
    if (c->reading)
        ime->alloc.free(ime->alloc.ctx, c->reading);
    ime->alloc.free(ime->alloc.ctx, c);
}

static bool cand_grow_words(sgime_t *ime, sgime_cand_t *c) {
    if ((c->n_words < c->cap_words))
        return true;
    uint16_t ncap = ((c->cap_words ? (uint16_t)(c->cap_words * 2) : 8));
    if ((ncap <= c->cap_words))
        return false;
    sgime_word_t *nw = (sgime_word_t *)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)ncap * sizeof *nw));
    if ((!nw))
        return false;
    memcpy(nw, c->words, ((size_t)c->n_words * sizeof *nw));
    ime->alloc.free(ime->alloc.ctx, c->words);
    c->words = nw;
    sgime_bunsetsu_t *nb = (sgime_bunsetsu_t *)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)ncap * sizeof *nb));
    if ((!nb))
        return false;
    memcpy(nb, c->bunsetsu, ((size_t)c->n_bunsetsu * sizeof *nb));
    ime->alloc.free(ime->alloc.ctx, c->bunsetsu);
    c->bunsetsu = nb;
    c->cap_words = ncap;
    c->cap_bunsetsu = ncap;
    return true;
}

bool sgime_cand_add_word(sgime_t *ime, sgime_cand_t *c, const char *surface,
                         uint32_t slen, const char *reading, uint32_t rlen,
                         uint32_t start, uint32_t end, uint8_t class_id,
                         uint8_t flags, int16_t cost) {
    if ((!cand_grow_words(ime, c)))
        return false;
    uint32_t soff = c->surface_len;
    uint32_t roff = c->reading_len;
    if ((!cand_append(ime, (&c->surface), (&c->surface_len), (&c->surface_cap),
                      surface, slen)))
        return false;
    if ((!cand_append(ime, (&c->reading), (&c->reading_len), (&c->reading_cap),
                      reading, rlen)))
        return false;
    sgime_word_t *w = (&c->words[(c->n_words++)]);
    w->surface_off = soff;
    w->surface_len = slen;
    w->reading_off = roff;
    w->reading_len = rlen;
    w->start = start;
    w->end = end;
    w->class_id = class_id;
    w->flags = flags;
    w->cost = cost;
    return true;
}

static bool word_is_modifier(const sgime_t *ime, const sgime_word_t *w) {
    return ((sgime_dict_class_is(ime->dict, w->class_id, "連体詞") ||
             sgime_dict_class_is(ime->dict, w->class_id, "副詞")));
}

static bool bunsetsu_has_content(const sgime_t *ime, const sgime_cand_t *c,
                                 const sgime_bunsetsu_t *b) {
    for (uint16_t i = 0; (i < b->n_words); (i++)) {
        const sgime_word_t *w = (&c->words[(b->first_word + i)]);
        if (((w->flags & SGIME_FLAG_PUNCT) ||
             ((w->flags & SGIME_FLAG_CONTENT) && (!word_is_modifier(ime, w)))))
            return true;
    }
    return false;
}

static void cand_build_bunsetsu(const sgime_t *ime, sgime_cand_t *c) {
    c->n_bunsetsu = 0;
    if ((!c->n_words))
        return;
    bool has_content = false;
    for (uint16_t i = 0; (i < c->n_words); (i++)) {
        const sgime_word_t *w = (&c->words[i]);
        bool start_new = ((i == 0));
        if ((!start_new)) {
            const sgime_word_t *p = (&c->words[(i - 1)]);
            if ((w->flags & SGIME_FLAG_PUNCT))
                start_new = true;
            else if ((p->flags & SGIME_FLAG_PUNCT))
                start_new = true;
            else if ((w->flags & SGIME_FLAG_FUNCTION)) {
                if (((w->flags & SGIME_FLAG_PREFIX) && has_content))
                    start_new = true;
            } else if ((w->flags & SGIME_FLAG_CONTENT)) {
                if ((word_is_modifier(ime, w) && (!has_content)))
                    start_new = false;
                else if (has_content)
                    start_new = true;
            }
        }
        if ((start_new || (c->n_bunsetsu == 0))) {
            if ((c->n_bunsetsu >= c->cap_bunsetsu))
                break;
            sgime_bunsetsu_t *b = (&c->bunsetsu[(c->n_bunsetsu++)]);
            b->start = w->start;
            b->end = w->end;
            b->first_word = i;
            b->n_words = 0;
            has_content = false;
        }
        sgime_bunsetsu_t *b = (&c->bunsetsu[(c->n_bunsetsu - 1)]);
        b->n_words++;
        b->end = w->end;
        if (((w->flags & SGIME_FLAG_CONTENT) && (!word_is_modifier(ime, w))))
            has_content = true;
    }
    // 助詞だけの文節は前の文節に付ける（文頭なら残す）。
    uint16_t out = 0;
    for (uint16_t i = 0; (i < c->n_bunsetsu); (i++)) {
        sgime_bunsetsu_t b = c->bunsetsu[i];
        bool content = bunsetsu_has_content(ime, c, (&b));
        if (((out > 0) && (!content))) {
            c->bunsetsu[(out - 1)].n_words += b.n_words;
            c->bunsetsu[(out - 1)].end = b.end;
        } else {
            c->bunsetsu[(out++)] = b;
        }
    }
    c->n_bunsetsu = out;
}

void sgime_cand_finish(sgime_t *ime, sgime_cand_t *c) {
    if ((!c))
        return;
    if ((!cand_append(ime, (&c->surface), (&c->surface_len), (&c->surface_cap),
                      "\0", 1)))
        return;
    c->surface_len--;
    if ((!cand_append(ime, (&c->reading), (&c->reading_len), (&c->reading_cap),
                      "\0", 1)))
        return;
    c->reading_len--;
    if (c->n_words) {
        c->start = c->words[0].start;
        c->end = c->words[(c->n_words - 1)].end;
    }
    cand_build_bunsetsu(ime, c);
}

void sgime_clear_candidates(sgime_t *ime) {
    if ((!ime))
        return;
    for (uint16_t i = 0; (i < ime->n_cands); (i++))
        sgime_cand_free(ime, ime->cands[i]);
    if (ime->cands)
        ime->alloc.free(ime->alloc.ctx, ime->cands);
    ime->cands = NULL;
    ime->n_cands = ((ime->cap_cands = 0));
    ime->selected = -1;
    ime->selected_bunsetsu = -1;
}

void sgime_clear_bunsetsu_candidates(sgime_t *ime) {
    if ((!ime))
        return;
    for (uint16_t i = 0; (i < ime->n_bcands); (i++))
        sgime_cand_free(ime, ime->bcands[i]);
    if (ime->bcands)
        ime->alloc.free(ime->alloc.ctx, ime->bcands);
    ime->bcands = NULL;
    ime->n_bcands = ((ime->cap_bcands = 0));
    ime->bunsetsu_target = -1;
    ime->bunsetsu_candidate = -1;
}

// ---- 作成・破棄 ----

static bool default_alloc(sgime_t *ime, const sgime_config_t *cfg) {
    if (((cfg->alloc && cfg->alloc->alloc) && cfg->alloc->free)) {
        ime->alloc = (*cfg->alloc);
    } else {
        if ((!sgime_default_allocator((&ime->alloc))))
            return false;
    }
    return true;
}

sgime_t *sgime_create(const sgime_config_t *cfg) {
    if ((!cfg))
        return NULL;
    sgime_t *ime = NULL;
    sgime_alloc_t a;
    if (((cfg->alloc && cfg->alloc->alloc) && cfg->alloc->free))
        a = (*cfg->alloc);
    else if ((!sgime_default_allocator((&a))))
        return NULL;
    ime = (sgime_t *)a.alloc(a.ctx, sizeof *ime);
    if ((!ime))
        return NULL;
    memset(ime, 0, sizeof *ime);
    ime->own_alloc = true;
    if ((!default_alloc(ime, cfg))) {
        ime->alloc.free(ime->alloc.ctx, ime);
        return NULL;
    }
    ime->io = cfg->io;
    const sgime_lang_t lang_id =
        ((((unsigned)cfg->language < SGIME_LANG_COUNT) ? cfg->language
                                                       : SGIME_LANG_JA));
    const sgime_lang_driver_t *driver = sgime_lang_driver_for(lang_id);
    const sgime_language_info_t *linfo = sgime_language_info(lang_id);
    if ((!driver)) {
        ime->alloc.free(ime->alloc.ctx, ime);
        return NULL;
    }
    ime->lang = driver;
    ime->lang_id = lang_id;
    {
        const char *dp = ((cfg->dict_path ? cfg->dict_path
                                          : (linfo ? linfo->dict_path : NULL)));
        if (dp) {
            size_t n = strlen(dp);
            if ((n >= sizeof ime->dict_path))
                n = ((sizeof ime->dict_path - 1));
            memcpy(ime->dict_path, dp, n);
            ime->dict_path[n] = '\0';
        }
    }
    {
        const char *lp =
            ((cfg->learn_path ? cfg->learn_path : SGIME_LEARN_DEFAULT_PATH));
        size_t n = strlen(lp);
        if ((n >= sizeof ime->learn_path))
            n = ((sizeof ime->learn_path - 1));
        memcpy(ime->learn_path, lp, n);
        ime->learn_path[n] = '\0';
    }
    {
        const char *up =
            ((cfg->user_path ? cfg->user_path : SGIME_USER_DEFAULT_PATH));
        size_t n = strlen(up);
        if ((n >= sizeof ime->user_path))
            n = ((sizeof ime->user_path - 1));
        memcpy(ime->user_path, up, n);
        ime->user_path[n] = '\0';
    }
    ime->max_candidates = ((cfg->max_candidates ? cfg->max_candidates : 32));
    if ((ime->max_candidates > 64))
        ime->max_candidates = 64;
    ime->predict_enabled = true;
    ime->max_bunsetsu = ((cfg->max_bunsetsu ? cfg->max_bunsetsu : 32));
    if ((ime->max_bunsetsu > 64))
        ime->max_bunsetsu = 64;
    ime->load_learning = cfg->load_learning;
    ime->autosave_learning = cfg->autosave_learning;
    ime->selected = -1;
    ime->selected_bunsetsu = -1;
    ime->bunsetsu_target = -1;
    ime->bunsetsu_candidate = -1;
    sgime_buf_init((&ime->node_surfaces));
    sgime_buf_init((&ime->node_readings));
    sgime_buf_init((&ime->bunsetsu_text));

    if (driver->needs_dictionary) {
        if (cfg->dict) {
            ime->dict = (sgime_dict_t *)cfg->dict;
            ime->own_dict = false;
        } else if ((lang_id == SGIME_LANG_JA)) {
            size_t dsize = 0;
            const uint8_t *blob = sgime_default_dictionary((&dsize));
            if ((blob && dsize)) {
                ime->dict = sgime_dict_open_memory(blob, dsize, (&ime->alloc));
                ime->own_dict = true;
            } else if ((ime->io && ime->dict_path[0])) {
                ime->dict =
                    sgime_dict_open_io(ime->io, ime->dict_path, (&ime->alloc));
                ime->own_dict = true;
            }
        }
        if ((!ime->dict)) {
            // 辞書が見つからないときは、かな入力だけに制限して起動する。
            // 実機で S: に辞書を置けない場合のフォールバック。
            ime->kana_only = true;
            ime->last_error = SGIME_ERR_NOT_FOUND;
        }
    } else if (cfg->dict) {
        ime->dict = (sgime_dict_t *)cfg->dict;
        ime->own_dict = false;
    }

    ime->pos_head = (uint32_t *)ime->alloc.alloc(
        ime->alloc.ctx, ((SGIME_MAX_INPUT + 1) * sizeof(uint32_t)));
    if ((!ime->pos_head))
        goto fail;
    for (uint32_t i = 0; (i <= SGIME_MAX_INPUT); (i++))
        ime->pos_head[i] = UINT32_MAX;
    if ((!sgime_comp_reserve(ime, 2, 8)))
        goto fail;
    sgime_comp_clear(ime);
    if ((!sgime_learn_init(ime, SGIME_LEARN_WORDS, SGIME_LEARN_BIGRAMS)))
        goto fail;
    if ((!sgime_user_init(ime)))
        goto fail;
    if (((driver->needs_dictionary && ime->io) && (!ime->kana_only))) {
        sgime_user_load_io(ime);
        if (ime->load_learning) {
            int r = sgime_learn_load_io(ime);
            if ((r == SGIME_ERR_FORMAT)) {
                sgime_learn_clear_internal(ime);
                ime->last_error = SGIME_OK;
            }
        }
    }
    if ((!ime->kana_only))
        ime->last_error = SGIME_OK;
    return ime;

fail:
    sgime_destroy(ime);
    return NULL;
}

sgime_t *sgime_create_default(const sgime_config_t *cfg) {
    return sgime_create(cfg);
}

static void pv_clear(sgime_t *ime); // 入力中の区切り（下）

void sgime_destroy(sgime_t *ime) {
    if ((!ime))
        return;
    if (((((sgime_lang_is_ja(ime) && (!ime->kana_only)) && ime->io) &&
          ime->learn.words) &&
         ime->learn.dirty))
        sgime_learn_save_io(ime);
    if ((((sgime_lang_is_ja(ime) && (!ime->kana_only)) && ime->io) &&
         ime->user_dirty))
        sgime_user_save_io(ime);
    pv_clear(ime);
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);
    if (ime->comp)
        ime->alloc.free(ime->alloc.ctx, ime->comp);
    if (ime->reading)
        ime->alloc.free(ime->alloc.ctx, ime->reading);
    if (ime->kana)
        ime->alloc.free(ime->alloc.ctx, ime->kana);
    if (ime->kana_off)
        ime->alloc.free(ime->alloc.ctx, ime->kana_off);
    if (ime->read_off)
        ime->alloc.free(ime->alloc.ctx, ime->read_off);
    if (ime->pos_head)
        ime->alloc.free(ime->alloc.ctx, ime->pos_head);
    if (ime->nodes)
        ime->alloc.free(ime->alloc.ctx, ime->nodes);
    if (ime->node_next)
        ime->alloc.free(ime->alloc.ctx, ime->node_next);
    if (ime->vp_cost)
        ime->alloc.free(ime->alloc.ctx, ime->vp_cost);
    if (ime->vp_node)
        ime->alloc.free(ime->alloc.ctx, ime->vp_node);
    if (ime->vp_surf)
        ime->alloc.free(ime->alloc.ctx, ime->vp_surf);
    if (ime->vp_active)
        ime->alloc.free(ime->alloc.ctx, ime->vp_active);
    if (ime->vp_active_n)
        ime->alloc.free(ime->alloc.ctx, ime->vp_active_n);
    if (ime->bp_node)
        ime->alloc.free(ime->alloc.ctx, ime->bp_node);
    if (ime->bp_class)
        ime->alloc.free(ime->alloc.ctx, ime->bp_class);
    if (ime->path)
        ime->alloc.free(ime->alloc.ctx, ime->path);
    if (ime->pen_entry)
        ime->alloc.free(ime->alloc.ctx, ime->pen_entry);
    if (ime->pen_unknown)
        ime->alloc.free(ime->alloc.ctx, ime->pen_unknown);
    if (ime->read_cache_idx)
        ime->alloc.free(ime->alloc.ctx, ime->read_cache_idx);
    if (ime->read_cache_off)
        ime->alloc.free(ime->alloc.ctx, ime->read_cache_off);
    sgime_buf_free(ime, (&ime->node_surfaces));
    sgime_buf_free(ime, (&ime->node_readings));
    sgime_buf_free(ime, (&ime->bunsetsu_text));
    sgime_learn_dispose(ime);
    sgime_user_dispose(ime);
    if ((ime->own_dict && ime->dict))
        sgime_dict_close(ime->dict);
    ime->alloc.free(ime->alloc.ctx, ime);
}

// ---- 入力 ----

void jinenjyo_reset(sgime_t *ime) {
    if ((!ime))
        return;
    pv_clear(ime);
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);
    sgime_comp_clear(ime);
    sgime_romaji_reset(ime);
    ime->converting = false;
    ime->predicting = false;
    ime->last_error = SGIME_OK;
}

const char *jinenjyo_preedit(const sgime_t *ime) {
    if ((!ime))
        return "";
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface;
    return ((ime->comp ? ime->comp : ""));
}

size_t jinenjyo_preedit_bytes(const sgime_t *ime) {
    if ((!ime))
        return 0;
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface_len;
    return ime->comp_len;
}

const char *jinenjyo_reading(const sgime_t *ime) {
    return (((ime && ime->reading) ? ime->reading : ""));
}

const char *sgime_romaji_pending(const sgime_t *ime) {
    return (((ime && ime->roma_len) ? ime->roma : ""));
}

bool jinenjyo_is_converting(const sgime_t *ime) {
    return ((ime && ime->converting));
}

int jinenjyo_feed_utf8(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    size_t len = strlen(text);
    size_t i = 0;
    while ((i < len)) {
        size_t used = 0;
        uint32_t cp = sgime_utf8_decode((text + i), (len - i), (&used));
        if ((!used))
            return SGIME_ERR_FORMAT;
        if (((cp < 0x80) && (cp >= 0x20))) {
            if ((sgime_romaji_feed(ime, cp) != 0))
                return SGIME_ERR_MEMORY;
        } else {
            if ((sgime_romaji_flush(ime) != 0))
                return SGIME_ERR_MEMORY;
            if ((!sgime_comp_append_cp(ime, cp, false)))
                return SGIME_ERR_MEMORY;
        }
        i += used;
    }
    return SGIME_OK;
}

int jinenjyo_set_composition(sgime_t *ime, const char *kana_utf8) {
    if (((!ime) || (!kana_utf8)))
        return SGIME_ERR_ARGUMENT;
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);
    sgime_comp_clear(ime);
    sgime_romaji_reset(ime);
    ime->converting = false;
    ime->predicting = false;
    return jinenjyo_feed_utf8(ime, kana_utf8);
}

static sgime_event_t cancel_conversion(sgime_t *ime) {
    if (ime->converting) {
        sgime_clear_candidates(ime);
        ime->converting = false;
        ime->predicting = false;
        return SGIME_EVENT_CANCELLED;
    }
    return SGIME_EVENT_NONE;
}

// ---- 日本語の前方一致予測 ----
#define JP_PREDICT_MAX 8
#define JP_PREDICT_SCAN_MAX 4000
#define JP_PREDICT_MIN_KANA 2

typedef struct {
    int rank;
    int cost;
    uint32_t extension;
    char surface[256];
    uint32_t surface_len;
    char reading[192];
    uint32_t reading_len;
    uint8_t class_id;
    uint8_t flags;
} jp_predict_item_t;

static int jp_predict_rank(int cost, uint32_t extension) {
    // Prefer a word whose reading is the typed prefix, then shorter
    // extensions, and finally the dictionary cost.
    return ((((int)extension * 100000) + (cost + 32768)));
}

static bool jp_predict_add(jp_predict_item_t *items, int *n, int max,
                           const sgime_entry_t *e, const char *reading,
                           uint32_t reading_len, int cost, uint32_t extension) {
    if ((((!e->surface) || (!e->surface_len)) ||
         (e->surface_len >= sizeof items[0].surface)))
        return false;
    const int rank = jp_predict_rank(cost, extension);
    for (int i = 0; (i < (*n)); (i++)) {
        if (((items[i].surface_len == e->surface_len) &&
             (memcmp(items[i].surface, e->surface, e->surface_len) == 0))) {
            if ((rank < items[i].rank)) {
                items[i].rank = rank;
                items[i].cost = cost;
                items[i].extension = extension;
            }
            return true;
        }
    }
    if ((reading_len >= sizeof items[0].reading))
        return false;
    jp_predict_item_t *it;
    if (((*n) < max)) {
        it = (&items[((*n)++)]);
    } else {
        int worst = 0;
        for (int i = 1; (i < max); (i++))
            if ((items[i].rank > items[worst].rank))
                worst = i;
        if ((rank >= items[worst].rank))
            return false;
        it = (&items[worst]);
    }
    it->rank = rank;
    it->cost = cost;
    it->extension = extension;
    memcpy(it->surface, e->surface, e->surface_len);
    it->surface[e->surface_len] = '\0';
    it->surface_len = e->surface_len;
    memcpy(it->reading, reading, reading_len);
    it->reading[reading_len] = '\0';
    it->reading_len = reading_len;
    it->class_id = e->class_id;
    it->flags = e->flags;
    return true;
}

static void jp_predict_sort(jp_predict_item_t *items, int n) {
    for (int i = 1; (i < n); (i++)) {
        jp_predict_item_t v = items[i];
        int j = ((i - 1));
        while (((j >= 0) && (items[j].rank > v.rank))) {
            items[(j + 1)] = items[j];
            j--;
        }
        items[(j + 1)] = v;
    }
}

static int jinenjyo_predict(sgime_t *ime) {
    if ((((!ime) || (!ime->dict)) || (!ime->predict_enabled)))
        return 0;
    if (((ime->kana_len < JP_PREDICT_MIN_KANA) || ime->roma_len))
        return 0;
    for (uint32_t i = 0; (i < ime->kana_len); (i++))
        if ((ime->kana[i] == 0))
            return 0;

    if (ime->predicting) {
        sgime_clear_candidates(ime);
        ime->converting = false;
        ime->predicting = false;
    }

    uint32_t idx = 0;
    if ((!sgime_dict_prefix_begin(ime->dict, ime->kana, ime->kana_len, (&idx))))
        return 0;

    int max = (int)ime->max_candidates;
    if ((max > JP_PREDICT_MAX))
        max = JP_PREDICT_MAX;
    if ((max <= 0))
        max = JP_PREDICT_MAX;
    // 予測の作業場は PSRAM に取る（8 件で約 3.7KB。アプリの 4KB スタックに置かない。2026-11-03）
    if ((!ime->alloc.alloc))
        return SGIME_ERR_MEMORY;
    jp_predict_item_t *items = (jp_predict_item_t *)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)max * sizeof *items));
    if ((!items)) {
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }
    int n = 0;
    uint32_t scanned = 0;
    sgime_reading_t r;
    while (sgime_dict_prefix_next(ime->dict, ime->kana, ime->kana_len, (&idx),
                                  (&r))) {
        char reading[192];
        uint32_t rlen =
            sgime_kana_to_utf8(r.text, r.len, reading, sizeof reading);
        if ((!rlen))
            continue;
        for (uint32_t k = 0; (k < r.count); (k++)) {
            sgime_entry_t e;
            if ((!sgime_dict_entry_at(ime->dict, (r.start + k), (&e))))
                continue;
            // The typed reading itself is already visible; do not offer it
            // as a prediction.
            if (((e.surface_len == rlen) &&
                 (memcmp(e.surface, reading, rlen) == 0)))
                continue;
            uint64_t wh =
                sgime_word_hash(reading, rlen, e.surface, e.surface_len);
            int cost = ((e.cost + sgime_learn_bonus(ime, e.flags, reading, rlen,
                                                   e.surface, e.surface_len,
                                                   wh)));
            if ((cost > 32000))
                cost = 32000;
            if ((cost < -32000))
                cost = -32000;
            jp_predict_add(items, (&n), max, (&e), reading, rlen, cost,
                           (r.len - ime->kana_len));
            if (((++scanned) >= JP_PREDICT_SCAN_MAX))
                break;
        }
        if ((scanned >= JP_PREDICT_SCAN_MAX))
            break;
    }
    if ((!n)) {
        ime->alloc.free(ime->alloc.ctx, items);
        return 0;
    }
    jp_predict_sort(items, n);

    sgime_cand_t **arr = (sgime_cand_t **)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)n * sizeof *arr));
    if ((!arr)) {
        ime->alloc.free(ime->alloc.ctx, items);
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }
    int made = 0;
    for (; (made < n); (made++)) {
        sgime_cand_t *c = sgime_cand_new(ime, 1);
        if ((!c))
            break;
        if ((!sgime_cand_add_word(ime, c, items[made].surface,
                                  items[made].surface_len, items[made].reading,
                                  items[made].reading_len, 0, ime->comp_len,
                                  items[made].class_id, items[made].flags,
                                  (int16_t)items[made].cost))) {
            sgime_cand_free(ime, c);
            break;
        }
        sgime_cand_finish(ime, c);
        c->cost = items[made].cost;
        arr[made] = c;
    }
    if ((made != n)) {
        for (int i = 0; (i < made); (i++))
            sgime_cand_free(ime, arr[i]);
        ime->alloc.free(ime->alloc.ctx, arr);
        ime->alloc.free(ime->alloc.ctx, items);
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }
    ime->cands = arr;
    ime->n_cands = (uint16_t)n;
    ime->cap_cands = (uint16_t)n;
    ime->selected = -1;
    ime->selected_bunsetsu = -1;
    ime->converting = true;
    ime->predicting = true;
    ime->alloc.free(ime->alloc.ctx, items);
    return n;
}

bool sgime_is_predicting(const sgime_t *ime) {
    return ((ime && ime->predicting));
}

bool sgime_prediction_enabled(const sgime_t *ime) {
    return ((ime && ime->predict_enabled));
}

void sgime_set_prediction(sgime_t *ime, bool on) {
    if ((!ime))
        return;
    ime->predict_enabled = on;
    if ((!on)) {
        if (ime->predicting) {
            sgime_clear_candidates(ime);
            ime->converting = false;
            ime->predicting = false;
        }
        return;
    }
    if (((!ime->converting) && ime->comp_len))
        jinenjyo_predict(ime);
}

sgime_event_t jinenjyo_key(sgime_t *ime, uint32_t key) {
    if ((!ime))
        return SGIME_EVENT_ERROR;
    ime->last_error = SGIME_OK;

    // 予測候補が出ているときのキー。Space は通常の変換、Tab/↑↓ は
    // 予測候補の選択、Enter は選択中の候補（未選択なら入力中の読み）を確定。
    if (ime->predicting) {
        switch (key) {
        case SGIME_KEY_ESC:
        case SGIME_KEY_CANCEL:
            sgime_clear_candidates(ime);
            ime->converting = false;
            ime->predicting = false;
            return SGIME_EVENT_CANCELLED;
        case SGIME_KEY_SPACE:
            // 予測を捨てて、通常の文節変換へ。
            sgime_clear_candidates(ime);
            ime->converting = false;
            ime->predicting = false;
            break;
        case SGIME_KEY_NEXT:
        case SGIME_KEY_TAB:
            if ((!ime->n_cands))
                return SGIME_EVENT_NONE;
            ime->selected = (((ime->selected < 0)
                                  ? 0
                                  : ((ime->selected + 1) % (int)ime->n_cands)));
            return SGIME_EVENT_CONVERTED;
        case SGIME_KEY_PREV:
            if ((!ime->n_cands))
                return SGIME_EVENT_NONE;
            ime->selected = (((ime->selected <= 0) ? ((int)ime->n_cands - 1)
                                                   : (ime->selected - 1)));
            return SGIME_EVENT_CONVERTED;
        case SGIME_KEY_ENTER:
        case SGIME_KEY_COMMIT:
            if (((ime->selected >= 0) && (ime->selected < ime->n_cands))) {
                int r = jinenjyo_commit_current(ime);
                if ((r == SGIME_OK))
                    return SGIME_EVENT_COMMITTED;
                ime->last_error = r;
                return SGIME_EVENT_ERROR;
            }
            jinenjyo_reset(ime);
            return SGIME_EVENT_COMMITTED;
        default:
            // 文字入力・Backspace は予測を消してから通常の処理へ。
            sgime_clear_candidates(ime);
            ime->converting = false;
            ime->predicting = false;
            break;
        }
    }

    if (((key == SGIME_KEY_ESC) || (key == SGIME_KEY_CANCEL))) {
        if (ime->converting)
            return cancel_conversion(ime);
        jinenjyo_reset(ime);
        return SGIME_EVENT_CANCELLED;
    }
    if ((key == SGIME_KEY_BACKSPACE)) {
        if (ime->converting)
            cancel_conversion(ime);
        if (ime->roma_len) {
            ime->roma_len--;
            ime->roma[ime->roma_len] = '\0';
        } else {
            sgime_comp_backspace(ime);
        }
        jinenjyo_predict(ime);
        return SGIME_EVENT_UPDATED;
    }
    if ((((key == SGIME_KEY_SPACE) || (key == SGIME_KEY_NEXT)) ||
         (key == SGIME_KEY_TAB))) {
        if ((!ime->converting)) {
            if ((sgime_romaji_flush(ime) != 0))
                return SGIME_EVENT_ERROR;
            if ((!ime->comp_len))
                return SGIME_EVENT_NONE;
            int n = jinenjyo_convert(ime);
            return (((n > 0) ? SGIME_EVENT_CONVERTED : SGIME_EVENT_ERROR));
        }
        if (ime->n_cands) {
            ime->selected = (((ime->selected + 1) % ime->n_cands));
            return SGIME_EVENT_CONVERTED;
        }
        return SGIME_EVENT_NONE;
    }
    if ((key == SGIME_KEY_PREV)) {
        if ((!ime->converting)) {
            int n = jinenjyo_convert(ime);
            if ((n <= 0))
                return SGIME_EVENT_ERROR;
            ime->selected = ((n - 1));
        } else {
            ime->selected =
                ((((ime->selected + ime->n_cands) - 1) % ime->n_cands));
        }
        return SGIME_EVENT_CONVERTED;
    }
    if (((key == SGIME_KEY_ENTER) || (key == SGIME_KEY_COMMIT))) {
        if (ime->converting) {
            int r = jinenjyo_commit_current(ime);
            if ((r == SGIME_OK))
                return SGIME_EVENT_COMMITTED;
            ime->last_error = r;
            return SGIME_EVENT_ERROR;
        }
        if (ime->comp_len) {
            jinenjyo_reset(ime);
            return SGIME_EVENT_COMMITTED;
        }
        return SGIME_EVENT_NONE;
    }
    if (ime->converting)
        cancel_conversion(ime);
    if (((key >= 0x20) && (key < 0x7F))) {
        if ((sgime_romaji_feed(ime, key) != 0)) {
            ime->last_error = SGIME_ERR_MEMORY;
            return SGIME_EVENT_ERROR;
        }
        jinenjyo_predict(ime);
        return SGIME_EVENT_UPDATED;
    }
    if ((key >= 0x80)) {
        if ((sgime_romaji_flush(ime) != 0))
            return SGIME_EVENT_ERROR;
        if ((!sgime_comp_append_cp(ime, key, false))) {
            ime->last_error = SGIME_ERR_MEMORY;
            return SGIME_EVENT_ERROR;
        }
        jinenjyo_predict(ime);
        return SGIME_EVENT_UPDATED;
    }
    return SGIME_EVENT_NONE;
}

// ---- 変換 ----

// ---- 入力中の区切り（2026-11-15、sgnano のユーザー指示）----
// 打っている間に文節に区切っておく。かなが変わったら、前の区切りのうち変わっていない頭の部分を残し、
// 後ろの PV_TAIL 文節ぶんだけを探し直す（文が長くなっても 1 回の探索は短い）。Space の変換はこの区切りをそのまま使う。
#define PV_TAIL 3
static void pv_clear(sgime_t *ime) {
    if (ime->pv) {
        sgime_cand_free(ime, ime->pv);
        ime->pv = NULL;
    }
    ime->pv_len = 0;
}
static bool pv_valid(const sgime_t *ime) {
    return ((((ime->pv && (ime->pv_len == ime->kana_len)) &&
              (ime->kana_len <= SGIME_MAX_INPUT)) &&
             (memcmp(ime->pv_kana, ime->kana, ime->kana_len) == 0)));
}
void sgime_set_preview(sgime_t *ime, bool on) {
    if ((!ime))
        return;
    ime->preview_enabled = on;
    if ((!on))
        pv_clear(ime);
}
int sgime_preview_update(sgime_t *ime) {
    if ((((((!ime) || (!ime->preview_enabled)) || (!ime->dict)) ||
          (ime->converting && (!ime->predicting))) ||
         (!sgime_lang_is_ja(ime))))
        return 0; // 予測を出している間も区切る
    const uint32_t len = ime->kana_len;
    if (((!len) || (len > SGIME_MAX_INPUT))) {
        pv_clear(ime);
        return 0;
    }
    if (pv_valid(ime))
        return ime->pv->n_bunsetsu;
    uint32_t same = 0; // 前の区切りと今のかなの、同じ頭
    if (ime->pv) {
        const uint32_t m = (((ime->pv_len < len) ? ime->pv_len : len));
        while (((same < m) && (ime->pv_kana[same] == ime->kana[same])))
            same++;
    }
    uint32_t tail = 0; // 探し直す頭
    uint16_t keep_words = 0;
    uint8_t left = SGIME_BOS_CLASS;
    if ((ime->pv && same)) {
        int inside = 0; // 同じ頭の中で終わる文節の数
        while (((inside < ime->pv->n_bunsetsu) &&
                (ime->pv->bunsetsu[inside].end <= same)))
            inside++;
        const int keep_b = ((inside - PV_TAIL));
        if ((keep_b > 0)) {
            const sgime_bunsetsu_t *kb = (&ime->pv->bunsetsu[(keep_b - 1)]);
            tail = kb->end;
            keep_words = (uint16_t)(kb->first_word + kb->n_words);
            left = ime->pv->words[(keep_words - 1)].class_id;
        }
    }
    sgime_cand_t **arr = NULL;
    uint16_t n = 0;
    int r = sgime_convert_range(ime, tail, (len - tail), left, SGIME_EOS_CLASS,
                                (&arr), (&n), 1);
    if (((r != SGIME_OK) || (!n))) {
        pv_clear(ime);
        return (((r < 0) ? r : 0));
    }
    const sgime_cand_t *t = arr[0];
    sgime_cand_t *nc = sgime_cand_new(ime, (uint32_t)(keep_words + t->n_words));
    bool ok = ((nc != NULL));
    for (uint16_t i = 0; (ok && (i < keep_words)); (i++)) {
        const sgime_word_t *w = (&ime->pv->words[i]);
        ok = sgime_cand_add_word(
            ime, nc, (ime->pv->surface + w->surface_off), w->surface_len,
            (ime->pv->reading + w->reading_off), w->reading_len, w->start,
            w->end, w->class_id, w->flags, w->cost);
    }
    for (uint16_t i = 0; (ok && (i < t->n_words)); (i++)) {
        const sgime_word_t *w = (&t->words[i]);
        ok = sgime_cand_add_word(ime, nc, (t->surface + w->surface_off),
                                 w->surface_len, (t->reading + w->reading_off),
                                 w->reading_len, w->start, w->end, w->class_id,
                                 w->flags, w->cost);
    }
    for (uint16_t i = 0; (i < n); (i++))
        sgime_cand_free(ime, arr[i]);
    ime->alloc.free(ime->alloc.ctx, arr);
    pv_clear(ime);
    if ((!ok)) {
        if (nc)
            sgime_cand_free(ime, nc);
        return SGIME_ERR_MEMORY;
    }
    sgime_cand_finish(ime, nc);
    ime->pv = nc;
    ime->pv_len = len;
    memcpy(ime->pv_kana, ime->kana, len);
    return nc->n_bunsetsu;
}
int sgime_preview_count(const sgime_t *ime) {
    return (((ime && pv_valid(ime)) ? ime->pv->n_bunsetsu : 0));
}
// 文節 i の終わり（組成 comp の頭からのバイト数）。無ければ -1
int sgime_preview_end(const sgime_t *ime, int i) {
    if (((((!ime) || (!pv_valid(ime))) || (i < 0)) ||
         (i >= ime->pv->n_bunsetsu)))
        return -1;
    return (int)ime->kana_off[ime->pv->bunsetsu[i].end];
}

int jinenjyo_convert(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    ime->predicting = false;
    if ((sgime_romaji_flush(ime) != 0))
        return SGIME_ERR_MEMORY;
    if ((!ime->comp_len))
        return 0;
    if ((!ime->dict)) {
        // 辞書が無いときは、ひらがな/カタカナのまま 1 候補にする。
        sgime_clear_candidates(ime);
        sgime_clear_bunsetsu_candidates(ime);
        sgime_cand_t *c = sgime_cand_new(ime, 1);
        if ((!c))
            return SGIME_ERR_MEMORY;
        const char *reading = ((ime->reading_len ? ime->reading : ime->comp));
        uint32_t rlen = ((ime->reading_len ? ime->reading_len : ime->comp_len));
        if ((!sgime_cand_add_word(ime, c, ime->comp, ime->comp_len, reading,
                                  rlen, 0, ime->comp_len, 0, SGIME_FLAG_CONTENT,
                                  0))) {
            sgime_cand_free(ime, c);
            return SGIME_ERR_MEMORY;
        }
        sgime_cand_finish(ime, c);
        sgime_cand_t **arr =
            (sgime_cand_t **)ime->alloc.alloc(ime->alloc.ctx, sizeof *arr);
        if ((!arr)) {
            sgime_cand_free(ime, c);
            return SGIME_ERR_MEMORY;
        }
        arr[0] = c;
        ime->cands = arr;
        ime->n_cands = ((ime->cap_cands = 1));
        ime->selected = 0;
        ime->converting = true;
        return 1;
    }
    if ((ime->kana_len > SGIME_MAX_INPUT)) {
        ime->last_error = SGIME_ERR_ARGUMENT;
        return SGIME_ERR_ARGUMENT;
    }
    if ((ime->kana_len == 0)) {
        // ASCII だけの組成は、そのまま 1 候補にする。
        sgime_cand_t *c = sgime_cand_new(ime, 1);
        if ((!c))
            return SGIME_ERR_MEMORY;
        if ((!sgime_cand_add_word(ime, c, ime->comp, ime->comp_len,
                                  ime->reading, ime->reading_len, 0, 0,
                                  ime->dict->unknown_class, SGIME_FLAG_CONTENT,
                                  0))) {
            sgime_cand_free(ime, c);
            return SGIME_ERR_MEMORY;
        }
        sgime_cand_finish(ime, c);
        sgime_cand_t **arr =
            (sgime_cand_t **)ime->alloc.alloc(ime->alloc.ctx, sizeof *arr);
        if ((!arr)) {
            sgime_cand_free(ime, c);
            return SGIME_ERR_MEMORY;
        }
        arr[0] = c;
        ime->cands = arr;
        ime->n_cands = ((ime->cap_cands = 1));
        ime->selected = 0;
        ime->converting = true;
        return 1;
    }
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);
    if (((ime->preview_enabled &&
          (pv_valid(ime) || (sgime_preview_update(ime) > 0))) &&
         pv_valid(ime))) { // 入力中の区切りをそのまま使う
        sgime_cand_t **one =
            (sgime_cand_t **)ime->alloc.alloc(ime->alloc.ctx, sizeof *one);
        if (one) {
            one[0] = ime->pv;
            ime->pv = NULL;
            ime->pv_len = 0;
            ime->cands = one;
            ime->n_cands = ((ime->cap_cands = 1));
            ime->selected = 0;
            ime->selected_bunsetsu = -1;
            ime->converting = true;
            return 1;
        }
    }
    sgime_cand_t **arr = NULL;
    uint16_t n = 0;
    int r = sgime_convert_range(ime, 0, ime->kana_len, SGIME_BOS_CLASS,
                                SGIME_EOS_CLASS, (&arr), (&n),
                                (uint16_t)ime->max_candidates);
    if ((r != SGIME_OK)) {
        ime->last_error = r;
        return r;
    }
    ime->cands = arr;
    ime->n_cands = n;
    ime->cap_cands = n;
    ime->selected = 0;
    ime->selected_bunsetsu = -1;
    ime->converting = true;
    return n;
}

int sgime_candidate_count(const sgime_t *ime) {
    return ((ime ? (int)ime->n_cands : 0));
}

const char *sgime_candidate(const sgime_t *ime, int index) {
    if ((((!ime) || (index < 0)) || (index >= ime->n_cands)))
        return NULL;
    return ime->cands[index]->surface;
}

const char *sgime_candidate_reading(const sgime_t *ime, int index) {
    if ((((!ime) || (index < 0)) || (index >= ime->n_cands)))
        return NULL;
    return ime->cands[index]->reading;
}

int sgime_candidate_cost(const sgime_t *ime, int index) {
    if ((((!ime) || (index < 0)) || (index >= ime->n_cands)))
        return 0;
    return ime->cands[index]->cost;
}

int sgime_selected_candidate(const sgime_t *ime) {
    return ((ime ? ime->selected : -1));
}

int sgime_select_candidate(sgime_t *ime, int index) {
    if ((((!ime) || (index < 0)) || (index >= ime->n_cands)))
        return SGIME_ERR_ARGUMENT;
    ime->selected = index;
    return SGIME_OK;
}

int sgime_bunsetsu_count(const sgime_t *ime, int candidate_index) {
    if ((((!ime) || (candidate_index < 0)) ||
         (candidate_index >= ime->n_cands)))
        return 0;
    return ime->cands[candidate_index]->n_bunsetsu;
}

int sgime_bunsetsu_span(const sgime_t *ime, int candidate_index, int bunsetsu,
                        uint32_t *start, uint32_t *length) {
    if ((((!ime) || (candidate_index < 0)) ||
         (candidate_index >= ime->n_cands)))
        return SGIME_ERR_ARGUMENT;
    sgime_cand_t *c = ime->cands[candidate_index];
    if (((bunsetsu < 0) || (bunsetsu >= c->n_bunsetsu)))
        return SGIME_ERR_ARGUMENT;
    if (start)
        *start = c->bunsetsu[bunsetsu].start;
    if (length)
        *length = ((c->bunsetsu[bunsetsu].end - c->bunsetsu[bunsetsu].start));
    return SGIME_OK;
}

const char *sgime_bunsetsu_text(const sgime_t *ime, int candidate_index,
                                int bunsetsu) {
    if ((((!ime) || (candidate_index < 0)) ||
         (candidate_index >= ime->n_cands)))
        return NULL;
    sgime_cand_t *c = ime->cands[candidate_index];
    if (((bunsetsu < 0) || (bunsetsu >= c->n_bunsetsu)))
        return NULL;
    sgime_bunsetsu_t *b = (&c->bunsetsu[bunsetsu]);
    sgime_buf_t *buf = (&((sgime_t *)ime)->bunsetsu_text);
    buf->len = 0;
    for (uint16_t i = 0; (i < b->n_words); (i++)) {
        const sgime_word_t *w = (&c->words[(b->first_word + i)]);
        if ((!sgime_buf_append((sgime_t *)ime, buf,
                               (c->surface + w->surface_off), w->surface_len)))
            return NULL;
    }
    if ((!sgime_buf_terminate((sgime_t *)ime, buf)))
        return NULL;
    return buf->p;
}

static uint8_t context_before(const sgime_cand_t *c, uint32_t start,
                              uint8_t fallback) {
    for (uint16_t i = 0; (i < c->n_words); (i++))
        if ((c->words[i].end == start))
            return c->words[i].class_id;
    return fallback;
}

static uint8_t context_after(const sgime_cand_t *c, uint32_t end,
                             uint8_t fallback) {
    for (uint16_t i = 0; (i < c->n_words); (i++))
        if ((c->words[i].start == end))
            return c->words[i].class_id;
    return fallback;
}

// start..end を含む文節の番号。見つからなければ -1。
static int cand_find_bunsetsu(const sgime_cand_t *c, uint32_t start,
                              uint32_t end) {
    for (uint16_t i = 0; (i < c->n_bunsetsu); (i++)) {
        const sgime_bunsetsu_t *b = (&c->bunsetsu[i]);
        if (((b->start == start) && (b->end == end)))
            return i;
    }
    for (uint16_t i = 0; (i < c->n_bunsetsu); (i++)) {
        const sgime_bunsetsu_t *b = (&c->bunsetsu[i]);
        if (((b->start <= start) && (b->end >= end)))
            return i;
    }
    return -1;
}

// start..end にかかる文節を 1 つにまとめる。文節の区切りを広げたとき、
// 再変換の結果が内部で分割されても、選択中の文節が動かないようにする。
static void cand_merge_bunsetsu(sgime_cand_t *c, uint32_t start, uint32_t end) {
    int first = -1, last = -1;
    for (uint16_t i = 0; (i < c->n_bunsetsu); (i++)) {
        const sgime_bunsetsu_t *b = (&c->bunsetsu[i]);
        if (((b->end <= start) || (b->start >= end)))
            continue;
        if ((first < 0))
            first = i;
        last = i;
    }
    if (((first < 0) || (last <= first)))
        return;

    sgime_bunsetsu_t *fb = (&c->bunsetsu[first]);
    const sgime_bunsetsu_t *lb = (&c->bunsetsu[last]);
    fb->end = lb->end;
    fb->n_words = (uint16_t)((lb->first_word + lb->n_words) - fb->first_word);

    uint16_t out = (uint16_t)(first + 1);
    for (uint16_t i = (uint16_t)(last + 1); (i < c->n_bunsetsu); (i++))
        c->bunsetsu[(out++)] = c->bunsetsu[i];
    c->n_bunsetsu = out;
}

// start..end をちょうど 1 つの文節にする（2026-11-15、sgnano の候補の窓の Shift+← / →）。まとめたあと、その文節が範囲より
// はみ出していれば（候補を当てたあとの自動の区切りが「名詞 + の」を 1 つにした、など）、語の境目で前後の文節に切り分ける。
// 縮めた区切りが、候補を選ぶと元に戻っていた。語の途中で切れない・入りきらないときは何もしない
static void cand_isolate_bunsetsu(sgime_cand_t *c, uint32_t start,
                                  uint32_t end) {
    cand_merge_bunsetsu(c, start, end);
    int i = cand_find_bunsetsu(c, start, end);
    if ((i < 0))
        return;
    const sgime_bunsetsu_t b = c->bunsetsu[i];
    if (((b.start == start) && (b.end == end)))
        return;
    const uint16_t f = b.first_word, e = (uint16_t)(b.first_word + b.n_words);
    uint16_t k0 = f;
    while (((k0 < e) && (c->words[k0].start < start)))
        k0++;
    uint16_t k1 = k0;
    while (((k1 < e) && (c->words[k1].start < end)))
        k1++;
    if (((((k0 >= e) || (c->words[k0].start != start)) || (k1 == k0)) ||
         (c->words[(k1 - 1)].end != end)))
        return;
    const int extra = (((k0 > f) + (k1 < e)));
    if (((c->n_bunsetsu + extra) > c->cap_bunsetsu))
        return;
    for (int j = (c->n_bunsetsu - 1); (j > i); (j--))
        c->bunsetsu[(j + extra)] = c->bunsetsu[j];
    c->n_bunsetsu = (uint16_t)(c->n_bunsetsu + extra);
    int o = i;
    if ((k0 > f)) {
        c->bunsetsu[o].start = b.start;
        c->bunsetsu[o].end = c->words[(k0 - 1)].end;
        c->bunsetsu[o].first_word = f;
        c->bunsetsu[o].n_words = (uint16_t)(k0 - f);
        o++;
    }
    c->bunsetsu[o].start = start;
    c->bunsetsu[o].end = end;
    c->bunsetsu[o].first_word = k0;
    c->bunsetsu[o].n_words = (uint16_t)(k1 - k0);
    o++;
    if ((k1 < e)) {
        c->bunsetsu[o].start = c->words[k1].start;
        c->bunsetsu[o].end = b.end;
        c->bunsetsu[o].first_word = k1;
        c->bunsetsu[o].n_words = (uint16_t)(e - k1);
    }
}

// 文節の候補の後ろに、読みがその文節とぴったり同じ辞書の語・ユーザー辞書の語を足す（2026-11-15、sgnano の候補の窓）。
// 候補は「いちばんの道を探す -> 使った語を少し不利にしてまた探す」を繰り返して作るので、「き」+「しゃ」のような細切れの
// 組み合わせが候補を埋め、1 語の「貴社」が出てこなかった。足すのはまだ無い表記だけ、点数（学習込み）の安い順に、全部で 64 個まで
#define EXACT_MAX 48
typedef struct {
    const char *s;
    uint32_t slen;
    int cost;
    uint8_t cls, flags;
} exact_t;

// 集める表に入れる。いっぱいなら点数のいちばん悪い語と入れ替える（新しい語の
// ほうが良いとき。tie_new なら同じ点数でも入れ替える: ユーザー語は登録の順に
// 来るので、同じ点数なら新しく登録した語を残す）。【2026-12-13】以前は
// いっぱいになったら後ろを捨てていたので、同じ読みのユーザー語がおよそ 30 を
// 超えると、登録の新しい語が候補の窓に出なかった（文全体の候補には出る）
static void exact_put(exact_t *add, unsigned *na, const exact_t *e,
                      bool tie_new) {
    if (((*na) < EXACT_MAX)) {
        add[((*na)++)] = (*e);
        return;
    }
    unsigned w = 0;
    for (unsigned i = 1; (i < EXACT_MAX); (i++))
        if ((add[i].cost > add[w].cost))
            w = i;
    if (((e->cost < add[w].cost) || (tie_new && (e->cost == add[w].cost))))
        add[w] = (*e);
}

static uint16_t add_exact_words(sgime_t *ime, sgime_cand_t ***arrp, uint16_t n,
                                uint32_t start, uint32_t length) {
    if (((!ime->dict) || (!length)))
        return n;
    exact_t add[EXACT_MAX], x;
    unsigned na = 0;
    const char *reading = ((ime->reading + ime->read_off[start]));
    const uint32_t rlen =
        ((ime->read_off[(start + length)] - ime->read_off[start]));
    uint32_t st = 0, cnt = 0;
    if (sgime_dict_find(ime->dict, (ime->kana + start), length, (&st),
                        (&cnt))) {
        for (uint32_t i = 0; (i < cnt); (i++)) {
            sgime_entry_t e;
            if ((!sgime_dict_entry_at(ime->dict, (st + i), (&e))))
                continue;
            x.s = e.surface;
            x.slen = e.surface_len;
            x.cls = e.class_id;
            x.flags = e.flags;
            x.cost = ((e.cost + sgime_learn_bonus(
                                    ime, e.flags, reading, rlen, e.surface,
                                    e.surface_len,
                                    sgime_word_hash(reading, rlen, e.surface,
                                                    e.surface_len))));
            exact_put(add, (&na), (&x), false);
        }
    }
    uint32_t it = 0;
    const sgime_user_entry_t *u;
    while ((u = sgime_user_next(ime, (ime->kana + start), length, (&it)))) {
        if ((u->kana_len != length)) // 前方一致の短い語は要らない
            continue;
        x.s = u->surface;
        x.slen = (uint32_t)strlen(u->surface);
        x.cls = u->class_id;
        x.flags = SGIME_FLAG_CONTENT;
        x.cost = ((u->cost +
                   sgime_learn_word_bonus_hash(
                       ime, sgime_word_hash(reading, rlen, x.s, x.slen))));
        exact_put(add, (&na), (&x), true);
    }
    for (unsigned i = 1; (i < na); (i++)) // 点数の安い順（挿入ソート、数十個）
        for (unsigned j = i; ((j > 0) && (add[j].cost < add[(j - 1)].cost));
             (j--)) {
            exact_t t = add[j];
            add[j] = add[(j - 1)];
            add[(j - 1)] = t;
        }
    sgime_cand_t **arr = (*arrp);
    uint16_t room = n;
    for (unsigned i = 0; (i < na); (i++)) {
        if ((n >= 64))
            break;
        bool dup = false;
        for (uint16_t k = 0; ((k < n) && (!dup)); (k++))
            dup = (((arr[k]->surface_len == add[i].slen) &&
                    (memcmp(arr[k]->surface, add[i].s, add[i].slen) == 0)));
        if (dup)
            continue;
        if ((n >= room)) { // 並びを広げる
            const uint16_t nr = (uint16_t)(room + 16u);
            sgime_cand_t **na2 = (sgime_cand_t **)ime->alloc.alloc(
                ime->alloc.ctx, ((size_t)nr * sizeof *na2));
            if ((!na2))
                break;
            if (n)
                memcpy(na2, arr, ((size_t)n * sizeof *na2));
            if (arr)
                ime->alloc.free(ime->alloc.ctx, arr);
            arr = na2;
            room = nr;
        }
        sgime_cand_t *c = sgime_cand_new(ime, 1);
        if ((!c))
            break;
        if ((!sgime_cand_add_word(
                ime, c, add[i].s, add[i].slen, reading, rlen, start,
                (start + length), add[i].cls, add[i].flags,
                (int16_t)((add[i].cost < -32000)
                              ? -32000
                              : ((add[i].cost > 32000) ? 32000
                                                       : add[i].cost))))) {
            sgime_cand_free(ime, c);
            break;
        }
        c->cost = add[i].cost;
        sgime_cand_finish(ime, c);
        arr[(n++)] = c;
    }
    *arrp = arr;
    return n;
}

int sgime_convert_bunsetsu(sgime_t *ime, int candidate_index, int bunsetsu) {
    if ((((!ime) || (candidate_index < 0)) ||
         (candidate_index >= ime->n_cands)))
        return SGIME_ERR_ARGUMENT;
    if ((!ime->dict))
        return SGIME_ERR_UNSUPPORTED;
    sgime_cand_t *c = ime->cands[candidate_index];
    if (((bunsetsu < 0) || (bunsetsu >= c->n_bunsetsu)))
        return SGIME_ERR_ARGUMENT;
    const sgime_bunsetsu_t *b = (&c->bunsetsu[bunsetsu]);
    uint8_t left = context_before(c, b->start, SGIME_BOS_CLASS);
    uint8_t right = context_after(c, b->end, SGIME_EOS_CLASS);
    sgime_clear_bunsetsu_candidates(ime);
    sgime_cand_t **arr = NULL;
    uint16_t n = 0;
    int r = sgime_convert_range(ime, b->start, (b->end - b->start), left, right,
                                (&arr), (&n), (uint16_t)ime->max_bunsetsu);
    if ((r != SGIME_OK)) {
        ime->last_error = r;
        return r;
    }
    n = add_exact_words(ime, (&arr), n, b->start, (b->end - b->start));
    ime->bcands = arr;
    ime->n_bcands = n;
    ime->cap_bcands = n;
    ime->bunsetsu_target = bunsetsu;
    ime->bunsetsu_candidate = 0;
    return n;
}

int sgime_bunsetsu_candidate_count(const sgime_t *ime) {
    return ((ime ? (int)ime->n_bcands : 0));
}

const char *sgime_bunsetsu_candidate(const sgime_t *ime, int index) {
    if ((((!ime) || (index < 0)) || (index >= ime->n_bcands)))
        return NULL;
    return ime->bcands[index]->surface;
}

int sgime_bunsetsu_select(sgime_t *ime, int index) {
    if ((((!ime) || (index < 0)) || (index >= ime->n_bcands)))
        return SGIME_ERR_ARGUMENT;
    if (((ime->selected < 0) || (ime->selected >= ime->n_cands)))
        return SGIME_ERR_STATE;
    int tgt = ime->bunsetsu_target;
    sgime_cand_t *old = ime->cands[ime->selected];
    if (((tgt < 0) || (tgt >= old->n_bunsetsu)))
        return SGIME_ERR_STATE;
    const sgime_bunsetsu_t *b = (&old->bunsetsu[tgt]);
    const uint32_t span_start = b->start;
    const uint32_t span_end = b->end;
    sgime_cand_t *rep = ime->bcands[index];
    int n_words = (((old->n_words - b->n_words) + rep->n_words));
    sgime_cand_t *nu = sgime_cand_new(ime, (uint32_t)n_words);
    if ((!nu))
        return SGIME_ERR_MEMORY;
    for (uint16_t i = 0; (i < b->first_word); (i++)) {
        const sgime_word_t *w = (&old->words[i]);
        if ((!sgime_cand_add_word(
                ime, nu, (old->surface + w->surface_off), w->surface_len,
                (old->reading + w->reading_off), w->reading_len, w->start,
                w->end, w->class_id, w->flags, w->cost))) {
            sgime_cand_free(ime, nu);
            return SGIME_ERR_MEMORY;
        }
    }
    for (uint16_t i = 0; (i < rep->n_words); (i++)) {
        const sgime_word_t *w = (&rep->words[i]);
        if ((!sgime_cand_add_word(
                ime, nu, (rep->surface + w->surface_off), w->surface_len,
                (rep->reading + w->reading_off), w->reading_len, w->start,
                w->end, w->class_id, w->flags, w->cost))) {
            sgime_cand_free(ime, nu);
            return SGIME_ERR_MEMORY;
        }
    }
    uint16_t after = (uint16_t)(b->first_word + b->n_words);
    for (uint16_t i = after; (i < old->n_words); (i++)) {
        const sgime_word_t *w = (&old->words[i]);
        if ((!sgime_cand_add_word(
                ime, nu, (old->surface + w->surface_off), w->surface_len,
                (old->reading + w->reading_off), w->reading_len, w->start,
                w->end, w->class_id, w->flags, w->cost))) {
            sgime_cand_free(ime, nu);
            return SGIME_ERR_MEMORY;
        }
    }
    nu->cost = old->cost;
    sgime_cand_finish(ime, nu);
    cand_isolate_bunsetsu(
        nu, span_start,
        span_end); // 選んだ範囲をちょうど 1 つの文節に（2026-11-15）
    sgime_cand_free(ime, old);
    ime->cands[ime->selected] = nu;
    int nb = cand_find_bunsetsu(nu, span_start, span_end);
    if ((nb < 0))
        nb = 0;
    ime->selected_bunsetsu = nb;
    ime->bunsetsu_target = nb;
    ime->bunsetsu_candidate = index;
    return SGIME_OK;
}

int sgime_bunsetsu_selected(const sgime_t *ime) {
    return ((ime ? ime->selected_bunsetsu : -1));
}

int sgime_bunsetsu_select_index(sgime_t *ime, int bunsetsu) {
    if ((((!ime) || (ime->selected < 0)) || (ime->selected >= ime->n_cands)))
        return SGIME_ERR_STATE;
    const sgime_cand_t *c = ime->cands[ime->selected];
    if (((bunsetsu < -1) || (bunsetsu >= c->n_bunsetsu)))
        return SGIME_ERR_ARGUMENT;
    ime->selected_bunsetsu = bunsetsu;
    sgime_clear_bunsetsu_candidates(ime);
    ime->bunsetsu_target = -1;
    ime->bunsetsu_candidate = -1;
    return SGIME_OK;
}

int sgime_bunsetsu_next(sgime_t *ime) {
    if ((((!ime) || (ime->selected < 0)) || (ime->selected >= ime->n_cands)))
        return SGIME_ERR_STATE;
    int nb = ime->cands[ime->selected]->n_bunsetsu;
    if ((nb == 0))
        return SGIME_ERR_STATE;
    int b = ime->selected_bunsetsu;
    if ((b < 0))
        b = 0;
    else if (((b + 1) < nb))
        b++;
    return (((sgime_bunsetsu_select_index(ime, b) == SGIME_OK)
                 ? b
                 : SGIME_ERR_STATE));
}

int sgime_bunsetsu_prev(sgime_t *ime) {
    if ((((!ime) || (ime->selected < 0)) || (ime->selected >= ime->n_cands)))
        return SGIME_ERR_STATE;
    int nb = ime->cands[ime->selected]->n_bunsetsu;
    if ((nb == 0))
        return SGIME_ERR_STATE;
    int b = ime->selected_bunsetsu;
    if ((b < 0))
        b = ((nb - 1));
    else if ((b > 0))
        b--;
    return (((sgime_bunsetsu_select_index(ime, b) == SGIME_OK)
                 ? b
                 : SGIME_ERR_STATE));
}

// 選択中の文節の区切りを 1 語単位で動かす（Shift+←→）。
// 右端を右へ広げる / 縮める。文節の表記は変えず、語の所属だけを動かす。
static int bunsetsu_resize_right(sgime_t *ime, int grow) {
    if (((((!ime) || (!ime->converting)) || (ime->selected < 0)) ||
         (ime->selected >= ime->n_cands)))
        return SGIME_ERR_STATE;
    sgime_cand_t *c = ime->cands[ime->selected];
    int b = ime->selected_bunsetsu;
    if (((b < 0) || (b >= c->n_bunsetsu)))
        return SGIME_ERR_STATE;
    sgime_bunsetsu_t *cur = (&c->bunsetsu[b]);

    if (grow) {
        if (((b + 1) >= c->n_bunsetsu))
            return SGIME_ERR_ARGUMENT;
        sgime_bunsetsu_t *next = (&c->bunsetsu[(b + 1)]);
        if ((next->n_words == 0))
            return SGIME_ERR_STATE;
        const sgime_word_t *w = (&c->words[next->first_word]);
        cur->n_words++;
        cur->end = w->end;
        next->first_word++;
        next->n_words--;
        if ((next->n_words == 0)) {
            for (int i = (b + 1); ((i + 1) < c->n_bunsetsu); (i++))
                c->bunsetsu[i] = c->bunsetsu[(i + 1)];
            c->n_bunsetsu--;
        } else {
            next->start = c->words[next->first_word].start;
        }
    } else {
        if ((cur->n_words <= 1))
            return SGIME_ERR_ARGUMENT;
        uint16_t last = (uint16_t)((cur->first_word + cur->n_words) - 1);
        const sgime_word_t *w = (&c->words[last]);
        if (((b + 1) < c->n_bunsetsu)) {
            sgime_bunsetsu_t *next = (&c->bunsetsu[(b + 1)]);
            next->first_word = last;
            next->n_words++;
            next->start = w->start;
        } else {
            if ((c->n_bunsetsu >= c->cap_bunsetsu))
                return SGIME_ERR_MEMORY;
            sgime_bunsetsu_t *next = (&c->bunsetsu[(c->n_bunsetsu++)]);
            next->first_word = last;
            next->n_words = 1;
            next->start = w->start;
            next->end = w->end;
        }
        cur->n_words--;
        const sgime_word_t *last_cur =
            (&c->words[((cur->first_word + cur->n_words) - 1)]);
        cur->end = last_cur->end;
    }

    sgime_clear_bunsetsu_candidates(ime);
    ime->selected_bunsetsu = b;
    return b;
}

// 選択中の文節の左端を 1 語左へ広げる。
static int bunsetsu_extend_left_word(sgime_t *ime) {
    if (((((!ime) || (!ime->converting)) || (ime->selected < 0)) ||
         (ime->selected >= ime->n_cands)))
        return SGIME_ERR_STATE;
    sgime_cand_t *c = ime->cands[ime->selected];
    int b = ime->selected_bunsetsu;
    if (((b < 0) || (b >= c->n_bunsetsu)))
        return SGIME_ERR_STATE;
    if ((b == 0))
        return SGIME_ERR_ARGUMENT;

    sgime_bunsetsu_t *cur = (&c->bunsetsu[b]);
    sgime_bunsetsu_t *prev = (&c->bunsetsu[(b - 1)]);
    if ((prev->n_words == 0))
        return SGIME_ERR_STATE;
    uint16_t last = (uint16_t)((prev->first_word + prev->n_words) - 1);
    const sgime_word_t *w = (&c->words[last]);
    cur->first_word = last;
    cur->n_words++;
    cur->start = w->start;
    prev->n_words--;
    if ((prev->n_words == 0)) {
        for (int i = (b - 1); ((i + 1) < c->n_bunsetsu); (i++))
            c->bunsetsu[i] = c->bunsetsu[(i + 1)];
        c->n_bunsetsu--;
        b--;
    } else {
        prev->end = c->words[((prev->first_word + prev->n_words) - 1)].end;
    }

    sgime_clear_bunsetsu_candidates(ime);
    ime->selected_bunsetsu = b;
    return b;
}

int sgime_bunsetsu_extend_left(sgime_t *ime) {
    return bunsetsu_extend_left_word(ime);
}

int sgime_bunsetsu_extend_right(sgime_t *ime) {
    return bunsetsu_resize_right(ime, 1);
}

// 組成のかな i が小さい「ゃゅょぁぃぅぇぉゎ」か（前の字とひとまとまり）
static bool kana_is_small(const sgime_t *ime, uint32_t i) {
    if ((i >= ime->kana_len))
        return false;
    const uint8_t *p = (((const uint8_t *)ime->comp + ime->kana_off[i]));
    if (((p[0] & 0xF0u) != 0xE0u))
        return false;
    const uint32_t cp =
        (((((uint32_t)(p[0] & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6)) |
          (p[2] & 0x3Fu)));
    switch (cp) {
    case 0x3083:
    case 0x3085:
    case 0x3087:
    case 0x3041:
    case 0x3043:
    case 0x3045:
    case 0x3047:
    case 0x3049:
    case 0x308E: // ゃゅょぁぃぅぇぉゎ
    case 0x30E3:
    case 0x30E5:
    case 0x30E7:
    case 0x30A1:
    case 0x30A3:
    case 0x30A5:
    case 0x30A7:
    case 0x30A9:
    case 0x30EE: // ャュョァィゥェォヮ
        return true;
    default:
        return false;
    }
}

// 選んでいる文節の右端を、かな delta 字ぶん動かす（2026-11-15、sgnano のユーザー指示: 語の単位だと「がき」のような 1 語の
// 文節を縮められなかった）。縮めた字は次の文節の頭へ、伸ばす字は次の文節の頭から取る（最後の文節は縮めると新しい文節ができる）。
// 動いた 2 つの文節をそれぞれ変換し直し（いちばんの道）、区切りはそのとおりに保つ。戻り値は選んでいる文節の番号
// 範囲 [start, end) の語を nu に足す: 元の候補 c の語（first .. last-1）のうち範囲にまるごと入る語はそのまま、
// 区切りで切れた語のかけら（範囲の端）だけを変換して足す（短い範囲を丸ごと変換し直すと、助詞の「で」が動詞の「出」になった）
static bool fill_gap(sgime_t *ime, sgime_cand_t *nu, uint32_t from, uint32_t to,
                     uint8_t right) {
    if ((to <= from))
        return true;
    const uint8_t left = ((nu->n_words ? nu->words[(nu->n_words - 1)].class_id
                                       : SGIME_BOS_CLASS));
    sgime_cand_t **arr = NULL;
    uint16_t n = 0;
    if (((sgime_convert_range(ime, from, (to - from), left, right, (&arr), (&n),
                              1) != SGIME_OK) ||
         (!n)))
        return false;
    bool ok = true;
    for (uint16_t q = 0; (ok && (q < arr[0]->n_words)); (q++)) {
        const sgime_word_t *w = (&arr[0]->words[q]);
        ok = sgime_cand_add_word(
            ime, nu, (arr[0]->surface + w->surface_off), w->surface_len,
            (arr[0]->reading + w->reading_off), w->reading_len, w->start,
            w->end, w->class_id, w->flags, w->cost);
    }
    for (uint16_t q = 0; (q < n); (q++))
        sgime_cand_free(ime, arr[q]);
    ime->alloc.free(ime->alloc.ctx, arr);
    return ok;
}
static bool add_region(sgime_t *ime, sgime_cand_t *nu, const sgime_cand_t *c,
                       uint16_t first, uint16_t last, uint32_t start,
                       uint32_t end, uint8_t right_class) {
    uint32_t pos = start;
    for (uint16_t k = first; (k < last); (k++)) {
        const sgime_word_t *w = (&c->words[k]);
        if ((w->end <= pos))
            continue; // 範囲の前
        if ((w->start >= end))
            break; // 範囲の後ろ
        if (((w->start < pos) || (w->end > end)))
            continue; // 区切りで切れた語: かけらは変換で埋める
        if ((!fill_gap(ime, nu, pos, w->start, w->class_id)))
            return false;
        if ((!sgime_cand_add_word(ime, nu, (c->surface + w->surface_off),
                                  w->surface_len, (c->reading + w->reading_off),
                                  w->reading_len, w->start, w->end, w->class_id,
                                  w->flags, w->cost)))
            return false;
        pos = w->end;
    }
    return fill_gap(ime, nu, pos, end, right_class);
}

int sgime_bunsetsu_resize(sgime_t *ime, int delta) {
    if (((((((!ime) || (!ime->converting)) || (ime->selected < 0)) ||
           (ime->selected >= ime->n_cands)) ||
          (!ime->dict)) ||
         (!delta)))
        return SGIME_ERR_STATE;
    sgime_cand_t *c = ime->cands[ime->selected];
    const int sb = ime->selected_bunsetsu;
    if (((sb < 0) || (sb >= c->n_bunsetsu)))
        return SGIME_ERR_STATE;
    const sgime_bunsetsu_t b = c->bunsetsu[sb];
    const bool has_next = (((sb + 1) < c->n_bunsetsu));
    const uint32_t ve = ((has_next ? c->bunsetsu[(sb + 1)].end
                                   : b.end)); // 動かす 2 つの文節の終わり
    int64_t ne64 = (((int64_t)b.end + delta));
    // 小さい「ゃゅょぁぃぅぇぉゎ」（カタカナも）は前の字と一緒に動かす（「しゃ」の途中で切らない）
    while ((((ne64 > (int64_t)b.start) && (ne64 < (int64_t)ve)) &&
            kana_is_small(ime, (uint32_t)ne64)))
        ne64 += (((delta < 0) ? -1 : 1));
    if ((((ne64 <= (int64_t)b.start) || (ne64 > (int64_t)ve)) ||
         ((delta > 0) && (!has_next))))
        return SGIME_ERR_ARGUMENT;
    const uint32_t ne = (uint32_t)ne64;
    const uint16_t after =
        ((has_next ? (uint16_t)(c->bunsetsu[(sb + 1)].first_word +
                                c->bunsetsu[(sb + 1)].n_words)
                   : (uint16_t)(b.first_word + b.n_words)));
    sgime_cand_t *nu = sgime_cand_new(ime, ((uint32_t)c->n_words + 8u));
    bool ok = ((nu != NULL));
    for (uint16_t i = 0; (ok && (i < b.first_word)); (i++)) {
        const sgime_word_t *w = (&c->words[i]);
        ok = sgime_cand_add_word(ime, nu, (c->surface + w->surface_off),
                                 w->surface_len, (c->reading + w->reading_off),
                                 w->reading_len, w->start, w->end, w->class_id,
                                 w->flags, w->cost);
    }
    const uint8_t right = context_after(c, ve, SGIME_EOS_CLASS);
    ok = ((ok && add_region(ime, nu, c, b.first_word, after, b.start, ne,
                            right))); // 選んでいる文節
    if ((ok && (ne < ve)))
        ok = add_region(ime, nu, c, b.first_word, after, ne, ve,
                        right); // 次の文節
    for (uint16_t i = after; (ok && (i < c->n_words)); (i++)) {
        const sgime_word_t *w = (&c->words[i]);
        ok = sgime_cand_add_word(ime, nu, (c->surface + w->surface_off),
                                 w->surface_len, (c->reading + w->reading_off),
                                 w->reading_len, w->start, w->end, w->class_id,
                                 w->flags, w->cost);
    }
    if ((!ok)) {
        if (nu)
            sgime_cand_free(ime, nu);
        return SGIME_ERR_MEMORY;
    }
    nu->cost = c->cost;
    sgime_cand_finish(ime, nu);
    cand_isolate_bunsetsu(nu, b.start, ne); // 区切りをそのとおりに
    if ((ne < ve))
        cand_isolate_bunsetsu(nu, ne, ve);
    sgime_cand_free(ime, c);
    ime->cands[ime->selected] = nu;
    int idx = cand_find_bunsetsu(nu, b.start, ne);
    if ((idx < 0))
        idx = 0;
    sgime_clear_bunsetsu_candidates(ime);
    ime->selected_bunsetsu = idx;
    ime->bunsetsu_target = -1;
    ime->bunsetsu_candidate = -1;
    return idx;
}

int sgime_bunsetsu_shrink_right(sgime_t *ime) {
    return bunsetsu_resize_right(ime, 0);
}

static int bunsetsu_prepare(sgime_t *ime) {
    if ((((!ime) || (ime->selected < 0)) || (ime->selected >= ime->n_cands)))
        return SGIME_ERR_STATE;
    if (((ime->selected_bunsetsu < 0) ||
         (ime->selected_bunsetsu >= ime->cands[ime->selected]->n_bunsetsu)))
        return SGIME_ERR_STATE;
    if (((ime->bunsetsu_target != ime->selected_bunsetsu) ||
         (ime->n_bcands == 0))) {
        int n =
            sgime_convert_bunsetsu(ime, ime->selected, ime->selected_bunsetsu);
        if ((n <= 0))
            return (((n < 0) ? n : SGIME_ERR_STATE));
        // ここでは候補 0 を適用しない。いまの文節が候補 0 として表示され、
        // ↑/↓ や Space で 1 番目から選ぶ。
        ime->bunsetsu_candidate = 0;
    }
    return SGIME_OK;
}

int sgime_bunsetsu_candidate_next(sgime_t *ime) {
    int r = bunsetsu_prepare(ime);
    if ((r != SGIME_OK))
        return r;
    if ((ime->n_bcands == 0))
        return SGIME_ERR_STATE;
    int n = (((ime->bunsetsu_candidate + 1) % ime->n_bcands));
    r = sgime_bunsetsu_select(ime, n);
    return (((r == SGIME_OK) ? n : r));
}

int sgime_bunsetsu_candidate_selected(const sgime_t *ime) {
    return ((ime ? ime->bunsetsu_candidate : -1));
}

int sgime_bunsetsu_candidate_prev(sgime_t *ime) {
    int r = bunsetsu_prepare(ime);
    if ((r != SGIME_OK))
        return r;
    if ((ime->n_bcands == 0))
        return SGIME_ERR_STATE;
    int n = ((((ime->bunsetsu_candidate + ime->n_bcands) - 1) % ime->n_bcands));
    r = sgime_bunsetsu_select(ime, n);
    return (((r == SGIME_OK) ? n : r));
}

// ---- 確定と学習 ----

static bool word_same(const sgime_cand_t *a, const sgime_word_t *wa,
                      const sgime_cand_t *b) {
    for (uint16_t i = 0; (i < b->n_words); (i++)) {
        const sgime_word_t *wb = (&b->words[i]);
        if (((((wa->surface_len == wb->surface_len) &&
               (wa->reading_len == wb->reading_len)) &&
              (memcmp((a->surface + wa->surface_off),
                      (b->surface + wb->surface_off), wa->surface_len) == 0)) &&
             (memcmp((a->reading + wa->reading_off),
                     (b->reading + wb->reading_off), wa->reading_len) == 0)))
            return true;
    }
    return false;
}

static void learn_candidate_positive(sgime_t *ime, const sgime_cand_t *c) {
    for (uint16_t i = 0; (i < c->n_words); (i++)) {
        const sgime_word_t *w = (&c->words[i]);
        const char *r = ((c->reading + w->reading_off));
        const char *s = ((c->surface + w->surface_off));
        sgime_poll(ime);
        sgime_learn_add_word(ime, r, w->reading_len, s, w->surface_len);
        sgime_learn_settle_rivals(ime, r, w->reading_len, s, w->surface_len,
                                  w->cost);
    }
    for (uint16_t i = 1; (i < c->n_words); (i++)) {
        const sgime_word_t *p = (&c->words[(i - 1)]);
        const sgime_word_t *w = (&c->words[i]);
        sgime_poll(ime);
        sgime_learn_add_bigram(ime, (c->surface + p->surface_off),
                               p->surface_len, (c->surface + w->surface_off),
                               w->surface_len);
    }
}

static void learn_candidate_negative(sgime_t *ime, const sgime_cand_t *bad,
                                     const sgime_cand_t *chosen) {
    for (uint16_t i = 0; (i < bad->n_words); (i++)) {
        const sgime_word_t *w = (&bad->words[i]);
        if (word_same(bad, w, chosen))
            continue;
        sgime_poll(ime);
        sgime_learn_penalize_word(
            ime, (bad->reading + w->reading_off), w->reading_len,
            (bad->surface + w->surface_off), w->surface_len);
    }
    for (uint16_t i = 1; (i < bad->n_words); (i++)) {
        const sgime_word_t *p = (&bad->words[(i - 1)]);
        const sgime_word_t *w = (&bad->words[i]);
        bool found = false;
        sgime_poll(ime);
        for (uint16_t j = 1; ((j < chosen->n_words) && (!found)); (j++)) {
            const sgime_word_t *cp = (&chosen->words[(j - 1)]);
            const sgime_word_t *cw = (&chosen->words[j]);
            if (((((p->surface_len == cp->surface_len) &&
                   (w->surface_len == cw->surface_len)) &&
                  (memcmp((bad->surface + p->surface_off),
                          (chosen->surface + cp->surface_off),
                          p->surface_len) == 0)) &&
                 (memcmp((bad->surface + w->surface_off),
                         (chosen->surface + cw->surface_off),
                         w->surface_len) == 0))) {
                found = true;
            }
        }
        if ((!found))
            sgime_learn_penalize_bigram(
                ime, (bad->surface + p->surface_off), p->surface_len,
                (bad->surface + w->surface_off), w->surface_len);
    }
}

// 続けて選んだ 2 つの文節をつないだ語を、ユーザー辞書に高い優先度で覚える（2026-11-15、sgnano のユーザー指示:
// 「校長」「先生」を続けて選んだら「校長先生」、「貴社」「の」なら「貴社の」）。確定した文の中の隣り合う文節の組と、
// 前の確定の最後の文節 + 今回の最初の文節。読みは 24 かなまで、表記は 64 バイトまで。かなだけの組（表記 = 読み）は覚えない
#define COMPOUND_COST 1500  // ユーザー辞書の既定 3000 より出やすく
#define COMPOUND_USERS 4000 // ユーザー辞書がこれより多ければ足さない
static void learn_compound(sgime_t *ime, const char *r1, size_t r1l,
                           const char *s1, size_t s1l, uint8_t cls,
                           const char *r2, size_t r2l, const char *s2,
                           size_t s2l) {
    if ((((((!r1l) || (!r2l)) || (!s1l)) || (!s2l)) ||
         ((ime->n_users >= COMPOUND_USERS) && (!sgime_log_usable(ime)))))
        return;
    char r[80], sf[72];
    if ((((r1l + r2l) >= sizeof r) || ((s1l + s2l) >= sizeof sf)))
        return;
    memcpy(r, r1, r1l);
    memcpy((r + r1l), r2, r2l);
    r[(r1l + r2l)] = 0;
    memcpy(sf, s1, s1l);
    memcpy((sf + s1l), s2, s2l);
    sf[(s1l + s2l)] = 0;
    if ((!strcmp(r, sf)))
        return;
    (void)sgime_user_learn(
        ime, r, sf, sgime_dict_class_name_of(ime->dict, cls), COMPOUND_COST);
}
static void learn_compounds(sgime_t *ime, const sgime_cand_t *c) {
    if ((!c->n_bunsetsu))
        return;
    for (uint16_t i = 0; (i < c->n_bunsetsu); (i++)) {
        const sgime_bunsetsu_t *b = (&c->bunsetsu[i]);
        if ((!b->n_words))
            continue;
        sgime_poll(ime);
        const sgime_word_t *w0 = (&c->words[b->first_word]),
                           *w1 =
                               (&c->words[((b->first_word + b->n_words) - 1)]);
        const char *r = ((c->reading + w0->reading_off)),
                   *sf = ((c->surface + w0->surface_off));
        const size_t rl =
            (size_t)((w1->reading_off + w1->reading_len) - w0->reading_off);
        const size_t sl =
            (size_t)((w1->surface_off + w1->surface_len) - w0->surface_off);
        if (ime->prev_reading[0])
            learn_compound(ime, ime->prev_reading, strlen(ime->prev_reading),
                           ime->prev_surface, strlen(ime->prev_surface),
                           ime->prev_class, r, rl, sf, sl);
        if (((rl < sizeof ime->prev_reading) &&
             (sl <
              sizeof ime->prev_surface))) { // この文節を「前」として次の組に
            memcpy(ime->prev_reading, r, rl);
            ime->prev_reading[rl] = 0;
            memcpy(ime->prev_surface, sf, sl);
            ime->prev_surface[sl] = 0;
            ime->prev_class = w0->class_id;
        } else {
            ime->prev_reading[0] = 0;
        }
    }
}

int jinenjyo_commit(sgime_t *ime, int index) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if (((ime->predicting && (index < 0)) && (ime->selected < 0))) {
        // 予測候補を選ばずに確定した場合は、入力中の読みをそのまま確定する。
        jinenjyo_reset(ime);
        return SGIME_OK;
    }
    if ((!ime->dict)) {
        jinenjyo_reset(ime);
        return SGIME_OK;
    }
    if ((!ime->converting)) {
        if (ime->comp_len) {
            jinenjyo_reset(ime);
            return SGIME_OK;
        }
        return SGIME_ERR_STATE;
    }
    if ((index < 0))
        index = ime->selected;
    if (((index < 0) || (index >= ime->n_cands)))
        return SGIME_ERR_ARGUMENT;
    const sgime_cand_t *chosen = ime->cands[index];
    sgime_learn_tick(ime);
    learn_candidate_positive(ime, chosen);
    if (((index != 0) && (ime->n_cands > 0)))
        learn_candidate_negative(ime, ime->cands[0], chosen);
    learn_compounds(ime, chosen);
    ime->learn.commits++;
    if (((ime->autosave_learning && ime->io) &&
         ((ime->learn.commits % 16u) == 0))) {
        sgime_learn_save_io(ime);
        if (ime->user_dirty)
            sgime_user_save_io(ime); // つないだ語も（電源を切っても残るように）
    }
    jinenjyo_reset(ime);
    return SGIME_OK;
}

int jinenjyo_commit_current(sgime_t *ime) {
    return jinenjyo_commit(ime, -1);
}

int sgime_reject_candidate(sgime_t *ime, int index) {
    if ((((!ime) || (index < 0)) || (index >= ime->n_cands)))
        return SGIME_ERR_ARGUMENT;
    if (((!sgime_lang_is_ja(ime)) || (!ime->dict)))
        return SGIME_ERR_UNSUPPORTED;
    sgime_cand_t *c = ime->cands[index];
    for (uint16_t i = 0; (i < c->n_words); (i++)) {
        const sgime_word_t *w = (&c->words[i]);
        sgime_learn_penalize_word(ime, (c->reading + w->reading_off),
                                  w->reading_len, (c->surface + w->surface_off),
                                  w->surface_len);
    }
    for (uint16_t i = 1; (i < c->n_words); (i++)) {
        const sgime_word_t *p = (&c->words[(i - 1)]);
        const sgime_word_t *w = (&c->words[i]);
        sgime_learn_penalize_bigram(
            ime, (c->surface + p->surface_off), p->surface_len,
            (c->surface + w->surface_off), w->surface_len);
    }
    return SGIME_OK;
}

int sgime_learn_feedback(sgime_t *ime, const char *reading, const char *surface,
                         int reward) {
    if ((((!ime) || (!reading)) || (!surface)))
        return SGIME_ERR_ARGUMENT;
    if ((!sgime_lang_is_ja(ime)))
        return SGIME_ERR_UNSUPPORTED;
    if ((reward >= 0))
        sgime_learn_add_word(ime, reading, strlen(reading), surface,
                             strlen(surface));
    else
        sgime_learn_penalize_word(ime, reading, strlen(reading), surface,
                                  strlen(surface));
    return SGIME_OK;
}

int sgime_learn_load(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if ((!sgime_lang_is_ja(ime)))
        return SGIME_ERR_UNSUPPORTED;
    int r = sgime_learn_load_io(ime);
    ime->last_error = r;
    return r;
}

int sgime_learn_save(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if ((!sgime_lang_is_ja(ime)))
        return SGIME_ERR_UNSUPPORTED;
    int r = sgime_learn_save_io(ime);
    ime->last_error = r;
    return r;
}

int sgime_save_changes(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if (((!sgime_lang_is_ja(ime)) || (!ime->io)))
        return SGIME_ERR_UNSUPPORTED;
    int r = SGIME_OK;
    if (ime->learn.dirty)
        r = sgime_learn_save_io(ime);
    if (ime->user_dirty) {
        const int u = sgime_user_save_io(ime);
        r = (((r == SGIME_OK) ? u : r));
    }
    ime->last_error = r;
    return r;
}

uint32_t sgime_commit_count(const sgime_t *ime) {
    return ((sgime_lang_is_ja(ime) ? ime->learn.commits : 0));
}

void sgime_learn_clear(sgime_t *ime) {
    if ((ime && sgime_lang_is_ja(ime)))
        sgime_learn_clear_internal(ime);
}

int sgime_learn_decay(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if ((!sgime_lang_is_ja(ime)))
        return SGIME_ERR_UNSUPPORTED;
    sgime_learn_decay_internal(ime);
    return SGIME_OK;
}

uint32_t sgime_learn_word_count(const sgime_t *ime) {
    return ((sgime_lang_is_ja(ime) ? ime->learn.n_words : 0));
}

uint32_t sgime_learn_bigram_count(const sgime_t *ime) {
    return ((sgime_lang_is_ja(ime) ? ime->learn.n_bigrams : 0));
}
