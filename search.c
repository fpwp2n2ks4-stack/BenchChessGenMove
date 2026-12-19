#define _POSIX_C_SOURCE 200809L

#include "eng.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ------------------------------------------------------------------ */
/* Generic search: negamax + alpha-beta + quiescence + iterative      */
/* deepening.  Works with any Engine that provides eval + in_check.    */
/*                                                                     */
/* eval convention: score in centipawns from the point of view of      */
/* the side to move (negamax convention).                              */
/*                                                                     */
/* Search features (engine-agnostic):                                  */
/*  - fail-soft alpha-beta negamax                                     */
/*  - quiescence (captures/promotions), caps_only fast path when avail */
/*  - iterative deepening with aspiration windows (optional)            */
/*  - PV table, killers, history heuristic ordering                    */
/*  - node/time limits                                                 */
/*  - incremental eval stack (white POV)                               */
/* ------------------------------------------------------------------ */

#define MATE_SCORE 100000
#define INF_SCORE  200000

/* Rich incremental eval (white POV): material + PST (same as base engines)
   + bishop pair + pawn structure (doubled/isolated/passed).  The terms are
   maintained on a stack across make/unmake. */
#define BISHOP_PAIR_BONUS 30
#define PAWN_DOUBLED_PENALTY 12
#define PAWN_ISOLATED_PENALTY 15
#define PAWN_PASSED_BONUS_BASE 10

typedef struct {
    U64 nodes;
    int root_color;           /* side to move at the root (WHITE/BLACK)  */
    int score[SEARCH_MAX_PLY + 1];   /* white-POV material+PST after `ply` moves */
    U64 pawn_bb[2][SEARCH_MAX_PLY + 1];
    unsigned char bishop_count[2][SEARCH_MAX_PLY + 1];
    SearchOpts opt;
    double t0;
    int stop;
    int seldepth;
    int killers[SEARCH_MAX_PLY + 2][2];
    int history[64][64]; /* [from8][to8] */
    int pv_len[SEARCH_MAX_PLY + 2];
    int pv[SEARCH_MAX_PLY + 2][SEARCH_MAX_PLY + 2];
} SearchState;

static double now_s(void) {
    return port_now_s();
}

void search_opts_default(SearchOpts *o) {
    memset(o, 0, sizeof *o);
    o->max_depth = 6;
    o->max_nodes = 0;
    o->max_time_s = 0.0;
    o->aspiration = 0;
}

static int should_stop(SearchState *st) {
    if (st->stop) return 1;
    if (st->opt.max_nodes && st->nodes >= st->opt.max_nodes) { st->stop = 1; return 1; }
    if (st->opt.max_time_s > 0.0 && (st->nodes & 1023ULL) == 0ULL) {
        if ((now_s() - st->t0) >= st->opt.max_time_s) { st->stop = 1; return 1; }
    }
    return 0;
}

/* 8x8 coordinates (a1 = 0) of a move's from/to squares, via the engine's
   UCI mapping so this stays independent of the internal board layout. */
static void mv_sq8(const Engine *e, int m, int *from8, int *to8) {
    char uci[8];
    e->move_to_uci(m, uci);
    *from8 = (uci[0] - 'a') + 8 * (uci[1] - '1');
    *to8   = (uci[2] - 'a') + 8 * (uci[3] - '1');
}

static int move_order_score(const SearchState *st, const Engine *e, int m, int ply, int pv_move) {
    int cap = MV_CAP(m);
    int s = 0;
    if (m == pv_move) return 2000000000;
    if (cap) s = 1000000 + 10 * PieceValue[cap] - PieceValue[MV_PTYPE(m)];
    if (MV_PROMO(m)) s += 500000 + PieceValue[MV_PROMO(m)];
    if (!cap && !MV_PROMO(m)) {
        if (st->killers[ply][0] == m) s += 90000;
        else if (st->killers[ply][1] == m) s += 80000;
        int from8, to8; mv_sq8(e, m, &from8, &to8);
        s += st->history[from8][to8];
        if (s > 89999) { /* keep killers above history noise */ }
    }
    return s;
}

static void order_moves(SearchState *st, const Engine *e, int *moves, int n, int ply, int pv_move) {
    int scores[MAX_MOVES];
    for (int i = 0; i < n; i++) scores[i] = move_order_score(st, e, moves[i], ply, pv_move);
    for (int i = 1; i < n; i++) {
        int m = moves[i], sc = scores[i];
        int j = i - 1;
        while (j >= 0 && scores[j] < sc) { moves[j + 1] = moves[j]; scores[j + 1] = scores[j]; j--; }
        moves[j + 1] = m; scores[j + 1] = sc;
    }
}

