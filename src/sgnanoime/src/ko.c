// Korean 2-beolsik (두벌식) Hangul composition.
//
// Korean does not need a dictionary for basic input: the jamo (consonants and
// vowels) are combined into precomposed Hangul syllables.  This driver keeps
// the typed jamo sequence so Backspace can undo one jamo at a time and the
// whole composition is rebuilt from that sequence.
#include "sgime_internal.h"

#include <string.h>

static const char *const kKoWords[] = {
#include "ko_words.inc"
};

#define KO_WORD_COUNT ((uint32_t)(sizeof kKoWords / sizeof kKoWords[0]))
#define KO_PREDICT_MAX 8u

static const uint32_t kChoCompat[19] = {
    0x3131, 0x3132, 0x3134, 0x3137, 0x3138, 0x3139, 0x3141,
    0x3142, 0x3143, 0x3145, 0x3146, 0x3147, 0x3148, 0x3149,
    0x314A, 0x314B, 0x314C, 0x314D, 0x314E,
};

static const uint32_t kJungCompat[21] = {
    0x314F, 0x3150, 0x3151, 0x3152, 0x3153, 0x3154, 0x3155,
    0x3156, 0x3157, 0x3158, 0x3159, 0x315A, 0x315B, 0x315C,
    0x315D, 0x315E, 0x315F, 0x3160, 0x3161, 0x3162, 0x3163,
};

// 初声 index -> 終声 index (0 = 終声になれない)
static const uint8_t kChoToJong[19] = {
    1, 2, 4, 7, 0, 8, 16, 17, 0, 19, 20, 21, 22, 0, 23, 24, 25, 26, 27,
};

static int ko_combine_jong(int a, int b) {
    if (((!a) || (!b)))
        return 0;
    if (((a == 1) && (b == 19)))
        return 3; // ㄱ + ㅅ = ㄳ
    if (((a == 4) && (b == 22)))
        return 5; // ㄴ + ㅈ = ㄵ
    if (((a == 4) && (b == 27)))
        return 6; // ㄴ + ㅎ = ㄶ
    if (((a == 8) && (b == 1)))
        return 9; // ㄹ + ㄱ = ㄺ
    if (((a == 8) && (b == 16)))
        return 10; // ㄹ + ㅁ = ㄻ
    if (((a == 8) && (b == 17)))
        return 11; // ㄹ + ㅂ = ㄼ
    if (((a == 8) && (b == 19)))
        return 12; // ㄹ + ㅅ = ㄽ
    if (((a == 8) && (b == 25)))
        return 13; // ㄹ + ㅌ = ㄾ
    if (((a == 8) && (b == 26)))
        return 14; // ㄹ + ㅍ = ㄿ
    if (((a == 8) && (b == 27)))
        return 15; // ㄹ + ㅎ = ㅀ
    if (((a == 17) && (b == 19)))
        return 18; // ㅂ + ㅅ = ㅄ
    return 0;
}

static int ko_combine_jung(int a, int b) {
    if (((a == 8) && (b == 0)))
        return 9; // ㅗ + ㅏ = ㅘ
    if (((a == 8) && (b == 1)))
        return 10; // ㅗ + ㅐ = ㅙ
    if (((a == 8) && (b == 20)))
        return 11; // ㅗ + ㅣ = ㅚ
    if (((a == 13) && (b == 5)))
        return 14; // ㅜ + ㅓ = ㅝ
    if (((a == 13) && (b == 6)))
        return 15; // ㅜ + ㅔ = ㅞ
    if (((a == 13) && (b == 20)))
        return 16; // ㅜ + ㅣ = ㅟ
    if (((a == 18) && (b == 20)))
        return 19; // ㅡ + ㅣ = ㅢ
    return -1;
}

