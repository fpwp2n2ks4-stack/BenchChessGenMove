#include "eng.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Mailbox 10x12.  Real files 1..8, real ranks 2..9 of a 10x12 array   */
/* (ranks 0..1 and 10..11, files 0 and 9 are the EDGE sentinel).       */
/* Square = rank*10 + file.  From 8x8 (r,f): 10x12 = (r+2)*10 + f+1.   */
/* ------------------------------------------------------------------ */

typedef struct {
    int sq[120];
    int king[2];
    int turn, flags, ep;   /* ep: 10x12 square or -1 */
    Undo stack[512];
    int top;
} BT;

static const int KN_OFF[8] = { -21, -19, -12, -8, 8, 12, 19, 21 };
static const int KING_OFF[8] = { -11, -10, -9, -1, 1, 9, 10, 11 };
/* N S W E | NW NE SW SE (intern coords: N=+10 toward rank 8) */
static const int DIR_OFF[8] = { 10, -10, -1, 1, 9, 11, -11, -9 };

static void bt_init(void *v) {
    BT *b = v;
    memset(b, 0, sizeof *b);
    for (int i = 0; i < 120; i++) b->sq[i] = EDGE;
    for (int r = 2; r <= 9; r++)
        for (int f = 1; f <= 8; f++)
            b->sq[r * 10 + f] = EMPTY;
    b->king[0] = b->king[1] = -1;
    b->ep = -1;
}

static void setp(BT *b, int sq, int pc) {
    b->sq[sq] = pc;
    if (PTYPE(pc) == KING) b->king[PCOL(pc) == WFLAG ? WHITE : BLACK] = sq;
}

static int bt_from_fen(void *v, const char *fen) {
    Fen8 f8;
    if (!fen_parse(fen, &f8)) return 0;
    bt_init(v);
    BT *b = v;
    for (int i = 0; i < 64; i++)
        if (f8.sq[i]) setp(b, (i >> 3) * 10 + (i & 7) + 21, f8.sq[i]);
    b->turn = f8.turn;
    b->flags = f8.flags;
    b->ep = (f8.ep >= 0) ? ((f8.ep >> 3) * 10 + (f8.ep & 7) + 21) : -1;
    return 1;
}

static int attacked(const BT *b, int sq, int c) {
    int col = (c == WHITE) ? WFLAG : BFLAG;

    if (c == WHITE) {
        if (b->sq[sq - 9] == WP) return 1;
        if (b->sq[sq - 11] == WP) return 1;
    } else {
        if (b->sq[sq + 9] == BP) return 1;
        if (b->sq[sq + 11] == BP) return 1;
    }

    for (int i = 0; i < 8; i++) {
        int a = sq + KN_OFF[i];
        if (b->sq[a] != EDGE && PCOL(b->sq[a]) == col && PTYPE(b->sq[a]) == KNIGHT)
            return 1;
    }

    for (int i = 0; i < 8; i++) {
        int a = sq + KING_OFF[i];
        if (b->sq[a] != EDGE && PCOL(b->sq[a]) == col && PTYPE(b->sq[a]) == KING)
            return 1;
    }

    for (int i = 0; i < 4; i++) {   /* rook dirs: N S W E */
        int s = sq + DIR_OFF[i];
        while (b->sq[s] == EMPTY) s += DIR_OFF[i];
        int pc = b->sq[s];
        if (pc != EDGE) {
            int t = PTYPE(pc);
            if (PCOL(pc) == col && (t == ROOK || t == QUEEN)) return 1;
        }
    }
    for (int i = 4; i < 8; i++) {   /* bishop dirs */
        int s = sq + DIR_OFF[i];
        while (b->sq[s] == EMPTY) s += DIR_OFF[i];
        int pc = b->sq[s];
        if (pc != EDGE) {
            int t = PTYPE(pc);
            if (PCOL(pc) == col && (t == BISHOP || t == QUEEN)) return 1;
        }
    }
    return 0;
}

static void add_mv(int *mv, int *n, int from, int to, int pt, int pr, int cap,
                   int ca, int ep) {
    mv[(*n)++] = MV(from, to, pt, pr, cap, ca, ep);
}

