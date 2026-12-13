// libsgnanoime の内部の形。公開の口は include/sgnanoime.h。
#ifndef SGIME_INTERNAL_H
#define SGIME_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "sgnanoime.h"

#define SGIME_MAX_INPUT 64u    // 1 回に変換するかなの上限
#define SGIME_MAX_NODES 32768u // ラティスの節の上限（PSRAM の暴走を防ぐ）
#define SGIME_MAX_CLASSES 256u
#define SGIME_NO_ENTRY 0xFFFFFFFFu
#define SGIME_BOS_CLASS 0xFEu
#define SGIME_EOS_CLASS 0xFFu

#define SGIME_FLAG_CONTENT 0x01u
#define SGIME_FLAG_PARTICLE 0x02u
#define SGIME_FLAG_AUX 0x04u
#define SGIME_FLAG_PREFIX 0x08u
#define SGIME_FLAG_SUFFIX 0x10u
#define SGIME_FLAG_PUNCT 0x20u
#define SGIME_FLAG_NUMERAL 0x40u
#define SGIME_FLAG_FUNCTION 0x80u

#define SGIME_KIND_NOUN 0x0001u
#define SGIME_KIND_VERB 0x0002u
#define SGIME_KIND_ADJ 0x0004u
#define SGIME_KIND_ADVERB 0x0008u
#define SGIME_KIND_RENTAISHI 0x0010u
#define SGIME_KIND_PARTICLE 0x0020u
#define SGIME_KIND_AUX 0x0040u
#define SGIME_KIND_PUNCT 0x0080u
#define SGIME_KIND_CONJ 0x0100u
#define SGIME_KIND_PREFIX 0x0200u
#define SGIME_KIND_SUFFIX 0x0400u
#define SGIME_KIND_INTERJ 0x0800u
#define SGIME_KIND_PRONOUN 0x1000u
#define SGIME_KIND_NUMERAL 0x2000u
#define SGIME_KIND_KEIYOUSHI 0x4000u
#define SGIME_KIND_SHUJOSHI 0x8000u

typedef struct {
    char *p;
    size_t len, cap;
} sgime_buf_t;

// ---- 既定の確保（SGIME_HAVE_MALLOC=1 のときだけ）----
bool sgime_default_allocator(sgime_alloc_t *a);

// ---- 辞書 ----
#define SGIME_DICT_PAGE_SIZE 4096u
#ifndef SGIME_DICT_CACHE_PAGES
// 2026-11-15: 16（64KB）-> 256（1MB）。9MB の辞書を USB から読む sgnano で、1 回の変換に 4KB を 253 回読み直して
// 6〜7 秒止まり、ウォッチドッグで再起動した。256 ページなら最初の変換で 87 回、同じ範囲の 2 回目からは 0 回
#define SGIME_DICT_CACHE_PAGES 256u
#endif

typedef struct {
    uint32_t page;
    uint32_t used;
    bool valid;
    uint8_t data[SGIME_DICT_PAGE_SIZE];
} sgime_dict_page_t;

struct sgime_dict {
    const uint8_t *data;
    size_t size;
    bool owns_data;
    const sgime_storage_t *storage;

    uint32_t n_entries;
    uint32_t n_classes;
    uint32_t n_readings;
    uint32_t n_surfaces;
    uint32_t unknown_class;
    char revision[16];

    // memory のときは data 内を指す。storage のときは offsets を使う。
    const uint8_t *entries;     // 8 bytes each
    const uint8_t *reading_idx; // 8 bytes each
    const uint32_t *buckets;    // 257
    const uint8_t *reading_pool;
    const uint8_t *surface_pool;
    const int16_t *matrix; // [prev][next]
    const uint8_t *class_meta;
    const char *class_names;
    const uint32_t *class_name_offsets;
    uint16_t *class_kind;

