#define _POSIX_C_SOURCE 200809L

#include "eng.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MOB_REPS 100000   /* mobility evaluations per colour per engine */

int EngFlag[8];
int TypeIdx[256];

/* Piece values in centipawns (index = T_* type, 0 unused) */
const int PieceValue[7] = {
    0,      /* none */
    100,    /* pawn   */
    320,    /* knight */
    330,    /* bishop */
    500,    /* rook   */
    900,    /* queen  */
    0       /* king   */
};

/* Piece-square tables (midgame, POV white, sq 0 = a1 … 63 = h8).
   Black uses the vertically mirrored table (sq ^ 56). */
const int PST[6][64] = {
    /* pawn (T_PAWN-1 = 0) */
    {  0,  0,  0,  0,  0,  0,  0,  0,
       5, 10, 10,-20,-20, 10, 10,  5,
       5, -5,-10,  0,  0,-10, -5,  5,
       0,  0,  0, 20, 20,  0,  0,  0,
       5,  5, 10, 25, 25, 10,  5,  5,
      10, 10, 20, 30, 30, 20, 10, 10,
      50, 50, 50, 50, 50, 50, 50, 50,
       0,  0,  0,  0,  0,  0,  0,  0 },
    /* knight (T_KNIGHT-1 = 1) */
    { -50,-40,-30,-30,-30,-30,-40,-50,
      -40,-20,  0,  5,  5,  0,-20,-40,
      -30,  5, 10, 15, 15, 10,  5,-30,
      -30,  0, 15, 20, 20, 15,  0,-30,
      -30,  5, 15, 20, 20, 15,  5,-30,
      -30,  0, 10, 15, 15, 10,  0,-30,
      -40,-20,  0,  0,  0,  0,-20,-40,
      -50,-40,-30,-30,-30,-30,-40,-50 },
    /* bishop (T_BISHOP-1 = 2) */
    { -20,-10,-10,-10,-10,-10,-10,-20,
      -10,  5,  0,  0,  0,  0,  5,-10,
      -10, 10, 10, 10, 10, 10, 10,-10,
      -10,  0, 10, 10, 10, 10,  0,-10,
      -10,  5,  5, 10, 10,  5,  5,-10,
      -10,  0,  5, 10, 10,  5,  0,-10,
      -10,  0,  0,  0,  0,  0,  0,-10,
      -20,-10,-10,-10,-10,-10,-10,-20 },
    /* rook (T_ROOK-1 = 3) */
    {  0,  0,  0,  5,  5,  0,  0,  0,
      -5,  0,  0,  0,  0,  0,  0, -5,
      -5,  0,  0,  0,  0,  0,  0, -5,
      -5,  0,  0,  0,  0,  0,  0, -5,
      -5,  0,  0,  0,  0,  0,  0, -5,
      -5,  0,  0,  0,  0,  0,  0, -5,
       5, 10, 10, 10, 10, 10, 10,  5,
       0,  0,  0,  0,  0,  0,  0,  0 },
    /* queen (T_QUEEN-1 = 4) */
    { -20,-10,-10, -5, -5,-10,-10,-20,
      -10,  0,  5,  0,  0,  0,  0,-10,
      -10,  5,  5,  5,  5,  5,  0,-10,
       -5,  0,  5,  5,  5,  5,  0, -5,
        0,  0,  5,  5,  5,  5,  0, -5,
      -10,  0,  5,  5,  5,  5,  0,-10,
      -10,  0,  0,  0,  0,  0,  0,-10,
      -20,-10,-10, -5, -5,-10,-10,-20 },
    /* king (T_KING-1 = 5) — midgame */
    {  20, 30, 10,  0,  0, 10, 30, 20,
       20, 20,  0,  0,  0,  0, 20, 20,
      -10,-20,-20,-20,-20,-20,-20,-10,
      -20,-30,-30,-40,-40,-30,-30,-20,
      -30,-40,-40,-50,-50,-40,-40,-30,
      -30,-40,-40,-50,-50,-40,-40,-30,
      -30,-40,-40,-50,-50,-40,-40,-30,
      -30,-40,-40,-50,-50,-40,-40,-30 },
};

