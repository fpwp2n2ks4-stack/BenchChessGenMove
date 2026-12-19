#include "eng.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Mailbox 8x8 -- plain array of 64 piece codes.  Off-board handled by  */
/* explicit rank/file bounds checks.  Square = rank*8 + file.          */
/* ------------------------------------------------------------------ */

typedef struct {
    int sq[64];
    int king[2];
    int turn, flags, ep;   /* ep: 8x8 square or -1 */
    Undo stack[512];
    int top;
} B8;

static const int DIR8[8][2] = {
    { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
    { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
};

static int onb(int r, int f) { return r >= 0 && r < 8 && f >= 0 && f < 8; }

static void b8_init(void *v) {
    B8 *b = v;
    memset(b, 0, sizeof *b);
    for (int i = 0; i < 64; i++) b->sq[i] = EMPTY;
    b->king[0] = b->king[1] = -1;
    b->ep = -1;
}

static void setp(B8 *b, int sq, int pc) {
    b->sq[sq] = pc;
    if (PTYPE(pc) == KING) b->king[PCOL(pc) == WFLAG ? WHITE : BLACK] = sq;
}

static int b8_from_fen(void *v, const char *fen) {
    Fen8 f8;
    if (!fen_parse(fen, &f8)) return 0;
    b8_init(v);
    B8 *b = v;
    for (int i = 0; i < 64; i++)
        if (f8.sq[i]) setp(b, i, f8.sq[i]);
    b->turn = f8.turn;
    b->flags = f8.flags;
    b->ep = f8.ep;
    return 1;
}

/* Is square sq (8x8) attacked by a piece of colour c? */
static int attacked(const B8 *b, int sq, int c) {
    int r = sq >> 3, f = sq & 7;
    int col = (c == WHITE) ? WFLAG : BFLAG;

    if (c == WHITE) {
        if (f > 0 && r > 0 && b->sq[sq - 9] == WP) return 1;
        if (f < 7 && r > 0 && b->sq[sq - 7] == WP) return 1;
    } else {
        if (f > 0 && r < 7 && b->sq[sq + 7] == BP) return 1;
        if (f < 7 && r < 7 && b->sq[sq + 9] == BP) return 1;
    }

    static const int kd[8][2] = { { -2, -1 }, { -2, 1 }, { -1, -2 }, { -1, 2 },
                                  { 1, -2 }, { 1, 2 }, { 2, -1 }, { 2, 1 } };
    for (int i = 0; i < 8; i++) {
        int tr = r + kd[i][0], tf = f + kd[i][1];
        if (onb(tr, tf)) {
            int pc = b->sq[(tr << 3) | tf];
            if (PCOL(pc) == col && PTYPE(pc) == KNIGHT) return 1;
        }
    }

    for (int dr = -1; dr <= 1; dr++)
        for (int df = -1; df <= 1; df++) {
            if (dr == 0 && df == 0) continue;
            int tr = r + dr, tf = f + df;
            if (onb(tr, tf)) {
                int pc = b->sq[(tr << 3) | tf];
                if (PCOL(pc) == col && PTYPE(pc) == KING) return 1;
            }
        }

    /* sliders, walking outward */
    for (int i = 0; i < 4; i++) {
        int tr = r + DIR8[i][0], tf = f + DIR8[i][1];
        while (onb(tr, tf)) {
            int pc = b->sq[(tr << 3) | tf];
            if (pc) {
                int t = PTYPE(pc);
                if (PCOL(pc) == col && (t == ROOK || t == QUEEN)) return 1;
                break;
            }
            tr += DIR8[i][0];
            tf += DIR8[i][1];
        }
    }
    for (int i = 4; i < 8; i++) {
        int tr = r + DIR8[i][0], tf = f + DIR8[i][1];
        while (onb(tr, tf)) {
            int pc = b->sq[(tr << 3) | tf];
            if (pc) {
                int t = PTYPE(pc);
                if (PCOL(pc) == col && (t == BISHOP || t == QUEEN)) return 1;
                break;
            }
            tr += DIR8[i][0];
            tf += DIR8[i][1];
        }
    }
    return 0;
}

static void add_mv(int *mv, int *n, int from, int to, int pt, int pr, int cap,
                   int ca, int ep) {
    mv[(*n)++] = MV(from, to, pt, pr, cap, ca, ep);
}

/* caps_only: generate just captures, promotions and en passant (quiescence) */
static int gen_pseudo(const B8 *b, int *mv, int caps_only) {
    int n = 0;
    int me = b->turn, opp = me ^ 1;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int opcol = (me == WHITE) ? BFLAG : WFLAG;
    int push = (me == WHITE) ? 8 : -8;
    int prank = (me == WHITE) ? 7 : 0;
    int drank = (me == WHITE) ? 1 : 6;
    int king = b->king[me];

    for (int s = 0; s < 64; s++) {
        int pc = b->sq[s];
        if (PCOL(pc) != mycol) continue;
        int r = s >> 3, f = s & 7;
        int pt = TypeIdx[pc];

        if (pt == T_PAWN) {
            int rr = r + (me == WHITE ? 1 : -1);
            int to = s + push;
            if (onb(rr, f) && b->sq[to] == EMPTY) {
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
                if (!onb(rr, tf)) continue;
                to = (rr << 3) | tf;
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
                int er = b->ep >> 3, ef = b->ep & 7;
                if (er == rr && (ef == f - 1 || ef == f + 1)) {
                    int cpsq = ((er - (me == WHITE ? 1 : -1)) << 3) | ef;
                    int cpc = b->sq[cpsq];
                    if (cpc && PCOL(cpc) == opcol && PTYPE(cpc) == PAWN)
                        add_mv(mv, &n, s, b->ep, T_PAWN, 0, T_PAWN, 0, 1);
                }
            }
        } else if (pt == T_KNIGHT) {
            static const int kd[8][2] = { { -2, -1 }, { -2, 1 }, { -1, -2 }, { -1, 2 },
                                          { 1, -2 }, { 1, 2 }, { 2, -1 }, { 2, 1 } };
            for (int i = 0; i < 8; i++) {
                int tr = r + kd[i][0], tf = f + kd[i][1];
                if (!onb(tr, tf)) continue;
                int to = (tr << 3) | tf;
                int cap = b->sq[to];
                if (!caps_only ? (!cap || PCOL(cap) == opcol) : (cap && PCOL(cap) == opcol))
                    add_mv(mv, &n, s, to, T_KNIGHT, 0, TypeIdx[cap], 0, 0);
            }
        } else if (pt == T_KING) {
            for (int dr = -1; dr <= 1; dr++)
                for (int df = -1; df <= 1; df++) {
                    if (!dr && !df) continue;
                    int tr = r + dr, tf = f + df;
                    if (!onb(tr, tf)) continue;
                    int to = (tr << 3) | tf;
                    int cap = b->sq[to];
                    if (!caps_only ? (!cap || PCOL(cap) == opcol) : (cap && PCOL(cap) == opcol))
                        add_mv(mv, &n, s, to, T_KING, 0, TypeIdx[cap], 0, 0);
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
                int tr = r + DIR8[i][0], tf = f + DIR8[i][1];
                while (onb(tr, tf)) {
                    int to = (tr << 3) | tf;
                    int cap = b->sq[to];
                    if (!cap) {
                        if (!caps_only)
                            add_mv(mv, &n, s, to, pt, 0, 0, 0, 0);
                    } else {
                        if (PCOL(cap) == opcol)
                            add_mv(mv, &n, s, to, pt, 0, TypeIdx[cap], 0, 0);
                        break;
                    }
                    tr += DIR8[i][0];
                    tf += DIR8[i][1];
                }
            }
        }
    }
    return n;
}

static void b8_make(void *v, int m) {
    B8 *b = v;
    int from = MV_FROM(m), to = MV_TO(m), pt = MV_PTYPE(m);
    int pr = MV_PROMO(m), cap = MV_CAP(m);
    int me = b->turn, opp = me ^ 1;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int opcol = (me == WHITE) ? BFLAG : WFLAG;
    int push = (me == WHITE) ? 8 : -8;
    Undo *u = &b->stack[b->top++];
    u->move = m;
    u->capture = cap ? (EngFlag[cap] | opcol) : 0;
    u->prev_ep = b->ep;
    u->prev_flags = b->flags;

    if (MV_CASTLE(m)) {
        int r = from >> 3, tf = to & 7;
        int rf = (tf == 6) ? 7 : 0, rt = (tf == 6) ? 5 : 3;
        int rs = (r << 3) | rf, rd = (r << 3) | rt;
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
        if (from == 0) b->flags &= ~CASTLE_WQ;
        else if (from == 7) b->flags &= ~CASTLE_WK;
        else if (from == 56) b->flags &= ~CASTLE_BQ;
        else if (from == 63) b->flags &= ~CASTLE_BK;
    }
    if (cap == T_ROOK) {
        if (to == 0) b->flags &= ~CASTLE_WQ;
        else if (to == 7) b->flags &= ~CASTLE_WK;
        else if (to == 56) b->flags &= ~CASTLE_BQ;
        else if (to == 63) b->flags &= ~CASTLE_BK;
    }
    b->ep = (pt == T_PAWN && (to - from) == 2 * push) ? (from + push) : -1;
    b->turn = opp;
}

static void b8_unmake(void *v, int m) {
    B8 *b = v;
    (void)m;
    Undo *u = &b->stack[--b->top];
    int from = MV_FROM(u->move), to = MV_TO(u->move);
    int pt = MV_PTYPE(u->move), pr = MV_PROMO(u->move);
    int me = b->turn ^ 1;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int push = (me == WHITE) ? 8 : -8;

    if (MV_CASTLE(u->move)) {
        int r = from >> 3, tf = to & 7;
        int rf = (tf == 6) ? 7 : 0, rt = (tf == 6) ? 5 : 3;
        b->sq[to] = EMPTY;
        b->sq[(r << 3) | rt] = EMPTY;
        b->sq[from] = KING | mycol;
        b->sq[(r << 3) | rf] = ROOK | mycol;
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

/* legality filter shared by gen_legal and gen_caps (pins / checks / ep) */
static int b8_legal_filter(B8 *b, const int *pseudo, int n, int *mv) {
    int mover = b->turn, opp = mover ^ 1;
    int king = b->king[mover];
    int mycol = (mover == WHITE) ? WFLAG : BFLAG;
    int incheck = attacked(b, king, opp);

    if (incheck) {
        int out = 0;
        for (int i = 0; i < n; i++) {
            b8_make(b, pseudo[i]);
            if (!attacked(b, b->king[mover], opp)) mv[out++] = pseudo[i];
            b8_unmake(b, pseudo[i]);
        }
        return out;
    }

    U64 pin[64];
    memset(pin, 0, sizeof pin);
    int kr = king >> 3, kf = king & 7;
    for (int di = 0; di < 8; di++) {
        int dr = DIR8[di][0], df = DIR8[di][1];
        int tr = kr + dr, tf = kf + df;
        int f1 = -1;
        while (onb(tr, tf)) {
            int sq = (tr << 3) | tf;
            if (b->sq[sq] != EMPTY) { f1 = sq; break; }
            tr += dr; tf += df;
        }
        if (f1 < 0) continue;
        if (PCOL(b->sq[f1]) != mycol || PTYPE(b->sq[f1]) == KING) continue;
        tr = (f1 >> 3) + dr; tf = (f1 & 7) + df;
        int f2 = -1;
        while (onb(tr, tf)) {
            int sq = (tr << 3) | tf;
            if (b->sq[sq] != EMPTY) { f2 = sq; break; }
            tr += dr; tf += df;
        }
        if (f2 < 0) continue;
        if (PCOL(b->sq[f2]) == mycol) continue;
        int t2 = PTYPE(b->sq[f2]);
        int ok = (di < 4) ? (t2 == ROOK || t2 == QUEEN)
                          : (t2 == BISHOP || t2 == QUEEN);
        if (!ok) continue;
        U64 m = 0;
        for (int x = king + 8 * dr + df; x != f2; x += 8 * dr + df) m |= 1ULL << x;
        m |= 1ULL << f2;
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
            b8_make(b, m);
            if (!attacked(b, king, opp)) mv[out++] = m;
            b8_unmake(b, m);
        } else if (pin[from]) {
            if (pin[from] & (1ULL << to)) mv[out++] = m;
        } else {
            mv[out++] = m;
        }
    }
    return out;
}

static int b8_gen_legal(void *v, int *mv) {
    B8 *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 0);
    return b8_legal_filter(b, pseudo, n, mv);
}

/* captures + promotions only, for the quiescence search */
static int b8_gen_caps(void *v, int *mv) {
    B8 *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 1);
    return b8_legal_filter(b, pseudo, n, mv);
}

static U64 b8_perft(void *v, int depth) {
    B8 *b = v;
    if (depth == 0) return 1;
    int mv[MAX_MOVES];
    int n = b8_gen_legal(b, mv);
    if (depth == 1 && g_perft_bulk) return (U64)n;
    U64 nodes = 0;
    for (int i = 0; i < n; i++) {
        b8_make(b, mv[i]);
        nodes += b8_perft(b, depth - 1);
        b8_unmake(b, mv[i]);
    }
    return nodes;
}

static void b8_move_uci(int m, char *buf) {
    move_to_uci8(MV_FROM(m), MV_TO(m), MV_PROMO(m), buf);
}

static int b8_eval(void *v) {
    const B8 *b = v;
    int score = 0;   /* white POV */
    for (int sq = 0; sq < 64; sq++) {
        int pc = b->sq[sq];
        if (!pc || pc == EDGE) continue;
        int t = TypeIdx[pc];
        if (PCOL(pc) == WFLAG) score += PieceValue[t] + PST[t - 1][sq];
        else                   score -= PieceValue[t] + PST[t - 1][sq ^ 56];
    }
    return (b->turn == WHITE) ? score : -score;
}

static int b8_in_check(void *v) {
    const B8 *b = v;
    return attacked(b, b->king[b->turn], b->turn ^ 1);
}

static U64 b8_mobility(void *v, int color) {
    B8 *b = v;
    int save = b->turn;
    b->turn = color;
    int mv[MAX_MOVES];
    int n = b8_gen_legal(b, mv);
    b->turn = save;
    U64 atk = 0;
    for (int i = 0; i < n; i++) atk |= 1ULL << MV_TO(mv[i]);
    return port_popcountll(atk);
}

const Engine engine_8x8 = {
    "8x8 Mailbox (square centric)",
    sizeof(B8), b8_init, b8_from_fen, b8_gen_legal, b8_mobility,
    b8_make, b8_unmake, b8_perft, b8_move_uci, b8_eval, b8_in_check,
    b8_gen_caps
};