    uint32_t off_entries;
    uint32_t off_reading_idx;
    uint32_t off_reading_pool;
    uint32_t off_surface_pool;
    uint32_t off_class_meta;
    uint32_t off_class_names;
    uint32_t off_class_name_offsets;

    sgime_dict_page_t *pages;
    uint32_t n_pages;
    uint16_t *
        slot_of; // ページ番号 -> キャッシュの場所 + 1（0 = 無い）。ページが多いので線形に探さない
    uint32_t page_clock;
    char scratch_reading[256];
    char scratch_surface[256];

    sgime_alloc_t alloc;
};

typedef struct {
    const char *surface;
    uint32_t surface_len;
    int16_t cost;
    uint8_t class_id;
    uint8_t flags;
} sgime_entry_t;

typedef struct {
    const uint8_t *text;
    uint32_t len;
    uint32_t start;
    uint32_t count;
} sgime_reading_t;

// ---- 学習 ----
#define SGIME_LEARN_WORDS 4096u
#define SGIME_LEARN_BIGRAMS 2048u
// 追記の輪（learnlog.c）の大きさ。満杯の学習 73KB と覚えた語 40KB で 7 割。
// 余りが少ないほど、古いブロックから写す分が増える
#define SGIME_LOG_BLOCK 4096u
#define SGIME_LOG_BLOCKS 40u
#define SGIME_LOG_BYTES (SGIME_LOG_BLOCK * SGIME_LOG_BLOCKS)
#define SGIME_LOG_USER_BYTES (40u * 1024u)
#define SGIME_LOG_NONE 0xFFu // どのブロックにも無い
#ifndef SGIME_LEARN_SMALL_WORDS
#define SGIME_LEARN_SMALL_WORDS 64u
#endif
#ifndef SGIME_LEARN_SMALL_BIGRAMS
#define SGIME_LEARN_SMALL_BIGRAMS 32u
#endif

typedef struct {
    uint64_t hash;
    int16_t weight; // 正 = コストを下げる、負 = 上げる
    uint16_t stamp; // 最後に使ったときの通し番号（sgime_learn_t.now）
    uint8_t blk;    // 最新の記録があるブロック（learnlog.c）
    union {
        bool dirty;   // learn.log にまだ書いていない
        uint8_t kind; // 読み込みの並べ替えの間だけ
    };
    uint16_t ord; // 同じく、読み込みの間だけ
} sgime_learn_rec_t;

// 追記の輪
typedef struct {
    uint8_t *img;      // いま書き足しているブロックの中身
    uint32_t cur, seq; // その番号と通し番号
    uint32_t pos;      // 次に書き足す位置
    uint32_t flushed;  // ここまではファイルに書いた
    uint32_t frame;    // 開いている束の位置。0 = 無い
    sgime_buf_t tombs; // 消した語のハッシュ（まだ書いていない分）
    bool clear_learn, clear_user;
    bool wrap;   // 通し番号をずらした（まだ書いていない）
    bool made;   // ファイルはある
    bool open;   // 中身と表が対応している
    bool saving;
} sgime_log_t;

// 変換のときに見た、学習済みの語とその元のコスト。確定のとき同音語を探す
// のに使う。辞書を引き直すと、USB の読み出しで長い文の確定が 2 秒かかった
// （2026-12-11）。読みのハッシュで組を選び、組の中は古い順に捨てる
#define SGIME_SEEN_SETS 128u
#define SGIME_SEEN_WAYS 8u
typedef struct {
    uint64_t reading;
    uint64_t word; // 0 = 空き
    int16_t cost;  // 学習前
    uint8_t next;  // 組の先頭の項目だけが使う: 次に書く場所
} sgime_seen_t;

typedef struct {
    sgime_seen_t *seen; // SETS x WAYS。取れなければ NULL（下げない）
    sgime_learn_rec_t *words;
    uint32_t n_words, cap_words;
    sgime_learn_rec_t *bigrams;
    uint32_t n_bigrams, cap_bigrams;
    bool owns_words, owns_bigrams;
    bool dirty;
    bool keep_file; // 読めなかった・入りきらなかったので、上書きしない
    uint16_t now;   // 確定の通し番号。項目の新しさを比べる
    sgime_log_t log;
    uint32_t commits;
} sgime_learn_t;

