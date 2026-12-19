#include "eng.h"

#include <string.h>

typedef unsigned char U8;

/* ------------------------------------------------------------------ */
/* Hyperbola RBIT: no rotated occupancy at all.  Every line family      */
/* (rank, file, both diagonals) is answered by Hyperbola Quintessence   */
/* on the raw occupancy, using the ARM64 rbit instruction as the mirror.*/
/* make/unmake touch occupancy only, exactly like quad-bitboards.       */
/* The QBB-derived legality filter is unchanged.                        */
/* Coordinates are 8x8; bitboard bit 0 = a1.                           */
/* ------------------------------------------------------------------ */

typedef struct {
    U64 by[2][6];    /* bitboards: 0 pawn, 1 knight, 2 bishop, 3 rook, 4 queen, 5 king */
    U64 occ;
    U64 colorOcc[2]; /* union of each side's pieces, updated incrementally */
    int piece_at[64];   /* square -> type index (T_PAWN..T_KING), 0 = empty */
    int turn, flags, ep;   /* ep: 8x8 square or -1 */
    Undo stack[512];
    int top;
} RA;

enum { DIR_RANK, DIR_FILE, DIR_DIAG, DIR_ANTI };

static U64 knight_att[64], king_att[64], pawn_att[2][64];
static U64 rankMask[64], fileMask[64], diagMask[64], antiMask[64];
static U64 sqBB[64];   /* per-square masks */

static int ln[4][64][8];          /* canonical line square lists, -1 = off board */

static void build_tables(void) {
    for (int sq = 0; sq < 64; sq++) {
        int r = sq >> 3, f = sq & 7;

        sqBB[sq]  = 1ULL << sq;

        for (int i = 0; i < 8; i++) ln[DIR_RANK][sq][i] = r * 8 + i;
        for (int i = 0; i < 8; i++) ln[DIR_FILE][sq][i] = (7 - i) * 8 + f;
        for (int i = 0; i < 8; i++) {
            int rr = r - f + i, ff = i;
            ln[DIR_DIAG][sq][i] = (rr >= 0 && rr <= 7 && ff >= 0 && ff <= 7) ? rr * 8 + ff : -1;
        }
        for (int i = 0; i < 8; i++) {
            int rr = r + f - i, ff = i;
            ln[DIR_ANTI][sq][i] = (rr >= 0 && rr <= 7 && ff >= 0 && ff <= 7) ? rr * 8 + ff : -1;
        }

        for (int i = 0; i < 8; i++) {
            static const int kd[8][2] = { { -2, -1 }, { -2, 1 }, { -1, -2 }, { -1, 2 },
                                          { 1, -2 }, { 1, 2 }, { 2, -1 }, { 2, 1 } };
            int tr = r + kd[i][0], tf = f + kd[i][1];
            if (tr >= 0 && tr <= 7 && tf >= 0 && tf <= 7)
                knight_att[sq] |= 1ULL << (tr * 8 + tf);
        }
        for (int dr = -1; dr <= 1; dr++)
            for (int df = -1; df <= 1; df++) {
                if (!dr && !df) continue;
                int tr = r + dr, tf = f + df;
                if (tr >= 0 && tr <= 7 && tf >= 0 && tf <= 7)
                    king_att[sq] |= 1ULL << (tr * 8 + tf);
            }
        for (int df = -1; df <= 1; df += 2) {
            if (f + df >= 0 && f + df <= 7) {
                if (r + 1 <= 7) pawn_att[WHITE][sq] |= 1ULL << ((r + 1) * 8 + (f + df));
                if (r - 1 >= 0) pawn_att[BLACK][sq] |= 1ULL << ((r - 1) * 8 + (f + df));
            }
        }
    }

    /* full line masks for the hyperbola lookups */
    for (int sq = 0; sq < 64; sq++) {
        for (int i = 0; i < 8; i++) {
            int q = ln[DIR_RANK][sq][i];
            if (q >= 0) rankMask[sq] |= 1ULL << q;
            q = ln[DIR_FILE][sq][i];
            if (q >= 0) fileMask[sq] |= 1ULL << q;
            q = ln[DIR_DIAG][sq][i];
            if (q >= 0) diagMask[sq] |= 1ULL << q;
            q = ln[DIR_ANTI][sq][i];
            if (q >= 0) antiMask[sq] |= 1ULL << q;
        }
    }
}

