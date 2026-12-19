/* 16x16 mailbox engine, fully self-contained.  The move generator that
   used to live in ../16x16/chess.c is embedded here so the engine has no
   dependency on the external 16x16 directory.
   Board geometry: 16 x 16 mailbox, real board occupies files/ranks 4..11.
   square = (rank << 4) | file.  A square is on the board iff
   ((sq - 0x44) & 0x88) == 0. */

#include "eng.h"

#include <string.h>

#define FILE_A 0x04
#define FILE_H 0x0B
#define RANK_1 0x04
#define RANK_8 0x0B

#define A1 0x44
#define B1 0x45
#define C1 0x46
#define D1 0x47
#define E1 0x48
#define F1 0x49
#define G1 0x4A
#define H1 0x4B
#define A8 0xB4
#define B8 0xB5
#define C8 0xB6
#define D8 0xB7
#define E8 0xB8
#define F8 0xB9
#define G8 0xBA
#define H8 0xBB

#define SQUARE_FILE(sq)  ((sq) & 0x0F)
#define SQUARE_RANK(sq)  ((sq) >> 4)
#define FLAG_OF(colour)  ((colour) == WHITE ? WFLAG : BFLAG)
#define PIECE_IS_SLIDER(pc) (((PTYPE(pc)) & (BISHOP | ROOK)) != 0)

typedef struct {
    int square[256];   /* 16x16 mailbox */
    int list[2][32];   /* piece square lists per colour (16 + up to 8 promoted) */
    int list_size[2];
    int pos[256];      /* square -> index in list, or -1 */
    int king[2];
    int turn;          /* WHITE or BLACK */
    int flags;         /* castling rights */
    int ep;            /* en passant target square, or 0 (none; no valid square is < 0x44) */
    int halfmove;
    int fullmove;
} Board;

static int CastleMask[256];
static int CastleIndex[256];
static const int castleKingFrom[4] = { E1, E1, E8, E8 };
static const int castleKingTo[4]   = { G1, C1, G8, C8 };
static const int castleRookFrom[4] = { H1, A1, H8, A8 };
static const int castleRookTo[4]   = { F1, D1, F8, D8 };
static int AttackMask[512];
static int DeltaIncLine[512];

static const int KnightInc[8] = { -33, -31, -18, -14, 14, 18, 31, 33 };
static const int BishopInc[4] = { -17, -15, 15, 17 };
static const int RookInc[4]   = { -16, -1, 1, 16 };
static const int QueenInc[8]  = { -17, -16, -15, -1, 1, 15, 16, 17 };
static const int KingInc[8]   = { -17, -16, -15, -1, 1, 15, 16, 17 };

static void x16_init_tables(void) {
    for (int d = 0; d < 512; d++) {
        AttackMask[d] = 0;
        DeltaIncLine[d] = 0;
    }
    for (int d = 0; d < 256; d++) {
        CastleIndex[d] = -1;
        CastleMask[d] = 0;
    }

    {
        const int *dirs[2] = { BishopInc, RookInc };
        int typecode[2] = { BISHOP, ROOK };
        for (int s = 0; s < 2; s++) {
            for (int i = 0; i < 4; i++) {
                int inc = dirs[s][i];
                for (int dist = 1; dist < 8; dist++) {
                    int delta = inc * dist;
                    DeltaIncLine[delta + 256] = inc;
                    AttackMask[delta + 256] |= typecode[s];
                }
            }
        }
    }

    for (int i = 0; i < 8; i++) {
        AttackMask[KnightInc[i] + 256] |= KNIGHT;
        AttackMask[KingInc[i] + 256] |= KING;
    }

    {
        static const struct { int sq; int mask; } cr[] = {
            { E1, 3 }, { H1, 1 }, { A1, 2 }, { E8, 12 }, { H8, 4 }, { A8, 8 }
        };
        for (unsigned i = 0; i < sizeof(cr) / sizeof(cr[0]); i++)
            CastleMask[cr[i].sq] = cr[i].mask;
    }

    for (int i = 0; i < 4; i++)
        CastleIndex[castleKingTo[i]] = i;
}

