#include "eng.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ------------------------------------------------------------------ */
/* Magic Bitboards.  Classic magic-bitboard movegen with the magics    */
/* generated at runtime (deterministic PRNG, "Looking for Magics").    */
/* Coordinates are 8x8; bitboard bit 0 = a1.                           */
/* ------------------------------------------------------------------ */

typedef struct {
    U64 by[2][6];    /* bitboards: 0 pawn, 1 bishop, 2 knight, 3 rook, 4 queen, 5 king */
    U64 occ;
    int turn, flags, ep;   /* ep: 8x8 square or -1 */
    Undo stack[512];
    int top;
} BM;

static U64 knight_att[64], king_att[64], pawn_att[2][64];
static U64 RMask[64], BMask[64];
static int RBits[64], BBits[64], ROff[64], BOff[64];
static U64 RMagic[64], BMagic[64];
static U64 *magicTab, *magicTabB;

/* ------------------------------------------------------------------ */
/* PRNG (xorshift64star)                                               */
/* ------------------------------------------------------------------ */
static U64 rnd_state = 0x9E3779B97F4A7C15ULL;
static U64 rnd64(void) {
    rnd_state ^= rnd_state >> 12;
    rnd_state ^= rnd_state << 25;
    rnd_state ^= rnd_state >> 27;
    return rnd_state * 0x2545F4914F6CDD1DULL;
}
static U64 rnd_few(void) { return rnd64() & rnd64() & rnd64(); }

/* ------------------------------------------------------------------ */
/* Sliding masks / attacks                                             */
/* ------------------------------------------------------------------ */
static U64 rook_mask64(int sq) {
    U64 m = 0;
    int r = sq >> 3, f = sq & 7;
    for (int i = r + 1; i <= 6; i++) m |= 1ULL << (i * 8 + f);
    for (int i = r - 1; i >= 1; i--) m |= 1ULL << (i * 8 + f);
    for (int i = f + 1; i <= 6; i++) m |= 1ULL << (r * 8 + i);
    for (int i = f - 1; i >= 1; i--) m |= 1ULL << (r * 8 + i);
    return m;
}

static U64 bishop_mask64(int sq) {
    U64 m = 0;
    int r = sq >> 3, f = sq & 7;
    for (int rr = r + 1, ff = f + 1; rr <= 7 && ff <= 7; rr++, ff++)
        if (rr >= 1 && rr <= 6 && ff >= 1 && ff <= 6) m |= 1ULL << (rr * 8 + ff);
    for (int rr = r + 1, ff = f - 1; rr <= 7 && ff >= 0; rr++, ff--)
        if (rr >= 1 && rr <= 6 && ff >= 1 && ff <= 6) m |= 1ULL << (rr * 8 + ff);
    for (int rr = r - 1, ff = f + 1; rr >= 0 && ff <= 7; rr--, ff++)
        if (rr >= 1 && rr <= 6 && ff >= 1 && ff <= 6) m |= 1ULL << (rr * 8 + ff);
    for (int rr = r - 1, ff = f - 1; rr >= 0 && ff >= 0; rr--, ff--)
        if (rr >= 1 && rr <= 6 && ff >= 1 && ff <= 6) m |= 1ULL << (rr * 8 + ff);
    return m;
}

static U64 rook_att64(int sq, U64 occ) {
    U64 a = 0;
    int r = sq >> 3, f = sq & 7;
    for (int i = r + 1; i <= 7; i++) {
        a |= 1ULL << (i * 8 + f);
        if (occ & (1ULL << (i * 8 + f))) break;
    }
    for (int i = r - 1; i >= 0; i--) {
        a |= 1ULL << (i * 8 + f);
        if (occ & (1ULL << (i * 8 + f))) break;
    }
    for (int i = f + 1; i <= 7; i++) {
        a |= 1ULL << (r * 8 + i);
        if (occ & (1ULL << (r * 8 + i))) break;
    }
    for (int i = f - 1; i >= 0; i--) {
        a |= 1ULL << (r * 8 + i);
        if (occ & (1ULL << (r * 8 + i))) break;
    }
    return a;
}

