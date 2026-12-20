// sgsh のキーと行の編集（2026-11-01）: 1 行の編集、履歴（打ちかけの頭で絞って上下でたどる）、ファイル名・コマンド名の補完、
// バックログの見返し（PgUp / PgDn、Shift+上下）
#include "sh_int.h"
#include <stdio.h>
#include <string.h>

bool filer_shot_busy(void); // src/filer/filer.c

// ---- キー ----
#define KQ 512u
static int
    *kq; // 静的な配列は SRAM に入るので、PSRAM のヒープから取る（edit_init）
static unsigned kq_head, kq_tail;

static void kq_push(int k) {
    const unsigned nx = (((kq_tail + 1u) % KQ));
    if ((nx == kq_head))
        return;
    kq[kq_tail] = k;
    kq_tail = nx;
}
void sh_unget_keys(const char *s) {
    while ((*s))
        kq_push((uint8_t)(*(s++)));
}

static int raw_key(void) {
    int k = SA->key(false);
    if ((k < 0))
        return -1;
    // UART（端末）から来た UTF-8 は 1 バイトずつ届くので、字にまとめる（2026-11-01）。先頭のバイト 0xC2〜0xF4 は特殊キーの番号
    // （0x81〜0xAC）と重ならない。続きのバイトは少し待つ
    if ((((k & SGX_KEY_UART) && ((k & 0xFF) >= 0xC2)) &&
         ((k & 0xFF) <= 0xF4))) {
        const unsigned b0 = (((unsigned)k & 0xFFu));
        const unsigned need =
            (((b0 >= 0xF0u) ? 3u : ((b0 >= 0xE0u) ? 2u : 1u)));
        uint32_t cp =
            ((b0 & ((b0 >= 0xF0u) ? 7u : ((b0 >= 0xE0u) ? 15u : 31u))));
        for (unsigned i = 0; (i < need); (i++)) {
            int c = -1;
            for (unsigned t = 0; ((t < 50u) && (c < 0)); (t++)) {
                c = SA->key(false);
                if ((c < 0))
                    SA->sleep_us(1000);
            }
            if (((c < 0) || ((c & 0xC0) != 0x80)))
                return 0xFFFD;
            cp = (((cp << 6) | ((unsigned)c & 63u)));
        }
        return (int)cp;
    }
    return ((k & (~SGX_KEY_UART)));
}

static bool kq_susp;

bool sh_poll_intr(void) {
    bool intr = false;
    for (;;) {
        const int k = raw_key();
        if ((k < 0))
            break;
        if ((k == 0x03))
            intr = true;
        else if ((k == 0x1A))
            kq_susp = true;
        else
            kq_push(k);
    }
    return intr;
}
bool sh_take_susp(void) {
    const bool s = kq_susp;
    kq_susp = false;
    return s;
}

int sh_key(bool wait) {
    for (;;) {
        if ((kq_head != kq_tail)) {
            const int k = kq[kq_head];
            kq_head = (((kq_head + 1u) % KQ));
            return k;
        }
        const int k = raw_key();
        if ((k >= 0))
            return k;
        if ((!wait))
            return -1;
        { // Alt+PrintScreen の写しが終わったら描き直す（進みの窓がシェルの画面の上に描かれる）
            static bool shot_was;
            const bool b = filer_shot_busy();
            if ((shot_was && (!b)))
                term_force_redraw();
            shot_was = b;
        }
        if (sh_draw_ok())
            term_flush();
        if (SA->stop_requested())
            return -1;
        SA->sleep_us(8000);
    }
}

// ---- 履歴 ----
#define HMAX 1000u
static char **hist;
static unsigned h_first, h_count,
    h_number0 = 1; // h_number0: hist[h_first] の番号

static unsigned hist_limit(void) {
    // SRAM 単体等の小ヒープ（44 KB）で履歴がシェルヒープを食い潰さないよう上限を抑える
    return ((sh_mem_total_bytes() < (128u * 1024u)) ? 24u : HMAX);
}