// ---- 候補 ----
typedef struct {
    uint32_t surface_off, surface_len;
    uint32_t reading_off, reading_len;
    uint32_t start, end; // kana の位置
    int16_t cost;
    uint8_t class_id;
    uint8_t flags;
} sgime_word_t;

typedef struct {
    uint32_t start, end; // kana の範囲
    uint16_t first_word, n_words;
} sgime_bunsetsu_t;

typedef struct {
    sgime_word_t *words;
    uint16_t n_words, cap_words;
    sgime_bunsetsu_t *bunsetsu;
    uint16_t n_bunsetsu, cap_bunsetsu;
    char *surface; // 表記の連結（UTF-8）
    uint32_t surface_len, surface_cap;
    char *reading; // 読みの連結（UTF-8）
    uint32_t reading_len, reading_cap;
    int32_t cost;
    uint32_t start, end;
} sgime_cand_t;

// ユーザー辞書（編集中に足せる語）
typedef struct {
    char *reading; // ひらがな UTF-8
    char *surface; // 表記 UTF-8
    uint8_t *kana; // 読みのかなコード
    uint8_t kana_len;
    uint8_t class_id;
    int16_t cost;
    uint16_t stamp; // 最後に使ったときの通し番号（覚えた語だけ）
    uint8_t blk;    // 最新の記録があるブロック（同じく）
    bool learned;   // 自動で覚えた語。user.tsv でなく learn.log に残す
    bool dirty;     // learn.log にまだ書いていない
} sgime_user_entry_t;

// ---- 韓国語（2ボル式）----
typedef struct {
    uint8_t type; // 0 = 子音, 1 = 母音
    uint8_t cho;  // 初声 index
    uint8_t jung; // 中声 index
    uint8_t jong; // 終声 index（0 = なし）
} sgime_ko_jamo_t;

typedef struct {
    sgime_ko_jamo_t jamo[128];
    uint32_t n;
    char out[1024];
} sgime_ko_t;

// ---- 中国語（台湾・注音）----
typedef struct {
    uint32_t keys[128];
    uint32_t n;
    char display[512];
    char reading[512];
    bool open; // 最後の音節が声調未入力
} sgime_zh_t;

// ---- 中国語（大陸・拼音）----
typedef struct {
    char input[128];
    uint32_t n;
} sgime_zh_cn_t;

// ---- 中国語（香港・倉頡）----
typedef struct {
    char code[8];
    uint32_t n;
} sgime_cj_t;

// ---- ラティスの節 ----
typedef struct {
    uint32_t start, end;  // kana の位置（変換範囲の先頭から）
    uint32_t entry;       // 辞書の項目番号、未知語は SGIME_NO_ENTRY
    uint32_t surface_off; // node_surfaces の中
    uint32_t surface_len;
    uint32_t reading_off; // node_readings の中
    uint32_t reading_len;
    int16_t cost;
    uint8_t class_id;
    uint8_t flags;
    uint64_t surface_hash;
    uint64_t word_hash;
    uint32_t unknown_id;
} sgime_node_t;

// ---- IME ----
struct sgime_lang_driver;
typedef struct sgime_lang_driver sgime_lang_driver_t;

bool sgime_lang_is_ja(const sgime_t *ime);

struct sgime_lang_driver {
    sgime_lang_t id;
    const char *code;
    const char *name;
    bool implemented;
    bool needs_dictionary;
    void (*reset)(sgime_t *ime);
    sgime_event_t (*key)(sgime_t *ime, uint32_t key);
    int (*feed_utf8)(sgime_t *ime, const char *text);
    int (*set_composition)(sgime_t *ime, const char *text);
    const char *(*preedit)(const sgime_t *ime);
    size_t (*preedit_bytes)(const sgime_t *ime);
    const char *(*reading)(const sgime_t *ime);
    bool (*is_converting)(const sgime_t *ime);
    int (*convert)(sgime_t *ime);
    int (*commit)(sgime_t *ime, int index);
};