static U64 bishop_att64(int sq, U64 occ) {
    U64 a = 0;
    int r = sq >> 3, f = sq & 7;
    for (int rr = r + 1, ff = f + 1; rr <= 7 && ff <= 7; rr++, ff++) {
        a |= 1ULL << (rr * 8 + ff);
        if (occ & (1ULL << (rr * 8 + ff))) break;
    }
    for (int rr = r + 1, ff = f - 1; rr <= 7 && ff >= 0; rr++, ff--) {
        a |= 1ULL << (rr * 8 + ff);
        if (occ & (1ULL << (rr * 8 + ff))) break;
    }
    for (int rr = r - 1, ff = f + 1; rr >= 0 && ff <= 7; rr--, ff++) {
        a |= 1ULL << (rr * 8 + ff);
        if (occ & (1ULL << (rr * 8 + ff))) break;
    }
    for (int rr = r - 1, ff = f - 1; rr >= 0 && ff >= 0; rr--, ff--) {
        a |= 1ULL << (rr * 8 + ff);
        if (occ & (1ULL << (rr * 8 + ff))) break;
    }
    return a;
}

/* expand a subset index `b` over the set bits of `mask` */
static U64 transform(U64 b, U64 mask) {
    U64 o = 0;
    int i = 0;
    while (mask) {
        U64 bit = mask & -mask;
        if (b & (1ULL << i)) o |= bit;
        mask &= mask - 1;
        i++;
    }
    return o;
}

typedef enum { MAGIC_INDEX, MAGIC_CARRY } MagicEnum;

static U64 cand_tried;   /* candidate magics tested (bench) */

static U64 find_magic(int sq, int bits, int bishop, U64 *tab, int tabOff, MagicEnum mode) {
    U64 mask = bishop ? bishop_mask64(sq) : rook_mask64(sq);
    int n = 1 << bits;
    U64 *idx = malloc((size_t)n * sizeof(U64));
    U64 *mvs = malloc((size_t)n * sizeof(U64));
    if (mode == MAGIC_CARRY) {
        U64 occ = 0;
        for (int i = 0; i < n; i++) {
            idx[i] = occ;
            mvs[i] = bishop ? bishop_att64(sq, occ) : rook_att64(sq, occ);
            occ = (occ - mask) & mask;   /* carry-rippler: next subset */
        }
    } else {
        for (int i = 0; i < n; i++) {
            idx[i] = transform((U64)i, mask);
            mvs[i] = bishop ? bishop_att64(sq, idx[i]) : rook_att64(sq, idx[i]);
        }
    }
    U64 magic;
    for (;;) {
        cand_tried++;
        magic = rnd_few();
        if (port_popcountll((mask * magic) & 0xFF00000000000000ULL) < 6) continue;
        for (int i = 0; i < n; i++)
            tab[tabOff + (int)(((U64)idx[i] * magic) >> (64 - bits))] = 0;
        int ok = 1;
        for (int i = 0; i < n; i++) {
            U64 *p = &tab[tabOff + (int)(((U64)idx[i] * magic) >> (64 - bits))];
            if (*p == 0) *p = mvs[i];
            else if (*p != mvs[i]) { ok = 0; break; }
        }
        if (ok) break;
    }
    free(idx);
    free(mvs);
    return magic;
}

static void build_tables_mode(MagicEnum mode) {
    for (int sq = 0; sq < 64; sq++) {
        int r = sq >> 3, f = sq & 7;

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

        RMask[sq] = rook_mask64(sq);
        BMask[sq] = bishop_mask64(sq);
        RBits[sq] = port_popcountll(RMask[sq]);
        BBits[sq] = port_popcountll(BMask[sq]);
    }

    int roff = 0, boff = 0;
    for (int sq = 0; sq < 64; sq++) {
        ROff[sq] = roff;
        roff += 1 << RBits[sq];
        BOff[sq] = boff;
        boff += 1 << BBits[sq];
    }
    free(magicTab);
    free(magicTabB);
    magicTab = calloc((size_t)roff + 1, sizeof(U64));
    magicTabB = calloc((size_t)boff + 1, sizeof(U64));
    for (int sq = 0; sq < 64; sq++) {
        RMagic[sq] = find_magic(sq, RBits[sq], 0, magicTab, ROff[sq], mode);
        BMagic[sq] = find_magic(sq, BBits[sq], 1, magicTabB, BOff[sq], mode);
    }
}

static void build_tables(void) { build_tables_mode(MAGIC_CARRY); }

