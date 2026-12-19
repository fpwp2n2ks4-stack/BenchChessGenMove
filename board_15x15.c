#include "eng.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Vector Attacks 15x15 board.  Real files 4..11, real ranks 4..11 of  */
/* a 15x15 array, the surrounding ring holds the EDGE sentinel.        */
/* Square = rank*15 + file.  From 8x8 (r,f): 15x15 = (r+4)*15 + f+4.   */
/*                                                                    */
/* The distinguishing feature: attack alignment between two squares is */
/* resolved with a single lookup in the rayinc table indexed by the    */
/* square difference (Vector Attacks).                                 */
/* ------------------------------------------------------------------ */

#define ON15(s) ((s) >= 0 && (s) < 225 && ((s) / 15) >= 4 && ((s) / 15) <= 11 \
                 && ((s) % 15) >= 4 && ((s) % 15) <= 11)

#define RAYOFF 112   /* covers square diffs in [-112, 112] */

static int rayinc[2 * RAYOFF + 1];   /* unit step of the ray, 0 if not aligned */

static void build_rayinc(void) {
    static int done = 0;
    if (done) return;
    done = 1;
    static const int units[4] = { 1, 14, 15, 16 };
    for (int i = 0; i < 4; i++) {
        int u = units[i];
        for (int k = 1; k <= 7; k++) {
            rayinc[RAYOFF + u * k] = u;
            rayinc[RAYOFF - u * k] = -u;
        }
    }
}

typedef struct {
    int sq[225];
    int king[2];
    int turn, flags, ep;   /* ep: 15x15 square or -1 */
    Undo stack[512];
    int top;
} B15;

static const int KN_OFF[8] = { -31, -29, -17, -13, 13, 17, 29, 31 };
static const int KING_OFF[8] = { -16, -15, -14, -1, 1, 14, 15, 16 };
/* N S W E | NW SE NE SW */
static const int DIR_OFF[8] = { 15, -15, -1, 1, 14, -14, 16, -16 };

static void b15_init(void *v) {
    build_rayinc();
    B15 *b = v;
    memset(b, 0, sizeof *b);
    for (int i = 0; i < 225; i++) b->sq[i] = EDGE;
    for (int r = 4; r <= 11; r++)
        for (int f = 4; f <= 11; f++)
            b->sq[r * 15 + f] = EMPTY;
    b->king[0] = b->king[1] = -1;
    b->ep = -1;
}

static void setp(B15 *b, int sq, int pc) {
    b->sq[sq] = pc;
    if (PTYPE(pc) == KING) b->king[PCOL(pc) == WFLAG ? WHITE : BLACK] = sq;
}

static int b15_from_fen(void *v, const char *fen) {
    Fen8 f8;
    if (!fen_parse(fen, &f8)) return 0;
    b15_init(v);
    B15 *b = v;
    for (int i = 0; i < 64; i++)
        if (f8.sq[i]) setp(b, (i >> 3) * 15 + (i & 7) + 64, f8.sq[i]);
    b->turn = f8.turn;
    b->flags = f8.flags;
    b->ep = (f8.ep >= 0) ? ((f8.ep >> 3) * 15 + (f8.ep & 7) + 64) : -1;
    return 1;
}

/* "Is sq attacked by colour c?"  Walk outward on the 8 rays; the EDGE
   ring terminates every walk, so no per-square on-board tests are
   needed (indexes always stay inside the 225-cell array). */
