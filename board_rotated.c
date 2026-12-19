#include "eng.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Rotated Bitboards.  Three additional occupancy bitboards are kept   */
/* incrementally: rot90 (files -> bytes), rotL45 (A1-H8 diagonals ->   */
/* bytes) and rotR45 (A8-H1 anti-diagonals -> bytes).  A line's dense  */
/* occupancy byte is a single extract from the appropriate board; it   */
/* indexes a pre-computed per-square 256-entry attack table.  Ranks    */
/* are read straight from the occupied bitboard.                       */
/*                                                                     */
/* Extra state: piece_at[64], cached slider-attack sets for the side    */
/* attacking the moving king, a cached in-check flag, and precomputed  */
/* directional rays used for pin detection.                            */
/* Coordinates are 8x8; bitboard bit 0 = a1.                           */
/* ------------------------------------------------------------------ */

typedef struct {
    U64 by[2][6];    /* bitboards: 0 pawn, 1 knight, 2 bishop, 3 rook, 4 queen, 5 king */
    unsigned char piece_at[64];  /* T_* code at square, 0 = empty */
    U64 occ;
    U64 rot90, rotL45, rotR45;
    U64 rSet[2], bSet[2];        /* union of slider attacks, per color */
    int in_chk[2];               /* king of color c attacked by the other side */
    int turn, flags, ep;         /* ep: 8x8 square or -1 */
    Undo stack[512];
    U64 rsSt[512][2], bsSt[512][2];  /* saved slider sets per ply */
    int ckSt[512][2];                /* saved in_chk per ply */
    int top;
} RB;

enum { DIR_RANK, DIR_FILE, DIR_DIAG, DIR_ANTI };

static U64 knight_att[64], king_att[64], pawn_att[2][64];
static U64 lineAtt[4][64][256];   /* direction, square, full line-occupancy byte */
static int rot90Idx[64], rotL45Idx[64], rotR45Idx[64];
static U64 rotMask[4][64];        /* occ / rot90 / rotL45 / rotR45 bit per square */

