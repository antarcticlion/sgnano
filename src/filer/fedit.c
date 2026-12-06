// テキストエディタ（2026-10-10、ファイラーの E）。MIFES に倣った見た目: 上にタイトル行と桁の目盛り、左に行番号、行末に「↓」、
// 最後に「[EOF]」、下にファンクションキーの案内。横には折り返さずスクロールする。
// IME（ime.c、sgnanoime）で日本語のカナ漢字変換・予測、English の予測、한국어 の 2 ボル式を使う。
// 変換はインライン（選んでいる文節を反転）、候補はその下（画面の下 1/3 なら上）のポップアップ（imecand.c、2026-11-15）。
// 28 行目は変換中のキーの案内。
//
// 本文はギャップバッファ（UTF-8、改行は LF だけ）で PSRAM に置く。触るのはアプリ時間だけ（CLAUDE.md の「PSRAM への書き込み」）。
// ギャップの移動は 1 フレームに GAP_STEP バイトまで（PSRAM の写しは遅い）。届かないうちに来た編集のキーは小さな待ち行列で待たせる。
// 読み込みは fload（PSRAM）の塊を写しながら、CRLF -> LF・Shift_JIS -> UTF-8 に直す。保存は書き込み先（ファイラーが選ぶ）へ流し、
// 改行は元の形（CRLF / LF）で、文字コードは UTF-8 で書く（Shift_JIS へ戻す表がまだ無い）。
// 開いている間は FB を隠す（本文は不透明な文字で全面を覆う。PSRAM の取り出しも空き、保存のフラッシュのコードも表示と取り合わない）
#include "filer/fstr.h"
#include "filer/fsyntax.h"
#include "filer/fchrome.h"
#include "filer/fview.h"
#include "filer/filer_int.h"
#include "filer/filer.h"
#include "filer/ime.h"
#include "filer/imecand.h"
#include "filer/sjis.h"
#include "input/keycode.h"
#include "mem/appmem.h"
#include "video/text.h"
#include "video/vga.h"
#include "video/video.h"
#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

#define ROW_TITLE 0u
#define ROW_RULER 1u
#define ROW_BODY 2u
#define BODY_ROWS 25u // 2..26
// 下の 3 行はファイラーと同じ形（2026-11-15、ユーザー指示）: 27・28 行目 = ファンクションキー（修飾キーで切り替わる、fchrome）、
// 29 行目 = IME の状態の行（左に案内・知らせ、右に IME の状態）
#define ROW_KEYS 27u // 27・28 行目（chrome_fkeys が 2 行まとめて描く）
#define ROW_KEYS2 28u
#define ROW_MSG 29u
#define GUTTER 6u // 行番号 5 桁 + 区切り
#define BODY_COLS (TEXT_COLS - GUTTER)
#define TAB_W 8u
#define LOAD_MAX (1024u * 1024u) // 読み込む上限
#define GAP_MIN (64u * 1024u)    // 編集の余白
#define GAP_SLICE                                                              \
    1024u // ギャップを動かす 1 回の量（PSRAM の写し。アプリ時間の残りを見ながら繰り返す）
#define GAP_US_MIN 500u // ギャップを動かすのに要るアプリ時間の残り
#define STAGE 256u      // 読み込みで、まとめて PSRAM へ写す量
#define WIN 8192u       // 描く前に SRAM へ写す本文の量
#define KEYQ 16u

#define C_BODY TATTR(15, 0)
#define C_TAB TATTR(8, 0)
#define C_CTRL TATTR(5, 0)
#define C_EOL TATTR(5, 0)
#define C_EOF TATTR(13, 0)
#define C_GUT TATTR(6, 0)
#define C_GUT_CUR TATTR(14, 0)
#define C_RULER TATTR(2, 0)
#define C_RULER_CUR TATTR(0, 14)
#define C_TITLE TATTR(15, 1)
#define C_MSG TATTR(14, 0)
#define C_KEYNUM TATTR(15, 0)
#define C_KEYLBL TATTR(0, 7)
#define C_PRE (TATTR(15, 0) | TATTR_UNDER)
#define C_PRE_SEL                                                              \
    (TATTR(15, 0) | TATTR_UNDER | TATTR_REVERSE) // 変換中の、選んでいる文節
#define C_PRE_BUSY                                                             \
    (TATTR(0, 6) |                                                             \
     TATTR_UNDER) // Space を押して変換している間（黄の背景。2026-11-15、ユーザー指示）
#define C_CUR (TATTR(15, 0) | TATTR_REVERSE | TATTR_BLINK)
#define C_BOX TATTR(15, 1)
#define C_STAT TATTR(15, 1)      // 29 行目（IME の状態の行）: 案内
#define C_STAT_WARN TATTR(14, 1) // 知らせ・確かめ
#define C_STAT_IME TATTR(13, 1)  // 右の IME の状態

static struct {
    bool open, loading, ro, modified, ovr, help, ask_close, saving, save_done,
        save_ok, enc_sjis, crlf, bom;
    bool ime_menu; // IME の言語を選ぶ窓（F9、2026-11-03）
    unsigned
        mods; // いま押している修飾キー（ファンクションキーの表示。chrome_mods）
    bool
        conv_wait; // Space を押した: 変換の行の背景色を替えて 1 フレーム描いてから変換する（2026-11-15）
    unsigned ime_sel;
    char ime_open_code[8]; // 開いたときの IME の言語（閉じるときに戻す）
    bool dirty, close_after_save;
    char path[260], name[64], msg[96];
    fedit_writer_fn writer;
    // ギャップバッファ（PSRAM）: 本文 = buf[0..gap_s) + buf[gap_e..cap)
    uint8_t *buf;
    uint32_t cap, gap_s, gap_e;
    // 見えている範囲の写し（SRAM、アリーナから借りる）。PSRAM（キャッシュを通らない窓）を 1 バイトずつ読むと 1 回ごとに
    // PSRAM への問い合わせになり、1 画面を描くのに約 4ms かかってアプリ時間の窓を越えた。描く前に WIN バイトをまとめて写す
    uint8_t *win;
    uint32_t win_start,
        win_len; // 論理の位置。win_len = 0 なら無効（書き換えたら無効にする）
    uint32_t cur, cur_line,
        lines; // カーソル（論理の位置）・その行（0 始まり）・行の数
    uint32_t top, top_line; // 画面の先頭の行の始まり
    unsigned want_col, hscroll;
    int keyq[KEYQ];
    unsigned kq_r, kq_n;
    // 読み込み（塊をまたぐ状態）
    bool enc_decided, cr_pending;
    uint8_t sjis_lead;
    // 保存
    uint32_t save_pos, save_size, save_sent;
    bool save_lf_pending;
    uint8_t save_bom_left;
    bool fb_was_visible;
    // 色分け（2026-11-13）: 言語は拡張子から、F5 で巡回。trk は本文の [0, syn_pos) を読み終えた行をまたぐ状態
    unsigned lang;
    syn_track_t trk;
    uint32_t syn_pos;
    uint8_t rowst[BODY_ROWS]; // 画面の各行の頭の状態（syn_track_pack）
    uint8_t *syn_c, *syn_k;   // 1 行の字と種類（SYN_LINE_MAX ずつ）
    bool syn_psram;
} E;

// ---- ギャップバッファ ----
static inline uint32_t blen(void) {
    return ((E.cap - (E.gap_e - E.gap_s)));
}
static inline uint8_t at(uint32_t i) {
    if (((i - E.win_start) < E.win_len))
        return E.win[(i - E.win_start)];
    return E.buf[((i < E.gap_s) ? i : (i + (E.gap_e - E.gap_s)))];
}
// 本文を書き換えた: 写しは古い
static inline void written(void) {
    E.win_len = 0;
    if ((E.cur <= E.syn_pos)) {
        E.syn_pos = 0;
        syn_track_reset((&E.trk));
    } // 追い終えた所より前を書き換えた: 初めから追い直す
}
// 論理の位置 start から WIN バイトを写す（ギャップをまたぐなら 2 回に分けて）
static void win_load(uint32_t start) {
    const uint32_t n = blen();
    if (((!E.win) || (start > n))) {
        E.win_len = 0;
        return;
    }
    uint32_t len = ((((n - start) < WIN) ? (n - start) : WIN));
    E.win_start = start;
    E.win_len = 0;
    uint32_t done = 0;
    if ((start < E.gap_s)) {
        const uint32_t a =
            ((((E.gap_s - start) < len) ? (E.gap_s - start) : len));
        memcpy(E.win, (E.buf + start), a);
        done = a;
    }
    if ((done < len))
        memcpy((E.win + done), ((E.buf + (start + done)) + (E.gap_e - E.gap_s)),
               (len - done));
    E.win_len = len;
}

