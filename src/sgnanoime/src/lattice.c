// ラティス作りと Viterbi。連文節は「入力全体を 1 つのラティスにして、
// 文の最後までを含めたコストが最小の道」を選ぶ。
#include "sgime_internal.h"

#define INF_COST 0x3FFFFFFF
#define MAX_DICT_LEN 24u
#define MAX_UNKNOWN_LEN 6u

static bool grow_array(sgime_t *ime, void **p, uint32_t *cap, uint32_t need,
                       size_t elem) {
    if (((*cap) >= need))
        return true;
    uint32_t ncap = (((*cap) ? (*cap) : 256));
    while ((ncap < need)) {
        if ((ncap > (UINT32_MAX / 2)))
            return false;
        ncap *= 2;
    }
    void *np = ime->alloc.alloc(ime->alloc.ctx, ((size_t)ncap * elem));
    if ((!np))
        return false;
    if ((*p)) {
        memcpy(np, (*p), ((size_t)(*cap) * elem));
        ime->alloc.free(ime->alloc.ctx, (*p));
    }
    *p = np;
    *cap = ncap;
    return true;
}

static bool ensure_nodes(sgime_t *ime, uint32_t need) {
    if ((!grow_array(ime, (void **)(&ime->nodes), (&ime->cap_nodes), need,
                     sizeof *ime->nodes)))
        return false;
    // node_next は nodes と同じ大きさ。
    uint32_t cap = ime->node_next_cap;
    if ((cap < ime->cap_nodes)) {
        void *p = ime->alloc.alloc(ime->alloc.ctx,
                                   ((size_t)ime->cap_nodes * sizeof(uint32_t)));
        if ((!p))
            return false;
        if (ime->node_next) {
            memcpy(p, ime->node_next, ((size_t)cap * sizeof(uint32_t)));
            ime->alloc.free(ime->alloc.ctx, ime->node_next);
        }
        ime->node_next = (uint32_t *)p;
        ime->node_next_cap = ime->cap_nodes;
    }
    return true;
}

static bool ensure_vp(sgime_t *ime, uint32_t length) {
    uint32_t nc = ((ime->dict->n_classes + 2));
    uint32_t need = (((length + 1) * nc));
    if ((ime->vp_len_cap >= (length + 1)))
        return true;
    int32_t *cost = (int32_t *)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)need * sizeof(int32_t)));
    int32_t *node = (int32_t *)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)need * sizeof(int32_t)));
    uint64_t *surf = (uint64_t *)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)need * sizeof(uint64_t)));
    uint8_t *active = (uint8_t *)ime->alloc.alloc(ime->alloc.ctx, need);
    uint16_t *active_n = (uint16_t *)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)(length + 1) * sizeof(uint16_t)));
    if ((((((!cost) || (!node)) || (!surf)) || (!active)) || (!active_n))) {
        if (cost)
            ime->alloc.free(ime->alloc.ctx, cost);
        if (node)
            ime->alloc.free(ime->alloc.ctx, node);
        if (surf)
            ime->alloc.free(ime->alloc.ctx, surf);
        if (active)
            ime->alloc.free(ime->alloc.ctx, active);
        if (active_n)
            ime->alloc.free(ime->alloc.ctx, active_n);
        return false;
    }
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
    ime->vp_cost = cost;
    ime->vp_node = node;
    ime->vp_surf = surf;
    ime->vp_active = active;
    ime->vp_active_n = active_n;
    ime->vp_len_cap = ((length + 1));
    return true;
}

static bool ensure_bp(sgime_t *ime, uint32_t nodes) {
    if ((ime->bp_cap < nodes)) {
        uint32_t cap = ((ime->bp_cap ? ime->bp_cap : 256));
        while ((cap < nodes))
            cap *= 2;
        int32_t *np = (int32_t *)ime->alloc.alloc(ime->alloc.ctx,
                                                  ((size_t)cap * sizeof *np));
        uint8_t *cp = (uint8_t *)ime->alloc.alloc(ime->alloc.ctx, cap);
        if (((!np) || (!cp))) {
            if (np)
                ime->alloc.free(ime->alloc.ctx, np);
            if (cp)
                ime->alloc.free(ime->alloc.ctx, cp);
            return false;
        }
        if (ime->bp_node) {
            memcpy(np, ime->bp_node, ((size_t)ime->bp_cap * sizeof *np));
            ime->alloc.free(ime->alloc.ctx, ime->bp_node);
        }
        if (ime->bp_class) {
            memcpy(cp, ime->bp_class, ime->bp_cap);
            ime->alloc.free(ime->alloc.ctx, ime->bp_class);
        }
        ime->bp_node = np;
        ime->bp_class = cp;
        ime->bp_cap = cap;
    }
    return true;
}