static void board_reset(Board *b) {
    memset(b, 0, sizeof(*b));
    for (int i = 0; i < 256; i++) {
        b->square[i] = EDGE;
        b->pos[i] = -1;
    }
    for (int file = FILE_A; file <= FILE_H; file++)
        for (int rank = RANK_1; rank <= RANK_8; rank++)
            b->square[(rank << 4) | file] = EMPTY;
    b->king[0] = b->king[1] = 0;
}

static void place_piece(Board *b, int sq, int pc) {
    int c = (pc & BFLAG) ? BLACK : WHITE;
    b->square[sq] = pc;
    b->list[c][b->list_size[c]++] = sq;
    b->pos[sq] = b->list_size[c] - 1;
    if (PTYPE(pc) == KING)
        b->king[c] = sq;
}

static int board_from_fen(Board *b, const char *fen) {
    Fen8 f8;
    if (!fen_parse(fen, &f8)) return 0;
    board_reset(b);
    for (int i = 0; i < 64; i++) {
        int pc = f8.sq[i];
        if (!pc) continue;
        int sq = ((RANK_1 + (i >> 3)) << 4) | (FILE_A + (i & 7));
        place_piece(b, sq, pc);
    }
    b->turn = f8.turn;
    b->flags = f8.flags;
    b->ep = (f8.ep >= 0) ? ((RANK_1 + (f8.ep >> 3)) << 4) | (FILE_A + (f8.ep & 7)) : 0;
    return 1;
}

static inline void remove_sq(Board *b, int colour, int sq) {
    int idx = b->pos[sq];
    int last = --b->list_size[colour];
    int last_sq = b->list[colour][last];
    b->list[colour][idx] = last_sq;
    b->pos[last_sq] = idx;
    b->pos[sq] = -1;
}

static inline void add_sq(Board *b, int colour, int sq) {
    int idx = b->list_size[colour]++;
    b->list[colour][idx] = sq;
    b->pos[sq] = idx;
}

static void make(Board *b, int move, Undo *u) {
    int from = MV_FROM(move), to = MV_TO(move);
    int tidx = MV_PTYPE(move), promo = MV_PROMO(move), cap = MV_CAP(move);
    int me = b->turn, opp = me ^ 1;
    int inc = (me == WHITE) ? 16 : -16;
    int mcode = EngFlag[tidx] | FLAG_OF(me);

    u->move = move;
    u->capture = cap ? (EngFlag[cap] | FLAG_OF(opp)) : 0;
    u->prev_ep = b->ep;
    u->prev_flags = b->flags;

    if (MV_CASTLE(move)) {
        int side = CastleIndex[to];
        int kfrom = castleKingFrom[side], kto = castleKingTo[side];
        int rfrom = castleRookFrom[side], rto = castleRookTo[side];
        int ki = b->pos[kfrom], ri = b->pos[rfrom];
        b->square[kfrom] = EMPTY;
        b->square[rfrom] = EMPTY;
        b->square[kto] = KING | FLAG_OF(me);
        b->square[rto] = ROOK | FLAG_OF(me);
        b->list[me][ki] = kto;
        b->list[me][ri] = rto;
        b->pos[kfrom] = -1;
        b->pos[rfrom] = -1;
        b->pos[kto] = ki;
        b->pos[rto] = ri;
        b->king[me] = kto;
    } else {
        int idx = b->pos[from];
        b->list[me][idx] = to;
        b->pos[from] = -1;
        if (cap) {
            int csq = MV_EP(move) ? (to - inc) : to;
            b->square[csq] = EMPTY;
            remove_sq(b, opp, csq);
        }
        b->pos[to] = idx;
        b->square[from] = EMPTY;
        b->square[to] = promo ? (EngFlag[promo] | FLAG_OF(me)) : mcode;
        if (tidx == T_KING)
            b->king[me] = to;
    }

    if (tidx == T_KING || tidx == T_ROOK)
        b->flags &= ~CastleMask[from];
    if (cap == T_ROOK)
        b->flags &= ~CastleMask[to];

    b->ep = (tidx == T_PAWN && (to - from) == 2 * inc) ? (from + inc) : 0;

    b->turn = opp;
}

