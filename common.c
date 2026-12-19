#define _POSIX_C_SOURCE 200809L

#include "eng.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MOB_REPS 100000   /* mobility evaluations per colour per engine */

int g_perft_bulk = 1;   /* enabled by default; --no-bulk disables leaf bulk counting */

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

/* Piece-square tables (midgame, POV white, sq 0 = a1 ... 63 = h8).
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
    /* king (T_KING-1 = 5) -- midgame */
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
    return port_now_s();
}

static void trim(char *s) {
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[n - 1] = '\0';
        n--;
    }
}

static int parse_u64(const char *s, U64 *out) {
    char *end = NULL;
    unsigned long long v = 0;
    if (!s || !*s) return 0;
    v = strtoull(s, &end, 10);
    if (end == s) return 0;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
    if (*end != '\0') return 0;
    *out = (U64)v;
    return 1;
}

static void csv_escape(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const char *p = s; p && *p; p++) {
        if (*p == '"') fputc('"', fp);
        fputc(*p, fp);
    }
    fputc('"', fp);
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

static U64 perft_timed(const Engine *e, void *board, int depth, int bulk, double *out_t) {
    int saved = g_perft_bulk;
    g_perft_bulk = bulk;
    double t0 = now_s();
    U64 n = e->perft(board, depth);
    *out_t = now_s() - t0;
    g_perft_bulk = saved;
    return n;
}

/* Runs the divide at the root and the cumulative depth table, printing the
   exact format used by the magic perft report.  Also measures the same perft
   with leaf bulk-counting disabled for comparison. */
Report perft_report(const Engine *e, void *board, int depth) {
    Report rep = { 0, 0.0, 0.0, 0, 0.0 };
    if (depth <= 0) return rep;

    printf("== %s ==\n", e->name);
    printf("perft %d\n\n", depth);
    printf("Running performance test to depth %d : \n\n", depth);

    static int moves[MAX_MOVES];
    static U64 cnts[MAX_MOVES];
    static double times[MAX_MOVES];
    int n = e->gen_legal(board, moves);

    int saved_bulk = g_perft_bulk;
    g_perft_bulk = 1;
    double r0 = now_s();
    for (int i = 0; i < n; i++) {
        double t0 = now_s();
        e->make(board, moves[i]);
        cnts[i] = e->perft(board, depth - 1);
        e->unmake(board, moves[i]);
        times[i] = now_s() - t0;
    }
    double r1 = now_s();
    g_perft_bulk = saved_bulk;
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

    /* no-bulk comparison pass (same result, different leaf handling) */
    double nobulk_time = 0.0;
    U64 nobulk_total = 0;
    {
        void *copy = malloc(e->size);
        memcpy(copy, board, e->size);
        nobulk_total = perft_timed(e, copy, depth, 0, &nobulk_time);
        free(copy);
    }

    const char *sep2 = "+--------------------------------+-------+----------------+----------+--------------+----------+--------------+--------+";
    printf("%s\n", sep2);
    printf("| %-*s | %*s | %*s | %*s | %*s | %*s | %*s | %*s |\n",
           W_TECH, "Tech.", W_DEPTH, "Depth", W_NODES, "Nodes",
           W_TIME, "Time (s)", W_NPS, "NPS (bulk)",
           W_TIME, "No-bulk(s)", W_NPS, "NPS (no-bulk)", 6, "Ratio");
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
            n2 = perft_timed(e, copy, d, 1, &t);
            free(copy);
        }
        double tnb = 0.0;
        U64 nnb = 0;
        if (d == depth) {
            nnb = nobulk_total;
            tnb = nobulk_time;
        } else {
            void *copy = malloc(e->size);
            memcpy(copy, board, e->size);
            nnb = perft_timed(e, copy, d, 0, &tnb);
            free(copy);
        }
        (void)nnb;
        char ns[40], ts[24], nps[40], tsnb[24], npsnb[40], ratio[16];
        U64 npsv = (t > 0.0) ? (U64)((double)n2 / t) : 0;
        U64 npsvnb = (tnb > 0.0) ? (U64)((double)n2 / tnb) : 0;
        fmt_num(n2, ns, sizeof ns);
        snprintf(ts, sizeof ts, "%.3f", t);
        fmt_num(npsv, nps, sizeof nps);
        snprintf(tsnb, sizeof tsnb, "%.3f", tnb);
        fmt_num(npsvnb, npsnb, sizeof npsnb);
        if (tnb > 0.0 && t > 0.0) snprintf(ratio, sizeof ratio, "%.2fx", tnb / t);
        else snprintf(ratio, sizeof ratio, "-");
        printf("| %-*s | %*d | %*s | %*s | %*s | %*s | %*s | %*s |\n",
               W_TECH, (d == 1) ? e->name : "", W_DEPTH, d, W_NODES, ns,
               W_TIME, ts, W_NPS, nps,
               W_TIME, tsnb, W_NPS, npsnb, 6, ratio);
    }
    printf("%s\n", sep2);

    U64 mw, mbb;
    double mtime = mobility_bench(e, board, MOB_REPS, &mw, &mbb);
    printf("  Mobility: white %llu black %llu   (2 x %d evals, %.1f ms)\n",
           (unsigned long long)mw, (unsigned long long)mbb, MOB_REPS,
           mtime * 1000.0);
    printf("  Bulk counting: ON=%.3fs OFF=%.3fs (ratio %.2fx)  nodes=%llu\n",
           totalTime, nobulk_time,
           (totalTime > 0.0 ? nobulk_time / totalTime : 0.0),
           (unsigned long long)total);
    printf("\n");

    rep.nodes = total;
    rep.time = totalTime;
    rep.mob_time = mtime;
    rep.nodes_nobulk = nobulk_total;
    rep.time_nobulk = nobulk_time;
    return rep;
}

