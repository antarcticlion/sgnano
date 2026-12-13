// sgnano 用 日本語カナ漢字変換コア（libsgnanoime.a）
//
// - 辞書は UniDic CWJ / CSJ から作った独自のバイナリ（sgnanoime.dic）
// - 連文節変換: 入力全体をラティスにして、連接コスト付きの Viterbi で文全体を選ぶ
// - 学習: 確定した (読み, 表記) と、隣り合う表記の組を S: に保存する
//
// 使い方の骨:
//   sgime_t *ime = sgime_create_default(&cfg);       // 埋め込んだ辞書を使う
//   sgime_key(ime, 'k'); sgime_key(ime, 'a'); ...    // ローマ字 or かな
//   sgime_key(ime, SGIME_KEY_SPACE);                  // 変換
//   const char *s = sgime_candidate(ime, 0);          // 候補
//   sgime_key(ime, SGIME_KEY_ENTER);                  // 確定（学習する）
//   sgime_destroy(ime);                               // 必要なら学習を保存
//
// 画面を持たないコアなので、描画・カーソル・候補ウィンドウは呼び手が行う。
#ifndef SGNANOIME_H
#define SGNANOIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SGIME_VERSION "R01.040"
#define SGIME_ENGINE_JA "Jinenjyo"
#define SGIME_ENGINE_EN "Prediction"
#define SGIME_ENGINE_KO "2-beolsik"
#define SGIME_ENGINE_ZH "Zhuyin"
#define SGIME_ENGINE_ZH_CN "Pinyin"
#define SGIME_ENGINE_CANGJIE "Cangjie"

// ---- エラー ----
typedef enum {
    SGIME_OK = 0,
    SGIME_ERR_ARGUMENT = -1,    // 引数がおかしい
    SGIME_ERR_FORMAT = -2,      // 辞書・学習ファイルの形がおかしい
    SGIME_ERR_MEMORY = -3,      // 作業場が足りない
    SGIME_ERR_IO = -4,          // 読み書きに失敗した
    SGIME_ERR_NOT_FOUND = -5,   // ファイルが無い
    SGIME_ERR_BUFFER = -6,      // 呼び手の受け場が足りない
    SGIME_ERR_STATE = -7,       // いまの状態ではできない
    SGIME_ERR_UNSUPPORTED = -8, // この言語・辞書では未対応
} sgime_error_t;

const char *sgime_strerror(int err);

// ---- 言語 ----
// 日本語（かな漢字）を既定にする。英語は予測補完、韓国語は2ボル式、
// 中国語は台湾の注音と中国大陸の拼音として動く。
typedef enum {
    SGIME_LANG_JA = 0, // 日本語（実装済み）
    SGIME_LANG_EN,     // English（予測補完）
    SGIME_LANG_ZH,     // 中文（台灣・注音）
    SGIME_LANG_KO,     // 한국어（2ボル式）
    SGIME_LANG_ZH_CN,  // 中文（中国・拼音）
    SGIME_LANG_ZH_HK,  // 中文（香港・倉頡）
    SGIME_LANG_COUNT
} sgime_lang_t;

typedef struct {
    sgime_lang_t id;
    const char *code;      // "ja", "en", "zh-TW", "ko"
    const char *name;      // 画面に出す名前
    const char *engine;    // 変換エンジン名（日本語は "Jinenjyo"）
    const char *dict_path; // 標準の辞書パス。NULL なら辞書を使わない
    bool implemented;      // false はスタブ
    bool needs_dictionary;
} sgime_language_info_t;

uint32_t sgime_language_count(void);
const sgime_language_info_t *sgime_language_info(sgime_lang_t lang);
const sgime_language_info_t *sgime_language_info_by_code(const char *code);
sgime_lang_t sgime_language_from_code(const char *code);
const char *sgime_language_code(sgime_lang_t lang);
bool sgime_language_implemented(sgime_lang_t lang);
// 変換エンジン名（日本語は "Jinenjyo"）。未実装の言語は ""。
const char *sgime_engine_name(sgime_lang_t lang);

// ---- 作業場 ----
// NULL なら malloc / free。sgnano では PSRAM の確保を渡す。
typedef struct {
    void *(*alloc)(void *ctx, size_t size);
    void (*free)(void *ctx, void *ptr);
    void *ctx;
} sgime_alloc_t;