static U64 rook_att(const BM *b, int sq) {
    return magicTab[ROff[sq] + (int)(((b->occ & RMask[sq]) * RMagic[sq]) >> (64 - RBits[sq]))];
}
static U64 bishop_att(const BM *b, int sq) {
    return magicTabB[BOff[sq] + (int)(((b->occ & BMask[sq]) * BMagic[sq]) >> (64 - BBits[sq]))];
}

/* ------------------------------------------------------------------ */

static void bm_occ(BM *b) {
    U64 o = 0;
    for (int i = 0; i < 6; i++) o |= b->by[0][i] | b->by[1][i];
    b->occ = o;
}

static void bm_init(void *v) {
    static int built = 0;
    if (!built) {
        built = 1;
        build_tables();
    }
    BM *b = v;
    memset(b, 0, sizeof *b);
    b->ep = -1;
}

static int bm_from_fen(void *v, const char *fen) {
    Fen8 f8;
    if (!fen_parse(fen, &f8)) return 0;
    bm_init(v);
    BM *b = v;
    for (int i = 0; i < 64; i++) {
        int pc = f8.sq[i];
        if (!pc) continue;
        int side = (PCOL(pc) == WFLAG) ? WHITE : BLACK;
        int t = TypeIdx[pc];
        b->by[side][t - 1] |= 1ULL << i;
    }
    bm_occ(b);
    b->turn = f8.turn;
    b->flags = f8.flags;
    b->ep = f8.ep;
    return 1;
}

static int attacked(const BM *b, int sq, int c) {
    if (c == WHITE) {
        if ((sq & 7) != 0 && sq >= 9 && (b->by[WHITE][0] & (1ULL << (sq - 9)))) return 1;
        if ((sq & 7) != 7 && sq >= 7 && (b->by[WHITE][0] & (1ULL << (sq - 7)))) return 1;
    } else {
        if ((sq & 7) != 0 && sq <= 54 && (b->by[BLACK][0] & (1ULL << (sq + 7)))) return 1;
        if ((sq & 7) != 7 && sq <= 56 && (b->by[BLACK][0] & (1ULL << (sq + 9)))) return 1;
    }
    if (knight_att[sq] & b->by[c][T_KNIGHT - 1]) return 1;
    if (king_att[sq] & b->by[c][T_KING - 1]) return 1;
    if (rook_att(b, sq) & (b->by[c][T_ROOK - 1] | b->by[c][T_QUEEN - 1])) return 1;
    if (bishop_att(b, sq) & (b->by[c][T_BISHOP - 1] | b->by[c][T_QUEEN - 1])) return 1;
    return 0;
}

static int cap_type(const BM *b, int opp, int sq) {
    U64 bb = 1ULL << sq;
    for (int t = 1; t <= 5; t++)
        if (b->by[opp][t - 1] & bb) return t;
    return T_PAWN;
}

static void add_mv(int *mv, int *n, int from, int to, int pt, int pr, int cap,
                   int ca, int ep) {
    mv[(*n)++] = MV(from, to, pt, pr, cap, ca, ep);
}