/* ---- occupancy management ---------------------------------------- */

/* XOR the set of squares whose occupancy toggles; the rotated board
   follows through the per-square rotated masks. */
static inline void ra_flip(RA *b, U64 x) {
    b->occ ^= x;
}

static void ra_occ(RA *b) {
    b->colorOcc[0] = b->colorOcc[1] = 0;
    for (int i = 0; i < 6; i++) {
        b->colorOcc[0] |= b->by[0][i];
        b->colorOcc[1] |= b->by[1][i];
    }
    b->occ = b->colorOcc[0] | b->colorOcc[1];
}

/* ---- sliding attacks ---------------------------------------------- */

static inline U64 line_hyp(U64 occ, U64 mask, int sq) {
    U64 o = occ & mask;
    U64 fwd = o - (2ULL << sq);
    U64 bwd = port_bitreverse64(port_bitreverse64(o) - (2ULL << (63 - sq)));
    return (fwd ^ bwd) & mask;
}
static inline U64 rank_att(const RA *b, int sq) {
    return line_hyp(b->occ, rankMask[sq], sq);
}
static inline U64 file_att(const RA *b, int sq) {
    return line_hyp(b->occ, fileMask[sq], sq);
}
static inline U64 diag_att(const RA *b, int sq) {
    return line_hyp(b->occ, diagMask[sq], sq);
}
static inline U64 anti_att(const RA *b, int sq) {
    return line_hyp(b->occ, antiMask[sq], sq);
}
static inline U64 rook_att(const RA *b, int sq) { return rank_att(b, sq) | file_att(b, sq); }
static inline U64 bishop_att(const RA *b, int sq) { return diag_att(b, sq) | anti_att(b, sq); }

/* union of all attacks of a side's sliders, computed once per node */
static U64 rook_set(const RA *b, int c) {
    U64 m = b->by[c][T_ROOK - 1] | b->by[c][T_QUEEN - 1], r = 0;
    while (m) {
        int s = port_ctzll(m);
        m &= m - 1;
        r |= rook_att(b, s);
    }
    return r;
}
static U64 bishop_set(const RA *b, int c) {
    U64 m = b->by[c][T_BISHOP - 1] | b->by[c][T_QUEEN - 1], r = 0;
    while (m) {
        int s = port_ctzll(m);
        m &= m - 1;
        r |= bishop_att(b, s);
    }
    return r;
}

/* ------------------------------------------------------------------ */

static void ra_init(void *v) {
    static int built = 0;
    if (!built) {
        built = 1;
        build_tables();
    }
    RA *b = v;
    memset(b, 0, sizeof *b);
    b->ep = -1;
}

static int ra_from_fen(void *v, const char *fen) {
    Fen8 f8;
    if (!fen_parse(fen, &f8)) return 0;
    ra_init(v);
    RA *b = v;
    for (int i = 0; i < 64; i++) {
        int pc = f8.sq[i];
        if (!pc) continue;
        int side = (PCOL(pc) == WFLAG) ? WHITE : BLACK;
        int t = TypeIdx[pc];
        b->by[side][t - 1] |= 1ULL << i;
        b->piece_at[i] = t;
    }
    ra_occ(b);
    b->turn = f8.turn;
    b->flags = f8.flags;
    b->ep = f8.ep;
    return 1;
}

