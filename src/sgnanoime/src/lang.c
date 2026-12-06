// 言語ドライバと、言語ごとの入口。
//
// 日本語は既存の sgime.c の実装（jinenjyo_*）を呼ぶ。英語は予測補完
// （en.c）、韓国語は2ボル式のハングル合成（ko.c）、台湾中国語は注音
// （zh.c）、中国大陸中国語は拼音（zh_cn.c）として動く。
#include "sgime_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

bool sgime_lang_is_ja(const sgime_t *ime) {
    return ((ime && (ime->lang_id == SGIME_LANG_JA)));
}

// ---- 言語情報 ----
static const sgime_language_info_t g_languages[] = {
    {SGIME_LANG_JA, "ja", "日本語 (Jinenjyo)", "Jinenjyo",
     SGIME_DICT_DEFAULT_PATH, true, true},
    {SGIME_LANG_EN, "en", "English", "Prediction", NULL, true, false},
    {SGIME_LANG_ZH, "zh-TW", "中文（台灣）", SGIME_ENGINE_ZH, NULL, true,
     false},
    {SGIME_LANG_KO, "ko", "한국어", "2-beolsik", NULL, true, false},
    {SGIME_LANG_ZH_CN, "zh-CN", "简体中文", SGIME_ENGINE_ZH_CN, NULL, true,
     false},
    {SGIME_LANG_ZH_HK, "zh-HK", "中文（香港）", SGIME_ENGINE_CANGJIE, NULL,
     true, false},
};

uint32_t sgime_language_count(void) {
    return (uint32_t)(sizeof g_languages / sizeof g_languages[0]);
}

const sgime_language_info_t *sgime_language_info(sgime_lang_t lang) {
    if (((unsigned)lang >= sgime_language_count()))
        return NULL;
    return (&g_languages[lang]);
}

const sgime_language_info_t *sgime_language_info_by_code(const char *code) {
    if ((!code))
        return NULL;
    for (uint32_t i = 0; (i < sgime_language_count()); (i++)) {
        const char *a = g_languages[i].code;
        const char *b = code;
        while ((((*a) && (*b)) && (tolower((unsigned char)(*a)) ==
                                   tolower((unsigned char)(*b))))) {
            a++;
            b++;
        }
        if ((((*a) == '\0') && ((*b) == '\0')))
            return (&g_languages[i]);
    }
    return NULL;
}

sgime_lang_t sgime_language_from_code(const char *code) {
    const sgime_language_info_t *info = sgime_language_info_by_code(code);
    if (info)
        return info->id;
    // 旧名・短縮名の別名。zh は当面 zh-TW（台湾）を指す。zh-Hans は簡体字。
    if (code) {
        const char *a = "zh";
        const char *b = code;
        while ((((*a) && (*b)) && (tolower((unsigned char)(*a)) ==
                                   tolower((unsigned char)(*b))))) {
            a++;
            b++;
        }
        if ((((*a) == '\0') && ((*b) == '\0')))
            return SGIME_LANG_ZH;
        a = "zh-Hans";
        b = code;
        while ((((*a) && (*b)) && (tolower((unsigned char)(*a)) ==
                                   tolower((unsigned char)(*b))))) {
            a++;
            b++;
        }
        if ((((*a) == '\0') && ((*b) == '\0')))
            return SGIME_LANG_ZH_CN;
    }
    return SGIME_LANG_JA;
}

const char *sgime_language_code(sgime_lang_t lang) {
    const sgime_language_info_t *info = sgime_language_info(lang);
    return ((info ? info->code : ""));
}

bool sgime_language_implemented(sgime_lang_t lang) {
    const sgime_language_info_t *info = sgime_language_info(lang);
    return ((info ? info->implemented : false));
}

const char *sgime_engine_name(sgime_lang_t lang) {
    const sgime_language_info_t *info = sgime_language_info(lang);
    return ((info ? info->engine : ""));
}

// ---- 日本語ドライバ ----
static const sgime_lang_driver_t g_jinenjyo_driver = {
    SGIME_LANG_JA,
    "ja",
    "Jinenjyo",
    true,
    true,
    jinenjyo_reset,
    jinenjyo_key,
    jinenjyo_feed_utf8,
    jinenjyo_set_composition,
    jinenjyo_preedit,
    jinenjyo_preedit_bytes,
    jinenjyo_reading,
    jinenjyo_is_converting,
    jinenjyo_convert,
    jinenjyo_commit,
};

// ---- 直接入力（予備のドライバ）----
static void direct_clear(sgime_t *ime) {
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);
    sgime_comp_clear(ime);
    ime->converting = false;
}