// ---- ファイル ----
// path は "S:/SystemSettings/SgnanoIME/learn.dat" のような絶対パス。
// read: cap バイトまで読む。*size にはファイル全体の大きさ（cap より大きくてもよい）を返す。
//       戻り値 0 = 成功、-1 = 無い、-2 = 読み出し失敗。
// write: 0 = 成功、-2 = 失敗。mkdir: 0 = 成功（既にあってもよい）、-2 = 失敗。
typedef struct {
    int (*read)(void *ctx, const char *path, void *buf, size_t cap,
                size_t *size);
    int (*write)(void *ctx, const char *path, const void *buf, size_t size);
    int (*mkdir)(void *ctx, const char *path);
    void *ctx;
    // 変換・確定の長い計算の合間に呼ぶ（NULL でもよい）。組み込み先の
    // ほかのタスクへ順番を譲るためのもので、IME の関数を呼び返さないこと
    void (*poll)(void *ctx);
    // ファイルの一部だけを読む・その場で書き換える（NULL でもよい）。2 つとも
    // あれば、学習は learn.dat の隣の learn.log へ書き足す（learnlog.c）。
    // off と len は 512 の倍数。大きさは変えない。0 = 成功、-2 = 失敗。
    // write_at が成功で戻った順に、機器にも残ること
    int (*read_at)(void *ctx, const char *path, uint32_t off, void *buf,
                   uint32_t len);
    int (*write_at)(void *ctx, const char *path, uint32_t off,
                    const void *buf, uint32_t len);
} sgime_io_t;

// ホスト試験用: "S:/..." を root の下に写す（root/Settings/... を作る）。
// root が NULL なら "host_sd"。read/write/mkdir が入った sgime_io_t を返す。
// ctx は内部で持つので、使い終わりに sgime_io_host_dispose() を呼ぶ。
sgime_io_t *sgime_io_host_open(const char *root);
void sgime_io_host_dispose(sgime_io_t *io);

// sgnano の rbfs（S: を含むファイル操作）を使う口。SGIME_WITH_SGNANO=1 で組む。
// アプリのタスクから使う（usb_lock と app_yield を回す）。
sgime_io_t *sgime_io_sgnano(void);

// ---- 辞書 ----
typedef struct sgime_dict sgime_dict_t;

// USB / SD / フラッシュのランダム読み出し。offset は辞書の先頭から。
// read_at: 0 = 成功、-1 = 範囲外、-2 = 読み出し失敗。
// size:    0 = 成功。バイト数を返す。
// sgime_dict_open_storage() は 4KiB ページキャッシュ経由で辞書全体を
// RAM に載せずに読む。
typedef struct {
    int (*read_at)(void *ctx, uint64_t offset, void *buf, size_t len);
    int (*size)(void *ctx, uint64_t *out);
    void *ctx;
} sgime_storage_t;

// ストレージ上の辞書を開く（USB 用）。ヘッダ・連接行列・クラス名だけを
// RAM に読み、本文はページキャッシュ経由で読む。
sgime_dict_t *sgime_dict_open_storage(const sgime_storage_t *storage,
                                      const sgime_alloc_t *alloc);

// ホストのファイルを read_at で読む storage（試験・textsim 用）。
// SGIME_HOST=1 のときだけ動く。alloc が NULL なら malloc。
sgime_storage_t *sgime_storage_host_open(const char *path,
                                         const sgime_alloc_t *alloc);
void sgime_storage_host_close(sgime_storage_t *storage);
// sgnano の rbfs（USB / S:）を read_at で読む storage。
// SGIME_WITH_SGNANO=1 のときだけ動く。alloc は必須。
sgime_storage_t *sgime_storage_sgnano_open(const char *path,
                                           const sgime_alloc_t *alloc);
void sgime_storage_sgnano_close(sgime_storage_t *storage);

// メモリ上の辞書（フラッシュに埋め込んだ像をそのまま指す。コピーしない）。
// 失敗したら NULL。
sgime_dict_t *sgime_dict_open_memory(const void *data, size_t size,
                                     const sgime_alloc_t *alloc);
// ファイルから読む。読んだ像は sgime_dict_close で返す。
sgime_dict_t *sgime_dict_open_io(const sgime_io_t *io, const char *path,
                                 const sgime_alloc_t *alloc);
