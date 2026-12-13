// ユーザー辞書（編集画面から足せる語）。S: の user.tsv に保存する。
#include "sgime_internal.h"

static void user_entry_free(sgime_t *ime, sgime_user_entry_t *e) {
    if (e->reading) // 表記とかなも同じ区画（append）
        ime->alloc.free(ime->alloc.ctx, e->reading);
    memset(e, 0, sizeof *e);
}

bool sgime_user_init(sgime_t *ime) {
    ime->users = NULL;
    ime->n_users = ((ime->cap_users = 0));
    ime->user_dirty = false;
    return true;
}

void sgime_user_dispose(sgime_t *ime) {
    if ((!ime))
        return;
    for (uint32_t i = 0; (i < ime->n_users); (i++))
        user_entry_free(ime, (&ime->users[i]));
    if (ime->users)
        ime->alloc.free(ime->alloc.ctx, ime->users);
    ime->users = NULL;
    ime->n_users = ((ime->cap_users = 0));
}

// 1 つ外す。並び（登録した順）は保つ
void sgime_user_drop(sgime_t *ime, uint32_t index) {
    user_entry_free(ime, (&ime->users[index]));
    memmove((&ime->users[index]), (&ime->users[(index + 1u)]),
            ((size_t)((ime->n_users - index) - 1u) * sizeof *ime->users));
    ime->n_users--;
}

// 自動で覚えた語（learned）か、登録した語のどちらかだけを外す
static void drop_kind(sgime_t *ime, bool learned) {
    uint32_t out = 0;
    for (uint32_t i = 0; (i < ime->n_users); (i++)) {
        if ((ime->users[i].learned == learned)) {
            user_entry_free(ime, (&ime->users[i]));
            continue;
        }
        ime->users[(out++)] = ime->users[i];
    }
    ime->n_users = out;
}

void sgime_user_drop_learned(sgime_t *ime) {
    drop_kind(ime, true);
}

void sgime_user_clear_internal(sgime_t *ime) {
    sgime_log_forget_all(ime);
    for (uint32_t i = 0; (i < ime->n_users); (i++))
        user_entry_free(ime, (&ime->users[i]));
    ime->n_users = 0;
    ime->user_dirty = true;
}

static int user_cost_value(int cost, int fallback) {
    if ((cost <= 0))
        cost = (((fallback > 0) ? fallback : SGIME_USER_COST_DEFAULT));
    if ((cost < SGIME_USER_COST_MIN))
        cost = SGIME_USER_COST_MIN;
    if ((cost > SGIME_USER_COST_MAX))
        cost = SGIME_USER_COST_MAX;
    return cost;
}

static uint8_t find_class_by_pos(const sgime_dict_t *dict, const char *pos) {
    if (((!dict) || (!pos)))
        return ((dict ? (uint8_t)dict->unknown_class : 0));
    size_t n = strlen(pos);
    for (uint32_t i = 0; (i < dict->n_classes); (i++)) {
        const char *name = sgime_dict_class_name_of(dict, (uint8_t)i);
        if (((strncmp(name, pos, n) == 0) &&
             ((name[n] == '\0') || (name[n] == '/'))))
            return (uint8_t)i;
    }
    return (uint8_t)dict->unknown_class;
}

// 頭から among 件の中で探す
static int find_entry(const sgime_t *ime, uint32_t among, const uint8_t *kana,
                      uint32_t klen, const char *surface) {
    for (uint32_t i = 0; (i < among); (i++)) {
        const sgime_user_entry_t *e = (&ime->users[i]);
        if ((((e->kana_len == klen) && (memcmp(e->kana, kana, klen) == 0)) &&
             (strcmp(e->surface, surface) == 0)))
            return (int)i;
    }
    return -1;
}

int sgime_user_find(const sgime_t *ime, const char *reading,
                    const char *surface) {
    uint8_t kana[32];
    const int klen =
        sgime_kana_encode(reading, strlen(reading), kana, sizeof kana);
    if ((klen <= 0))
        return -1;
    return find_entry(ime, ime->n_users, kana, (uint32_t)klen, surface);
}

// 読みをかなの番号に直す。使えない語なら 0 以下
static int user_encode(const char *reading, const char *surface,
                       uint8_t *kana, size_t cap) {
    const size_t rlen = strlen(reading), slen = strlen(surface);
    if (((((rlen == 0) || (rlen > 72)) || (slen == 0)) || (slen > 64)))
        return 0;
    const int klen = sgime_kana_encode(reading, rlen, kana, cap);
    return (((klen > 24) ? 0 : klen));
}