static void order_caps(int *moves, int n) {
    int scores[MAX_MOVES];
    for (int i = 0; i < n; i++) {
        int m = moves[i];
        int cap = MV_CAP(m);
        int s = cap ? 10000 + 10 * PieceValue[cap] - PieceValue[MV_PTYPE(m)] : 0;
        if (MV_PROMO(m)) s += 5000 + PieceValue[MV_PROMO(m)];
        /* simple SEE-like prune hint: bad obvious captures get lower score */
        if (cap && !MV_PROMO(m) && PieceValue[cap] < PieceValue[MV_PTYPE(m)]) s -= 8000;
        scores[i] = s;
    }
    for (int i = 1; i < n; i++) {
        int m = moves[i], sc = scores[i], j = i - 1;
        while (j >= 0 && scores[j] < sc) { moves[j + 1] = moves[j]; scores[j + 1] = scores[j]; j--; }
        moves[j + 1] = m; scores[j + 1] = sc;
    }
}

static inline int file_of(int sq8) { return sq8 & 7; }
static inline int rank_of(int sq8) { return sq8 >> 3; }

static int pawn_structure_score_side(U64 pawns, int color) {
    int s = 0;
    int files[8] = {0,0,0,0,0,0,0,0};
    U64 p = pawns;
    while (p) {
        int sq = port_ctzll(p); p &= p - 1;
        files[file_of(sq)]++;
    }
    for (int f = 0; f < 8; f++) {
        if (files[f] > 1) s -= PAWN_DOUBLED_PENALTY * (files[f] - 1);
        if (files[f] > 0) {
            int adj = 0;
            if (f > 0 && files[f-1] > 0) adj = 1;
            if (f < 7 && files[f+1] > 0) adj = 1;
            if (!adj) s -= PAWN_ISOLATED_PENALTY;
        }
    }
    p = pawns;
    while (p) {
        int sq = port_ctzll(p); p &= p - 1;
        int f = file_of(sq), r = rank_of(sq);
        int passed = 1;
        for (int ff = (f>0?f-1:f); ff <= (f<7?f+1:f) && passed; ff++) {
            U64 mask = 0;
            if (color == WHITE) {
                for (int rr = r + 1; rr <= 7; rr++) mask |= 1ULL << (rr*8 + ff);
            } else {
                for (int rr = r - 1; rr >= 0; rr--) mask |= 1ULL << (rr*8 + ff);
            }
            /* pawns in front on same/adjacent files block passed */
            U64 opp = 0; /* set by caller via combined? handled outside */ (void)opp;
            if (mask & 0) passed = 0;
        }
        /* actual passed test done in full eval */
        (void)passed;
    }
    /* passed pawns computed separately where both sides available */
    return s;
}

static int passed_pawn_bonus(U64 own, U64 enemy, int color) {
    int s = 0;
    U64 p = own;
    while (p) {
        int sq = port_ctzll(p); p &= p - 1;
        int f = file_of(sq), r = rank_of(sq);
        U64 blockers = 0;
        for (int ff = (f>0?f-1:f); ff <= (f<7?f+1:f); ff++) {
            if (color == WHITE) {
                for (int rr = r + 1; rr <= 7; rr++) blockers |= 1ULL << (rr*8 + ff);
            } else {
                for (int rr = r - 1; rr >= 0; rr--) blockers |= 1ULL << (rr*8 + ff);
            }
        }
        if ((enemy & blockers) == 0) {
            int adv = (color == WHITE) ? r : (7 - r); /* 0..7 */
            s += PAWN_PASSED_BONUS_BASE * adv;
        }
    }
    return s;
}

static int eval_rich(const SearchState *st, int ply) {
    int s = st->score[ply]; /* material+PST */
    /* bishop pair */
    if (st->bishop_count[WHITE][ply] >= 2) s += BISHOP_PAIR_BONUS;
    if (st->bishop_count[BLACK][ply] >= 2) s -= BISHOP_PAIR_BONUS;
    /* pawn structure */
    s += pawn_structure_score_side(st->pawn_bb[WHITE][ply], WHITE);
    s -= pawn_structure_score_side(st->pawn_bb[BLACK][ply], BLACK);
    s += passed_pawn_bonus(st->pawn_bb[WHITE][ply], st->pawn_bb[BLACK][ply], WHITE);
    s -= passed_pawn_bonus(st->pawn_bb[BLACK][ply], st->pawn_bb[WHITE][ply], BLACK);
    return s;
}

