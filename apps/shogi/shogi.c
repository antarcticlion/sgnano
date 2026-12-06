// 将棋 - コンピュータ対戦（SGX、2026-11-12）
// samples/python/testapp/shogi.py（MicroPython 版）の移植。テキスト面 80x30。
// ルール: 持ち駒・成り・王手・詰み・千日手。先手/後手を選べる。AI は反復深化 + 静止探索。
#include "sgx_api.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

static void sayf(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    sgx->term_write(b, (unsigned)strlen(b));
}

#define BLACK 1
#define WHITE (-1)

enum { PAWN = 1, LANCE, KNIGHT, SILVER, GOLD, BISHOP, ROOK, KING };

static const int8_t PROMOTE[9] = {0, 9, 10, 11, 12, 0, 14, 15, 0};
static const char *const DISPLAY_CHARS[9] = {"",   "歩", "香", "桂", "銀",
                                             "金", "角", "飛", "玉"};
static const char *const PROMOTED_CHARS[9] = {"", "と", "杏", "圭", "全",
                                              "", "馬", "龍", ""};
static const char PIECE_CHARS[9] = {' ', 'P', 'L', 'N', 'S',
                                    'G', 'B', 'R', 'K'};
static const int VALUES[16] = {0, 100, 300, 350, 450, 550, 800,  1000,
                               0, 550, 550, 550, 550, 550, 1000, 1200};
static const int HAND_VALUES[8] = {0, 110, 320, 380, 480, 580, 850, 1050};

#define PROMOTE_FLAG 100000
#define DROP_FLAG 200000
#define MATE_SCORE 1000000
#define INFINITY 2000000
#define DEFAULT_TIME_MS 2500
#define DEFAULT_MAX_DEPTH 4
#define MAX_MOVES 600
#define MAX_PLY 16

#define KEY_ENTER 13
#define KEY_TAB 9
#define KEY_SPACE 32
#define KEY_UP 0x90
#define KEY_DOWN 0x91
#define KEY_LEFT 0x92
#define KEY_RIGHT 0x93
#define KEY_PGUP 0x94
#define KEY_PGDN 0x95

#define BOARD_X 23
#define BOARD_Y 3

#define T_BLACK 0
#define T_BLUE 1
#define T_RED 2
#define T_MAGENTA 3
#define T_GREEN 4
#define T_CYAN 5
#define T_YELLOW 6
#define T_WHITE 7
#define T_GRAY 8
#define T_BBLUE 9
#define T_BRED 10
#define T_BMAGENTA 11
#define T_BGREEN 12
#define T_BCYAN 13
#define T_BYELLOW 14
#define T_BWHITE 15

#define CELL_FLAGS                                                             \
    (SGX_T_DW | SGX_T_DH | SGX_T_LEFT_LINE | SGX_T_RIGHT_LINE | SGX_T_OVER |   \
     SGX_T_UNDER)
#define ATTR(fg, bg, fl)                                                       \
    ((uint32_t)((fg) & 15) | ((uint32_t)((bg) & 15) << 4) | (uint32_t)(fl))

typedef struct {
    int8_t board[81];
    int8_t hb[8], hw[8];
    int turn, move_number;
    int king_b, king_w;
} Pos;

typedef struct {
    int32_t mv;
    int8_t captured;
} Undo;

static int absi(int v) {
    return (((v < 0) ? (-v) : v));
}
static int base_type(int code) {
    return (((code > 8) ? (code - 8) : code));
}
static int8_t *hand_of(Pos *p, int side) {
    return (((side == BLACK) ? p->hb : p->hw));
}
static int king_square(Pos *p, int side) {
    return (((side == BLACK) ? p->king_b : p->king_w));
}

static void pos_setup(Pos *p) {
    static const int8_t back[9] = {LANCE, KNIGHT, SILVER, GOLD, KING,
                                   GOLD,  SILVER, KNIGHT, LANCE};
    memset(p, 0, sizeof *p);
    for (int c = 0; (c < 9); (c++)) {
        p->board[c] = (int8_t)(-back[c]);
        p->board[(72 + c)] = back[c];
    }
    p->board[10] = -ROOK;
    p->board[16] = -BISHOP;
    p->board[64] = BISHOP;
    p->board[70] = ROOK;
    for (int c = 0; (c < 9); (c++)) {
        p->board[(18 + c)] = -PAWN;
        p->board[(54 + c)] = PAWN;
    }
    p->king_b = 76;
    p->king_w = 4;
    p->turn = BLACK;
    p->move_number = 1;
}

static bool clear_path(const Pos *p, int frm, int to, int dr, int dc) {
    int sr = (((dr > 0) ? 1 : ((dr < 0) ? -1 : 0)));
    int sc = (((dc > 0) ? 1 : ((dc < 0) ? -1 : 0)));
    int r = (((frm / 9) + sr)), c = (((frm % 9) + sc));
    int tr = ((to / 9)), tc = ((to % 9));
    while (((r != tr) || (c != tc))) {
        if ((p->board[((r * 9) + c)] != 0))
            return false;
        r += sr;
        c += sc;
    }
    return true;
}

static bool gold_attack(int dr, int dc, int fwd) {
    return (
        ((((dr == fwd) && (absi(dc) <= 1)) || ((dr == 0) && (absi(dc) == 1))) ||
         ((dr == (-fwd)) && (dc == 0))));
}

static bool attacks(const Pos *p, int frm, int to, int piece) {
    int code = absi(piece), typ = base_type(code);
    int fr = ((frm / 9)), fc = ((frm % 9)), tr = ((to / 9)), tc = ((to % 9));
    int dr = ((tr - fr)), dc = ((tc - fc));
    if (((!dr) && (!dc)))
        return false;
    int fwd = (((piece > 0) ? -1 : 1));
    if ((code == KING))
        return (((absi(dr) <= 1) && (absi(dc) <= 1)));
    if ((code == 14)) {
        if ((absi(dr) == absi(dc)))
            return clear_path(p, frm, to, dr, dc);
        return (((absi(dr) + absi(dc)) == 1));
    }
    if ((code == 15)) {
        if (((!dr) || (!dc)))
            return clear_path(p, frm, to, dr, dc);
        return (((absi(dr) == 1) && (absi(dc) == 1)));
    }
    if ((code > 8))
        return gold_attack(dr, dc, fwd);
    if ((typ == PAWN))
        return (((dr == fwd) && (dc == 0)));
    if ((typ == LANCE))
        return ((((dc == 0) && ((dr * fwd) > 0)) &&
                 clear_path(p, frm, to, dr, dc)));
    if ((typ == KNIGHT))
        return (((dr == (2 * fwd)) && (absi(dc) == 1)));
    if ((typ == SILVER))
        return ((((dr == fwd) && (absi(dc) <= 1)) ||
                 ((dr == (-fwd)) && (absi(dc) == 1))));
    if ((typ == GOLD))
        return gold_attack(dr, dc, fwd);
    if ((typ == BISHOP))
        return (((absi(dr) == absi(dc)) && clear_path(p, frm, to, dr, dc)));
    if ((typ == ROOK))
        return ((((!dr) || (!dc)) && clear_path(p, frm, to, dr, dc)));
    return false;
}

static bool attacked(Pos *p, int square, int by_side) {
    for (int frm = 0; (frm < 81); (frm++)) {
        int q = p->board[frm];
        if ((!q))
            continue;
        if ((((q > 0) ? BLACK : WHITE) != by_side))
            continue;
        if (attacks(p, frm, square, q))
            return true;
    }
    return false;
}

static bool in_check(Pos *p, int side) {
    int k = king_square(p, side);
    return attacked(p, k, (-side));
}

static bool must_promote(int typ, int side, int row) {
    if (((typ == PAWN) || (typ == LANCE)))
        return ((row == ((side == BLACK) ? 0 : 8)));
    if ((typ == KNIGHT))
        return (((side == BLACK) ? (row <= 1) : (row >= 7)));
    return false;
}

static void add_move(Pos *p, int32_t *moves, int *n, int max, int frm, int to,
                     int side, int code) {
    if (((*n) >= max))
        return;
    int base = (((frm * 81) + to));
    int typ = base_type(code);
    if (((code <= 8) && (PROMOTE[typ] != 0))) {
        int fr = ((frm / 9)), tr = ((to / 9));
        bool zone = (((side == BLACK) ? ((fr <= 2) || (tr <= 2))
                                      : ((fr >= 6) || (tr >= 6))));
        if (zone) {
            if (must_promote(typ, side, tr))
                moves[((*n)++)] = ((base + PROMOTE_FLAG));
            else {
                moves[((*n)++)] = base;
                if (((*n) < max))
                    moves[((*n)++)] = ((base + PROMOTE_FLAG));
            }
            return;
        }
    }
    moves[((*n)++)] = base;
}