// 終声を「前の音節に残す終声」と「次の初声」に分ける。
static bool ko_split_jong(int jong, int *first, int *cho) {
    switch (jong) {
    case 1:
        *first = 0;
        *cho = 0;
        return true; // ㄱ
    case 2:
        *first = 0;
        *cho = 1;
        return true; // ㄲ
    case 3:
        *first = 1;
        *cho = 9;
        return true; // ㄳ
    case 4:
        *first = 0;
        *cho = 2;
        return true; // ㄴ
    case 5:
        *first = 4;
        *cho = 12;
        return true; // ㄵ
    case 6:
        *first = 4;
        *cho = 18;
        return true; // ㄶ
    case 7:
        *first = 0;
        *cho = 3;
        return true; // ㄷ
    case 8:
        *first = 0;
        *cho = 5;
        return true; // ㄹ
    case 9:
        *first = 8;
        *cho = 0;
        return true; // ㄺ
    case 10:
        *first = 8;
        *cho = 6;
        return true; // ㄻ
    case 11:
        *first = 8;
        *cho = 7;
        return true; // ㄼ
    case 12:
        *first = 8;
        *cho = 9;
        return true; // ㄽ
    case 13:
        *first = 8;
        *cho = 16;
        return true; // ㄾ
    case 14:
        *first = 8;
        *cho = 17;
        return true; // ㄿ
    case 15:
        *first = 8;
        *cho = 18;
        return true; // ㅀ
    case 16:
        *first = 0;
        *cho = 6;
        return true; // ㅁ
    case 17:
        *first = 0;
        *cho = 7;
        return true; // ㅂ
    case 18:
        *first = 17;
        *cho = 9;
        return true; // ㅄ
    case 19:
        *first = 0;
        *cho = 9;
        return true; // ㅅ
    case 20:
        *first = 0;
        *cho = 10;
        return true; // ㅆ
    case 21:
        *first = 0;
        *cho = 11;
        return true; // ㅇ
    case 22:
        *first = 0;
        *cho = 12;
        return true; // ㅈ
    case 23:
        *first = 0;
        *cho = 14;
        return true; // ㅊ
    case 24:
        *first = 0;
        *cho = 15;
        return true; // ㅋ
    case 25:
        *first = 0;
        *cho = 16;
        return true; // ㅌ
    case 26:
        *first = 0;
        *cho = 17;
        return true; // ㅍ
    case 27:
        *first = 0;
        *cho = 18;
        return true; // ㅎ
    default:
        return false;
    }
}

static bool ko_emit(char *out, size_t cap, size_t *len, int cho, int jung,
                    int jong) {
    uint32_t cp;
    if (((cho >= 0) && (jung >= 0))) {
        cp = (((0xAC00u + ((((uint32_t)cho * 21u) + (uint32_t)jung) * 28u)) +
               (uint32_t)jong));
    } else if (((cho >= 0) && (cho < 19))) {
        cp = kChoCompat[cho];
    } else if (((jung >= 0) && (jung < 21))) {
        cp = kJungCompat[jung];
    } else {
        return true;
    }
    if ((((*len) + 4) > cap))
        return false;
    int n = sgime_utf8_encode(cp, (out + (*len)), (cap - (*len)));
    if ((n < 0))
        return false;
    *len += (size_t)n;
    out[(*len)] = '\0';
    return true;
}

static void ko_compose(sgime_t *ime) {
    sgime_ko_t *k = (&ime->ko);
    size_t len = 0;
    int cho = -1, jung = -1, jong = 0;
    k->out[0] = '\0';

    for (uint32_t i = 0; (i < k->n); (i++)) {
        const sgime_ko_jamo_t j = k->jamo[i];
        if ((j.type == 0)) { // 子音
            if ((cho < 0)) {
                if ((jung >= 0)) {
                    ko_emit(k->out, sizeof k->out, (&len), cho, jung, jong);
                    jung = -1;
                    jong = 0;
                }
                cho = j.cho;
            } else if ((jung < 0)) {
                ko_emit(k->out, sizeof k->out, (&len), cho, jung, jong);
                cho = j.cho;
                jong = 0;
            } else if ((jong == 0)) {
                if (j.jong) {
                    jong = j.jong;
                } else {
                    ko_emit(k->out, sizeof k->out, (&len), cho, jung, jong);
                    cho = j.cho;
                    jung = -1;
                    jong = 0;
                }
            } else {
                const int combined = ko_combine_jong(jong, j.jong);
                if (combined) {
                    jong = combined;
                } else {
                    ko_emit(k->out, sizeof k->out, (&len), cho, jung, jong);
                    cho = j.cho;
                    jung = -1;
                    jong = 0;
                }
            }
        } else { // 母音
            if ((cho < 0)) {
                if ((jung < 0)) {
                    jung = j.jung;
                } else {
                    const int combined = ko_combine_jung(jung, j.jung);
                    if ((combined >= 0)) {
                        jung = combined;
                    } else {
                        ko_emit(k->out, sizeof k->out, (&len), cho, jung, jong);
                        jung = j.jung;
                        jong = 0;
                    }
                }
            } else if ((jung < 0)) {
                jung = j.jung;
            } else if ((jong == 0)) {
                const int combined = ko_combine_jung(jung, j.jung);
                if ((combined >= 0)) {
                    jung = combined;
                } else {
                    ko_emit(k->out, sizeof k->out, (&len), cho, jung, jong);
                    cho = -1;
                    jung = j.jung;
                    jong = 0;
                }
            } else {
                int first = 0, next_cho = 0;
                if (ko_split_jong(jong, (&first), (&next_cho))) {
                    ko_emit(k->out, sizeof k->out, (&len), cho, jung, first);
                    cho = next_cho;
                    jung = j.jung;
                    jong = 0;
                } else {
                    ko_emit(k->out, sizeof k->out, (&len), cho, jung, jong);
                    cho = -1;
                    jung = j.jung;
                    jong = 0;
                }
            }
        }
    }
    ko_emit(k->out, sizeof k->out, (&len), cho, jung, jong);
}