static int attacked_cached(const RA *b, int sq, int c, U64 rSet, U64 bSet) {
    if (c == WHITE) {
        if ((sq & 7) != 0 && sq >= 9 && (b->by[WHITE][0] & (1ULL << (sq - 9)))) return 1;
        if ((sq & 7) != 7 && sq >= 7 && (b->by[WHITE][0] & (1ULL << (sq - 7)))) return 1;
    } else {
        if ((sq & 7) != 0 && sq <= 54 && (b->by[BLACK][0] & (1ULL << (sq + 7)))) return 1;
        if ((sq & 7) != 7 && sq <= 56 && (b->by[BLACK][0] & (1ULL << (sq + 9)))) return 1;
    }
    if (knight_att[sq] & b->by[c][T_KNIGHT - 1]) return 1;
    if (king_att[sq] & b->by[c][T_KING - 1]) return 1;
    if (rSet & (1ULL << sq)) return 1;
    if (bSet & (1ULL << sq)) return 1;
    return 0;
}

static int attacked(const RA *b, int sq, int c) {
    return attacked_cached(b, sq, c, rook_set(b, c), bishop_set(b, c));
}

static int cap_type(const RA *b, int opp, int sq) {
    (void)opp;
    return b->piece_at[sq];
}

static void add_mv(int *mv, int *n, int from, int to, int pt, int pr, int cap,
                   int ca, int ep) {
    mv[(*n)++] = MV(from, to, pt, pr, cap, ca, ep);
}