static bool ensure_pen(sgime_t *ime, uint32_t entry_need,
                       uint32_t unknown_need) {
    if ((!grow_array(ime, (void **)(&ime->pen_entry), (&ime->cap_pen_entry),
                     entry_need, sizeof *ime->pen_entry)))
        return false;
    if ((!grow_array(ime, (void **)(&ime->pen_unknown), (&ime->cap_pen_unknown),
                     unknown_need, sizeof *ime->pen_unknown)))
        return false;
    return true;
}

// UniDic の連接コストは文脈IDの bigram で、内容語どうしの並びを
// それほど嫌わない。IME では「名詞 名詞」「名詞 動詞」の間に助詞が
// 入る形を好むので、小さな規則を足す。
static bool node_surface_is(const sgime_t *ime, const sgime_node_t *n,
                            const char *s) {
    const size_t l = strlen(s);
    return (((n && (n->surface_len == l)) &&
             (memcmp((ime->node_surfaces.p + n->surface_off), s, l) == 0)));
}

static bool is_verbal_aux(const sgime_dict_t *d, const sgime_node_t *n) {
    static const char *const names[] = {
        "助動詞/助動詞-マス", "助動詞/助動詞-タ",   "助動詞/助動詞-ナイ",
        "助動詞/助動詞-タイ", "助動詞/助動詞-レル", "助動詞/助動詞-セル",
        "助動詞/助動詞-ヌ",   "助動詞/助動詞-ン",   "助動詞/助動詞-マイ",
        "助動詞/助動詞-ベキ", "助動詞/助動詞-マジ", "助動詞/助動詞-ダス",
    };
    for (size_t i = 0; (i < (sizeof names / sizeof names[0])); (i++))
        if (sgime_dict_class_is(d, n->class_id, names[i]))
            return true;
    return false;
}

