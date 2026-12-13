// 学習の効き方を測る（2026-12-11）。合否は付けず、数字だけを出す。
//   bench_learn data/sgnanoime.dic [読みの数]
// 1. 同じ読みの 2 語を交互に選び、選んだ語が次の先頭に来た割合
// 2. 短い文を覚えさせたあと、1 語で出ていた読みが割れる割合
#include "sgime_internal.h"
#include <stdio.h>
#include <stdlib.h>

static sgime_t *new_ime(const sgime_dict_t *d) {
    sgime_config_t cfg = {0};
    cfg.dict = (sgime_dict_t *)d;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime))
        exit(1);
    sgime_set_preview(ime, true); // 実機と同じ
    return ime;
}

static bool top_is(sgime_t *ime, const char *yomi, const char *want) {
    sgime_set_composition(ime, yomi);
    if ((sgime_convert(ime) <= 0))
        return false;
    const char *s = sgime_candidate(ime, 0);
    return ((s && (strcmp(s, want) == 0)));
}

// 文節の候補の窓から want を選んで確定する（実機と同じ道）
static bool choose(sgime_t *ime, const char *yomi, const char *want) {
    sgime_set_composition(ime, yomi);
    if ((sgime_convert(ime) <= 0))
        return false;
    sgime_bunsetsu_select_index(ime, 0);
    // 割れていたら、右端を伸ばして 1 文節にする（Shift+→）
    for (int i = 0; ((i < 32) && (sgime_bunsetsu_count(ime, 0) > 1)); (i++))
        sgime_bunsetsu_resize(ime, 1);
    int n = sgime_convert_bunsetsu(ime, 0, 0);
    for (int i = 0; (i < n); (i++)) {
        if ((strcmp(sgime_bunsetsu_candidate(ime, i), want) == 0)) {
            sgime_bunsetsu_select(ime, i);
            return ((sgime_commit(ime, -1) == SGIME_OK));
        }
    }
    sgime_reset(ime);
    return false;
}

typedef struct {
    char yomi[64];
    char s[2][64];
    int cost[2];
} pair_t;

static unsigned collect_pairs(const sgime_dict_t *d, pair_t *out,
                              unsigned max) {
    unsigned n = 0;
    const uint32_t step = 37; // 辞書の全体から散らして取る
    for (uint32_t i = 0; ((i < d->n_readings) && (n < max)); (i += step)) {
        sgime_reading_t r;
        if ((((!sgime_dict_reading_at(d, i, (&r))) || (r.len < 2)) ||
             (r.len > 5)))
            continue;
        pair_t p;
        memset((&p), 0, sizeof p);
        if ((!sgime_kana_to_utf8(r.text, r.len, p.yomi, sizeof p.yomi)))
            continue;
        unsigned k = 0;
        for (uint32_t e = 0; ((e < r.count) && (k < 2)); (e++)) {
            sgime_entry_t en;
            if ((((!sgime_dict_entry_at(d, (r.start + e), (&en))) ||
                 (!(en.flags & SGIME_FLAG_CONTENT))) ||
                 (en.surface_len >= sizeof p.s[0])))
                continue;
            char t[64];
            memcpy(t, en.surface, en.surface_len);
            t[en.surface_len] = '\0';
            if (((strcmp(t, p.yomi) == 0) ||
                 ((k == 1) && (strcmp(t, p.s[0]) == 0))))
                continue;
            strcpy(p.s[k], t);
            p.cost[k] = en.cost;
            k++;
        }
        if ((k == 2))
            out[(n++)] = p;
    }
    return n;
}