const char *START_FEN = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";

void init_shared(void) {
    for (int i = 0; i < 256; i++) TypeIdx[i] = 0;
    for (int i = 0; i < 8; i++) EngFlag[i] = 0;
    EngFlag[T_PAWN] = PAWN;
    EngFlag[T_KNIGHT] = KNIGHT;
    EngFlag[T_BISHOP] = BISHOP;
    EngFlag[T_ROOK] = ROOK;
    EngFlag[T_QUEEN] = QUEEN;
    EngFlag[T_KING] = KING;
    for (int i = T_PAWN; i <= T_KING; i++) {
        int f = EngFlag[i];
        TypeIdx[f] = i;
        TypeIdx[f | WFLAG] = i;
        TypeIdx[f | BFLAG] = i;
    }
}

static int pc_from_char(char c) {
    switch (c) {
    case 'P': return WP; case 'N': return WN; case 'B': return WB;
    case 'R': return WR; case 'Q': return WQ; case 'K': return WK;
    case 'p': return BP; case 'n': return BN; case 'b': return BB;
    case 'r': return BR; case 'q': return BQ; case 'k': return BK;
    }
    return 0;
}

/* Parse a FEN into a generic 8x8 description. */
int fen_parse(const char *fen, Fen8 *f8) {
    memset(f8, 0, sizeof *f8);
    f8->ep = -1;
    const char *p = fen;
    int r = 0, f = 0;
    while (*p && *p != ' ') {
        char c = *p;
        if (c == '/') {
            r++;
            f = 0;
            if (r > 7) return 0;
        } else if (c >= '1' && c <= '8') {
            f += c - '0';
        } else {
            int pc = pc_from_char(c);
            if (!pc || f > 7) return 0;
            f8->sq[(7 - r) * 8 + f] = pc;   /* FEN rank 8 -> row 7 */
            f++;
        }
        p++;
    }
    if (r != 7 || f != 8) return 0;
    if (*p != ' ') return 0;
    p++;
    if (*p == 'w') f8->turn = WHITE;
    else if (*p == 'b') f8->turn = BLACK;
    else return 0;
    p++;
    if (*p != ' ') return 0;
    p++;
    if (*p == '-') {
        p++;
    } else {
        while (*p && *p != ' ') {
            if (*p == 'K') f8->flags |= CASTLE_WK;
            else if (*p == 'Q') f8->flags |= CASTLE_WQ;
            else if (*p == 'k') f8->flags |= CASTLE_BK;
            else if (*p == 'q') f8->flags |= CASTLE_BQ;
            else return 0;
            p++;
        }
    }
    if (*p != ' ') return 0;
    p++;
    if (*p != '-') {
        if (p[0] < 'a' || p[0] > 'h' || p[1] < '1' || p[1] > '8') return 0;
        f8->ep = (p[1] - '1') * 8 + (p[0] - 'a');
    }
    return 1;
}

void move_to_uci8(int from, int to, int promo, char *buf) {
    buf[0] = 'a' + (from & 7);
    buf[1] = '1' + (from >> 3);
    buf[2] = 'a' + (to & 7);
    buf[3] = '1' + (to >> 3);
    buf[4] = '\0';
    if (promo) {
        static const char pch[8] = " pnbrqk";
        buf[4] = pch[promo];
        buf[5] = '\0';
    }
}

/* ------------------------------------------------------------------ */
/* Reporting                                                          */
/* ------------------------------------------------------------------ */

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void fmt_num(U64 n, char *out, int outSize) {
    char digits[24], rev[40];
    int len = snprintf(digits, sizeof digits, "%llu", (unsigned long long)n);
    int cnt = 0, r = 0;
    for (int i = len - 1; i >= 0; i--) {
        rev[r++] = digits[i];
        cnt++;
        if (cnt % 3 == 0 && i > 0) rev[r++] = ',';
    }
    rev[r] = '\0';
    for (int i = 0; i < r && i + 1 < outSize; i++) out[i] = rev[r - 1 - i];
    out[(r < outSize) ? r : outSize - 1] = '\0';
}