/* caps_only: generate just captures, promotions and en passant (quiescence) */
static int gen_pseudo(const BM *b, int *mv, int caps_only) {
    int n = 0;
    int me = b->turn, opp = me ^ 1;
    int push = (me == WHITE) ? 8 : -8;
    int prank = (me == WHITE) ? 7 : 0;
    int drank = (me == WHITE) ? 1 : 6;
    U64 own = 0, their = 0;
    for (int i = 0; i < 6; i++) { own |= b->by[me][i]; their |= b->by[opp][i]; }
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
        if (!caps_only && !attacked(b, king, opp)) {
            if (b->flags & (me == WHITE ? CASTLE_WK : CASTLE_BK)) {
                if (!(occ & ((1ULL << (s + 1)) | (1ULL << (s + 2))))
                    && (b->by[me][3] & (1ULL << (s + 3)))
                    && !attacked(b, s + 1, opp) && !attacked(b, s + 2, opp))
                    add_mv(mv, &n, s, s + 2, T_KING, 0, 0, 1, 0);
            }
            if (b->flags & (me == WHITE ? CASTLE_WQ : CASTLE_BQ)) {
                if (!(occ & ((1ULL << (s - 1)) | (1ULL << (s - 2)) | (1ULL << (s - 3))))
                    && (b->by[me][3] & (1ULL << (s - 4)))
                    && !attacked(b, s - 1, opp) && !attacked(b, s - 2, opp))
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

static void bm_make(void *v, int m) {
    BM *b = v;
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

    if (MV_CASTLE(m)) {
        int r = from >> 3;
        U64 rFromBB, rToBB;
        if ((to & 7) == 6) { rFromBB = 1ULL << (r * 8 + 7); rToBB = 1ULL << (r * 8 + 5); }
        else               { rFromBB = 1ULL << (r * 8 + 0); rToBB = 1ULL << (r * 8 + 3); }
        b->by[me][5] = (b->by[me][5] & ~fromBB) | toBB;
        b->by[me][3] = (b->by[me][3] & ~rFromBB) | rToBB;
    } else {
        if (MV_EP(m)) {
            b->by[opp][0] &= ~(1ULL << (to - push));
        } else if (cap) {
            b->by[opp][cap - 1] &= ~toBB;
        }
        if (pr) {
            b->by[me][0] &= ~fromBB;
            b->by[me][pr - 1] |= toBB;
        } else {
            b->by[me][pt - 1] = (b->by[me][pt - 1] & ~fromBB) | toBB;
        }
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
    bm_occ(b);
    b->turn = opp;
}

static void bm_unmake(void *v, int m) {
    BM *b = v;
    (void)m;
    Undo *u = &b->stack[--b->top];
    int from = MV_FROM(u->move), to = MV_TO(u->move);
    int pt = MV_PTYPE(u->move), pr = MV_PROMO(u->move);
    int me = b->turn ^ 1, opp = b->turn;
    int push = (me == WHITE) ? 8 : -8;
    U64 fromBB = 1ULL << from, toBB = 1ULL << to;

    if (MV_CASTLE(u->move)) {
        int r = from >> 3;
        U64 rFromBB, rToBB;
        if ((to & 7) == 6) { rFromBB = 1ULL << (r * 8 + 7); rToBB = 1ULL << (r * 8 + 5); }
        else               { rFromBB = 1ULL << (r * 8 + 0); rToBB = 1ULL << (r * 8 + 3); }
        b->by[me][5] = (b->by[me][5] & ~toBB) | fromBB;
        b->by[me][3] = (b->by[me][3] & ~rToBB) | rFromBB;
    } else {
        if (pr) {
            b->by[me][pr - 1] &= ~toBB;
            b->by[me][0] |= fromBB;
        } else {
            b->by[me][pt - 1] = (b->by[me][pt - 1] & ~toBB) | fromBB;
        }
        if (MV_EP(u->move)) {
            b->by[opp][0] |= 1ULL << (to - push);
        } else if (u->capture) {
            int t = TypeIdx[PTYPE(u->capture)];
            b->by[opp][t - 1] |= toBB;
        }
    }
    b->ep = u->prev_ep;
    b->flags = u->prev_flags;
    bm_occ(b);
    b->turn = me;
}

static int bm_legal_filter(BM *b, const int *pseudo, int n, int *mv) {
    int mover = b->turn, opp = mover ^ 1;
    int king = port_ctzll(b->by[mover][5]);
    int incheck = attacked(b, king, opp);

    if (incheck) {
        int out = 0;
        for (int i = 0; i < n; i++) {
            bm_make(b, pseudo[i]);
            if (!attacked(b, port_ctzll(b->by[mover][5]), opp)) mv[out++] = pseudo[i];
            bm_unmake(b, pseudo[i]);
        }
        return out;
    }

    U64 ownAll = 0;
    for (int i = 0; i < 6; i++) ownAll |= b->by[mover][i];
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
            if (MV_CASTLE(m) || !attacked(b, to, opp)) mv[out++] = m;
        } else if (MV_EP(m)) {
            bm_make(b, m);
            if (!attacked(b, king, opp)) mv[out++] = m;
            bm_unmake(b, m);
        } else if (pin[from]) {
            if (pin[from] & (1ULL << to)) mv[out++] = m;
        } else {
            mv[out++] = m;
        }
    }
    return out;
}

static int bm_gen_legal(void *v, int *mv) {
    BM *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 0);
    return bm_legal_filter(b, pseudo, n, mv);
}

/* captures + promotions only, for the quiescence search */
static int bm_gen_caps(void *v, int *mv) {
    BM *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 1);
    return bm_legal_filter(b, pseudo, n, mv);
}