/* Mobility micro-benchmark: `reps` evaluations for each color of `board`.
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

static int parse_suite_line(char *line, SuiteCase *out) {
    char *parts[8];
    int np = 0;
    char *p = line;
    char *start = line;

    memset(out, 0, sizeof *out);
    out->depth = -1;
    out->nodes = 0;
    out->chess960 = 0;

    trim(line);
    if (line[0] == '\0' || line[0] == '#') return 0;

    while (1) {
        if (*p == ';' || *p == '\0') {
            char saved = *p;
            *p = '\0';
            if (np < 8) parts[np++] = start;
            if (saved == '\0') break;
            start = p + 1;
        }
        p++;
    }
    for (int i = 0; i < np; i++) trim(parts[i]);
    if (np < 1 || parts[0][0] == '\0') return 0;

    snprintf(out->fen, sizeof out->fen, "%s", parts[0]);

    /* Formats:
       - mailbox suite: fen;depth;nodes;chess960
       - search suite:  fen;depth;bm;id
       - simple epd:    fen depth nodes [tag] */
    if (np >= 4) {
        long d = strtol(parts[1], NULL, 10);
        if (d > 0) { out->depth = (int)d; out->has_depth = 1; }
        /* if 3rd field is integer-ish => perft suite; else treat as bm */
        char *end = NULL;
        (void)strtoull(parts[2], &end, 10);
        if (end && *end == '\0' && parts[2][0] != '\0') {
            out->has_nodes = parse_u64(parts[2], &out->nodes);
            out->chess960 = atoi(parts[3]) != 0;
        } else {
            snprintf(out->bm, sizeof out->bm, "%s", parts[2]);
            snprintf(out->id, sizeof out->id, "%s", parts[3]);
        }
        return 1;
    }
    if (np >= 3) {
        long d = strtol(parts[1], NULL, 10);
        if (d > 0) { out->depth = (int)d; out->has_depth = 1; }
        /* search form: fen;depth;bm  OR perft form: fen;depth;nodes */
        char *end = NULL;
        (void)strtoull(parts[2], &end, 10);
        if (end && *end == '\0' && parts[2][0] != '\0' && (parts[2][0] < 'a' || parts[2][0] > 'h')) {
            out->has_nodes = parse_u64(parts[2], &out->nodes);
        } else {
            /* could be UCI move like e2e4 or a node count; heuristic: contains digits and letters a-h => UCI */
            int looks_uci = 0;
            for (const char *q = parts[2]; *q; q++) if (*q >= 'a' && *q <= 'h') { looks_uci = 1; break; }
            if (looks_uci) snprintf(out->bm, sizeof out->bm, "%s", parts[2]);
            else out->has_nodes = parse_u64(parts[2], &out->nodes);
        }
        return 1;
    }
    if (np >= 2) {
        long d = strtol(parts[1], NULL, 10);
        if (d > 0) { out->depth = (int)d; out->has_depth = 1; }
        return 1;
    }

    /* Space-separated EPD (e.g. nemo/perft.epd: fen ... depth nodes tag) */
    {
        char *tok[64];
        int nt = 0;
        char tmp[512];
        snprintf(tmp, sizeof tmp, "%s", line);
        for (char *t = strtok(tmp, " \t"); t && nt < 64; t = strtok(NULL, " \t")) tok[nt++] = t;
        if (nt >= 8) {
            /* FEN is first 6 tokens if it looks like a full FEN, else 4 */
            int fenTokens = 4;
            if (strcmp(tok[1], "w") == 0 || strcmp(tok[1], "b") == 0) fenTokens = 6;
            if (nt >= fenTokens + 2) {
                char fen[256] = "";
                for (int i = 0; i < fenTokens; i++) {
                    if (i) strncat(fen, " ", sizeof fen - strlen(fen) - 1);
                    strncat(fen, tok[i], sizeof fen - strlen(fen) - 1);
                }
                snprintf(out->fen, sizeof out->fen, "%s", fen);
                out->depth = atoi(tok[fenTokens]);
                out->has_depth = out->depth > 0;
                out->has_nodes = parse_u64(tok[fenTokens + 1], &out->nodes);
                return 1;
            }
        }
    }
    return 0;
}