static int attacked(const B15 *b, int sq, int c) {
    int col = (c == WHITE) ? WFLAG : BFLAG;
    int p;
    if (c == WHITE) {
        if (b->sq[sq - 14] == WP) return 1;
        if (b->sq[sq - 16] == WP) return 1;
    } else {
        if (b->sq[sq + 14] == BP) return 1;
        if (b->sq[sq + 16] == BP) return 1;
    }
    for (int i = 0; i < 8; i++) {
        p = b->sq[sq + KN_OFF[i]];
        if (p != EDGE && PCOL(p) == col && PTYPE(p) == KNIGHT) return 1;
    }
    for (int i = 0; i < 8; i++) {
        p = b->sq[sq + KING_OFF[i]];
        if (p != EDGE && PCOL(p) == col && PTYPE(p) == KING) return 1;
    }
    for (int i = 0; i < 4; i++) {   /* rook dirs */
        int t = sq + DIR_OFF[i];
        while (t >= 0 && t < 225 && b->sq[t] == EMPTY) t += DIR_OFF[i];
        if (t < 0 || t >= 225) continue;
        p = b->sq[t];
        if (p != EDGE && PCOL(p) == col && (PTYPE(p) == ROOK || PTYPE(p) == QUEEN))
            return 1;
    }
    for (int i = 4; i < 8; i++) {   /* bishop dirs */
        int t = sq + DIR_OFF[i];
        while (t >= 0 && t < 225 && b->sq[t] == EMPTY) t += DIR_OFF[i];
        if (t < 0 || t >= 225) continue;
        p = b->sq[t];
        if (p != EDGE && PCOL(p) == col && (PTYPE(p) == BISHOP || PTYPE(p) == QUEEN))
            return 1;
    }
    return 0;
}

static void add_mv(int *mv, int *n, int from, int to, int pt, int pr, int cap,
                   int ca, int ep) {
    mv[(*n)++] = MV(from, to, pt, pr, cap, ca, ep);
}