enum {
    W_MOVE = 6,
    W_NODES = 14,
    W_TIME = 8,
    W_NPS = 12,
    W_DEPTH = 5,
    W_TECH = 30
};

static void print_row(const char *name, U64 nodes, double t, const char *tag) {
    char ns[40], ts[24], nps[40];
    U64 npsv = (t > 0.0) ? (U64)((double)nodes / t) : 0;
    fmt_num(nodes, ns, sizeof ns);
    snprintf(ts, sizeof ts, "%.3f", t);
    fmt_num(npsv, nps, sizeof nps);
    (void)tag;
    printf("| %-*s | %*s | %*s | %*s |\n",
           W_MOVE, name, W_NODES, ns, W_TIME, ts, W_NPS, nps);
}

/* Runs the divide at the root and the cumulative depth table, printing the
   exact format used by the magic perft report. */
Report perft_report(const Engine *e, void *board, int depth) {
    Report rep = { 0, 0.0, 0.0 };
    if (depth <= 0) return rep;

    printf("== %s ==\n", e->name);
    printf("perft %d\n\n", depth);
    printf("Running performance test to depth %d : \n\n", depth);

    static int moves[MAX_MOVES];
    static U64 cnts[MAX_MOVES];
    static double times[MAX_MOVES];
    int n = e->gen_legal(board, moves);

    double r0 = now_s();
    for (int i = 0; i < n; i++) {
        double t0 = now_s();
        e->make(board, moves[i]);
        cnts[i] = e->perft(board, depth - 1);
        e->unmake(board, moves[i]);
        times[i] = now_s() - t0;
    }
    double r1 = now_s();
    double totalTime = r1 - r0;
    U64 total = 0;
    for (int i = 0; i < n; i++) total += cnts[i];

    const char *sep1 = "+--------+----------------+----------+--------------+";
    printf("%s\n", sep1);
    printf("| Move   | Nodes          | Time (s) | NPS          |\n");
    printf("%s\n", sep1);
    for (int i = 0; i < n; i++) {
        char mv[16];
        e->move_to_uci(moves[i], mv);
        char ns[40], ts[24], nps[40];
        U64 npsv = (times[i] > 0.0) ? (U64)((double)cnts[i] / times[i]) : 0;
        fmt_num(cnts[i], ns, sizeof ns);
        snprintf(ts, sizeof ts, "%.3f", times[i]);
        fmt_num(npsv, nps, sizeof nps);
        printf("| %-*s | %*s | %*s | %*s |\n",
               W_MOVE, mv, W_NODES, ns, W_TIME, ts, W_NPS, nps);
    }
    printf("%s\n", sep1);
    print_row("Total", total, totalTime, NULL);
    printf("%s\n\n", sep1);

    const char *sep2 = "+--------------------------------+-------+----------------+----------+--------------+";
    printf("%s\n", sep2);
    printf("| %-*s | %*s | %*s | %*s | %*s |\n",
           W_TECH, "Tech.", W_DEPTH, "Depth", W_NODES, "Nodes",
           W_TIME, "Time (s)", W_NPS, "NPS");
    printf("%s\n", sep2);
    for (int d = 1; d <= depth; d++) {
        U64 n2;
        double t;
        if (d == depth) {
            n2 = total;
            t = totalTime;
        } else {
            void *copy = malloc(e->size);
            memcpy(copy, board, e->size);
            double t0 = now_s();
            n2 = e->perft(copy, d);
            t = now_s() - t0;
            free(copy);
        }
        char ns[40], ts[24], nps[40];
        U64 npsv = (t > 0.0) ? (U64)((double)n2 / t) : 0;
        fmt_num(n2, ns, sizeof ns);
        snprintf(ts, sizeof ts, "%.3f", t);
        fmt_num(npsv, nps, sizeof nps);
        printf("| %-*s | %*d | %*s | %*s | %*s |\n",
               W_TECH, (d == 1) ? e->name : "", W_DEPTH, d, W_NODES, ns,
               W_TIME, ts, W_NPS, nps);
    }
    printf("%s\n", sep2);

    U64 mw, mbb;
    double mtime = mobility_bench(e, board, MOB_REPS, &mw, &mbb);
    printf("  Mobility: white %llu black %llu   (2 x %d evals, %.1f ms)\n",
           (unsigned long long)mw, (unsigned long long)mbb, MOB_REPS,
           mtime * 1000.0);
    printf("\n");

    rep.nodes = total;
    rep.time = totalTime;
    rep.mob_time = mtime;
    return rep;
}