void hist_add(const char *line) {
    if ((!line[0]))
        return;
    if ((h_count && (!strcmp(hist[(((h_first + h_count) - 1u) % HMAX)], line))))
        return; // 続けて同じものは 1 つに
    const unsigned lim = hist_limit();
    while ((h_count >= lim)) {
        sh_free(hist[h_first]);
        h_first = (((h_first + 1u) % HMAX));
        h_count--;
        h_number0++;
    }
    char *d = sh_alloc((strlen(line) + 1u));
    if ((!d))
        return;
    strcpy(d, line);
    hist[((h_first + h_count) % HMAX)] = d;
    h_count++;
}
unsigned hist_count(void) {
    return h_count;
}
unsigned hist_first_number(void) {
    return h_number0;
}
const char *hist_get_number(unsigned num) {
    if (((num < h_number0) || (num >= (h_number0 + h_count))))
        return NULL;
    return hist[((h_first + (num - h_number0)) % HMAX)];
}
static const char *hist_at(unsigned i) {
    return hist[((h_first + i) % HMAX)];
} // 0 = いちばん古い
void hist_clear(void) {
    for (unsigned i = 0; (i < h_count); (i++))
        sh_free(hist[((h_first + i) % HMAX)]);
    h_first = ((h_count = 0));
}
void hist_load(const char *path) {
    sgx_stat_t s;
    if ((((SA->stat(path, (&s)) || s.is_dir) || (s.size == 0)) ||
         (s.size > (512u * 1024u))))
        return;
    if (((sh_mem_total_bytes() < (128u * 1024u)) &&
         ((s.size + 1u) > (sh_mem_free_bytes() / 2u))))
        return;
    char *b = sh_alloc((s.size + 1u));
    if ((!b))
        return;
    uint32_t got = 0;
    if ((SA->read_file(path, b, s.size, (&got)) == 0)) {
        b[got] = 0;
        char *p = b;
        while ((*p)) {
            char *e = strchr(p, '\n');
            if (e)
                *e = 0;
            size_t L = strlen(p);
            if ((L && (p[(L - 1u)] == '\r')))
                p[(L - 1u)] = 0;
            hist_add(p);
            if ((!e))
                break;
            p = ((e + 1));
        }
    }
    sh_free(b);
}
void hist_save(const char *path, unsigned keep) {
    unsigned from = (((h_count > keep) ? (h_count - keep) : 0u));
    // SRAM 単体等の小ヒープで sbuf 倍増による sh_oom を起こさないよう、
    // 必要バイト数を先に数えて sh_alloc で確保し、収まらなければ古い行から削る
    // （reboot / bootsel の中断を防ぐ）。
    while (true) {
        size_t total = 0;
        for (unsigned i = from; (i < h_count); (i++))
            total += strlen(hist_at(i)) + 1u;
        if ((total == 0u)) {
            SA->write_file(path, "", 0u);
            return;
        }
        char *buf = sh_alloc(total);
        if (buf) {
            char *p = buf;
            for (unsigned i = from; (i < h_count); (i++)) {
                const char *s = hist_at(i);
                const size_t n = strlen(s);
                memcpy(p, s, n);
                p += n;
                (*p++) = '\n';
            }
            SA->write_file(path, buf, (uint32_t)total);
            sh_free(buf);
            return;
        }
        if ((from >= h_count))
            return;
        unsigned rem = h_count - from;
        from += ((rem > 1u) ? (rem / 2u) : 1u);
    }
}

// ---- 行の編集 ----
#define LMAX 1024u
static uint32_t *lb;
static unsigned ln, lp;
static int srow; // 行の始まり（プロンプトのあと）の端末の行
static unsigned scol;
static uint32_t *kill_buf;
static unsigned kill_n;
static uint32_t *rest_buf;