/* caps_only: generate just captures, promotions and en passant (quiescence) */
static int gen_pseudo(const RA *b, int *mv, int caps_only, U64 oppRSet, U64 oppBSet) {
    int n = 0;
    int me = b->turn, opp = me ^ 1;
    int push = (me == WHITE) ? 8 : -8;
    int prank = (me == WHITE) ? 7 : 0;
    int drank = (me == WHITE) ? 1 : 6;
    U64 own = b->colorOcc[me], their = b->colorOcc[opp];
    U64 occ = b->occ;
    int king = port_ctzll(b->by[me][5]);

    /* pawns */
    U64 pawns = b->by[me][0];
    while (pawns) {
        int s = port_ctzll(pawns);
        pawns &= pawns - 1;
        int r = s >> 3, f = s & 7;
        int rr = r + (me == WHITE ? 1 : -1);
        int to = s + push;
        if (to >= 0 && to < 64 && !(occ & (1ULL << to))) {
            if (rr == prank) {
                add_mv(mv, &n, s, to, T_PAWN, T_QUEEN, 0, 0, 0);
                add_mv(mv, &n, s, to, T_PAWN, T_KNIGHT, 0, 0, 0);
                add_mv(mv, &n, s, to, T_PAWN, T_ROOK, 0, 0, 0);
                add_mv(mv, &n, s, to, T_PAWN, T_BISHOP, 0, 0, 0);
            } else if (!caps_only) {
                add_mv(mv, &n, s, to, T_PAWN, 0, 0, 0, 0);
                if (!caps_only && r == drank && !(occ & (1ULL << (to + push))))
                    add_mv(mv, &n, s, to + push, T_PAWN, 0, 0, 0, 0);
            }
        }
        U64 caps = pawn_att[me][s] & their;
        while (caps) {
            int to2 = port_ctzll(caps);
            caps &= caps - 1;
            int ct = cap_type(b, opp, to2);
            if (rr == prank) {
                add_mv(mv, &n, s, to2, T_PAWN, T_QUEEN, ct, 0, 0);
                add_mv(mv, &n, s, to2, T_PAWN, T_KNIGHT, ct, 0, 0);
                add_mv(mv, &n, s, to2, T_PAWN, T_ROOK, ct, 0, 0);
                add_mv(mv, &n, s, to2, T_PAWN, T_BISHOP, ct, 0, 0);
            } else {
                add_mv(mv, &n, s, to2, T_PAWN, 0, ct, 0, 0);
            }
        }
        if (b->ep != -1) {
            int er = b->ep >> 3;
            if (er == rr && ((b->ep & 7) == f - 1 || (b->ep & 7) == f + 1)) {
                int cpsq = b->ep - push;
                if (b->by[opp][0] & (1ULL << cpsq))
                    add_mv(mv, &n, s, b->ep, T_PAWN, 0, T_PAWN, 0, 1);
            }
        }
    }

    /* knights */
    U64 ns = b->by[me][T_KNIGHT - 1];
    while (ns) {
        int s = port_ctzll(ns);
        ns &= ns - 1;
        U64 tgt = knight_att[s] & (caps_only ? their : ~own);
        while (tgt) {
            int to = port_ctzll(tgt);
            tgt &= tgt - 1;
            int ct = (occ & (1ULL << to)) ? cap_type(b, opp, to) : 0;
            add_mv(mv, &n, s, to, T_KNIGHT, 0, ct, 0, 0);
        }
    }

    /* king */
    {
        int s = king;
        U64 tgt = king_att[s] & (caps_only ? their : ~own);
        while (tgt) {
            int to = port_ctzll(tgt);
            tgt &= tgt - 1;
            int ct = (occ & (1ULL << to)) ? cap_type(b, opp, to) : 0;
            add_mv(mv, &n, s, to, T_KING, 0, ct, 0, 0);
        }
        if (!caps_only && !attacked_cached(b, king, opp, oppRSet, oppBSet)) {
            if (b->flags & (me == WHITE ? CASTLE_WK : CASTLE_BK)) {
                if (!(occ & ((1ULL << (s + 1)) | (1ULL << (s + 2))))
                    && (b->by[me][3] & (1ULL << (s + 3)))
                    && !attacked_cached(b, s + 1, opp, oppRSet, oppBSet)
                    && !attacked_cached(b, s + 2, opp, oppRSet, oppBSet))
                    add_mv(mv, &n, s, s + 2, T_KING, 0, 0, 1, 0);
            }
            if (b->flags & (me == WHITE ? CASTLE_WQ : CASTLE_BQ)) {
                if (!(occ & ((1ULL << (s - 1)) | (1ULL << (s - 2)) | (1ULL << (s - 3))))
                    && (b->by[me][3] & (1ULL << (s - 4)))
                    && !attacked_cached(b, s - 1, opp, oppRSet, oppBSet)
                    && !attacked_cached(b, s - 2, opp, oppRSet, oppBSet))
                    add_mv(mv, &n, s, s - 2, T_KING, 0, 0, 1, 0);
            }
        }
    }

    /* rooks */
    U64 rs = b->by[me][3];
    while (rs) {
        int s = port_ctzll(rs);
        rs &= rs - 1;
        U64 tgt = rook_att(b, s) & (caps_only ? their : ~own);
        while (tgt) {
            int to = port_ctzll(tgt);
            tgt &= tgt - 1;
            int ct = (occ & (1ULL << to)) ? cap_type(b, opp, to) : 0;
            add_mv(mv, &n, s, to, T_ROOK, 0, ct, 0, 0);
        }
    }

    /* bishops */
    U64 bs = b->by[me][T_BISHOP - 1];
    while (bs) {
        int s = port_ctzll(bs);
        bs &= bs - 1;
        U64 tgt = bishop_att(b, s) & (caps_only ? their : ~own);
        while (tgt) {
            int to = port_ctzll(tgt);
            tgt &= tgt - 1;
            int ct = (occ & (1ULL << to)) ? cap_type(b, opp, to) : 0;
            add_mv(mv, &n, s, to, T_BISHOP, 0, ct, 0, 0);
        }
    }

    /* queens */
    U64 qs = b->by[me][4];
    while (qs) {
        int s = port_ctzll(qs);
        qs &= qs - 1;
        U64 tgt = (rook_att(b, s) | bishop_att(b, s)) & (caps_only ? their : ~own);
        while (tgt) {
            int to = port_ctzll(tgt);
            tgt &= tgt - 1;
            int ct = (occ & (1ULL << to)) ? cap_type(b, opp, to) : 0;
            add_mv(mv, &n, s, to, T_QUEEN, 0, ct, 0, 0);
        }
    }

    return n;
}

