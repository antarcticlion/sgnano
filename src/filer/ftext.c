// テキストビュアーとバイナリダンプ（2026-10-05）。フラッシュに置き、アプリ時間にだけ呼ぶ。
//
// ファイルは fload.c が PSRAM へ読み込む（アプリ時間に写す）。テキストは、写す前の塊（SRAM）を見て**表示行の索引**
// （各表示行の先頭のファイル位置、PSRAM）を作る。80 桁で折り返し、タブは 8 桁ごと、全角は 2 桁。
// 文字コードは最初の塊で決める: BOM か、正しい UTF-8 なら UTF-8、そうでなく Shift_JIS らしければ Shift_JIS。
// 全角の幅はフォント ROM を引かず、Unicode の範囲で決める（1画面 2400 字の ROM 引きはアプリ時間に収まらない）。
// キーは less に倣う（ftext_key の表）。検索は英字の大文字小文字を区別しない（キーボードから打てる ASCII）。
// 【2026-10-17】画面をファイラーに合わせた（fchrome.c）: 0・1 行目 = フルパス、2〜26 行目 = 本文、27・28 行目 = ファンクションキー、
// 29 行目 = 状態と版。テキストは Shift+F9 で 16 進へ、16 進は F9 でテキストへ（いま見ている先頭のファイル位置を合わせる）。
// そのため 16 進で開いても行の索引を作る
#include "filer/fstr.h"
#include "filer/fsyntax.h"
#include "filer/ime.h"
#include "filer/imecand.h"
#include "filer/fview.h"
#include "filer/fdisasm.h"
#include "filer/fchrome.h"
#include "filer/filer.h"
#include "filer/sjis.h"
#include "filer/filer_int.h"
#include "input/keycode.h"
#include "mem/appmem.h"
#include "video/text.h"
#include "video/video.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"

#define VIEW_TOP                                                               \
    2u // 本文は 2〜26 行目（2026-10-17。0・1 行目は見出し、27〜29 行目はキーと状態）
#define VIEW_ROWS 25u
#define COLS TEXT_COLS
#define FILE_CAP                                                               \
    (4u * 1024u * 1024u)          // 読み込む上限（大きいファイルは先頭だけ）
#define INDEX_CAP (512u * 1024u)  // 表示行の上限
#define DRAW_US 1000u             // 1画面を描くのに要るアプリ時間の残り
#define SEARCH_STEP (48u * 1024u) // 1フレームに探す量

#define C_BODY TATTR(15, 0)
#define C_CTRL TATTR(6, 0)
#define C_STATUS TATTR(15, 1) // 29 行目の状態（紺地）
#define C_INPUT TATTR(14, 1)  // 検索のパターンを打っている
#define C_BOX TATTR(15, 1)

enum { ENC_UTF8, ENC_SJIS };

static struct {
    bool open, dump, closing, help, dirty, status_dirty;
    bool
        fkey_dirty; // ファンクションキーの行だけを描き直す（修飾キーの表示。2026-11-05）
    bool scroll_redraw;  // スクロールの本文を少しずつ描き直す（2026-11-06）
    unsigned scroll_row; // 次に描く本文の行（0..VIEW_ROWS）
    unsigned
        mods; // 表示しているファンクションキーの修飾キーの組み合わせ（2026-10-18）
    char name[64];
    char drive,
        *folder; // 見出し（開いたときのファイラーのフォルダ。PSRAM、SRAM を増やさないよう）
    uint32_t *index; // PSRAM: 表示行の先頭のファイル位置
    uint32_t
        index_cap; // 索引の大きさ（行数。2026-11-18: ファイルの大きさに合わせる）
    uint32_t rows; // 索引にある行の数（テキスト）
    bool index_full;
    // 索引を作る途中の状態（塊をまたぐ）
    int enc;
    bool enc_decided;
    uint32_t col;
    uint8_t need; // 残りの継続バイト（UTF-8）/ 2バイト目（Shift_JIS）
    uint32_t cp, char_start;
    uint32_t top;
    // 逆アセンブラ（2026-12-15）: dis のとき top はファイルのバイト位置
    bool dis;
    uint8_t dcpu;
    uint32_t dis_base;
    uint32_t dis_entry;
    uint32_t dis_anchor;
    uint32_t dis_back[32];
    uint8_t dis_back_n;
    // 検索
    bool input; // パターンを打っている
    int in_dir; // 打っているパターンの向き（1 = /、-1 = ?）
    char pat[48];
    unsigned pat_len;
    int dir; // 最後の検索の向き
    bool searching;
    uint32_t s_pos,
        s_end; // 探す範囲（前向きは s_pos から s_end へ、後ろ向きは s_pos から s_end へ下がる）
    char msg[64];
    uint32_t last_pct;
    // 色分け（2026-11-13）: 言語は拡張子から、F5 で巡回。行をまたぐ状態は索引と並べて表示行ごとに控える（PSRAM）
    unsigned lang;
    uint8_t
        *synst; // 表示行の頭の状態（syn_track_pack、論理行の頭だけ意味がある）
    syn_track_t trk;
    uint8_t *syn_c,
        *syn_k; // 1 論理行の字と種類（SYN_LINE_MAX ずつ。SRAM のアリーナか PSRAM）
    bool syn_psram;
    uint32_t
        syn_ls; // syn_c / syn_k に入っている論理行（その頭の表示行。~0 = 無し）
    unsigned syn_n;
} T;

static void *compose;
static bool compose_psram;
static uint32_t
    dirty_since_ms; // 全体を描くのを待ち始めた時刻（アプリ時間が足りないとき。2026-11-05）

static uint32_t total_rows(void);

// ログを1行（溜めて開始後に出す。画面を見られないときのため）
static void vlog(const char *what) {
    char m[160];
    snprintf(m, sizeof m, "[view] %s: %s  top %lu/%lu  loaded %lu/%lu%s",
             T.name, what, (unsigned long)T.top, (unsigned long)total_rows(),
             (unsigned long)fload_loaded(), (unsigned long)fload_size(),
             (T.dis ? " DIS" : (T.dump ? "" : ((T.enc == ENC_SJIS) ? " SJIS" : " UTF-8"))));
    fio_log(m);
}

// ---- 文字の幅: フォント ROM のグリフの半角/全角のフラグで決める（2026-10-09。それまではコードの範囲の決め打ちで、
// 罫線（U+2500 台）など ROM では全角の文字を半角として並べ、索引の折り返しと表示がずれた）。索引も描画もアプリ時間 ----
static unsigned cp_width(uint32_t cp) {
    return text_cell_width(cp);
}

// Shift_JIS の2バイトを Unicode に（表に無ければ中黒）
static uint32_t sjis_cp(uint8_t lead, uint8_t trail) {
    const uint32_t cp = sjis_to_ucs(lead, trail);
    return ((cp ? cp : 0x30FBu));
}

// ---- 文字コードの判定（最初の塊）----
static int detect(const uint8_t *p, uint32_t n) {
    if (((((n >= 3) && (p[0] == 0xEF)) && (p[1] == 0xBB)) && (p[2] == 0xBF)))
        return ENC_UTF8;
    unsigned bad = 0, multi = 0;
    for (uint32_t i = 0; (i < n);) {
        const uint8_t b = p[i];
        if ((b < 0x80)) {
            i++;
            continue;
        }
        const unsigned len =
            ((((b & 0xE0u) == 0xC0u)
                  ? 2u
                  : (((b & 0xF0u) == 0xE0u)
                         ? 3u
                         : (((b & 0xF8u) == 0xF0u) ? 4u : 0u))));
        if ((((!len) || (b == 0xC0u)) || (b == 0xC1u))) {
            bad++;
            i++;
            continue;
        }
        if (((i + len) > n))
            break; // 塊の終わりで切れた
        bool ok = true;
        for (unsigned k = 1; (k < len); (k++))
            if (((p[(i + k)] & 0xC0u) != 0x80u))
                ok = false;
        if (ok) {
            multi++;
            i += len;
        } else {
            bad++;
            i++;
        }
    }
    return (((bad && ((bad * 8u) > multi))
                 ? ENC_SJIS
                 : ENC_UTF8)); // 壊れた UTF-8 が目立てば Shift_JIS
}