static void unmake(Board *b, int move, Undo *u) {
    int from = MV_FROM(move), to = MV_TO(move);
    int tidx = MV_PTYPE(move), promo = MV_PROMO(move);
    int me = b->turn ^ 1, opp = b->turn;
    int inc = (me == WHITE) ? 16 : -16;

    if (MV_CASTLE(move)) {
        int side = CastleIndex[to];
        int kfrom = castleKingFrom[side], kto = castleKingTo[side];
        int rfrom = castleRookFrom[side], rto = castleRookTo[side];
        int ki = b->pos[kto], ri = b->pos[rto];
        b->square[kto] = EMPTY;
        b->square[rto] = EMPTY;
        b->square[kfrom] = KING | FLAG_OF(me);
        b->square[rfrom] = ROOK | FLAG_OF(me);
        b->list[me][ki] = kfrom;
        b->list[me][ri] = rfrom;
        b->pos[kto] = -1;
        b->pos[rto] = -1;
        b->pos[kfrom] = ki;
        b->pos[rfrom] = ri;
        b->king[me] = kfrom;
    } else {
        int idx = b->pos[to];
        b->list[me][idx] = from;
        b->pos[from] = idx;
        if (MV_EP(move)) {
            b->square[to] = EMPTY;
            b->square[to - inc] = PAWN | FLAG_OF(opp);
            b->pos[to] = -1;
            add_sq(b, opp, to - inc);
        } else if (u->capture) {
            b->square[to] = u->capture;
            add_sq(b, opp, to);
        } else {
            b->square[to] = EMPTY;
            b->pos[to] = -1;
        }
        b->square[from] = promo ? (PAWN | FLAG_OF(me)) : (EngFlag[tidx] | FLAG_OF(me));
        if (tidx == T_KING)
            b->king[me] = from;
    }

    b->ep = u->prev_ep;
    b->flags = u->prev_flags;
    b->turn = me;
}

static int is_attacked(const Board *b, int sq, int colour) {
    if (colour == WHITE) {
        if (b->square[sq - 17] == WP || b->square[sq - 15] == WP)
            return 1;
    } else {
        if (b->square[sq + 17] == BP || b->square[sq + 15] == BP)
            return 1;
    }

    for (int i = 0; i < b->list_size[colour]; i++) {
        int from = b->list[colour][i];
        int pc = b->square[from];
        int delta = sq - from;
        if (!(AttackMask[delta + 256] & PTYPE(pc)))
            continue;
        if (PIECE_IS_SLIDER(pc)) {
            int inc = DeltaIncLine[delta + 256];
            int s = from + inc;
            while (b->square[s] == EMPTY && s != sq)
                s += inc;
            if (s == sq)
                return 1;
        } else {
            return 1;
        }
    }
    return 0;
}

/* Find checkers of the king and pins of own pieces in one pass over the
   enemy piece list.  Returns the number of checkers (0..2). */
static inline int checks_and_pins(const Board *b, int king, int me, int opp,
                                  int *cs, int *cl, int *pin_dir) {
    int n = 0;

    if (me == WHITE) {
        if (b->square[king + 17] == BP) { cs[n] = king + 17; cl[n] = 0; n++; }
        if (n < 2 && b->square[king + 15] == BP) { cs[n] = king + 15; cl[n] = 0; n++; }
    } else {
        if (b->square[king - 17] == WP) { cs[n] = king - 17; cl[n] = 0; n++; }
        if (n < 2 && b->square[king - 15] == WP) { cs[n] = king - 15; cl[n] = 0; n++; }
    }

    for (int i = 0; i < b->list_size[opp]; i++) {
        int from = b->list[opp][i];
        int pc = b->square[from];

        if (PIECE_IS_SLIDER(pc)) {
            int delta = from - king;
            int inc = (AttackMask[delta + 256] & PTYPE(pc))
                          ? DeltaIncLine[delta + 256] : 0;
            if (inc) {
                int sq = king + inc;
                while (b->square[sq] == EMPTY)
                    sq += inc;
                if (sq == from) {
                    if (n < 2) { cs[n] = from; cl[n] = inc; n++; }
                } else if (PCOL(b->square[sq]) == FLAG_OF(me)) {
                    int p = sq + inc;
                    while (b->square[p] == EMPTY)
                        p += inc;
                    if (p == from)
                        pin_dir[sq] = inc;
                }
                continue;
            }
        }

        if (n < 2) {
            int delta = king - from;
            if (AttackMask[delta + 256] & PTYPE(pc)) {
                cs[n] = from;
                cl[n] = 0;
                n++;
            }
        }
    }
    return n;
}

