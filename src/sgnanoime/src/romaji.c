// ローマ字 → かな。長いものから一致させ、続きがあり得る間は待つ。
// sgnano のキーボードは ASCII を出すので、ここでかなに直す。
#include "sgime_internal.h"

typedef struct {
    const char *roma;
    const char *kana;
} romaji_entry_t;

static const romaji_entry_t table[] = {
    // 母音
    {"a", "あ"},
    {"i", "い"},
    {"u", "う"},
    {"e", "え"},
    {"o", "お"},
    // か行
    {"ka", "か"},
    {"ki", "き"},
    {"ku", "く"},
    {"ke", "け"},
    {"ko", "こ"},
    {"kya", "きゃ"},
    {"kyu", "きゅ"},
    {"kyo", "きょ"},
    {"kwa", "くぁ"},
    // さ行
    {"sa", "さ"},
    {"si", "し"},
    {"shi", "し"},
    {"su", "す"},
    {"se", "せ"},
    {"so", "そ"},
    {"sya", "しゃ"},
    {"syu", "しゅ"},
    {"syo", "しょ"},
    {"sha", "しゃ"},
    {"shu", "しゅ"},
    {"sho", "しょ"},
    {"she", "しぇ"},
    // た行
    {"ta", "た"},
    {"ti", "ち"},
    {"chi", "ち"},
    {"tu", "つ"},
    {"tsu", "つ"},
    {"te", "て"},
    {"to", "と"},
    {"tya", "ちゃ"},
    {"tyu", "ちゅ"},
    {"tyo", "ちょ"},
    {"cha", "ちゃ"},
    {"chu", "ちゅ"},
    {"cho", "ちょ"},
    {"thi", "てぃ"},
    {"thu", "てゅ"},
    {"the", "てぇ"},
    {"tho", "てょ"},
    {"tsa", "つぁ"},
    {"tsi", "つぃ"},
    {"tse", "つぇ"},
    {"tso", "つぉ"},
    // な行
    {"na", "な"},
    {"ni", "に"},
    {"nu", "ぬ"},
    {"ne", "ね"},
    {"no", "の"},
    {"nya", "にゃ"},
    {"nyu", "にゅ"},
    {"nyo", "にょ"},
    // は行
    {"ha", "は"},
    {"hi", "ひ"},
    {"hu", "ふ"},
    {"fu", "ふ"},
    {"he", "へ"},
    {"ho", "ほ"},
    {"hya", "ひゃ"},
    {"hyu", "ひゅ"},
    {"hyo", "ひょ"},
    {"fa", "ふぁ"},
    {"fi", "ふぃ"},
    {"fe", "ふぇ"},
    {"fo", "ふぉ"},
    // ま行
    {"ma", "ま"},
    {"mi", "み"},
    {"mu", "む"},
    {"me", "め"},
    {"mo", "も"},
    {"mya", "みゃ"},
    {"myu", "みゅ"},
    {"myo", "みょ"},
    // や行
    {"ya", "や"},
    {"yu", "ゆ"},
    {"yo", "よ"},
    {"ye", "いぇ"},
    // ら行
    {"ra", "ら"},
    {"ri", "り"},
    {"ru", "る"},
    {"re", "れ"},
    {"ro", "ろ"},
    {"rya", "りゃ"},
    {"ryu", "りゅ"},
    {"ryo", "りょ"},
    // わ行
    {"wa", "わ"},
    {"wi", "ゐ"},
    {"we", "ゑ"},
    {"wo", "を"},
    {"wyi", "ゐ"},
    {"wye", "ゑ"},
    // が行
    {"ga", "が"},
    {"gi", "ぎ"},
    {"gu", "ぐ"},
    {"ge", "げ"},
    {"go", "ご"},
    {"gya", "ぎゃ"},
    {"gyu", "ぎゅ"},
    {"gyo", "ぎょ"},
    {"gwa", "ぐぁ"},
    // ざ行
    {"za", "ざ"},
    {"zi", "じ"},
    {"zu", "ず"},
    {"ze", "ぜ"},
    {"zo", "ぞ"},
    {"zya", "じゃ"},
    {"zyu", "じゅ"},
    {"zyo", "じょ"},
    {"ja", "じゃ"},
    {"ji", "じ"},
    {"ju", "じゅ"},
    {"jo", "じょ"},
    {"je", "じぇ"},
    {"jya", "じゃ"},
    {"jyu", "じゅ"},
    {"jyo", "じょ"},
    // だ行
    {"da", "だ"},
    {"di", "ぢ"},
    {"du", "づ"},
    {"de", "で"},
    {"do", "ど"},
    {"dya", "ぢゃ"},
    {"dyu", "ぢゅ"},
    {"dyo", "ぢょ"},
    // ば行
    {"ba", "ば"},
    {"bi", "び"},
    {"bu", "ぶ"},
    {"be", "べ"},
    {"bo", "ぼ"},
    {"bya", "びゃ"},
    {"byu", "びゅ"},
    {"byo", "びょ"},
    // ぱ行
    {"pa", "ぱ"},
    {"pi", "ぴ"},
    {"pu", "ぷ"},
    {"pe", "ぺ"},
    {"po", "ぽ"},
    {"pya", "ぴゃ"},
    {"pyu", "ぴゅ"},
    {"pyo", "ぴょ"},
    // ゔ
    {"va", "ゔぁ"},
    {"vi", "ゔぃ"},
    {"vu", "ゔ"},
    {"ve", "ゔぇ"},
    {"vo", "ゔぉ"},
    // 小書き
    {"xya", "ゃ"},
    {"xyu", "ゅ"},
    {"xyo", "ょ"},
    {"xa", "ぁ"},
    {"xi", "ぃ"},
    {"xu", "ぅ"},
    {"xe", "ぇ"},
    {"xo", "ぉ"},
    {"xtu", "っ"},
    {"xtsu", "っ"},
    {"ltu", "っ"},
    {"ltsu", "っ"},
    {"xka", "ゕ"},
    {"xke", "ゖ"},
    {"xwa", "ゎ"},
    {"lya", "ゃ"},
    {"lyu", "ゅ"},
    {"lyo", "ょ"},
    {"la", "ぁ"},
    {"li", "ぃ"},
    {"lu", "ぅ"},
    {"le", "ぇ"},
    {"lo", "ぉ"},
    // ん
    {"nn", "ん"},
    {"n'", "ん"},
    {"n", "ん"},
    // 記号
    {".", "。"},
    {",", "、"},
    {"?", "？"},
    {"!", "！"},
    {"[", "「"},
    {"]", "」"},
    {"(", "（"},
    {")", "）"},
    {"-", "ー"},
    {"/", "・"},
    {"~", "〜"},
};