static void ra_make(void *v, int m) {
    RA *b = v;
    int from = MV_FROM(m), to = MV_TO(m), pt = MV_PTYPE(m);
    int pr = MV_PROMO(m), cap = MV_CAP(m);
    int me = b->turn, opp = me ^ 1;
    int push = (me == WHITE) ? 8 : -8;
    Undo *u = &b->stack[b->top++];
    u->move = m;
    u->prev_ep = b->ep;
    u->prev_flags = b->flags;
    u->capture = cap ? (EngFlag[cap] | ((me == WHITE) ? BFLAG : WFLAG)) : 0;

    U64 fromBB = 1ULL << from, toBB = 1ULL << to;
    U64 flip, ownFlip, oppFlip = 0;

    if (MV_CASTLE(m)) {
        int r = from >> 3;
        int rf, rt;
        if ((to & 7) == 6) { rf = r * 8 + 7; rt = r * 8 + 5; }
        else               { rf = r * 8 + 0; rt = r * 8 + 3; }
        U64 rFromBB = 1ULL << rf, rToBB = 1ULL << rt;
        b->by[me][5] = (b->by[me][5] & ~fromBB) | toBB;
        b->by[me][3] = (b->by[me][3] & ~rFromBB) | rToBB;
        b->piece_at[from] = 0;
        b->piece_at[to] = T_KING;
        b->piece_at[rf] = 0;
        b->piece_at[rt] = T_ROOK;
        flip = ownFlip = fromBB | toBB | rFromBB | rToBB;
    } else {
        if (MV_EP(m)) {
            int cpsq = to - push;
            U64 cBB = 1ULL << cpsq;
            b->by[opp][0] &= ~cBB;
            b->piece_at[cpsq] = 0;
            flip = fromBB | toBB | cBB;
            ownFlip = fromBB | toBB;
            oppFlip = cBB;
        } else if (cap) {
            b->by[opp][cap - 1] &= ~toBB;
            flip = fromBB;              /* destination stays occupied */
            ownFlip = fromBB | toBB;
            oppFlip = toBB;
        } else {
            flip = ownFlip = fromBB | toBB;
        }
        if (pr) {
            b->by[me][0] &= ~fromBB;
            b->by[me][pr - 1] |= toBB;
            b->piece_at[to] = pr;
        } else {
            b->by[me][pt - 1] = (b->by[me][pt - 1] & ~fromBB) | toBB;
            b->piece_at[to] = pt;
        }
        b->piece_at[from] = 0;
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

    ra_flip(b, flip);
    b->colorOcc[me] ^= ownFlip;
    b->colorOcc[opp] ^= oppFlip;
    b->turn = opp;
}

static void ra_unmake(void *v, int m) {
    RA *b = v;
    (void)m;
    Undo *u = &b->stack[--b->top];
    int from = MV_FROM(u->move), to = MV_TO(u->move);
    int pt = MV_PTYPE(u->move), pr = MV_PROMO(u->move);
    int me = b->turn ^ 1, opp = b->turn;
    int push = (me == WHITE) ? 8 : -8;
    U64 fromBB = 1ULL << from, toBB = 1ULL << to;
    U64 flip, ownFlip, oppFlip = 0;

    if (MV_CASTLE(u->move)) {
        int r = from >> 3;
        int rf, rt;
        if ((to & 7) == 6) { rf = r * 8 + 7; rt = r * 8 + 5; }
        else               { rf = r * 8 + 0; rt = r * 8 + 3; }
        U64 rFromBB = 1ULL << rf, rToBB = 1ULL << rt;
        b->by[me][5] = (b->by[me][5] & ~toBB) | fromBB;
        b->by[me][3] = (b->by[me][3] & ~rToBB) | rFromBB;
        b->piece_at[to] = 0;
        b->piece_at[from] = T_KING;
        b->piece_at[rt] = 0;
        b->piece_at[rf] = T_ROOK;
        flip = ownFlip = fromBB | toBB | rFromBB | rToBB;
    } else {
        if (pr) {
            b->by[me][pr - 1] &= ~toBB;
            b->by[me][0] |= fromBB;
        } else {
            b->by[me][pt - 1] = (b->by[me][pt - 1] & ~toBB) | fromBB;
        }
        if (MV_EP(u->move)) {
            int cpsq = to - push;
            U64 cBB = 1ULL << cpsq;
            b->by[opp][0] |= cBB;
            b->piece_at[to] = 0;
            b->piece_at[cpsq] = T_PAWN;
            flip = fromBB | toBB | cBB;
            ownFlip = fromBB | toBB;
            oppFlip = cBB;
        } else if (u->capture) {
            int t = TypeIdx[PTYPE(u->capture)];
            b->by[opp][t - 1] |= toBB;
            b->piece_at[to] = t;
            flip = fromBB;              /* destination stays occupied */
            ownFlip = fromBB | toBB;
            oppFlip = toBB;
        } else {
            b->piece_at[to] = 0;
            flip = ownFlip = fromBB | toBB;
        }
        b->piece_at[from] = pr ? T_PAWN : pt;
    }
    b->ep = u->prev_ep;
    b->flags = u->prev_flags;

    ra_flip(b, flip);
    b->colorOcc[me] ^= ownFlip;
    b->colorOcc[opp] ^= oppFlip;
    b->turn = me;
}

static int ra_legal_filter(RA *b, const int *pseudo, int n, U64 rSet, U64 bSet, int *mv) {
    int mover = b->turn, opp = mover ^ 1;
    int king = port_ctzll(b->by[mover][5]);
    int incheck = attacked_cached(b, king, opp, rSet, bSet);

    if (incheck) {
        U64 rq = rook_att(b, king);
        U64 dq = bishop_att(b, king);
        U64 rChk = rq & (b->by[opp][T_ROOK - 1] | b->by[opp][T_QUEEN - 1]);
        U64 dChk = dq & (b->by[opp][T_BISHOP - 1] | b->by[opp][T_QUEEN - 1]);
        U64 checkers = rChk | dChk
                     | (pawn_att[mover][king] & b->by[opp][0])
                     | (knight_att[king] & b->by[opp][T_KNIGHT - 1])
                     | (king_att[king] & b->by[opp][T_KING - 1]);
        int ncheck = port_popcountll(checkers);
        U64 rest = checkers;
        if (ncheck == 1) {
            U64 sl = rChk | dChk;
            if (sl) {
                int cs = port_ctzll(sl);
                if (rChk & (1ULL << cs)) rest |= rq & rook_att(b, cs);
                else                     rest |= dq & bishop_att(b, cs);
            }
        }

        int out = 0;
        for (int i = 0; i < n; i++) {
            int m = pseudo[i];
            int verify = (MV_EP(m) || MV_PTYPE(m) == T_KING)
                      || (ncheck == 1 && (rest & (1ULL << MV_TO(m))));
            if (verify) {
                ra_make(b, m);
                if (!attacked(b, port_ctzll(b->by[mover][5]), opp)) mv[out++] = m;
                ra_unmake(b, m);
            }
        }
        return out;
    }

    U64 ownAll = b->colorOcc[mover];
    U64 pin[64];
    memset(pin, 0, sizeof pin);
    int kr = king >> 3, kf = king & 7;
    static const int D8[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };
    for (int di = 0; di < 8; di++) {
        int dr = D8[di][0], df = D8[di][1];
        int tr = kr + dr, tf = kf + df;
        int f1 = -1;
        while (tr >= 0 && tr <= 7 && tf >= 0 && tf <= 7) {
            int sq = (tr << 3) | tf;
            if (b->occ & (1ULL << sq)) { f1 = sq; break; }
            tr += dr; tf += df;
        }
        if (f1 < 0) continue;
        if (!(ownAll & (1ULL << f1))) continue;
        tr = (f1 >> 3) + dr; tf = (f1 & 7) + df;
        int f2 = -1;
        while (tr >= 0 && tr <= 7 && tf >= 0 && tf <= 7) {
            int sq = (tr << 3) | tf;
            if (b->occ & (1ULL << sq)) { f2 = sq; break; }
            tr += dr; tf += df;
        }
        if (f2 < 0) continue;
        if (ownAll & (1ULL << f2)) continue;
        int t2 = cap_type(b, opp, f2);
        int ok = (di < 4) ? (t2 == T_ROOK || t2 == T_QUEEN)
                          : (t2 == T_BISHOP || t2 == T_QUEEN);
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
            if (MV_CASTLE(m) || !attacked_cached(b, to, opp, rSet, bSet)) mv[out++] = m;
        } else if (MV_EP(m)) {
            ra_make(b, m);
            if (!attacked(b, king, opp)) mv[out++] = m;
            ra_unmake(b, m);
        } else if (pin[from]) {
            if (pin[from] & (1ULL << to)) mv[out++] = m;
        } else {
            mv[out++] = m;
        }
    }
    return out;
}