// UTF-8 の 1 字を読む（壊れていれば 1 バイトを U+FFFD として）。長さを返す
static unsigned decode(uint32_t p, uint32_t *cp) {
    const uint32_t n = blen();
    const uint8_t b = at(p);
    unsigned len =
        (((b < 0x80) ? 1u
                     : (((b & 0xE0) == 0xC0)
                            ? 2u
                            : (((b & 0xF0) == 0xE0)
                                   ? 3u
                                   : (((b & 0xF8) == 0xF0) ? 4u : 0u)))));
    if (((!len) || ((p + len) > n))) {
        *cp = 0xFFFDu;
        return 1u;
    }
    uint32_t c =
        (((len == 1u)
              ? b
              : ((len == 2u) ? (b & 0x1Fu)
                             : ((len == 3u) ? (b & 0x0Fu) : (b & 0x07u)))));
    for (unsigned i = 1; (i < len); (i++)) {
        const uint8_t t = at((p + i));
        if (((t & 0xC0) != 0x80)) {
            *cp = 0xFFFDu;
            return 1u;
        }
        c = (((c << 6) | (t & 0x3Fu)));
    }
    *cp = c;
    return len;
}
static uint32_t prev_pos(uint32_t p) {
    if ((!p))
        return 0;
    uint32_t q = ((p - 1u));
    for (unsigned k = 0; (((k < 3u) && q) && ((at(q) & 0xC0) == 0x80)); (k++))
        q--;
    return q;
}
static uint32_t line_begin(uint32_t p) {
    while ((p && (at((p - 1u)) != '\n')))
        p--;
    return p;
}
static uint32_t line_end(uint32_t p) {
    const uint32_t n = blen();
    while (((p < n) && (at(p) != '\n')))
        p++;
    return p;
}
// 字の幅（1 か 2）。text_cell_width はフォント ROM（フラッシュ）を引くので、1 画面に何千回も呼ぶと重い（描くのに 3ms 余り）。
// よく出る範囲は Unicode の範囲で決め、それ以外は ROM を引いた結果を小さな表に覚える（2026-10-10）
#define WCACHE 256u
static uint32_t *
    wcache; // [WCACHE] cp | (幅 - 1) << 31。0 = 空き（開いている間だけアリーナから借りる）
static unsigned uwidth(uint32_t cp) {
    if ((cp < 0x80u))
        return 1u;
    if ((((((cp >= 0x3040u) && (cp <= 0x30FFu)) ||
           ((cp >= 0x4E00u) && (cp <= 0x9FFFu))) ||
          ((cp >= 0xFF01u) && (cp <= 0xFF60u))) ||
         (cp == 0x3000u)))
        return 2u;
    if (((cp >= 0xFF61u) && (cp <= 0xFF9Fu)))
        return 1u; // 半角カナ
    if ((!wcache))
        return text_cell_width(cp);
    uint32_t *e = (&wcache[((cp ^ (cp >> 8)) % WCACHE)]);
    if (((*e) && (((*e) & 0x7FFFFFFFu) == cp)))
        return ((((*e) >> 31) + 1u));
    const unsigned w = text_cell_width(cp);
    *e = ((cp | ((uint32_t)(w - 1u) << 31)));
    return w;
}
// 字の幅（桁）。col はその字が始まる桁（タブのため）
static unsigned cwidth(uint32_t cp, unsigned col) {
    if ((cp == '\t'))
        return ((TAB_W - (col % TAB_W)));
    if ((cp < 0x20u))
        return 2u; // 制御文字は ^X
    return uwidth(cp);
}
static unsigned col_of(uint32_t p) {
    unsigned col = 0;
    for (uint32_t q = line_begin(p); (q < p);) {
        uint32_t cp;
        const unsigned l = decode(q, (&cp));
        col += cwidth(cp, col);
        q += l;
    }
    return col;
}
static uint32_t pos_at_col(uint32_t lb, unsigned want) {
    unsigned col = 0;
    const uint32_t n = blen();
    uint32_t q = lb;
    while (((q < n) && (at(q) != '\n'))) {
        uint32_t cp;
        const unsigned l = decode(q, (&cp));
        const unsigned w = cwidth(cp, col);
        if (((col + w) > want))
            break;
        col += w;
        q += l;
    }
    return q;
}

// ギャップをカーソルへ寄せる（GAP_SLICE ずつ、アプリ時間の残りがある間）。寄せ終えたら true
static bool gap_to_cursor(void) {
    while ((E.gap_s != E.cur)) {
        if ((video_app_us_left() < GAP_US_MIN))
            return false; // 続きは次のフレームで
        if ((E.cur < E.gap_s)) {
            const uint32_t k =
                ((((E.gap_s - E.cur) < GAP_SLICE) ? (E.gap_s - E.cur)
                                                  : GAP_SLICE));
            memmove(((E.buf + E.gap_e) - k), ((E.buf + E.gap_s) - k), k);
            written();
            E.gap_s -= k;
            E.gap_e -= k;
        } else {
            const uint32_t k =
                ((((E.cur - E.gap_s) < GAP_SLICE) ? (E.cur - E.gap_s)
                                                  : GAP_SLICE));
            memmove((E.buf + E.gap_s), (E.buf + E.gap_e), k);
            written();
            E.gap_s += k;
            E.gap_e += k;
        }
    }
    return true;
}

static void set_msg(const char *m) {
    snprintf(E.msg, sizeof E.msg, "%s", m);
    E.dirty = true;
}

// 挿入（ギャップがカーソルにあること）
static bool insert(const char *s, uint32_t n) {
    if (((E.gap_e - E.gap_s) <= n)) {
        set_msg("バッファがいっぱいです (buffer full)");
        return false;
    }
    memcpy((E.buf + E.gap_s), s, n);
    written();
    E.gap_s += n;
    for (uint32_t i = 0; (i < n); (i++))
        if ((s[i] == '\n')) {
            E.lines++;
            E.cur_line++;
        }
    E.cur += n;
    E.modified = true;
    return true;
}
static void delete_forward(void) {
    if ((E.cur >= blen()))
        return;
    uint32_t cp;
    const unsigned l = decode(E.cur, (&cp));
    if ((cp == '\n'))
        E.lines--;
    E.gap_e += l;
    E.modified = true;
    written();
}
static void delete_back(void) {
    if ((!E.cur))
        return;
    const uint32_t p = prev_pos(E.cur);
    if ((at(p) == '\n')) {
        E.lines--;
        E.cur_line--;
    }
    E.gap_s -= ((E.cur - p));
    E.cur = p;
    E.modified = true;
    written();
}

// ---- 画面の位置合わせ ----
static void follow_cursor(void) {
    if ((E.cur_line < E.top_line)) {
        E.top = line_begin(E.cur);
        E.top_line = E.cur_line;
    }
    while ((E.cur_line >= (E.top_line + BODY_ROWS))) {
        E.top = ((line_end(E.top) + 1u));
        E.top_line++;
    }
    const unsigned col = col_of(E.cur);
    if ((col < E.hscroll))
        E.hscroll = (((col > 8u) ? (col - 8u) : 0u));
    if ((col >= ((E.hscroll + BODY_COLS) - 2u)))
        E.hscroll = (((col - BODY_COLS) + 10u));
}

static void move_up(void) {
    if ((!E.cur_line))
        return;
    const uint32_t lb = line_begin(E.cur);
    E.cur = pos_at_col(line_begin((lb - 1u)), E.want_col);
    E.cur_line--;
}
static void move_down(void) {
    const uint32_t le = line_end(E.cur);
    if ((le >= blen()))
        return;
    E.cur = pos_at_col((le + 1u), E.want_col);
    E.cur_line++;
}