static void init_eval_state(SearchState *st, const Fen8 *f8) {
    st->pawn_bb[WHITE][0] = 0; st->pawn_bb[BLACK][0] = 0;
    st->bishop_count[WHITE][0] = 0; st->bishop_count[BLACK][0] = 0;
    if (!f8) return;
    for (int sq = 0; sq < 64; sq++) {
        int pc = f8->sq[sq];
        if (!pc) continue;
        int c = (PCOL(pc) == WFLAG) ? WHITE : BLACK;
        int t = TypeIdx[pc];
        if (t == T_PAWN) st->pawn_bb[c][0] |= 1ULL << sq;
        if (t == T_BISHOP) st->bishop_count[c][0]++;
    }
}

/* White-POV material+PST after playing move `m`. Also updates pawn/bishop state. */
static int eval_after_make(const Engine *e, int m, int score_w, int mover,
                           U64 pawn_bb[2], unsigned char bishop_count[2]) {
    int from8, to8;
    mv_sq8(e, m, &from8, &to8);
    int pt  = MV_PTYPE(m);
    int pr  = MV_PROMO(m);
    int cap = MV_CAP(m);
    int sgn = (mover == WHITE) ? 1 : -1;
    int mir = (mover == BLACK) ? 56 : 0;

    /* moving piece leaves `from` */
    score_w -= sgn * (PieceValue[pt] + PST[pt - 1][from8 ^ mir]);
    if (pt == T_PAWN) pawn_bb[mover] &= ~(1ULL << from8);
    if (pt == T_BISHOP) bishop_count[mover]--;

    /* captured piece */
    if (cap) {
        int csq = to8;
        if (MV_EP(m)) csq = to8 + (mover == WHITE ? -8 : 8);
        score_w += sgn * (PieceValue[cap] + PST[cap - 1][csq ^ (mover == WHITE ? 56 : 0)]);
        int opp = mover ^ 1;
        if (cap == T_PAWN) pawn_bb[opp] &= ~(1ULL << csq);
        if (cap == T_BISHOP) bishop_count[opp]--;
    }

    /* piece lands on `to` (possibly promoted) */
    int p = pr ? pr : pt;
    score_w += sgn * (PieceValue[p] + PST[p - 1][to8 ^ mir]);
    if (p == T_PAWN) pawn_bb[mover] |= 1ULL << to8;
    if (p == T_BISHOP) bishop_count[mover]++;

    if (MV_CASTLE(m)) {
        int r = from8 >> 3;
        int rf = ((to8 & 7) == 6) ? 7 : 0;
        int rt = ((to8 & 7) == 6) ? 5 : 3;
        int rs = r * 8 + rf, rd = r * 8 + rt;
        score_w -= sgn * (PieceValue[T_ROOK] + PST[T_ROOK - 1][rs ^ mir]);
        score_w += sgn * (PieceValue[T_ROOK] + PST[T_ROOK - 1][rd ^ mir]);
    }
    return score_w;
}

static int eval_stm(const SearchState *st, int ply) {
    int white = eval_rich(st, ply);
    int stm = st->root_color ^ (ply & 1);
    return (stm == WHITE) ? white : -white;
}

static void do_make(const Engine *e, void *b, int m, int ply, SearchState *st) {
    int mover = st->root_color ^ (ply & 1);
    st->pawn_bb[WHITE][ply + 1] = st->pawn_bb[WHITE][ply];
    st->pawn_bb[BLACK][ply + 1] = st->pawn_bb[BLACK][ply];
    st->bishop_count[WHITE][ply + 1] = st->bishop_count[WHITE][ply];
    st->bishop_count[BLACK][ply + 1] = st->bishop_count[BLACK][ply];
    U64 pb[2] = { st->pawn_bb[WHITE][ply + 1], st->pawn_bb[BLACK][ply + 1] };
    unsigned char bc[2] = { st->bishop_count[WHITE][ply + 1], st->bishop_count[BLACK][ply + 1] };
    st->score[ply + 1] = eval_after_make(e, m, st->score[ply], mover, pb, bc);
    st->pawn_bb[WHITE][ply + 1] = pb[WHITE]; st->pawn_bb[BLACK][ply + 1] = pb[BLACK];
    st->bishop_count[WHITE][ply + 1] = bc[WHITE]; st->bishop_count[BLACK][ply + 1] = bc[BLACK];
    e->make(b, m);
}