struct sgime {
    const sgime_lang_driver_t *lang;
    sgime_lang_t lang_id;
    bool kana_only; // 辞書が無く、かな入力だけに制限している
    char dict_path[160];
    sgime_dict_t *dict;
    bool own_dict;
    sgime_alloc_t alloc;
    bool own_alloc;
    const sgime_io_t *io;
    char learn_path[128];
    char user_path[128];
    uint32_t max_candidates;
    uint32_t max_bunsetsu;
    bool load_learning, autosave_learning;

    int last_error;

    // 組成
    char *comp;
    uint32_t comp_len, comp_cap;
    char *reading;
    uint32_t reading_len, reading_cap;
    uint8_t *kana;
    uint32_t kana_len, kana_cap;
    uint32_t *kana_off; // kana_len + 1
    uint32_t *read_off; // kana_len + 1
    char roma[16];
    uint8_t roma_len;

    bool converting;
    bool predicting;
    sgime_ko_t ko;
    sgime_zh_t zh;
    sgime_zh_cn_t zh_cn;
    sgime_cj_t cj;
    bool predict_enabled;
    // 入力中の区切り（2026-11-15、sgnano: 打っている最中に文節に区切っておき、Space はそれを使う。sgime_preview_*）
    bool preview_enabled;
    sgime_cand_t *pv; // いまのかな全体の区切り（いちばんの道）。NULL = まだ無い
    uint32_t pv_len;  // pv が覆うかなの数
    uint8_t pv_kana[SGIME_MAX_INPUT];
    sgime_cand_t **cands;
    uint16_t n_cands, cap_cands;
    int selected;
    int selected_bunsetsu; // -1 = 文全体

    sgime_user_entry_t *users;
    uint32_t n_users, cap_users;
    // 前の確定の最後の文節（2026-11-15: 続けて選んだ文節をつないだ語を覚える。jinenjyo_commit）
    char prev_reading[80];
    char prev_surface[72];
    uint8_t prev_class;
    bool user_dirty;
    // lattice.c の apply_learning の作業場（アプリのスタックは 4KB と狭い）
    int32_t span_base[(SGIME_MAX_INPUT + 1)];
    int32_t span_best[(SGIME_MAX_INPUT + 1)];
    bool user_keep_file; // user.tsv を読めなかったので、上書きしない

    sgime_cand_t **bcands;
    uint16_t n_bcands, cap_bcands;
    sgime_buf_t bunsetsu_text;
    int bunsetsu_target;    // sgime_convert_bunsetsu の対象
    int bunsetsu_candidate; // その中で選んだもの

    sgime_learn_t learn;

    // Viterbi の作業場（確保し直す）
    sgime_node_t *nodes;
    uint32_t n_nodes, cap_nodes;
    uint32_t *pos_head; // max_input + 1
    uint32_t *node_next;
    int32_t *vp_cost; // (max_input+1) * n_classes
    int32_t *vp_node;
    uint64_t *vp_surf;
    uint8_t *vp_active; // 位置ごとの、コストが有限のクラス
    uint16_t *vp_active_n;
    int32_t *bp_node;
    uint8_t *bp_class;
    uint32_t vp_cap_nodes;
    uint32_t vp_len_cap;
    uint32_t node_next_cap;
    uint32_t bp_cap;
    uint32_t range_start;
    uint32_t *path;
    uint32_t path_cap;

    // ノードの表記・読み（UTF-8）の置き場
    sgime_buf_t node_surfaces;
    sgime_buf_t node_readings;
    uint32_t *read_cache_idx; // 辞書の読み番号 -> node_readings の位置
    uint32_t *read_cache_off;
    uint32_t read_cache_len;
    uint32_t n_read_cache, cap_read_cache;