bool edit_init(void) {
    kq = sh_alloc((sizeof(int) * KQ));
    hist = sh_alloc((sizeof(char *) * HMAX));
    lb = sh_alloc((sizeof(uint32_t) * LMAX));
    kill_buf = sh_alloc((sizeof(uint32_t) * LMAX));
    rest_buf = sh_alloc((sizeof(uint32_t) * LMAX));
    kq_head = ((kq_tail = 0));
    h_first = ((h_count = 0));
    h_number0 = 1;
    kill_n = 0;
    return (((((kq && hist) && lb) && kill_buf) && rest_buf));
}

static unsigned to_utf8(const uint32_t *cp, unsigned n, char *out,
                        unsigned max) {
    unsigned o = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        const uint32_t c = cp[i];
        char t[4];
        unsigned k;
        if ((c < 0x80u)) {
            t[0] = (char)c;
            k = 1;
        } else if ((c < 0x800u)) {
            t[0] = (char)(0xC0u | (c >> 6));
            t[1] = (char)(0x80u | (c & 63u));
            k = 2;
        } else if ((c < 0x10000u)) {
            t[0] = (char)(0xE0u | (c >> 12));
            t[1] = (char)(0x80u | ((c >> 6) & 63u));
            t[2] = (char)(0x80u | (c & 63u));
            k = 3;
        } else {
            t[0] = (char)(0xF0u | (c >> 18));
            t[1] = (char)(0x80u | ((c >> 12) & 63u));
            t[2] = (char)(0x80u | ((c >> 6) & 63u));
            t[3] = (char)(0x80u | (c & 63u));
            k = 4;
        }
        if (((o + k) >= max))
            break;
        memcpy((out + o), t, k);
        o += k;
    }
    out[o] = 0;
    return o;
}
static unsigned from_utf8(const char *s, uint32_t *out, unsigned max) {
    unsigned n = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (((*p) && (n < max))) {
        uint32_t c;
        unsigned k;
        if (((*p) < 0x80u)) {
            c = (*p);
            k = 1;
        } else if (((*p) < 0xE0u)) {
            c = (((*p) & 31u));
            k = 2;
        } else if (((*p) < 0xF0u)) {
            c = (((*p) & 15u));
            k = 3;
        } else {
            c = (((*p) & 7u));
            k = 4;
        }
        unsigned j = 1;
        for (; ((j < k) && p[j]); (j++))
            c = (((c << 6) | (p[j] & 63u)));
        p += j;
        out[(n++)] = c;
    }
    return n;
}

static void redraw(void) {
    const unsigned TRn = term_rows(), TCn = term_cols();
    // 字の置き場を、端末と同じ決まり（幅の広い字は入らなければ次の行）で数える
    unsigned col = scol, row = 0, crow = 0, ccol = scol;
    for (unsigned i = 0; (i < ln); (i++)) {
        const unsigned w = term_cell_width(lb[i]);
        if (((col + w) > TCn)) {
            row++;
            col = 0;
        }
        if ((i == lp)) {
            crow = row;
            ccol = col;
        }
        col += w;
    }
    unsigned erow = row, ecol = col;
    if ((ecol >= TCn)) {
        erow++;
        ecol = 0;
    }
    if ((lp >= ln)) {
        crow = erow;
        ccol = ecol;
    }
    while ((((srow + (int)erow) > ((int)TRn - 1)) && (srow > 0))) {
        term_scroll_up_bottom();
        srow--;
    }
    term_goto((unsigned)srow, scol);
    char t[LMAX * 4u + 1u];
    const unsigned n = to_utf8(lb, ln, t, sizeof t);
    // 書くと端末が自分で折り返す。ログには写さない（Enter のときに 1 行だけ写す）
    term_out_nolog(t, n);
    if ((((ecol == 0) && (erow > 0)) && ((srow + (int)erow) <= ((int)TRn - 1))))
        term_goto((unsigned)(srow + (int)erow), 0);
    term_erase_below();
    int r = ((srow + (int)crow));
    if ((r > ((int)TRn - 1)))
        r = (((int)TRn - 1));
    term_goto((unsigned)r, ccol);
}