// 末尾に足す。品詞は不明、コストは既定のまま
static int append(sgime_t *ime, const char *reading, const char *surface,
                  const uint8_t *kana, int klen) {
    const size_t rlen = strlen(reading), slen = strlen(surface);
    if ((ime->n_users >= ime->cap_users)) {
        uint32_t ncap = ((ime->cap_users ? (ime->cap_users * 2) : 32));
        sgime_user_entry_t *nu = (sgime_user_entry_t *)ime->alloc.alloc(
            ime->alloc.ctx, ((size_t)ncap * sizeof *nu));
        if ((!nu))
            return SGIME_ERR_MEMORY;
        if (ime->users) {
            memcpy(nu, ime->users, ((size_t)ime->n_users * sizeof *nu));
            ime->alloc.free(ime->alloc.ctx, ime->users);
        }
        ime->users = nu;
        ime->cap_users = ncap;
    }
    sgime_user_entry_t *e = (&ime->users[ime->n_users]);
    memset(e, 0, sizeof *e);
    // 読み・表記・かなを 1 つの区画に。語が多いと、確保の回数が効く
    e->reading = (char *)ime->alloc.alloc(
        ime->alloc.ctx, (((rlen + 1) + (slen + 1)) + (size_t)klen));
    if ((!e->reading))
        return SGIME_ERR_MEMORY;
    e->surface = (((e->reading + rlen) + 1));
    e->kana = (uint8_t *)((e->surface + slen) + 1);
    memcpy(e->reading, reading, (rlen + 1));
    memcpy(e->surface, surface, (slen + 1));
    memcpy(e->kana, kana, (size_t)klen);
    e->kana_len = (uint8_t)klen;
    e->class_id = find_class_by_pos(ime->dict, NULL);
    e->cost = SGIME_USER_COST_DEFAULT;
    return (int)(ime->n_users++);
}

// 保存してある「自動で覚えた語」を戻す。覚えた語どうしの重なりは除いてある
// ので、頭の among 件（登録した語）とだけ比べる。全部と比べると、語の数の
// 2 乗で遅くなる（1,500 語で 4 秒かかった）
int sgime_user_restore(sgime_t *ime, const char *reading, const char *surface,
                       uint32_t among) {
    uint8_t kana[32];
    const int klen = user_encode(reading, surface, kana, sizeof kana);
    if (((klen <= 0) ||
         (find_entry(ime, among, kana, (uint32_t)klen, surface) >= 0)))
        return SGIME_ERR_ARGUMENT;
    return append(ime, reading, surface, kana, klen);
}

int sgime_user_add_internal(sgime_t *ime, const char *reading,
                            const char *surface, const char *pos, int cost) {
    if ((((!ime) || (!reading)) || (!surface)))
        return SGIME_ERR_ARGUMENT;
    uint8_t kana[32];
    const int klen = user_encode(reading, surface, kana, sizeof kana);
    if ((klen <= 0))
        return SGIME_ERR_ARGUMENT;

    // 同じ (読み, 表記) があれば、コストだけ更新する。自動で覚えた語なら、
    // ここから登録した語（user.tsv）になる
    const int at = find_entry(ime, ime->n_users, kana, (uint32_t)klen, surface);
    if ((at >= 0)) {
        sgime_user_entry_t *e = (&ime->users[at]);
        e->cost = (int16_t)user_cost_value(cost, e->cost);
        e->class_id = find_class_by_pos(ime->dict, pos);
        e->learned = ((e->dirty = false));
        ime->user_dirty = true;
        return at;
    }
    const int i = append(ime, reading, surface, kana, klen);
    if ((i < 0))
        return i;
    ime->users[i].class_id = find_class_by_pos(ime->dict, pos);
    ime->users[i].cost = (int16_t)user_cost_value(cost, 0);
    ime->user_dirty = true;
    return i;
}

// kana の頭に一致する語を、*it から順に 1 つずつ返す（初めは *it = 0、
// 無くなったら NULL）。以前は呼び手の 16 個の配列へ写し、数だけは総数を
// 返していたので、17 件目から配列の外を読んだ。配列の大きさで止めると
// 新しく覚えた語ほど落ちるので、貯めずに順に見る形にした（2026-12-11）。
const sgime_user_entry_t *sgime_user_next(const sgime_t *ime,
                                          const uint8_t *kana, uint32_t len,
                                          uint32_t *it) {
    if ((((!ime) || (!kana)) || (!it)))
        return NULL;
    while (((*it) < ime->n_users)) {
        const sgime_user_entry_t *e = (&ime->users[((*it)++)]);
        if ((((e->kana_len > 0) && (e->kana_len <= len)) &&
             (memcmp(kana, e->kana, e->kana_len) == 0)))
            return e;
    }
    return NULL;
}