static int ra_gen_legal(void *v, int *mv) {
    RA *b = v;
    U64 rSet = rook_set(b, b->turn ^ 1);
    U64 bSet = bishop_set(b, b->turn ^ 1);
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 0, rSet, bSet);
    return ra_legal_filter(b, pseudo, n, rSet, bSet, mv);
}

/* captures + promotions only, for the quiescence search */
static int ra_gen_caps(void *v, int *mv) {
    RA *b = v;
    U64 rSet = rook_set(b, b->turn ^ 1);
    U64 bSet = bishop_set(b, b->turn ^ 1);
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 1, rSet, bSet);
    return ra_legal_filter(b, pseudo, n, rSet, bSet, mv);
}

static U64 ra_perft(void *v, int depth) {
    RA *b = v;
    if (depth == 0) return 1;
    int mv[MAX_MOVES];
    int n = ra_gen_legal(b, mv);
    if (depth == 1 && g_perft_bulk) return (U64)n;
    U64 nodes = 0;
    for (int i = 0; i < n; i++) {
        ra_make(b, mv[i]);
        nodes += ra_perft(b, depth - 1);
        ra_unmake(b, mv[i]);
    }
    return nodes;
}

static void ra_move_uci(int m, char *buf) {
    move_to_uci8(MV_FROM(m), MV_TO(m), MV_PROMO(m), buf);
}