static void insert_cps(const uint32_t *c, unsigned n) {
    if (((ln + n) > (LMAX - 1u)))
        n = (((LMAX - 1u) - ln));
    memmove((&lb[(lp + n)]), (&lb[lp]), (sizeof(uint32_t) * (ln - lp)));
    memcpy((&lb[lp]), c, (sizeof(uint32_t) * n));
    ln += n;
    lp += n;
}
static void insert_str(const char *s) {
    uint32_t t[LMAX];
    const unsigned n = from_utf8(s, t, LMAX);
    insert_cps(t, n);
}
static void set_line(const char *s) {
    ln = from_utf8(s, lb, (LMAX - 1u));
    lp = ln;
}

// ---- 補完 ----
typedef struct {
    char **v;
    unsigned n, cap;
    bool *dir;
} names_t;
static void names_add(const char *name, bool is_dir, void *user) {
    names_t *m = user;
    if ((m->n == m->cap)) {
        const unsigned c = ((m->cap ? (m->cap * 2u) : 32u));
        char **nv = sh_alloc((sizeof(char *) * c));
        bool *nd = sh_alloc((sizeof(bool) * c));
        if (((!nv) || (!nd))) {
            sh_free(nv);
            sh_free(nd);
            return;
        }
        if (m->n) {
            memcpy(nv, m->v, (sizeof(char *) * m->n));
            memcpy(nd, m->dir, (sizeof(bool) * m->n));
        }
        sh_free(m->v);
        sh_free(m->dir);
        m->v = nv;
        m->dir = nd;
        m->cap = c;
    }
    for (unsigned i = 0; (i < m->n); (i++))
        if ((!strcmp(m->v[i], name)))
            return;
    char *d = sh_alloc((strlen(name) + 1u));
    if ((!d))
        return;
    strcpy(d, name);
    m->v[m->n] = d;
    m->dir[m->n] = is_dir;
    m->n++;
}
static void names_free(names_t *m) {
    for (unsigned i = 0; (i < m->n); (i++))
        sh_free(m->v[i]);
    sh_free(m->v);
    sh_free(m->dir);
    memset(m, 0, sizeof *m);
}
static char lower(char c) {
    return ((((c >= 'A') && (c <= 'Z')) ? (char)(c + 32) : c));
}
static bool prefix_ci(const char *s, const char *p) {
    while ((*p)) {
        if ((lower((*s)) != lower((*p))))
            return false;
        s++;
        p++;
    }
    return true;
}

typedef struct {
    names_t *m;
    const char *prefix;
} filt_t;
static void filt_add(const char *name, bool is_dir, void *user) {
    filt_t *f = user;
    if (prefix_ci(name, f->prefix))
        names_add(name, is_dir, f->m);
}

static void list_matches(const names_t *m, const char *prompt) {
    term_outs("\r\n");
    unsigned w = 0;
    for (unsigned i = 0; (i < m->n); (i++)) {
        unsigned L = (((unsigned)strlen(m->v[i]) + (m->dir[i] ? 1u : 0u)));
        if ((L > w))
            w = L;
    }
    w += 2u;
    const unsigned per = (((w < term_cols()) ? (term_cols() / w) : 1u));
    for (unsigned i = 0; (i < m->n); (i++)) {
        char t[300];
        snprintf(t, sizeof t, "%s%s", m->v[i], (m->dir[i] ? "/" : ""));
        term_outs(t);
        if (((((i + 1u) % per) == 0) || ((i + 1u) == m->n)))
            term_outs("\r\n");
        else
            for (unsigned k = (unsigned)strlen(t); (k < w); (k++))
                term_outs(" ");
    }
    term_outs(prompt);
    unsigned r, c;
    term_cursor_pos((&r), (&c));
    srow = (int)r;
    scol = c;
}

static bool is_sep(uint32_t c) {
    return ((((((((((c == ' ') || (c == '\t')) || (c == ';')) || (c == '|')) ||
                 (c == '&')) ||
                (c == '<')) ||
               (c == '>')) ||
              (c == '(')) ||
             (c == '`')));
}