static void do_unmake(const Engine *e, void *b, int m) {
    e->unmake(b, m);
}

static void pv_pull(SearchState *st, int ply, int move) {
    st->pv[ply][0] = move;
    memcpy(&st->pv[ply][1], &st->pv[ply + 1][0], (size_t)st->pv_len[ply + 1] * sizeof(int));
    st->pv_len[ply] = st->pv_len[ply + 1] + 1;
}

static int quiescence(const Engine *e, void *b, int alpha, int beta,
                      int ply, SearchState *st) {
    if (should_stop(st)) return 0;
    if (ply > st->seldepth) st->seldepth = ply;
    st->nodes++;
    st->pv_len[ply] = 0;
    int stand = eval_stm(st, ply);
    if (stand >= beta) return stand; /* fail-soft */
    if (stand > alpha) alpha = stand;

    int caps[MAX_MOVES];
    int nc;
    if (e->gen_caps) {
        nc = e->gen_caps(b, caps);
    } else {
        int all[MAX_MOVES];
        int n = e->gen_legal(b, all);
        nc = 0;
        for (int i = 0; i < n; i++)
            if (MV_CAP(all[i]) || MV_PROMO(all[i])) caps[nc++] = all[i];
    }
    order_caps(caps, nc);

    for (int i = 0; i < nc; i++) {
        int m = caps[i];
        /* delta pruning: skip hopeless captures (unless promotion) */
        if (!MV_PROMO(m)) {
            int gain = PieceValue[MV_CAP(m)] + 200;
            if (stand + gain <= alpha) continue;
            /* simple SEE-like filter for clearly bad captures */
            if (MV_CAP(m) && PieceValue[MV_CAP(m)] < PieceValue[MV_PTYPE(m)] && stand + gain + 100 <= alpha)
                continue;
        }
        do_make(e, b, m, ply, st);
        int score = -quiescence(e, b, -beta, -alpha, ply + 1, st);
        do_unmake(e, b, m);
        if (st->stop) return 0;
        if (score >= beta) return score; /* fail-soft */
        if (score > alpha) alpha = score;
    }
    return alpha;
}

static int negamax(const Engine *e, void *b, int depth, int alpha, int beta,
                   int ply, SearchState *st) {
    if (should_stop(st)) return 0;
    if (depth <= 0) return quiescence(e, b, alpha, beta, ply, st);

    st->nodes++;
    st->pv_len[ply] = 0;
    int moves[MAX_MOVES];
    int n = e->gen_legal(b, moves);

    if (n == 0) {
        if (e->in_check(b)) return -MATE_SCORE + ply;
        return 0;
    }

    int pv_move = (ply == 0 && st->pv_len[0] > 0) ? st->pv[0][0] : 0;
    order_moves(st, e, moves, n, ply, pv_move);
    int best = -INF_SCORE;
    int best_move = moves[0];
    int orig_alpha = alpha;

    for (int i = 0; i < n; i++) {
        do_make(e, b, moves[i], ply, st);
        int score = -negamax(e, b, depth - 1, -beta, -alpha, ply + 1, st);
        do_unmake(e, b, moves[i]);
        if (st->stop) return 0;
        if (score > best) {
            best = score;
            best_move = moves[i];
            if (score > alpha) {
                alpha = score;
                pv_pull(st, ply, moves[i]);
            }
        }
        if (score >= beta) {
            /* killer/history for quiet moves */
            if (!MV_CAP(moves[i]) && !MV_PROMO(moves[i])) {
                if (st->killers[ply][0] != moves[i]) {
                    st->killers[ply][1] = st->killers[ply][0];
                    st->killers[ply][0] = moves[i];
                }
                int from8, to8; mv_sq8(e, moves[i], &from8, &to8);
                st->history[from8][to8] += depth * depth;
                if (st->history[from8][to8] > 1000000) {
                    for (int a = 0; a < 64; a++) for (int c = 0; c < 64; c++) st->history[a][c] /= 2;
                }
            }
            return score; /* fail-soft */
        }
    }
    (void)best_move; (void)orig_alpha;
    return best;
}