    // 候補の多様性のための罰
    struct sgime_penalty {
        uint32_t entry;
        int16_t penalty;
    } *pen_entry;
    uint32_t n_pen_entry, cap_pen_entry;
    struct sgime_unknown_penalty {
        uint32_t start, end;
        int16_t penalty;
    } *pen_unknown;
    uint32_t n_pen_unknown, cap_pen_unknown;
};

// ---- 言語ドライバ ----
const sgime_lang_driver_t *sgime_lang_driver_for(sgime_lang_t lang);

void jinenjyo_reset(sgime_t *ime);
sgime_event_t jinenjyo_key(sgime_t *ime, uint32_t key);
int jinenjyo_feed_utf8(sgime_t *ime, const char *text);
int jinenjyo_set_composition(sgime_t *ime, const char *text);
const char *jinenjyo_preedit(const sgime_t *ime);
size_t jinenjyo_preedit_bytes(const sgime_t *ime);
const char *jinenjyo_reading(const sgime_t *ime);
bool jinenjyo_is_converting(const sgime_t *ime);
int jinenjyo_convert(sgime_t *ime);
int jinenjyo_commit(sgime_t *ime, int index);
int jinenjyo_commit_current(sgime_t *ime);

void sgime_direct_reset(sgime_t *ime);
sgime_event_t sgime_direct_key(sgime_t *ime, uint32_t key);
int sgime_direct_feed_utf8(sgime_t *ime, const char *text);
int sgime_direct_set_composition(sgime_t *ime, const char *text);
const char *sgime_direct_preedit(const sgime_t *ime);
size_t sgime_direct_preedit_bytes(const sgime_t *ime);
const char *sgime_direct_reading(const sgime_t *ime);
bool sgime_direct_is_converting(const sgime_t *ime);
int sgime_direct_convert(sgime_t *ime);
int sgime_direct_commit(sgime_t *ime, int index);

// ---- 韓国語（2ボル式）----
void sgime_ko_reset(sgime_t *ime);
sgime_event_t sgime_ko_key(sgime_t *ime, uint32_t key);
int sgime_ko_feed_utf8(sgime_t *ime, const char *text);
int sgime_ko_set_composition(sgime_t *ime, const char *text);
const char *sgime_ko_preedit(const sgime_t *ime);
size_t sgime_ko_preedit_bytes(const sgime_t *ime);
const char *sgime_ko_reading(const sgime_t *ime);
bool sgime_ko_is_converting(const sgime_t *ime);
int sgime_ko_convert(sgime_t *ime);
int sgime_ko_commit(sgime_t *ime, int index);

// 中国語（台湾・注音）
void sgime_zh_reset(sgime_t *ime);
sgime_event_t sgime_zh_key(sgime_t *ime, uint32_t key);
int sgime_zh_feed_utf8(sgime_t *ime, const char *text);
int sgime_zh_set_composition(sgime_t *ime, const char *text);
const char *sgime_zh_preedit(const sgime_t *ime);
size_t sgime_zh_preedit_bytes(const sgime_t *ime);
const char *sgime_zh_reading(const sgime_t *ime);
bool sgime_zh_is_converting(const sgime_t *ime);
int sgime_zh_convert(sgime_t *ime);
int sgime_zh_commit(sgime_t *ime, int index);

// 中国語（大陸・拼音）
void sgime_zh_cn_reset(sgime_t *ime);
sgime_event_t sgime_zh_cn_key(sgime_t *ime, uint32_t key);
int sgime_zh_cn_feed_utf8(sgime_t *ime, const char *text);
int sgime_zh_cn_set_composition(sgime_t *ime, const char *text);
const char *sgime_zh_cn_preedit(const sgime_t *ime);
size_t sgime_zh_cn_preedit_bytes(const sgime_t *ime);
const char *sgime_zh_cn_reading(const sgime_t *ime);
bool sgime_zh_cn_is_converting(const sgime_t *ime);
int sgime_zh_cn_convert(sgime_t *ime);
int sgime_zh_cn_commit(sgime_t *ime, int index);