// 語の頭 ws がコマンドの位置か（前が ; | & ` か行の頭。空白と ( は飛ばす）
static bool cmp_is_first(unsigned ws) {
    for (unsigned i = ws; (i > 0); (i--)) {
        const uint32_t c = lb[(i - 1u)];
        if ((((c == ' ') || (c == '\t')) || (c == '(')))
            continue;
        return (((((c == ';') || (c == '|')) || (c == '&')) || (c == '`')));
    }
    return true;
}

// 打った語をフォルダの部分（/ まで。X: は X:/）と名前の頭に分ける
static void cmp_split(const char *word, char *dirpart, char *base) {
    const char *slash = strrchr(word, '/');
    if (slash) {
        memcpy(dirpart, word, ((size_t)(slash - word) + 1u));
        dirpart[((slash - word) + 1)] = 0;
        strcpy(base, (slash + 1));
    } else if (((strlen(word) >= 2u) && (word[1] == ':'))) {
        strcpy(dirpart, word);
        dirpart[2] = 0;
        strcat(dirpart, "/");
        strcpy(base, (word + 2));
    } else {
        dirpart[0] = 0;
        strcpy(base, word);
    }
}

// 候補の共通の頭の長さ（大文字小文字を区別しない）
static size_t cmp_common(const names_t *m) {
    size_t common = strlen(m->v[0]);
    for (unsigned i = 1; (i < m->n); (i++)) {
        size_t k = 0;
        while ((((k < common) && m->v[i][k]) &&
                (lower(m->v[i][k]) == lower(m->v[0][k]))))
            k++;
        common = k;
    }
    return common;
}

// 候補の名前を入れる。空白などは \ で逃がし、UTF-8 は字ごとに
static void cmp_insert_name(const char *p) {
    for (; (*p); (p++)) {
        if (strchr(" &;|()'\"", (*p)))
            insert_str("\\");
        if (((uint8_t)(*p) >= 0x80u)) {
            const char *q = p;
            // 続きのバイトは 3 つまで（壊れた UTF-8 で t[8] を越えていた。
            // 監査 M2-9）
            while (((((uint8_t)q[1] & 0xC0u) == 0x80u) && ((q - p) < 3)))
                q++;
            char t[8];
            memcpy(t, p, ((size_t)(q - p) + 1u));
            t[((q - p) + 1)] = 0;
            insert_str(t);
            p = q;
        } else {
            const char one[2] = {(*p), 0};
            insert_str(one);
        }
    }
}

// 打った語（lb[ws, lp)）を dirpart + 置き換えの字に替え、カーソルの後ろ
// （rest）を戻す。カーソルは置き換えの後ろ
static void cmp_replace(unsigned ws, const char *dirpart, const char *add,
                        const names_t *one, const uint32_t *rest,
                        unsigned rn) {
    ln = ws;
    lp = ws;
    insert_str(dirpart);
    if (one) {
        cmp_insert_name(one->v[0]);
        insert_str((one->dir[0] ? "/" : " "));
    } else
        insert_str(add);
    const unsigned keep = lp;
    insert_cps(rest, rn);
    lp = keep;
}

static void complete(const char *prompt, bool listing) {
    unsigned ws = lp;
    while (((ws > 0) && (!is_sep(lb[(ws - 1u)]))))
        ws--;
    const bool first = cmp_is_first(ws);
    char word[LMAX * 4u + 1u];
    to_utf8((&lb[ws]), (lp - ws), word, sizeof word);
    char dirpart[LMAX * 4u + 1u], base[LMAX * 4u + 1u];
    cmp_split(word, dirpart, base);
    names_t m = {0};
    filt_t f = {(&m), base};
    if ((first && (!dirpart[0])))
        sh_complete_commands(base, names_add, (&m));
    char abs[300];
    if (sh_resolve((dirpart[0] ? dirpart : "."), abs, sizeof abs))
        sh_list_dir(abs, filt_add, (&f));
    if ((m.n == 0)) {
        names_free((&m));
        return;
    }
    // 打った語を候補の綴りに置き換える。カーソルの後ろはそのまま残す
    uint32_t *rest = rest_buf;
    const unsigned rn = ((ln - lp));
    memcpy(rest, (&lb[lp]), (sizeof(uint32_t) * rn));
    if (((!listing) && (m.n == 1u)))
        cmp_replace(ws, dirpart, NULL, (&m), rest, rn);
    else {
        // 共通の頭まで足す。足せなければ候補を並べる
        const size_t common = cmp_common((&m));
        if (((common > strlen(base)) && (!listing))) {
            char add[300];
            snprintf(add, sizeof add, "%.*s", (int)common, m.v[0]);
            cmp_replace(ws, dirpart, add, NULL, rest, rn);
        } else
            list_matches((&m), prompt);
    }
    names_free((&m));
}

