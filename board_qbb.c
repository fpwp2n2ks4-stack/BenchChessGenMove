#include "eng.h"

#if defined(__aarch64__)

#include <arm_neon.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Quad-Bitboards.  Four 64-bit lanes live in two 128-bit NEON         */
/* registers (2 x uint64x2_t); a Kogge-Stone fill runs all four rays   */
/* of a slider in parallel with per-lane shifts (vshlq_u64) and        */
/* per-lane wrap masks.  Apple Silicon only.                           */
/* Coordinates are 8x8; bitboard bit 0 = a1.                           */
/* ------------------------------------------------------------------ */

typedef struct {
    U64 by[2][6];    /* bitboards: 0 pawn, 1 knight, 2 bishop, 3 rook, 4 queen, 5 king */
    U64 occ;
    int piece_at[64];   /* square -> type index (T_PAWN..T_KING), 0 = empty */
    int turn, flags, ep;   /* ep: 8x8 square or -1 */
    Undo stack[512];
    int top;
} QB;

typedef struct { uint64x2_t a, b; } Quad;

static U64 knight_att[64], king_att[64], pawn_att[2][64];

static Quad qdup(U64 v) {
    Quad q;
    q.a = vdupq_n_u64(v);
    q.b = vdupq_n_u64(v);
    return q;
}
static U64 qall(const Quad *q) {
    return vgetq_lane_u64(q->a, 0) | vgetq_lane_u64(q->a, 1)
         | vgetq_lane_u64(q->b, 0) | vgetq_lane_u64(q->b, 1);
}
static Quad qand(Quad a, Quad b) {
    a.a = vandq_u64(a.a, b.a);
    a.b = vandq_u64(a.b, b.b);
    return a;
}
static Quad qor(Quad a, Quad b) {
    a.a = vorrq_u64(a.a, b.a);
    a.b = vorrq_u64(a.b, b.b);
    return a;
}
static Quad qshl(const Quad *g, const Quad *s) {
    Quad r;
    r.a = vshlq_u64(g->a, vreinterpretq_s64_u64(s->a));
    r.b = vshlq_u64(g->b, vreinterpretq_s64_u64(s->b));
    return r;
}

/* per-ray Kogge-Stone fill inside a quad; excludes the slider,        */
/* includes the first blocker                                          */
static Quad quad_fill(Quad gen, Quad pro, const Quad *s1, const Quad *s2,
                      const Quad *s4, const Quad *mask) {
    pro = qand(pro, *mask);
    gen = qor(gen, qand(pro, qshl(&gen, s1)));
    pro = qand(pro, qshl(&pro, s1));
    gen = qor(gen, qand(pro, qshl(&gen, s2)));
    pro = qand(pro, qshl(&pro, s2));
    gen = qor(gen, qand(pro, qshl(&gen, s4)));
    return qand(qshl(&gen, s1), *mask);
}

static const Quad O1 = { { 8, 1 }, { (U64)-8, (U64)-1 } };
static const Quad O2 = { { 16, 2 }, { (U64)-16, (U64)-2 } };
static const Quad O4 = { { 32, 4 }, { (U64)-32, (U64)-4 } };
static const Quad OM = { { 0xFFFFFFFFFFFFFF00ULL, 0xFEFEFEFEFEFEFEFEULL },
                         { 0x00FFFFFFFFFFFFFFULL, 0x7F7F7F7F7F7F7F7FULL } };
static const Quad D1 = { { 9, (U64)-7 }, { 7, (U64)-9 } };
static const Quad D2 = { { 18, (U64)-14 }, { 14, (U64)-18 } };
static const Quad D4 = { { 36, (U64)-28 }, { 28, (U64)-36 } };
static const Quad DM = { { 0xFEFEFEFEFEFEFE00ULL, 0x00FEFEFEFEFEFEFEULL },
                         { 0x7F7F7F7F7F7F7F00ULL, 0x007F7F7F7F7F7F7FULL } };