static int rule_conn(const sgime_t *ime, const sgime_node_t *prev,
                     const sgime_node_t *curr) {
    if ((!curr))
        return 0;
    const sgime_dict_t *d = ime->dict;
    const uint16_t pk = ((prev ? sgime_dict_kind(d, prev->class_id) : 0));
    const uint16_t ck = sgime_dict_kind(d, curr->class_id);

    if (((pk & SGIME_KIND_SHUJOSHI) &&
         (ck & (((((SGIME_KIND_NOUN | SGIME_KIND_VERB) | SGIME_KIND_ADJ) |
                  SGIME_KIND_KEIYOUSHI) |
                 SGIME_KIND_PRONOUN) |
                SGIME_KIND_ADVERB))))
        return 5000; // 「ね」のあとに内容語が続くのは、ふつう文が切れる

    // 名詞に直接つくのは です・だ・らしい など。マス・タ・ナイ などは
    // 動詞の連用形につくので、名詞＋これらは不利にする。
    if ((pk & ((SGIME_KIND_NOUN | SGIME_KIND_PRONOUN) | SGIME_KIND_NUMERAL))) {
        if ((ck & SGIME_KIND_AUX)) {
            if (is_verbal_aux(d, curr))
                return 3000;
            if (node_surface_is(ime, curr, "す"))
                return 2500; // 方言のコピュラ
        }
        if ((ck & (SGIME_KIND_VERB | SGIME_KIND_ADJ)))
            return 2200;
    }
    if (((pk & (SGIME_KIND_VERB | SGIME_KIND_ADJ)) && (ck & SGIME_KIND_AUX)))
        return -1800;

    if ((pk & SGIME_KIND_PARTICLE)) {
        if (((ck & SGIME_KIND_AUX) && is_verbal_aux(d, curr)))
            return 3000;
        if (((((ck & ((SGIME_KIND_NOUN | SGIME_KIND_PRONOUN) |
                      SGIME_KIND_NUMERAL)) &&
               (!node_surface_is(ime, prev, "の"))) &&
              (!node_surface_is(ime, prev, "と"))) &&
             (!node_surface_is(ime, prev, "や"))))
            return 1200; // 「を下」「よ三枡」のような助詞＋名詞を抑える
    }

    if ((pk & ((SGIME_KIND_PUNCT | SGIME_KIND_PARTICLE) | SGIME_KIND_AUX))) {
        if (((pk & SGIME_KIND_AUX) &&
             (ck & (((SGIME_KIND_NOUN | SGIME_KIND_VERB) | SGIME_KIND_ADJ) |
                    SGIME_KIND_PRONOUN))))
            return 2500;
        return 0;
    }
    if (((pk & SGIME_KIND_KEIYOUSHI) && (ck & SGIME_KIND_AUX)))
        return -2200; // 好きです・静かです を助ける
    if ((pk & ((SGIME_KIND_ADJ | SGIME_KIND_ADVERB) | SGIME_KIND_RENTAISHI)))
        return 0;
    if ((ck & (((SGIME_KIND_PARTICLE | SGIME_KIND_AUX) | SGIME_KIND_PUNCT) |
               SGIME_KIND_SUFFIX)))
        return 0;
    if ((pk & (SGIME_KIND_CONJ | SGIME_KIND_INTERJ)))
        return 0;
    if (((pk & ((SGIME_KIND_NOUN | SGIME_KIND_PRONOUN) | SGIME_KIND_NUMERAL)) &&
         (ck & ((SGIME_KIND_NOUN | SGIME_KIND_PRONOUN) | SGIME_KIND_NUMERAL))))
        return 2200;
    if (((pk & ((SGIME_KIND_NOUN | SGIME_KIND_PRONOUN) | SGIME_KIND_NUMERAL)) &&
         (ck & ((SGIME_KIND_ADVERB | SGIME_KIND_CONJ) | SGIME_KIND_INTERJ))))
        return 1800;
    if (((pk & SGIME_KIND_VERB) &&
         (ck &
          ((SGIME_KIND_NOUN | SGIME_KIND_PRONOUN) | SGIME_KIND_NUMERAL)))) {
        if (sgime_dict_class_is(d, curr->class_id, "名詞/固有名詞"))
            return 4000;
        return 2000;
    }
    if (((pk & SGIME_KIND_VERB) && (ck & (SGIME_KIND_VERB | SGIME_KIND_ADJ))))
        return 1800;
    if (((pk & SGIME_KIND_VERB) &&
         (ck & ((SGIME_KIND_ADVERB | SGIME_KIND_CONJ) | SGIME_KIND_INTERJ))))
        return 1800;
    return 0;
}

static int16_t node_penalty(const sgime_t *ime, const sgime_node_t *n) {
    int32_t p = 0;
    if ((n->entry != SGIME_NO_ENTRY)) {
        for (uint32_t i = 0; (i < ime->n_pen_entry); (i++))
            if ((ime->pen_entry[i].entry == n->entry))
                p += ime->pen_entry[i].penalty;
    } else {
        for (uint32_t i = 0; (i < ime->n_pen_unknown); (i++))
            if (((ime->pen_unknown[i].start == n->start) &&
                 (ime->pen_unknown[i].end == n->end)))
                p += ime->pen_unknown[i].penalty;
    }
    if ((p > 16000))
        p = 16000;
    return (int16_t)p;
}

static void add_penalty(sgime_t *ime, const sgime_node_t *n, int16_t add) {
    if ((n->entry != SGIME_NO_ENTRY)) {
        for (uint32_t i = 0; (i < ime->n_pen_entry); (i++)) {
            if ((ime->pen_entry[i].entry == n->entry)) {
                int32_t v = ((ime->pen_entry[i].penalty + add));
                if ((v > 16000))
                    v = 16000;
                ime->pen_entry[i].penalty = (int16_t)v;
                return;
            }
        }
        if ((ime->n_pen_entry >= ime->cap_pen_entry))
            return;
        ime->pen_entry[ime->n_pen_entry].entry = n->entry;
        ime->pen_entry[ime->n_pen_entry].penalty = add;
        ime->n_pen_entry++;
    } else {
        for (uint32_t i = 0; (i < ime->n_pen_unknown); (i++)) {
            if (((ime->pen_unknown[i].start == n->start) &&
                 (ime->pen_unknown[i].end == n->end))) {
                int32_t v = ((ime->pen_unknown[i].penalty + add));
                if ((v > 16000))
                    v = 16000;
                ime->pen_unknown[i].penalty = (int16_t)v;
                return;
            }
        }
        if ((ime->n_pen_unknown >= ime->cap_pen_unknown))
            return;
        ime->pen_unknown[ime->n_pen_unknown].start = n->start;
        ime->pen_unknown[ime->n_pen_unknown].end = n->end;
        ime->pen_unknown[ime->n_pen_unknown].penalty = add;
        ime->n_pen_unknown++;
    }
}