static int ra_eval(void *v) {
    const RA *b = v;
    int score = 0;   /* white POV */
    for (int c = 0; c < 2; c++) {
        for (int t = 0; t < 6; t++) {
            U64 bb = b->by[c][t];
            int base = PieceValue[t + 1];
            while (bb) {
                int sq = port_ctzll(bb);
                bb &= bb - 1;
                int psq = (c == BLACK) ? (sq ^ 56) : sq;
                int val = base + PST[t][psq];
                score += (c == WHITE) ? val : -val;
            }
        }
    }
    return (b->turn == WHITE) ? score : -score;
}

static int ra_in_check(void *v) {
    const RA *b = v;
    int king = port_ctzll(b->by[b->turn][T_KING - 1]);
    return attacked(b, king, b->turn ^ 1);
}

static U64 ra_mobility(void *v, int color) {
    RA *b = v;
    int save = b->turn;
    b->turn = color;
    int mv[MAX_MOVES];
    int n = ra_gen_legal(b, mv);
    b->turn = save;
    U64 atk = 0;
    for (int i = 0; i < n; i++) atk |= 1ULL << MV_TO(mv[i]);
    return port_popcountll(atk);
}

const Engine engine_rotpure = {
    "Hyperbola RBIT",
    sizeof(RA), ra_init, ra_from_fen, ra_gen_legal, ra_mobility,
    ra_make, ra_unmake, ra_perft, ra_move_uci, ra_eval, ra_in_check,
    ra_gen_caps
};