// 中国語（香港・倉頡）
void sgime_cj_reset(sgime_t *ime);
sgime_event_t sgime_cj_key(sgime_t *ime, uint32_t key);
int sgime_cj_feed_utf8(sgime_t *ime, const char *text);
int sgime_cj_set_composition(sgime_t *ime, const char *text);
const char *sgime_cj_preedit(const sgime_t *ime);
size_t sgime_cj_preedit_bytes(const sgime_t *ime);
const char *sgime_cj_reading(const sgime_t *ime);
bool sgime_cj_is_converting(const sgime_t *ime);
int sgime_cj_convert(sgime_t *ime);
int sgime_cj_commit(sgime_t *ime, int index);

// ---- 英語の予測補完 ----
void sgime_en_reset(sgime_t *ime);
sgime_event_t sgime_en_key(sgime_t *ime, uint32_t key);
int sgime_en_feed_utf8(sgime_t *ime, const char *text);
int sgime_en_set_composition(sgime_t *ime, const char *text);
const char *sgime_en_preedit(const sgime_t *ime);
size_t sgime_en_preedit_bytes(const sgime_t *ime);
const char *sgime_en_reading(const sgime_t *ime);
bool sgime_en_is_converting(const sgime_t *ime);
int sgime_en_convert(sgime_t *ime);
int sgime_en_commit(sgime_t *ime, int index);

// ---- 文字 ----
uint32_t sgime_utf8_decode(const char *s, size_t len, size_t *used);
int sgime_utf8_encode(uint32_t cp, char *out, size_t cap);
int sgime_kana_code(uint32_t cp);
uint32_t sgime_kana_cp(int code);
int sgime_kana_encode(const char *utf8, size_t len, uint8_t *out, size_t cap);
int sgime_kana_decode(const uint8_t *in, size_t len, char *out, size_t cap);
uint32_t sgime_kata_to_hira_cp(uint32_t cp);
bool sgime_is_kana_cp(uint32_t cp);
size_t sgime_utf8_count(const char *s, size_t len);

// ---- バッファ ----
void sgime_buf_init(sgime_buf_t *b);
void sgime_buf_free(sgime_t *ime, sgime_buf_t *b);
bool sgime_buf_reserve(sgime_t *ime, sgime_buf_t *b, size_t need);
bool sgime_buf_append(sgime_t *ime, sgime_buf_t *b, const void *p, size_t n);
bool sgime_buf_append_cp(sgime_t *ime, sgime_buf_t *b, uint32_t cp);
bool sgime_buf_terminate(sgime_t *ime, sgime_buf_t *b);

// ---- 既定の確保（SGIME_HAVE_MALLOC=1 のときだけ）----
bool sgime_default_allocator(sgime_alloc_t *a);

// ---- 辞書 ----
sgime_dict_t *sgime_dict_open_memory_internal(const void *data, size_t size,
                                              const sgime_alloc_t *alloc,
                                              bool copy);
bool sgime_dict_valid(const sgime_dict_t *d);
bool sgime_dict_find(const sgime_dict_t *d, const uint8_t *kana, uint32_t len,
                     uint32_t *start, uint32_t *count);
// 読みの前方一致。idx を進めながら、kana で始まる読みを返す。
bool sgime_dict_prefix_begin(const sgime_dict_t *d, const uint8_t *kana,
                             uint32_t len, uint32_t *idx);
bool sgime_dict_prefix_next(const sgime_dict_t *d, const uint8_t *kana,
                            uint32_t len, uint32_t *idx, sgime_reading_t *out);