// sgnano の S: のファイルを、フラッシュの像のまま指す（コピーしない）。
// SGIME_WITH_SGNANO=1 のときだけ動く。ファイルが連続している必要がある。
// USB と app_yield を使うので、アプリのタスクから呼ぶこと。
sgime_dict_t *sgime_dict_open_sgnano(const char *path,
                                     const sgime_alloc_t *alloc);
void sgime_dict_close(sgime_dict_t *dict);

uint32_t sgime_dict_entry_count(const sgime_dict_t *dict);
uint32_t sgime_dict_reading_count(const sgime_dict_t *dict);
uint32_t sgime_dict_class_count(const sgime_dict_t *dict);
const char *sgime_dict_class_name(const sgime_dict_t *dict, uint32_t class_id);
// 辞書のリビジョン（辞書ヘッダの "R01.001" など。無ければ "unknown"）。
const char *sgime_dict_revision(const sgime_dict_t *dict);
// この辞書の言語。いまの SGNIME1 辞書は日本語。
sgime_lang_t sgime_dict_language(const sgime_dict_t *dict);

// ライブラリに埋め込んだ辞書（dic_blob.c）。無ければ NULL / 0。
const uint8_t *sgime_default_dictionary(size_t *size);

// ---- IME ----
typedef struct sgime sgime_t;

#define SGIME_DICT_DEFAULT_PATH "S:/SystemFiles/SgnanoIME/sgnanoime.dic"
#define SGIME_LEARN_DEFAULT_PATH "S:/SystemSettings/SgnanoIME/learn.dat"
#define SGIME_USER_DEFAULT_PATH "S:/SystemSettings/SgnanoIME/user.tsv"

typedef struct {
    const sgime_dict_t *dict;   // NULL なら辞書パスから開く
    const sgime_alloc_t *alloc; // NULL なら malloc / free
    const sgime_io_t *io;       // NULL なら学習を保存しない
    const char *learn_path;     // NULL なら SGIME_LEARN_DEFAULT_PATH
    const char *user_path;      // NULL なら SGIME_USER_DEFAULT_PATH
    const char *dict_path;      // NULL なら言語の標準パス
    uint32_t max_candidates;    // 0 なら 32
    uint32_t max_bunsetsu;      // 0 なら 32
    bool load_learning;         // true なら create のときに読む
    bool autosave_learning;     // true なら 16 回の確定ごとに書く
    sgime_lang_t language;      // 0 (SGIME_LANG_JA) なら日本語
} sgime_config_t;

sgime_t *sgime_create(const sgime_config_t *cfg);
sgime_t *sgime_create_default(const sgime_config_t *cfg);
void sgime_destroy(sgime_t *ime);

// 生成後に言語を切り替える。辞書が要る言語へ切り替えるときは、その辞書が
// 既に開かれている必要がある（いまは日本語だけ）。
sgime_lang_t sgime_language(const sgime_t *ime);
int sgime_set_language(sgime_t *ime, sgime_lang_t lang);
// 辞書が無く、ひらがな/カタカナ入力だけに制限されているか。
bool sgime_kana_only(const sgime_t *ime);

// ---- 入力 ----
#define SGIME_KEY_ESC 0x1B
#define SGIME_KEY_ENTER 0x0D
#define SGIME_KEY_BACKSPACE 0x08
#define SGIME_KEY_TAB 0x09
#define SGIME_KEY_SPACE 0x20
// 画面のキーに対応しない特別な指示
#define SGIME_KEY_NEXT 0x110001u   // 次の候補
#define SGIME_KEY_PREV 0x110002u   // 前の候補
#define SGIME_KEY_CANCEL 0x110003u // 変換を取り消す
#define SGIME_KEY_COMMIT 0x110004u // いまの候補で確定

typedef enum {
    SGIME_EVENT_NONE = 0,
    SGIME_EVENT_UPDATED,   // 入力が変わった
    SGIME_EVENT_CONVERTED, // 変換した（候補ができた）
    SGIME_EVENT_COMMITTED, // 確定した（学習した）
    SGIME_EVENT_CANCELLED, // 取り消した
    SGIME_EVENT_ERROR,     // 失敗（sgime_last_error を見る）
} sgime_event_t;

