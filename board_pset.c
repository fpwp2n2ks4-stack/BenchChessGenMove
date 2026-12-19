#include "eng.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Piece-Sets.  Fixed slots per side:                                  */
/*   0 king, 1 queen, 2-3 rooks, 4-5 bishops, 6-7 knights, 8-15 pawns  */
/*   occ[side] is a bitmask of occupied slots.                         */
/* Iteration is done with port_ctz over the set bits.             */
/* Coordinates are 8x8 (square = rank*8 + file).                       */
/* ------------------------------------------------------------------ */

#define PSS 16

typedef struct {
    int ptype[2][PSS];
    int plist[2][PSS];
    uint32_t occ[2];
    int sb[64];             /* derived mirror, EMPTY or piece code */
    int king[2];
    int turn, flags, ep;
    Undo stack[512];
    int top;
} PS;

static const int DIR8[8][2] = {
    { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
    { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
};

static int grp_first[8];
static int grp_last[8];

static void ps_init(void *v) {
    static int done = 0;
    if (!done) {
        done = 1;
        grp_first[T_KING] = 0;   grp_last[T_KING] = 0;
        grp_first[T_QUEEN] = 1;  grp_last[T_QUEEN] = 1;
        grp_first[T_ROOK] = 2;   grp_last[T_ROOK] = 3;
        grp_first[T_BISHOP] = 4; grp_last[T_BISHOP] = 5;
        grp_first[T_KNIGHT] = 6; grp_last[T_KNIGHT] = 7;
        grp_first[T_PAWN] = 8;   grp_last[T_PAWN] = 15;
    }
    PS *b = v;
    memset(b, 0, sizeof *b);
    for (int i = 0; i < 64; i++) b->sb[i] = EMPTY;
    b->king[0] = b->king[1] = -1;
    b->ep = -1;
}

/* first free slot of the group for piece-type index t */
static int free_slot(const PS *b, int side, int t) {
    for (int i = grp_first[t]; i <= grp_last[t]; i++)
        if (!(b->occ[side] & (1u << i))) return i;
    return -1;
}

/* any free slot: a promoted piece can coexist with the original of its
   type, so the fixed per-type groups can run out; slot placement is
   irrelevant to gen/find_slot which scan occ by square. */
static int free_any(const PS *b, int side) {
    uint32_t used = b->occ[side];
    if (used == 0xFFFFu) return -1;
    return port_ctz(~used & 0xFFFFu);
}

static void ps_add(PS *b, int sq, int pc) {
    int side = (PCOL(pc) == WFLAG) ? WHITE : BLACK;
    int t = TypeIdx[pc];
    int slot = free_slot(b, side, t);
    b->plist[side][slot] = sq;
    b->ptype[side][slot] = pc;
    b->occ[side] |= 1u << slot;
    b->sb[sq] = pc;
    if (t == T_KING) b->king[side] = sq;
}

static int ps_from_fen(void *v, const char *fen) {
    Fen8 f8;
    if (!fen_parse(fen, &f8)) return 0;
    ps_init(v);
    PS *b = v;
    for (int i = 0; i < 64; i++)
        if (f8.sq[i]) ps_add(b, i, f8.sq[i]);
    b->turn = f8.turn;
    b->flags = f8.flags;
    b->ep = f8.ep;
    return 1;
}

static int find_slot(const PS *b, int side, int sq) {
    uint32_t m = b->occ[side];
    while (m) {
        int i = port_ctz(m);
        if (b->plist[side][i] == sq) return i;
        m &= m - 1;
    }
    return -1;
}

/* remove the piece of `side` on `sq`; clears its slot */
static void ps_remove(PS *b, int side, int sq) {
    int slot = find_slot(b, side, sq);
    b->occ[side] &= ~(1u << slot);
    b->sb[sq] = EMPTY;
}

static int attacked(const PS *b, int sq, int c) {
    uint32_t m = b->occ[c];
    while (m) {
        int i = port_ctz(m);
        m &= m - 1;
        int psq = b->plist[c][i];
        int pc = b->ptype[c][i];
        if (psq == sq) continue;   /* a piece does not attack its own square */
        int t = PTYPE(pc);
        int dr = (psq >> 3) - (sq >> 3);
        int df = (psq & 7) - (sq & 7);

        if (t == PAWN) {
            if (c == WHITE) { if (dr == -1 && (df == 1 || df == -1)) return 1; }
            else            { if (dr == 1 && (df == 1 || df == -1)) return 1; }
            continue;
        }
        if (t == KNIGHT) {
            if ((dr == 2 && (df == 1 || df == -1)) || (dr == 1 && (df == 2 || df == -2))
                || (dr == -1 && (df == 2 || df == -2)) || (dr == -2 && (df == 1 || df == -1)))
                return 1;
            continue;
        }
        if (t == KING) {
            if ((dr >= -1 && dr <= 1) && (df >= -1 && df <= 1) && (dr || df)) return 1;
            continue;
        }

        int isR = (t == ROOK || t == QUEEN);
        int isB = (t == BISHOP || t == QUEEN);
        int sr = (dr == 0) ? 0 : (dr > 0 ? 1 : -1);
        int sf = (df == 0) ? 0 : (df > 0 ? 1 : -1);
        int ok = 0;
        if (isR && (dr == 0 || df == 0)) ok = 1;
        if (isB && dr != 0 && (dr == df || dr == -df)) ok = 1;
        if (!ok) continue;
        int blocked = 0;
        for (int r = (sq >> 3) + sr, f = (sq & 7) + sf; r != (psq >> 3) || f != (psq & 7); r += sr, f += sf) {
            if (b->sb[(r << 3) | f]) { blocked = 1; break; }
        }
        if (!blocked) return 1;
    }
    return 0;
}

static void add_mv(int *mv, int *n, int from, int to, int pt, int pr, int cap,
                   int ca, int ep) {
    mv[(*n)++] = MV(from, to, pt, pr, cap, ca, ep);
}

/* caps_only: generate just captures, promotions and en passant (quiescence) */
static int gen_pseudo(const PS *b, int *mv, int caps_only) {
    int n = 0;
    int me = b->turn, opp = me ^ 1;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int opcol = (me == WHITE) ? BFLAG : WFLAG;
    int push = (me == WHITE) ? 8 : -8;
    int prank = (me == WHITE) ? 7 : 0;
    int drank = (me == WHITE) ? 1 : 6;
    int king = b->king[me];

    for (int i = 0; i < 16; i++) {
        if (!(b->occ[me] & (1u << i))) continue;
        int s = b->plist[me][i];
        int pc = b->ptype[me][i];
        int r = s >> 3, f = s & 7;
        int pt = TypeIdx[pc];

        if (pt == T_PAWN) {
            int rr = r + (me == WHITE ? 1 : -1);
            int to = s + push;
            if (b->sb[to] == EMPTY) {
                if (rr == prank) {
                    add_mv(mv, &n, s, to, T_PAWN, T_QUEEN, 0, 0, 0);
                    add_mv(mv, &n, s, to, T_PAWN, T_KNIGHT, 0, 0, 0);
                    add_mv(mv, &n, s, to, T_PAWN, T_ROOK, 0, 0, 0);
                    add_mv(mv, &n, s, to, T_PAWN, T_BISHOP, 0, 0, 0);
                } else if (!caps_only) {
                    add_mv(mv, &n, s, to, T_PAWN, 0, 0, 0, 0);
                }
                if (!caps_only && r == drank && b->sb[to + push] == EMPTY)
                    add_mv(mv, &n, s, to + push, T_PAWN, 0, 0, 0, 0);
            }
            for (int df = -1; df <= 1; df += 2) {
                int tf = f + df;
                if (tf < 0 || tf > 7) continue;
                to = (rr << 3) | tf;
                int cap = b->sb[to];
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
                    int cpc = b->sb[cpsq];
                    if (cpc && PCOL(cpc) == opcol && PTYPE(cpc) == PAWN)
                        add_mv(mv, &n, s, b->ep, T_PAWN, 0, T_PAWN, 0, 1);
                }
            }
        } else if (pt == T_KNIGHT) {
            static const int kd[8][2] = { { -2, -1 }, { -2, 1 }, { -1, -2 }, { -1, 2 },
                                          { 1, -2 }, { 1, 2 }, { 2, -1 }, { 2, 1 } };
            for (int j = 0; j < 8; j++) {
                int tr = r + kd[j][0], tf = f + kd[j][1];
                if (tr < 0 || tr > 7 || tf < 0 || tf > 7) continue;
                int to = (tr << 3) | tf;
                int cap = b->sb[to];
                if (!caps_only ? (!cap || PCOL(cap) == opcol) : (cap && PCOL(cap) == opcol))
                    add_mv(mv, &n, s, to, T_KNIGHT, 0, cap ? TypeIdx[cap] : 0, 0, 0);
            }
        } else if (pt == T_KING) {
            for (int dr = -1; dr <= 1; dr++)
                for (int df = -1; df <= 1; df++) {
                    if (!dr && !df) continue;
                    int tr = r + dr, tf = f + df;
                    if (tr < 0 || tr > 7 || tf < 0 || tf > 7) continue;
                    int to = (tr << 3) | tf;
                    int cap = b->sb[to];
                    if (!caps_only ? (!cap || PCOL(cap) == opcol) : (cap && PCOL(cap) == opcol))
                        add_mv(mv, &n, s, to, T_KING, 0, cap ? TypeIdx[cap] : 0, 0, 0);
                }
            if (!caps_only && !attacked(b, king, opp)) {
                if (b->flags & (me == WHITE ? CASTLE_WK : CASTLE_BK)) {
                    if (b->sb[s + 1] == EMPTY && b->sb[s + 2] == EMPTY
                        && PCOL(b->sb[s + 3]) == mycol && PTYPE(b->sb[s + 3]) == ROOK
                        && !attacked(b, s + 1, opp) && !attacked(b, s + 2, opp))
                        add_mv(mv, &n, s, s + 2, T_KING, 0, 0, 1, 0);
                }
                if (b->flags & (me == WHITE ? CASTLE_WQ : CASTLE_BQ)) {
                    if (b->sb[s - 1] == EMPTY && b->sb[s - 2] == EMPTY
                        && b->sb[s - 3] == EMPTY
                        && PCOL(b->sb[s - 4]) == mycol && PTYPE(b->sb[s - 4]) == ROOK
                        && !attacked(b, s - 1, opp) && !attacked(b, s - 2, opp))
                        add_mv(mv, &n, s, s - 2, T_KING, 0, 0, 1, 0);
                }
            }
        } else {
            int st = (pt == T_BISHOP) ? 4 : 0;
            int nd = (pt == T_QUEEN) ? 8 : 4;
            for (int j = st; j < st + nd; j++) {
                int tr = r + DIR8[j][0], tf = f + DIR8[j][1];
                while (tr >= 0 && tr <= 7 && tf >= 0 && tf <= 7) {
                    int to = (tr << 3) | tf;
                    int cap = b->sb[to];
                    if (!cap) {
                        if (!caps_only)
                            add_mv(mv, &n, s, to, pt, 0, 0, 0, 0);
                    } else {
                        if (PCOL(cap) == opcol)
                            add_mv(mv, &n, s, to, pt, 0, TypeIdx[cap], 0, 0);
                        break;
                    }
                    tr += DIR8[j][0];
                    tf += DIR8[j][1];
                }
            }
        }
    }
    return n;
}

static void ps_make(void *v, int m) {
    PS *b = v;
    int from = MV_FROM(m), to = MV_TO(m), pt = MV_PTYPE(m);
    int pr = MV_PROMO(m), cap = MV_CAP(m);
    int me = b->turn, opp = me ^ 1;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int opcol = (me == WHITE) ? BFLAG : WFLAG;
    int push = (me == WHITE) ? 8 : -8;
    Undo *u = &b->stack[b->top++];
    u->move = m;
    u->prev_ep = b->ep;
    u->prev_flags = b->flags;

    if (MV_CASTLE(m)) {
        int r = from >> 3, tf = to & 7;
        int rf = (tf == 6) ? 7 : 0, rt = (tf == 6) ? 5 : 3;
        int rs = (r << 3) | rf, rd = (r << 3) | rt;
        int kslot = find_slot(b, me, from);
        int rslot = find_slot(b, me, rs);
        b->plist[me][kslot] = to;
        b->plist[me][rslot] = rd;
        b->sb[from] = EMPTY;
        b->sb[rs] = EMPTY;
        b->sb[to] = KING | mycol;
        b->sb[rd] = ROOK | mycol;
        b->king[me] = to;
        u->capture = 0;
    } else {
        if (MV_EP(m)) {
            int csq = to - push;
            ps_remove(b, opp, csq);
            u->capture = PAWN | opcol;
        } else if (cap) {
            ps_remove(b, opp, to);
            u->capture = EngFlag[cap] | opcol;
        } else {
            u->capture = 0;
        }
        int slot = find_slot(b, me, from);
        b->plist[me][slot] = to;
        b->sb[from] = EMPTY;
        b->sb[to] = pr ? (EngFlag[pr] | mycol) : (EngFlag[pt] | mycol);
        b->ptype[me][slot] = b->sb[to];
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

static void ps_unmake(void *v, int m) {
    PS *b = v;
    (void)m;
    Undo *u = &b->stack[--b->top];
    int from = MV_FROM(u->move), to = MV_TO(u->move);
    int pt = MV_PTYPE(u->move), pr = MV_PROMO(u->move);
    int me = b->turn ^ 1, opp = b->turn;
    int mycol = (me == WHITE) ? WFLAG : BFLAG;
    int push = (me == WHITE) ? 8 : -8;

    if (MV_CASTLE(u->move)) {
        int r = from >> 3, tf = to & 7;
        int rf = (tf == 6) ? 7 : 0, rt = (tf == 6) ? 5 : 3;
        int rs = (r << 3) | rf, rd = (r << 3) | rt;
        int kslot = find_slot(b, me, to);
        int rslot = find_slot(b, me, rd);
        b->plist[me][kslot] = from;
        b->plist[me][rslot] = rs;
        b->sb[to] = EMPTY;
        b->sb[rd] = EMPTY;
        b->sb[from] = KING | mycol;
        b->sb[rs] = ROOK | mycol;
        b->king[me] = from;
    } else {
        int slot = find_slot(b, me, to);
        b->plist[me][slot] = from;
        b->sb[to] = EMPTY;
        b->sb[from] = pr ? (PAWN | mycol) : (EngFlag[pt] | mycol);
        b->ptype[me][slot] = b->sb[from];
        if (pt == T_KING) b->king[me] = from;

        if (MV_EP(u->move)) {
            int csq = to - push;
            int code = (me == WHITE) ? BP : WP;
            int slot2 = free_any(b, opp);
            b->plist[opp][slot2] = csq;
            b->ptype[opp][slot2] = code;
            b->occ[opp] |= 1u << slot2;
            b->sb[csq] = code;
        } else if (u->capture) {
            int code = u->capture;
            int slot2 = free_any(b, opp);
            b->plist[opp][slot2] = to;
            b->ptype[opp][slot2] = code;
            b->occ[opp] |= 1u << slot2;
            b->sb[to] = code;
        }
    }
    b->ep = u->prev_ep;
    b->flags = u->prev_flags;
    b->turn = me;
}

static int ps_legal_filter(PS *b, const int *pseudo, int n, int *mv) {
    int mover = b->turn, opp = mover ^ 1;
    int king = b->king[mover];
    int mycol = (mover == WHITE) ? WFLAG : BFLAG;
    int incheck = attacked(b, king, opp);

    if (incheck) {
        int out = 0;
        for (int i = 0; i < n; i++) {
            ps_make(b, pseudo[i]);
            if (!attacked(b, b->king[mover], opp)) mv[out++] = pseudo[i];
            ps_unmake(b, pseudo[i]);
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
        while (tr >= 0 && tr <= 7 && tf >= 0 && tf <= 7) {
            int sq = (tr << 3) | tf;
            if (b->sb[sq] != EMPTY) { f1 = sq; break; }
            tr += dr; tf += df;
        }
        if (f1 < 0) continue;
        if (PCOL(b->sb[f1]) != mycol || PTYPE(b->sb[f1]) == KING) continue;
        tr = (f1 >> 3) + dr; tf = (f1 & 7) + df;
        int f2 = -1;
        while (tr >= 0 && tr <= 7 && tf >= 0 && tf <= 7) {
            int sq = (tr << 3) | tf;
            if (b->sb[sq] != EMPTY) { f2 = sq; break; }
            tr += dr; tf += df;
        }
        if (f2 < 0) continue;
        if (PCOL(b->sb[f2]) == mycol) continue;
        int t2 = PTYPE(b->sb[f2]);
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
            ps_make(b, m);
            if (!attacked(b, king, opp)) mv[out++] = m;
            ps_unmake(b, m);
        } else if (pin[from]) {
            if (pin[from] & (1ULL << to)) mv[out++] = m;
        } else {
            mv[out++] = m;
        }
    }
    return out;
}

static int ps_gen_legal(void *v, int *mv) {
    PS *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 0);
    return ps_legal_filter(b, pseudo, n, mv);
}

/* captures + promotions only, for the quiescence search */
static int ps_gen_caps(void *v, int *mv) {
    PS *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 1);
    return ps_legal_filter(b, pseudo, n, mv);
}

static U64 ps_perft(void *v, int depth) {
    PS *b = v;
    if (depth == 0) return 1;
    int mv[MAX_MOVES];
    int n = ps_gen_legal(b, mv);
    if (depth == 1 && g_perft_bulk) return (U64)n;
    U64 nodes = 0;
    for (int i = 0; i < n; i++) {
        ps_make(b, mv[i]);
        nodes += ps_perft(b, depth - 1);
        ps_unmake(b, mv[i]);
    }
    return nodes;
}

static void ps_move_uci(int m, char *buf) {
    move_to_uci8(MV_FROM(m), MV_TO(m), MV_PROMO(m), buf);
}

static U64 ps_mobility(void *v, int color) {
    PS *b = v;
    int save = b->turn;
    b->turn = color;
    int mv[MAX_MOVES];
    int n = ps_gen_legal(b, mv);
    b->turn = save;
    U64 atk = 0;
    for (int i = 0; i < n; i++) atk |= 1ULL << MV_TO(mv[i]);
    return port_popcountll(atk);
}

static int ps_eval(void *v) {
    const PS *b = v;
    int score = 0;
    for (int side = 0; side < 2; side++) {
        uint32_t m = b->occ[side];
        while (m) {
            int i = port_ctz(m);
            m &= m - 1;
            int sq = b->plist[side][i];
            int t = TypeIdx[b->ptype[side][i]];
            int psq = (side == BLACK) ? (sq ^ 56) : sq;
            int val = PieceValue[t] + PST[t - 1][psq];
            score += (side == WHITE) ? val : -val;
        }
    }
    return (b->turn == WHITE) ? score : -score;
}

static int ps_in_check(void *v) {
    const PS *b = v;
    return attacked(b, b->king[b->turn], b->turn ^ 1);
}

const Engine engine_pset = {
    "Piece-Sets",
    sizeof(PS), ps_init, ps_from_fen, ps_gen_legal, ps_mobility,
    ps_make, ps_unmake, ps_perft, ps_move_uci, ps_eval, ps_in_check,
    ps_gen_caps
};