/* caps_only: generate just captures, promotions and en passant (quiescence) */
static int gen_pseudo(const B15 *b, int *mv, int caps_only) {
    int n = 0;
    int me = b->turn, opp = me ^ 1;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int opcol = (me == WHITE) ? BFLAG : WFLAG;
    int push = (me == WHITE) ? 15 : -15;
    int prank = (me == WHITE) ? 11 : 4;
    int drank = (me == WHITE) ? 5 : 10;
    int king = b->king[me];

    for (int s = 0; s < 225; s++) {
        int pc = b->sq[s];
        if (PCOL(pc) != mycol) continue;
        int r = s / 15, f = s % 15;
        int pt = TypeIdx[pc];

        if (pt == T_PAWN) {
            int rr = r + (me == WHITE ? 1 : -1);
            int to = s + push;
            if (b->sq[to] == EMPTY) {
                if (rr == prank) {
                    add_mv(mv, &n, s, to, T_PAWN, T_QUEEN, 0, 0, 0);
                    add_mv(mv, &n, s, to, T_PAWN, T_KNIGHT, 0, 0, 0);
                    add_mv(mv, &n, s, to, T_PAWN, T_ROOK, 0, 0, 0);
                    add_mv(mv, &n, s, to, T_PAWN, T_BISHOP, 0, 0, 0);
                } else if (!caps_only) {
                    add_mv(mv, &n, s, to, T_PAWN, 0, 0, 0, 0);
                }
                if (!caps_only && r == drank && b->sq[to + push] == EMPTY)
                    add_mv(mv, &n, s, to + push, T_PAWN, 0, 0, 0, 0);
            }
            for (int df = -1; df <= 1; df += 2) {
                int tf = f + df;
                if (tf < 4 || tf > 11) continue;
                to = rr * 15 + tf;
                int cap = b->sq[to];
                if (cap && PCOL(cap) == opcol) {
                    if (rr == prank) {
                        add_mv(mv, &n, s, to, T_PAWN, T_QUEEN, TypeIdx[cap], 0, 0);
                        add_mv(mv, &n, s, to, T_PAWN, T_KNIGHT, TypeIdx[cap], 0, 0);
                        add_mv(mv, &n, s, to, T_PAWN, T_ROOK, TypeIdx[cap], 0, 0);
                        add_mv(mv, &n, s, to, T_PAWN, T_BISHOP, TypeIdx[cap], 0, 0);
                    } else {
                        add_mv(mv, &n, s, to, T_PAWN, 0, TypeIdx[cap], 0, 0);
                    }
                }
            }
            if (b->ep != -1) {
                int er = b->ep / 15, ef = b->ep % 15;
                if (er == rr && (ef == f - 1 || ef == f + 1)) {
                    int cpsq = (er - (me == WHITE ? 1 : -1)) * 15 + ef;
                    int cpc = b->sq[cpsq];
                    if (cpc && PCOL(cpc) == opcol && PTYPE(cpc) == PAWN)
                        add_mv(mv, &n, s, b->ep, T_PAWN, 0, T_PAWN, 0, 1);
                }
            }
        } else if (pt == T_KNIGHT) {
            for (int i = 0; i < 8; i++) {
                int to = s + KN_OFF[i];
                if (!ON15(to)) continue;
                int cap = b->sq[to];
                if (!caps_only ? (!cap || PCOL(cap) == opcol) : (cap && PCOL(cap) == opcol))
                    add_mv(mv, &n, s, to, T_KNIGHT, 0, cap ? TypeIdx[cap] : 0, 0, 0);
            }
        } else if (pt == T_KING) {
            for (int i = 0; i < 8; i++) {
                int to = s + KING_OFF[i];
                if (!ON15(to)) continue;
                int cap = b->sq[to];
                if (!caps_only ? (!cap || PCOL(cap) == opcol) : (cap && PCOL(cap) == opcol))
                    add_mv(mv, &n, s, to, T_KING, 0, cap ? TypeIdx[cap] : 0, 0, 0);
            }
            if (!caps_only && !attacked(b, king, opp)) {
                if (b->flags & (me == WHITE ? CASTLE_WK : CASTLE_BK)) {
                    if (b->sq[s + 1] == EMPTY && b->sq[s + 2] == EMPTY
                        && PCOL(b->sq[s + 3]) == mycol && PTYPE(b->sq[s + 3]) == ROOK
                        && !attacked(b, s + 1, opp) && !attacked(b, s + 2, opp))
                        add_mv(mv, &n, s, s + 2, T_KING, 0, 0, 1, 0);
                }
                if (b->flags & (me == WHITE ? CASTLE_WQ : CASTLE_BQ)) {
                    if (b->sq[s - 1] == EMPTY && b->sq[s - 2] == EMPTY
                        && b->sq[s - 3] == EMPTY
                        && PCOL(b->sq[s - 4]) == mycol && PTYPE(b->sq[s - 4]) == ROOK
                        && !attacked(b, s - 1, opp) && !attacked(b, s - 2, opp))
                        add_mv(mv, &n, s, s - 2, T_KING, 0, 0, 1, 0);
                }
            }
        } else {
            int st = (pt == T_BISHOP) ? 4 : 0;
            int nd = (pt == T_QUEEN) ? 8 : 4;
            for (int i = st; i < st + nd; i++) {
                int to = s + DIR_OFF[i];
                for (; ON15(to); to += DIR_OFF[i]) {
                    int cap = b->sq[to];
                    if (!cap) {
                        if (!caps_only)
                            add_mv(mv, &n, s, to, pt, 0, 0, 0, 0);
                    } else {
                        if (PCOL(cap) == opcol)
                            add_mv(mv, &n, s, to, pt, 0, TypeIdx[cap], 0, 0);
                        break;
                    }
                }
            }
        }
    }
    return n;
}