// キーを 1 つ渡す。ASCII の printable はローマ字として、UTF-8 のかなは
// そのまま composition に足す。特別なキーは上の SGIME_KEY_*。
sgime_event_t sgime_key(sgime_t *ime, uint32_t key);

// ローマ字・かなをまとめて渡す（ホスト試験や、画面側で組んだ文字列を流す用）。
int sgime_feed_utf8(sgime_t *ime, const char *text);
// 組成中の文字列を置き換える（かなだけ。それ以外は無視）。
int sgime_set_composition(sgime_t *ime, const char *kana_utf8);
// 組成を消す（変換中なら取り消す）。
void sgime_reset(sgime_t *ime);

const char *sgime_preedit(const sgime_t *ime); // 画面に出す文字（UTF-8）
size_t sgime_preedit_bytes(const sgime_t *ime);
const char *sgime_reading(const sgime_t *ime); // 正規化したひらがな（UTF-8）
// まだかなになっていないローマ字（ASCII）。画面に「k」などを出すときに使う。
const char *sgime_romaji_pending(const sgime_t *ime);
// 未確定のローマ字をかなにする（"n" -> ん）。確定の前に呼ぶ。0 = 成功。
int sgime_romaji_flush(sgime_t *ime);
bool sgime_is_converting(const sgime_t *ime);
// 日本語の前方一致予測を出しているか（通常の変換とは別）。
bool sgime_is_predicting(const sgime_t *ime);
// 日本語の前方一致予測のオン・オフ。既定はオン。
bool sgime_prediction_enabled(const sgime_t *ime);
void sgime_set_prediction(sgime_t *ime, bool on);

// 入力中の区切り（2026-11-15）。オンにすると、sgime_preview_update を呼ぶたびに今のかなを文節に区切っておく
// （変わっていない頭の部分は残し、後ろの 3 文節ぶんだけ探し直す）。sgime_convert はその区切りをそのまま候補にする
// （文全体の候補はこの 1 つ。文節ごとの候補は sgime_bunsetsu_candidate_*）。既定はオフ
void sgime_set_preview(sgime_t *ime, bool on);
int sgime_preview_update(sgime_t *ime); // 文節の数（0 = 区切りなし、負 = 失敗）
int sgime_preview_count(const sgime_t *ime); // いまのかなに合う区切りの文節の数
int sgime_preview_end(
    const sgime_t *ime,
    int i); // 文節 i の終わり（組成の頭からのバイト数）。無ければ -1

// ---- 変換 ----
// 入力全体を連文節変換する。戻り値は候補数、負ならエラー。
int sgime_convert(sgime_t *ime);
int sgime_candidate_count(const sgime_t *ime);
const char *sgime_candidate(const sgime_t *ime, int index); // 表記（UTF-8）
const char *sgime_candidate_reading(const sgime_t *ime,
                                    int index); // 読み（UTF-8）
int sgime_candidate_cost(const sgime_t *ime, int index);
int sgime_selected_candidate(const sgime_t *ime);
int sgime_select_candidate(sgime_t *ime, int index);

// 候補 index の文節の数と、読みの範囲（composition の先頭からの kana 数）。
// bunsetsu は 0 から。範囲は [start, start+length)。
int sgime_bunsetsu_count(const sgime_t *ime, int candidate_index);
int sgime_bunsetsu_span(const sgime_t *ime, int candidate_index, int bunsetsu,
                        uint32_t *start, uint32_t *length);
const char *sgime_bunsetsu_text(const sgime_t *ime, int candidate_index,
                                int bunsetsu);

// 文節だけを、前後の文脈を見て変換し直す。結果は sgime_bunsetsu_candidate_* に入る。
// start/length は kana の単位。context は候補 index の文節の前後から取る。
int sgime_convert_bunsetsu(sgime_t *ime, int candidate_index, int bunsetsu);
int sgime_bunsetsu_candidate_count(const sgime_t *ime);
const char *sgime_bunsetsu_candidate(const sgime_t *ime, int index);
int sgime_bunsetsu_select(sgime_t *ime, int index);