static bool is_consonant(char c) {
    return (((((((c >= 'b') && (c <= 'z')) && (c != 'e')) && (c != 'i')) &&
              (c != 'o')) &&
             (c != 'u')));
}

static bool table_prefix(const char *s, size_t n) {
    for (size_t i = 0; (i < (sizeof table / sizeof table[0])); (i++)) {
        size_t l = strlen(table[i].roma);
        if (((l > n) && (memcmp(table[i].roma, s, n) == 0)))
            return true;
    }
    return false;
}

static void roma_consume(sgime_t *ime, size_t n) {
    if ((n >= ime->roma_len)) {
        ime->roma_len = 0;
    } else {
        memmove(ime->roma, (ime->roma + n), (ime->roma_len - n));
        ime->roma_len -= (uint8_t)n;
    }
    ime->roma[ime->roma_len] = '\0';
}

static int roma_process(sgime_t *ime, bool force) {
    while (ime->roma_len) {
        size_t n = ime->roma_len;
        const char *best = NULL;
        size_t best_len = 0;
        for (size_t i = 0; (i < (sizeof table / sizeof table[0])); (i++)) {
            size_t l = strlen(table[i].roma);
            if ((((l <= n) && (l > best_len)) &&
                 (memcmp(table[i].roma, ime->roma, l) == 0))) {
                best = table[i].kana;
                best_len = l;
            }
        }
        bool pending_is_prefix = table_prefix(ime->roma, n);
        if ((best && ((!pending_is_prefix) || force))) {
            if ((!sgime_comp_append_utf8(ime, best, strlen(best))))
                return -1;
            roma_consume(ime, best_len);
            continue;
        }
        if ((pending_is_prefix && (!force)))
            return 0;
        // 同じ子音の重なりは「っ」
        if (((((n >= 2) && (ime->roma[0] == ime->roma[1])) &&
              is_consonant(ime->roma[0])) &&
             (ime->roma[0] != 'n'))) {
            if ((!sgime_comp_append_utf8(ime, "っ", 3)))
                return -1;
            roma_consume(ime, 1);
            continue;
        }
        // かなにならない文字は、そのまま組成に入れる（ASCII）。
        uint32_t cp = (uint8_t)ime->roma[0];
        if ((!sgime_comp_append_cp(ime, cp, false)))
            return -1;
        roma_consume(ime, 1);
    }
    return 0;
}

void sgime_romaji_reset(sgime_t *ime) {
    ime->roma_len = 0;
    ime->roma[0] = '\0';
}

int sgime_romaji_feed(sgime_t *ime, uint32_t ch) {
    if (((ch >= 'A') && (ch <= 'Z')))
        ch = (((ch - 'A') + 'a'));
    if (((ch < 0x20) || (ch > 0x7E)))
        return -1;
    if ((((size_t)ime->roma_len + 1) >= sizeof ime->roma)) {
        if ((sgime_romaji_flush(ime) != 0))
            return -1;
    }
    ime->roma[(ime->roma_len++)] = (char)ch;
    ime->roma[ime->roma_len] = '\0';
    return roma_process(ime, false);
}

int sgime_romaji_flush(sgime_t *ime) {
    return roma_process(ime, true);
}