int suite_load(const char *path, SuiteCase *out, int max_out) {
    FILE *fp = fopen(path, "r");
    char line[1024];
    int n = 0;
    if (!fp) return -1;
    while (fgets(line, sizeof line, fp)) {
        SuiteCase c;
        if (!parse_suite_line(line, &c)) continue;
        if (n < max_out) out[n] = c;
        n++;
    }
    fclose(fp);
    return n;
}


static int legal_moves_uci(const Engine *e, void *board, char out[][16], int max_out) {
    int moves[MAX_MOVES];
    int n = e->gen_legal(board, moves);
    if (n > max_out) n = max_out;
    for (int i = 0; i < n; i++) {
        memset(out[i], 0, 16);
        e->move_to_uci(moves[i], out[i]);
    }
    /* sort lexicographically for stable diff */
    for (int i = 1; i < n; i++) {
        char key[16];
        int j = i - 1;
        memcpy(key, out[i], sizeof key);
        while (j >= 0 && strcmp(out[j], key) > 0) {
            memcpy(out[j + 1], out[j], 16);
            j--;
        }
        memcpy(out[j + 1], key, 16);
    }
    return n;
}

static int move_is_legal_uci(const Engine *e, void *board, const char *uci) {
    int moves[MAX_MOVES];
    int n = e->gen_legal(board, moves);
    char mv[16];
    for (int i = 0; i < n; i++) {
        e->move_to_uci(moves[i], mv);
        if (strcmp(mv, uci) == 0) return 1;
    }
    return 0;
}