static bool node_add(sgime_t *ime, uint32_t start, uint32_t end, uint32_t entry,
                     const char *surface, uint32_t slen, uint32_t reading_off,
                     uint32_t rlen, int16_t cost, uint8_t class_id,
                     uint8_t flags, uint64_t surface_hash, uint64_t word_hash) {
    if ((ime->n_nodes >= SGIME_MAX_NODES))
        return false;
    if ((!ensure_nodes(ime, (ime->n_nodes + 1))))
        return false;
    const uint32_t surface_off = (uint32_t)ime->node_surfaces.len;
    if ((!sgime_buf_append(ime, (&ime->node_surfaces), surface, slen)))
        return false;
    uint32_t idx = (ime->n_nodes++);
    sgime_node_t *n = (&ime->nodes[idx]);
    n->start = start;
    n->end = end;
    n->entry = entry;
    n->surface_off = surface_off;
    n->surface_len = slen;
    n->reading_off = reading_off;
    n->reading_len = rlen;
    n->cost = cost;
    n->class_id = class_id;
    n->flags = flags;
    n->surface_hash = surface_hash;
    n->word_hash = word_hash;
    n->unknown_id = idx;
    ime->node_next[idx] = ime->pos_head[start];
    ime->pos_head[start] = idx;
    return true;
}

static bool add_unknown(sgime_t *ime, uint32_t start, uint32_t end, int base,
                        int per, uint8_t flags) {
    uint32_t abs_start = ((ime->range_start + start));
    uint32_t abs_end = ((ime->range_start + end));
    const char *surface = ((ime->comp + ime->kana_off[abs_start]));
    uint32_t slen = ((ime->kana_off[abs_end] - ime->kana_off[abs_start]));
    const char *reading = ((ime->reading + ime->read_off[abs_start]));
    uint32_t rlen = ((ime->read_off[abs_end] - ime->read_off[abs_start]));
    uint32_t off = (uint32_t)ime->node_readings.len;
    if ((!sgime_buf_append(ime, (&ime->node_readings), reading, rlen)))
        return false;
    int cost = ((base + (per * (int)(end - start))));
    if ((cost > 32000))
        cost = 32000;
    uint64_t sh = sgime_surface_hash(surface, slen);
    uint64_t wh = sgime_word_hash(reading, rlen, surface, slen);
    return node_add(ime, start, end, SGIME_NO_ENTRY, surface, slen, off, rlen,
                    (int16_t)cost, ime->dict->unknown_class, flags, sh, wh);
}

// 学習の点で安くしてよい幅（かな 1 字あたり）。同じ読みのいちばん安い語
// （学習前）から測る。長い語ほど、よその文を割る害が少ないので広くする。
// 値は tests/bench_learn.c で決めた（docs/learning.md）
#define LEARN_GAIN_PER_KANA 1500

static int32_t node_learned(const sgime_t *ime, const sgime_node_t *n) {
    return sgime_learn_bonus(
        ime, n->flags, (ime->node_readings.p + n->reading_off), n->reading_len,
        (ime->node_surfaces.p + n->surface_off), n->surface_len, n->word_hash);
}