// ---- 索引 ----
static void new_row(uint32_t at) {
    if ((T.rows >= T.index_cap)) {
        T.index_full = true;
        return;
    }
    if (T.synst)
        T.synst[T.rows] =
            syn_track_pack((&T.trk)); // 改行のあとなら次の論理行の頭の状態
    T.index[(T.rows++)] = at;         // PSRAM（アプリ時間）
}

static void
put_width(unsigned w) { // 幅 w の文字を置く（収まらなければ次の行へ）
    if (((T.col + w) > COLS)) {
        new_row(T.char_start);
        T.col = 0;
    }
    T.col += w;
}

static void index_byte(uint8_t b, uint32_t pos) {
    if (T.synst)
        syn_track_byte((&T.trk),
                       b); // 先に（改行を数えてから次の行の状態を控える）
    if (T.need) {          // 多バイト文字の続き
        if ((T.enc == ENC_SJIS)) {
            T.need = 0;
            put_width(cp_width(sjis_cp((uint8_t)T.cp, b)));
            return;
        }
        if (((b & 0xC0u) == 0x80u)) {
            T.cp = (((T.cp << 6) | (b & 0x3Fu)));
            if (((--T.need) == 0))
                put_width(cp_width(T.cp));
            return;
        }
        T.need = 0;
        put_width(1); // 壊れた並び: '?' 1 つ
    }
    T.char_start = pos;
    if ((b == '\n')) {
        new_row((pos + 1u));
        T.col = 0;
        return;
    }
    if ((b == '\r'))
        return;
    if ((b == '\t')) {
        const unsigned w = ((8u - (T.col % 8u)));
        if (((T.col + w) > COLS)) {
            new_row(pos);
            T.col = 0;
        } else
            T.col += w;
        return;
    }
    if ((b < 0x80u)) {
        put_width((((b < 0x20u) || (b == 0x7Fu)) ? 2u : 1u));
        return;
    } // 制御文字は ^X の 2 桁
    if ((T.enc == ENC_SJIS)) {
        if (sjis_lead(b)) {
            T.cp = b;
            T.need = 1;
            return;
        }
        put_width((((b >= 0xA1u) && (b <= 0xDFu))
                       ? cp_width((0xFF61u + (b - 0xA1u)))
                       : 1u)); // 半角カナ・知らないバイト（'?'）
        return;
    }
    if (((b & 0xE0u) == 0xC0u)) {
        T.cp = ((b & 0x1Fu));
        T.need = 1;
    } else if (((b & 0xF0u) == 0xE0u)) {
        T.cp = ((b & 0x0Fu));
        T.need = 2;
    } else if (((b & 0xF8u) == 0xF0u)) {
        T.cp = ((b & 0x07u));
        T.need = 3;
    } else
        put_width(1);
}

static void index_chunk(const uint8_t *p, uint32_t n, uint32_t off,
                        void *user) {
    (void)user;
    if (T.index_full)
        return; // 16 進で開いても作る（F9 でテキストへ切り替えるため）
    if ((!T.enc_decided)) {
        T.enc = detect(p, n);
        T.enc_decided = true;
    }
    for (uint32_t i = 0; ((i < n) && (!T.index_full)); (i++))
        index_byte(p[i], (off + i));
}

// ---- 行の数と範囲 ----
static uint32_t total_rows(void) {
    if (T.dis)
        return ((fload_loaded() ? 1u : 0u));
    if (T.dump)
        return (((fload_loaded() + 15u) / 16u));
    uint32_t r = T.rows;
    if ((!T.index))
        return r; // 閉じたあと（2026-12-06、意地悪テスト: 索引を返したあとの vlog("closed") が
                  // NULL + 行の数 x 4 を読み、30 万行のファイルで HardFault になった）
    if ((((r > 1) && (!fload_active())) &&
         (T.index[(r - 1)] >= fload_loaded())))
        r--; // 末尾の改行の後ろの空行は数えない
    return r;
}
static uint32_t max_top(void) {
    if (T.dis)
        return ((fload_loaded() ? (fload_loaded() - 1u) : 0u));
    const uint32_t n = total_rows();
    return (((n > VIEW_ROWS) ? (n - VIEW_ROWS) : 0u));
}

static void scroll(int32_t d) {
    int64_t t = (((int64_t)T.top + d));
    if ((t > (int64_t)max_top()))
        t = max_top();
    if ((t < 0))
        t = 0;
    if (((uint32_t)t != T.top)) {
        T.top = (uint32_t)t;
        // 【2026-11-06】全体を描き直すと 1ms のアプリ時間待ちで重い。本文を数行ずつ描き直す
        T.scroll_redraw = true;
        T.scroll_row = 0;
    }
}

// ---- 描く ----
// buf[i..n) の 1 字を読む（描くのと色分けの字の並びで同じ数え方にする）。戻り値はバイト数、*w は幅
static unsigned read_char(const uint8_t *buf, uint32_t i, uint32_t n,
                          uint32_t *cpo, unsigned *wo) {
    const uint8_t b = buf[i];
    uint32_t cp;
    unsigned w, len = 1;
    if ((b < 0x80u)) {
        cp = b;
        w = 1;
    } else if ((T.enc == ENC_SJIS)) {
        if (((b >= 0xA1u) && (b <= 0xDFu))) {
            cp = ((0xFF61u + (b - 0xA1u)));
            w = cp_width(cp);
        } else if ((sjis_lead(b) && ((i + 1u) < n))) {
            cp = sjis_cp(b, buf[(i + 1)]);
            w = cp_width(cp);
            len = 2;
        } else {
            cp = '?';
            w = 1;
        }
    } else {
        len = ((((b & 0xE0u) == 0xC0u)
                    ? 2u
                    : (((b & 0xF0u) == 0xE0u)
                           ? 3u
                           : (((b & 0xF8u) == 0xF0u) ? 4u : 1u))));
        if (((len == 1u) || ((i + len) > n))) {
            cp = '?';
            len = 1;
            w = 1;
        } else {
            cp = ((b & (0x7Fu >> len)));
            for (unsigned k = 1; (k < len); (k++))
                cp = (((cp << 6) | (buf[(i + k)] & 0x3Fu)));
            w = cp_width(cp);
        }
    }
    *cpo = cp;
    *wo = w;
    return len;
}
// 描くとき数える字か（改行・CR・BOM は数えない）
static bool counted(uint32_t cp) {
    return ((((cp != '\n') && (cp != '\r')) && (cp != 0xFEFFu)));
}

