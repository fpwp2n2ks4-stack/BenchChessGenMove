#include "eng.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Occupancy of any Line.  A line's occupancy is folded into a dense   */
/* 8-bit index with parallel-prefix shifts (no 64-bit multiply); the   */
/* index keys a per-square 256-entry attack table.  Ranks come from a  */
/* straight extract, files/diagonals/anti-diagonals use the collapsed- */
/* ranks fold.  Coordinates are 8x8; bitboard bit 0 = a1.              */
/* ------------------------------------------------------------------ */

typedef struct {
    U64 by[2][6];    /* bitboards: 0 pawn, 1 knight, 2 bishop, 3 rook, 4 queen, 5 king */
    U64 occ;
    int turn, flags, ep;   /* ep: 8x8 square or -1 */
    Undo stack[512];
    int top;
} OL;

enum { DIR_RANK, DIR_FILE, DIR_DIAG, DIR_ANTI };

static U64 knight_att[64], king_att[64], pawn_att[2][64];
static U64 lineMask[4][64];
static U64 lineAtt[4][64][256];   /* direction, square, 8-bit line-occupancy index */

static const U64 aFile = 0x0101010101010101ULL;

static int ln[4][64][8];          /* canonical line square lists, -1 = off board */
static int lpos[4][64];           /* piece position index within its line */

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

/* collapse the a-file column / any line along files to a dense byte */
static int collapsed_ranks(U64 b) {
    b |= b >> 4;
    b |= b >> 2;
    b |= b >> 1;
    b &= aFile;
    b |= b >> 7;
    b |= b >> 14;
    b |= b >> 28;
    return (int)(b & 0xFF);
}

static int line_index(int dir, int sq, U64 occ) {
    if (dir == DIR_RANK) return (int)((occ >> (8 * (sq >> 3))) & 0xFF);
    if (dir == DIR_FILE) {
        U64 b = (occ >> (sq & 7)) & aFile;
        b |= b >> 7;
        b |= b >> 14;
        b |= b >> 28;
        return (int)(b & 0xFF);
    }
    return collapsed_ranks(occ & lineMask[dir][sq]);
}