// ---- 読み込み ----
// 読み込みの間（ギャップは末尾。gap_s が本文の長さ）。STAGE バイトずつ SRAM に溜めてまとめて写す（1 バイトずつ書くと遅い）
static uint8_t stage[STAGE];
static unsigned stage_n;
static void stage_flush(void) {
    uint32_t n = stage_n;
    if (((E.gap_s + n) > E.gap_e))
        n = ((E.gap_e - E.gap_s)); // あふれ（起きないよう大きく取っている）
    memcpy((E.buf + E.gap_s), stage, n);
    written();
    E.gap_s += n;
    stage_n = 0;
}
static void put_byte(uint8_t b) {
    stage[(stage_n++)] = b;
    if ((b == '\n'))
        E.lines++;
    if ((stage_n == STAGE))
        stage_flush();
}
static void put_ucs(uint32_t cp) {
    if ((cp < 0x80u))
        put_byte((uint8_t)cp);
    else if ((cp < 0x800u)) {
        put_byte((uint8_t)(0xC0 | (cp >> 6)));
        put_byte((uint8_t)(0x80 | (cp & 0x3F)));
    } else {
        put_byte((uint8_t)(0xE0 | (cp >> 12)));
        put_byte((uint8_t)(0x80 | ((cp >> 6) & 0x3F)));
        put_byte((uint8_t)(0x80 | (cp & 0x3F)));
    }
}
// 最初の塊で文字コードを決める（BOM か、壊れた UTF-8 が目立たなければ UTF-8。ftext.c と同じ考え）
static void decide_enc(const uint8_t *p, uint32_t n) {
    unsigned bad = 0, multi = 0;
    for (uint32_t i = 0; (i < n);) {
        const uint8_t b = p[i];
        const unsigned l =
            (((b < 0x80) ? 1u
                         : (((b & 0xE0) == 0xC0)
                                ? 2u
                                : (((b & 0xF0) == 0xE0)
                                       ? 3u
                                       : (((b & 0xF8) == 0xF0) ? 4u : 0u)))));
        if ((l == 1u)) {
            i++;
            continue;
        }
        if ((l && ((i + l) > n)))
            break; // 塊の末尾で切れている字は数えない（正しい UTF-8 を Shift_JIS と取り違えた）
        if ((!l)) {
            bad++;
            i++;
            continue;
        }
        bool ok = true;
        for (unsigned k = 1; (k < l); (k++))
            if (((p[(i + k)] & 0xC0) != 0x80))
                ok = false;
        if (ok) {
            multi++;
            i += l;
        } else {
            bad++;
            i++;
        }
    }
    E.enc_sjis = ((bad && ((bad * 8u) > multi)));
}
static void load_chunk(const uint8_t *p, uint32_t n, uint32_t off, void *user) {
    (void)user;
    uint32_t i = 0;
    if ((!E.enc_decided)) {
        E.enc_decided = true;
        if ((((((off == 0) && (n >= 3)) && (p[0] == 0xEF)) && (p[1] == 0xBB)) &&
             (p[2] == 0xBF))) {
            E.bom = true;
            i = 3;
        } else
            decide_enc(p, n);
    }
    for (; (i < n); (i++)) {
        uint8_t b = p[i];
        if (E.cr_pending) {
            E.cr_pending = false;
            if ((b != '\n'))
                put_byte('\r');
            else
                E.crlf = true;
        }
        if (E.sjis_lead) {
            const uint32_t cp = sjis_to_ucs(E.sjis_lead, b);
            E.sjis_lead = 0;
            put_ucs((cp ? cp : 0xFFFDu));
            continue;
        }
        if ((b == '\r')) {
            E.cr_pending = true;
            continue;
        }
        if (E.enc_sjis) {
            if (sjis_lead(b)) {
                E.sjis_lead = b;
                continue;
            }
            if (((b >= 0xA1) && (b <= 0xDF))) {
                put_ucs((0xFF61u + (b - 0xA1u)));
                continue;
            } // 半角カナ
        }
        put_byte(b);
    }
    stage_flush();
}

// ---- 保存 ----
static uint32_t save_pull(
    uint8_t *dst,
    uint32_t
        max) { // 書き手が呼ぶ（USB の処理の中・アプリ時間）。PSRAM を読むだけ
    uint32_t k = 0;
    while (((k < max) && (E.save_sent < E.save_size))) {
        if (E.save_bom_left) {
            static const uint8_t bom[3] = {0xEF, 0xBB, 0xBF};
            dst[(k++)] = bom[(3u - (E.save_bom_left--))];
            E.save_sent++;
            continue;
        }
        if (E.save_lf_pending) {
            dst[(k++)] = '\n';
            E.save_lf_pending = false;
            E.save_sent++;
            continue;
        }
        const uint8_t b = at((E.save_pos++));
        if (((b == '\n') && E.crlf)) {
            dst[(k++)] = '\r';
            E.save_lf_pending = true;
        } else
            dst[(k++)] = b;
        E.save_sent++;
    }
    return k;
}
static void save_done(
    bool ok,
    const char
        *why) { // 書き手の完了（USB の処理の中かアプリ時間。印を立てるだけ）
    (void)why;
    E.save_ok = ok;
    E.save_done = true;
}
static void save_start(void) {
    if (E.ro) {
        set_msg("読み出し専用のドライブです (read-only)");
        return;
    }
    if ((!E.writer)) {
        set_msg("保存できません (no writer)");
        return;
    }
    E.save_pos = 0;
    E.save_sent = 0;
    E.save_lf_pending = false;
    E.save_bom_left = ((E.bom ? 3u : 0u));
    E.save_size =
        (((blen() + (E.crlf ? (E.lines - 1u) : 0u)) + (E.bom ? 3u : 0u)));
    E.save_done = false;
    E.saving = true;
    if ((!E.writer(E.path, E.save_size, save_pull, save_done))) {
        E.saving = false;
        set_msg("保存を始められません (the drive is busy?)");
        return;
    }
    set_msg("保存しています... (saving)");
    char l[340];
    snprintf(l, sizeof l, "[edit] saving %s (%lu bytes%s%s)", E.path,
             (unsigned long)E.save_size, (E.crlf ? ", CRLF" : ""),
             (E.enc_sjis ? ", as UTF-8" : ""));
    fio_log(l);
}