static U64 bm_perft(void *v, int depth) {
    BM *b = v;
    if (depth == 0) return 1;
    int mv[MAX_MOVES];
    int n = bm_gen_legal(b, mv);
    if (depth == 1 && g_perft_bulk) return (U64)n;
    U64 nodes = 0;
    for (int i = 0; i < n; i++) {
        bm_make(b, mv[i]);
        nodes += bm_perft(b, depth - 1);
        bm_unmake(b, mv[i]);
    }
    return nodes;
}

static void bm_move_uci(int m, char *buf) {
    move_to_uci8(MV_FROM(m), MV_TO(m), MV_PROMO(m), buf);
}

static int bm_eval(void *v) {
    const BM *b = v;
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

static int bm_in_check(void *v) {
    const BM *b = v;
    int king = port_ctzll(b->by[b->turn][T_KING - 1]);
    return attacked(b, king, b->turn ^ 1);
}

/* ------------------------------------------------------------------ */
/* Init benchmark: index/transform vs carry-rippler occupancy enum.    */
/* ------------------------------------------------------------------ */
static double now_s(void) {
    return port_now_s();
}

int magic_init_bench(void) {
    enum { REPS = 5 };
    static const U64 seed = 0x9E3779B97F4A7C15ULL;
    double idxMin = 1e9, idxSum = 0, carMin = 1e9, carSum = 0;
    U64 candIdx = 0, candCarry = 0;
    int identical = 1;

    for (int rep = 0; rep < REPS; rep++) {
        U64 saved[64], savedB[64];

        rnd_state = seed;
        cand_tried = 0;
        double t0 = now_s();
        build_tables_mode(MAGIC_INDEX);
        double t1 = now_s();
        if (rep == 0) {
            memcpy(saved, RMagic, sizeof saved);
            memcpy(savedB, BMagic, sizeof savedB);
        }
        candIdx = cand_tried;
        if (t1 - t0 < idxMin) idxMin = t1 - t0;
        idxSum += t1 - t0;

        rnd_state = seed;
        cand_tried = 0;
        t0 = now_s();
        build_tables_mode(MAGIC_CARRY);
        t1 = now_s();
        candCarry = cand_tried;
        if (t1 - t0 < carMin) carMin = t1 - t0;
        carSum += t1 - t0;

        if (rep == 0)
            for (int sq = 0; sq < 64; sq++)
                if (saved[sq] != RMagic[sq] || savedB[sq] != BMagic[sq]) identical = 0;
    }

    char cidx[24], ccar[24];
    snprintf(cidx, sizeof cidx, "%llu", (unsigned long long)candIdx);
    snprintf(ccar, sizeof ccar, "%llu", (unsigned long long)candCarry);

    printf("== Magic init benchmark (%d runs, fixed seed PRNG) ==\n", REPS);
    printf("%s\n", "+-----------------+-------------+----------+----------+");
    printf("| %-15s | %11s | %8s | %8s |\n", "Enumeration", "Candidates", "min (ms)", "avg (ms)");
    printf("%s\n", "+-----------------+-------------+----------+----------+");
    printf("| %-15s | %11s | %8.2f | %8.2f |\n", "index/transform", cidx, idxMin * 1e3, idxSum / REPS * 1e3);
    printf("| %-15s | %11s | %8.2f | %8.2f |\n", "carry-rippler", ccar, carMin * 1e3, carSum / REPS * 1e3);
    printf("%s\n", "+-----------------+-------------+----------+----------+");
    printf("identical magics: %s\n", identical ? "yes" : "NO");
    return identical ? 0 : 1;
}

static U64 bm_mobility(void *v, int color) {
    BM *b = v;
    int save = b->turn;
    b->turn = color;
    int mv[MAX_MOVES];
    int n = bm_gen_legal(b, mv);
    b->turn = save;
    U64 atk = 0;
    for (int i = 0; i < n; i++) atk |= 1ULL << MV_TO(mv[i]);
    return port_popcountll(atk);
}

const Engine engine_magic = {
    "Magic Bitboards",
    sizeof(BM), bm_init, bm_from_fen, bm_gen_legal, bm_mobility,
    bm_make, bm_unmake, bm_perft, bm_move_uci, bm_eval, bm_in_check,
    bm_gen_caps
};