// pos から始まる節（first 以降）に、学習の点を効かせる（2026-12-11）。
// 学習は「同じ読みのどの語にするか」を覚えるものだが、点をそのまま引くと
// 「どこで区切るか」にも効く。「て」「が」「見」を覚えると「手紙」が
// 「て|が|見」になり、使うほど文の区切りが悪くなっていた。そこで
// 同じ範囲の語どうしの順は点のとおりにし、範囲全体として安くなる幅だけを
// LEARN_GAIN_PER_KANA x 字数 までに抑える
static void apply_learning(sgime_t *ime, uint32_t first, uint32_t pos) {
    int32_t *base = ime->span_base; // 学習前のいちばん安い点（字数ごと）
    int32_t *best = ime->span_best; // 学習後の。学習済みが無ければ INT32_MAX
    bool any = false;
    if ((!ime->learn.n_words))
        return;
    for (uint32_t i = 0; (i <= SGIME_MAX_INPUT); (i++))
        base[i] = ((best[i] = INT32_MAX));
    for (uint32_t i = first; (i < ime->n_nodes); (i++)) {
        const sgime_node_t *n = (&ime->nodes[i]);
        const uint32_t len = ((n->end - pos));
        const int32_t w = node_learned(ime, n);
        if ((n->cost < base[len]))
            base[len] = n->cost;
        if (((w != 0) && ((n->cost + w) < best[len])))
            best[len] = ((n->cost + w));
        any = ((any || (w != 0)));
    }
    if ((!any))
        return;
    for (uint32_t i = first; (i < ime->n_nodes); (i++)) {
        sgime_node_t *n = (&ime->nodes[i]);
        const uint32_t len = ((n->end - pos));
        if ((best[len] == INT32_MAX))
            continue;
        const int32_t w = node_learned(ime, n);
        const int32_t limit = ((base[len] - ((int32_t)len * LEARN_GAIN_PER_KANA)));
        int32_t c = ((n->cost + w));
        if ((w != 0))
            sgime_learn_note(ime, (ime->node_readings.p + n->reading_off),
                             n->reading_len, n->word_hash, n->cost);
        // 順を保ったまま、まとめて上へずらす。学習前より高くはしない
        if (((w < 0) && (best[len] < limit))) {
            c += ((limit - best[len]));
            if ((c > n->cost))
                c = n->cost;
        }
        n->cost = (int16_t)((c > 32000) ? 32000 : ((c < -32000) ? -32000 : c));
    }
}

int sgime_build_lattice(sgime_t *ime, uint32_t start, uint32_t length,
                        uint8_t bos_class, uint8_t eos_class) {
    (void)bos_class;
    (void)eos_class;
    if (((((!ime) || (!ime->dict)) || (length == 0)) ||
         (length > SGIME_MAX_INPUT)))
        return SGIME_ERR_ARGUMENT;
    if (((!ime->pos_head) || (!ensure_nodes(ime, 256))))
        return SGIME_ERR_MEMORY;
    ime->n_nodes = 0;
    ime->node_surfaces.len = 0;
    ime->node_readings.len = 0;
    ime->n_read_cache = 0;
    ime->range_start = start;
    for (uint32_t i = 0; (i <= length); (i++))
        ime->pos_head[i] = UINT32_MAX;

    const uint8_t *kana = ((ime->kana + start));
    for (uint32_t i = 0; (i < length);) {
        sgime_poll(ime);
        if ((kana[i] == 0)) {
            // かな以外（ASCII・数字・記号）は、続き全体を 1 語にする。
            uint32_t j = ((i + 1));
            while (((j < length) && (kana[j] == 0)))
                j++;
            if ((!add_unknown(ime, i, j, 10000, 500, SGIME_FLAG_CONTENT)))
                return SGIME_ERR_MEMORY;
            i = j;
            continue;
        }
        const uint32_t first = ime->n_nodes;
        uint32_t maxlen = ((length - i));
        if ((maxlen > MAX_DICT_LEN))
            maxlen = MAX_DICT_LEN;
        for (uint32_t len = 1; (len <= maxlen); (len++)) {
            if ((kana[((i + len) - 1)] == 0))
                break;
            uint32_t ent_start = 0, ent_count = 0;
            if ((!sgime_dict_find(ime->dict, (kana + i), len, (&ent_start),
                                  (&ent_count))))
                continue;
            // 同じ長さの項目は読みが同じなので、UTF-8 は 1 回だけ作る。
            char tmp[128];
            uint32_t bytes = 0;
            for (uint32_t q = 0; (q < len); (q++)) {
                uint32_t cp = sgime_kana_cp(kana[(i + q)]);
                if ((!cp))
                    continue;
                int w =
                    sgime_utf8_encode(cp, (tmp + bytes), (sizeof tmp - bytes));
                if ((w < 0))
                    break;
                bytes += (uint32_t)w;
            }
            uint32_t roff = (uint32_t)ime->node_readings.len;
            if ((!sgime_buf_append(ime, (&ime->node_readings), tmp, bytes)))
                return SGIME_ERR_MEMORY;
            for (uint32_t k = 0; (k < ent_count); (k++)) {
                sgime_entry_t e;
                if ((!sgime_dict_entry_at(ime->dict, (ent_start + k), (&e))))
                    continue;
                uint64_t sh = sgime_surface_hash(e.surface, e.surface_len);
                uint64_t wh =
                    sgime_word_hash(tmp, bytes, e.surface, e.surface_len);
                if ((!node_add(ime, i, (i + len), (ent_start + k), e.surface,
                               e.surface_len, roff, bytes, e.cost,
                               e.class_id, e.flags, sh, wh)))
                    return SGIME_ERR_MEMORY;
            }
        }
        // ユーザー辞書（編集画面から足した語）
        {
            uint32_t it = 0;
            const sgime_user_entry_t *u;
            while ((u = sgime_user_next(ime, (kana + i), (length - i),
                                        (&it)))) {
                // 節の上限に届くと変換そのものが失敗する。ユーザー辞書の語は
                // 上限の半分までにして、辞書の語の分を残す。
                if ((ime->n_nodes >= (SGIME_MAX_NODES / 2u)))
                    break;
                uint32_t len = u->kana_len;
                uint32_t roff = (uint32_t)ime->node_readings.len;
                if ((!sgime_buf_append(ime, (&ime->node_readings), u->reading,
                                       strlen(u->reading))))
                    return SGIME_ERR_MEMORY;
                uint64_t sh =
                    sgime_surface_hash(u->surface, strlen(u->surface));
                uint64_t wh = sgime_word_hash(u->reading, strlen(u->reading),
                                              u->surface, strlen(u->surface));
                if ((!node_add(ime, i, (i + len), SGIME_NO_ENTRY, u->surface,
                               (uint32_t)strlen(u->surface), roff,
                               (uint32_t)strlen(u->reading), u->cost,
                               u->class_id, SGIME_FLAG_CONTENT, sh, wh)))
                    return SGIME_ERR_MEMORY;
            }
        }
        for (uint32_t len = 1;
             ((len <= MAX_UNKNOWN_LEN) && ((i + len) <= length)); (len++)) {
            if ((kana[((i + len) - 1)] == 0))
                break;
            if ((!add_unknown(ime, i, (i + len), 16000, 1000,
                              SGIME_FLAG_CONTENT)))
                return SGIME_ERR_MEMORY;
        }
        apply_learning(ime, first, i);
        i++;
    }
    if ((ime->n_nodes == 0)) {
        if ((!add_unknown(ime, 0, length, 24000, 1000, SGIME_FLAG_CONTENT)))
            return SGIME_ERR_MEMORY;
    }
    ime->range_start = start;
    return SGIME_OK;
}