// ---- 画面 ----
// ファンクションキー（ファイラーと同じ 27・28 行目、修飾キーの組み合わせごと。2026-11-15）
static const char *const fkey_label[CH_MODS][12] = {
    {"1 ヘルプ", "2 保存", "3", "4", "5 色分け", "6 ﾞ", "7 ｶﾀｶﾅ",
     "8 予測", "9 IME", "10 終了", "11", "12 IME"},
    {"1 先頭", "2 最後", "3 挿/上", "4 辞書", "5", "6 半", "7 半ｶﾅ", "8",
     "9", "10", "11", "12"}, // Shift（6・7 は半角ひらがな・半角カタカナ）
    {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12"}, // Ctrl
    {0}, // Shift+Ctrl
    {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12"}, // Alt
};
static void put_fkeys(void) {
    chrome_fkeys(fkey_label, E.mods);
}

static void put_title(void) {
    char s[160];
    const char *im = ime_state_label();
    snprintf(s, sizeof s, L(" %s  %s  行 %lu/%lu 桁 %u  %s  %s %s%s%s"), E.name,
             (E.modified ? L("*変更") : ""), ((unsigned long)E.cur_line + 1u),
             (unsigned long)E.lines, (col_of(E.cur) + 1u),
             (E.ovr ? L("上書") : L("挿入")),
             (E.enc_sjis ? "SJIS>UTF-8" : "UTF-8"), (E.crlf ? "CRLF" : "LF"),
             (E.ro ? L("  読出専用") : ""), "");
    for (unsigned k = 0; (k < TEXT_COLS); (k++))
        text_put(k, ROW_TITLE, ' ', C_TITLE);
    text_puts_clip(0, ROW_TITLE, s, (TEXT_COLS - 4u), C_TITLE);
    text_puts((TEXT_COLS - 3u), ROW_TITLE, im, (C_TITLE | TATTR_REVERSE));
}

static void put_ruler(unsigned cur_col) {
    for (unsigned k = 0; (k < GUTTER); (k++))
        text_put(k, ROW_RULER, ' ', C_RULER);
    for (unsigned i = 0; (i < BODY_COLS); (i++)) {
        const unsigned c = (((E.hscroll + i) + 1u)); // 1 始まりの桁
        char ch = ((((c % 10u) == 0) ? (char)('0' + ((c / 10u) % 10u))
                                     : (((c % 5u) == 0) ? '+' : '-')));
        text_put((GUTTER + i), ROW_RULER, (uint32_t)ch,
                 (((E.hscroll + i) == cur_col) ? C_RULER_CUR : C_RULER));
    }
}

// 1 行を描く（p = 行の始まり）。カーソルの行なら未確定の文字列を挟み、カーソルを置く
// 行 p の字を色分けする（put_line と同じ字の数え方: decode 1 回 = 1 字）。字の数を返す（0 なら色を付けない）
static unsigned syn_line(uint32_t p, uint8_t state) {
    if (((!E.lang) || (!E.syn_c)))
        return 0;
    const uint32_t n = blen();
    unsigned k = 0;
    while (((p < n) && (k < SYN_LINE_MAX))) {
        uint32_t cp;
        const unsigned l = decode(p, (&cp));
        if ((cp == '\n'))
            break;
        E.syn_c[(k++)] = (((cp < 0x80u) ? (uint8_t)cp : 0x80u));
        p += l;
    }
    (void)syn_classify(E.lang, E.syn_c, k, state, E.syn_k);
    return k;
}

static unsigned ime_x,
    ime_y; // インラインの変換の頭（候補の窓の位置。put_line が決める）
static void put_line(unsigned row, uint32_t p, uint32_t line_no,
                     bool cursor_line, const char *pre, uint8_t state) {
    char g[12];
    snprintf(g, sizeof g, "%5lu", ((unsigned long)(line_no + 1u) % 100000ul));
    text_puts(0, row, g, (cursor_line ? C_GUT_CUR : C_GUT));
    text_put_w(5, row, 0x2502u, C_GUT, uwidth(0x2502u)); // │
    unsigned col = 0;
    const uint32_t n = blen();
    bool cursor_drawn = false;
    const unsigned sn = syn_line(p, state); // 色分け（2026-11-13）
    unsigned ci = 0;
// 見える範囲の桁に 1 つ置く
#define PUT(cp_, w_, attr_)                                                    \
    do {                                                                       \
        if (col >= E.hscroll && col + (w_) <= E.hscroll + BODY_COLS)           \
            text_put_w(GUTTER + col - E.hscroll, row, (cp_), (attr_), (w_));   \
        col += (w_);                                                           \
    } while (0)
    for (;;) {
        const bool here = ((cursor_line && (p == E.cur)));
        if (((here && pre) &&
             (*pre))) { // 未確定の文字列（下線）。変換中は文節ごとに、選んでいる文節を反転（2026-11-15）
            const int nb = (((ime_converting() && (!ime_predicting()))
                                 ? ime_bunsetsu_count()
                                 : 0)),
                      sb = ime_bunsetsu_selected();
            ime_x = ((GUTTER + ((col > E.hscroll) ? (col - E.hscroll) : 0u)));
            ime_y = row;
            // 変換の前は、入力中の区切り（2026-11-15）の文節の終わりの字に右の枠線を引く（最後の文節の終わりには引かない）
            int pv_end[32];
            int npv = 0;
            if ((nb <= 0)) {
                const int c = ime_preview_count();
                for (int k = 0; (((k + 1) < c) && (npv < 32)); (k++))
                    pv_end[(npv++)] = ime_preview_end(k);
            }
            for (int b = 0; (b < ((nb > 0) ? nb : 1)); (b++)) {
                const char *seg = (((nb > 0) ? ime_bunsetsu_text(b) : pre));
                if ((!seg))
                    continue;
                if (((nb > 0) && (b == sb)))
                    ime_x =
                        ((GUTTER + ((col > E.hscroll)
                                        ? (col - E.hscroll)
                                        : 0u))); // 候補の窓はこの文節の頭から
                const uint32_t pa =
                    ((((nb > 0) && (b == sb)) ? C_PRE_SEL : C_PRE));
                for (const char *q = seg; (*q);) {
                    uint32_t cp;
                    unsigned l;
                    const uint8_t b8 = (uint8_t)(*q);
                    l = (((b8 < 0x80)
                              ? 1u
                              : (((b8 & 0xE0) == 0xC0)
                                     ? 2u
                                     : (((b8 & 0xF0) == 0xE0) ? 3u : 4u))));
                    cp = (((l == 1u)
                               ? b8
                               : ((l == 2u) ? (b8 & 0x1Fu)
                                            : ((l == 3u) ? (b8 & 0x0Fu)
                                                         : (b8 & 0x07u)))));
                    unsigned i = 1;
                    for (; ((i < l) && q[i]); (i++))
                        cp = (((cp << 6) | ((uint8_t)q[i] & 0x3Fu)));
                    q += i;
                    const unsigned w = uwidth(cp);
                    uint32_t ca = ((
                        E.conv_wait
                            ? C_PRE_BUSY
                            : pa)); // Space を押して変換に入った（背景色を替える）
                    if ((nb <= 0))
                        for (int k = 0; (k < npv); (k++))
                            if ((pv_end[k] == (int)(q - seg)))
                                ca |= TATTR_RIGHT_LINE;
                    PUT(cp, w, ca);
                }
            }
        }
        if (((p >= n) || (at(p) == '\n'))) {
            const uint32_t mark = (((p >= n) ? (uint32_t)'[' : 0x2193u)); // ↓
            const unsigned mw = uwidth(mark);
            if ((here && (!cursor_drawn)))
                PUT(mark, mw,
                    C_CUR); // 行の終わりにカーソル（このあと抜けるので印は立てない）
            else
                PUT(mark, mw, ((p >= n) ? C_EOF : C_EOL));
            if ((p >= n)) {
                PUT('E', 1u, C_EOF);
                PUT('O', 1u, C_EOF);
                PUT('F', 1u, C_EOF);
                PUT(']', 1u, C_EOF);
            }
            break;
        }
        uint32_t cp;
        const unsigned l = decode(p, (&cp));
        const unsigned w = cwidth(cp, col);
        const uint32_t body =
            (((ci < sn) ? syn_attr(E.syn_k[ci], C_BODY) : C_BODY));
        ci++;
        const uint32_t attr = ((here ? C_CUR : body));
        if (here)
            cursor_drawn = true;
        if ((cp == '\t')) {
            PUT('>', 1u, (here ? C_CUR : C_TAB));
            for (unsigned k = 1; (k < w); (k++))
                PUT(' ', 1u, body);
        } else if ((cp < 0x20u)) {
            PUT('^', 1u, (here ? C_CUR : C_CTRL));
            PUT((uint32_t)('@' + cp), 1u, C_CTRL);
        } else
            PUT(cp, w, attr);
        p += l;
        if ((col > ((E.hscroll + BODY_COLS) + 2u))) {
            p = line_end(p);
            if (((!cursor_line) || (E.cur < p)))
                break;
        } // 見えない右側は飛ばす
    }
#undef PUT
}

static void put_help(void) {
    static const char *const HL[] = {
        " エディタ (sgnano edit)                      F1 / ESC で閉じる",
        "",
        " 矢印 / Home End / PgUp PgDn   カーソルを動かす",
        " Ctrl-T / Ctrl-B               ファイルの先頭 / 最後",
        " BS / Del                      前の字 / カーソルの字を消す",
        " Enter                         改行（前の行の字下げを引き継ぐ）",
        " Tab / Ins                     タブ / 挿入と上書きの切り替え",
        " F5                            色分け（拡張子から。C/C++・mruby・MicroPython・SG BASIC・なし）",
        " F2  (Ctrl-S)                  保存（UTF-8、改行は元の形）",
        " F10 / ESC                     閉じる（変更があれば聞く）",
        "",
        " IME:  Ctrl-Space / F12        オン・オフ（あ / A）",
        "       F9                      IME の言語（このエディタの間だけ。閉じると戻る）",
        "       F8                      日本語の予測変換 オン・オフ",
        "       日本語                  ローマ字 -> ひらがな（F6）・カタカナ（F7）",
        "                               半角ひらがな（Shift+F6）・半角カタカナ（Shift+F7）",
        "                               2 字以上で予測、Space で連文節変換",
        "       English                 2 字以上で予測補完",
        "       한국어                  2 ボル式ハングル",
        "       Space / Enter           変換 / 確定",
        "       ← →                    文節を選ぶ",
        "       Shift+← →               文節の右端を 1 字 縮/拡（候補を出し直す）",
        "       ↑ ↓ / Tab               候補の窓で前 / 次の候補（窓は変換の下、画面の下では上）",
        "       →→→ で Enter            すべての候補（2 列 x 8 個、← → で列とページ、Enter で決める）",
        "       Enter                   次の文節へ（最後の文節で全体を確定）",
        "       Ctrl-U                  いまの語をユーザー辞書へ",
        "",
        " Shift+F1 / F2 / F3 / F4       先頭 / 最後 / 挿入と上書き / ユーザー辞書へ",
        "       BS / ESC                1 字戻す / 取り消し",
        "       , . - [ ] /             、 。 ー 「 」 ・",
    };
    const unsigned w = 68, h = (((sizeof HL / sizeof HL[0]) + 2u)),
                   x = (((TEXT_COLS - w) / 2u)), y = 3;
    for (unsigned r = 0; (r < h); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), (y + r), ' ', C_BOX);
    for (unsigned r = 0; (r < (sizeof HL / sizeof HL[0])); (r++))
        text_puts_clip((x + 1), ((y + 1) + r), L(HL[r]), (w - 2u), C_BOX);
    filer_frame(x, y, w, h);
}

// 行ごとに描き直す（2026-10-10）。毎回全体を描くと 2ms 余りかかってアプリ時間の窓を越えたので、変わった行だけ（カーソルの移動なら
// タイトル・目盛り・前後のカーソル行・知らせの行）。全体のとき（スクロール・行が増減したとき）も、残り時間を見ながら行で区切る。
// 下書き（compose）は通さない（行の単位なら直接書いても、変わったセルだけが展開される）
#define ALL_ROWS ((1u << TEXT_ROWS) - 1u)
#define ROW_US_MIN 350u            // 1 行を描くのに要るアプリ時間の残り
static uint32_t drow;              // 描き直す行（ビット）
static uint32_t lstart[BODY_ROWS]; // 画面の各行の始まり（描く前に作る）
static uint32_t prev_top, prev_lines;
static unsigned prev_hs, prev_row = (~0u);
static bool
    prev_help; // host fix: closing the help overlay must repaint all body rows
static bool prev_ime_conv;
static unsigned pop_x, pop_y, pop_w, pop_h; // いま出している候補の窓の範囲

// 29 行目 = IME の状態の行（2026-11-15、ユーザー指示: ファイラーと同じ形）。左（56 桁）に変換の案内・知らせ・確かめ、
// 右（24 桁）に IME の状態（[あ] 日本語 予測 など）
static void draw_msg(void) {
    const char *t = NULL;
    uint32_t a = C_STAT;
    char line[160];
    const bool ja = ((strcmp(ime_language_code(), "ja") == 0));
    if (E.ask_close) {
        t = L("変更あり  Y: 保存して閉じる  N: 保存せず閉じる  ESC: 戻る");
        a = C_STAT_WARN;
    } else if (ime_converting()) {
        if (ja)
            t = ((
                ime_predicting()
                    ? L("[予測] Tab/↑↓: 候補  Space: 変換  Esc: 取消")
                    : (imecand_big()
                           ? L("[候補] ↑↓: 選ぶ  ←→: 列・ページ  Enter: 決める")
                           : L("[変換] ↑↓候補 ←→文節 Shift+←→区切り Enter次へ"))));
        else if ((strcmp(ime_language_code(), "ko") == 0))
            t = L("[한국어] Tab/↑↓: 候補  Enter/Space: 確定");
        else
            t = L("[English] Tab/↑↓: 候補  Enter: 確定");
    } else if (E.msg[0]) {
        t = L(E.msg);
        a = C_STAT_WARN;
    } else if ((ime_mode() != IME_OFF)) {
        if ((strcmp(ime_language_code(), "ko") == 0))
            t = L("2ボル式ハングル入力  Ctrl-Space: 英数");
        else if ((!ja)) {
            snprintf(line, sizeof line, "%s",
                     L("予測補完  Ctrl-Space: 直接入力"));
            t = line;
        } else if (ime_kana_only())
            t = L("辞書なし: ひらがな/カタカナ入力のみ  F6/F7");
        else
            t = ((
                (ime_mode() == IME_HIRA)
                    ? L("Space: 変換  F7: カタカナ  Ctrl-Space: 英数")
                    : ((ime_mode() == IME_KATA)
                           ? L("Space: 変換  F6: ひらがな  Ctrl-Space: 英数")
                           : L("半角  F6: ひらがな  F7: カタカナ  Shift+F6/F7: 半角"))));
    }
    chrome_b3(t, a);
    for (unsigned k = CH_B3_LEFT; (k < TEXT_COLS); (k++))
        text_put(k, ROW_MSG, ' ', CH_C_BAR);
    char st[64];
    if ((ime_mode() == IME_OFF))
        snprintf(st, sizeof st, "[%s] %s", ime_state_label(), L("IME オフ"));
    else
        snprintf(
            st, sizeof st, "[%s] %s%s", ime_state_label(), ime_language_name(),
            (((ja && ime_japanese_prediction()) && (ime_mode() == IME_HIRA))
                 ? L(" 予測")
                 : ""));
    text_puts_clip((CH_B3_LEFT + 1u), ROW_MSG, st,
                   ((TEXT_COLS - CH_B3_LEFT) - 2u), C_STAT_IME);
}

// IME の言語を選ぶ窓（F9、2026-11-03）。開いている間はキーをここだけで扱う
static void put_ime_menu(void) {
    ime_lang_info_t il[IME_LANG_COUNT];
    const unsigned n = ime_languages(il, IME_LANG_COUNT);
    const unsigned w = 40, h = ((6u + n)), x = (((TEXT_COLS - w) / 2u)), y = 9u;
    for (unsigned r = 0; (r < h); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), (y + r), ' ', C_BOX);
    text_puts((x + 2u), (y + 1u), "IME", C_BOX);
    for (unsigned i = 0; (i < n); (i++)) {
        const bool now = (!strcmp(il[i].code, ime_language_code()));
        const uint32_t a =
            (((i == E.ime_sel) ? (uint32_t)(C_BOX | TATTR_REVERSE) : C_BOX));
        text_put((x + 3u), ((y + 2u) + i), (now ? '*' : ' '), a);
        text_puts_clip((x + 5u), ((y + 2u) + i), il[i].name, 20u, a);
        text_puts_clip((x + 28u), ((y + 2u) + i), il[i].code, 8u, a);
    }
    text_puts((x + 2u), ((y + h) - 2u), "Up / Down   Enter   ESC", C_BOX);
    filer_frame(x, y, w, h);
}