// 行の編集の続き（edit_line の 1 つのキーの結果）。EL_GO は行の編集を続ける
#define EL_GO (-1000)

// 履歴をたどる状態: nav は「いま出している履歴の位置」（h_count = 打っている行）
typedef struct {
    unsigned nav;
    bool navigating;
    char prefix[LMAX * 4u + 1u];
    char saved[LMAX * 4u + 1u];
} hnav_t;

// 未確定の字をカーソルの位置に、候補の窓を重ねる（2026-11-15）。描いたら true。
// 画面の無いシェルの表には無い（監査 M2-10）
static bool el_ime_draw(void) {
    if ((!(SA->ime_composing && SA->ime_composing())))
        return false;
    unsigned row, c;
    term_cursor_pos((&row), (&c));
    if ((c >= term_cols()))
        c = ((term_cols() - 1u));
    (void)SA->ime_draw(c, row, (term_cols() - c),
                       ((SGX_T_FG(15) | SGX_T_BG_TRANS) | SGX_T_UNDER));
    return true;
}

// IME が先に見る（Ctrl+Space でオン・オフ。確定した字は行へ。2026-11-15）。
// IME が取ったキーなら true
static bool el_ime_key(int k) {
    char c[1024]; // 長い文をまとめて確定しても末尾を落とさない
    if ((!(SA->ime_key && SA->ime_key(k, c, sizeof c))))
        return false;
    if (c[0])
        insert_str(c);
    return true;
}

// バックログを見るキー（PgUp・PgDn・Shift+上下）。取ったキーなら true。
// 見ている最中のほかのキーは見るのをやめ、ESC はそこで捨てる
static bool el_backlog_key(int k) {
    const bool shift = SA->key_down(SGX_KEY_SHIFT);
    if (((k == SGX_KEY_PGUP) || (shift && (k == SGX_KEY_UP)))) {
        term_view_scroll(((k == SGX_KEY_PGUP) ? ((int)term_rows() - 1) : 1));
        return true;
    }
    if (((k == SGX_KEY_PGDN) || (shift && (k == SGX_KEY_DOWN)))) {
        term_view_scroll(
            ((k == SGX_KEY_PGDN) ? (-((int)term_rows() - 1)) : -1));
        return true;
    }
    if (term_view_active()) {
        term_view_reset();
        if ((k == SGX_KEY_ESC))
            return true;
    }
    return false;
}

// 履歴を上へ: 打ちかけの頭で始まり、いまの行と違うものを探す
static void hist_up(hnav_t *h) {
    unsigned i = h->nav;
    while ((i > 0)) {
        i--;
        const char *s = hist_at(i);
        if (((!strncmp(s, h->prefix, strlen(h->prefix))) &&
             strcmp(s, h->saved))) {
            h->nav = i;
            set_line(s);
            return;
        }
    }
}

// 履歴を下へ: 無ければ打ちかけの行へ戻る
static void hist_down(hnav_t *h) {
    unsigned i = h->nav;
    while (((i + 1u) < h_count)) {
        i++;
        const char *s = hist_at(i);
        if ((!strncmp(s, h->prefix, strlen(h->prefix)))) {
            h->nav = i;
            set_line(s);
            return;
        }
    }
    h->nav = h_count;
    set_line(h->saved);
}