static void bench_pairs(const sgime_dict_t *d, unsigned max) {
    static const char seq[] = "ABAABBABAB"; // 10 回
    pair_t *p = calloc(max, sizeof *p);
    const unsigned n = collect_pairs(d, p, max);
    unsigned hit = 0, all = 0, used = 0, bad = 0;
    unsigned late_hit = 0, late_all = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        sgime_t *ime = new_ime(d);
        bool ok = true;
        unsigned h = 0, lh = 0;
        for (unsigned k = 0; (seq[k] && ok); (k++)) {
            const char *w = p[i].s[(seq[k] - 'A')];
            ok = choose(ime, p[i].yomi, w);
            if ((ok && top_is(ime, p[i].yomi, w))) {
                h++;
                lh += (((k >= 5) ? 1u : 0u));
            }
            sgime_reset(ime);
        }
        if (ok) {
            used++;
            hit += h;
            all += 10;
            late_hit += lh;
            late_all += 5;
            bad += (((h < 10) ? 1u : 0u));
        }
        sgime_destroy(ime);
    }
    printf("pairs: %u readings, top after choosing %u/%u (%.1f%%), "
           "last five %u/%u (%.1f%%), readings with a miss %u\n",
           used, hit, all, ((100.0 * hit) / (all ? all : 1)), late_hit,
           late_all, ((100.0 * late_hit) / (late_all ? late_all : 1)), bad);
    free(p);
}

static void bench_kisha(const sgime_dict_t *d) {
    static const char seq[] = "ABAABAABBA";
    const char *w[2] = {"貴社", "記者"};
    sgime_t *ime = new_ime(d);
    unsigned hit = 0;
    for (unsigned k = 0; seq[k]; (k++)) {
        choose(ime, "きしゃ", w[(seq[k] - 'A')]);
        hit += ((top_is(ime, "きしゃ", w[(seq[k] - 'A')]) ? 1u : 0u));
        sgime_reset(ime);
    }
    printf("kisha: %u/10\n", hit);
    sgime_destroy(ime);
}

static const char *const SENTENCE[] = {
    "わたしはがっこうにいきます",     "きょうはてんきがいいです",
    "あしたのごごにかいぎがあります", "かいしゃまででんしゃでいきます",
    "ともだちとえいがをみました",     "このほんはとてもおもしろい",
    "でんわばんごうをおしえてください"};

static void bench_split(const sgime_dict_t *d, unsigned max) {
    typedef struct {
        char yomi[64];
        char top[64];
    } one_t;
    one_t *o = calloc(max, sizeof *o);
    unsigned n = 0;
    sgime_t *ime = new_ime(d);
    for (uint32_t i = 0; ((i < d->n_readings) && (n < max)); (i += 13)) {
        sgime_reading_t r;
        sgime_entry_t en;
        if ((((((!sgime_dict_reading_at(d, i, (&r))) || (r.len < 2)) ||
             (r.len > 5)) || (!sgime_dict_entry_at(d, r.start, (&en)))) ||
             (en.cost > 9000)))
            continue;
        sgime_kana_to_utf8(r.text, r.len, o[n].yomi, sizeof o[n].yomi);
        sgime_set_composition(ime, o[n].yomi);
        if (((sgime_convert(ime) > 0) && (ime->cands[0]->n_words == 1))) {
            snprintf(o[n].top, sizeof o[n].top, "%s", sgime_candidate(ime, 0));
            n++;
        }
        sgime_reset(ime);
    }
    for (unsigned round = 0; (round < 2); (round++)) {
        for (unsigned i = 0; (i < (sizeof SENTENCE / sizeof SENTENCE[0]));
             (i++)) {
            sgime_set_composition(ime, SENTENCE[i]);
            sgime_convert(ime);
            if ((round == 1))
                printf("  %s\n", sgime_candidate(ime, 0));
            sgime_commit(ime, -1);
        }
    }
    sgime_user_clear(ime); // 複合語を除き、語の重みだけを見る
    unsigned split = 0, shown = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        sgime_set_composition(ime, o[i].yomi);
        if (((sgime_convert(ime) > 0) && (ime->cands[0]->n_words > 1))) {
            split++;
            if ((shown < 12)) {
                printf("  split: %s %s -> %s\n", o[i].yomi, o[i].top,
                       sgime_candidate(ime, 0));
                shown++;
            }
        }
        sgime_reset(ime);
    }
    printf("split: %u/%u (%.1f%%)\n", split, n,
           ((100.0 * split) / (n ? n : 1)));
    sgime_destroy(ime);
    free(o);
}