/* After an en passant capture the ep square is occupied by our pawn while the
   departure square and the captured pawn's square are vacated.  Only a slider
   ray through one of those two vacated squares can newly attack the king.  The
   walk runs from the king outward: the two vacated squares read empty, the ep
   square reads occupied (our pawn lands there). */
static inline int ep_exposes_king(const Board *b, int king, int ep, int vac,
                                  int vac2, int opp) {
    int delta = vac - king;
    int typebit = AttackMask[delta + 256];
    if (!(typebit & (BISHOP | ROOK)))
        return 0;
    int inc = DeltaIncLine[delta + 256];
    int s = king + inc;
    for (;;) {
        if (s == ep)
            return 0;
        int pc = (s == vac || s == vac2) ? EMPTY : b->square[s];
        if (pc != EMPTY) {
            return pc != EDGE && PCOL(pc) == FLAG_OF(opp)
                && (PTYPE(pc) & typebit & (BISHOP | ROOK));
        }
        s += inc;
    }
}

static inline void try_add(Board *b, int *list, int *n,
                           int from, int to, int tidx, int cap_idx, int promo,
                           int pin, int king, int nchk, int cs, int cl) {
    (void)b;
    if (pin && DeltaIncLine[to - king + 256] != pin)
        return;
    if (nchk == 1 && to != cs
        && !(cl && DeltaIncLine[to - king + 256] == cl
             && (to - king) * cl > 0
             && (to - king) * (to - king) < (cs - king) * (cs - king)))
        return;
    list[(*n)++] = MV(from, to, tidx, promo, cap_idx, 0, 0);
}

static inline void add_pawn_target(Board *b, int *list, int *n, int from, int to,
                                   int cap_idx, int pin, int king, int nchk, int cs, int cl,
                                   int prom_rank) {
    if (SQUARE_RANK(to) == prom_rank) {
        try_add(b, list, n, from, to, T_PAWN, cap_idx, T_QUEEN, pin, king, nchk, cs, cl);
        try_add(b, list, n, from, to, T_PAWN, cap_idx, T_KNIGHT, pin, king, nchk, cs, cl);
        try_add(b, list, n, from, to, T_PAWN, cap_idx, T_ROOK, pin, king, nchk, cs, cl);
        try_add(b, list, n, from, to, T_PAWN, cap_idx, T_BISHOP, pin, king, nchk, cs, cl);
    } else {
        try_add(b, list, n, from, to, T_PAWN, cap_idx, 0, pin, king, nchk, cs, cl);
    }
}