// 履歴をたどるキー（上・下・Ctrl-P・Ctrl-N）。取ったキーなら true
static bool el_history_key(int k, bool use_history, hnav_t *h) {
    const bool up = (((k == SGX_KEY_UP) || (k == 0x10)));
    if (((!up) && (!((k == SGX_KEY_DOWN) || (k == 0x0E))))) {
        h->navigating = false;
        return false;
    }
    if ((!use_history))
        return true;
    if ((!h->navigating)) {
        to_utf8(lb, lp, h->prefix, sizeof h->prefix);
        to_utf8(lb, ln, h->saved, sizeof h->saved);
        h->nav = h_count;
        h->navigating = true;
    }
    if (up)
        hist_up(h);
    else
        hist_down(h);
    return true;
}

// lb[i] を消して詰める
static void el_delete_at(unsigned i) {
    memmove((&lb[i]), (&lb[(i + 1u)]), (sizeof(uint32_t) * ((ln - i) - 1u)));
    ln--;
}

// lb[from..to) を切り取って kill_buf へ（Ctrl-K・Ctrl-U・Ctrl-W）。カーソルは from
static void el_kill(unsigned from, unsigned to) {
    kill_n = ((to - from));
    memcpy(kill_buf, (&lb[from]), (sizeof(uint32_t) * kill_n));
    memmove((&lb[from]), (&lb[to]), (sizeof(uint32_t) * (ln - to)));
    ln -= kill_n;
    lp = from;
}

// Ctrl-W: カーソルの前の語（前の空白も）の頭
static unsigned word_start(void) {
    unsigned s = lp;
    while (((s > 0) && (lb[(s - 1u)] == ' ')))
        s--;
    while (((s > 0) && (lb[(s - 1u)] != ' ')))
        s--;
    return s;
}

// カーソルを動かすキー。取ったキーなら true
static bool el_move_key(int k) {
    if (((k == SGX_KEY_LEFT) || (k == 0x02))) {
        if ((lp > 0))
            lp--;
    } else if (((k == SGX_KEY_RIGHT) || (k == 0x06))) {
        if ((lp < ln))
            lp++;
    } else if (((k == SGX_KEY_HOME) || (k == 0x01)))
        lp = 0;
    else if (((k == SGX_KEY_END) || (k == 0x05)))
        lp = ln;
    else
        return false;
    return true;
}

// 字を消す・切り取る・貼るキー。取ったキーなら true
static bool el_edit_key(int k) {
    switch (k) {
    case SGX_KEY_BS:
        if ((lp > 0)) {
            el_delete_at((lp - 1u));
            lp--;
        }
        return true;
    case SGX_KEY_DEL:
        if ((lp < ln))
            el_delete_at(lp);
        return true;
    case 0x0B:
        el_kill(lp, ln);
        return true;
    case 0x15:
        el_kill(0, lp);
        return true;
    case 0x17:
        el_kill(word_start(), lp);
        return true;
    case 0x19:
        insert_cps(kill_buf, kill_n);
        return true;
    default:
        return false;
    }
}

// ESC: 端末の答え（ESC [ ... R など、先読みに積んだもの）はキーではないので
// 読み捨てる。ESC だけなら行を消す
static void el_esc(void) {
    if (((kq_head != kq_tail) &&
         (((kq[kq_head] == '[') || (kq[kq_head] == ']')) ||
          (kq[kq_head] == 'O')))) {
        kq_head = (((kq_head + 1u) % KQ));
        while ((kq_head != kq_tail)) {
            const int c = kq[kq_head];
            kq_head = (((kq_head + 1u) % KQ));
            if (((c >= 0x40) && (c <= 0x7E)))
                break;
        }
        return;
    }
    ln = ((lp = 0));
}

// 画面を消して、行を上に描き直す（Ctrl-L）
static void el_clear_screen(const char *prompt) {
    unsigned r, col;
    term_clear_to_backlog();
    term_outs(prompt);
    term_cursor_pos((&r), (&col));
    srow = (int)r;
    scol = col;
}