// DOS ATOK 風の文節選択。selected は -1 で文全体、0 以上でその文節。
int sgime_bunsetsu_selected(const sgime_t *ime);
int sgime_bunsetsu_select_index(sgime_t *ime, int bunsetsu);
int sgime_bunsetsu_next(sgime_t *ime);
int sgime_bunsetsu_prev(sgime_t *ime);
// Shift+←→ 相当。選択中の文節の区切りを 1 語単位で動かす。
// extend_right は右端を 1 語右へ広げ、extend_left は左端を 1 語左へ広げる。
// shrink_right は右端を 1 語縮める。戻り値は新しい選択中の文節番号。
int sgime_bunsetsu_extend_left(sgime_t *ime);
int sgime_bunsetsu_extend_right(sgime_t *ime);
int sgime_bunsetsu_shrink_right(sgime_t *ime);
// 選んでいる文節の右端を、かな delta 字ぶん動かす（負 = 縮める、正 = 伸ばす。2026-11-15）。動いた 2 つの文節は変換し直す
int sgime_bunsetsu_resize(sgime_t *ime, int delta);
// 選択中の文節の候補を送る（最初の呼び出しでその文節を変換し直す）。
int sgime_bunsetsu_candidate_next(sgime_t *ime);
int sgime_bunsetsu_candidate_prev(sgime_t *ime);
int sgime_bunsetsu_candidate_selected(const sgime_t *ime);

// ---- ユーザー辞書 ----
// 登録コストの範囲と標準値。小さいほど候補に出やすい。
// 0 以下を渡した場合は標準値（既存語の更新時は現在の値）を使う。
#define SGIME_USER_COST_MIN 1
#define SGIME_USER_COST_MAX 20000
#define SGIME_USER_COST_DEFAULT 3000

// S:/SystemSettings/SgnanoIME/user.tsv に保存する。編集画面から語を足すときに使う。
int sgime_user_load(sgime_t *ime);
int sgime_user_save(sgime_t *ime);
// reading はひらがな。pos は "名詞/普通名詞" など（NULL なら未知語のクラス）。
// cost が 0 なら既定値。戻り値は追加した項目の番号、負ならエラー。
int sgime_user_add(sgime_t *ime, const char *reading, const char *surface,
                   const char *pos, int cost);
int sgime_user_remove(sgime_t *ime, int index);
void sgime_user_clear(sgime_t *ime);
int sgime_user_count(const sgime_t *ime);
const char *sgime_user_reading(const sgime_t *ime, int index);
const char *sgime_user_surface(const sgime_t *ime, int index);
int sgime_user_cost(const sgime_t *ime, int index);
// ユーザー辞書の品詞（辞書のクラス名）。無ければ空文字。
const char *sgime_user_pos(const sgime_t *ime, int index);

// ---- 確定・学習 ----
// index < 0 なら、いま選んでいる候補。確定すると composition を消し、
// (読み, 表記) と隣り合う表記の組を学習する。
int sgime_commit(sgime_t *ime, int index);
int sgime_commit_current(sgime_t *ime);

int sgime_learn_load(sgime_t *ime);
int sgime_learn_save(sgime_t *ime);
void sgime_learn_clear(sgime_t *ime);
int sgime_learn_decay(sgime_t *ime);
uint32_t sgime_learn_word_count(const sgime_t *ime);

// autosave_learning を使わず、組み込み先が都合のよいときに保存するための口。
// 変わったものだけを書く（学習とユーザー辞書）。sgime_commit_count は開いて
// からの確定の回数で、保存の間隔を決めるのに使う
int sgime_save_changes(sgime_t *ime);
uint32_t sgime_commit_count(const sgime_t *ime);
uint32_t sgime_learn_bigram_count(const sgime_t *ime);

// アプリから明示的にフィードバックする。reward > 0 でその表記を選びやすく、
// reward < 0 で選びにくくする。reading はひらがな。
int sgime_learn_feedback(sgime_t *ime, const char *reading, const char *surface,
                         int reward);
// 候補 index を「違う」と伝える（その候補の語と連接を負にする）。
int sgime_reject_candidate(sgime_t *ime, int index);

// 最後のエラー（0 なら無い）。文字列は次の呼び出しまで有効。
int sgime_last_error(const sgime_t *ime);
const char *sgime_last_error_text(const sgime_t *ime);

// 辞書のバージョン・件数（画面の「について」用）。
const char *sgime_version_string(void);

#ifdef __cplusplus
}
#endif

#endif // SGNANOIME_H