bool sgime_dict_reading_at(const sgime_dict_t *d, uint32_t idx,
                           sgime_reading_t *out);
bool sgime_dict_entry_at(const sgime_dict_t *d, uint32_t idx,
                         sgime_entry_t *out);
const char *sgime_dict_class_name_of(const sgime_dict_t *d, uint8_t class_id);
int16_t sgime_dict_conn(const sgime_dict_t *d, uint8_t prev, uint8_t next);
bool sgime_dict_class_is(const sgime_dict_t *d, uint8_t class_id,
                         const char *name);
uint16_t sgime_dict_kind(const sgime_dict_t *d, uint8_t class_id);

// ---- 学習 ----
uint64_t sgime_hash_bytes(uint64_t h, const void *p, size_t n);
uint64_t sgime_word_hash(const char *reading, size_t rlen, const char *surface,
                         size_t slen);
uint64_t sgime_surface_hash(const char *s, size_t n);
uint64_t sgime_bigram_hash(uint64_t prev_surface_hash, uint64_t surface_hash);
bool sgime_learn_init(sgime_t *ime, uint32_t words, uint32_t bigrams);
void sgime_learn_dispose(sgime_t *ime);
void sgime_learn_clear_internal(sgime_t *ime);
int16_t sgime_learn_word_bonus(const sgime_t *ime, const char *reading,
                               size_t rlen, const char *surface, size_t slen);
int16_t sgime_learn_word_bonus_hash(const sgime_t *ime, uint64_t hash);
int16_t sgime_learn_bigram_bonus(const sgime_t *ime, uint64_t prev_hash,
                                 const char *surface, size_t slen);
int16_t sgime_learn_bigram_bonus_hash(const sgime_t *ime, uint64_t prev_hash,
                                      uint64_t surface_hash);
void sgime_learn_add_word(sgime_t *ime, const char *reading, size_t rlen,
                          const char *surface, size_t slen);
void sgime_learn_penalize_word(sgime_t *ime, const char *reading, size_t rlen,
                               const char *surface, size_t slen);
void sgime_learn_add_bigram(sgime_t *ime, const char *prev, size_t plen,
                            const char *surface, size_t slen);
void sgime_learn_penalize_bigram(sgime_t *ime, const char *prev, size_t plen,
                                 const char *surface, size_t slen);
uint16_t sgime_learn_shift(uint16_t stamp);
void sgime_learn_tick(sgime_t *ime);

// 長い計算の合間に呼ぶ。組み込み先はここで、ほかのタスクへ順番を譲る
static inline void sgime_poll(const sgime_t *ime) {
    if ((ime->io && ime->io->poll))
        ime->io->poll(ime->io->ctx);
}
void sgime_learn_note(const sgime_t *ime, const char *reading, size_t rlen,
                      uint64_t word, int32_t cost);
int32_t sgime_learn_bonus(const sgime_t *ime, uint8_t flags,
                          const char *reading, size_t rlen, const char *surface,
                          size_t slen, uint64_t word_hash);
void sgime_learn_settle_rivals(sgime_t *ime, const char *reading, size_t rlen,
                               const char *surface, size_t slen,
                               int32_t cost);
void sgime_learn_decay_internal(sgime_t *ime);
int sgime_learn_load_io(sgime_t *ime);
int sgime_learn_save_io(sgime_t *ime);

// ---- ユーザー辞書 ----
bool sgime_user_init(sgime_t *ime);
void sgime_user_dispose(sgime_t *ime);
int sgime_user_load_io(sgime_t *ime);
int sgime_user_save_io(sgime_t *ime);
int sgime_user_add_internal(sgime_t *ime, const char *reading,
                            const char *surface, const char *pos, int cost);
void sgime_user_clear_internal(sgime_t *ime);
int sgime_user_find(const sgime_t *ime, const char *reading,
                    const char *surface);
int sgime_user_restore(sgime_t *ime, const char *reading, const char *surface,
                       uint32_t among);