// 行を終えるキー（Enter・Ctrl-C・空の行の Ctrl-D）。終えたら返す値、ほかは EL_GO
static int el_finish_key(int k, const char *prompt, char *buf, unsigned max) {
    if (((k == SGX_KEY_ENTER) || (k == 0x0A))) {
        lp = ln;
        redraw();
        term_outs_nolog("\r\n");
        const unsigned n = to_utf8(lb, ln, buf, max);
        SA->log(prompt, (unsigned)strlen(prompt));
        SA->log(buf, n);
        SA->log("\r\n", 2);
        return (int)n;
    }
    if ((k == 0x03)) {
        lp = ln;
        redraw();
        term_outs("^C\r\n");
        buf[0] = 0;
        return -2;
    }
    if (((k == 0x04) && (ln == 0))) {
        term_outs("\r\n");
        return -1;
    }
    return EL_GO;
}

// ほかのキー（Ctrl-D・Ctrl-L・ESC・Tab・字）
static void el_other_key(int k, const char *prompt, bool last_tab) {
    switch (k) {
    case 0x04: // 行の途中は字を消す。行の終わりは候補を並べる（csh と同じ）
        if ((lp < ln))
            el_delete_at(lp);
        else
            complete(prompt, true);
        break;
    case 0x0C:
        el_clear_screen(prompt);
        break;
    case SGX_KEY_ESC:
        el_esc();
        break;
    case SGX_KEY_TAB:
        complete(prompt, last_tab);
        break;
    default:
        if ((((k >= 0x20) && (k < 0x7F)) || (k >= 0x100))) {
            const uint32_t cp = (uint32_t)k;
            insert_cps((&cp), 1);
        }
        break;
    }
}

// 1 つのキーを行に当てる。行を終えたら返す値、ほかは EL_GO
static int el_key(int k, const char *prompt, char *buf, unsigned max,
                  bool use_history, hnav_t *h, bool *last_tab) {
    if (el_ime_key(k)) {
        h->navigating = false;
        *last_tab = false;
        return EL_GO;
    }
    if (el_backlog_key(k))
        return EL_GO;
    if (el_history_key(k, use_history, h)) {
        if (use_history) // 履歴を使わない行の上下は何もしない（Tab の続きも残す）
            *last_tab = false;
        return EL_GO;
    }
    const int r = el_finish_key(k, prompt, buf, max);
    if ((r != EL_GO))
        return r;
    if (((!el_move_key(k)) && (!el_edit_key(k))))
        el_other_key(k, prompt, (*last_tab));
    *last_tab = ((k == SGX_KEY_TAB));
    return EL_GO;
}

int edit_line(const char *prompt, char *buf, unsigned max, bool use_history) {
    term_view_reset();
    term_outs(prompt);
    unsigned r, col;
    term_cursor_pos((&r), (&col));
    if ((col >= term_cols())) {
        term_outs("\r\n");
        term_cursor_pos((&r), (&col));
    }
    srow = (int)r;
    scol = col;
    ln = ((lp = 0));
    hnav_t h; // 前と同じくスタックに（.bss に置くと SRAM が 8KB 減る）
    h.nav = h_count;
    h.navigating = false;
    h.prefix[0] = 0;
    h.saved[0] = 0;
    bool last_tab = false;
    bool ime_drew = false;
    for (;;) {
        redraw();
        // IME の字と窓は端末の写しに直接書かれる。全部を送り直して消す
        if (ime_drew)
            term_force_redraw();
        if (sh_draw_ok())
            term_flush();
        ime_drew = el_ime_draw();
        const int k = sh_key(true);
        if ((k < 0))
            return -1;
        const int res =
            el_key(k, prompt, buf, max, use_history, (&h), (&last_tab));
        if ((res != EL_GO)) {
            if (ime_drew)
                term_force_redraw();
            if (sh_draw_ok())
                term_flush();
            return res;
        }
    }
}