// 表示行 r の論理行を色分けする。*ci0 に r の頭の字の番号。色を付けないなら false
static bool syn_line(uint32_t r, unsigned *ci0) {
    if ((((!T.lang) || (!T.syn_c)) || T.dump))
        return false;
    const uint8_t *data = fload_data();
    uint32_t ls = r; // 論理行の頭の表示行（折り返しをさかのぼる。64 行まで）
    while (((((ls > 0) && ((r - ls) < 64u)) && (T.index[ls] > 0)) &&
            (data[(T.index[ls] - 1u)] != '\n')))
        ls--;
    const uint32_t from = T.index[ls], target = T.index[r],
                   loaded = fload_loaded();
    uint8_t buf[132];
    uint32_t pos = from, bn = 0,
             bi = 0; // buf に [pos - bn + bi ...] 読んである
    unsigned n = 0;
    bool got0 = ((r == ls));
    *ci0 = 0;
    const bool build = ((T.syn_ls != ls));
    for (;;) {
        if (((bn - bi) <
             4u)) { // 字が塊の境で切れないよう、残りを前へ寄せて足す
            memmove(buf, (buf + bi), (bn - bi));
            bn -= bi;
            bi = 0;
            const uint32_t take =
                ((((loaded - pos) < (sizeof buf - bn)) ? (loaded - pos)
                                                       : (sizeof buf - bn)));
            memcpy((buf + bn), (data + pos), take);
            bn += take;
            pos += take; // PSRAM から（アプリ時間）
        }
        if ((bi >= bn))
            break;
        const uint32_t at_pos = (((pos - bn) + bi));
        if (((!got0) && (at_pos >= target))) {
            *ci0 = n;
            got0 = true;
            if ((!build))
                break;
        }
        if ((n >= SYN_LINE_MAX)) {
            if (got0)
                break;
            n++;
            bi++;
            continue;
        } // 色を付けない先: 数えるだけ
        uint32_t cp;
        unsigned w;
        const unsigned l = read_char(buf, bi, bn, (&cp), (&w));
        if ((cp == '\n'))
            break;
        bi += l;
        if ((!counted(cp)))
            continue;
        if (build)
            T.syn_c[n] = (((cp < 0x80u) ? (uint8_t)cp : 0x80u));
        n++;
    }
    if ((!got0))
        *ci0 = n;
    if (build) {
        T.syn_n = (((n < SYN_LINE_MAX) ? n : SYN_LINE_MAX));
        (void)syn_classify(T.lang, T.syn_c, T.syn_n,
                           (T.synst ? syn_unpack(T.synst[ls], T.lang) : 0u),
                           T.syn_k);
        T.syn_ls = ls;
    }
    return true;
}

static void draw_text_row(unsigned y, uint32_t r) {
    const uint8_t *data = fload_data();
    const uint32_t start = T.index[r];
    uint32_t end = ((((r + 1u) < T.rows) ? T.index[(r + 1u)] : fload_loaded()));
    if ((end > (start + (COLS * 4u))))
        end = ((start + (COLS * 4u)));
    uint8_t buf[COLS * 4u];
    memcpy(buf, (data + start), (end - start)); // PSRAM から（アプリ時間）
    unsigned ci = 0;
    const bool syn = syn_line(r, (&ci)); // 色分け（2026-11-13）
#define SYN_ATTR()                                                             \
    ((syn && ci < T.syn_n) ? syn_attr(T.syn_k[ci], C_BODY) : C_BODY)
    unsigned x = 0;
    for (uint32_t i = 0; ((i < (end - start)) && (x < COLS));) {
        const uint8_t b = buf[i];
        if (((b == '\n') || (b == '\r'))) {
            i++;
            continue;
        }
        if ((b == '\t')) {
            const uint32_t a = SYN_ATTR();
            const unsigned t = ((8u - (x % 8u)));
            for (unsigned k = 0; ((k < t) && (x < COLS)); (k++))
                x += text_put(x, y, ' ', a);
            i++;
            ci++;
            continue;
        }
        if (((b < 0x20u) || (b == 0x7Fu))) { // 制御文字は ^X
            x += text_put(x, y, '^', C_CTRL);
            if ((x < COLS))
                x += text_put(
                    x, y, ((b == 0x7Fu) ? '?' : (uint32_t)(b + 0x40u)), C_CTRL);
            i++;
            ci++;
            continue;
        }
        uint32_t cp;
        unsigned w;
        const unsigned len = read_char(buf, i, (end - start), (&cp), (&w));
        if ((cp == 0xFEFFu)) {
            i += len;
            continue;
        } // BOM は見せない
        if (((x + w) > COLS))
            break;
        x += text_put_w(x, y, cp, SYN_ATTR(), w);
        i += len;
        ci++;
    }
#undef SYN_ATTR
}

static void draw_dump_row(unsigned y, uint32_t r) {
    const uint32_t off = ((r * 16u)), loaded = fload_loaded();
    const uint32_t n = ((((loaded - off) < 16u) ? (loaded - off) : 16u));
    uint8_t b[16];
    memcpy(b, (fload_data() + off), n);
    char line[COLS + 1];
    int k = snprintf(line, sizeof line, "%08lX ", (unsigned long)off);
    for (unsigned i = 0; (i < 16); (i++)) {
        if ((i < n))
            k += snprintf((line + k), (sizeof line - (unsigned)k), "%s%02X",
                          ((i == 8) ? "  " : " "), b[i]);
        else
            k += snprintf((line + k), (sizeof line - (unsigned)k), "%s  ",
                          ((i == 8) ? "   " : " "));
    }
    k += snprintf((line + k), (sizeof line - (unsigned)k), "  ");
    for (unsigned i = 0; ((i < n) && (k < (int)COLS)); (i++))
        line[(k++)] = ((((b[i] >= 0x20) && (b[i] < 0x7F)) ? (char)b[i] : '.'));
    line[k] = 0;
    text_puts(0, y, line, C_BODY);
}

// 逆アセンブラの 1 行（アドレス・バイト列・命令）を描き、次の命令のファイル位置を返す
static uint32_t draw_dis_row(unsigned y, uint32_t off) {
    const uint8_t *data = fload_data();
    const uint32_t loaded = fload_loaded();
    if (off >= loaded)
        return loaded;
    fdis_insn_t in;
    fdis_decode((fdis_cpu_t)T.dcpu, (data + off), (loaded - off),
                (T.dis_base + off), (&in));
    char bytes[24];
    int k = 0;
    if (in.len > 6u) {
        for (unsigned i = 0; i < 5u; i++)
            k += snprintf((bytes + k), (sizeof bytes - (unsigned)k), "%02X ",
                          data[off + i]);
        k += snprintf((bytes + k), (sizeof bytes - (unsigned)k), "..");
    } else {
        for (unsigned i = 0; i < in.len; i++)
            k += snprintf((bytes + k), (sizeof bytes - (unsigned)k), "%02X ",
                          data[off + i]);
    }
    while ((k < 18) && (k < (int)sizeof bytes - 1))
        bytes[(k++)] = ' ';
    bytes[k] = 0;
    char line[COLS + 48];
    snprintf(line, sizeof line, "%08lX  %s %s",
             (unsigned long)(T.dis_base + off), bytes, in.text);
    line[COLS] = 0;
    text_puts(0, y, line, C_BODY);
    return ((off + (in.len ? in.len : 1u)));
}

// 見出し（0・1 行目）: フルパスと、右に位置（テキストは表示行、16 進はファイル位置）
static void draw_header(void) {
    char right[40];
    const uint32_t n = total_rows();
    if (T.dis)
        snprintf(right, sizeof right, "%08lX/%08lX %s ",
                 (unsigned long)(T.dis_base + T.top),
                 (unsigned long)fload_loaded(), fdis_cpu_label((fdis_cpu_t)T.dcpu));
    else if (T.dump)
        snprintf(right, sizeof right, "%08lX/%08lX HEX ",
                 (unsigned long)(T.top * 16u), (unsigned long)fload_loaded());
    else {
        const uint32_t last =
            ((((T.top + VIEW_ROWS) < n) ? (T.top + VIEW_ROWS) : n));
        snprintf(right, sizeof right, "%lu-%lu/%lu %s ",
                 (unsigned long)(n ? (T.top + 1u) : 0u), (unsigned long)last,
                 (unsigned long)n, ((T.enc == ENC_SJIS) ? "SJIS" : "UTF-8"));
    }
    chrome_header(T.drive, (T.folder ? T.folder : ""), T.name, right);
}