void sgime_direct_reset(sgime_t *ime) {
    if ((!ime))
        return;
    direct_clear(ime);
    ime->last_error = SGIME_OK;
}

sgime_event_t sgime_direct_key(sgime_t *ime, uint32_t key) {
    if ((!ime))
        return SGIME_EVENT_ERROR;
    if (((key == SGIME_KEY_ESC) || (key == SGIME_KEY_CANCEL))) {
        sgime_direct_reset(ime);
        return SGIME_EVENT_CANCELLED;
    }
    if ((key == SGIME_KEY_BACKSPACE)) {
        if (ime->comp_len) {
            uint32_t i = ((ime->comp_len - 1));
            while (((i > 0) && (((uint8_t)ime->comp[i] & 0xC0u) == 0x80u)))
                i--;
            ime->comp_len = i;
            if (ime->comp)
                ime->comp[i] = '\0';
        }
        return SGIME_EVENT_UPDATED;
    }
    if ((key >= 0x20u)) {
        if ((!sgime_comp_append_cp(ime, key, false))) {
            ime->last_error = SGIME_ERR_MEMORY;
            return SGIME_EVENT_ERROR;
        }
        return SGIME_EVENT_UPDATED;
    }
    return SGIME_EVENT_NONE;
}

int sgime_direct_feed_utf8(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    const size_t len = strlen(text);
    size_t i = 0;
    while ((i < len)) {
        size_t used = 0;
        uint32_t cp = sgime_utf8_decode((text + i), (len - i), (&used));
        if ((!used))
            return SGIME_ERR_FORMAT;
        if ((!sgime_comp_append_cp(ime, cp, false)))
            return SGIME_ERR_MEMORY;
        i += used;
    }
    return SGIME_OK;
}

int sgime_direct_set_composition(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    sgime_comp_clear(ime);
    return sgime_direct_feed_utf8(ime, text);
}

const char *sgime_direct_preedit(const sgime_t *ime) {
    if ((!ime))
        return "";
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface;
    return ((ime->comp ? ime->comp : ""));
}

size_t sgime_direct_preedit_bytes(const sgime_t *ime) {
    if ((!ime))
        return 0;
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface_len;
    return ime->comp_len;
}

const char *sgime_direct_reading(const sgime_t *ime) {
    return (((ime && ime->comp) ? ime->comp : ""));
}

bool sgime_direct_is_converting(const sgime_t *ime) {
    return ((ime && ime->converting));
}

