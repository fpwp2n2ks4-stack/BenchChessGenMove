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
/* ------------------------------------------------------------------ */

#define MATE_SCORE 100000
#define MAX_PLY    128

typedef struct {
    U64 nodes;
} SearchState;

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* MVV-LVA ordering score: captures first, best victim / least attacker */
static int order_score(int m) {
    int cap = MV_CAP(m);
    int s = 0;
    if (cap) s = 10000 + 10 * PieceValue[cap] - PieceValue[MV_PTYPE(m)];
    if (MV_PROMO(m)) s += 5000 + PieceValue[MV_PROMO(m)];
    return s;
}

/* insertion sort, descending by order_score */
static void order_moves(int *moves, int n) {
    int scores[MAX_MOVES];
    for (int i = 0; i < n; i++) scores[i] = order_score(moves[i]);
    for (int i = 1; i < n; i++) {
        int m = moves[i], s = scores[i];
        int j = i - 1;
        while (j >= 0 && scores[j] < s) {
            moves[j + 1] = moves[j];
            scores[j + 1] = scores[j];
            j--;
        }
        moves[j + 1] = m;
        scores[j + 1] = s;
    }
}

/* Quiescence: only captures (and promotions) to avoid horizon effect */
static int quiescence(const Engine *e, void *b, int alpha, int beta,
                      int ply, SearchState *st) {
    (void)ply;
    st->nodes++;
    int stand = e->eval(b);
    if (stand >= beta) return beta;
    if (stand > alpha) alpha = stand;

    int all[MAX_MOVES];
    int n = e->gen_legal(b, all);

    /* keep only captures + promotions */
    int caps[MAX_MOVES];
    int nc = 0;
    for (int i = 0; i < n; i++)
        if (MV_CAP(all[i]) || MV_PROMO(all[i])) caps[nc++] = all[i];
    order_moves(caps, nc);

    for (int i = 0; i < nc; i++) {
        e->make(b, caps[i]);
        int score = -quiescence(e, b, -beta, -alpha, ply + 1, st);
        e->unmake(b, caps[i]);
        if (score >= beta) return beta;
        if (score > alpha) alpha = score;
    }
    return alpha;
}

static int negamax(const Engine *e, void *b, int depth, int alpha, int beta,
                   int ply, SearchState *st) {
    if (depth <= 0) return quiescence(e, b, alpha, beta, ply, st);

    st->nodes++;
    int moves[MAX_MOVES];
    int n = e->gen_legal(b, moves);

    if (n == 0) {
        if (e->in_check(b)) return -MATE_SCORE + ply;  /* checkmate */
        return 0;                                        /* stalemate    */
    }

    order_moves(moves, n);

    for (int i = 0; i < n; i++) {
        e->make(b, moves[i]);
        int score = -negamax(e, b, depth - 1, -beta, -alpha, ply + 1, st);
        e->unmake(b, moves[i]);
        if (score >= beta) return beta;
        if (score > alpha) alpha = score;
    }
    return alpha;
}

/* Iterative deepening from the root.  Returns best move + stats. */
SearchResult search_run(const Engine *e, void *board, int max_depth) {
    SearchResult res;
    memset(&res, 0, sizeof res);

    if (!e->eval || !e->in_check) {
        fprintf(stderr, "%s: eval/in_check not implemented, skipping search\n",
                e->name);
        return res;
    }

    SearchState st = { 0 };

    int root_moves[MAX_MOVES];
    int n = e->gen_legal(board, root_moves);
    if (n == 0) return res;   /* no legal moves */

    int best = root_moves[0];
    double t0 = now_s();

    for (int d = 1; d <= max_depth; d++) {
        int alpha = -MATE_SCORE - 1;
        const int beta = MATE_SCORE + 1;
        int best_this = root_moves[0];
        int best_score = -MATE_SCORE - 1;

        /* try previous best move first */
        order_moves(root_moves, n);
        for (int i = 0; i < n; i++) {
            if (root_moves[i] == best) {
                for (int j = i; j > 0; j--) root_moves[j] = root_moves[j - 1];
                root_moves[0] = best;
                break;
            }
        }

        for (int i = 0; i < n; i++) {
            e->make(board, root_moves[i]);
            int score = -negamax(e, board, d - 1, -beta, -alpha, 1, &st);
            e->unmake(board, root_moves[i]);
            if (score > best_score) {
                best_score = score;
                best_this = root_moves[i];
            }
            if (score > alpha) alpha = score;
        }

        best = best_this;
        res.best_move = best;
        res.depth = d;
        res.score = best_score;
    }

    res.nodes = st.nodes;
    res.time = now_s() - t0;
    return res;
}