static int parse_int(const char *s) {
    int v = 0, neg = 0;
    if ((!s))
        return 0;
    if (((*s) == '-')) {
        neg = 1;
        s++;
    }
    while ((((*s) >= '0') && ((*s) <= '9'))) {
        v = (((v * 10) + ((*s) - '0')));
        s++;
    }
    return ((neg ? (-v) : v));
}

static int u32_to_dec(char *out, int v) {
    char tmp[16];
    int n = 0;
    unsigned u = (((v < 0) ? 0u : (unsigned)v));
    if ((u == 0))
        tmp[(n++)] = '0';
    while (u) {
        tmp[(n++)] = (char)('0' + (u % 10));
        u /= 10;
    }
    for (int i = 0; (i < n); (i++))
        out[i] = tmp[((n - 1) - i)];
    out[n] = '\0';
    return n;
}

// user.tsv を読む。clear = いまの語を消してから入れる。偽なら合わせる
static int user_read(sgime_t *ime, bool clear) {
    if ((((!ime) || (!ime->io)) || (!ime->io->read)))
        return SGIME_ERR_IO;
    size_t size = 0;
    int r = ime->io->read(ime->io->ctx, ime->user_path, NULL, 0, (&size));
    ime->user_keep_file = false;
    if (((r == -1) || ((r == 0) && (size == 0))))
        return SGIME_OK;
    // ここから先、読めずに終わったら上書きもしない（learn.c と同じ）
    ime->user_keep_file = true;
    if (((r != 0) || (size > (512u * 1024u))))
        return SGIME_ERR_IO;
    char *buf = (char *)ime->alloc.alloc(ime->alloc.ctx, (size + 1));
    if ((!buf))
        return SGIME_ERR_MEMORY;
    size_t got = 0;
    r = ime->io->read(ime->io->ctx, ime->user_path, buf, size, (&got));
    if (((r != 0) || (got < size))) {
        ime->alloc.free(ime->alloc.ctx, buf);
        return SGIME_ERR_IO;
    }
    buf[got] = '\0';
    if (clear)
        drop_kind(ime, false); // 覚えた語は learn.log のほう
    char *p = buf;
    while ((*p)) {
        char *nl = strchr(p, '\n');
        if (nl)
            *nl = '\0';
        if (((*p) != '#')) {
            char *cols[4] = {0};
            int nc = 0;
            char *q = p;
            cols[(nc++)] = q;
            while (((*q) && (nc < 4))) {
                if (((*q) == '\t')) {
                    *q = '\0';
                    cols[(nc++)] = ((q + 1));
                }
                q++;
            }
            if ((nc >= 2)) {
                int cost = (((nc >= 4) ? parse_int(cols[3]) : 0));
                sgime_user_add_internal(ime, cols[0], cols[1],
                                        ((nc >= 3) ? cols[2] : NULL), cost);
            }
        }
        if ((!nl))
            break;
        p = ((nl + 1));
    }
    ime->alloc.free(ime->alloc.ctx, buf);
    ime->user_keep_file = false;
    return SGIME_OK;
}

int sgime_user_load_io(sgime_t *ime) {
    int r = user_read(ime, true);
    if ((r == SGIME_OK))
        ime->user_dirty = false;
    return r;
}