// ファンクションキー（F2 / F3 / F6 / F7 はファイラーが受ける。F9 / Shift+F9 でテキストと 16 進を切り替える）
static const char *const fkey_label[CH_MODS][12] = {
    // 修飾キーの組み合わせごと（fchrome.h）
    {"1 ヘルプ", "2 FB切替", "3 文字面", "4", "5 色分け", "6 表示頁",
     "7 書込頁", "8 DIS", "9 ﾃｷｽﾄ", "10", "11", "12"},
    {"1", "2", "3", "4", "5", "6", "7", "8 CPU", "9 ﾊﾞｲﾅﾘ", "10", "11", "12"},
};
// 逆アセンブラ表示中は F8 が 16 進へ戻るので、そこだけラベルを替える（2026-12-15）
static const char *const fkey_label_dis[CH_MODS][12] = {
    {"1 ヘルプ", "2 FB切替", "3 文字面", "4", "5 色分け", "6 表示頁",
     "7 書込頁", "8 HEX", "9 ﾃｷｽﾄ", "10", "11", "12"},
    {"1", "2", "3", "4", "5", "6", "7", "8 CPU", "9 ﾊﾞｲﾅﾘ", "10", "11", "12"},
};

// 29 行目: 検索のパターン・知らせ・読み込みの進み、無ければキーの案内。右は版
static unsigned ime_anchor; // 検索の行の、候補の窓を出す桁
static void draw_status(void) {
    char line[COLS * 2];
    uint32_t a = C_STATUS;
    if (T.input) { // 未確定の文字は後から文節ごとに重ねる（2026-11-15）
        snprintf(line, sizeof line, "%c%s", ((T.in_dir > 0) ? '/' : '?'),
                 T.pat);
        chrome_b3(line, C_INPUT);
        const unsigned w0 =
            text_puts_clip(1, CH_ROW_B3, line, (CH_B3_LEFT - 2u), C_INPUT);
        imecand_sync(); // 変換した直後は先頭の文節を選ぶ
        const char *pre = ((ime_composing() ? ime_preedit() : NULL));
        const unsigned room =
            ((((CH_B3_LEFT - 8u) > (w0 + 1u)) ? ((CH_B3_LEFT - 9u) - w0)
                                              : 0u)); // 右の 6 桁は IME の状態
        char st[16];
        snprintf(st, sizeof st, "[%s]",
                 ((ime_mode() != IME_OFF) ? ime_state_label() : "A"));
        text_puts_clip(
            (CH_B3_LEFT - 7u), CH_ROW_B3, st, 6u,
            C_INPUT); // IME の状態（Ctrl+Space / F12 で切り替え。2026-11-15）
        const unsigned wp =
            imecand_inline((1u + w0), CH_ROW_B3, pre, room,
                           (C_INPUT | TATTR_UNDER), (&ime_anchor));
        if ((!pre))
            ime_anchor = ((1u + w0));
        text_put(((1u + w0) + wp), CH_ROW_B3, '_', C_INPUT);
        chrome_rev();
        return;
    } else {
        const uint32_t size = fload_size();
        char load[32] = "";
        if (fload_active())
            snprintf(load, sizeof load, L("読み込み中 %lu%%  "),
                     (unsigned long)(size ? (((uint64_t)fload_loaded() * 100u) /
                                             size)
                                          : 0u));
        else if (((fload_file_size() > fload_size()) || T.index_full))
            snprintf(load, sizeof load, L("（先頭だけ）  "));
        snprintf(line, sizeof line, "%s%s", load,
                 (T.msg[0]
                      ? T.msg
                      : (T.dis ? "DIS  q ESC: back  F1: help"
                               : (T.dump ? L("16 進  q ESC: 戻る  F1: ヘルプ")
                                         : L("テキスト  q ESC: 戻る  F1: ヘルプ")))));
    }
    chrome_b3(line, a);
    chrome_rev();
}

// F1 のヘルプ（2026-10-17 に日本語にした）。本文の上に重ねる
static void draw_help(void) {
    static const struct {
        const char *k, *d;
    } help[] = {
        {NULL, "ビュアーのキー（less 風。テキストと 16 進で共通）"},
        {"j e Down Enter", "1 行進む"},
        {"k y Up", "1 行戻る"},
        {"Space f z PgDn", "1 ページ進む"},
        {"b w PgUp", "1 ページ戻る"},
        {"d / u", "半ページ進む / 戻る"},
        {"g < Home / G > End", "先頭 / 最後"},
        {"/文字列  ?文字列", "下へ探す / 上へ探す（大文字小文字は区別しない）"},
        {"n / N", "次 / 前を探す"},
        {"Shift+F9", "16 進で表示する（いま見ている所のまま）"},
        {"F9", "テキストで表示する（いま見ている所のまま）"},
        {"F8 / Shift+F8", "Disassemble / CPU (M33, x86, 6502, Z80, 68000)"},
        {"F5", "色分けを替える（C/C++・mruby・MicroPython・SG BASIC・なし）"},
        {"F2 / F3", "FB / テキスト面を出す・隠す"},
        {"F6 / F7", "FB の表示ページ / 書き込みページ"},
        {"q ESC", "ファイラーへ戻る"},
        {"F1", "このヘルプを閉じる"},
    };
    const unsigned n = ((sizeof help / sizeof help[0])), w = COLS, x = 0,
                   y = ((VIEW_TOP +
                         3u)); // 80 桁いっぱい（ファイラーのヘルプと同じ）
    for (unsigned r = 0; (r < (n + 2u)); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), (y + r), ' ', C_BOX);
    for (unsigned i = 0; (i < n); (i++)) {
        const unsigned r = (((y + 1u) + i));
        if ((!help[i].k)) {
            text_puts_clip((x + 2u), r, L(help[i].d), (w - 4u),
                           (C_BOX | TATTR_UNDER));
            continue;
        }
        text_puts_clip((x + 3u), r, L(help[i].k), 20u, C_BOX);
        text_puts_clip((x + 24u), r, L(help[i].d), (w - 25u), C_BOX);
    }
}

static void draw(void) {
    if ((!compose)) {
        compose = app_alloc_psram(
            TEXT_COMPOSE_BYTES, 4,
            "viewer compose"); // 2026-11-03: PSRAM を先に（SRAM を残す）
        compose_psram = ((compose != NULL));
        if ((!compose))
            compose = app_alloc(TEXT_COMPOSE_BYTES, 4, "viewer compose");
    }
    text_compose_begin(compose);
    text_clear(
        TATTR(15, 0)); // 本文は背景を塗る（FB の画像の上でも読めるように）
    draw_header();
    if (T.dis) {
        uint32_t off = T.top;
        for (unsigned y = 0; (y < VIEW_ROWS); (y++)) {
            if (off >= fload_loaded())
                break;
            off = draw_dis_row((VIEW_TOP + y), off);
        }
    } else {
        const uint32_t n = total_rows();
        for (unsigned y = 0; ((y < VIEW_ROWS) && ((T.top + y) < n)); (y++)) {
            if (T.dump)
                draw_dump_row((VIEW_TOP + y), (T.top + y));
            else
                draw_text_row((VIEW_TOP + y), (T.top + y));
        }
    }
    chrome_fkeys((T.dis ? fkey_label_dis : fkey_label), T.mods);
    draw_status();
    if (T.input) {
        unsigned px, py, pw, ph;
        imecand_draw(ime_anchor, CH_ROW_B3, (&px), (&py), (&pw), (&ph));
    } // 検索の候補の窓（29 行目なので上へ）
    if (T.help)
        draw_help();
    text_compose_end();
    T.scroll_redraw = false;
    T.scroll_row = 0;
}