int sgime_viterbi(sgime_t *ime, uint32_t length, uint8_t bos_class,
                  uint8_t eos_class, int32_t *out_cost, int **out_path,
                  int *out_path_len) {
    if (((((!ime) || (!ime->dict)) || (length == 0)) ||
         (length > SGIME_MAX_INPUT)))
        return SGIME_ERR_ARGUMENT;
    if (((!ensure_vp(ime, length)) || (!ensure_bp(ime, ime->n_nodes))))
        return SGIME_ERR_MEMORY;

    uint32_t nc = ((ime->dict->n_classes + 2));
    uint32_t bos_idx =
        (((bos_class == SGIME_BOS_CLASS) ? ime->dict->n_classes : bos_class));
    uint32_t eos_idx =
        (((eos_class == SGIME_EOS_CLASS) ? (ime->dict->n_classes + 1)
                                         : eos_class));
    if (((bos_idx >= nc) || (eos_idx >= nc)))
        return SGIME_ERR_ARGUMENT;
    uint32_t total_cells = (((length + 1) * nc));
    for (uint32_t i = 0; (i < total_cells); (i++)) {
        ime->vp_cost[i] = INF_COST;
        ime->vp_node[i] = -1;
        ime->vp_surf[i] = 0;
    }
    ime->vp_cost[bos_idx] = 0;
    memset(ime->vp_active_n, 0, ((size_t)(length + 1) * sizeof(uint16_t)));
    ime->vp_active[(0 * nc)] = (uint8_t)bos_idx;
    ime->vp_active_n[0] = 1;

    for (uint32_t pos = 0; (pos < length); (pos++)) {
        sgime_poll(ime);
        for (uint32_t ni = ime->pos_head[pos]; (ni != UINT32_MAX);
             (ni = ime->node_next[ni])) {
            const sgime_node_t *n = (&ime->nodes[ni]);
            int32_t best = INF_COST;
            int bestc = -1;
            int best_node = -1;
            uint16_t an = ime->vp_active_n[pos];
            for (uint16_t ai = 0; (ai < an); (ai++)) {
                uint32_t c = ime->vp_active[((pos * nc) + ai)];
                int32_t base = ime->vp_cost[((pos * nc) + c)];
                if ((base == INF_COST))
                    continue;
                int32_t v;
                if ((c == bos_idx)) {
                    v = base;
                } else {
                    int conn =
                        sgime_dict_conn(ime->dict, (uint8_t)c, n->class_id);
                    int bb = sgime_learn_bigram_bonus_hash(
                        ime, ime->vp_surf[((pos * nc) + c)], n->surface_hash);
                    int32_t pnode = ime->vp_node[((pos * nc) + c)];
                    const sgime_node_t *prev = ((
                        (pnode >= 0) ? (&ime->nodes[(uint32_t)pnode]) : NULL));
                    v = ((((base + conn) + bb) + rule_conn(ime, prev, n)));
                }
                if ((v < best)) {
                    best = v;
                    bestc = (int)c;
                    best_node = ime->vp_node[((pos * nc) + c)];
                }
            }
            if ((bestc < 0))
                continue;
            int32_t total = (((best + n->cost) + node_penalty(ime, n)));
            uint32_t eidx = (((n->end * nc) + n->class_id));
            if ((ime->vp_cost[eidx] == INF_COST)) {
                uint16_t cnt = ime->vp_active_n[n->end];
                if ((cnt < nc)) {
                    ime->vp_active[((n->end * nc) + cnt)] = n->class_id;
                    ime->vp_active_n[n->end] = (uint16_t)(cnt + 1);
                }
            }
            if ((total < ime->vp_cost[eidx])) {
                ime->vp_cost[eidx] = total;
                ime->vp_node[eidx] = (int32_t)ni;
                ime->vp_surf[eidx] = n->surface_hash;
                ime->bp_node[ni] = best_node;
                ime->bp_class[ni] = (uint8_t)bestc;
            }
        }
    }

    int32_t best = INF_COST;
    int bestc = -1;
    uint16_t an = ime->vp_active_n[length];
    for (uint16_t ai = 0; (ai < an); (ai++)) {
        uint32_t c = ime->vp_active[((length * nc) + ai)];
        int32_t base = ime->vp_cost[((length * nc) + c)];
        if ((base == INF_COST))
            continue;
        int conn = (((eos_class == SGIME_EOS_CLASS)
                         ? 0
                         : sgime_dict_conn(ime->dict, (uint8_t)c, eos_class)));
        uint16_t kind = sgime_dict_kind(ime->dict, (uint8_t)c);
        int tail =
            (((kind & (SGIME_KIND_PREFIX | SGIME_KIND_SUFFIX)) ? 2000 : 0));
        int32_t last = ime->vp_node[((length * nc) + c)];
        if (((last >= 0) &&
             sgime_dict_class_is(ime->dict, ime->nodes[(uint32_t)last].class_id,
                                 "名詞/固有名詞")))
            tail += 1500; // 文末の固有名詞（食べ益田）を抑える
        int32_t v = (((base + conn) + tail));
        if ((v < best)) {
            best = v;
            bestc = (int)c;
        }
    }
    if ((bestc < 0))
        return SGIME_ERR_STATE;

    if ((!grow_array(ime, (void **)(&ime->path), (&ime->path_cap), (length + 1),
                     sizeof *ime->path)))
        return SGIME_ERR_MEMORY;
    int32_t n = ime->vp_node[((length * nc) + (uint32_t)bestc)];
    int plen = 0;
    while (((n >= 0) && (plen < (int)length))) {
        ime->path[(plen++)] = (uint32_t)n;
        n = ime->bp_node[n];
    }
    for (int i = 0; (i < (plen / 2)); (i++)) {
        uint32_t tmp = ime->path[i];
        ime->path[i] = ime->path[((plen - 1) - i)];
        ime->path[((plen - 1) - i)] = tmp;
    }
    *out_cost = best;
    *out_path = (int *)ime->path;
    *out_path_len = plen;
    return SGIME_OK;
}