// 文節ごとに「読み:表記」で書いた文。TRAIN は正しく直して確定し、TEST は
// 直さずに変換した結果だけを見る
static const char *const TRAIN[] = {
    "わたしは:私は かいしゃで:会社で はたらいています:働いています",
    "あしたの:明日の ごごに:午後に かいぎが:会議が あります:あります",
    "ともだちと:友達と えいがを:映画を みました:見ました",
    "えきまで:駅まで じてんしゃで:自転車で いきます:行きます",
    "あたらしい:新しい しごとを:仕事を はじめました:始めました",
    "せんせいに:先生に てがみを:手紙を かきました:書きました",
    "としょかんで:図書館で ほんを:本を かりました:借りました",
    "きのうは:昨日は あめが:雨が ふりました:降りました",
    "かぞくと:家族と りょこうに:旅行に いきたいです:行きたいです",
    "でんわで:電話で じかんを:時間を かくにんします:確認します",
    "この:この もんだいは:問題は むずかしいです:難しいです",
    "がくせいから:学生から しつもんが:質問が ありました:ありました"};
static const char *const TEST[] = {
    "わたしは:私は としょかんに:図書館に いきます:行きます",
    "かいぎの:会議の しりょうを:資料を つくります:作ります",
    "かいしゃまで:会社まで でんしゃで:電車で いきます:行きます",
    "ともだちに:友達に でんわを:電話を かけました:掛けました",
    "えいがは:映画は とても:とても おもしろいです:面白いです",
    "せんせいは:先生は がっこうに:学校に います:居ます",
    "あめの:雨の ひは:日は いえで:家で ほんを:本を よみます:読みます",
    "あたらしい:新しい くるまが:車が ほしいです:欲しいです",
    "しごとが:仕事が おわったら:終わったら れんらくします:連絡します",
    "かぞくの:家族の しゃしんを:写真を みせました:見せました",
    "てがみには:手紙には しゃしんが:写真が はいっていました:入っていました",
    "あさから:朝から あめが:雨が ふっています:降っています",
    "じかんが:時間が ないので:無いので いそぎます:急ぎます",
    "もんだいを:問題を かいけつします:解決します",
    "にほんごの:日本語の べんきょうを:勉強を しています:しています",
    "でぱーとで:デパートで ふくを:服を かいました:買いました",
    "りょこうの:旅行の けいかくを:計画を たてます:立てます",
    "がくせいは:学生は きょうしつに:教室に はいります:入ります",
    "みなさんの:皆さんの いけんを:意見を きかせてください:聞かせてください",
    "はるに:春に なると:なると さくらが:桜が さきます:咲きます",
    "でんしゃが:電車が おくれています:遅れています",
    "えきの:駅の まえで:前で まっています:待っています",
    "きのうの:昨日の よるは:夜は さむかったです:寒かったです",
    "へやを:部屋を きれいに:きれいに かたづけました:片付けました",
    "まいにち:毎日 にほんごを:日本語を れんしゅうします:練習します",
    "いぬと:犬と こうえんを:公園を さんぽします:散歩します",
    "ばんごはんは:晩ご飯は さかなを:魚を たべました:食べました",
    "でんきを:電気を けしてください:消してください",
    "ちちは:父は ぎんこうで:銀行で はたらいています:働いています",
    "がいこくへ:外国へ いったことが:行ったことが ありません:ありません",
    "すいようびに:水曜日に しけんが:試験が あります:あります",
    "この:この みちを:道を まっすぐ:まっすぐ すすみます:進みます",
    "おんがくを:音楽を ききながら:聞きながら べんきょうします:勉強します",
    "やまの:山の うえから:上から うみが:海が みえます:見えます",
    "くすりを:薬を のんで:飲んで やすみます:休みます",
    "しゅうまつは:週末は いえに:家に かえります:帰ります",
    "あたらしい:新しい ほうほうを:方法を ためします:試します",
    "みずを:水を いっぱい:一杯 のみました:飲みました",
    "しんぶんを:新聞を よむ:読む じかんが:時間が ありません:ありません",
    "こどもたちは:子供たちは げんきに:元気に あそんでいます:遊んでいます"};