static int gen_legal_moves(Board *b, int *list) {
    int me = b->turn, opp = me ^ 1;
    int king = b->king[me];
    int opp_flag = FLAG_OF(opp);
    int inc = (me == WHITE) ? 16 : -16;
    int rank2 = (me == WHITE) ? 0x05 : 0x0A;
    int prom_rank = (me == WHITE) ? 0x0B : 0x04;
    int pin_dir[256];
    int cs[2], cl[2];
    int n = 0;

    for (int i = 0; i < b->list_size[me]; i++)
        pin_dir[b->list[me][i]] = 0;
    int nchk = checks_and_pins(b, king, me, opp, cs, cl, pin_dir);

    {
        int kcode = b->square[king];
        b->square[king] = EMPTY;
        for (int i = 0; i < 8; i++) {
            int to = king + KingInc[i];
            int cap = b->square[to];
            if (cap == EMPTY || (cap & CMASK) == opp_flag) {
                if (!is_attacked(b, to, opp))
                    list[n++] = MV(king, to, T_KING, 0, cap ? TypeIdx[cap] : 0, 0, 0);
            }
        }
        b->square[king] = kcode;
    }

    if (nchk == 0) {
        if (b->square[king + 1] == EMPTY && b->square[king + 2] == EMPTY
            && (b->flags & (me == WHITE ? CASTLE_WK : CASTLE_BK))
            && !is_attacked(b, king + 1, opp) && !is_attacked(b, king + 2, opp))
            list[n++] = MV(king, king + 2, T_KING, 0, 0, 1, 0);
        if (b->square[king - 1] == EMPTY && b->square[king - 2] == EMPTY
            && b->square[king - 3] == EMPTY
            && (b->flags & (me == WHITE ? CASTLE_WQ : CASTLE_BQ))
            && !is_attacked(b, king - 1, opp) && !is_attacked(b, king - 2, opp))
            list[n++] = MV(king, king - 2, T_KING, 0, 0, 1, 0);
    }

    if (nchk <= 1) {
        int cchk = cs[0], cline = cl[0];

        for (int li = 0; li < b->list_size[me]; li++) {
            int from = b->list[me][li];
            int pc = b->square[from];
            int tidx = TypeIdx[pc];
            int pin = pin_dir[from];

            if (tidx == T_PAWN) {
                int to;
                int cap;

                to = from + inc - 1;
                cap = b->square[to];
                if ((cap & CMASK) == opp_flag)
                    add_pawn_target(b, list, &n, from, to, TypeIdx[cap], pin,
                                    king, nchk, cchk, cline, prom_rank);

                to = from + inc + 1;
                cap = b->square[to];
                if ((cap & CMASK) == opp_flag)
                    add_pawn_target(b, list, &n, from, to, TypeIdx[cap], pin,
                                    king, nchk, cchk, cline, prom_rank);

                to = from + inc;
                if (b->square[to] == EMPTY) {
                    add_pawn_target(b, list, &n, from, to, 0, pin,
                                    king, nchk, cchk, cline, prom_rank);
                    if (SQUARE_RANK(from) == rank2) {
                        to = from + 2 * inc;
                        if (b->square[to] == EMPTY)
                            try_add(b, list, &n, from, to, T_PAWN, 0, 0, pin,
                                    king, nchk, cchk, cline);
                    }
                }
            } else if (tidx == T_KNIGHT) {
                for (int i = 0; i < 8; i++) {
                    int to = from + KnightInc[i];
                    int cap = b->square[to];
                    if (cap == EMPTY || (cap & CMASK) == opp_flag)
                        try_add(b, list, &n, from, to, T_KNIGHT,
                                cap ? TypeIdx[cap] : 0, 0, pin, king, nchk, cchk, cline);
                }
            } else if (tidx == T_BISHOP || tidx == T_ROOK || tidx == T_QUEEN) {
                const int *dirs = (tidx == T_BISHOP) ? BishopInc
                               : (tidx == T_ROOK) ? RookInc : QueenInc;
                int ndir = (tidx == T_QUEEN) ? 8 : 4;
                for (int i = 0; i < ndir; i++) {
                    int to = from + dirs[i];
                    int cap = b->square[to];
                    while (cap == EMPTY) {
                        try_add(b, list, &n, from, to, tidx, 0, 0, pin,
                                king, nchk, cchk, cline);
                        to += dirs[i];
                        cap = b->square[to];
                    }
                    if ((cap & CMASK) == opp_flag)
                        try_add(b, list, &n, from, to, tidx, TypeIdx[cap], 0,
                                pin, king, nchk, cchk, cline);
                }
            }
        }

        if (b->ep) {
            int ep = b->ep;
            int pawn = PAWN | FLAG_OF(me);
            int csq = ep - inc;
            int f1 = ep - inc - 1;
            int f2 = ep - inc + 1;
            int can = (nchk == 0) || (nchk == 1 && cs[0] == csq);
            if (can) {
                if (b->square[f1] == pawn
                    && !ep_exposes_king(b, king, ep, f1, csq, opp)
                    && !ep_exposes_king(b, king, ep, csq, f1, opp))
                    list[n++] = MV(f1, ep, T_PAWN, 0, T_PAWN, 0, 1);
                if (b->square[f2] == pawn
                    && !ep_exposes_king(b, king, ep, f2, csq, opp)
                    && !ep_exposes_king(b, king, ep, csq, f2, opp))
                    list[n++] = MV(f2, ep, T_PAWN, 0, T_PAWN, 0, 1);
            }
        }
    }

    return n;
}