/* Mobility micro-benchmark: `reps` evaluations for each colour of `board`.
   Returns elapsed seconds; wval/bval are the average attacked-square counts. */
double mobility_bench(const Engine *e, void *board, int reps, U64 *wval, U64 *bval) {
    double t0 = now_s();
    U64 ws = 0, bs = 0;
    for (int r = 0; r < reps; r++) {
        ws += e->mobility(board, WHITE);
        bs += e->mobility(board, BLACK);
    }
    *wval = ws / (U64)reps;
    *bval = bs / (U64)reps;
    return now_s() - t0;
}

/* Eval micro-benchmark: `reps` calls to e->eval(board).
   Returns elapsed seconds; *score receives the last eval value (sanity check). */
double eval_bench(const Engine *e, void *board, int reps, int *score) {
    double t0 = now_s();
    int s = 0;
    for (int r = 0; r < reps; r++) s = e->eval(board);
    *score = s;
    return now_s() - t0;
}

/* ------------------------------------------------------------------ */
/* Self-test against known perft reference values                      */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *fen;
    int maxDepth;
    U64 exp[9];
} TestCase;

static const TestCase CASES[] = {
    { "", 6,
      { 0, 20, 400, 8902, 197281, 4865609, 119060324, 0, 0 } },
    { "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 5,
      { 0, 48, 2039, 97862, 4085603, 193690690, 0, 0, 0 } },
    { "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1", 6,
      { 0, 14, 191, 2812, 43238, 674624, 11030083, 0, 0 } },
    { "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1", 5,
      { 0, 6, 264, 9467, 422333, 15833292, 0, 0, 0 } },
    { "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8", 5,
      { 0, 44, 1486, 62379, 2103487, 89941194, 0, 0, 0 } },
    { "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10", 5,
      { 0, 46, 2079, 89890, 3894594, 164075551, 0, 0, 0 } },
};

int selftest_engines(const Engine *const *engs, int n) {
    int nCases = (int)(sizeof CASES / sizeof CASES[0]);
    int fail = 0;
    for (int e = 0; e < n; e++) {
        printf("== %s ==\n", engs[e]->name);
        for (int c = 0; c < nCases; c++) {
            void *board = calloc(1, engs[e]->size);
            engs[e]->init(board);
            const char *fen = CASES[c].fen[0] ? CASES[c].fen : START_FEN;
            if (!engs[e]->from_fen(board, fen)) {
                printf("  [FEN parse failed] %s\n", fen);
                fail = 1;
                free(board);
                continue;
            }
            for (int d = 1; d <= CASES[c].maxDepth; d++) {
                U64 got = engs[e]->perft(board, d);
                int ok = (got == CASES[c].exp[d]);
                printf("  depth %d: got %llu expected %llu  %s\n", d,
                       (unsigned long long)got,
                       (unsigned long long)CASES[c].exp[d], ok ? "OK" : "FAIL");
                fail = fail || !ok;
            }
            free(board);
        }
        {
            static U64 refW = 0, refB = 0;
            static int refSet = 0;
            void *mb = calloc(1, engs[e]->size);
            engs[e]->init(mb);
            engs[e]->from_fen(mb, START_FEN);
            U64 mw = engs[e]->mobility(mb, WHITE);
            U64 mbb = engs[e]->mobility(mb, BLACK);
            free(mb);
            if (!refSet) { refW = mw; refB = mbb; refSet = 1; }
            int mok = (mw == refW && mbb == refB);
            printf("  mobility white %llu black %llu  %s\n",
                   (unsigned long long)mw, (unsigned long long)mbb,
                   mok ? "OK" : "FAIL (differs from first engine)");
            fail = fail || !mok;
        }
        printf("\n");
    }
    return !fail;
}