SuiteResult perft_suite(const Engine *const *engs, int n, const char *path,
                        int max_depth, int include_960, int moves_depth,
                        int csv, const char *csv_path) {
    SuiteCase *cases = NULL;
    int cap = 256, count = 0;
    SuiteResult res = {0, 0, 0, 0};
    FILE *cfp = NULL;

    (void)moves_depth;
    cases = (SuiteCase *)calloc((size_t)cap, sizeof *cases);
    if (!cases) {
        fprintf(stderr, "out of memory\n");
        return res;
    }
    {
        FILE *fp = fopen(path, "r");
        char line[1024];
        if (!fp) {
            fprintf(stderr, "cannot open suite: %s\n", path);
            free(cases);
            return res;
        }
        while (fgets(line, sizeof line, fp)) {
            SuiteCase c;
            if (!parse_suite_line(line, &c)) continue;
            if (count >= cap) {
                int ncap = cap * 2;
                SuiteCase *nc = (SuiteCase *)realloc(cases, (size_t)ncap * sizeof *cases);
                if (!nc) { fclose(fp); free(cases); fprintf(stderr, "out of memory\n"); return res; }
                cases = nc; cap = ncap;
            }
            cases[count++] = c;
        }
        fclose(fp);
    }

    if (csv && csv_path && csv_path[0]) {
        cfp = fopen(csv_path, "w");
        if (!cfp) {
            fprintf(stderr, "cannot open csv output: %s\n", csv_path);
            free(cases);
            return res;
        }
        fprintf(cfp, "mode,engine,fen,depth,expected,got,time_s,nps,ok,skipped,detail\n");
    }

    printf("== Perft suite: %s ==\n", path);
    printf("cases=%d max_depth=%d include_960=%d\n\n", count, max_depth, include_960);

    for (int ci = 0; ci < count; ci++) {
        SuiteCase *c = &cases[ci];
        int depth = c->has_depth ? c->depth : max_depth;
        if (!include_960 && c->chess960) {
            res.skipped++;
            continue;
        }
        if (depth < 1) depth = 1;
        if (max_depth > 0 && depth > max_depth) depth = max_depth;
        res.cases++;

        for (int ei = 0; ei < n; ei++) {
            void *board = calloc(1, engs[ei]->size);
            U64 got = 0;
            double t = 0.0;
            int ok = 1;
            const char *detail = "";
            if (!board) { res.failures++; continue; }
            engs[ei]->init(board);
            if (!engs[ei]->from_fen(board, c->fen)) {
                ok = 0; detail = "bad_fen";
            } else {
                double t0 = now_s();
                got = engs[ei]->perft(board, depth);
                t = now_s() - t0;
                if (c->has_nodes && depth == c->depth) ok = (got == c->nodes);
            }
            res.checks++;
            if (!ok) {
                res.failures++;
                printf("[FAIL] %-28s depth=%d got=%llu", engs[ei]->name, depth, (unsigned long long)got);
                if (c->has_nodes && depth == c->depth) printf(" expected=%llu", (unsigned long long)c->nodes);
                if (detail[0]) printf(" (%s)", detail);
                printf("\n  fen: %s\n", c->fen);
            } else {
                printf("[ OK ] %-28s depth=%d nodes=%llu time=%.3fs\n",
                       engs[ei]->name, depth, (unsigned long long)got, t);
            }
            if (cfp) {
                double nps = (t > 0.0) ? ((double)got / t) : 0.0;
                fprintf(cfp, "perft,");
                csv_escape(cfp, engs[ei]->name); fputc(',', cfp);
                csv_escape(cfp, c->fen);
                fprintf(cfp, ",%d,", depth);
                if (c->has_nodes && depth == c->depth) fprintf(cfp, "%llu", (unsigned long long)c->nodes);
                fputc(',', cfp);
                fprintf(cfp, "%llu,%.6f,%.3f,%d,0,", (unsigned long long)got, t, nps, ok ? 1 : 0);
                csv_escape(cfp, detail);
                fputc('\n', cfp);
            }
            free(board);
        }
    }

    if (cfp) fclose(cfp);
    free(cases);
    printf("\nPerft suite summary: cases=%d checks=%d failures=%d skipped=%d\n",
           res.cases, res.checks, res.failures, res.skipped);
    return res;
}

static void diff_print_move_mismatch(const char *fen, int depth, const char *ref_name,
                                     const char *eng_name, const char (*ref)[16], int rn,
                                     const char (*got)[16], int gn) {
    /* show first difference to keep output readable */
    int i = 0, j = 0, shown = 0;
    printf("[FAIL] move list mismatch depth=%d\n  fen: %s\n  ref: %s (%d)\n  eng: %s (%d)\n", depth, fen, ref_name, rn, eng_name, gn);
    while (i < rn || j < gn) {
        int cmp = 0;
        if (i >= rn) cmp = 1;
        else if (j >= gn) cmp = -1;
        else cmp = strcmp(ref[i], got[j]);
        if (cmp == 0) { i++; j++; continue; }
        if (cmp < 0) {
            printf("  missing in eng: %s\n", ref[i++]);
        } else {
            printf("  extra in eng:   %s\n", got[j++]);
        }
        if (++shown >= 12) {
            printf("  ... (truncated)\n");
            break;
        }
    }
}