/* caps_only: generate just captures, promotions and en passant (quiescence) */
static int gen_pseudo(const BT *b, int *mv, int caps_only) {
    int n = 0;
    int me = b->turn, opp = me ^ 1;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int opcol = (me == WHITE) ? BFLAG : WFLAG;
    int push = (me == WHITE) ? 10 : -10;
    int prank = (me == WHITE) ? 9 : 2;
    int drank = (me == WHITE) ? 3 : 8;
    int king = b->king[me];

    for (int s = 0; s < 120; s++) {
        int pc = b->sq[s];
        if (PCOL(pc) != mycol) continue;
        int r = s / 10, f = s % 10;
        int pt = TypeIdx[pc];

        if (pt == T_PAWN) {
            int rr = r + (me == WHITE ? 1 : -1);
            int to = s + push;
            if (b->sq[to] != EDGE && b->sq[to] == EMPTY) {
                if (rr == prank) {
                    add_mv(mv, &n, s, to, T_PAWN, T_QUEEN, 0, 0, 0);
                    add_mv(mv, &n, s, to, T_PAWN, T_KNIGHT, 0, 0, 0);
                    add_mv(mv, &n, s, to, T_PAWN, T_ROOK, 0, 0, 0);
                    add_mv(mv, &n, s, to, T_PAWN, T_BISHOP, 0, 0, 0);
                } else if (!caps_only) {
                    add_mv(mv, &n, s, to, T_PAWN, 0, 0, 0, 0);
                }
                if (!caps_only && r == drank && b->sq[to + push] != EDGE && b->sq[to + push] == EMPTY)
                    add_mv(mv, &n, s, to + push, T_PAWN, 0, 0, 0, 0);
            }
            for (int df = -1; df <= 1; df += 2) {
                int tf = f + df;
                if (tf < 1 || tf > 8) continue;
                to = rr * 10 + tf;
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
                int er = b->ep / 10, ef = b->ep % 10;
                if (er == rr && (ef == f - 1 || ef == f + 1)) {
                    int cpsq = (er - (me == WHITE ? 1 : -1)) * 10 + ef;
                    int cpc = b->sq[cpsq];
                    if (cpc && PCOL(cpc) == opcol && PTYPE(cpc) == PAWN)
                        add_mv(mv, &n, s, b->ep, T_PAWN, 0, T_PAWN, 0, 1);
                }
            }
        } else if (pt == T_KNIGHT) {
            for (int i = 0; i < 8; i++) {
                int to = s + KN_OFF[i];
                if (b->sq[to] == EDGE) continue;
                int cap = b->sq[to];
                if (!caps_only ? (!cap || PCOL(cap) == opcol) : (cap && PCOL(cap) == opcol))
                    add_mv(mv, &n, s, to, T_KNIGHT, 0, cap ? TypeIdx[cap] : 0, 0, 0);
            }
        } else if (pt == T_KING) {
            for (int i = 0; i < 8; i++) {
                int to = s + KING_OFF[i];
                if (b->sq[to] == EDGE) continue;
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
                for (; b->sq[to] != EDGE; to += DIR_OFF[i]) {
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

static void bt_make(void *v, int m) {
    BT *b = v;
    int from = MV_FROM(m), to = MV_TO(m), pt = MV_PTYPE(m);
    int pr = MV_PROMO(m), cap = MV_CAP(m);
    int me = b->turn, opp = me ^ 1;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int opcol = (me == WHITE) ? BFLAG : WFLAG;
    int push = (me == WHITE) ? 10 : -10;
    Undo *u = &b->stack[b->top++];
    u->move = m;
    u->capture = cap ? (EngFlag[cap] | opcol) : 0;
    u->prev_ep = b->ep;
    u->prev_flags = b->flags;

    if (MV_CASTLE(m)) {
        int r = from - (from % 10), tf = to % 10;
        int rf = (tf == 7) ? 8 : 1, rt = (tf == 7) ? 6 : 4;
        int rs = r + rf, rd = r + rt;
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
        if (from == 21) b->flags &= ~CASTLE_WQ;
        else if (from == 28) b->flags &= ~CASTLE_WK;
        else if (from == 91) b->flags &= ~CASTLE_BQ;
        else if (from == 98) b->flags &= ~CASTLE_BK;
    }
    if (cap == T_ROOK) {
        if (to == 21) b->flags &= ~CASTLE_WQ;
        else if (to == 28) b->flags &= ~CASTLE_WK;
        else if (to == 91) b->flags &= ~CASTLE_BQ;
        else if (to == 98) b->flags &= ~CASTLE_BK;
    }
    b->ep = (pt == T_PAWN && (to - from) == 2 * push) ? (from + push) : -1;
    b->turn = opp;
}

static void bt_unmake(void *v, int m) {
    BT *b = v;
    (void)m;
    Undo *u = &b->stack[--b->top];
    int from = MV_FROM(u->move), to = MV_TO(u->move);
    int pt = MV_PTYPE(u->move), pr = MV_PROMO(u->move);
    int me = b->turn ^ 1;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int push = (me == WHITE) ? 10 : -10;

    if (MV_CASTLE(u->move)) {
        int r = from - (from % 10), tf = to % 10;
        int rf = (tf == 7) ? 8 : 1, rt = (tf == 7) ? 6 : 4;
        b->sq[to] = EMPTY;
        b->sq[r + rt] = EMPTY;
        b->sq[from] = KING | mycol;
        b->sq[r + rf] = ROOK | mycol;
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

static int bt_legal_filter(BT *b, const int *pseudo, int n, int *mv) {
    int mover = b->turn, opp = mover ^ 1;
    int king = b->king[mover];
    int mycol = (mover == WHITE) ? WFLAG : BFLAG;
    int incheck = attacked(b, king, opp);

    if (incheck) {
        int out = 0;
        for (int i = 0; i < n; i++) {
            bt_make(b, pseudo[i]);
            if (!attacked(b, b->king[mover], opp)) mv[out++] = pseudo[i];
            bt_unmake(b, pseudo[i]);
        }
        return out;
    }

    U64 pin[120];
    memset(pin, 0, sizeof pin);
    for (int di = 0; di < 8; di++) {
        int d = DIR_OFF[di];
        int t = king + d;
        while (t >= 0 && t < 120 && b->sq[t] == EMPTY) t += d;
        if (t < 0 || t >= 120 || b->sq[t] == EDGE) continue;
        int f1 = t;
        if (PCOL(b->sq[f1]) != mycol || PTYPE(b->sq[f1]) == KING) continue;
        t = f1 + d;
        while (t >= 0 && t < 120 && b->sq[t] == EMPTY) t += d;
        if (t < 0 || t >= 120 || b->sq[t] == EDGE) continue;
        int f2 = t;
        if (PCOL(b->sq[f2]) == mycol) continue;
        int t2 = PTYPE(b->sq[f2]);
        int ok = (di < 4) ? (t2 == ROOK || t2 == QUEEN)
                          : (t2 == BISHOP || t2 == QUEEN);
        if (!ok) continue;
        U64 m = 0;
        for (int x = king + d; x != f2; x += d)
            m |= 1ULL << ((x / 10 - 2) * 8 + (x % 10 - 1));
        m |= 1ULL << ((f2 / 10 - 2) * 8 + (f2 % 10 - 1));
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
            bt_make(b, m);
            if (!attacked(b, king, opp)) mv[out++] = m;
            bt_unmake(b, m);
        } else if (pin[from]) {
            if (pin[from] & (1ULL << ((to / 10 - 2) * 8 + (to % 10 - 1))))
                mv[out++] = m;
        } else {
            mv[out++] = m;
        }
    }
    return out;
}

static int bt_gen_legal(void *v, int *mv) {
    BT *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 0);
    return bt_legal_filter(b, pseudo, n, mv);
}

/* captures + promotions only, for the quiescence search */
static int bt_gen_caps(void *v, int *mv) {
    BT *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 1);
    return bt_legal_filter(b, pseudo, n, mv);
}

static U64 bt_perft(void *v, int depth) {
    BT *b = v;
    if (depth == 0) return 1;
    int mv[MAX_MOVES];
    int n = bt_gen_legal(b, mv);
    if (depth == 1 && g_perft_bulk) return (U64)n;
    U64 nodes = 0;
    for (int i = 0; i < n; i++) {
        bt_make(b, mv[i]);
        nodes += bt_perft(b, depth - 1);
        bt_unmake(b, mv[i]);
    }
    return nodes;
}

static void bt_move_uci(int m, char *buf) {
    int f = MV_FROM(m), t = MV_TO(m);
    move_to_uci8((f / 10 - 2) * 8 + (f % 10 - 1), (t / 10 - 2) * 8 + (t % 10 - 1),
                 MV_PROMO(m), buf);
}

static U64 bt_mobility(void *v, int color) {
    BT *b = v;
    int save = b->turn;
    b->turn = color;
    int mv[MAX_MOVES];
    int n = bt_gen_legal(b, mv);
    b->turn = save;
    U64 atk = 0;
    for (int i = 0; i < n; i++) {
        int to = MV_TO(mv[i]);
        atk |= 1ULL << ((to / 10 - 2) * 8 + (to % 10 - 1));
    }
    return port_popcountll(atk);
}

static int bt_eval(void *v) {
    const BT *b = v;
    int score = 0;
    for (int s = 0; s < 120; s++) {
        int pc = b->sq[s];
        if (!pc || pc == EDGE) continue;
        int r = s / 10, f = s % 10;
        if (r < 2 || r > 9 || f < 1 || f > 8) continue;
        int t = TypeIdx[pc];
        int sq8 = (r - 2) * 8 + (f - 1);
        if (PCOL(pc) == WFLAG) score += PieceValue[t] + PST[t - 1][sq8];
        else                   score -= PieceValue[t] + PST[t - 1][sq8 ^ 56];
    }
    return (b->turn == WHITE) ? score : -score;
}

static int bt_in_check(void *v) {
    const BT *b = v;
    return attacked(b, b->king[b->turn], b->turn ^ 1);
}

const Engine engine_10x12 = {
    "Mailbox 10x12",
    sizeof(BT), bt_init, bt_from_fen, bt_gen_legal, bt_mobility,
    bt_make, bt_unmake, bt_perft, bt_move_uci, bt_eval, bt_in_check,
    bt_gen_caps
};