int sgime_user_save_io(sgime_t *ime) {
    if ((((!ime) || (!ime->io)) || (!ime->io->write)))
        return SGIME_ERR_IO;
    // 起動のとき読めていなければ、いま読んで合わせる。それでも読めなければ
    // 書かない。空に近い表で上書きすると、登録した語が全部消える
    if ((ime->user_keep_file && (user_read(ime, false) != SGIME_OK)))
        return SGIME_ERR_IO;
    sgime_buf_t b;
    sgime_buf_init((&b));
    const char *head = "# sgnanoime user dictionary\n"
                       "# reading<TAB>surface<TAB>pos<TAB>cost\n";
    if ((!sgime_buf_append(ime, (&b), head, strlen(head)))) {
        sgime_buf_free(ime, (&b));
        return SGIME_ERR_MEMORY;
    }
    for (uint32_t i = 0; (i < ime->n_users); (i++)) {
        const sgime_user_entry_t *e = (&ime->users[i]);
        if (e->learned)
            continue;
        const char *pos = sgime_dict_class_name_of(ime->dict, e->class_id);
        char cost[16];
        int cn = u32_to_dec(cost, e->cost);
        if (((((((((!sgime_buf_append(ime, (&b), e->reading,
                                      strlen(e->reading))) ||
                   (!sgime_buf_append(ime, (&b), "\t", 1))) ||
                  (!sgime_buf_append(ime, (&b), e->surface,
                                     strlen(e->surface)))) ||
                 (!sgime_buf_append(ime, (&b), "\t", 1))) ||
                (!sgime_buf_append(ime, (&b), pos, strlen(pos)))) ||
               (!sgime_buf_append(ime, (&b), "\t", 1))) ||
              (!sgime_buf_append(ime, (&b), cost, (size_t)cn))) ||
             (!sgime_buf_append(ime, (&b), "\n", 1)))) {
            sgime_buf_free(ime, (&b));
            return SGIME_ERR_MEMORY;
        }
    }
    // 写し終えたので、書いている間に変わった分は次の保存に回す
    ime->user_dirty = false;
    sgime_make_parent(ime, ime->user_path);
    int r = ime->io->write(ime->io->ctx, ime->user_path, b.p, b.len);
    sgime_buf_free(ime, (&b));
    if ((r != 0)) {
        ime->user_dirty = true;
        return SGIME_ERR_IO;
    }
    return SGIME_OK;
}

int sgime_user_load(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if ((!sgime_lang_is_ja(ime)))
        return SGIME_ERR_UNSUPPORTED;
    int r = sgime_user_load_io(ime);
    ime->last_error = r;
    return r;
}

int sgime_user_save(sgime_t *ime) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if ((!sgime_lang_is_ja(ime)))
        return SGIME_ERR_UNSUPPORTED;
    int r = sgime_user_save_io(ime);
    ime->last_error = r;
    return r;
}

int sgime_user_add(sgime_t *ime, const char *reading, const char *surface,
                   const char *pos, int cost) {
    if ((!ime))
        return SGIME_ERR_ARGUMENT;
    if (((!sgime_lang_is_ja(ime)) || (!ime->dict)))
        return SGIME_ERR_UNSUPPORTED;
    int r = sgime_user_add_internal(ime, reading, surface, pos, cost);
    if ((r < 0))
        ime->last_error = r;
    return r;
}

int sgime_user_remove(sgime_t *ime, int index) {
    if ((((!ime) || (index < 0)) || (index >= (int)ime->n_users)))
        return SGIME_ERR_ARGUMENT;
    if ((!sgime_lang_is_ja(ime)))
        return SGIME_ERR_UNSUPPORTED;
    const sgime_user_entry_t *e = (&ime->users[index]);
    sgime_log_forget(ime, e);
    if ((!e->learned))
        ime->user_dirty = true;
    sgime_user_drop(ime, (uint32_t)index);
    return SGIME_OK;
}

void sgime_user_clear(sgime_t *ime) {
    if (((!ime) || (!sgime_lang_is_ja(ime))))
        return;
    sgime_user_clear_internal(ime);
    ime->user_keep_file = false; // 頼まれて消すので、ファイルも消えてよい
}

int sgime_user_count(const sgime_t *ime) {
    return ((sgime_lang_is_ja(ime) ? (int)ime->n_users : 0));
}

const char *sgime_user_reading(const sgime_t *ime, int index) {
    if ((((!sgime_lang_is_ja(ime)) || (index < 0)) ||
         (index >= (int)ime->n_users)))
        return NULL;
    return ime->users[index].reading;
}

const char *sgime_user_surface(const sgime_t *ime, int index) {
    if ((((!sgime_lang_is_ja(ime)) || (index < 0)) ||
         (index >= (int)ime->n_users)))
        return NULL;
    return ime->users[index].surface;
}

int sgime_user_cost(const sgime_t *ime, int index) {
    if ((((!sgime_lang_is_ja(ime)) || (index < 0)) ||
         (index >= (int)ime->n_users)))
        return 0;
    return ime->users[index].cost;
}

const char *sgime_user_pos(const sgime_t *ime, int index) {
    if ((((!sgime_lang_is_ja(ime)) || (index < 0)) ||
         (index >= (int)ime->n_users)))
        return "";
    return sgime_dict_class_name_of(ime->dict, ime->users[index].class_id);
}