static void build_tables(void) {
    for (int sq = 0; sq < 64; sq++) {
        int r = sq >> 3, f = sq & 7;
        for (int i = 0; i < 8; i++) ln[DIR_RANK][sq][i] = r * 8 + i;
        for (int i = 0; i < 8; i++) ln[DIR_FILE][sq][i] = i * 8 + f;
        for (int i = 0; i < 8; i++) {
            int rr = r - f + i, ff = i;
            ln[DIR_DIAG][sq][i] = (rr >= 0 && rr <= 7 && ff >= 0 && ff <= 7) ? rr * 8 + ff : -1;
        }
        for (int i = 0; i < 8; i++) {
            int rr = r + f - i, ff = i;
            ln[DIR_ANTI][sq][i] = (rr >= 0 && rr <= 7 && ff >= 0 && ff <= 7) ? rr * 8 + ff : -1;
        }
        lpos[DIR_RANK][sq] = f;
        lpos[DIR_FILE][sq] = r;
        lpos[DIR_DIAG][sq] = f;
        lpos[DIR_ANTI][sq] = f;
        for (int dir = 0; dir < 4; dir++) {
            U64 m = 0;
            for (int i = 0; i < 8; i++)
                if (ln[dir][sq][i] >= 0) m |= 1ULL << ln[dir][sq][i];
            lineMask[dir][sq] = m;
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

    /* attack tables keyed by the fold result of the line-occupancy byte */
    for (int sq = 0; sq < 64; sq++) {
        for (int dir = 0; dir < 4; dir++) {
            for (int idx = 0; idx < 256; idx++) {
                lineAtt[dir][sq][idx] = 0;
                for (int byte = 0; byte < 256 && lineAtt[dir][sq][idx] == 0; byte++) {
                    U64 lineocc = 0;
                    for (int i = 0; i < 8; i++)
                        if (ln[dir][sq][i] >= 0 && (byte & (1 << i)))
                            lineocc |= 1ULL << ln[dir][sq][i];
                    if (line_index(dir, sq, lineocc) == idx)
                        lineAtt[dir][sq][idx] = line_attack(dir, sq, byte);
                }
            }
        }
    }
}

static U64 rank_att(const OL *b, int sq) {
    return lineAtt[DIR_RANK][sq][line_index(DIR_RANK, sq, b->occ)];
}
static U64 file_att(const OL *b, int sq) {
    return lineAtt[DIR_FILE][sq][line_index(DIR_FILE, sq, b->occ)];
}
static U64 diag_att(const OL *b, int sq) {
    return lineAtt[DIR_DIAG][sq][line_index(DIR_DIAG, sq, b->occ)];
}
static U64 anti_att(const OL *b, int sq) {
    return lineAtt[DIR_ANTI][sq][line_index(DIR_ANTI, sq, b->occ)];
}
static U64 rook_att(const OL *b, int sq) { return rank_att(b, sq) | file_att(b, sq); }
static U64 bishop_att(const OL *b, int sq) { return diag_att(b, sq) | anti_att(b, sq); }

/* ------------------------------------------------------------------ */

static void ol_occ(OL *b) {
    U64 o = 0;
    for (int i = 0; i < 6; i++) o |= b->by[0][i] | b->by[1][i];
    b->occ = o;
}

static void ol_init(void *v) {
    static int built = 0;
    if (!built) {
        built = 1;
        build_tables();
    }
    OL *b = v;
    memset(b, 0, sizeof *b);
    b->ep = -1;
}

static int ol_from_fen(void *v, const char *fen) {
    Fen8 f8;
    if (!fen_parse(fen, &f8)) return 0;
    ol_init(v);
    OL *b = v;
    for (int i = 0; i < 64; i++) {
        int pc = f8.sq[i];
        if (!pc) continue;
        int side = (PCOL(pc) == WFLAG) ? WHITE : BLACK;
        int t = TypeIdx[pc];
        b->by[side][t - 1] |= 1ULL << i;
    }
    ol_occ(b);
    b->turn = f8.turn;
    b->flags = f8.flags;
    b->ep = f8.ep;
    return 1;
}

static int attacked(const OL *b, int sq, int c) {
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

static int cap_type(const OL *b, int opp, int sq) {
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
static int gen_pseudo(const OL *b, int *mv, int caps_only) {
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

static void ol_make(void *v, int m) {
    OL *b = v;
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
    ol_occ(b);
    b->turn = opp;
}

static void ol_unmake(void *v, int m) {
    OL *b = v;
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
    ol_occ(b);
    b->turn = me;
}

static int ol_legal_filter(OL *b, const int *pseudo, int n, int *mv) {
    int mover = b->turn, opp = mover ^ 1;
    int king = port_ctzll(b->by[mover][5]);
    int incheck = attacked(b, king, opp);

    if (incheck) {
        int out = 0;
        for (int i = 0; i < n; i++) {
            ol_make(b, pseudo[i]);
            if (!attacked(b, port_ctzll(b->by[mover][5]), opp)) mv[out++] = pseudo[i];
            ol_unmake(b, pseudo[i]);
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
            ol_make(b, m);
            if (!attacked(b, king, opp)) mv[out++] = m;
            ol_unmake(b, m);
        } else if (pin[from]) {
            if (pin[from] & (1ULL << to)) mv[out++] = m;
        } else {
            mv[out++] = m;
        }
    }
    return out;
}

static int ol_gen_legal(void *v, int *mv) {
    OL *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 0);
    return ol_legal_filter(b, pseudo, n, mv);
}

/* captures + promotions only, for the quiescence search */
static int ol_gen_caps(void *v, int *mv) {
    OL *b = v;
    int pseudo[MAX_MOVES];
    int n = gen_pseudo(b, pseudo, 1);
    return ol_legal_filter(b, pseudo, n, mv);
}

static U64 ol_perft(void *v, int depth) {
    OL *b = v;
    if (depth == 0) return 1;
    int mv[MAX_MOVES];
    int n = ol_gen_legal(b, mv);
    if (depth == 1 && g_perft_bulk) return (U64)n;
    U64 nodes = 0;
    for (int i = 0; i < n; i++) {
        ol_make(b, mv[i]);
        nodes += ol_perft(b, depth - 1);
        ol_unmake(b, mv[i]);
    }
    return nodes;
}

static void ol_move_uci(int m, char *buf) {
    move_to_uci8(MV_FROM(m), MV_TO(m), MV_PROMO(m), buf);
}

static U64 ol_mobility(void *v, int color) {
    OL *b = v;
    int save = b->turn;
    b->turn = color;
    int mv[MAX_MOVES];
    int n = ol_gen_legal(b, mv);
    b->turn = save;
    U64 atk = 0;
    for (int i = 0; i < n; i++) atk |= 1ULL << MV_TO(mv[i]);
    return port_popcountll(atk);
}

static int ol_eval(void *v) {
    const OL *b = v;
    int score = 0;
    for (int c = 0; c < 2; c++)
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
    return (b->turn == WHITE) ? score : -score;
}

static int ol_in_check(void *v) {
    const OL *b = v;
    int king = port_ctzll(b->by[b->turn][T_KING - 1]);
    return attacked(b, king, b->turn ^ 1);
}

const Engine engine_oline = {
    "Occupancy of any Line",
    sizeof(OL), ol_init, ol_from_fen, ol_gen_legal, ol_mobility,
    ol_make, ol_unmake, ol_perft, ol_move_uci, ol_eval, ol_in_check,
    ol_gen_caps
};