static void save_pv(const SearchState *st, SearchResult *res) {
    res->pv_len = st->pv_len[0];
    if (res->pv_len > SEARCH_MAX_PLY) res->pv_len = SEARCH_MAX_PLY;
    for (int i = 0; i < res->pv_len; i++) res->pv[i] = st->pv[0][i];
}

SearchResult search_run(const Engine *e, void *board, int root_color, const Fen8 *start_pos, const SearchOpts *opts) {
    SearchResult res;
    memset(&res, 0, sizeof res);

    if (!e->eval || !e->in_check) {
        fprintf(stderr, "%s: eval/in_check not implemented, skipping search\n", e->name);
        return res;
    }

    SearchOpts opt;
    if (opts) opt = *opts; else search_opts_default(&opt);
    if (opt.max_depth < 1) opt.max_depth = 1;
    if (opt.max_depth > SEARCH_MAX_PLY) opt.max_depth = SEARCH_MAX_PLY;

    SearchState st;
    memset(&st, 0, sizeof st);
    st.root_color = root_color;
    st.opt = opt;
    st.t0 = now_s();
    init_eval_state(&st, start_pos);
    int root_eval = e->eval(board);
    st.score[0] = (root_color == WHITE) ? root_eval : -root_eval;

    int root_moves[MAX_MOVES];
    int n = e->gen_legal(board, root_moves);
    if (n == 0) return res;

    int best = root_moves[0];
    int prev_score = 0;
    res.best_move = best;
    res.depth = 0;
    res.score = 0;

    for (int d = 1; d <= opt.max_depth; d++) {
        int alpha = -INF_SCORE;
        int beta = INF_SCORE;
        int window = opt.aspiration > 0 ? opt.aspiration : 0;
        int best_this = best;
        int best_score = -INF_SCORE;
        int completed = 0;

        /* aspiration loop */
        int a = alpha, bnd = beta;
        if (window > 0 && d > 1) { a = prev_score - window; bnd = prev_score + window; }
        for (int attempt = 0; attempt < 3; attempt++) {
            if (a < -INF_SCORE) a = -INF_SCORE;
            if (bnd > INF_SCORE) bnd = INF_SCORE;
            best_score = -INF_SCORE;
            best_this = best;
            st.pv_len[0] = 0;
            st.seldepth = 0;

            order_moves(&st, e, root_moves, n, 0, best);
            /* ensure previous best first */
            for (int i = 0; i < n; i++) {
                if (root_moves[i] == best) {
                    for (int j = i; j > 0; j--) root_moves[j] = root_moves[j - 1];
                    root_moves[0] = best;
                    break;
                }
            }

            int local_alpha = a;
            for (int i = 0; i < n; i++) {
                do_make(e, board, root_moves[i], 0, &st);
                int score = -negamax(e, board, d - 1, -bnd, -local_alpha, 1, &st);
                do_unmake(e, board, root_moves[i]);
                if (st.stop) break;
                if (score > best_score) {
                    best_score = score;
                    best_this = root_moves[i];
                    if (score > local_alpha) {
                        local_alpha = score;
                        /* build root PV */
                        st.pv[0][0] = root_moves[i];
                        memcpy(&st.pv[0][1], &st.pv[1][0], (size_t)st.pv_len[1] * sizeof(int));
                        st.pv_len[0] = st.pv_len[1] + 1;
                    }
                }
            }
            if (st.stop) break;
            completed = 1;
            if (window > 0 && d > 1 && (best_score <= a || best_score >= bnd)) {
                /* fail low/high: widen and retry with full window */
                window *= 4;
                a = prev_score - window;
                bnd = prev_score + window;
                if (window > INF_SCORE / 2) { a = -INF_SCORE; bnd = INF_SCORE; }
                continue;
            }
            break;
        }
        if (!completed) { res.stopped = st.stop; break; }
        best = best_this;
        prev_score = best_score;
        res.best_move = best;
        res.depth = d;
        res.seldepth = st.seldepth;
        res.score = best_score;
        res.nodes = st.nodes;
        res.time = now_s() - st.t0;
        res.stopped = st.stop;
        save_pv(&st, &res);
        if (st.stop) break;
        /* if mate found, no need to go deeper */
        if (best_score > MATE_SCORE - 1000 || best_score < -MATE_SCORE + 1000) break;
    }

    if (res.nodes == 0) res.nodes = st.nodes;
    if (res.time == 0.0) res.time = now_s() - st.t0;
    return res;
}