static void b15_make(void *v, int m) {
    B15 *b = v;
    int from = MV_FROM(m), to = MV_TO(m), pt = MV_PTYPE(m);
    int pr = MV_PROMO(m), cap = MV_CAP(m);
    int me = b->turn, opp = me ^ 1;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int opcol = (me == WHITE) ? BFLAG : WFLAG;
    int push = (me == WHITE) ? 15 : -15;
    Undo *u = &b->stack[b->top++];
    u->move = m;
    u->capture = cap ? (EngFlag[cap] | opcol) : 0;
    u->prev_ep = b->ep;
    u->prev_flags = b->flags;

    if (MV_CASTLE(m)) {
        int tf = to % 15;
        int rs, rd;
        if (tf == 10) { rs = from + 3; rd = from + 1; }   /* O-O */
        else          { rs = from - 4; rd = from - 1; }   /* O-O-O */
        b->sq[from] = EMPTY;
        b->sq[rs] = EMPTY;
        b->sq[to] = KING | mycol;
        b->sq[rd] = ROOK | mycol;
        b->king[me] = to;
    } else {
        if (cap) {
            int csq = MV_EP(m) ? (to - push) : to;
            b->sq[csq] = EMPTY;
        }
        b->sq[from] = EMPTY;
        b->sq[to] = pr ? (EngFlag[pr] | mycol) : (EngFlag[pt] | mycol);
        if (pt == T_KING) b->king[me] = to;
    }

    if (pt == T_KING) b->flags &= (me == WHITE) ? ~(CASTLE_WK | CASTLE_WQ) : ~(CASTLE_BK | CASTLE_BQ);
    if (pt == T_ROOK) {
        if (from == 64) b->flags &= ~CASTLE_WQ;
        else if (from == 71) b->flags &= ~CASTLE_WK;
        else if (from == 169) b->flags &= ~CASTLE_BQ;
        else if (from == 176) b->flags &= ~CASTLE_BK;
    }
    if (cap == T_ROOK) {
        if (to == 64) b->flags &= ~CASTLE_WQ;
        else if (to == 71) b->flags &= ~CASTLE_WK;
        else if (to == 169) b->flags &= ~CASTLE_BQ;
        else if (to == 176) b->flags &= ~CASTLE_BK;
    }
    b->ep = (pt == T_PAWN && (to - from) == 2 * push) ? (from + push) : -1;
    b->turn = opp;
}

static void b15_unmake(void *v, int m) {
    B15 *b = v;
    (void)m;
    Undo *u = &b->stack[--b->top];
    int from = MV_FROM(u->move), to = MV_TO(u->move);
    int pt = MV_PTYPE(u->move), pr = MV_PROMO(u->move);
    int me = b->turn ^ 1;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int push = (me == WHITE) ? 15 : -15;

    if (MV_CASTLE(u->move)) {
        int tf = to % 15;
        int rs, rd;
        if (tf == 10) { rs = from + 3; rd = from + 1; }
        else          { rs = from - 4; rd = from - 1; }
        b->sq[to] = EMPTY;
        b->sq[rd] = EMPTY;
        b->sq[from] = KING | mycol;
        b->sq[rs] = ROOK | mycol;
        b->king[me] = from;
    } else {
        b->sq[to] = EMPTY;
        if (MV_EP(u->move)) {
            b->sq[to - push] = (me == WHITE) ? BP : WP;
        } else if (u->capture) {
            b->sq[to] = u->capture;
        }
        b->sq[from] = pr ? (PAWN | mycol) : (EngFlag[pt] | mycol);
        if (pt == T_KING) b->king[me] = from;
    }
    b->ep = u->prev_ep;
    b->flags = u->prev_flags;
    b->turn = me;
}

static int b15_legal_filter(B15 *b, const int *pseudo, int n, int *mv) {
    int mover = b->turn, opp = mover ^ 1;
    int king = b->king[mover];
    int mycol = (mover == WHITE) ? WFLAG : BFLAG;
    int incheck = attacked(b, king, opp);

    /* In check: fall back to make/attacked/unmake for every move (rare). */
    if (incheck) {
        int out = 0;
        for (int i = 0; i < n; i++) {
            b15_make(b, pseudo[i]);
            if (!attacked(b, b->king[mover], opp)) mv[out++] = pseudo[i];
            b15_unmake(b, pseudo[i]);
        }
        return out;
    }

    /* Not in check: find pins. pin[from] holds, as an 8x8 bitmask, the
       only squares the pinned piece may move to. */
    U64 pin[225];
    memset(pin, 0, sizeof pin);
    for (int di = 0; di < 8; di++) {
        int d = DIR_OFF[di];
        int t = king + d;
        while (t >= 0 && t < 225 && b->sq[t] == EMPTY) t += d;
        if (t < 0 || t >= 225 || b->sq[t] == EDGE) continue;
        int f1 = t;
        if (PCOL(b->sq[f1]) != mycol || PTYPE(b->sq[f1]) == KING) continue;
        t = f1 + d;
        while (t >= 0 && t < 225 && b->sq[t] == EMPTY) t += d;
        if (t < 0 || t >= 225 || b->sq[t] == EDGE) continue;
        int f2 = t;
        if (PCOL(b->sq[f2]) == mycol) continue;
        int t2 = PTYPE(b->sq[f2]);
        int ok = (di < 4) ? (t2 == ROOK || t2 == QUEEN)
                          : (t2 == BISHOP || t2 == QUEEN);
        if (!ok) continue;
        U64 m = 0;
        for (int x = king + d; x != f2; x += d)
            m |= 1ULL << ((x / 15 - 4) * 8 + (x % 15 - 4));
        m |= 1ULL << ((f2 / 15 - 4) * 8 + (f2 % 15 - 4));
        pin[f1] = m;
    }

    int out = 0;
    for (int i = 0; i < n; i++) {
        int m = pseudo[i];
        int from = MV_FROM(m), to = MV_TO(m);
        int pt = MV_PTYPE(m);
        if (pt == T_KING) {
            if (MV_CASTLE(m) || !attacked(b, to, opp)) mv[out++] = m;
        } else if (MV_EP(m)) {
            b15_make(b, m);
            if (!attacked(b, king, opp)) mv[out++] = m;
            b15_unmake(b, m);
        } else if (pin[from]) {
            if (pin[from] & (1ULL << ((to / 15 - 4) * 8 + (to % 15 - 4))))
                mv[out++] = m;
        } else {
            mv[out++] = m;
        }
    }
    return out;
}