void sgime_user_drop(sgime_t *ime, uint32_t index);
void sgime_user_drop_learned(sgime_t *ime);

// ---- 追記の輪（learnlog.c）----
bool sgime_log_usable(const sgime_t *ime);
int sgime_log_load(sgime_t *ime);
int sgime_log_save(sgime_t *ime);
void sgime_log_dispose(sgime_t *ime);
void sgime_log_forget(sgime_t *ime, const sgime_user_entry_t *e);
void sgime_log_forget_all(sgime_t *ime);
int sgime_user_learn(sgime_t *ime, const char *reading, const char *surface,
                     const char *pos, int cost);
// path のフォルダを作る（learn.c）
void sgime_make_parent(sgime_t *ime, const char *path);
const sgime_user_entry_t *sgime_user_next(const sgime_t *ime,
                                          const uint8_t *kana, uint32_t len,
                                          uint32_t *it);

// ---- 変換 ----
int sgime_build_lattice(sgime_t *ime, uint32_t start, uint32_t length,
                        uint8_t bos_class, uint8_t eos_class);
int sgime_viterbi(sgime_t *ime, uint32_t length, uint8_t bos_class,
                  uint8_t eos_class, int32_t *out_cost, int **out_path,
                  int *out_path_len);
void sgime_clear_candidates(sgime_t *ime);
void sgime_clear_bunsetsu_candidates(sgime_t *ime);
sgime_cand_t *sgime_cand_new(sgime_t *ime, uint32_t n_words);
void sgime_cand_free(sgime_t *ime, sgime_cand_t *c);
bool sgime_cand_add_word(sgime_t *ime, sgime_cand_t *c, const char *surface,
                         uint32_t slen, const char *reading, uint32_t rlen,
                         uint32_t start, uint32_t end, uint8_t class_id,
                         uint8_t flags, int16_t cost);
void sgime_cand_finish(sgime_t *ime, sgime_cand_t *c);
int sgime_convert_range(sgime_t *ime, uint32_t start, uint32_t length,
                        uint8_t bos_class, uint8_t eos_class,
                        sgime_cand_t ***out, uint16_t *out_n, uint16_t max);
int sgime_convert_span(sgime_t *ime, uint32_t start, uint32_t length,
                       uint8_t bos_class, uint8_t eos_class,
                       sgime_cand_t ***out, uint16_t *out_n, uint16_t max);

// ---- 組成 ----
bool sgime_comp_reserve(sgime_t *ime, uint32_t kana_need, uint32_t byte_need);
bool sgime_comp_append_cp(sgime_t *ime, uint32_t cp, bool normalized);
bool sgime_comp_append_utf8(sgime_t *ime, const char *s, size_t len);
void sgime_comp_clear(sgime_t *ime);
void sgime_comp_backspace(sgime_t *ime);
void sgime_comp_rebuild_reading(sgime_t *ime);
uint32_t sgime_kana_to_utf8(const uint8_t *in, uint32_t len, char *out,
                            uint32_t cap);

// ---- ローマ字 ----
void sgime_romaji_reset(sgime_t *ime);
int sgime_romaji_feed(sgime_t *ime, uint32_t ch);
int sgime_romaji_flush(sgime_t *ime);

// ---- 学習の表 ----
bool sgime_learn_table_insert(sgime_learn_rec_t *tab, uint32_t *n, uint32_t cap,
                              uint64_t hash, int32_t add, uint16_t now);
void sgime_learn_table_evict(sgime_learn_rec_t *tab, uint32_t *n,
                             uint32_t want, uint16_t now);
uint16_t sgime_learn_table_get(const sgime_learn_rec_t *tab, uint32_t n,
                               uint64_t hash);

// ---- エラー ----
void sgime_set_error(sgime_t *ime, int err);

// ---- ホスト用の下回り ----
#ifndef SGIME_HOST
#define SGIME_HOST 0
#endif

#endif