static void draw_row(unsigned r, unsigned cur_col, const char *pre) {
    if ((r == ROW_TITLE))
        put_title();
    else if ((r == ROW_RULER))
        put_ruler(cur_col);
    else if ((r == ROW_MSG))
        draw_msg();
    else if ((r == ROW_KEYS))
        put_fkeys(); // 27・28 行目をまとめて
    else if ((r == ROW_KEYS2)) {
    } else {
        text_clear_row(r, C_BODY);
        const uint32_t line = ((E.top_line + (r - ROW_BODY)));
        if ((line < E.lines))
            put_line(r, lstart[(r - ROW_BODY)], line, (line == E.cur_line), pre,
                     E.rowst[(r - ROW_BODY)]);
    }
}

// どの行を描き直すかを決める（キーを処理したあと。画面の位置合わせも）
static void plan_rows(void) {
    imecand_sync(); // 変換した直後は先頭の文節を選ぶ（インラインの反転を行より先に決める）
    win_load(E.top);
    const uint32_t t0 = E.top;
    follow_cursor();
    if ((E.top != t0))
        win_load(E.top);
    const unsigned row = ((ROW_BODY + (unsigned)(E.cur_line - E.top_line)));
    if (((((((E.top != prev_top) || (E.hscroll != prev_hs)) ||
            (E.lines != prev_lines)) ||
           E.help) ||
          prev_help) ||
         (prev_row == (~0u))))
        drow = ALL_ROWS;
    else
        drow |= ((((((1u << ROW_TITLE) | (1u << ROW_RULER)) | (1u << ROW_MSG)) |
                   (1u << row)) |
                  (1u << prev_row)));
    // 変換中のキー: インラインの行と案内（28 行目）だけ描き直し、候補の窓は描き終えてから上に重ねる（2026-11-15、ユーザー指示:
    // 上下で選ぶたびに窓の下の行まで描き直していた）。窓の下の行は、窓が閉じる・動く・小さくなるときだけ（draw_some）
    if ((ime_converting() || prev_ime_conv))
        drow |= (((1u << ROW_MSG) | (1u << row)));
    if (E.conv_wait)
        drow |= ((1u << row)); // 背景色を替えた変換の行
    prev_ime_conv = ime_converting();
    prev_top = E.top;
    prev_hs = E.hscroll;
    prev_lines = E.lines;
    prev_row = row;
    prev_help = E.help;
}