static U64 rook_att(const QB *b, int sq) {
    Quad r = quad_fill(qdup(1ULL << sq), qdup(~b->occ), &O1, &O2, &O4, &OM);
    return qall(&r);
}
static U64 bishop_att(const QB *b, int sq) {
    Quad r = quad_fill(qdup(1ULL << sq), qdup(~b->occ), &D1, &D2, &D4, &DM);
    return qall(&r);
}
static U64 rook_set(const QB *b, int c) {
    U64 sl = b->by[c][T_ROOK - 1] | b->by[c][T_QUEEN - 1];
    Quad r = quad_fill(qdup(sl), qdup(~b->occ), &O1, &O2, &O4, &OM);
    return qall(&r);
}
static U64 bishop_set(const QB *b, int c) {
    U64 sl = b->by[c][T_BISHOP - 1] | b->by[c][T_QUEEN - 1];
    Quad r = quad_fill(qdup(sl), qdup(~b->occ), &D1, &D2, &D4, &DM);
    return qall(&r);
}

static void build_tables(void) {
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
    }
}

/* ------------------------------------------------------------------ */

static void qb_occ(QB *b) {
    U64 o = 0;
    for (int i = 0; i < 6; i++) o |= b->by[0][i] | b->by[1][i];
    b->occ = o;
}

static void qb_init(void *v) {
    static int built = 0;
    if (!built) {
        built = 1;
        build_tables();
    }
    QB *b = v;
    memset(b, 0, sizeof *b);
    b->ep = -1;
}

static int qb_from_fen(void *v, const char *fen) {
    Fen8 f8;
    if (!fen_parse(fen, &f8)) return 0;
    qb_init(v);
    QB *b = v;
    for (int i = 0; i < 64; i++) {
        int pc = f8.sq[i];
        if (!pc) continue;
        int side = (PCOL(pc) == WFLAG) ? WHITE : BLACK;
        int t = TypeIdx[pc];
        b->by[side][t - 1] |= 1ULL << i;
        b->piece_at[i] = t;
    }
    qb_occ(b);
    b->turn = f8.turn;
    b->flags = f8.flags;
    b->ep = f8.ep;
    return 1;
}