SearchSuiteResult search_suite(const Engine *const *engs, int n, const char *path,
                               int max_depth, int runs, int warmup, int aspiration,
                               int movetime_ms, U64 max_nodes,
                               int csv, const char *csv_path) {
    SuiteCase *cases = NULL;
    int cap = 256, count = 0;
    SearchSuiteResult res = {0,0,0,0};
    FILE *cfp = NULL;

    cases = (SuiteCase *)calloc((size_t)cap, sizeof *cases);
    if (!cases) { fprintf(stderr, "out of memory\n"); return res; }
    {
        FILE *fp = fopen(path, "r");
        char line[1024];
        if (!fp) { fprintf(stderr, "cannot open suite: %s\n", path); free(cases); return res; }
        while (fgets(line, sizeof line, fp)) {
            SuiteCase c;
            if (!parse_suite_line(line, &c)) continue;
            if (count >= cap) {
                int ncap = cap * 2;
                SuiteCase *nc = (SuiteCase *)realloc(cases, (size_t)ncap * sizeof *cases);
                if (!nc) { fclose(fp); free(cases); fprintf(stderr, "out of memory\n"); return res; }
                cases = nc; cap = ncap;
            }
            cases[count++] = c;
        }
        fclose(fp);
    }

    if (csv && csv_path && csv_path[0]) {
        cfp = fopen(csv_path, "w");
        if (!cfp) { fprintf(stderr, "cannot open csv output: %s\n", csv_path); free(cases); return res; }
        fprintf(cfp, "mode,engine,fen,id,depth,best,score,nodes,time_med_s,nps_med,ok,detail\n");
    }

    printf("== Search suite: %s ==\n", path);
    printf("cases=%d max_depth=%d runs=%d warmup=%d aspiration=%d movetime_ms=%d max_nodes=%llu\n\n",
           count, max_depth, runs, warmup, aspiration, movetime_ms, (unsigned long long)max_nodes);

    for (int ci = 0; ci < count; ci++) {
        SuiteCase *c = &cases[ci];
        int depth = c->has_depth ? c->depth : max_depth;
        if (depth < 1) depth = 1;
        if (max_depth > 0 && c->has_depth && c->depth > max_depth) depth = max_depth;
        res.cases++;

        for (int ei = 0; ei < n; ei++) {
            void *board = calloc(1, engs[ei]->size);
            int ok = 1;
            const char *detail = "";
            SearchResult last; memset(&last, 0, sizeof last);
            double tmed = 0.0;
            char mv[16] = "(none)";
            if (!board) { res.failures++; res.checks++; continue; }
            engs[ei]->init(board);
            if (!engs[ei]->from_fen(board, c->fen)) { ok = 0; detail = "bad_fen"; }
            else if (!engs[ei]->eval || !engs[ei]->in_check) { ok = 0; detail = "no_eval"; }
            else {
                Fen8 f8; int root_color = WHITE; Fen8 *start_pos = NULL;
                if (fen_parse(c->fen, &f8)) { root_color = f8.turn; start_pos = &f8; }
                SearchOpts opt; search_opts_default(&opt);
                opt.max_depth = depth;
                opt.max_nodes = max_nodes;
                opt.max_time_s = (movetime_ms > 0) ? ((double)movetime_ms / 1000.0) : 0.0;
                opt.aspiration = aspiration;
                double times[64]; int nt = 0;
                for (int w = 0; w < warmup; w++) {
                    void *bw = calloc(1, engs[ei]->size); engs[ei]->init(bw); engs[ei]->from_fen(bw, c->fen);
                    (void)search_run(engs[ei], bw, root_color, start_pos, &opt); free(bw);
                }
                for (int rr = 0; rr < runs && rr < 64; rr++) {
                    void *br = calloc(1, engs[ei]->size); engs[ei]->init(br); engs[ei]->from_fen(br, c->fen);
                    last = search_run(engs[ei], br, root_color, start_pos, &opt); free(br);
                    times[nt++] = last.time;
                }
                for (int a = 0; a < nt; a++) for (int b = a + 1; b < nt; b++) if (times[b] < times[a]) { double tmp=times[a]; times[a]=times[b]; times[b]=tmp; }
                tmed = nt ? ((nt % 2) ? times[nt/2] : 0.5*(times[nt/2-1]+times[nt/2])) : 0.0;
                if (last.best_move) engs[ei]->move_to_uci(last.best_move, mv); else strcpy(mv, "(none)");
                if (!last.best_move) { ok = 0; detail = "no_bestmove"; }
                else if (!move_is_legal_uci(engs[ei], board, mv)) { ok = 0; detail = "illegal_bestmove"; }
                else if (c->bm[0] && strcmp(c->bm, mv) != 0) { ok = 0; detail = "bm_mismatch"; }
            }
            res.checks++;
            if (!ok) res.failures++;
            {
                U64 nps = (tmed > 0.0) ? (U64)((double)last.nodes / tmed) : 0;
                printf("[%s] %-28s id=%-16s depth=%d best=%-6s score=%+5d nodes=%10llu med=%7.3fs nps=%10llu%s%s\n",
                       ok?" OK ":"FAIL", engs[ei]->name, c->id[0]?c->id:"-", depth, mv, last.score,
                       (unsigned long long)last.nodes, tmed, (unsigned long long)nps,
                       detail[0]?" ":"", detail[0]?detail:"");
                if (cfp) {
                    fprintf(cfp, "searchsuite,"); csv_escape(cfp, engs[ei]->name); fputc(',', cfp);
                    csv_escape(cfp, c->fen); fputc(',', cfp); csv_escape(cfp, c->id[0]?c->id:"-"); fputc(',', cfp);
                    fprintf(cfp, "%d,", depth); csv_escape(cfp, mv);
                    fprintf(cfp, ",%d,%llu,%.6f,%llu,%d,", last.score, (unsigned long long)last.nodes, tmed, (unsigned long long)nps, ok?1:0);
                    csv_escape(cfp, detail); fputc('\n', cfp);
                }
            }
            free(board);
        }
    }
    if (cfp) fclose(cfp);
    free(cases);
    printf("\nSearch suite summary: cases=%d checks=%d failures=%d skipped=%d\n", res.cases, res.checks, res.failures, res.skipped);
    return res;
}