// 本文の [a, a+n) を写す（ギャップをまたいでよい）
static void copy_out(uint32_t a, uint8_t *d, uint32_t n) {
    const uint32_t g = ((E.gap_e - E.gap_s));
    if ((a < E.gap_s)) {
        const uint32_t m = ((((E.gap_s - a) < n) ? (E.gap_s - a) : n));
        memcpy(d, (E.buf + a), m);
        a += m;
        d += m;
        n -= m;
    }
    if (n)
        memcpy(d, ((E.buf + a) + g), n);
}
#define SYN_SYNC_STEP                                                          \
    (16u * 1024u) // 1 フレームに追う量（画面の先頭までの色分けの状態）
// 画面の先頭までの行をまたぐ状態を追い、各行の頭の状態を作る。状態が変わった行は描き直す
static void syn_sync(void) {
    if ((!E.lang)) {
        memset(E.rowst, 0, sizeof E.rowst);
        return;
    }
    if ((E.top < E.syn_pos)) {
        E.syn_pos = 0;
        syn_track_reset((&E.trk));
    }
    uint32_t budget = SYN_SYNC_STEP;
    uint8_t b[128];
    while (((E.syn_pos < E.top) && budget)) {
        uint32_t m = ((E.top - E.syn_pos));
        if ((m > sizeof b))
            m = sizeof b;
        copy_out(E.syn_pos, b, m); // PSRAM から（アプリ時間）
        for (uint32_t i = 0; (i < m); (i++))
            syn_track_byte((&E.trk), b[i]);
        E.syn_pos += m;
        budget = (((budget > m) ? (budget - m) : 0u));
    }
    const bool behind =
        ((E.syn_pos <
          E.top)); // 追いきれない: 次のフレームで続け、着いたら描き直す
    syn_track_t t = E.trk;
    const uint32_t n = blen();
    for (unsigned r = 0; (r < BODY_ROWS); (r++)) {
        const uint8_t st = ((behind ? 0u : syn_track_pack((&t))));
        if ((st != E.rowst[r])) {
            E.rowst[r] = st;
            drow |= ((1u << (ROW_BODY + r)));
        }
        if ((behind || (((E.top_line + r) + 1u) >= E.lines)))
            continue;
        for (uint32_t q = lstart[r]; (q < n); (q++)) {
            const uint8_t c = at(q);
            syn_track_byte((&t), c);
            if ((c == '\n'))
                break;
        }
    }
    if (behind)
        E.dirty = true;
}

static void draw_some(void) {
    if ((!E.win_len))
        win_load(E.top);
    uint32_t p = E.top;
    for (unsigned r = 0; (r < BODY_ROWS); (r++)) {
        lstart[r] = p;
        if ((((E.top_line + r) + 1u) < E.lines))
            p = ((line_end(p) + 1u));
    }
    syn_sync();
    const unsigned cur_col = col_of(E.cur);
    const char *pre = ((ime_composing() ? ime_preedit() : NULL));
    for (unsigned r = 0; ((r < TEXT_ROWS) && drow); (r++)) {
        if ((!(drow & (1u << r))))
            continue;
        if ((video_app_us_left() < ROW_US_MIN))
            return; // 続きは次のフレームで
        draw_row(r, cur_col, pre);
        drow &= (~(1u << r));
    }
    { // 候補の窓（2026-11-15）: 全部の行を描き終えたフレームで重ねる
        unsigned x, y, w, h;
        imecand_draw(ime_x, ime_y, (&x), (&y), (&w), (&h));
        // 前の窓が新しい窓からはみ出す（閉じた・動いた・小さくなった）なら、はみ出した行を次に描き直す（そのあとまた窓を重ねる）
        if ((pop_h && (!((((h && (pop_x >= x)) && (pop_y >= y)) &&
                          ((pop_x + pop_w) <= (x + w))) &&
                         ((pop_y + pop_h) <= (y + h))))))
            for (unsigned r = pop_y; ((r < (pop_y + pop_h)) && (r < TEXT_ROWS));
                 (r++))
                if (((((r < y) || (r >= (y + h))) || (pop_x < x)) ||
                     ((pop_x + pop_w) > (x + w))))
                    drow |= ((1u << r));
        pop_x = x;
        pop_y = y;
        pop_w = w;
        pop_h = h;
    }
    if (E.help)
        put_help(); // 全部を描き終えたフレームで重ねる（ヘルプの間はいつも全体）
    if (E.ime_menu)
        put_ime_menu(); // IME の言語の窓（F9）
}

// ---- キー ----
static bool is_edit_key(int key) {
    return (((((((key == KEY_BS) || (key == KEY_DEL)) || (key == KEY_ENTER)) ||
               (key == KEY_TAB)) ||
              ((key >= 0x20) && (key < 0x7F))) ||
             (key == -2))); // -2 = 確定した文字列
}
static char
    pending_commit[1024]; // IME が確定した文字列（ギャップが届くまで待つ）

static void close_now(void);

static void do_key(int key) {
    const uint32_t n = blen();
    switch (key) {
    case KEY_LEFT:
        if (E.cur) {
            const uint32_t p = prev_pos(E.cur);
            if ((at(p) == '\n'))
                E.cur_line--;
            E.cur = p;
        }
        E.want_col = col_of(E.cur);
        break;
    case KEY_RIGHT:
        if ((E.cur < n)) {
            uint32_t cp;
            const unsigned l = decode(E.cur, (&cp));
            if ((cp == '\n'))
                E.cur_line++;
            E.cur += l;
        }
        E.want_col = col_of(E.cur);
        break;
    case KEY_UP:
        move_up();
        break;
    case KEY_DOWN:
        move_down();
        break;
    case KEY_HOME:
        E.cur = line_begin(E.cur);
        E.want_col = 0;
        break;
    case KEY_END:
        E.cur = line_end(E.cur);
        E.want_col = col_of(E.cur);
        break;
    case KEY_PGUP:
        for (unsigned i = 0; (i < (BODY_ROWS - 1u)); (i++))
            move_up();
        break;
    case KEY_PGDN:
        for (unsigned i = 0; (i < (BODY_ROWS - 1u)); (i++))
            move_down();
        break;
    case 0x14:
        E.cur = 0;
        E.cur_line = 0;
        E.want_col = 0;
        break; // Ctrl-T: 先頭
    case 0x02:
        E.cur = n;
        E.cur_line = ((E.lines - 1u));
        E.want_col = col_of(E.cur);
        break; // Ctrl-B: 最後
    case KEY_INS:
        E.ovr = (!E.ovr);
        break;
    case KEY_BS:
        delete_back();
        E.want_col = col_of(E.cur);
        break;
    case KEY_DEL:
        delete_forward();
        break;
    case KEY_ENTER: { // 改行と字下げ（前の行の頭の空白・タブ）
        char ind[64];
        unsigned k = 0;
        for (uint32_t q = line_begin(E.cur);
             (((q < E.cur) && (k < (sizeof ind - 1u))) &&
              ((at(q) == ' ') || (at(q) == '\t')));
             (q++))
            ind[(k++)] = (char)at(q);
        if (insert("\n", 1))
            insert(ind, k);
        E.want_col = col_of(E.cur);
        break;
    }
    case -2: { // IME が確定した文字列
        const uint32_t l = (uint32_t)strlen(pending_commit);
        if (E.ovr)
            for (uint32_t i = 0;
                 (((i < l) && (E.cur < blen())) && (at(E.cur) != '\n')); (i++))
                delete_forward();
        insert(pending_commit, l);
        pending_commit[0] = 0;
        E.want_col = col_of(E.cur);
        break;
    }
    default:
        if (((key == KEY_TAB) || ((key >= 0x20) && (key < 0x7F)))) {
            const char c = (char)key;
            if (((E.ovr && (E.cur < blen())) && (at(E.cur) != '\n')))
                delete_forward();
            insert((&c), 1);
            E.want_col = col_of(E.cur);
        }
        break;
    }
}