static int attacked_cached(const QB *b, int sq, int c, U64 rSet, U64 bSet) {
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

static int attacked(const QB *b, int sq, int c) {
    return attacked_cached(b, sq, c, rook_set(b, c), bishop_set(b, c));
}

static int cap_type(const QB *b, int opp, int sq) {
    (void)opp;
    return b->piece_at[sq];
}

static void add_mv(int *mv, int *n, int from, int to, int pt, int pr, int cap,
                   int ca, int ep) {
    mv[(*n)++] = MV(from, to, pt, pr, cap, ca, ep);
}

/* caps_only: generate just captures, promotions and en passant (quiescence) */
static int gen_pseudo(const QB *b, int *mv, int caps_only, U64 rSet, U64 bSet) {
    int n = 0;
    int me = b->turn, opp = me ^ 1;
    int push = (me == WHITE) ? 8 : -8;
    int prank = (me == WHITE) ? 7 : 0;
    int drank = (me == WHITE) ? 1 : 6;
    U64 own = 0, their = 0;
    for (int i = 0; i < 6; i++) { own |= b->by[me][i]; their |= b->by[opp][i]; }
    U64 occ = b->occ;
    int king = port_ctzll(b->by[me][5]);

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

    {
        int s = king;
        U64 tgt = king_att[s] & (caps_only ? their : ~own);
        while (tgt) {
            int to = port_ctzll(tgt);
            tgt &= tgt - 1;
            int ct = (occ & (1ULL << to)) ? cap_type(b, opp, to) : 0;
            add_mv(mv, &n, s, to, T_KING, 0, ct, 0, 0);
        }
        if (!caps_only && !attacked_cached(b, king, opp, rSet, bSet)) {
            if (b->flags & (me == WHITE ? CASTLE_WK : CASTLE_BK)) {
                if (!(occ & ((1ULL << (s + 1)) | (1ULL << (s + 2))))
                    && (b->by[me][3] & (1ULL << (s + 3)))
                    && !attacked_cached(b, s + 1, opp, rSet, bSet)
                    && !attacked_cached(b, s + 2, opp, rSet, bSet))
                    add_mv(mv, &n, s, s + 2, T_KING, 0, 0, 1, 0);
            }
            if (b->flags & (me == WHITE ? CASTLE_WQ : CASTLE_BQ)) {
                if (!(occ & ((1ULL << (s - 1)) | (1ULL << (s - 2)) | (1ULL << (s - 3))))
                    && (b->by[me][3] & (1ULL << (s - 4)))
                    && !attacked_cached(b, s - 1, opp, rSet, bSet)
                    && !attacked_cached(b, s - 2, opp, rSet, bSet))
                    add_mv(mv, &n, s, s - 2, T_KING, 0, 0, 1, 0);
            }
        }
    }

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

static void qb_make(void *v, int m) {
    QB *b = v;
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
        b->occ ^= fromBB | toBB | rFromBB | rToBB;
    } else {
        if (MV_EP(m)) {
            U64 epBB = 1ULL << (to - push);
            b->by[opp][0] &= ~epBB;
            b->piece_at[to - push] = 0;
            b->occ ^= fromBB | toBB | epBB;
        } else if (cap) {
            b->by[opp][cap - 1] &= ~toBB;
            b->occ ^= fromBB;
        } else {
            b->occ ^= fromBB | toBB;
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
    b->turn = opp;
}

static void qb_unmake(void *v, int m) {
    QB *b = v;
    (void)m;
    Undo *u = &b->stack[--b->top];
    int from = MV_FROM(u->move), to = MV_TO(u->move);
    int pt = MV_PTYPE(u->move), pr = MV_PROMO(u->move);
    int me = b->turn ^ 1, opp = b->turn;
    int push = (me == WHITE) ? 8 : -8;
    U64 fromBB = 1ULL << from, toBB = 1ULL << to;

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
        b->occ ^= fromBB | toBB | rFromBB | rToBB;
    } else {
        if (pr) {
            b->by[me][pr - 1] &= ~toBB;
            b->by[me][0] |= fromBB;
        } else {
            b->by[me][pt - 1] = (b->by[me][pt - 1] & ~toBB) | fromBB;
        }
        if (MV_EP(u->move)) {
            U64 epBB = 1ULL << (to - push);
            b->by[opp][0] |= epBB;
            b->piece_at[to] = 0;
            b->piece_at[to - push] = T_PAWN;
            b->occ ^= fromBB | toBB | epBB;
        } else if (u->capture) {
            int t = TypeIdx[PTYPE(u->capture)];
            b->by[opp][t - 1] |= toBB;
            b->piece_at[to] = t;
            b->occ ^= fromBB;
        } else {
            b->piece_at[to] = 0;
            b->occ ^= fromBB | toBB;
        }
        b->piece_at[from] = pr ? T_PAWN : pt;
    }
    b->ep = u->prev_ep;
    b->flags = u->prev_flags;
    b->turn = me;
}

static int qb_legal_filter(QB *b, const int *pseudo, int n, U64 rSet, U64 bSet, int *mv) {
    int mover = b->turn, opp = mover ^ 1;
    int king = port_ctzll(b->by[mover][5]);
    static const int D8[8][2] = {
        { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
        { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
    };
    int incheck = attacked_cached(b, king, opp, rSet, bSet);

    if (incheck) {
        Quad rq = quad_fill(qdup(1ULL << king), qdup(~b->occ), &O1, &O2, &O4, &OM);
        Quad dq = quad_fill(qdup(1ULL << king), qdup(~b->occ), &D1, &D2, &D4, &DM);
        U64 rChk = qall(&rq) & (b->by[opp][T_ROOK - 1] | b->by[opp][T_QUEEN - 1]);
        U64 dChk = qall(&dq) & (b->by[opp][T_BISHOP - 1] | b->by[opp][T_QUEEN - 1]);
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
                if (rChk & (1ULL << cs)) {
                    Quad bq = quad_fill(qdup(1ULL << cs), qdup(~b->occ), &O1, &O2, &O4, &OM);
                    rest |= qall(&rq) & qall(&bq);
                } else {
                    Quad bq = quad_fill(qdup(1ULL << cs), qdup(~b->occ), &D1, &D2, &D4, &DM);
                    rest |= qall(&dq) & qall(&bq);
                }
            }
        }

        int out = 0;
        for (int i = 0; i < n; i++) {
            int m = pseudo[i];
            int verify = (MV_EP(m) || MV_PTYPE(m) == T_KING)
                      || (ncheck == 1 && (rest & (1ULL << MV_TO(m))));
            if (verify) {
                qb_make(b, m);
                if (!attacked(b, port_ctzll(b->by[mover][5]), opp)) mv[out++] = m;
                qb_unmake(b, m);
            }
        }
        return out;
    }

    U64 ownAll = 0;
    for (int i = 0; i < 6; i++) ownAll |= b->by[mover][i];
    U64 pin[64];
    memset(pin, 0, sizeof pin);
    int kr = king >> 3, kf = king & 7;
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
            qb_make(b, m);
            if (!attacked(b, king, opp)) mv[out++] = m;
            qb_unmake(b, m);
        } else if (pin[from]) {
            if (pin[from] & (1ULL << to)) mv[out++] = m;
        } else {
            mv[out++] = m;
        }
    }
    return out;
}