static void add_step(Pos *p, int32_t *moves, int *n, int max, int frm, int nr,
                     int nc, int side, int code) {
    if (((((nr < 0) || (nr > 8)) || (nc < 0)) || (nc > 8)))
        return;
    int to = (((nr * 9) + nc)), q = p->board[to];
    if (((q != 0) && (((q > 0) ? BLACK : WHITE) == side)))
        return;
    add_move(p, moves, n, max, frm, to, side, code);
}

static void add_slide(Pos *p, int32_t *moves, int *n, int max, int frm, int dr,
                      int dc, int side, int code) {
    int r = (((frm / 9) + dr)), c = (((frm % 9) + dc));
    while (((((r >= 0) && (r <= 8)) && (c >= 0)) && (c <= 8))) {
        int to = (((r * 9) + c)), q = p->board[to];
        if ((q == 0))
            add_move(p, moves, n, max, frm, to, side, code);
        else {
            if ((((q > 0) ? BLACK : WHITE) != side))
                add_move(p, moves, n, max, frm, to, side, code);
            break;
        }
        r += dr;
        c += dc;
    }
}

static int pseudo_moves(Pos *p, int side, bool include_drops, int32_t *moves,
                        int max) {
    int n = 0;
    for (int frm = 0; (frm < 81); (frm++)) {
        int q = p->board[frm];
        if (((!q) || (((q > 0) ? BLACK : WHITE) != side)))
            continue;
        int code = absi(q), typ = base_type(code);
        int r = ((frm / 9)), c = ((frm % 9));
        if ((code == KING)) {
            static const int d[8][2] = {{-1, -1}, {-1, 0}, {-1, 1}, {0, -1},
                                        {0, 1},   {1, -1}, {1, 0},  {1, 1}};
            for (int i = 0; (i < 8); (i++))
                add_step(p, moves, (&n), max, frm, (r + d[i][0]), (c + d[i][1]),
                         side, code);
        } else if ((code == 14)) {
            static const int bd[4][2] = {{-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
            static const int rd[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
            for (int i = 0; (i < 4); (i++))
                add_slide(p, moves, (&n), max, frm, bd[i][0], bd[i][1], side,
                          code);
            for (int i = 0; (i < 4); (i++))
                add_step(p, moves, (&n), max, frm, (r + rd[i][0]),
                         (c + rd[i][1]), side, code);
        } else if ((code == 15)) {
            static const int rd[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
            static const int bd[4][2] = {{-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
            for (int i = 0; (i < 4); (i++))
                add_slide(p, moves, (&n), max, frm, rd[i][0], rd[i][1], side,
                          code);
            for (int i = 0; (i < 4); (i++))
                add_step(p, moves, (&n), max, frm, (r + bd[i][0]),
                         (c + bd[i][1]), side, code);
        } else if (((code > 8) || (typ == GOLD))) {
            static const int gd[6][2] = {{-1, -1}, {-1, 0}, {-1, 1},
                                         {0, -1},  {0, 1},  {1, 0}};
            for (int i = 0; (i < 6); (i++))
                add_step(p, moves, (&n), max, frm, (r + (gd[i][0] * side)),
                         (c + gd[i][1]), side, code);
        } else if ((typ == SILVER)) {
            static const int sd[5][2] = {
                {-1, -1}, {-1, 0}, {-1, 1}, {1, -1}, {1, 1}};
            for (int i = 0; (i < 5); (i++))
                add_step(p, moves, (&n), max, frm, (r + (sd[i][0] * side)),
                         (c + sd[i][1]), side, code);
        } else if ((typ == KNIGHT)) {
            static const int nd[2][2] = {{-2, -1}, {-2, 1}};
            for (int i = 0; (i < 2); (i++))
                add_step(p, moves, (&n), max, frm, (r + (nd[i][0] * side)),
                         (c + nd[i][1]), side, code);
        } else if ((typ == PAWN)) {
            add_step(p, moves, (&n), max, frm, (r - side), c, side, code);
        } else if ((typ == LANCE)) {
            add_slide(p, moves, (&n), max, frm, (-side), 0, side, code);
        } else if ((typ == BISHOP)) {
            static const int bd[4][2] = {{-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
            for (int i = 0; (i < 4); (i++))
                add_slide(p, moves, (&n), max, frm, bd[i][0], bd[i][1], side,
                          code);
        } else if ((typ == ROOK)) {
            static const int rd[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
            for (int i = 0; (i < 4); (i++))
                add_slide(p, moves, (&n), max, frm, rd[i][0], rd[i][1], side,
                          code);
        }
    }
    if (include_drops) {
        const int8_t *h = hand_of(p, side);
        bool nifu[9] = {false};
        if ((h[PAWN] > 0))
            for (int c = 0; (c < 9); (c++))
                for (int r = 0; (r < 9); (r++))
                    if ((p->board[((r * 9) + c)] == (side * PAWN)))
                        nifu[c] = true;
        for (int typ = 1; (typ <= 7); (typ++)) {
            if ((h[typ] <= 0))
                continue;
            for (int to = 0; (to < 81); (to++)) {
                if ((p->board[to] != 0))
                    continue;
                int r = ((to / 9));
                if ((typ == PAWN)) {
                    const int c = ((to % 9));
                    if (((r == ((side == BLACK) ? 0 : 8)) || nifu[c]))
                        continue;
                } else if ((typ == LANCE)) {
                    if ((r == ((side == BLACK) ? 0 : 8)))
                        continue;
                } else if ((typ == KNIGHT)) {
                    if (((side == BLACK) ? (r <= 1) : (r >= 7)))
                        continue;
                }
                if ((n < max))
                    moves[(n++)] = (((DROP_FLAG + (typ * 100)) + to));
            }
        }
    }
    return n;
}

static Undo do_move(Pos *p, int32_t mv) {
    Undo u = {mv, 0};
    int side = p->turn;
    int8_t *h = hand_of(p, side);
    if ((mv >= DROP_FLAG)) {
        int rest = ((mv - DROP_FLAG)), typ = ((rest / 100)),
            to = ((rest % 100));
        p->board[to] = (int8_t)(side * typ);
        h[typ]--;
    } else {
        bool promote = ((mv >= PROMOTE_FLAG));
        int base = ((promote ? (mv - PROMOTE_FLAG) : mv));
        int frm = ((base / 81)), to = ((base % 81));
        // frm/to come from moves generated by pseudo_moves (base < 81 * 81).
        // cppcheck-suppress arrayIndexOutOfBoundsCond
        int q = p->board[frm], code = absi(q);
        u.captured = p->board[to];
        if (u.captured) {
            int ctype = absi(u.captured);
            if ((ctype != KING))
                h[base_type(ctype)]++;
        }
        if (promote)
            p->board[to] = (int8_t)(PROMOTE[code] * side);
        else
            p->board[to] = (int8_t)q;
        p->board[frm] = 0;
        if ((code == KING)) {
            if ((side == BLACK))
                p->king_b = to;
            else
                p->king_w = to;
        }
    }
    p->turn = (-side);
    return u;
}

static void undo_move(Pos *p, Undo u) {
    int32_t mv = u.mv;
    p->turn = (-p->turn);
    int side = p->turn;
    int8_t *h = hand_of(p, side);
    if ((mv >= DROP_FLAG)) {
        int rest = ((mv - DROP_FLAG)), typ = ((rest / 100)),
            to = ((rest % 100));
        p->board[to] = 0;
        h[typ]++;
    } else {
        bool promote = ((mv >= PROMOTE_FLAG));
        int base = ((promote ? (mv - PROMOTE_FLAG) : mv));
        int frm = ((base / 81)), to = ((base % 81));
        int q = p->board[to], code = absi(q);
        int orig = ((promote ? (code - 8) : code));
        // frm/to come from moves generated by pseudo_moves (base < 81 * 81).
        // cppcheck-suppress arrayIndexOutOfBoundsCond
        p->board[frm] = (int8_t)(orig * side);
        p->board[to] = u.captured;
        if (u.captured) {
            int ctype = absi(u.captured);
            if ((ctype != KING))
                h[base_type(ctype)]--;
        }
        if ((orig == KING)) {
            if ((side == BLACK))
                p->king_b = frm;
            else
                p->king_w = frm;
        }
    }
}

static int legal_moves(Pos *p, int side, bool check_drop_mate, int32_t *out,
                       int max) {
    int32_t pseudo[MAX_MOVES];
    int32_t replies[MAX_MOVES];
    int old_turn = p->turn;
    p->turn = side;
    int np = pseudo_moves(p, side, true, pseudo, MAX_MOVES);
    int n = 0;
    for (int i = 0; (i < np); (i++)) {
        int32_t mv = pseudo[i];
        Undo u = do_move(p, mv);
        bool legal = (!in_check(p, side));
        if (((legal && check_drop_mate) && (mv >= DROP_FLAG))) {
            int rest = ((mv - DROP_FLAG));
            if ((((rest / 100) == PAWN) && in_check(p, p->turn))) {
                int nr = legal_moves(p, p->turn, false, replies, MAX_MOVES);
                if ((nr == 0))
                    legal = false;
            }
        }
        undo_move(p, u);
        if ((legal && (n < max)))
            out[(n++)] = mv;
    }
    p->turn = old_turn;
    return n;
}

/* ------------------------------------------------------------------ AI */

typedef struct {
    int limit_ms, max_depth;
    int nodes, depth, score;
    uint32_t deadline;
    int32_t history[81 * 81];
    int32_t killer1[128], killer2[128];
} Engine;

static Engine eng;
static int32_t node_moves[MAX_PLY][MAX_MOVES];
static int32_t order_keys[MAX_MOVES];
static bool search_timeout;

static bool time_up(const Engine *e) {
    return (((sgx->ms() >= e->deadline) || sgx->stop_requested()));
}

static int evaluate(Pos *p) {
    int score = 0;
    for (int i = 0; (i < 81); (i++)) {
        int q = p->board[i];
        if ((!q))
            continue;
        int side = (((q > 0) ? BLACK : WHITE));
        int code = absi(q), v = VALUES[code];
        int r = ((i / 9));
        if ((code == PAWN))
            v += ((((side == BLACK) ? (6 - r) : (r - 2)) * 6));
        else if ((code == LANCE))
            v += ((((side == BLACK) ? (6 - r) : (r - 2)) * 3));
        else if ((code == KNIGHT))
            v += ((((side == BLACK) ? (6 - r) : (r - 2)) * 4));
        else if ((code == SILVER))
            v += ((((side == BLACK) ? (6 - r) : (r - 2)) * 3));
        else if (((code == BISHOP) || (code == ROOK))) {
            const int c = ((i % 9));
            v += (((4 - (absi((r - 4)) + absi((c - 4)))) * 2));
        } else if ((code == KING)) {
            bool home = (((side == BLACK) ? (r >= 7) : (r <= 1)));
            if (home)
                v += 30;
        }
        score += ((v * side));
    }
    for (int t = 1; (t <= 7); (t++)) {
        score += ((p->hb[t] * HAND_VALUES[t]));
        score -= ((p->hw[t] * HAND_VALUES[t]));
    }
    return (((p->turn == BLACK) ? score : (-score)));
}

static int move_key(Engine *e, Pos *p, int32_t mv, int32_t first, int ply) {
    int k1 = (((ply < 128) ? e->killer1[ply] : 0));
    int k2 = (((ply < 128) ? e->killer2[ply] : 0));
    if ((mv == first))
        return 100000000;
    if ((mv >= DROP_FLAG))
        return 0;
    int base = (((mv >= PROMOTE_FLAG) ? (mv - PROMOTE_FLAG) : mv));
    int frm = ((base / 81)), to = ((base % 81));
    int victim = p->board[to];
    if ((victim != 0)) {
        int attacker = absi(p->board[frm]);
        return (((100000 + (VALUES[absi(victim)] * 10)) - VALUES[attacker]));
    }
    if ((mv >= PROMOTE_FLAG))
        return 50000;
    if ((mv == k1))
        return 40000;
    if ((mv == k2))
        return 39000;
    return e->history[((frm * 81) + to)];
}

static void order_moves(Engine *e, Pos *p, int32_t *moves, int n, int32_t first,
                        int ply) {
    for (int i = 0; (i < n); (i++))
        order_keys[i] = move_key(e, p, moves[i], first, ply);
    for (int i = 1; (i < n); (i++)) {
        int32_t mv = moves[i];
        int32_t key = order_keys[i];
        int j = ((i - 1));
        while (((j >= 0) && (order_keys[j] < key))) {
            moves[(j + 1)] = moves[j];
            order_keys[(j + 1)] = order_keys[j];
            j--;
        }
        moves[(j + 1)] = mv;
        order_keys[(j + 1)] = key;
    }
}

static int capture_moves(Pos *p, int32_t *dst, int max) {
    int n = pseudo_moves(p, p->turn, false, dst, max);
    int m = 0;
    for (int i = 0; (i < n); (i++)) {
        int32_t mv = dst[i];
        int base = (((mv >= PROMOTE_FLAG) ? (mv - PROMOTE_FLAG) : mv));
        int to = ((base % 81));
        if (((p->board[to] != 0) || (mv >= PROMOTE_FLAG)))
            dst[(m++)] = mv;
    }
    return m;
}

static int quiesce(Engine *e, Pos *p, int alpha, int beta, int ply,
                   int qdepth) {
    e->nodes++;
    if ((((e->nodes & 7) == 0) && time_up(e))) {
        search_timeout = true;
        return 0;
    }
    bool check = in_check(p, p->turn);
    if ((!check)) {
        int stand = evaluate(p);
        if ((stand >= beta))
            return stand;
        if ((stand > alpha))
            alpha = stand;
    }
    if ((qdepth >= 4))
        return evaluate(p);
    int row = ((((ply + 1) < MAX_PLY) ? (ply + 1) : (MAX_PLY - 1)));
    int32_t *moves = node_moves[row];
    int n = ((check ? pseudo_moves(p, p->turn, true, moves, MAX_MOVES)
                    : capture_moves(p, moves, MAX_MOVES)));
    order_moves(e, p, moves, n, 0, ply);
    int best = ((check ? -INFINITY : alpha));
    int legal_count = 0;
    for (int i = 0; (i < n); (i++)) {
        Undo u = do_move(p, moves[i]);
        int mover = (-p->turn);
        if (in_check(p, mover)) {
            undo_move(p, u);
            continue;
        }
        legal_count++;
        int val = (-quiesce(e, p, (-beta), (-best), (ply + 1), (qdepth + 1)));
        undo_move(p, u);
        if (search_timeout)
            return 0;
        if ((val > best))
            best = val;
        if ((best >= beta))
            return best;
    }
    if ((check && (legal_count == 0)))
        return ((-MATE_SCORE + ply));
    return best;
}

static int negamax(Engine *e, Pos *p, int depth, int alpha, int beta, int ply,
                   bool use_q) {
    e->nodes++;
    if ((((e->nodes & 7) == 0) && time_up(e))) {
        search_timeout = true;
        return 0;
    }
    if ((depth <= 0))
        return ((use_q ? quiesce(e, p, alpha, beta, ply, 0) : evaluate(p)));
    int row = (((ply < MAX_PLY) ? ply : (MAX_PLY - 1)));
    int32_t *moves = node_moves[row];
    int n = pseudo_moves(p, p->turn, true, moves, MAX_MOVES);
    order_moves(e, p, moves, n, 0, ply);
    int best = -INFINITY, legal_count = 0;
    for (int i = 0; (i < n); (i++)) {
        Undo u = do_move(p, moves[i]);
        int mover = (-p->turn);
        if (in_check(p, mover)) {
            undo_move(p, u);
            continue;
        }
        legal_count++;
        int val =
            (-negamax(e, p, (depth - 1), (-beta), (-alpha), (ply + 1), use_q));
        undo_move(p, u);
        if (search_timeout)
            return 0;
        if ((val > best))
            best = val;
        if ((best > alpha))
            alpha = best;
        if ((alpha >= beta)) {
            int32_t mv = moves[i];
            if (((mv < DROP_FLAG) && (ply < 128))) {
                int base = (((mv >= PROMOTE_FLAG) ? (mv - PROMOTE_FLAG) : mv));
                int frm = ((base / 81)), to = ((base % 81));
                // Move values are generated by pseudo_moves (base < 81 * 81).
                // cppcheck-suppress arrayIndexOutOfBoundsCond
                e->history[((frm * 81) + to)] += ((depth * depth));
                if ((e->killer1[ply] != mv)) {
                    e->killer2[ply] = e->killer1[ply];
                    e->killer1[ply] = mv;
                }
            }
            break;
        }
    }
    if ((legal_count == 0))
        return ((-MATE_SCORE + ply));
    return best;
}

static bool root_search(Engine *e, Pos *p, const int32_t *moves, int n,
                        int depth, bool use_q, int *out_score,
                        int32_t *out_best) {
    int alpha = -INFINITY, beta = INFINITY, best_score = -INFINITY;
    int32_t best_move = moves[0];
    for (int i = 0; (i < n); (i++)) {
        if (time_up(e)) {
            search_timeout = true;
            return false;
        }
        int32_t mv = moves[i];
        Undo u = do_move(p, mv);
        int val =
            ((((depth <= 1) && (!use_q)) ? (-evaluate(p))
                                         : (-negamax(e, p, (depth - 1), (-beta),
                                                     (-alpha), 1, use_q))));
        undo_move(p, u);
        if (search_timeout)
            return false;
        if ((val > best_score)) {
            best_score = val;
            best_move = mv;
        }
        if ((best_score > alpha))
            alpha = best_score;
    }
    *out_score = best_score;
    *out_best = best_move;
    return true;
}

static int32_t choose_move(Engine *e, Pos *p) {
    static int32_t root[MAX_MOVES];
    e->deadline = ((sgx->ms() + (uint32_t)e->limit_ms));
    e->nodes = 0;
    e->depth = 0;
    e->score = 0;
    search_timeout = false;
    int n = legal_moves(p, p->turn, true, root, MAX_MOVES);
    if ((!n))
        return -1;
    int32_t best = root[0];
    order_moves(e, p, root, n, best, 0);
    int s;
    if (root_search(e, p, root, n, 1, false, (&s), (&best))) {
        e->score = s;
        e->depth = 1;
    } else
        return best;
    if ((sgx->ms() < e->deadline)) {
        order_moves(e, p, root, n, best, 0);
        if (root_search(e, p, root, n, 1, true, (&s), (&best)))
            e->score = s;
        else
            return best;
    }
    for (int d = 2; (d <= e->max_depth); (d++)) {
        if ((sgx->ms() >= e->deadline))
            break;
        order_moves(e, p, root, n, best, 0);
        if ((!root_search(e, p, root, n, d, true, (&s), (&best))))
            break;
        e->score = s;
        e->depth = d;
        if ((absi(s) > (MATE_SCORE - 1000)))
            break;
    }
    return best;
}

/* ------------------------------------------------------------------ UI */

enum { FOCUS_BOARD = 0, FOCUS_COMMANDS, FOCUS_HAND, FOCUS_PROMOTION };

typedef struct {
    Pos pos;
    Engine engine;
    int human;
    int32_t last_move;
    bool has_last;
    bool screen_ready;
    int side_choice;
    int focus;
    int command_index, hand_index;
    int cursor_dr, cursor_dc;
    int selected_from;
    int selected_drop; // 0 = none
    int32_t promotion_moves[2];
    int promotion_count, promotion_index;
    bool board_active;
    int32_t legal[MAX_MOVES];
    int legal_n;
    char message[256];
    bool has_message;
    int message_color;
    uint64_t hist_keys[512];
    uint8_t hist_counts[512];
    bool hist_used[512];
} Game;

static Game G;
static char spaces[81];

static void put_text(int x, int y, const char *s, int color, uint32_t flags,
                     int bgcolor) {
    sgx->text_puts((unsigned)x, (unsigned)y, s, ATTR(color, bgcolor, flags));
}
static void board_text(int x, int y, const char *s, int color, uint32_t flags) {
    put_text(x, y, s, color, flags, T_BYELLOW);
}
static void clear_row(int y) {
    sgx->text_puts(0, (unsigned)y, spaces, ATTR(T_BLACK, T_BLACK, 0));
}

static void square_name(int idx, char *out, size_t n) {
    snprintf(out, n, "%d%c", (9 - (idx % 9)), (char)('a' + (idx / 9)));
}
static void move_to_usi(int32_t mv, char *out, size_t n) {
    if ((mv >= DROP_FLAG)) {
        int rest = ((mv - DROP_FLAG)), typ = ((rest / 100)),
            to = ((rest % 100));
        char sq[4];
        square_name(to, sq, sizeof sq);
        snprintf(out, n, "%c*%s", PIECE_CHARS[typ], sq);
    } else {
        bool promote = ((mv >= PROMOTE_FLAG));
        int base = ((promote ? (mv - PROMOTE_FLAG) : mv));
        int frm = ((base / 81)), to = ((base % 81));
        char a[4], b[4];
        square_name(frm, a, sizeof a);
        square_name(to, b, sizeof b);
        snprintf(out, n, "%s%s%s", a, b, (promote ? "+" : ""));
    }
}

static int move_base(int32_t mv) {
    return (((mv >= PROMOTE_FLAG) ? (mv - PROMOTE_FLAG) : mv));
}
static int move_from(int32_t mv) {
    return (((mv >= DROP_FLAG) ? -1 : (move_base(mv) / 81)));
}
static int move_to(int32_t mv) {
    return (
        ((mv >= DROP_FLAG) ? ((mv - DROP_FLAG) % 100) : (move_base(mv) % 81)));
}
static int drop_type(int32_t mv) {
    return (((mv >= DROP_FLAG) ? ((mv - DROP_FLAG) / 100) : 0));
}

static int board_index(const Game *g, int dr, int dc) {
    return (
        ((g->human == BLACK) ? (((8 - dc) * 9) + dr) : ((dc * 9) + (8 - dr))));
}
static void display_of(const Game *g, int sq, int *dr, int *dc) {
    if ((g->human == BLACK)) {
        *dr = ((sq % 9));
        *dc = ((8 - (sq / 9)));
    } else {
        *dr = ((8 - (sq % 9)));
        *dc = ((sq / 9));
    }
}
static int board_cell(Game *g, int dr, int dc) {
    return g->pos.board[board_index(g, dr, dc)];
}

static int moves_from(Game *g, int frm, int32_t *out, int max) {
    int n = 0;
    for (int i = 0; ((i < g->legal_n) && (n < max)); (i++)) {
        int32_t mv = g->legal[i];
        if (((mv < DROP_FLAG) && (move_from(mv) == frm)))
            out[(n++)] = mv;
    }
    return n;
}
static int moves_between(Game *g, int frm, int to, int32_t *out, int max) {
    int n = 0;
    for (int i = 0; ((i < g->legal_n) && (n < max)); (i++)) {
        int32_t mv = g->legal[i];
        if ((((mv < DROP_FLAG) && (move_from(mv) == frm)) &&
             (move_to(mv) == to)))
            out[(n++)] = mv;
    }
    return n;
}
static int drop_targets(Game *g, int typ, int32_t *out, int max) {
    int n = 0;
    for (int i = 0; ((i < g->legal_n) && (n < max)); (i++))
        if ((drop_type(g->legal[i]) == typ))
            out[(n++)] = g->legal[i];
    return n;
}
static int hand_types(Game *g, int side, int *types) {
    const int8_t *h = hand_of((&g->pos), side);
    int n = 0;
    for (int t = 1; (t <= 7); (t++))
        if ((h[t] > 0))
            types[(n++)] = t;
    return n;
}

static void clear_keys(void) {
    sgx->key_clear();
}
static int read_key(void) {
    for (;;) {
        if (sgx->stop_requested())
            return -1;
        int k = sgx->key(false);
        if ((k >= 0)) {
            k &= 0xFFFF;
            if ((k == 'q'))
                return -1;
            return k;
        }
        sgx->wait_frames(1);
    }
}

static void set_message(Game *g, const char *s, int color) {
    snprintf(g->message, sizeof g->message, "%s", s);
    g->has_message = true;
    g->message_color = color;
}
static void clear_message(Game *g) {
    g->has_message = false;
}

static int active_source(Game *g) {
    if ((g->selected_from >= 0))
        return g->selected_from;
    if ((g->selected_drop || (!g->board_active)))
        return -1;
    int sq = board_index(g, g->cursor_dr, g->cursor_dc);
    int32_t tmp[8];
    return ((moves_from(g, sq, tmp, 8) ? sq : -1));
}

static void source_squares(const Game *g, bool *source) {
    memset(source, 0, (81 * sizeof(bool)));
    for (int i = 0; (i < g->legal_n); (i++))
        if ((g->legal[i] < DROP_FLAG))
            source[move_from(g->legal[i])] = true;
}
static void target_squares(Game *g, bool *target) {
    memset(target, 0, (81 * sizeof(bool)));
    int32_t tmp[MAX_MOVES];
    if (g->selected_drop) {
        int n = drop_targets(g, g->selected_drop, tmp, MAX_MOVES);
        for (int i = 0; (i < n); (i++))
            target[move_to(tmp[i])] = true;
        return;
    }
    int frm = active_source(g);
    if ((frm < 0))
        return;
    int n = moves_from(g, frm, tmp, MAX_MOVES);
    for (int i = 0; (i < n); (i++))
        target[move_to(tmp[i])] = true;
}

static int grid_color(Game *g) {
    return ((g->board_active ? T_GREEN : T_BLACK));
}
static int last_move_bg(Game *g) {
    return (((g->pos.turn == g->human) ? T_BRED : T_BBLUE));
}

static void draw_header(Game *g) {
    put_text(0, 0, "将棋", T_BYELLOW, SGX_T_BOLD, T_BLACK);
    put_text(6, 0, "コンピュータ対戦", T_BWHITE, 0, T_BLACK);
    char turn[64];
    snprintf(turn, sizeof turn, "%s（%s）の番",
             ((g->pos.turn == BLACK) ? "先手" : "後手"),
             ((g->pos.turn == g->human) ? "あなた" : "AI"));
    put_text(60, 0, turn, T_BWHITE, SGX_T_BOLD, T_BLACK);
    char last[16] = "-";
    if (g->has_last)
        move_to_usi(g->last_move, last, sizeof last);
    char buf[64];
    snprintf(buf, sizeof buf, "直前の手: %s", last);
    put_text(0, 1, buf, T_BWHITE, 0, T_BLACK);
    if (in_check((&g->pos), g->pos.turn))
        put_text(48, 0, "王手！", T_BRED, SGX_T_BOLD, T_BLACK);
}

static void draw_board(Game *g) {
    static const char *const ranks_b[9] = {"i", "h", "g", "f", "e",
                                           "d", "c", "b", "a"};
    static const char *const ranks_w[9] = {"a", "b", "c", "d", "e",
                                           "f", "g", "h", "i"};
    static const char *const files_b[9] = {"9", "8", "7", "6", "5",
                                           "4", "3", "2", "1"};
    static const char *const files_w[9] = {"1", "2", "3", "4", "5",
                                           "6", "7", "8", "9"};
    const char *const *ranks = (((g->human == BLACK) ? ranks_b : ranks_w));
    const char *const *files = (((g->human == BLACK) ? files_b : files_w));
    bool target[81], source[81];
    target_squares(g, target);
    source_squares(g, source);
    int last_to = -1, last_from = -1;
    if (g->has_last) {
        last_to = move_to(g->last_move);
        last_from = move_from(g->last_move);
    }
    for (int dc = 0; (dc < 9); (dc++))
        board_text((BOARD_X + (dc * 4)), (BOARD_Y - 1), ranks[dc], T_BLACK,
                   SGX_T_BOLD);
    for (int dr = 0; (dr < 9); (dr++)) {
        int y = ((BOARD_Y + (dr * 2)));
        char fb[4];
        snprintf(fb, sizeof fb, "%s ", files[dr]);
        board_text((BOARD_X - 3), y, fb, T_BLACK, SGX_T_BOLD);
        board_text(59, y, fb, T_BLACK, SGX_T_BOLD);
        for (int dc = 0; (dc < 9); (dc++)) {
            int p = board_cell(g, dr, dc);
            int x = ((BOARD_X + (dc * 4)));
            int sq = board_index(g, dr, dc);
            int highlight = 0; // 0 none, 1 cursor, 2 target, 3 source, 4 last
            if (g->board_active) {
                if (((dr == g->cursor_dr) && (dc == g->cursor_dc)))
                    highlight = 1;
                else if (target[sq])
                    highlight = 2;
                else if (source[sq])
                    highlight = 3;
            }
            if ((((!highlight) && (last_to >= 0)) &&
                 ((sq == last_to) || ((last_from >= 0) && (sq == last_from)))))
                highlight = 4;
            int cell_bg = T_BYELLOW;
            if ((highlight == 1))
                cell_bg = T_BGREEN;
            else if ((highlight == 2))
                cell_bg = T_BCYAN;
            else if ((highlight == 3))
                cell_bg = T_BWHITE;
            else if ((highlight == 4))
                cell_bg = last_move_bg(g);
            if ((p == 0)) {
                int color = (((highlight == 4) ? T_BLACK : grid_color(g)));
                put_text(x, y, "　", color, CELL_FLAGS, cell_bg);
            } else {
                int code = absi(p), typ = base_type(code);
                const char *glyph;
                if ((code > 8))
                    glyph = PROMOTED_CHARS[typ];
                else if (((typ == KING) && (p < 0)))
                    glyph = "王";
                else
                    glyph = DISPLAY_CHARS[typ];
                bool human_piece = ((((p > 0) ? BLACK : WHITE) == g->human));
                int color =
                    (((highlight == 4) ? T_BLACK
                                       : (human_piece ? T_BLUE : T_RED)));
                uint32_t rot = ((human_piece ? SGX_T_ROT90 : SGX_T_ROT270));
                put_text(x, y, glyph, color, (CELL_FLAGS | rot), cell_bg);
            }
        }
    }
}

static void draw_panels(Game *g) {
    for (int y = 4; (y < 12); (y++)) {
        sgx->text_puts(0, (unsigned)y, "                   ",
                       ATTR(T_BLACK, T_BLACK, 0));
        sgx->text_puts(61, (unsigned)y, "                   ",
                       ATTR(T_BLACK, T_BLACK, 0));
    }
    const char *human_side = (((g->human == BLACK) ? "先手" : "後手"));
    const char *ai_side = (((g->human == BLACK) ? "後手" : "先手"));
    put_text(0, 2, "あなた", T_BBLUE, SGX_T_BOLD, T_BLACK);
    char buf[64];
    snprintf(buf, sizeof buf, "%s 持ち駒", human_side);
    put_text(0, 3, buf, T_BBLUE, 0, T_BLACK);
    const int8_t *hh = hand_of((&g->pos), g->human);
    int types[8], nt = hand_types(g, g->human, types);
    if ((!nt))
        put_text(0, 4, "-", T_BBLUE, 0, T_BLACK);
    else
        for (int i = 0; ((i < nt) && (i < 8)); (i++)) {
            int t = types[i];
            const char *glyph = DISPLAY_CHARS[t];
            snprintf(buf, sizeof buf, "%s x%d", glyph, hh[t]);
            int color = T_BBLUE, flags = 0, bgcolor = T_BLACK;
            if (((g->focus == FOCUS_HAND) && (i == g->hand_index))) {
                color = T_BLACK;
                flags = SGX_T_BOLD;
                bgcolor = T_BGREEN;
            } else if ((g->selected_drop == t)) {
                color = T_BLACK;
                flags = SGX_T_BOLD;
                bgcolor = T_BCYAN;
            }
            if ((bgcolor != T_BLACK))
                sgx->text_puts(0, (unsigned)(4 + i), "                   ",
                               ATTR(T_BLACK, bgcolor, 0));
            put_text(0, (4 + i), buf, color, flags, bgcolor);
        }
    put_text(61, 2, "AI", T_BRED, SGX_T_BOLD, T_BLACK);
    snprintf(buf, sizeof buf, "%s 持ち駒", ai_side);
    put_text(61, 3, buf, T_BRED, 0, T_BLACK);
    const int8_t *h = hand_of((&g->pos), (-g->human));
    bool any = false;
    for (int i = 0, t = 1; (t <= 7); (t++)) {
        if ((h[t] <= 0))
            continue;
        any = true;
        snprintf(buf, sizeof buf, "%s x%d", DISPLAY_CHARS[t], h[t]);
        put_text(61, (4 + i), buf, T_BRED, 0, T_BLACK);
        if (((++i) >= 8))
            break;
    }
    if ((!any))
        put_text(61, 4, "-", T_BRED, 0, T_BLACK);
}

static void draw_promotion_hint(const Game *g) {
    put_text(0, 25, "成りますか？", T_BWHITE, SGX_T_BOLD, T_BLACK);
    const char *labels[2] = {"[成らない]", "[成る]"};
    const int xs[2] = {14, 26};
    for (int i = 0; (i < 2); (i++)) {
        if ((g->promotion_index == i))
            put_text(xs[i], 25, labels[i], T_BLACK, SGX_T_BOLD, T_BBLUE);
        else
            put_text(xs[i], 25, labels[i], T_BGREEN, 0, T_BLACK);
    }
    put_text(0, 26, "←→:選択  Enter:決定  Tab:取消", T_BGREEN, 0, T_BLACK);
}

static void draw_hint(const Game *g) {
    clear_row(25);
    clear_row(26);
    if ((g->focus == FOCUS_PROMOTION)) {
        draw_promotion_hint(g);
        return;
    }
    put_text(0, 25, "メニュー: ", T_BGREEN, 0, T_BLACK);
    const char *labels[3] = {"[ヘルプ]", "[投了]", "[終了]"};
    const int xs[3] = {10, 18, 26};
    for (int i = 0; (i < 3); (i++)) {
        if (((g->focus == FOCUS_COMMANDS) && (g->command_index == i)))
            put_text(xs[i], 25, labels[i], T_BLACK, SGX_T_BOLD, T_BBLUE);
        else {
            int color = (((g->focus == FOCUS_COMMANDS) ? T_BWHITE : T_BGREEN));
            put_text(xs[i], 25, labels[i], color, 0, T_BLACK);
        }
    }
    const char *hint;
    if ((g->focus == FOCUS_COMMANDS))
        hint = "←→:選択  Enter:決定  ↑:盤面へ";
    else if ((g->focus == FOCUS_HAND))
        hint = "↑↓:持ち駒  Enter:決定  →:盤面へ";
    else if (g->selected_drop)
        hint = "↑↓←→:置く場所  Enter:決定  Tab:取消";
    else if ((g->selected_from >= 0))
        hint = "↑↓←→:移動先  Enter:決定  Tab:取消";
    else
        hint = "←:持ち駒  ↓:メニュー  Enter:駒を選択";
    put_text(0, 26, hint, T_BGREEN, 0, T_BLACK);
}

static void draw_message(const Game *g) {
    clear_row(27);
    if ((!g->has_message))
        return;
    int color = g->message_color;
    if ((color == T_BLUE))
        color = T_BBLUE;
    if ((color == T_RED))
        color = T_BRED;
    put_text(0, 27, g->message, color, 0, T_BLACK);
}

static void clear_non_board(Game *g) {
    (void)g;
    clear_row(0);
    sgx->text_puts(0, 1, "                   ", ATTR(T_BLACK, T_BLACK, 0));
    sgx->text_puts(61, 1, "                   ", ATTR(T_BLACK, T_BLACK, 0));
    for (int y = 2; (y < 12); (y++)) {
        sgx->text_puts(0, (unsigned)y, "                   ",
                       ATTR(T_BLACK, T_BLACK, 0));
        sgx->text_puts(61, (unsigned)y, "                   ",
                       ATTR(T_BLACK, T_BLACK, 0));
    }
    for (int y = 21; (y < 28); (y++))
        clear_row(y);
}

static void sync_board_mode(Game *g) {
    g->board_active =
        ((((g->pos.turn == g->human) && (g->legal_n > 0)) &&
          ((g->focus == FOCUS_BOARD) || (g->focus == FOCUS_PROMOTION))));
}

static void show(Game *g) {
    if ((!g->screen_ready)) {
        sgx->text_clear(ATTR(T_BLACK, T_BLACK, 0));
        g->screen_ready = true;
    }
    sync_board_mode(g);
    clear_non_board(g);
    draw_header(g);
    draw_board(g);
    draw_panels(g);
    draw_hint(g);
    draw_message(g);
    sgx->term_locate(0, 26);
}

static void reset_menu(Game *g) {
    g->focus = FOCUS_BOARD;
    g->command_index = 0;
    g->hand_index = 0;
    g->selected_from = -1;
    g->selected_drop = 0;
    g->promotion_count = 0;
    g->promotion_index = 0;
    g->cursor_dr = 4;
    g->cursor_dc = 4;
    for (int i = 0; (i < g->legal_n); (i++)) {
        int32_t mv = g->legal[i];
        if ((mv < DROP_FLAG)) {
            int sq = move_from(mv);
            display_of(g, sq, (&g->cursor_dr), (&g->cursor_dc));
            break;
        }
    }
}

static void draw_side_menu(const Game *g) {
    clear_row(7);
    clear_row(8);
    clear_row(9);
    put_text(0, 7, "モードを選んでください", T_BWHITE, SGX_T_BOLD, T_BLACK);
    if ((g->side_choice == 0)) {
        put_text(0, 8, "[ 先手（b） ]", T_BLACK, SGX_T_BOLD, T_BBLUE);
        put_text(22, 8, "[ 後手（w） ]", T_BWHITE, 0, T_BLACK);
    } else {
        put_text(0, 8, "[ 先手（b） ]", T_BWHITE, 0, T_BLACK);
        put_text(22, 8, "[ 後手（w） ]", T_BLACK, SGX_T_BOLD, T_BBLUE);
    }
    put_text(0, 9, "←→:選択  Enter:決定  b/w でも選べます", T_BGREEN, 0,
             T_BLACK);
}

static bool choose_side(Game *g) {
    g->side_choice = (((g->human == WHITE) ? 1 : 0));
    clear_keys();
    for (;;) {
        draw_side_menu(g);
        int k = read_key();
        if ((k < 0))
            return false;
        if ((k == KEY_LEFT))
            g->side_choice = 0;
        else if ((k == KEY_RIGHT))
            g->side_choice = 1;
        else if (((k == KEY_ENTER) || (k == KEY_SPACE))) {
            g->human = (((g->side_choice == 0) ? BLACK : WHITE));
            return true;
        } else if (((k == 'b') || (k == 'B'))) {
            g->human = BLACK;
            return true;
        } else if (((k == 'w') || (k == 'W'))) {
            g->human = WHITE;
            return true;
        }
    }
}

static void banner(void) {
    clear_keys();
    sgx->text_clear(ATTR(T_BLACK, T_BLACK, 0));
    put_text(0, 0, "将棋 - コンピュータ対戦", T_BWHITE, SGX_T_BOLD, T_BLACK);
    put_text(0, 2, "盤面は横向きです。左があなた、右がAIです。", T_BWHITE, 0,
             T_BLACK);
    put_text(0, 3, "筋は上から下、段は左から右に並びます。", T_BWHITE, 0,
             T_BLACK);
    put_text(0, 4, "盤面では矢印でカーソルを動かし、Enter で駒を選びます。",
             T_BWHITE, 0, T_BLACK);
    put_text(0, 5,
             "もう一度 Enter で移動します。Tab でメニューに切り替わります。",
             T_BWHITE, 0, T_BLACK);
    put_text(0, 6, "先手(b)か後手(w)を選べます。", T_BWHITE, 0, T_BLACK);
}

/* ---- 入力 ---- */

static void enter_commands(Game *g) {
    g->selected_from = -1;
    g->selected_drop = 0;
    g->promotion_count = 0;
    g->promotion_index = 0;
    g->command_index = 0;
    g->focus = FOCUS_COMMANDS;
    clear_message(g);
}
static void enter_hand(Game *g) {
    int types[8], nt = hand_types(g, g->human, types);
    if ((!nt)) {
        set_message(g, "持ち駒はありません。", T_RED);
        return;
    }
    int idx = 0;
    if (g->selected_drop) {
        for (int i = 0; (i < nt); (i++))
            if ((types[i] == g->selected_drop))
                idx = i;
    }
    g->hand_index = idx;
    g->selected_from = -1;
    g->selected_drop = 0;
    g->promotion_count = 0;
    g->promotion_index = 0;
    g->focus = FOCUS_HAND;
    clear_message(g);
}
static void cycle_focus(Game *g) {
    if ((g->focus == FOCUS_PROMOTION)) {
        g->promotion_count = 0;
        g->promotion_index = 0;
        g->focus = FOCUS_BOARD;
        clear_message(g);
    } else if ((g->focus == FOCUS_BOARD))
        enter_commands(g);
    else if ((g->focus == FOCUS_HAND)) {
        g->focus = FOCUS_BOARD;
        clear_message(g);
    } else if ((g->focus == FOCUS_COMMANDS)) {
        g->focus = FOCUS_BOARD;
        clear_message(g);
    }
}

static int32_t board_enter(Game *g) {
    int sq = board_index(g, g->cursor_dr, g->cursor_dc);
    if (g->selected_drop) {
        int32_t mv = (((DROP_FLAG + (g->selected_drop * 100)) + sq));
        bool ok = false;
        for (int i = 0; (i < g->legal_n); (i++))
            if ((g->legal[i] == mv)) {
                ok = true;
                break;
            }
        if (ok) {
            g->selected_drop = 0;
            clear_message(g);
            return mv;
        }
        set_message(g, "そこには置けません。", T_RED);
        return -1;
    }
    if ((g->selected_from < 0)) {
        int32_t tmp[8];
        if ((!moves_from(g, sq, tmp, 8))) {
            set_message(g, "この駒は動かせません。", T_RED);
            return -1;
        }
        g->selected_from = sq;
        set_message(g, "移動先を選んでください。", T_BLUE);
        return -1;
    }
    if ((sq == g->selected_from)) {
        g->selected_from = -1;
        g->promotion_count = 0;
        clear_message(g);
        return -1;
    }
    int32_t moves[2];
    int n = moves_between(g, g->selected_from, sq, moves, 2);
    if ((!n)) {
        int32_t other[8];
        if ((!moves_from(g, sq, other, 8)))
            set_message(g, "そこへは動かせません。", T_RED);
        else {
            g->selected_from = sq;
            set_message(g, "移動先を選んでください。", T_BLUE);
        }
        return -1;
    }
    if ((n == 1)) {
        int32_t mv = moves[0];
        g->selected_from = -1;
        g->promotion_count = 0;
        clear_message(g);
        return mv;
    }
    int32_t unpromoted = -1, promoted = -1;
    for (int i = 0; (i < n); (i++)) {
        if ((moves[i] >= PROMOTE_FLAG))
            promoted = moves[i];
        else
            unpromoted = moves[i];
    }
    g->promotion_count = 0;
    if ((unpromoted >= 0))
        g->promotion_moves[(g->promotion_count++)] = unpromoted;
    if ((promoted >= 0))
        g->promotion_moves[(g->promotion_count++)] = promoted;
    g->promotion_index = 0;
    g->focus = FOCUS_PROMOTION;
    clear_message(g);
    return -1;
}

static int32_t board_key(Game *g, int key) {
    if ((key == KEY_UP)) {
        if ((g->cursor_dr > 0))
            g->cursor_dr--;
        clear_message(g);
    } else if ((key == KEY_DOWN)) {
        if ((g->cursor_dr < 8)) {
            g->cursor_dr++;
            clear_message(g);
        } else
            enter_commands(g);
    } else if ((key == KEY_LEFT)) {
        if ((g->cursor_dc > 0)) {
            g->cursor_dc--;
            clear_message(g);
        } else
            enter_hand(g);
    } else if ((key == KEY_RIGHT)) {
        if ((g->cursor_dc < 8))
            g->cursor_dc++;
        clear_message(g);
    } else if (((key == KEY_ENTER) || (key == KEY_SPACE)))
        return board_enter(g);
    return -1;
}

static void hand_key(Game *g, int key) {
    int types[8], nt = hand_types(g, g->human, types);
    if ((!nt)) {
        g->focus = FOCUS_BOARD;
        return;
    }
    if (((g->hand_index < 0) || (g->hand_index >= nt)))
        g->hand_index = 0;
    if ((key == KEY_UP)) {
        g->hand_index = ((((g->hand_index + nt) - 1) % nt));
        clear_message(g);
    } else if ((key == KEY_DOWN)) {
        g->hand_index = (((g->hand_index + 1) % nt));
        clear_message(g);
    } else if ((key == KEY_RIGHT)) {
        g->focus = FOCUS_BOARD;
        clear_message(g);
    } else if (((key == KEY_ENTER) || (key == KEY_SPACE))) {
        int typ = types[g->hand_index];
        int32_t targets[MAX_MOVES];
        int n = drop_targets(g, typ, targets, MAX_MOVES);
        if ((!n))
            set_message(g, "その持ち駒は置ける場所がありません。", T_RED);
        else {
            g->selected_drop = typ;
            g->selected_from = -1;
            g->promotion_count = 0;
            display_of(g, move_to(targets[0]), (&g->cursor_dr),
                       (&g->cursor_dc));
            g->focus = FOCUS_BOARD;
            set_message(g, "置く場所を選んでください。", T_BLUE);
        }
    }
}

static int32_t promotion_key(Game *g, int key) {
    if ((!g->promotion_count))
        return -1;
    if (((key == KEY_LEFT) || (key == KEY_RIGHT)))
        g->promotion_index = (((g->promotion_index + 1) % g->promotion_count));
    else if (((key == KEY_ENTER) || (key == KEY_SPACE))) {
        int32_t mv = g->promotion_moves[g->promotion_index];
        g->selected_from = -1;
        g->selected_drop = 0;
        g->promotion_count = 0;
        g->promotion_index = 0;
        g->focus = FOCUS_BOARD;
        clear_message(g);
        return mv;
    }
    return -1;
}

static void draw_menu(Game *g) {
    sync_board_mode(g);
    draw_board(g);
    draw_panels(g);
    draw_hint(g);
    draw_message(g);
}

static int32_t human_move(Game *g) {
    for (;;) {
        int key = read_key();
        if ((key < 0))
            return -1;
        if ((key == KEY_TAB))
            cycle_focus(g);
        else if ((g->focus == FOCUS_PROMOTION)) {
            int32_t mv = promotion_key(g, key);
            if ((mv >= 0))
                return mv;
        } else if ((g->focus == FOCUS_COMMANDS)) {
            if ((key == KEY_LEFT))
                g->command_index = (((g->command_index + 2) % 3));
            else if ((key == KEY_RIGHT))
                g->command_index = (((g->command_index + 1) % 3));
            else if ((key == KEY_UP)) {
                g->focus = FOCUS_BOARD;
                clear_message(g);
            } else if (((key == KEY_ENTER) || (key == KEY_SPACE))) {
                if ((g->command_index == 0)) {
                    set_message(
                        g,
                        "矢印:移動  Enter:選択/決定  左端←:持ち駒  下端↓:メニュー  Tab:切替",
                        T_BLUE);
                    g->focus = FOCUS_BOARD;
                } else if ((g->command_index == 1)) {
                    set_message(g, "投了しました。", T_BLUE);
                    show(g);
                    return -1;
                } else {
                    set_message(g, "終了します。", T_BLUE);
                    show(g);
                    return -1;
                }
            }
        } else if ((g->focus == FOCUS_HAND)) {
            hand_key(g, key);
        } else if ((g->focus == FOCUS_BOARD)) {
            int32_t mv = board_key(g, key);
            if ((mv >= 0))
                return mv;
        }
        draw_menu(g);
    }
}

/* ---- 定跡と結果表示 ---- */

static int parse_square(const char *s, int index) {
    if (((!s[index]) || (!s[(index + 1)])))
        return -1;
    int f = (unsigned char)s[index], r = (unsigned char)s[(index + 1)];
    if (((f < '1') || (f > '9')))
        return -1;
    if (((r >= 'A') && (r <= 'Z')))
        r += 32;
    if (((r < 'a') || (r > 'i')))
        return -1;
    return ((((r - 'a') * 9) + ('9' - f)));
}
static int piece_type_from_byte(int b) {
    if (((b >= 'a') && (b <= 'z')))
        b -= 32;
    switch (b) {
    case 'P':
        return PAWN;
    case 'L':
        return LANCE;
    case 'N':
        return KNIGHT;
    case 'S':
        return SILVER;
    case 'G':
        return GOLD;
    case 'B':
        return BISHOP;
    case 'R':
        return ROOK;
    default:
        return 0;
    }
}
static int32_t find_usi_move(Game *g, const char *s) {
    size_t len = strlen(s);
    if ((len < 4))
        return -1;
    if ((s[1] == '*')) {
        if ((len != 4))
            return -1;
        int typ = piece_type_from_byte((unsigned char)s[0]);
        int to = parse_square(s, 2);
        if (((!typ) || (to < 0)))
            return -1;
        int32_t mv = (((DROP_FLAG + (typ * 100)) + to));
        for (int i = 0; (i < g->legal_n); (i++))
            if ((g->legal[i] == mv))
                return mv;
        return -1;
    }
    if (((len != 4) && (!((len == 5) && (s[4] == '+')))))
        return -1;
    int frm = parse_square(s, 0), to = parse_square(s, 2);
    if (((frm < 0) || (to < 0)))
        return -1;
    int base = (((frm * 81) + to));
    int32_t unpromoted = -1, promoted = -1;
    for (int i = 0; (i < g->legal_n); (i++)) {
        int32_t mv = g->legal[i];
        if ((mv >= DROP_FLAG))
            continue;
        if ((mv >= PROMOTE_FLAG)) {
            if (((mv - PROMOTE_FLAG) == base))
                promoted = mv;
        } else if ((mv == base))
            unpromoted = mv;
    }
    if ((len == 5))
        return promoted;
    return (((unpromoted >= 0) ? unpromoted : promoted));
}

static int32_t find_base_move(const int32_t *moves, int n, int base) {
    for (int i = 0; (i < n); (i++)) {
        int32_t mv = moves[i];
        if ((mv >= DROP_FLAG))
            continue;
        if ((((mv >= PROMOTE_FLAG) ? (mv - PROMOTE_FLAG) : mv) == base))
            return mv;
    }
    return -1;
}

static void selftest(void) {
    Pos p;
    pos_setup((&p));
    int32_t moves[MAX_MOVES];
    int n = legal_moves((&p), BLACK, true, moves, MAX_MOVES);
    sayf("selftest: initial legal %d (want 30)\n", n);

    static const char *const seq[4] = {"7g7f", "3c3d", "2g2f", "8c8d"};
    for (int i = 0; (i < 4); (i++)) {
        n = legal_moves((&p), p.turn, true, moves, MAX_MOVES);
        int frm = parse_square(seq[i], 0), to = parse_square(seq[i], 2);
        int32_t mv = find_base_move(moves, n, ((frm * 81) + to));
        if ((mv < 0)) {
            sayf("selftest: %s not legal\n", seq[i]);
            return;
        }
        do_move((&p), mv);
    }
    n = legal_moves((&p), p.turn, true, moves, MAX_MOVES);
    sayf("selftest: after 4 moves turn=%d legal=%d\n", p.turn, n);

    memset((&eng), 0, sizeof eng);
    eng.limit_ms = 2000;
    eng.max_depth = 3;
    uint32_t t0 = sgx->ms();
    int32_t mv = choose_move((&eng), (&p));
    char usi[16];
    move_to_usi(mv, usi, sizeof usi);
    sayf("selftest: ai %s depth=%d nodes=%d score=%d ms=%u\n", usi, eng.depth,
         eng.nodes, eng.score, (unsigned)(sgx->ms() - t0));

    Undo u = do_move((&p), mv);
    int32_t reply_n = legal_moves((&p), p.turn, true, moves, MAX_MOVES);
    sayf("selftest: after ai legal=%d check=%d\n", reply_n,
         (in_check((&p), p.turn) ? 1 : 0));
    undo_move((&p), u);
    sayf("selftest: undo turn=%d\n", p.turn);
}

static int32_t opening_book_move(Game *g) {
    if (in_check((&g->pos), g->pos.turn))
        return -1;
    const char *names[3] = {NULL, NULL, NULL};
    if ((g->pos.turn == BLACK)) {
        if ((g->pos.move_number == 1)) {
            names[0] = "7g7f";
            names[1] = "2g2f";
        } else if ((g->pos.move_number == 3)) {
            names[0] = "2g2f";
            names[1] = "6g6f";
            names[2] = "5g5f";
        }
    } else {
        if ((g->pos.move_number == 2)) {
            names[0] = "3c3d";
            names[1] = "8c8d";
        } else if ((g->pos.move_number == 4)) {
            names[0] = "8c8d";
            names[1] = "2b3c";
            names[2] = "5c5d";
        }
    }
    for (int i = 0; ((i < 3) && names[i]); (i++)) {
        int32_t mv = find_usi_move(g, names[i]);
        if ((mv >= 0))
            return mv;
    }
    return -1;
}

static int32_t ai_move(Game *g) {
    int32_t book = opening_book_move(g);
    if ((book >= 0)) {
        char usi[16], msg[128];
        move_to_usi(book, usi, sizeof usi);
        snprintf(msg, sizeof msg, "AI: %s（定跡）", usi);
        set_message(g, msg, T_RED);
        draw_message(g);
        return book;
    }
    set_message(g, "AI思考中...", T_BLUE);
    draw_message(g);
    uint32_t t0 = sgx->ms();
    int32_t mv = choose_move((&g->engine), (&g->pos));
    uint32_t elapsed = ((sgx->ms() - t0));
    if ((mv < 0))
        return -1;
    char usi[16], msg[160];
    move_to_usi(mv, usi, sizeof usi);
    snprintf(msg, sizeof msg, "AI: %s（深さ %d、 %d ノード、 %u ms）", usi,
             g->engine.depth, g->engine.nodes, (unsigned)elapsed);
    set_message(g, msg, T_RED);
    draw_message(g);
    return mv;
}

static void show_result(Game *g) {
    int side = g->pos.turn;
    if (in_check((&g->pos), side)) {
        set_message(g,
                    ((side == g->human) ? "詰みました。あなたの負けです。"
                                        : "詰みました。あなたの勝ちです！"),
                    ((side == g->human) ? T_RED : T_BLUE));
    } else {
        set_message(g,
                    ((side == g->human)
                         ? "指せる手がありません。あなたの負けです。"
                         : "指せる手がありません。あなたの勝ちです。"),
                    ((side == g->human) ? T_RED : T_BLUE));
    }
    show(g);
    clear_row(27);
    clear_row(23);
    clear_row(24);
    put_text(0, 23, "対局ありがとうございました。", T_MAGENTA, 0, T_BLACK);
    put_text(0, 24, g->message, T_MAGENTA, 0, T_BLACK);
}

static uint64_t signature(const Pos *p) {
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; (i < 81); (i++)) {
        h ^= (uint64_t)(uint8_t)(p->board[i] + 32);
        h *= 1099511628211ull;
    }
    for (int i = 0; (i < 8); (i++)) {
        h ^= (uint64_t)(uint8_t)(p->hb[i] + 32);
        h *= 1099511628211ull;
    }
    for (int i = 0; (i < 8); (i++)) {
        h ^= (uint64_t)(uint8_t)(p->hw[i] + 32);
        h *= 1099511628211ull;
    }
    h ^= (uint64_t)((p->turn > 0) ? 1 : 2);
    h *= 1099511628211ull;
    return ((h ? h : 1));
}
static int hist_slot(const Game *g, uint64_t h) {
    int i = (int)(h & 511);
    for (int n = 0; (((n < 512) && g->hist_used[i]) && (g->hist_keys[i] != h));
         (n++))
        i = (((i + 1) & 511));
    return i;
}
static void record_position(Game *g) {
    uint64_t h = signature((&g->pos));
    int i = hist_slot(g, h);
    if ((!g->hist_used[i])) {
        g->hist_used[i] = true;
        g->hist_keys[i] = h;
        g->hist_counts[i] = 1;
    } else if ((g->hist_counts[i] < 255))
        g->hist_counts[i]++;
}
static bool repetition_draw(Game *g) {
    record_position(g);
    uint64_t h = signature((&g->pos));
    int i = hist_slot(g, h);
    return ((g->hist_used[i] && (g->hist_counts[i] >= 4)));
}

static void game_init(Game *g) {
    memset(g, 0, sizeof *g);
    pos_setup((&g->pos));
    g->human = BLACK;
    g->selected_from = -1;
    g->selected_drop = 0;
    g->engine.limit_ms = DEFAULT_TIME_MS;
    g->engine.max_depth = DEFAULT_MAX_DEPTH;
}

static void game_run(Game *g) {
    banner();
    if ((!choose_side(g)))
        return;
    record_position(g);
    for (;;) {
        g->legal_n =
            legal_moves((&g->pos), g->pos.turn, true, g->legal, MAX_MOVES);
        if ((g->pos.turn == g->human))
            reset_menu(g);
        show(g);
        if ((!g->legal_n)) {
            show_result(g);
            return;
        }
        int32_t mv;
        if ((g->pos.turn == g->human)) {
            mv = human_move(g);
            if ((mv < 0))
                return; // 投了・終了・ESC
        } else {
            mv = ai_move(g);
            if ((mv < 0)) {
                show_result(g);
                return;
            }
        }
        do_move((&g->pos), mv);
        g->last_move = mv;
        g->has_last = true;
        g->pos.move_number++;
        if (repetition_draw(g)) {
            g->legal_n =
                legal_moves((&g->pos), g->pos.turn, true, g->legal, MAX_MOVES);
            set_message(g, "千日手（同一局面4回）で引き分けです。", T_BLUE);
            show(g);
            return;
        }
    }
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    if (sgx->set_mode(SGX_MODE_TEXT))
        return 1;
    for (int i = 0; (i < argc); (i++)) {
        if ((argv[i] && (!strcmp(argv[i], "--selftest")))) {
            selftest();
            return 0;
        }
    }
    memset(spaces, ' ', 80);
    spaces[80] = 0;
    game_init((&G));
    game_run((&G));
    sgx->text_clear(ATTR(T_BLACK, T_BLACK, 0));
    sgx->term_write("bye\n", 4);
    return 0;
}