// 文を、読みだけ・表記だけにつなぐ（文節 i だけなら only = i、全部なら -1）
static unsigned join(const char *src, int only, char *yomi, char *want) {
    unsigned n = 0;
    bool in_want = false;
    for (const char *p = src; (*p); (p++)) {
        if (((*p) == ':')) {
            in_want = true;
        } else if (((*p) == ' ')) {
            in_want = false;
            n++;
        } else if (((only < 0) || (n == (unsigned)only))) {
            if (in_want)
                *(want++) = (*p);
            else
                *(yomi++) = (*p);
        }
    }
    *yomi = '\0';
    *want = '\0';
    return ((n + 1u));
}

static unsigned test_sentences(sgime_t *ime, const char *const *v, unsigned n,
                               bool show) {
    unsigned good = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        char yomi[256], want[256];
        join(v[i], -1, yomi, want);
        sgime_set_composition(ime, yomi);
        const char *s =
            (((sgime_convert(ime) > 0) ? sgime_candidate(ime, 0) : ""));
        if ((strcmp(s, want) == 0))
            good++;
        else if (show)
            printf("  %s: %s\n", want, s);
        sgime_reset(ime);
    }
    return good;
}

static void bench_sentences(const sgime_dict_t *d) {
    const unsigned nt = ((sizeof TRAIN / sizeof TRAIN[0]));
    const unsigned ns = ((sizeof TEST / sizeof TEST[0]));
    sgime_t *ime = new_ime(d);
    const unsigned t0 = test_sentences(ime, TRAIN, nt, false);
    const unsigned s0 = test_sentences(ime, TEST, ns, false);
    unsigned miss = 0;
    for (unsigned round = 0; (round < 3); (round++)) {
        for (unsigned i = 0; (i < nt); (i++)) {
            char yomi[256], want[256];
            const unsigned k = join(TRAIN[i], 0, yomi, want);
            for (unsigned b = 0; (b < k); (b++)) {
                join(TRAIN[i], (int)b, yomi, want);
                const bool ok = choose(ime, yomi, want);
                miss += ((ok ? 0u : 1u));
                if (((!ok) && (round == 0)))
                    printf("  not found: %s %s\n", yomi, want);
            }
        }
    }
    sgime_user_clear(ime);
    const unsigned t1 = test_sentences(ime, TRAIN, nt, true);
    const unsigned s1 = test_sentences(ime, TEST, ns, true);
    printf("sentences: trained %u -> %u/%u, new %u -> %u/%u "
           "(chunks not found %u)\n",
           t0, t1, nt, s0, s1, ns, miss);
    sgime_destroy(ime);
}

int main(int argc, char **argv) {
    if ((argc < 2))
        return 1;
    const unsigned max = (((argc > 2) ? (unsigned)atoi(argv[2]) : 400u));
    FILE *f = fopen(argv[1], "rb");
    if ((!f))
        return 1;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    rewind(f);
    void *image = malloc((size_t)size);
    if (((!image) || (fread(image, 1, (size_t)size, f) != (size_t)size)))
        return 1;
    fclose(f);
    sgime_dict_t *d = sgime_dict_open_memory(image, (size_t)size, NULL);
    if ((!d))
        return 1;
    bench_kisha(d);
    bench_sentences(d);
    if ((max == 0))
        return 0;
    bench_pairs(d, max);
    bench_split(d, (max * 8u));
    sgime_dict_close(d);
    free(image);
    return 0;
}