static sgime_cand_t *cand_from_path(sgime_t *ime, const int *path, int plen,
                                    uint32_t range_start, int32_t cost) {
    sgime_cand_t *c = sgime_cand_new(ime, (uint32_t)plen);
    if ((!c))
        return NULL;
    for (int i = 0; (i < plen); (i++)) {
        const sgime_node_t *n = (&ime->nodes[(uint32_t)path[i]]);
        const char *reading = ((ime->node_readings.p + n->reading_off));
        const char *surface = ((ime->node_surfaces.p + n->surface_off));
        if ((!sgime_cand_add_word(ime, c, surface, n->surface_len, reading,
                                  n->reading_len, (range_start + n->start),
                                  (range_start + n->end), n->class_id, n->flags,
                                  n->cost))) {
            sgime_cand_free(ime, c);
            return NULL;
        }
    }
    c->cost = cost;
    sgime_cand_finish(ime, c);
    return c;
}

int sgime_convert_range(sgime_t *ime, uint32_t start, uint32_t length,
                        uint8_t bos_class, uint8_t eos_class,
                        sgime_cand_t ***out, uint16_t *out_n, uint16_t max) {
    if ((((((!ime) || (!out)) || (!out_n)) || (length == 0)) ||
         (length > SGIME_MAX_INPUT)))
        return SGIME_ERR_ARGUMENT;
    if ((max == 0))
        max = 16;
    sgime_cand_t **arr = (sgime_cand_t **)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)max * sizeof *arr));
    if ((!arr))
        return SGIME_ERR_MEMORY;
    uint16_t count = 0;
    ime->n_pen_entry = 0;
    ime->n_pen_unknown = 0;
    int r = sgime_build_lattice(ime, start, length, bos_class, eos_class);
    if ((r != SGIME_OK)) {
        ime->alloc.free(ime->alloc.ctx, arr);
        return r;
    }

    for (uint32_t attempt = 0;
         ((attempt < ((uint32_t)max * 4u)) && (count < max)); (attempt++)) {
        int32_t cost = 0;
        int *path = NULL;
        int plen = 0;
        r = sgime_viterbi(ime, length, bos_class, eos_class, (&cost), (&path),
                          (&plen));
        if ((r != SGIME_OK))
            break;
        sgime_cand_t *c = cand_from_path(ime, path, plen, start, cost);
        if ((!c)) {
            break;
        }
        bool dup = false;
        for (uint16_t i = 0; (i < count); (i++)) {
            if (((arr[i]->surface_len == c->surface_len) &&
                 (memcmp(arr[i]->surface, c->surface, c->surface_len) == 0))) {
                dup = true;
                break;
            }
        }
        if ((!dup)) {
            arr[(count++)] = c;
        } else {
            sgime_cand_free(ime, c);
        }
        // 次の候補は、いまの道の語を少し不利にして探す。
        for (int i = 0; (i < plen); (i++)) {
            const sgime_node_t *n = (&ime->nodes[(uint32_t)path[i]]);
            if ((!ensure_pen(ime, (ime->n_pen_entry + 1),
                             (ime->n_pen_unknown + 1)))) {
                r = SGIME_ERR_MEMORY;
                break;
            }
            add_penalty(ime, n, ((n->entry != SGIME_NO_ENTRY) ? 1800 : 1200));
        }
        if ((r != SGIME_OK))
            break;
    }

    if ((count == 0)) {
        // 何も作れなくても、入力そのものを 1 語として返す。
        sgime_cand_t *c = sgime_cand_new(ime, 1);
        if (c) {
            const char *surface = ((ime->comp + ime->kana_off[start]));
            uint32_t slen =
                ((ime->kana_off[(start + length)] - ime->kana_off[start]));
            const char *reading = ((ime->reading + ime->read_off[start]));
            uint32_t rlen =
                ((ime->read_off[(start + length)] - ime->read_off[start]));
            if (sgime_cand_add_word(ime, c, surface, slen, reading, rlen, start,
                                    (start + length), ime->dict->unknown_class,
                                    SGIME_FLAG_CONTENT, 20000)) {
                c->cost = 20000;
                sgime_cand_finish(ime, c);
                arr[(count++)] = c;
            } else {
                sgime_cand_free(ime, c);
            }
        }
    }
    *out = arr;
    *out_n = count;
    return (((count > 0) ? SGIME_OK : SGIME_ERR_STATE));
}