static U64 perft(Board *b, int depth) {
    if (depth == 0)
        return 1;
    int list[MAX_MOVES];
    int n = gen_legal_moves(b, list);
    if (depth == 1 && g_perft_bulk)
        return (U64)n;
    U64 nodes = 0;
    Undo u;
    for (int i = 0; i < n; i++) {
        int m = list[i];
        make(b, m, &u);
        nodes += perft(b, depth - 1);
        unmake(b, m, &u);
    }
    return nodes;
}

/* ------------------------------------------------------------------ */
/* Engine interface                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    Board b;
    Undo stack[512];
    int top;
} A16;

static void a16_init(void *v) {
    static int inited = 0;
    if (!inited) {
        x16_init_tables();
        inited = 1;
    }
    A16 *w = v;
    board_reset(&w->b);
    w->top = 0;
}

static int a16_from_fen(void *v, const char *fen) {
    A16 *w = v;
    a16_init(w);
    return board_from_fen(&w->b, fen);
}

static int a16_gen_legal(void *v, int *moves) {
    A16 *w = v;
    return gen_legal_moves(&w->b, moves);
}

static void a16_make(void *v, int move) {
    A16 *w = v;
    make(&w->b, move, &w->stack[w->top++]);
}

static void a16_unmake(void *v, int move) {
    A16 *w = v;
    unmake(&w->b, move, &w->stack[--w->top]);
}

static U64 a16_perft(void *v, int depth) {
    A16 *w = v;
    return perft(&w->b, depth);
}

static void a16_move_uci(int m, char *buf) {
    int f = MV_FROM(m), t = MV_TO(m);
    move_to_uci8(((f >> 4) - 4) * 8 + ((f & 15) - 4),
                 ((t >> 4) - 4) * 8 + ((t & 15) - 4), MV_PROMO(m), buf);
}

static U64 a16_mobility(void *v, int color) {
    A16 *b = v;
    int save = b->b.turn;
    b->b.turn = color;
    int mv[MAX_MOVES];
    int n = a16_gen_legal(b, mv);
    b->b.turn = save;
    U64 atk = 0;
    for (int i = 0; i < n; i++) {
        int to = MV_TO(mv[i]);
        int r = (to >> 4) - 4, f = (to & 15) - 4;
        atk |= 1ULL << (r * 8 + f);
    }
    return port_popcountll(atk);
}

static int a16_eval(void *v) {
    const A16 *w = v;
    const Board *b = &w->b;
    int score = 0;
    for (int s = 0; s < 256; s++) {
        int pc = b->square[s];
        if (!pc || pc == EDGE) continue;
        int r = s >> 4, f = s & 15;
        if (r < 4 || r > 11 || f < 4 || f > 11) continue;
        int t = TypeIdx[pc];
        int sq8 = (r - 4) * 8 + (f - 4);
        if (PCOL(pc) == WFLAG) score += PieceValue[t] + PST[t - 1][sq8];
        else                   score -= PieceValue[t] + PST[t - 1][sq8 ^ 56];
    }
    return (b->turn == WHITE) ? score : -score;
}

static int a16_in_check(void *v) {
    const A16 *w = v;
    return is_attacked(&w->b, w->b.king[w->b.turn], w->b.turn ^ 1);
}

/* captures + promotions only, for the quiescence search (derived from the
   full legal list: this adapter has no separate pseudo-move generator) */
static int a16_gen_caps(void *v, int *moves) {
    A16 *w = v;
    int all[MAX_MOVES];
    int n = gen_legal_moves(&w->b, all);
    int out = 0;
    for (int i = 0; i < n; i++)
        if (MV_CAP(all[i]) || MV_PROMO(all[i])) moves[out++] = all[i];
    return out;
}

const Engine engine_16x16 = {
    "16x16",
    sizeof(A16), a16_init, a16_from_fen, a16_gen_legal, a16_mobility,
    a16_make, a16_unmake, a16_perft, a16_move_uci, a16_eval, a16_in_check,
    a16_gen_caps
};