static void enqueue(int key) {
    if ((E.kq_n >= KEYQ))
        return;
    E.keyq[((E.kq_r + (E.kq_n++)) % KEYQ)] = key;
}

// 待たせていた Space の変換をする（2026-11-15）
static void conv_now(void) {
    E.conv_wait = false;
    char c[sizeof pending_commit];
    (void)ime_key(' ', c, sizeof c);
    if ((c[0] && (!pending_commit[0]))) {
        memcpy(pending_commit, c, sizeof c);
        enqueue(-2);
    }
    E.dirty = true;
}

bool fedit_key(int key) {
    if ((!E.open))
        return false;
    E.dirty = true;
    if (E.loading) {
        if ((key == KEY_ESC)) {
            fload_abort();
        }
        return true;
    }
    if (E.saving)
        return true; // 保存の間は何もしない
    if (E.ask_close) { // 変更があるときの閉じる: Y 保存して閉じる / N 保存せずに閉じる / ESC 戻る
        E.ask_close = false;
        if (((key == 'y') || (key == 'Y'))) {
            save_start();
            E.close_after_save = E.saving;
        } else if (((key == 'n') || (key == 'N')))
            close_now();
        return true;
    }
    if (E.help) {
        if (((key == KEY_F(1)) || (key == KEY_ESC)))
            E.help = false;
        return true;
    }
    if ((key & (KEY_MOD_CTRL | KEY_MOD_ALT)))
        return true; // Ctrl・Alt + ファンクションキーはまだ割り当てなし（ファイラーが修飾つきで渡す）
    // Shift + ファンクションキー（2026-11-15）: 1 先頭・2 最後・3 挿入/上書・4 ユーザー辞書（Ctrl-T・Ctrl-B・Ins・Ctrl-U と同じ）
    if ((key == KEY_SHIFT_F(1)))
        key = 0x14;
    else if ((key == KEY_SHIFT_F(2)))
        key = 0x02;
    else if ((key == KEY_SHIFT_F(3)))
        key = KEY_INS;
    else if ((key == KEY_SHIFT_F(4)))
        key = 0x15;
    else if (((((key >= KEY_SHIFT_F(1)) && (key <= KEY_SHIFT_F(12))) &&
               (key != KEY_SHIFT_F(6))) &&
              (key != KEY_SHIFT_F(7))))
        return true;  // 6・7 は IME へ（半角）
    if (E.ime_menu) { // IME の言語を選ぶ（F9、このエディタの間だけ）
        ime_lang_info_t il[IME_LANG_COUNT];
        const unsigned n = ime_languages(il, IME_LANG_COUNT);
        if (((key == KEY_UP) && E.ime_sel)) {
            E.ime_sel--;
            drow = ALL_ROWS;
        } else if (((key == KEY_DOWN) && ((E.ime_sel + 1u) < n))) {
            E.ime_sel++;
            drow = ALL_ROWS;
        } else if ((key == KEY_ESC)) {
            E.ime_menu = false;
            drow = ALL_ROWS;
        } else if (((key == KEY_ENTER) && (E.ime_sel < n))) {
            ime_set_language(il[E.ime_sel].code);
            E.ime_menu = false;
            drow = ALL_ROWS;
            set_msg(ime_last_message());
        }
        return true;
    }
    if ((key == KEY_F(9))) { // IME の言語（このエディタの間だけ）
        E.ime_menu = true;
        E.ime_sel = (unsigned)ime_language();
        drow = ALL_ROWS;
        E.dirty = true;
        return true;
    }
    if ((key == KEY_F(8))) { // 日本語の予測変換
        if ((strcmp(ime_language_code(), "ja") == 0)) {
            const bool on = ime_toggle_japanese_prediction();
            set_msg((on ? L("日本語の予測変換: オン")
                        : L("日本語の予測変換: オフ")));
        } else {
            set_msg(L("日本語IMEで使います"));
        }
        return true;
    }
    if (((key == KEY_IME) || (key == KEY_F(12)))) { // IME のオン・オフ
        if ((ime_mode() == IME_OFF))
            ime_set_mode(IME_HIRA);
        else {
            ime_flush(pending_commit, sizeof pending_commit);
            if (pending_commit[0])
                enqueue(-2);
            ime_set_mode(IME_OFF);
        }
        E.msg[0] = 0;
        return true;
    }
    if (((ime_mode() != IME_OFF) && (key == 0x15))) { // Ctrl-U: ユーザー辞書
        const int r = ime_user_add_current();
        set_msg(((r >= 0) ? ime_last_message()
                          : L("ユーザー辞書に追加できません")));
        E.dirty = true;
        return true;
    }
    if (E.conv_wait)
        conv_now(); // 変換を待たせている間に次のキーが来た: 先に変換する
    if ((ime_mode() != IME_OFF)) {
        // Space で連文節の変換に入る: 先に変換の行の背景色を替えて描き、次のフレームで変換する（2026-11-15、ユーザー指示:
        // 処理に入ったことが見えるように）。日本語で、組成があり、まだ変換していない（予測を出しているときも）とき
        if (((((key == ' ') && (!strcmp(ime_language_code(), "ja"))) &&
              ime_composing()) &&
             ((!ime_converting()) || ime_predicting()))) {
            E.conv_wait = true;
            return true;
        }
        if (imecand_key(key))
            return true; // 候補の窓（上下・→→→・大きな窓）が先に見る
        char c[sizeof pending_commit];
        const bool used = ime_key(key, c, sizeof c);
        if (c[0]) {
            if ((!pending_commit[0])) {
                memcpy(pending_commit, c, sizeof c);
                enqueue(-2);
            }
        }
        if (used)
            return true;
    }
    E.msg[0] = 0;
    switch (key) {
    case KEY_F(1):
        E.help = true;
        return true;
    case KEY_F(5): // 色分けの言語を巡回（2026-11-13）
        E.lang = (((E.lang + 1u) % SYN_LANGS));
        E.syn_pos = 0;
        syn_track_reset((&E.trk));
        {
            char m[64];
            snprintf(m, sizeof m, L("色分け: %s"), syn_label(E.lang));
            set_msg(m);
        }
        drow = ALL_ROWS;
        return true;
    case KEY_F(2):
    case 0x13:
        if ((!E.kq_n))
            save_start();
        else
            enqueue(key);
        return true; // F2 / Ctrl-S
    case KEY_F(10):
    case KEY_ESC:
        if (E.kq_n) {
            enqueue(key);
            return true;
        }
        if ((E.modified && (!E.ro))) {
            E.ask_close = true;
            return true;
        }
        close_now();
        return true;
    default:
        break;
    }
    if ((E.ro && is_edit_key(key))) {
        set_msg("読み出し専用のドライブです (read-only)");
        return true;
    }
    enqueue(key);
    return true;
}