int sgime_direct_convert(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if ((!ime->comp_len))
        return 0;
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);

    sgime_cand_t *c = sgime_cand_new(ime, 1);
    if ((!c))
        return SGIME_ERR_MEMORY;
    if ((!sgime_cand_add_word(ime, c, ime->comp, ime->comp_len, ime->comp,
                              ime->comp_len, 0, ime->comp_len, 0,
                              SGIME_FLAG_CONTENT, 0))) {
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

int sgime_direct_commit(sgime_t *ime, int index) {
    (void)index;
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    direct_clear(ime);
    return SGIME_OK;
}

static const sgime_lang_driver_t g_en_driver = {
    SGIME_LANG_EN,
    "en",
    "English",
    true,
    false,
    sgime_en_reset,
    sgime_en_key,
    sgime_en_feed_utf8,
    sgime_en_set_composition,
    sgime_en_preedit,
    sgime_en_preedit_bytes,
    sgime_en_reading,
    sgime_en_is_converting,
    sgime_en_convert,
    sgime_en_commit,
};

static const sgime_lang_driver_t g_zh_driver = {
    SGIME_LANG_ZH,
    "zh-TW",
    "中文（台灣）",
    true,
    false,
    sgime_zh_reset,
    sgime_zh_key,
    sgime_zh_feed_utf8,
    sgime_zh_set_composition,
    sgime_zh_preedit,
    sgime_zh_preedit_bytes,
    sgime_zh_reading,
    sgime_zh_is_converting,
    sgime_zh_convert,
    sgime_zh_commit,
};

static const sgime_lang_driver_t g_zh_cn_driver = {
    SGIME_LANG_ZH_CN,
    "zh-CN",
    "简体中文",
    true,
    false,
    sgime_zh_cn_reset,
    sgime_zh_cn_key,
    sgime_zh_cn_feed_utf8,
    sgime_zh_cn_set_composition,
    sgime_zh_cn_preedit,
    sgime_zh_cn_preedit_bytes,
    sgime_zh_cn_reading,
    sgime_zh_cn_is_converting,
    sgime_zh_cn_convert,
    sgime_zh_cn_commit,
};

static const sgime_lang_driver_t g_cj_driver = {
    SGIME_LANG_ZH_HK,
    "zh-HK",
    "中文（香港）",
    true,
    false,
    sgime_cj_reset,
    sgime_cj_key,
    sgime_cj_feed_utf8,
    sgime_cj_set_composition,
    sgime_cj_preedit,
    sgime_cj_preedit_bytes,
    sgime_cj_reading,
    sgime_cj_is_converting,
    sgime_cj_convert,
    sgime_cj_commit,
};

static const sgime_lang_driver_t g_ko_driver = {
    SGIME_LANG_KO,
    "ko",
    "한국어",
    true,
    false,
    sgime_ko_reset,
    sgime_ko_key,
    sgime_ko_feed_utf8,
    sgime_ko_set_composition,
    sgime_ko_preedit,
    sgime_ko_preedit_bytes,
    sgime_ko_reading,
    sgime_ko_is_converting,
    sgime_ko_convert,
    sgime_ko_commit,
};

const sgime_lang_driver_t *sgime_lang_driver_for(sgime_lang_t lang) {
    switch (lang) {
    case SGIME_LANG_JA:
        return (&g_jinenjyo_driver);
    case SGIME_LANG_EN:
        return (&g_en_driver);
    case SGIME_LANG_ZH:
        return (&g_zh_driver);
    case SGIME_LANG_KO:
        return (&g_ko_driver);
    case SGIME_LANG_ZH_CN:
        return (&g_zh_cn_driver);
    case SGIME_LANG_ZH_HK:
        return (&g_cj_driver);
    default:
        return NULL;
    }
}

// ---- 公開の入口（言語で振り分ける）----
sgime_lang_t sgime_language(const sgime_t *ime) {
    return ((ime ? ime->lang_id : SGIME_LANG_JA));
}

int sgime_set_language(sgime_t *ime, sgime_lang_t lang) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    const sgime_lang_driver_t *driver = sgime_lang_driver_for(lang);
    if ((!driver))
        return SGIME_ERR_ARGUMENT;
    if ((driver->needs_dictionary && (!ime->dict)))
        return SGIME_ERR_NOT_FOUND;
    sgime_reset(ime);
    ime->lang = driver;
    ime->lang_id = lang;
    ime->kana_only = ((driver->needs_dictionary && (!ime->dict)));
    return SGIME_OK;
}

void sgime_reset(sgime_t *ime) {
    if (((ime && ime->lang) && ime->lang->reset))
        ime->lang->reset(ime);
}

sgime_event_t sgime_key(sgime_t *ime, uint32_t key) {
    if ((((!ime) || (!ime->lang)) || (!ime->lang->key)))
        return SGIME_EVENT_ERROR;
    return ime->lang->key(ime, key);
}

int sgime_feed_utf8(sgime_t *ime, const char *text) {
    if ((((!ime) || (!ime->lang)) || (!ime->lang->feed_utf8)))
        return SGIME_ERR_ARGUMENT;
    return ime->lang->feed_utf8(ime, text);
}

int sgime_set_composition(sgime_t *ime, const char *text) {
    if ((((!ime) || (!ime->lang)) || (!ime->lang->set_composition)))
        return SGIME_ERR_ARGUMENT;
    return ime->lang->set_composition(ime, text);
}

const char *sgime_preedit(const sgime_t *ime) {
    if ((((!ime) || (!ime->lang)) || (!ime->lang->preedit)))
        return "";
    return ime->lang->preedit(ime);
}

size_t sgime_preedit_bytes(const sgime_t *ime) {
    if ((((!ime) || (!ime->lang)) || (!ime->lang->preedit_bytes)))
        return 0;
    return ime->lang->preedit_bytes(ime);
}

const char *sgime_reading(const sgime_t *ime) {
    if ((((!ime) || (!ime->lang)) || (!ime->lang->reading)))
        return "";
    return ime->lang->reading(ime);
}

bool sgime_is_converting(const sgime_t *ime) {
    return ((((ime && ime->lang) && ime->lang->is_converting) &&
             ime->lang->is_converting(ime)));
}

int sgime_convert(sgime_t *ime) {
    if ((((!ime) || (!ime->lang)) || (!ime->lang->convert)))
        return SGIME_ERR_ARGUMENT;
    return ime->lang->convert(ime);
}

int sgime_commit(sgime_t *ime, int index) {
    if ((((!ime) || (!ime->lang)) || (!ime->lang->commit)))
        return SGIME_ERR_ARGUMENT;
    return ime->lang->commit(ime, index);
}

int sgime_commit_current(sgime_t *ime) {
    return sgime_commit(ime, -1);
}
