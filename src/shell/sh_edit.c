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

void hist_add(const char *line) {
    if ((!line[0]))
        return;
    if ((h_count && (!strcmp(hist[(((h_first + h_count) - 1u) % HMAX)], line))))
        return; // 続けて同じものは 1 つに
    char *d = sh_alloc((strlen(line) + 1u));
    if ((!d))
        return;
    strcpy(d, line);
    if ((h_count == HMAX)) {
        sh_free(hist[h_first]);
        h_first = (((h_first + 1u) % HMAX));
        h_count--;
        h_number0++;
    }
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
    sbuf_t b = {0};
    const unsigned from = (((h_count > keep) ? (h_count - keep) : 0u));
    for (unsigned i = from; (i < h_count); (i++)) {
        sb_adds((&b), hist_at(i));
        sb_addc((&b), '\n');
    }
    SA->write_file(path, sb_str((&b)), b.n);
    sb_free((&b));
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

static void complete(const char *prompt, bool listing) {
    unsigned ws = lp;
    while (((ws > 0) && (!is_sep(lb[(ws - 1u)]))))
        ws--;
    bool first = true;
    for (unsigned i = ws; (i > 0); (i--)) {
        const uint32_t c = lb[(i - 1u)];
        if ((((c == ' ') || (c == '\t')) || (c == '(')))
            continue;
        if (((((c == ';') || (c == '|')) || (c == '&')) || (c == '`')))
            break;
        first = false;
        break;
    }
    char word[LMAX * 4u + 1u];
    to_utf8((&lb[ws]), (lp - ws), word, sizeof word);
    const char *slash = strrchr(word, '/');
    char dirpart[LMAX * 4u + 1u], base[LMAX * 4u + 1u];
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
    // 打った語（lb[ws, lp)）を候補の綴りに置き換える。カーソルの後ろはそのまま残す
    uint32_t *rest = rest_buf;
    const unsigned rn = ((ln - lp));
    memcpy(rest, (&lb[lp]), (sizeof(uint32_t) * rn));
    if ((listing || (m.n > 1u))) {
        // 共通の頭まで足す。足せなければ候補を並べる
        size_t common = strlen(m.v[0]);
        for (unsigned i = 1; (i < m.n); (i++)) {
            size_t k = 0;
            while ((((k < common) && m.v[i][k]) &&
                    (lower(m.v[i][k]) == lower(m.v[0][k]))))
                k++;
            common = k;
        }
        if (((common > strlen(base)) && (!listing))) {
            char add[300];
            snprintf(add, sizeof add, "%.*s", (int)common, m.v[0]);
            ln = ws;
            lp = ws;
            insert_str(dirpart);
            insert_str(add);
            const unsigned keep = lp;
            insert_cps(rest, rn);
            lp = keep;
        } else
            list_matches((&m), prompt);
    } else {
        ln = ws;
        lp = ws;
        insert_str(dirpart);
        for (const char *p = m.v[0]; (*p); (p++)) { // 空白などは \ で逃がす
            if ((((((((((*p) == ' ') || ((*p) == '&')) || ((*p) == ';')) ||
                     ((*p) == '|')) ||
                    ((*p) == '(')) ||
                   ((*p) == ')')) ||
                  ((*p) == '\'')) ||
                 ((*p) == '"')))
                insert_str("\\");
            if (((uint8_t)(*p) >= 0x80u)) {
                const char *q = p;
                // 続きのバイトは 3 つまで（壊れた UTF-8 で t[8] を越えていた。監査 M2-9）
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
        insert_str((m.dir[0] ? "/" : " "));
        const unsigned keep = lp;
        insert_cps(rest, rn);
        lp = keep;
    }
    names_free((&m));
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
    // 履歴をたどる状態: nav は「いま出している履歴の位置」（h_count = 打っている行）
    unsigned nav = h_count;
    bool navigating = false;
    char prefix[LMAX * 4u + 1u] = "";
    char saved[LMAX * 4u + 1u] = "";
    bool last_tab = false;
    bool ime_drew = false;
    for (;;) {
        redraw();
        if (ime_drew) {
            term_force_redraw();
            ime_drew = false;
        } // IME の字と窓は端末の写しに直接書かれる。全部を送り直して消す
        if (sh_draw_ok())
            term_flush();
        if ((SA->ime_composing && SA->ime_composing())) { // 未確定の字をカーソルの位置に、候補の窓を重ねる（2026-11-15）。画面の無いシェルの表には無い（監査 M2-10）
            unsigned row, c;
            term_cursor_pos((&row), (&c));
            if ((c >= term_cols()))
                c = ((term_cols() - 1u));
            (void)SA->ime_draw(c, row, (term_cols() - c),
                               ((SGX_T_FG(15) | SGX_T_BG_TRANS) | SGX_T_UNDER));
            ime_drew = true;
        }
        const int k = sh_key(true);
        if ((k < 0))
            return -1;
        { // IME が先に見る（Ctrl+Space でオン・オフ。確定した字は行へ。2026-11-15）
            char c[256];
            if ((SA->ime_key && SA->ime_key(k, c, sizeof c))) {
                if (c[0])
                    insert_str(c);
                navigating = false;
                last_tab = false;
                continue;
            }
        }
        // バックログを見る
        const bool shift = SA->key_down(SGX_KEY_SHIFT);
        if (((k == SGX_KEY_PGUP) || (shift && (k == SGX_KEY_UP)))) {
            term_view_scroll(
                ((k == SGX_KEY_PGUP) ? ((int)term_rows() - 1) : 1));
            continue;
        }
        if (((k == SGX_KEY_PGDN) || (shift && (k == SGX_KEY_DOWN)))) {
            term_view_scroll(
                ((k == SGX_KEY_PGDN) ? (-((int)term_rows() - 1)) : -1));
            continue;
        }
        if (term_view_active()) {
            term_view_reset();
            if ((k == SGX_KEY_ESC))
                continue;
        }
        const bool tab = ((k == SGX_KEY_TAB));
        if (((((k == SGX_KEY_UP) || (k == 0x10)) || (k == SGX_KEY_DOWN)) ||
             (k == 0x0E))) {
            if ((!use_history))
                continue;
            const bool up = (((k == SGX_KEY_UP) || (k == 0x10)));
            if ((!navigating)) {
                to_utf8(lb, lp, prefix, sizeof prefix);
                to_utf8(lb, ln, saved, sizeof saved);
                nav = h_count;
                navigating = true;
            }
            if (up) {
                unsigned i = nav;
                while ((i > 0)) {
                    i--;
                    const char *h = hist_at(i);
                    if (((!strncmp(h, prefix, strlen(prefix))) &&
                         strcmp(h, saved))) {
                        nav = i;
                        set_line(h);
                        break;
                    }
                }
            } else {
                unsigned i = nav;
                bool found = false;
                while (((i + 1u) < h_count)) {
                    i++;
                    const char *h = hist_at(i);
                    if ((!strncmp(h, prefix, strlen(prefix)))) {
                        nav = i;
                        set_line(h);
                        found = true;
                        break;
                    }
                }
                if ((!found)) {
                    nav = h_count;
                    set_line(saved);
                }
            }
            last_tab = false;
            continue;
        }
        navigating = false;
        switch (k) {
        case SGX_KEY_ENTER:
        case 0x0A: {
            lp = ln;
            redraw();
            term_outs_nolog("\r\n");
            const unsigned n = to_utf8(lb, ln, buf, max);
            SA->log(prompt, (unsigned)strlen(prompt));
            SA->log(buf, n);
            SA->log("\r\n", 2);
            return (int)n;
        }
        case 0x03:
            lp = ln;
            redraw();
            term_outs("^C\r\n");
            buf[0] = 0;
            return -2;
        case 0x04:
            if ((ln == 0)) {
                term_outs("\r\n");
                return -1;
            }
            if ((lp < ln)) {
                memmove((&lb[lp]), (&lb[(lp + 1u)]),
                        (sizeof(uint32_t) * ((ln - lp) - 1u)));
                ln--;
            } else
                complete(
                    prompt,
                    true); // 行の終わりの Ctrl-D: 候補を並べる（csh と同じ）
            break;
        case SGX_KEY_BS:
            if ((lp > 0)) {
                memmove((&lb[(lp - 1u)]), (&lb[lp]),
                        (sizeof(uint32_t) * (ln - lp)));
                lp--;
                ln--;
            }
            break;
        case SGX_KEY_DEL:
            if ((lp < ln)) {
                memmove((&lb[lp]), (&lb[(lp + 1u)]),
                        (sizeof(uint32_t) * ((ln - lp) - 1u)));
                ln--;
            }
            break;
        case SGX_KEY_LEFT:
        case 0x02:
            if ((lp > 0))
                lp--;
            break;
        case SGX_KEY_RIGHT:
        case 0x06:
            if ((lp < ln))
                lp++;
            break;
        case SGX_KEY_HOME:
        case 0x01:
            lp = 0;
            break;
        case SGX_KEY_END:
        case 0x05:
            lp = ln;
            break;
        case 0x0B:
            kill_n = ((ln - lp));
            memcpy(kill_buf, (&lb[lp]), (sizeof(uint32_t) * kill_n));
            ln = lp;
            break;
        case 0x15:
            kill_n = lp;
            memcpy(kill_buf, lb, (sizeof(uint32_t) * kill_n));
            memmove(lb, (&lb[lp]), (sizeof(uint32_t) * (ln - lp)));
            ln -= lp;
            lp = 0;
            break;
        case 0x17: {
            unsigned s = lp;
            while (((s > 0) && (lb[(s - 1u)] == ' ')))
                s--;
            while (((s > 0) && (lb[(s - 1u)] != ' ')))
                s--;
            kill_n = ((lp - s));
            memcpy(kill_buf, (&lb[s]), (sizeof(uint32_t) * kill_n));
            memmove((&lb[s]), (&lb[lp]), (sizeof(uint32_t) * (ln - lp)));
            ln -= ((lp - s));
            lp = s;
            break;
        }
        case 0x19:
            insert_cps(kill_buf, kill_n);
            break;
        case 0x0C: { // 画面を消して、行を上に描き直す
            term_clear_to_backlog();
            term_outs(prompt);
            term_cursor_pos((&r), (&col));
            srow = (int)r;
            scol = col;
            break;
        }
        case SGX_KEY_ESC:
            // 端末の答え（ESC [ ... R など、先読みに積んだもの）はキーではないので読み捨てる。ESC だけなら行を消す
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
                break;
            }
            ln = ((lp = 0));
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
        last_tab = tab;
    }
}