static int ln[4][64][8];          /* canonical line square lists, -1 = off board */
static int lpos[4][64];           /* piece position index within its line */
static U64 dirRay[8][64];         /* squares from a square outward, per direction */
static const int D8[8][2] = {
    { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
    { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 }
};
/* 1 when the ray runs toward decreasing square indices (nearest = msb). */
static const int dirNeg[8] = { 1, 0, 1, 0, 1, 1, 0, 0 };

static U64 line_attack(int dir, int sq, int byte) {
    int pos = lpos[dir][sq];
    U64 a = 0;
    for (int i = pos - 1; i >= 0; i--) {
        int s = ln[dir][sq][i];
        if (s < 0) break;
        a |= 1ULL << s;
        if (byte & (1 << i)) break;
    }
    for (int i = pos + 1; i < 8; i++) {
        int s = ln[dir][sq][i];
        if (s < 0) break;
        a |= 1ULL << s;
        if (byte & (1 << i)) break;
    }
    return a;
}

static void build_tables(void) {
    for (int sq = 0; sq < 64; sq++) {
        int r = sq >> 3, f = sq & 7;

        rot90Idx[sq] = f * 8 + (7 - r);
        rotL45Idx[sq] = (r - f + 7) * 8 + f;
        rotR45Idx[sq] = (r + f) * 8 + f;
        rotMask[0][sq] = 1ULL << sq;
        rotMask[1][sq] = 1ULL << rot90Idx[sq];
        rotMask[2][sq] = 1ULL << rotL45Idx[sq];
        rotMask[3][sq] = 1ULL << rotR45Idx[sq];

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
        lpos[DIR_RANK][sq] = f;
        lpos[DIR_FILE][sq] = 7 - r;
        lpos[DIR_DIAG][sq] = f;
        lpos[DIR_ANTI][sq] = f;

        for (int di = 0; di < 8; di++) {
            int tr = r + D8[di][0], tf = f + D8[di][1];
            U64 ray = 0;
            while (tr >= 0 && tr <= 7 && tf >= 0 && tf <= 7) {
                ray |= 1ULL << (tr * 8 + tf);
                tr += D8[di][0];
                tf += D8[di][1];
            }
            dirRay[di][sq] = ray;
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

    for (int sq = 0; sq < 64; sq++)
        for (int dir = 0; dir < 4; dir++)
            for (int byte = 0; byte < 256; byte++)
                lineAtt[dir][sq][byte] = line_attack(dir, sq, byte);
}

/* ---- occupancy management ---------------------------------------- */

static void rot_toggle(RB *b, int sq) {
    b->occ    ^= rotMask[0][sq];
    b->rot90  ^= rotMask[1][sq];
    b->rotL45 ^= rotMask[2][sq];
    b->rotR45 ^= rotMask[3][sq];
}

static void rb_occ(RB *b) {
    b->occ = 0;
    for (int i = 0; i < 6; i++) b->occ |= b->by[0][i] | b->by[1][i];
    b->rot90 = b->rotL45 = b->rotR45 = 0;
    for (U64 occ = b->occ; occ; occ &= occ - 1) {
        int sq = port_ctzll(occ);
        b->rot90   |= rotMask[1][sq];
        b->rotL45  |= rotMask[2][sq];
        b->rotR45  |= rotMask[3][sq];
    }
}

/* ---- sliding attacks ---------------------------------------------- */

static U64 rank_att(const RB *b, int sq) {
    return lineAtt[DIR_RANK][sq][(b->occ >> (8 * (sq >> 3))) & 0xFF];
}
static U64 file_att(const RB *b, int sq) {
    return lineAtt[DIR_FILE][sq][(b->rot90 >> (8 * (sq & 7))) & 0xFF];
}
static U64 diag_att(const RB *b, int sq) {
    int di = (sq >> 3) - (sq & 7) + 7;
    return lineAtt[DIR_DIAG][sq][(b->rotL45 >> (8 * di)) & 0xFF];
}
static U64 anti_att(const RB *b, int sq) {
    int di = (sq >> 3) + (sq & 7);
    return lineAtt[DIR_ANTI][sq][(b->rotR45 >> (8 * di)) & 0xFF];
}
static U64 rook_att(const RB *b, int sq) { return rank_att(b, sq) | file_att(b, sq); }
static U64 bishop_att(const RB *b, int sq) { return diag_att(b, sq) | anti_att(b, sq); }

static int attacked(const RB *b, int sq, int c) {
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

static int attacked_cached(const RB *b, int sq, int c, U64 rSet, U64 bSet) {
    U64 bit = 1ULL << sq;
    if (c == WHITE) {
        if ((sq & 7) != 0 && sq >= 9 && (b->by[WHITE][0] & (1ULL << (sq - 9)))) return 1;
        if ((sq & 7) != 7 && sq >= 7 && (b->by[WHITE][0] & (1ULL << (sq - 7)))) return 1;
    } else {
        if ((sq & 7) != 0 && sq <= 54 && (b->by[BLACK][0] & (1ULL << (sq + 7)))) return 1;
        if ((sq & 7) != 7 && sq <= 56 && (b->by[BLACK][0] & (1ULL << (sq + 9)))) return 1;
    }
    if (knight_att[sq] & b->by[c][T_KNIGHT - 1]) return 1;
    if (king_att[sq] & b->by[c][T_KING - 1]) return 1;
    if (rSet & bit) return 1;
    if (bSet & bit) return 1;
    return 0;
}

static void recalc_sets(RB *b, int c) {
    U64 r = 0, bs = 0, bb;
    bb = b->by[c][T_ROOK - 1] | b->by[c][T_QUEEN - 1];
    while (bb) {
        int s = port_ctzll(bb);
        bb &= bb - 1;
        r |= rook_att(b, s);
    }
    bb = b->by[c][T_BISHOP - 1] | b->by[c][T_QUEEN - 1];
    while (bb) {
        int s = port_ctzll(bb);
        bb &= bb - 1;
        bs |= bishop_att(b, s);
    }
    b->rSet[c] = r;
    b->bSet[c] = bs;
}

static void refresh_in_chk(RB *b) {
    int wk = port_ctzll(b->by[WHITE][T_KING - 1]);
    int bk = port_ctzll(b->by[BLACK][T_KING - 1]);
    b->in_chk[WHITE] = attacked_cached(b, wk, BLACK, b->rSet[BLACK], b->bSet[BLACK]);
    b->in_chk[BLACK] = attacked_cached(b, bk, WHITE, b->rSet[WHITE], b->bSet[WHITE]);
}

/* ------------------------------------------------------------------ */

static void rb_init(void *v) {
    static int built = 0;
    if (!built) {
        built = 1;
        build_tables();
    }
    RB *b = v;
    memset(b, 0, sizeof *b);
    b->ep = -1;
}

static int rb_from_fen(void *v, const char *fen) {
    Fen8 f8;
    if (!fen_parse(fen, &f8)) return 0;
    rb_init(v);
    RB *b = v;
    for (int i = 0; i < 64; i++) {
        int pc = f8.sq[i];
        if (!pc) continue;
        int side = (PCOL(pc) == WFLAG) ? WHITE : BLACK;
        int t = TypeIdx[pc];
        b->by[side][t - 1] |= 1ULL << i;
        b->piece_at[i] = (unsigned char)t;
    }
    rb_occ(b);
    recalc_sets(b, WHITE);
    recalc_sets(b, BLACK);
    refresh_in_chk(b);
    b->turn = f8.turn;
    b->flags = f8.flags;
    b->ep = f8.ep;
    return 1;
}

static void add_mv(int *mv, int *n, int from, int to, int pt, int pr, int cap,
                   int ca, int ep) {
    mv[(*n)++] = MV(from, to, pt, pr, cap, ca, ep);
}

/* caps_only: generate just captures, promotions and en passant (quiescence) */
static int gen_pseudo(const RB *b, int *mv, int caps_only) {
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
            int ct = b->piece_at[to2];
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
            int ct = b->piece_at[to];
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
            int ct = b->piece_at[to];
            add_mv(mv, &n, s, to, T_KING, 0, ct, 0, 0);
        }
        if (!caps_only && !attacked_cached(b, king, opp, b->rSet[opp], b->bSet[opp])) {
            if (b->flags & (me == WHITE ? CASTLE_WK : CASTLE_BK)) {
                if (!(occ & ((1ULL << (s + 1)) | (1ULL << (s + 2))))
                    && (b->by[me][3] & (1ULL << (s + 3)))
                    && !attacked_cached(b, s + 1, opp, b->rSet[opp], b->bSet[opp])
                    && !attacked_cached(b, s + 2, opp, b->rSet[opp], b->bSet[opp]))
                    add_mv(mv, &n, s, s + 2, T_KING, 0, 0, 1, 0);
            }
            if (b->flags & (me == WHITE ? CASTLE_WQ : CASTLE_BQ)) {
                if (!(occ & ((1ULL << (s - 1)) | (1ULL << (s - 2)) | (1ULL << (s - 3))))
                    && (b->by[me][3] & (1ULL << (s - 4)))
                    && !attacked_cached(b, s - 1, opp, b->rSet[opp], b->bSet[opp])
                    && !attacked_cached(b, s - 2, opp, b->rSet[opp], b->bSet[opp]))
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
            int ct = b->piece_at[to];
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
            int ct = b->piece_at[to];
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
            int ct = b->piece_at[to];
            add_mv(mv, &n, s, to, T_QUEEN, 0, ct, 0, 0);
        }
    }

    return n;
}

static void rb_make(void *v, int m) {
    RB *b = v;
    int from = MV_FROM(m), to = MV_TO(m), pt = MV_PTYPE(m);
    int pr = MV_PROMO(m), cap = MV_CAP(m);
    int me = b->turn, opp = me ^ 1;
    int push = (me == WHITE) ? 8 : -8;
    int ply = b->top++;
    Undo *u = &b->stack[ply];
    u->move = m;
    u->prev_ep = b->ep;
    u->prev_flags = b->flags;
    u->capture = cap ? (EngFlag[cap] | ((me == WHITE) ? BFLAG : WFLAG)) : 0;

    b->rsSt[ply][0] = b->rSet[0]; b->rsSt[ply][1] = b->rSet[1];
    b->bsSt[ply][0] = b->bSet[0]; b->bsSt[ply][1] = b->bSet[1];
    b->ckSt[ply][0] = b->in_chk[0]; b->ckSt[ply][1] = b->in_chk[1];

    int vac[4], nvac = 0, add[4], nadd = 0;
    U64 fromBB = 1ULL << from, toBB = 1ULL << to;

    if (MV_CASTLE(m)) {
        int r = from >> 3;
        int rf, rt;
        if ((to & 7) == 6) { rf = r * 8 + 7; rt = r * 8 + 5; }
        else               { rf = r * 8 + 0; rt = r * 8 + 3; }
        U64 rFromBB = 1ULL << rf, rToBB = 1ULL << rt;
        b->by[me][5] = (b->by[me][5] & ~fromBB) | toBB;
        b->by[me][3] = (b->by[me][3] & ~rFromBB) | rToBB;
        b->piece_at[from] = 0; b->piece_at[to] = T_KING;
        b->piece_at[rf] = 0;   b->piece_at[rt] = T_ROOK;
        vac[nvac++] = from; vac[nvac++] = rf;
        add[nadd++] = to;   add[nadd++] = rt;
    } else {
        if (MV_EP(m)) {
            int cpsq = to - push;
            b->by[opp][0] &= ~(1ULL << cpsq);
            b->piece_at[cpsq] = 0;
            vac[nvac++] = from; vac[nvac++] = cpsq;
            add[nadd++] = to;
        } else if (cap) {
            b->by[opp][cap - 1] &= ~toBB;
            vac[nvac++] = from;            /* to stays occupied: no toggle */
        } else {
            vac[nvac++] = from;
            add[nadd++] = to;
        }
        if (pr) {
            b->by[me][0] &= ~fromBB;
            b->by[me][pr - 1] |= toBB;
            b->piece_at[to] = (unsigned char)pr;
        } else {
            b->by[me][pt - 1] = (b->by[me][pt - 1] & ~fromBB) | toBB;
            b->piece_at[to] = (unsigned char)pt;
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

    for (int i = 0; i < nvac; i++) rot_toggle(b, vac[i]);
    for (int i = 0; i < nadd; i++) rot_toggle(b, add[i]);
    b->turn = opp;

    b->in_chk[opp] = attacked(b, port_ctzll(b->by[opp][T_KING - 1]), me);
}

static void rb_unmake(void *v, int m) {
    RB *b = v;
    (void)m;
    int ply = --b->top;
    Undo *u = &b->stack[ply];
    int from = MV_FROM(u->move), to = MV_TO(u->move);
    int pt = MV_PTYPE(u->move), pr = MV_PROMO(u->move);
    int me = b->turn ^ 1, opp = b->turn;
    int push = (me == WHITE) ? 8 : -8;
    U64 fromBB = 1ULL << from, toBB = 1ULL << to;

    int vac[4], nvac = 0, add[4], nadd = 0;

    if (MV_CASTLE(u->move)) {
        int r = from >> 3;
        int rf, rt;
        if ((to & 7) == 6) { rf = r * 8 + 7; rt = r * 8 + 5; }
        else               { rf = r * 8 + 0; rt = r * 8 + 3; }
        U64 rFromBB = 1ULL << rf, rToBB = 1ULL << rt;
        b->by[me][5] = (b->by[me][5] & ~toBB) | fromBB;
        b->by[me][3] = (b->by[me][3] & ~rToBB) | rFromBB;
        b->piece_at[to] = 0; b->piece_at[rt] = 0;
        b->piece_at[from] = T_KING; b->piece_at[rf] = T_ROOK;
        vac[nvac++] = to;   vac[nvac++] = rt;
        add[nadd++] = from; add[nadd++] = rf;
    } else {
        if (pr) {
            b->by[me][pr - 1] &= ~toBB;
            b->by[me][0] |= fromBB;
        } else {
            b->by[me][pt - 1] = (b->by[me][pt - 1] & ~toBB) | fromBB;
        }
        b->piece_at[from] = (unsigned char)pt;   /* T_PAWN if promotion */
        if (MV_EP(u->move)) {
            int cpsq = to - push;
            b->by[opp][0] |= 1ULL << cpsq;
            b->piece_at[cpsq] = T_PAWN;
            b->piece_at[to] = 0;
            vac[nvac++] = to;
            add[nadd++] = from; add[nadd++] = cpsq;
        } else if (u->capture) {
            int t = TypeIdx[PTYPE(u->capture)];
            b->by[opp][t - 1] |= toBB;
            b->piece_at[to] = (unsigned char)t;
            add[nadd++] = from;                 /* to already occupied again */
        } else {
            b->piece_at[to] = 0;
            vac[nvac++] = to;
            add[nadd++] = from;
        }
    }
    b->ep = u->prev_ep;
    b->flags = u->prev_flags;

    for (int i = 0; i < nvac; i++) rot_toggle(b, vac[i]);
    for (int i = 0; i < nadd; i++) rot_toggle(b, add[i]);
    b->turn = me;

    b->rSet[0] = b->rsSt[ply][0]; b->rSet[1] = b->rsSt[ply][1];
    b->bSet[0] = b->bsSt[ply][0]; b->bSet[1] = b->bsSt[ply][1];
    b->in_chk[0] = b->ckSt[ply][0]; b->in_chk[1] = b->ckSt[ply][1];
}

static int rb_legal_filter(RB *b, const int *pseudo, int n, int *mv) {
    int mover = b->turn, opp = mover ^ 1;
    int king = port_ctzll(b->by[mover][5]);
    int incheck = b->in_chk[mover];
    recalc_sets(b, opp);      /* sets for the side attacking the mover's king */

    if (incheck) {
        int out = 0;
        for (int i = 0; i < n; i++) {
            rb_make(b, pseudo[i]);
            if (!attacked(b, port_ctzll(b->by[mover][5]), opp)) mv[out++] = pseudo[i];
            rb_unmake(b, pseudo[i]);
        }
        return out;
    }

    U64 ownAll = 0;
    for (int i = 0; i < 6; i++) ownAll |= b->by[mover][i];
    U64 pin[64];
    memset(pin, 0, sizeof pin);
    for (int di = 0; di < 8; di++) {
        U64 blockers = b->occ & dirRay[di][king];
        if (!blockers) continue;
        int f1, f2;
        U64 rest;
        if (dirNeg[di]) {
            /* ray runs toward lower indices: nearest blocker is the msb */
            f1 = 63 - port_clzll(blockers);
            rest = blockers & ((1ULL << f1) - 1);
        } else {
            f1 = port_ctzll(blockers);
            rest = blockers & (blockers - 1);
        }
        if (!(ownAll & (1ULL << f1))) continue;
        if (!rest) continue;
        f2 = dirNeg[di] ? (63 - port_clzll(rest)) : port_ctzll(rest);
        if (ownAll & (1ULL << f2)) continue;
        int t2 = b->piece_at[f2];
        int ok = (di < 4) ? (t2 == T_ROOK || t2 == T_QUEEN)
                          : (t2 == T_BISHOP || t2 == T_QUEEN);
        if (!ok) continue;
        int dr = D8[di][0], df = D8[di][1];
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
            if (MV_CASTLE(m) || !attacked_cached(b, to, opp,
                                                b->rSet[opp], b->bSet[opp])) mv[out++] = m;
        } else if (MV_EP(m)) {
            rb_make(b, m);
            if (!attacked(b, king, opp)) mv[out++] = m;
            rb_unmake(b, m);
        } else if (pin[from]) {
            if (pin[from] & (1ULL << to)) mv[out++] = m;
        } else {
            mv[out++] = m;
        }
    }
    return out;
}

static int rb_gen_legal(void *v, int *mv) {
    RB *b = v;
    recalc_sets(b, b->turn ^ 1);   /* gen_pseudo castle checks need fresh sets */
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 0);
    return rb_legal_filter(b, pseudo, n, mv);
}

/* captures + promotions only, for the quiescence search */
static int rb_gen_caps(void *v, int *mv) {
    RB *b = v;
    recalc_sets(b, b->turn ^ 1);
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 1);
    return rb_legal_filter(b, pseudo, n, mv);
}

static U64 rb_perft(void *v, int depth) {
    RB *b = v;
    if (depth == 0) return 1;
    int mv[MAX_MOVES];
    int n = rb_gen_legal(b, mv);
    if (depth == 1 && g_perft_bulk) return (U64)n;
    U64 nodes = 0;
    for (int i = 0; i < n; i++) {
        rb_make(b, mv[i]);
        nodes += rb_perft(b, depth - 1);
        rb_unmake(b, mv[i]);
    }
    return nodes;
}

static void rb_move_uci(int m, char *buf) {
    move_to_uci8(MV_FROM(m), MV_TO(m), MV_PROMO(m), buf);
}

static int rb_eval(void *v) {
    const RB *b = v;
    int score = 0;   /* white point of view */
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

static int rb_in_check(void *v) {
    const RB *b = v;
    return b->in_chk[b->turn];
}

static U64 rb_mobility(void *v, int color) {
    RB *b = v;
    int save = b->turn;
    b->turn = color;
    int mv[MAX_MOVES];
    int n = rb_gen_legal(b, mv);
    b->turn = save;
    U64 atk = 0;
    for (int i = 0; i < n; i++) atk |= 1ULL << MV_TO(mv[i]);
    return port_popcountll(atk);
}

const Engine engine_rotated = {
    "Rotated Bitboards",
    sizeof(RB), rb_init, rb_from_fen, rb_gen_legal, rb_mobility,
    rb_make, rb_unmake, rb_perft, rb_move_uci, rb_eval, rb_in_check,
    rb_gen_caps
};