static bool ko_key_to_jamo(uint32_t key, sgime_ko_jamo_t *j) {
    memset(j, 0, sizeof *j);
    switch (key) {
    // 子音
    case 'q':
        j->cho = 7;
        j->jong = 17;
        break; // ㅂ
    case 'Q':
        j->cho = 8;
        break; // ㅃ
    case 'w':
        j->cho = 12;
        j->jong = 22;
        break; // ㅈ
    case 'W':
        j->cho = 13;
        break; // ㅉ
    case 'e':
        j->cho = 3;
        j->jong = 7;
        break; // ㄷ
    case 'E':
        j->cho = 4;
        break; // ㄸ
    case 'r':
        j->cho = 0;
        j->jong = 1;
        break; // ㄱ
    case 'R':
        j->cho = 1;
        j->jong = 2;
        break; // ㄲ
    case 't':
        j->cho = 9;
        j->jong = 19;
        break; // ㅅ
    case 'T':
        j->cho = 10;
        j->jong = 20;
        break; // ㅆ
    case 'a':
        j->cho = 6;
        j->jong = 16;
        break; // ㅁ
    case 's':
        j->cho = 2;
        j->jong = 4;
        break; // ㄴ
    case 'd':
        j->cho = 11;
        j->jong = 21;
        break; // ㅇ
    case 'f':
        j->cho = 5;
        j->jong = 8;
        break; // ㄹ
    case 'g':
        j->cho = 18;
        j->jong = 27;
        break; // ㅎ
    case 'z':
        j->cho = 15;
        j->jong = 24;
        break; // ㅋ
    case 'x':
        j->cho = 16;
        j->jong = 25;
        break; // ㅌ
    case 'c':
        j->cho = 14;
        j->jong = 23;
        break; // ㅊ
    case 'v':
        j->cho = 17;
        j->jong = 26;
        break; // ㅍ
    // 母音
    case 'y':
        j->type = 1;
        j->jung = 12;
        break; // ㅛ
    case 'u':
        j->type = 1;
        j->jung = 6;
        break; // ㅕ
    case 'i':
        j->type = 1;
        j->jung = 2;
        break; // ㅑ
    case 'o':
        j->type = 1;
        j->jung = 1;
        break; // ㅐ
    case 'p':
        j->type = 1;
        j->jung = 5;
        break; // ㅔ
    case 'h':
        j->type = 1;
        j->jung = 8;
        break; // ㅗ
    case 'j':
        j->type = 1;
        j->jung = 4;
        break; // ㅓ
    case 'k':
        j->type = 1;
        j->jung = 0;
        break; // ㅏ
    case 'l':
        j->type = 1;
        j->jung = 20;
        break; // ㅣ
    case 'b':
        j->type = 1;
        j->jung = 17;
        break; // ㅠ
    case 'n':
        j->type = 1;
        j->jung = 13;
        break; // ㅜ
    case 'm':
        j->type = 1;
        j->jung = 18;
        break; // ㅡ
    case 'O':
        j->type = 1;
        j->jung = 3;
        break; // ㅒ
    case 'P':
        j->type = 1;
        j->jung = 7;
        break; // ㅖ
    default:
        return false;
    }
    if (((j->type == 0) && (!j->jong)))
        j->jong = kChoToJong[j->cho];
    return true;
}

static void ko_clear(sgime_t *ime) {
    ime->ko.n = 0;
    ime->ko.out[0] = '\0';
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);
    ime->converting = false;
}

static bool ko_has_syllable(const char *s) {
    size_t i = 0;
    const size_t len = strlen(s);
    while ((i < len)) {
        size_t used = 0;
        const uint32_t cp = sgime_utf8_decode((s + i), (len - i), (&used));
        if ((!used))
            return false;
        if (((cp >= 0xAC00u) && (cp <= 0xD7A3u)))
            return true;
        i += used;
    }
    return false;
}