// ---- 検索（アプリ時間に少しずつ。PSRAM を読む）----
static int fold(int c) {
    return ((((c >= 'a') && (c <= 'z')) ? (c - 32) : c));
}

static uint32_t
row_of(uint32_t off) { // ファイル位置 -> その位置を含む表示行（二分探索）
    if (T.dis)
        return (((T.dcpu == FDIS_M33) ? (off & ~1u) : off));
    if (T.dump)
        return ((off / 16u));
    uint32_t lo = 0, hi = T.rows;
    while (((hi - lo) > 1u)) {
        const uint32_t mid = (((lo + hi) / 2u));
        if ((T.index[mid] <= off))
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}
static uint32_t row_off(uint32_t r) {
    if (T.dis)
        return r;
    if (T.dump)
        return ((r * 16u));
    return (((r < T.rows) ? T.index[r] : fload_loaded()));
}

static void start_search(int dir) {
    if ((!T.pat_len)) {
        snprintf(T.msg, sizeof T.msg, "no pattern");
        T.status_dirty = true;
        return;
    }
    T.dir = dir;
    T.searching = true;
    if ((dir > 0)) {
        T.s_pos = row_off((T.top + 1u));
        T.s_end = fload_loaded();
    } else {
        T.s_pos = row_off(T.top);
        T.s_end = 0;
    }
    snprintf(T.msg, sizeof T.msg, "searching...");
    T.status_dirty = true;
}

static void search_step(void) {
    const uint8_t *data = fload_data();
    const uint32_t plen = T.pat_len;
    uint8_t buf[1024 + 48];
    uint32_t done = 0;
    while ((done < SEARCH_STEP)) {
        if ((video_app_us_left() < 300u))
            return; // 続きは次のフレーム
        if ((T.dir > 0)) {
            if (((T.s_pos + plen) > T.s_end))
                break;
            uint32_t n = ((T.s_end - T.s_pos));
            if ((n > ((1024u + plen) - 1u)))
                n = (((1024u + plen) - 1u));
            memcpy(buf, (data + T.s_pos), n);
            for (uint32_t i = 0; ((i + plen) <= n); (i++)) {
                uint32_t k = 0;
                while (((k < plen) &&
                        (fold(buf[(i + k)]) == fold((uint8_t)T.pat[k]))))
                    k++;
                if ((k == plen)) {
                    T.searching = false;
                    T.msg[0] = 0;
                    T.top = row_of((T.s_pos + i));
                    if ((T.top > max_top()))
                        T.top = max_top();
                    T.dis_back_n = 0;
                    T.dis_anchor = T.dis_entry;
                    T.dirty = true;
                    vlog("found");
                    return;
                }
            }
            const uint32_t adv = ((n - (plen - 1u)));
            T.s_pos += adv;
            done += adv;
        } else {
            if ((T.s_pos < plen))
                break;
            uint32_t n = T.s_pos;
            if ((n > ((1024u + plen) - 1u)))
                n = (((1024u + plen) - 1u));
            const uint32_t from = ((T.s_pos - n)); // [from, s_pos) を後ろから
            memcpy(buf, (data + from), n);
            for (uint32_t i = ((n - plen) + 1u); ((i--) > 0);) {
                uint32_t k = 0;
                while (((k < plen) &&
                        (fold(buf[(i + k)]) == fold((uint8_t)T.pat[k]))))
                    k++;
                if ((k == plen)) {
                    T.searching = false;
                    T.msg[0] = 0;
                    T.top = row_of((from + i));
                    if ((T.top > max_top()))
                        T.top = max_top();
                    T.dis_back_n = 0;
                    T.dis_anchor = T.dis_entry;
                    T.dirty = true;
                    vlog("found (backward)");
                    return;
                }
            }
            const uint32_t adv = ((n - (plen - 1u)));
            T.s_pos -= adv;
            done += adv;
        }
    }
    if (((T.dir > 0) ? ((T.s_pos + plen) > T.s_end) : (T.s_pos < plen))) {
        T.searching = false;
        snprintf(T.msg, sizeof T.msg, "pattern not found");
        T.status_dirty = true;
        vlog("pattern not found");
    }
}

// ---- 公開 ----
static bool open_common(const char *path, uint8_t *mem, const char *name,
                        uint32_t size, bool dump, const char **why);
bool ftext_open(const char *path, const char *name, uint32_t size, bool dump,
                const char **why) {
    return open_common(path, NULL, name, size, dump, why);
}
bool ftext_open_mem(const char *name, uint8_t *text, uint32_t n,
                    const char **why) {
    return open_common(NULL, text, name, n, false, why);
}
static bool open_common(const char *path, uint8_t *mem, const char *name,
                        uint32_t size, bool dump, const char **why) {
    if (T.open) {
        if (mem)
            app_free_psram(mem);
        *why = "busy";
        return false;
    } // mem は預かったもの（2026-11-15）
    memset((&T), 0, sizeof T);
    T.dump = dump;
    snprintf(T.name, sizeof T.name, "%s", name);
    const uint32_t cap = (((size < FILE_CAP) ? size : FILE_CAP));
    // 【2026-11-18】索引と色分けの状態は、ファイルの行数の上限（1 行は 1 バイト以上）に合わせて取る。
    // 以前は大きさに関係なく INDEX_CAP（2MB）と 512KB を取り、小さいファイルでも 2.5MB を使っていた
    // （写しの 614KB が取れなくなる原因）。
    T.index_cap = ((cap + 1u));
    if ((T.index_cap > INDEX_CAP))
        T.index_cap = INDEX_CAP;
    { // 16 進で開いても作る（2026-10-17、F9 でテキストへ切り替えるため）
        T.index = app_alloc_psram_high((T.index_cap * sizeof(uint32_t)), 4,
                                       "text index");
        if ((!T.index)) {
            if (mem)
                app_free_psram(mem);
            *why = "no PSRAM for the line index";
            return false;
        }
        T.index[0] = 0;
        T.rows = 1; // PSRAM（アプリ時間）
    }
    char cwd[264]; // 見出しのフォルダ（いまのファイラーのフォルダ "A:/dir"）
    filer_cwd(cwd, sizeof cwd);
    T.drive = (((cwd[0] && (cwd[1] == ':')) ? cwd[0] : 0));
    T.folder = app_alloc_psram_high(sizeof cwd, 4, "viewer folder");
    if (T.folder)
        snprintf(T.folder, sizeof cwd, "%s",
                 ((T.drive && (cwd[2] == '/')) ? (cwd + 3) : ""));
    if (mem) {
        T.drive = 0;
        if (T.folder)
            T.folder[0] = 0;
    } // メモリの中身: 見出しは名前だけ
    if ((!(mem ? fload_open_mem(mem, cap, why) : fload_open(path, cap, why)))) {
        if (T.index) {
            app_free_psram(T.index);
            T.index = NULL;
        }
        if (T.folder) {
            app_free_psram(T.folder);
            T.folder = NULL;
        }
        return false;
    }
    T.lang = ((mem ? SYN_NONE
                   : syn_from_name(name))); // 色分けは拡張子から（F5 で替える）
    T.syn_ls = (~0u);
    T.synst = app_alloc_psram_high(
        T.index_cap, 4,
        "text syntax"); // 無くても読める（行をまたぐ注釈の色が付かないだけ）
    if (T.synst)
        T.synst[0] = 0;
    // 【2026-11-18】SRAM から取らない。516 B でも、貸せる音楽用の区画の中に取られて区画を分断し、
    // 曲の再生（vmem_lend_claim）ができなくなることがあった。行の色分けは PSRAM でも足りる。
    T.syn_c = app_alloc_psram((2u * SYN_LINE_MAX), 4, "text syntax line");
    T.syn_psram = ((T.syn_c != NULL));
    if (T.syn_c)
        T.syn_k = ((T.syn_c + SYN_LINE_MAX));
    T.open = true;
    T.dirty = true;
    vlog((dump ? "dump opened" : "text opened"));
    return true;
}

bool ftext_active(void) {
    return T.open;
}
bool ftext_inputting(void) {
    return ((T.open && T.input));
}

// 閉じる（読み込み中なら止める。止まるまで数フレームかかることがある: ftext_app_time が続きを行う）
void ftext_close(void) {
    if ((!T.open))
        return;
    ime_cancel();
    T.closing = true;
}

// テキストと 16 進を切り替える。いま見ている先頭の行のファイル位置を、切り替えた先でも先頭に（2026-10-17）
static void set_dump(bool d) {
    if (T.dis) {
        const uint32_t off = T.top;
        T.dis = false;
        T.dump = d;
        T.searching = false;
        T.scroll_redraw = false;
        T.dis_back_n = 0;
        T.top = row_of(off);
        if ((T.top > max_top()))
            T.top = max_top();
        T.dirty = true;
        vlog((d ? "to hex dump" : "to text"));
        return;
    }
    if ((d == T.dump))
        return;
    const uint32_t off = row_off(T.top); // いまの見え方での先頭のファイル位置
    T.dump = d;
    T.searching = false;
    T.top = row_of(off);
    if ((T.top > max_top()))
        T.top = max_top();
    T.dirty = true;
    vlog((d ? "to hex dump" : "to text"));
}

// 逆アセンブラに入る/出る。入るときは拡張子と先頭の数バイトから CPU を決め、
// .sgx の頭や CP/M-65 の .COM の頭は飛ばして入口から見せる
static void set_disasm(bool d) {
    if ((d == T.dis))
        return;
    if ((!d)) {
        set_dump(true);
        return;
    }
    const uint8_t *data = fload_data();
    const uint32_t loaded = fload_loaded();
    uint32_t off = row_off(T.top);
    fdis_cpu_t cpu = fdis_cpu_detect(T.name, data, loaded);
    const uint32_t entry = fdis_entry_off(cpu, data, loaded);
    T.dis = true;
    T.dump = false;
    T.dcpu = (uint8_t)cpu;
    T.dis_base = fdis_addr_base(cpu, T.name);
    T.dis_entry = entry;
    T.dis_anchor = entry;
    T.dis_back_n = 0;
    if ((loaded == 0u))
        off = 0u;
    else {
        if ((off < entry))
            off = entry;
        if ((off >= loaded))
            off = ((loaded - 1u));
        if ((cpu == FDIS_M33))
            off &= ~1u;
    }
    T.top = off;
    T.searching = false;
    T.scroll_redraw = false;
    T.msg[0] = 0;
    T.dirty = true;
    vlog("to disasm");
}

static void dis_cycle_cpu(void) {
    const uint8_t *data = fload_data();
    const uint32_t loaded = fload_loaded();
    const fdis_cpu_t cpu = fdis_cpu_next((fdis_cpu_t)T.dcpu);
    T.dcpu = (uint8_t)cpu;
    T.dis_base = fdis_addr_base(cpu, T.name);
    T.dis_entry = fdis_entry_off(cpu, data, loaded);
    T.dis_anchor = T.dis_entry;
    T.dis_back_n = 0;
    if ((loaded > 0u)) {
        if ((T.top < T.dis_entry))
            T.top = T.dis_entry;
        if ((T.top >= loaded))
            T.top = ((loaded - 1u));
        if ((cpu == FDIS_M33))
            T.top &= ~1u;
    }
    snprintf(T.msg, sizeof T.msg, "CPU: %s", fdis_cpu_label(cpu));
    T.dirty = true;
    T.status_dirty = true;
}

// 逆アセンブラのスクロール（命令の数で動かす）。T.top は先頭の命令のファイル位置
static void dis_scroll(int32_t delta) {
    const uint8_t *data = fload_data();
    const uint32_t loaded = fload_loaded();
    if ((!loaded))
        return;
    if ((delta > 0)) {
        uint32_t cur = T.top;
        for (int32_t i = 0; (i < delta); i++) {
            if ((cur >= loaded))
                break;
            fdis_insn_t in;
            fdis_decode((fdis_cpu_t)T.dcpu, (data + cur), (loaded - cur),
                        (T.dis_base + cur), (&in));
            uint32_t next = ((cur + (in.len ? in.len : 1u)));
            if ((next >= loaded))
                break;
            cur = next;
        }
        if ((cur != T.top)) {
            T.top = cur;
            T.dis_back_n = 0;
            T.dirty = true;
        }
    } else {
        for (int32_t i = 0; (i < (-delta)); i++) {
            if (T.dis_back_n) {
                T.top = T.dis_back[--T.dis_back_n];
                continue;
            }
            uint32_t n = fdis_prev_list((fdis_cpu_t)T.dcpu, data, loaded,
                                        T.dis_anchor, T.top, T.dis_back,
                                        (uint32_t)(sizeof T.dis_back /
                                                   sizeof T.dis_back[0]));
            if ((n == 0u) && (T.dis_anchor != T.dis_entry)) {
                T.dis_anchor = T.dis_entry;
                n = fdis_prev_list(
                    (fdis_cpu_t)T.dcpu, data, loaded, T.dis_anchor, T.top,
                    T.dis_back,
                    (uint32_t)(sizeof T.dis_back / sizeof T.dis_back[0]));
            }
            if (n == 0u)
                break;
            T.dis_back_n = (uint8_t)n;
            T.top = T.dis_back[--T.dis_back_n];
        }
        T.dirty = true;
    }
}

static void dis_home(void) {
    T.top = T.dis_entry;
    if (T.top >= fload_loaded())
        T.top = (fload_loaded() ? (fload_loaded() - 1u) : 0u);
    T.dis_anchor = T.dis_entry;
    T.dis_back_n = 0;
    T.dirty = true;
}

static void dis_end(void) {
    const uint8_t *data = fload_data();
    const uint32_t loaded = fload_loaded();
    if ((!loaded))
        return;
    uint32_t start;
    if (T.dcpu == FDIS_M33) {
        start = ((loaded > 2048u) ? (loaded - 2048u) : 0u);
        start &= ~1u;
        T.dis_anchor = T.dis_entry;
    } else {
        start = T.dis_entry;
        if (start >= loaded)
            start = 0;
        // 大きすぎるファイルでは末尾の 2KB だけを追う（その先頭より前へは戻れないが、重い走査を避ける）
        if ((loaded - start) > (256u * 1024u)) {
            start = loaded - 2048u;
            T.dis_anchor = start;
        } else {
            T.dis_anchor = T.dis_entry;
        }
    }
    T.dis_back_n = 0;
    uint32_t ring[VIEW_ROWS];
    unsigned cnt = 0, pos = 0;
    uint32_t off = start;
    while ((off < loaded)) {
        ring[pos] = off;
        pos = ((pos + 1u) % VIEW_ROWS);
        if ((cnt < VIEW_ROWS))
            cnt++;
        fdis_insn_t in;
        fdis_decode((fdis_cpu_t)T.dcpu, (data + off), (loaded - off),
                    (T.dis_base + off), (&in));
        uint32_t next = ((off + (in.len ? in.len : 1u)));
        if ((next <= off))
            break;
        off = next;
    }
    if ((cnt >= VIEW_ROWS))
        T.top = ring[pos];
    else if ((cnt > 0u))
        T.top = ring[0];
    else
        T.top = start;
    T.dirty = true;
}

// 候補の窓の描き直し（2026-11-15、ユーザー指示: 上下で選ぶたびに全体を描き直していた）。窓が閉じる・小さくなる・動くときだけ
// 全体（本文が窓の下から出てくる）、ほかは 29 行目と窓だけ（status_dirty の道が窓も重ねる）
static unsigned pop_x, pop_y, pop_w, pop_h;
static void pop_redraw(void) {
    unsigned x = 0, y = 0, w = 0, h = 0;
    if (imecand_wanted())
        imecand_rect(ime_anchor, CH_ROW_B3, (&x), (&y), (&w), (&h));
    if ((pop_h && (!((((h && (pop_x >= x)) && (pop_y >= y)) &&
                      ((pop_x + pop_w) <= (x + w))) &&
                     ((pop_y + pop_h) <= (y + h))))))
        T.dirty = true;
    else
        T.status_dirty = true;
    pop_x = x;
    pop_y = y;
    pop_w = w;
    pop_h = h;
}

// ---- ビュアーのキー（2026-12-13 に ftext_key を分けた。キーの一覧の台本
// scripts/make_keysheet.py はここから「ビュアーのキーここまで」の間を拾う） ----

// 検索のパターンの後ろへ確定した字をつなぐ（入りきらなければ捨てる）
static void pat_append(const char *c) {
    const size_t n = strlen(c);
    if (((T.pat_len + n) < sizeof T.pat)) {
        memcpy((T.pat + T.pat_len), c, (n + 1u));
        T.pat_len += (unsigned)n;
    }
}

// 検索の欄でも IME のオン・オフ（2026-11-15。名前の欄・エディタと同じ）。
// 切るときは打ちかけの字を確定してパターンへ
static void input_ime_toggle(void) {
    if ((ime_mode() == IME_OFF)) {
        ime_set_mode(IME_HIRA);
    } else {
        char c[128];
        ime_flush(c, sizeof c);
        pat_append(c);
        ime_set_mode(IME_OFF);
    }
    pop_redraw();
    T.status_dirty = true;
}

// ビュアーでも名前の欄と同じ IME（2026-11-03）。IME が受けたら true
static bool input_ime_key(int key) {
    if (imecand_key(key)) { // 候補の窓が先に見る（2026-11-15）
        pop_redraw();
        return true;
    }
    char c[128];
    const bool used = ime_key(key, c, sizeof c);
    if (c[0]) {
        pat_append(c);
        T.status_dirty = true;
    }
    pop_redraw(); // 窓を出す・選び直す・閉じる
    return ((used || c[0])); // 確定した Enter はここで止める（次に押すと探す）
}

// 検索の欄の Enter・ESC・BS・印字できる字
static void input_plain_key(int key) {
    if ((key == KEY_ENTER)) {
        ime_cancel();
        T.input = false;
        if (T.pat_len)
            start_search(T.in_dir);
        else
            T.status_dirty = true;
    } else if ((key == KEY_ESC)) {
        ime_cancel();
        T.input = false;
        T.status_dirty = true;
    } else if ((key == KEY_BS)) {
        while ((T.pat_len &&
                (((uint8_t)T.pat[(T.pat_len - 1u)] & 0xC0u) == 0x80u)))
            T.pat_len--; // UTF-8 の 1 字
        if (T.pat_len)
            T.pat_len--;
        T.pat[T.pat_len] = 0;
        T.status_dirty = true;
    } else if ((((key >= 0x20) && (key < 0x7F)) &&
                ((T.pat_len + 1u) < sizeof T.pat))) {
        T.pat[(T.pat_len++)] = (char)key;
        T.pat[T.pat_len] = 0;
        T.status_dirty = true;
    }
}

// 検索のパターンを打っている間のキー。いつも受ける
static bool input_key(int key) {
    if (((key == KEY_IME) || (key == KEY_F(12)))) {
        input_ime_toggle();
        return true;
    }
    if (((ime_mode() != IME_OFF) && input_ime_key(key)))
        return true;
    input_plain_key(key);
    return true;
}

// 閉じる・ヘルプ・表示の切り替え。受けたら true（このあと状態の行は描かない）
static bool command_key(int key) {
    switch (key) {
    case 'q':
    case 'Q':
    case KEY_ESC: // q と同じ（2026-10-05、ユーザーの指示）。F1 / F2 / F3 の
                  // 初期化はファイラーが
        ftext_close();
        return true;
    case KEY_F1:
        T.help = (!T.help);
        T.dirty = true;
        return true;
    case KEY_SHIFT_F(9): // 16 進へ（2026-10-17）
        set_dump(true);
        return true;
    case KEY_F(9): // テキストへ
        set_dump(false);
        return true;
    case KEY_F(8): // 逆アセンブラへ / 16 進へ戻す（2026-12-15）
        if (T.dis)
            set_dump(true);
        else
            set_disasm(true);
        return true;
    case KEY_SHIFT_F(8): // 逆アセンブラの CPU を巡回（M33 -> x86 -> 6502 -> Z80 -> 68000）
        if ((!T.dis))
            set_disasm(true);
        else
            dis_cycle_cpu();
        return true;
    case KEY_F(5): // 色分けの言語を巡回（2026-11-13）
        T.lang = (((T.lang + 1u) % SYN_LANGS));
        T.syn_ls = (~0u);
        snprintf(T.msg, sizeof T.msg, L("色分け: %s"), syn_label(T.lang));
        T.dirty = true;
        return true;
    default:
        return false;
    }
}

// スクロールのキー（less と同じ）。表で引く
enum { SC_LINE, SC_LINE_UP, SC_PAGE, SC_PAGE_UP, SC_HALF, SC_HALF_UP,
       SC_TOP, SC_END };
static const struct {
    int16_t key;
    uint8_t op;
} SCROLL_KEYS[] = {
    {'j', SC_LINE},      {'e', SC_LINE},       {KEY_DOWN, SC_LINE},
    {KEY_ENTER, SC_LINE}, {0x0E, SC_LINE},     {0x05, SC_LINE},
    {'k', SC_LINE_UP},   {'y', SC_LINE_UP},    {KEY_UP, SC_LINE_UP},
    {0x10, SC_LINE_UP},  {0x19, SC_LINE_UP},   {' ', SC_PAGE},
    {'f', SC_PAGE},      {'z', SC_PAGE},       {KEY_PGDN, SC_PAGE},
    {0x06, SC_PAGE},     {0x16, SC_PAGE},      {'b', SC_PAGE_UP},
    {'w', SC_PAGE_UP},   {KEY_PGUP, SC_PAGE_UP}, {0x02, SC_PAGE_UP},
    {'d', SC_HALF},      {0x04, SC_HALF},      {'u', SC_HALF_UP},
    {0x15, SC_HALF_UP},  {'g', SC_TOP},        {'<', SC_TOP},
    {KEY_HOME, SC_TOP},  {'G', SC_END},        {'>', SC_END},
    {KEY_END, SC_END},
};

// スクロールのキーなら動かして true
static bool scroll_key(int key) {
    const int32_t page = (((int32_t)VIEW_ROWS - 1)), half = ((page / 2));
    const int32_t by[] = {1,    -1,
                          page, (-page),
                          half, (-half),
                          (-(int32_t)T.top), (int32_t)max_top()};
    for (size_t i = 0; (i < (sizeof SCROLL_KEYS / sizeof SCROLL_KEYS[0]));
         (i++)) {
        if ((SCROLL_KEYS[i].key == key)) {
            if (T.dis) {
                switch (SCROLL_KEYS[i].op) {
                case SC_LINE: dis_scroll(1); break;
                case SC_LINE_UP: dis_scroll(-1); break;
                case SC_PAGE: dis_scroll(page); break;
                case SC_PAGE_UP: dis_scroll(-page); break;
                case SC_HALF: dis_scroll(half); break;
                case SC_HALF_UP: dis_scroll(-half); break;
                case SC_TOP: dis_home(); break;
                case SC_END: dis_end(); break;
                }
                return true;
            }
            scroll(by[SCROLL_KEYS[i].op]);
            return true;
        }
    }
    return false;
}

// 検索を始める・続けるキーなら true
static bool search_key(int key) {
    if (((key == '/') || (key == '?'))) {
        // パターンを打つ（走っている検索は止める: パターンを書き換えるので）
        T.searching = false;
        ime_cancel();
        T.input = true;
        T.in_dir = (((key == '/') ? 1 : -1));
        T.pat_len = 0;
        T.pat[0] = 0; // 状態の行は呼び手で
    } else if ((key == 'n')) {
        start_search((T.dir ? T.dir : 1));
    } else if ((key == 'N')) {
        start_search((T.dir ? (-T.dir) : -1));
    } else {
        return false;
    }
    return true;
}

bool ftext_key(int key) {
    if (((!T.open) || T.closing))
        return false;
    if (T.input) // 検索のパターンを打っている
        return input_key(key);
    T.msg[0] = 0;
    if (command_key(key))
        return true;
    if (((!scroll_key(key)) && (!search_key(key))))
        return false;
    T.status_dirty = true;
    if ((!T.input))
        vlog("key");
    return true;
}
// ---- ビュアーのキーここまで ----

// アプリ時間に毎フレーム。閉じ終えたら false を返す（ファイラーに戻る）
bool ftext_app_time(void) {
    if ((!T.open))
        return false;
    if (T.closing) {
        if ((!fload_close()))
            return true; // 読み込みが止まるのを待つ
        if (T.index) {
            app_free_psram(T.index);
            T.index = NULL;
        }
        T.rows = 0;
        if (T.folder) {
            app_free_psram(T.folder);
            T.folder = NULL;
        }
        if (T.synst) {
            app_free_psram(T.synst);
            T.synst = NULL;
        }
        if (T.syn_c) {
            if (T.syn_psram)
                app_free_psram(T.syn_c);
            else
                app_free(T.syn_c);
            T.syn_c = ((T.syn_k = NULL));
        }
        if (compose) {
            text_compose_drop(compose);
            if (compose_psram)
                app_free_psram(compose);
            else
                app_free(compose);
            compose = NULL;
            compose_psram = false;
        }
        T.open = false;
        vlog("closed");
        return false;
    }
    if (fload_active()) {
        const uint32_t before = total_rows();
        const uint32_t before_loaded = fload_loaded();
        fload_app_time(index_chunk, NULL);
        T.syn_ls = (~0u); // 読み足した: 終わりの論理行が伸びたかもしれない
        if ((T.dis ? (fload_loaded() != before_loaded)
                   : (((total_rows() != before) &&
                       (before < (T.top + VIEW_ROWS))))))
            T.dirty = true; // 見えている所に行が増えた
        const uint32_t size = fload_size(),
                       pct = ((
                           size ? (uint32_t)(((uint64_t)fload_loaded() * 100u) /
                                             size)
                                : 0u));
        if ((((pct / 5u) != (T.last_pct / 5u)) || (!fload_active()))) {
            T.last_pct = pct;
            T.status_dirty = true;
        }
        if (fload_failed())
            snprintf(T.msg, sizeof T.msg, "read error");
        if ((!fload_active()))
            vlog("loaded");
    }
    if (T.searching)
        search_step();
    {
        const unsigned m = chrome_mods();
        if ((m != T.mods)) {
            T.mods = m;
            T.fkey_dirty = true;
        }
    } // ファンクションキーの表示を切り替える（Ctrl・Alt も 2026-10-18）
    // 【2026-11-05】修飾キーの表示は 27〜28 行目だけを描き直す（全体は DRAW_US 待ちで 1 秒近く止まることがあった）
    if (((T.fkey_dirty && (!T.dirty)) && (video_app_us_left() >= 300u))) {
        T.fkey_dirty = false;
        chrome_fkeys((T.dis ? fkey_label_dis : fkey_label), T.mods);
    }
    // 【2026-11-06】スクロールは本文を数行ずつ描く。全体描画の 1ms 待ちを避け、キーに追従させる。
    // 読み込み中・ヘルプ表示中は全体を描き直す（本文の下の状態を正しく戻すため）。
    if ((T.scroll_redraw && (!T.dirty))) {
        if ((T.help || fload_active())) {
            T.scroll_redraw = false;
            T.dirty = true;
        } else {
            if ((!T.scroll_row)) {
                draw_header();
                draw_status();
                T.status_dirty = false;
            }
            unsigned done = 0;
            while ((((T.scroll_row < VIEW_ROWS) && (done < 4u)) &&
                    (video_app_us_left() >= 300u))) {
                const unsigned y = (T.scroll_row++);
                // 前の行の残りを消してから描く（全体描画の text_clear の代わり。2026-11-06）
                text_clear_row((VIEW_TOP + y), C_BODY);
                if (((T.top + y) < total_rows())) {
                    if (T.dump)
                        draw_dump_row((VIEW_TOP + y), (T.top + y));
                    else
                        draw_text_row((VIEW_TOP + y), (T.top + y));
                }
                done++;
            }
            if ((T.scroll_row >= VIEW_ROWS))
                T.scroll_redraw = false;
            if (done)
                return true;
        }
    }
    if (T.dirty) {
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        if ((!dirty_since_ms))
            dirty_since_ms = ((now ? now : 1u));
        // 【2026-11-05】アプリ時間の残りが DRAW_US に届かないまま 1 秒たったら、届かなくても描く
        // （ファイラーの全体描画と同じ。LAN がアプリ時間を食う構成で、ライセンス表示が真っ暗のまま
        // 固まって見えた）。届かない間は次のフレームへ。
        if (((video_app_us_left() < DRAW_US) &&
             ((uint32_t)(now - dirty_since_ms) < 1000u)))
            return true;
        dirty_since_ms = 0;
        T.dirty = false;
        T.status_dirty = false;
        T.fkey_dirty = false;
        draw();
    } else if ((T.status_dirty && (video_app_us_left() >= 300u))) {
        T.status_dirty = false;
        draw_header(); // 位置も変わる
        draw_status();
        if (T.input) {
            unsigned px, py, pw, ph;
            imecand_draw(ime_anchor, CH_ROW_B3, (&px), (&py), (&pw), (&ph));
        } // 候補の窓も重ねる
    }
    return true;
}