// ---- 外向き ----
bool fedit_open(const char *path, const char *name, uint32_t size,
                bool writable, fedit_writer_fn writer, const char **why) {
    if (E.open) {
        *why = "already open";
        return false;
    }
    if ((size > LOAD_MAX)) {
        *why = "the file is too large (1 MB max)";
        return false;
    }
    memset((&E), 0, sizeof E);
    E.cap = (((size * 2u) + GAP_MIN)); // Shift_JIS -> UTF-8 で 1.5 倍まで増える
    E.buf = app_alloc_psram(E.cap, 4, "edit buffer");
    E.win = app_alloc_psram(
        WIN, 4,
        "edit window"); // PSRAM: 32KB の読み込み環を SRAM に残す（2026-11-03）
    if (((!E.buf) || (!E.win))) {
        if (E.buf)
            app_free_psram(E.buf);
        if (E.win)
            app_free_psram(E.win);
        if (wcache) {
            app_free(wcache);
            wcache = NULL;
        } // 2026-11-01: 返していなかった（開けないたびに 1KB ずつ残った）
        E.buf = NULL;
        E.win = NULL;
        *why = "no memory for the buffer";
        return false;
    }
    stage_n = 0;
    snprintf(E.path, sizeof E.path, "%s", path);
    snprintf(E.name, sizeof E.name, "%s", name);
    E.ro = (!writable);
    E.writer = writer;
    E.gap_s = 0;
    E.gap_e = E.cap;
    E.lines = 1;
    snprintf(E.ime_open_code, sizeof E.ime_open_code, "%s",
             ime_language_code());
    E.lang = syn_from_name(
        name); // 色分け（無くても編集はできる。作業場は読み込みの受け場のあとで取る）
    E.open = true;
    E.dirty = true;
    prev_row = (~0u);
    drow = ALL_ROWS;
    E.fb_was_visible = vga_fb_visible();
    vga_set_fb_visible(false);
    text_enable(true);
    if (size) {
        if ((!fload_open(
                path, size,
                why))) { // 2026-11-01: 窓と幅の置き場も返す（返していなかった。8KB + 1KB が残った）
            app_free_psram(E.buf);
            E.buf = NULL;
            app_free_psram(E.win);
            E.win = NULL;
            if (wcache) {
                app_free(wcache);
                wcache = NULL;
            }
            E.open = false;
            vga_set_fb_visible(E.fb_was_visible);
            return false;
        }
        E.loading = true;
        set_msg("読み込んでいます... (loading)");
    }
    // 幅の控えと色分けの作業場は、読み込みの受け場（SRAM 32KB）と FAT の名前の作業場を取ったあとで（2026-11-13: 先に 1KB を取ると
    // SRAM の空きが割れて名前の作業場 2.2KB が取れず、エディタが開かなかった。#78）。どちらも無くても動く
    wcache = app_alloc((WCACHE * sizeof *wcache), 4, "edit widths");
    if (wcache)
        memset(wcache, 0, (WCACHE * sizeof *wcache));
    // 色分けの作業場（読み込みの受け場（SRAM 32KB）を取ったあとで。先に取ると SRAM の空きを割って受け場が取れないことがある）
    E.syn_c = app_alloc((2u * SYN_LINE_MAX), 4, "edit syntax line");
    if ((!E.syn_c)) {
        E.syn_c = app_alloc_psram((2u * SYN_LINE_MAX), 4, "edit syntax line");
        E.syn_psram = ((E.syn_c != NULL));
    }
    if (E.syn_c)
        E.syn_k = ((E.syn_c + SYN_LINE_MAX));
    char l[300];
    snprintf(l, sizeof l, "[edit] open %s (%lu bytes)%s", path,
             (unsigned long)size, (E.ro ? " read-only" : ""));
    fio_log(l);
    return true;
}

static void close_now(void) {
    if (E.loading) {
        fload_abort();
        return;
    } // 読み込みの途中: 止まってから（fedit_app_time）
    ime_cancel();
    if (E.ime_open_code[0])
        ime_set_language(
            E.ime_open_code); // エディタの間だけの変更をファイラーの設定へ戻す
    ime_set_mode(IME_OFF);    // ファイラーへ戻ったら A（2026-11-03）
    if (E.buf) {
        app_free_psram(E.buf);
        E.buf = NULL;
    }
    if (E.win) {
        app_free_psram(E.win);
        E.win = NULL;
    }
    if (wcache) {
        app_free(wcache);
        wcache = NULL;
    }
    if (E.syn_c) {
        if (E.syn_psram)
            app_free_psram(E.syn_c);
        else
            app_free(E.syn_c);
        E.syn_c = ((E.syn_k = NULL));
    }
    E.win_len = 0;
    vga_set_fb_visible(E.fb_was_visible);
    prev_row = (~0u);
    drow = 0;
    E.open = false;
    fio_log("[edit] closed");
}

bool fedit_active(void) {
    return E.open;
}
void fedit_close(void) {
    if ((E.open && (!E.saving))) {
        ime_cancel();
        if (E.loading) {
            fload_abort();
            while ((!fload_close()))
                tight_loop_contents();
            E.loading = false;
        }
        close_now();
    }
}

bool fedit_app_time(void) {
    if ((!E.open))
        return false;
    if (E.loading) {
        fload_app_time(load_chunk, NULL);
        if ((!fload_active())) {
            if ((!fload_close()))
                return true;
            E.loading = false;
            if (E.cr_pending) {
                put_byte('\r');
                E.cr_pending = false;
                stage_flush();
            }
            if (fload_failed())
                set_msg("読み込めませんでした (could not read)");
            else {
                char m[96];
                snprintf(
                    m, sizeof m, L("%lu 行%s%s"), (unsigned long)E.lines,
                    (E.enc_sjis
                         ? L("  Shift_JIS を UTF-8 で開きました（保存は UTF-8）")
                         : ""),
                    (E.ro ? L("  読み出し専用") : ""));
                set_msg(m);
            }
            E.cur = 0;
            E.cur_line = 0;
            E.top = 0;
            E.top_line = 0;
            E.modified = false;
        }
        E.dirty = true;
    }
    if ((E.saving && E.save_done)) {
        E.saving = false;
        if (E.save_ok) {
            E.modified = false;
            set_msg("保存しました (saved)");
        } else {
            set_msg("保存できませんでした (write failed)");
            E.close_after_save = false;
        }
        char l[96];
        snprintf(l, sizeof l, "[edit] save %s", (E.save_ok ? "ok" : "FAILED"));
        fio_log(l);
        if (E.close_after_save) {
            E.close_after_save = false;
            close_now();
            return false;
        }
    }
    if ((!E.open))
        return false;
    // 待っているキー: 編集のキーはギャップがカーソルに届いてから
    while (((E.kq_n && (!E.loading)) && (!E.saving))) {
        const int key = E.keyq[E.kq_r];
        if (((is_edit_key(key) && (!E.ro)) && (!gap_to_cursor())))
            break; // 次のフレームで続きを寄せる
        E.kq_r = (((E.kq_r + 1u) % KEYQ));
        E.kq_n--;
        if (((key == KEY_F(2)) || (key == 0x13))) {
            save_start();
            break;
        }
        if (((key == KEY_F(10)) || (key == KEY_ESC))) {
            if ((E.modified && (!E.ro)))
                E.ask_close = true;
            else {
                close_now();
                return false;
            }
            break;
        }
        do_key(key);
        E.dirty = true;
        if ((video_app_us_left() < (2u * ROW_US_MIN)))
            break; // 描く時間を残す
    }
    if ((!E.open))
        return false;
    if ((E.dirty && (video_app_us_left() >= ROW_US_MIN))) {
        E.dirty = false;
        plan_rows();
    }
    {
        const unsigned m = chrome_mods();
        if ((m != E.mods)) {
            E.mods = m;
            drow |= ((1u << ROW_KEYS));
        }
    } // 修飾キーでファンクションキーの表示を替える
    if ((drow && (video_app_us_left() >= ROW_US_MIN)))
        draw_some();
    if (((E.conv_wait && (!drow)) && (!E.dirty)))
        conv_now(); // 背景色を替えた行を描き終えた: ここで変換する（次のフレームの描画で結果を出す）
    return true;
}