static int ko_predict(sgime_t *ime) {
    sgime_clear_candidates(ime);
    sgime_clear_bunsetsu_candidates(ime);
    ime->converting = false;
    if (((!ime->ko.out[0]) || (!ko_has_syllable(ime->ko.out))))
        return 0;

    const size_t len = strlen(ime->ko.out);
    if ((len >= 64))
        return 0;
    uint32_t max =
        ((ime->max_candidates ? ime->max_candidates : KO_PREDICT_MAX));
    if ((max > KO_PREDICT_MAX))
        max = KO_PREDICT_MAX;

    sgime_cand_t **arr = (sgime_cand_t **)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)max * sizeof *arr));
    if ((!arr)) {
        ime->last_error = SGIME_ERR_MEMORY;
        return SGIME_ERR_MEMORY;
    }
    uint32_t n = 0;
    for (uint32_t i = 0; ((i < KO_WORD_COUNT) && (n < max)); (i++)) {
        const char *w = kKoWords[i];
        if ((strncmp(w, ime->ko.out, len) != 0))
            continue;
        if ((w[len] == '\0'))
            continue; // 入力そのものは候補にしない
        const size_t wlen = strlen(w);
        sgime_cand_t *c = sgime_cand_new(ime, 1);
        if ((!c))
            break;
        if ((!sgime_cand_add_word(ime, c, w, (uint32_t)wlen, w, (uint32_t)wlen,
                                  0, 0, 0, SGIME_FLAG_CONTENT, (int16_t)n))) {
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
    ime->selected = -1;
    ime->selected_bunsetsu = -1;
    ime->converting = true;
    return (int)n;
}

void sgime_ko_reset(sgime_t *ime) {
    if ((!ime))
        return;
    ko_clear(ime);
    ime->last_error = SGIME_OK;
}

sgime_event_t sgime_ko_key(sgime_t *ime, uint32_t key) {
    if ((!ime))
        return SGIME_EVENT_ERROR;
    sgime_ko_jamo_t j;
    if (ko_key_to_jamo(key, (&j))) {
        if ((ime->ko.n >= (sizeof ime->ko.jamo / sizeof ime->ko.jamo[0])))
            return SGIME_EVENT_NONE;
        ime->ko.jamo[(ime->ko.n++)] = j;
        ko_compose(ime);
        ko_predict(ime);
        return SGIME_EVENT_UPDATED;
    }
    if ((key == SGIME_KEY_BACKSPACE)) {
        if ((!ime->ko.n))
            return SGIME_EVENT_NONE;
        ime->ko.n--;
        ko_compose(ime);
        ko_predict(ime);
        return SGIME_EVENT_UPDATED;
    }
    if (((key == SGIME_KEY_ESC) || (key == SGIME_KEY_CANCEL))) {
        if (ime->converting) {
            sgime_clear_candidates(ime);
            sgime_clear_bunsetsu_candidates(ime);
            ime->converting = false;
            return SGIME_EVENT_CANCELLED;
        }
        if ((!ime->ko.n))
            return SGIME_EVENT_NONE;
        ko_clear(ime);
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
        if ((!ime->ko.n))
            return SGIME_EVENT_NONE;
        ko_clear(ime);
        return SGIME_EVENT_COMMITTED;
    }
    return SGIME_EVENT_NONE;
}

int sgime_ko_feed_utf8(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    for (const unsigned char *p = (const unsigned char *)text; (*p); (p++)) {
        if (((*p) < 0x80))
            sgime_ko_key(ime, (*p));
    }
    return SGIME_OK;
}

int sgime_ko_set_composition(sgime_t *ime, const char *text) {
    if (((!ime) || (!text)))
        return SGIME_ERR_ARGUMENT;
    ko_clear(ime);
    return sgime_ko_feed_utf8(ime, text);
}

const char *sgime_ko_preedit(const sgime_t *ime) {
    if ((!ime))
        return "";
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface;
    return ime->ko.out;
}

size_t sgime_ko_preedit_bytes(const sgime_t *ime) {
    if ((!ime))
        return 0;
    if (((ime->converting && (ime->selected >= 0)) &&
         (ime->selected < ime->n_cands)))
        return ime->cands[ime->selected]->surface_len;
    return strlen(ime->ko.out);
}

const char *sgime_ko_reading(const sgime_t *ime) {
    return ((ime ? ime->ko.out : ""));
}

bool sgime_ko_is_converting(const sgime_t *ime) {
    return ((ime && ime->converting));
}

int sgime_ko_convert(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    return ko_predict(ime);
}

int sgime_ko_commit(sgime_t *ime, int index) {
    (void)index;
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    ko_clear(ime);
    return SGIME_OK;
}