static int b15_gen_legal(void *v, int *mv) {
    B15 *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 0);
    return b15_legal_filter(b, pseudo, n, mv);
}

/* captures + promotions only, for the quiescence search */
static int b15_gen_caps(void *v, int *mv) {
    B15 *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 1);
    return b15_legal_filter(b, pseudo, n, mv);
}

static U64 b15_perft(void *v, int depth) {
    B15 *b = v;
    if (depth == 0) return 1;
    int mv[MAX_MOVES];
    int n = b15_gen_legal(b, mv);
    if (depth == 1 && g_perft_bulk) return (U64)n;
    U64 nodes = 0;
    for (int i = 0; i < n; i++) {
        b15_make(b, mv[i]);
        nodes += b15_perft(b, depth - 1);
        b15_unmake(b, mv[i]);
    }
    return nodes;
}

static void b15_move_uci(int m, char *buf) {
    int f = MV_FROM(m), t = MV_TO(m);
    move_to_uci8((f / 15 - 4) * 8 + (f % 15 - 4), (t / 15 - 4) * 8 + (t % 15 - 4),
                 MV_PROMO(m), buf);
}

static U64 b15_mobility(void *v, int color) {
    B15 *b = v;
    int save = b->turn;
    b->turn = color;
    int mv[MAX_MOVES];
    int n = b15_gen_legal(b, mv);
    b->turn = save;
    U64 atk = 0;
    for (int i = 0; i < n; i++) {
        int to = MV_TO(mv[i]);
        atk |= 1ULL << ((to / 15 - 4) * 8 + (to % 15 - 4));
    }
    return port_popcountll(atk);
}

static int b15_eval(void *v) {
    const B15 *b = v;
    int score = 0;
    for (int s = 0; s < 225; s++) {
        int pc = b->sq[s];
        if (!pc || pc == EDGE) continue;
        int r = s / 15, f = s % 15;
        if (r < 4 || r > 11 || f < 4 || f > 11) continue;
        int t = TypeIdx[pc];
        int sq8 = (r - 4) * 8 + (f - 4);
        if (PCOL(pc) == WFLAG) score += PieceValue[t] + PST[t - 1][sq8];
        else                   score -= PieceValue[t] + PST[t - 1][sq8 ^ 56];
    }
    return (b->turn == WHITE) ? score : -score;
}

static int b15_in_check(void *v) {
    const B15 *b = v;
    return attacked(b, b->king[b->turn], b->turn ^ 1);
}

const Engine engine_15x15 = {
    "Vector Attacks 15x15",
    sizeof(B15), b15_init, b15_from_fen, b15_gen_legal, b15_mobility,
    b15_make, b15_unmake, b15_perft, b15_move_uci, b15_eval, b15_in_check,
    b15_gen_caps
};