static int qb_gen_legal(void *v, int *mv) {
    QB *b = v;
    U64 rSet = rook_set(b, b->turn ^ 1);
    U64 bSet = bishop_set(b, b->turn ^ 1);
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 0, rSet, bSet);
    return qb_legal_filter(b, pseudo, n, rSet, bSet, mv);
}

/* captures + promotions only, for the quiescence search */
static int qb_gen_caps(void *v, int *mv) {
    QB *b = v;
    U64 rSet = rook_set(b, b->turn ^ 1);
    U64 bSet = bishop_set(b, b->turn ^ 1);
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 1, rSet, bSet);
    return qb_legal_filter(b, pseudo, n, rSet, bSet, mv);
}

static U64 qb_perft(void *v, int depth) {
    QB *b = v;
    if (depth == 0) return 1;
    int mv[MAX_MOVES];
    int n = qb_gen_legal(b, mv);
    if (depth == 1 && g_perft_bulk) return (U64)n;
    U64 nodes = 0;
    for (int i = 0; i < n; i++) {
        qb_make(b, mv[i]);
        nodes += qb_perft(b, depth - 1);
        qb_unmake(b, mv[i]);
    }
    return nodes;
}

static void qb_move_uci(int m, char *buf) {
    move_to_uci8(MV_FROM(m), MV_TO(m), MV_PROMO(m), buf);
}

static int qb_eval(void *v) {
    const QB *b = v;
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

static int qb_in_check(void *v) {
    const QB *b = v;
    int king = port_ctzll(b->by[b->turn][T_KING - 1]);
    return attacked(b, king, b->turn ^ 1);
}

static U64 qb_mobility(void *v, int color) {
    QB *b = v;
    int save = b->turn;
    b->turn = color;
    int mv[MAX_MOVES];
    int n = qb_gen_legal(b, mv);
    b->turn = save;
    U64 atk = 0;
    for (int i = 0; i < n; i++) atk |= 1ULL << MV_TO(mv[i]);
    return port_popcountll(atk);
}

const Engine engine_qbb = {
    "Quad-Bitboards (NEON)",
    sizeof(QB), qb_init, qb_from_fen, qb_gen_legal, qb_mobility,
    qb_make, qb_unmake, qb_perft, qb_move_uci, qb_eval, qb_in_check,
    qb_gen_caps
};

#endif /* __aarch64__ */