SuiteResult diff_suite(const Engine *const *engs, int n, const char *path,
                       int max_depth, int include_960, int moves_depth,
                       int mobility_reps, int csv, const char *csv_path) {
    SuiteCase *cases = NULL;
    int cap = 256, count = 0;
    SuiteResult res = {0, 0, 0, 0};
    FILE *cfp = NULL;

    if (n <= 0) return res;
    cases = (SuiteCase *)calloc((size_t)cap, sizeof *cases);
    if (!cases) { fprintf(stderr, "out of memory\n"); return res; }
    {
        FILE *fp = fopen(path, "r");
        char line[1024];
        if (!fp) {
            fprintf(stderr, "cannot open suite: %s\n", path);
            free(cases);
            return res;
        }
        while (fgets(line, sizeof line, fp)) {
            SuiteCase c;
            if (!parse_suite_line(line, &c)) continue;
            if (count >= cap) {
                int ncap = cap * 2;
                SuiteCase *nc = (SuiteCase *)realloc(cases, (size_t)ncap * sizeof *cases);
                if (!nc) { fclose(fp); free(cases); fprintf(stderr, "out of memory\n"); return res; }
                cases = nc; cap = ncap;
            }
            cases[count++] = c;
        }
        fclose(fp);
    }

    if (csv && csv_path && csv_path[0]) {
        cfp = fopen(csv_path, "w");
        if (!cfp) {
            fprintf(stderr, "cannot open csv output: %s\n", csv_path);
            free(cases);
            return res;
        }
        fprintf(cfp, "mode,engine,fen,depth,ref_nodes,got_nodes,ref_mob_w,ref_mob_b,got_mob_w,got_mob_b,ok,detail\n");
    }

    printf("== Differential suite: %s ==\n", path);
    printf("reference=%s engines=%d cases=%d max_depth=%d moves_depth=%d mobility_reps=%d include_960=%d\n\n",
           engs[0]->name, n, count, max_depth, moves_depth, mobility_reps, include_960);

    for (int ci = 0; ci < count; ci++) {
        SuiteCase *c = &cases[ci];
        int depth = c->has_depth ? c->depth : max_depth;
        void *ref_board = NULL;
        char ref_moves[MAX_MOVES][16];
        int ref_nmoves = 0;
        U64 ref_mw = 0, ref_mb = 0;

        if (!include_960 && c->chess960) { res.skipped++; continue; }
        if (depth < 1) depth = 1;
        if (max_depth > 0 && depth > max_depth) depth = max_depth;
        res.cases++;

        ref_board = calloc(1, engs[0]->size);
        if (!ref_board) { res.failures++; continue; }
        engs[0]->init(ref_board);
        if (!engs[0]->from_fen(ref_board, c->fen)) {
            printf("[FAIL] reference bad FEN: %s\n  fen: %s\n", engs[0]->name, c->fen);
            res.failures++;
            res.checks++;
            free(ref_board);
            continue;
        }
        ref_nmoves = legal_moves_uci(engs[0], ref_board, ref_moves, MAX_MOVES);
        if (mobility_reps > 0)
            mobility_bench(engs[0], ref_board, mobility_reps, &ref_mw, &ref_mb);

        for (int ei = 1; ei < n; ei++) {
            void *board = calloc(1, engs[ei]->size);
            char moves[MAX_MOVES][16];
            int nmoves = 0;
            int ok = 1;
            const char *detail = "";
            U64 ref_nodes = 0, got_nodes = 0;
            U64 mw = 0, mb = 0;

            if (!board) { res.failures++; res.checks++; continue; }
            engs[ei]->init(board);
            if (!engs[ei]->from_fen(board, c->fen)) {
                ok = 0; detail = "bad_fen";
            } else {
                /* Compare perft nodes (full depth). */
                ref_nodes = engs[0]->perft(ref_board, depth);
                got_nodes = engs[ei]->perft(board, depth);
                res.checks++;
                if (got_nodes != ref_nodes) {
                    ok = 0; detail = "perft_mismatch";
                    printf("[FAIL] perft mismatch depth=%d\n  fen: %s\n  ref: %s -> %llu\n  eng: %s -> %llu\n",
                           depth, c->fen, engs[0]->name, (unsigned long long)ref_nodes,
                           engs[ei]->name, (unsigned long long)got_nodes);
                }

                /* Compare root legal move list in UCI form. */
                nmoves = legal_moves_uci(engs[ei], board, moves, MAX_MOVES);
                res.checks++;
                if (!(nmoves == ref_nmoves && memcmp(moves, ref_moves, (size_t)nmoves * sizeof moves[0]) == 0)) {
                    ok = 0;
                    if (!detail[0]) detail = "move_list_mismatch";
                    diff_print_move_mismatch(c->fen, 1, engs[0]->name, engs[ei]->name, ref_moves, ref_nmoves, moves, nmoves);
                }

                /* Optional deeper move-list comparison (expensive). */
                for (int d = 2; d <= moves_depth && ok; d++) {
                    /* Compare node counts at intermediate depth as a cheap structural check. */
                    U64 rn = engs[0]->perft(ref_board, d);
                    U64 gn = engs[ei]->perft(board, d);
                    res.checks++;
                    if (rn != gn) {
                        ok = 0; detail = "perft_mismatch_intermediate";
                        printf("[FAIL] perft mismatch depth=%d\n  fen: %s\n  ref: %s -> %llu\n  eng: %s -> %llu\n",
                               d, c->fen, engs[0]->name, (unsigned long long)rn,
                               engs[ei]->name, (unsigned long long)gn);
                    }
                }

                /* Mobility comparison on the same position. */
                if (mobility_reps > 0) {
                    mobility_bench(engs[ei], board, mobility_reps, &mw, &mb);
                    res.checks++;
                    if (mw != ref_mw || mb != ref_mb) {
                        ok = 0;
                        if (!detail[0]) detail = "mobility_mismatch";
                        printf("[FAIL] mobility mismatch\n  fen: %s\n  ref: %s -> white=%llu black=%llu\n  eng: %s -> white=%llu black=%llu\n",
                               c->fen, engs[0]->name,
                               (unsigned long long)ref_mw, (unsigned long long)ref_mb,
                               engs[ei]->name,
                               (unsigned long long)mw, (unsigned long long)mb);
                    }
                }
            }

            if (!ok) res.failures++;
            else printf("[ OK ] %-28s vs %-28s depth=%d\n", engs[ei]->name, engs[0]->name, depth);

            if (cfp) {
                fprintf(cfp, "diff,");
                csv_escape(cfp, engs[ei]->name); fputc(',', cfp);
                csv_escape(cfp, c->fen);
                fprintf(cfp, ",%d,%llu,%llu,%llu,%llu,%llu,%llu,%d,",
                        depth,
                        (unsigned long long)ref_nodes, (unsigned long long)got_nodes,
                        (unsigned long long)ref_mw, (unsigned long long)ref_mb,
                        (unsigned long long)mw, (unsigned long long)mb,
                        ok ? 1 : 0);
                csv_escape(cfp, detail);
                fputc('\n', cfp);
            }

            free(board);
        }
        free(ref_board);
    }

    if (cfp) fclose(cfp);
    free(cases);
    printf("\nDiff suite summary: cases=%d checks=%d failures=%d skipped=%d\n",
           res.cases, res.checks, res.failures, res.skipped);
    return res;
}
