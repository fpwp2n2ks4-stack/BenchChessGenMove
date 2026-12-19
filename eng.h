#ifndef ENG_H
#define ENG_H

#include <stdint.h>
#include <stddef.h>

#include "compat.h"

typedef uint64_t U64;

/* ------------------------------------------------------------------ */
/* Piece codes (shared across all representations)                     */
/* ------------------------------------------------------------------ */
#define EMPTY 0
#define EDGE  0x04
#define WFLAG 0x01
#define BFLAG 0x02
#define PAWN   0x08
#define KNIGHT 0x10
#define BISHOP 0x20
#define ROOK   0x40
#define QUEEN  0x60
#define KING   0x80
#define CMASK  (WFLAG | BFLAG)

#define WP (PAWN | WFLAG)
#define WN (KNIGHT | WFLAG)
#define WB (BISHOP | WFLAG)
#define WR (ROOK | WFLAG)
#define WQ (QUEEN | WFLAG)
#define WK (KING | WFLAG)
#define BP (PAWN | BFLAG)
#define BN (KNIGHT | BFLAG)
#define BB (BISHOP | BFLAG)
#define BR (ROOK | BFLAG)
#define BQ (QUEEN | BFLAG)
#define BK (KING | BFLAG)

#define WHITE 0
#define BLACK 1

#define PTYPE(pc) ((pc) & ~CMASK)
#define PCOL(pc)  ((pc) & CMASK)

/* Piece-type indices used in the move encoding (0 = none) */
#define T_PAWN   1
#define T_KNIGHT 2
#define T_BISHOP 3
#define T_ROOK   4
#define T_QUEEN  5
#define T_KING   6

/* Castling rights */
#define CASTLE_WK 1
#define CASTLE_WQ 2
#define CASTLE_BK 4
#define CASTLE_BQ 8

/* ------------------------------------------------------------------ */
/* Move encoding (32 bits).  from/to hold the *engine square numbers*  */
/* (each engine decides its own coordinate space).                     */
/* ------------------------------------------------------------------ */
#define MV_FROM(m)    ((m) & 255)
#define MV_TO(m)      (((m) >> 8) & 255)
#define MV_PTYPE(m)   (((m) >> 16) & 7)
#define MV_PROMO(m)   (((m) >> 19) & 7)
#define MV_CAP(m)     (((m) >> 22) & 7)
#define MV_CASTLE(m)  (((m) >> 25) & 1)
#define MV_EP(m)      (((m) >> 26) & 1)
#define MV(f, t, p, pr, c, ca, ep) \
    ((f) | ((t) << 8) | ((p) << 16) | ((pr) << 19) | ((c) << 22) | ((ca) << 25) | ((ep) << 26))

#define MAX_MOVES 256

/* Undo record: identical layout in every engine (embedded undo stack) */
typedef struct {
    int move;
    int capture;   /* captured piece code, 0 if none */
    int prev_ep;
    int prev_flags;
} Undo;

/* ------------------------------------------------------------------ */
/* Engine interface                                                    */
/* ------------------------------------------------------------------ */
typedef struct Engine Engine;
struct Engine {
    const char *name;
    size_t size;                        /* sizeof the concrete board struct */
    void   (*init)(void *b);            /* (re)initialise tables + empty board */
    int    (*from_fen)(void *b, const char *fen);
    int    (*gen_legal)(void *b, int *moves);
    U64    (*mobility)(void *b, int color);  /* attacked-squares count for color */
    void   (*make)(void *b, int move);
    void   (*unmake)(void *b, int move);
    U64    (*perft)(void *b, int depth);
    void   (*move_to_uci)(int move, char *buf);
    int    (*eval)(void *b);            /* score in centipawns, POV side to move */
    int    (*in_check)(void *b);        /* king of side to move is attacked */
    /* Optional: legal captures + promotions only (quiescence "caps_only"
       generator).  NULL = search derives them from gen_legal + filter. */
    int    (*gen_caps)(void *b, int *moves);
};

/* Shared type tables (common.c) */
extern int EngFlag[8];     /* T_* index -> piece flag code */
extern int TypeIdx[256];   /* piece code -> T_* index */

/* Shared eval tables (common.c): piece values in centipawns and
   piece-square tables (midgame, POV white, index 0 = a1, 63 = h8) */
extern const int PieceValue[7];          /* indexed by T_* (0 unused) */
extern const int PST[6][64];             /* indexed by T_*-1, POV white */

/* FEN -> generic 8x8 description (common.c) */
typedef struct {
    int sq[64];    /* piece codes, 0 = empty */
    int turn;
    int flags;
    int ep;        /* 8x8 square or -1 */
} Fen8;

int  fen_parse(const char *fen, Fen8 *f8);
void move_to_uci8(int from, int to, int promo, char *buf);
void init_shared(void);

/* Perft leaf bulk-counting toggle (1=enabled, 0=disable for make/unmake-at-leaf measurement) */
extern int g_perft_bulk;

typedef struct { U64 nodes; double time; double mob_time; U64 nodes_nobulk; double time_nobulk; } Report;
Report perft_report(const Engine *e, void *board, int depth);
double mobility_bench(const Engine *e, void *board, int reps, U64 *wval, U64 *bval);
double eval_bench(const Engine *e, void *board, int reps, int *score);
int selftest_engines(const Engine *const *engs, int n);

typedef struct {
    char fen[256];
    int depth;
    U64 nodes;
    int chess960;
    int has_depth;
    int has_nodes;
    char bm[16];      /* optional best-move UCI (search suite) */
    char id[64];      /* optional case id */
} SuiteCase;

typedef struct {
    int cases;
    int checks;
    int failures;
    int skipped;
} SuiteResult;

int suite_load(const char *path, SuiteCase *out, int max_out);
SuiteResult perft_suite(const Engine *const *engs, int n, const char *path,
                        int max_depth, int include_960, int moves_depth,
                        int csv, const char *csv_path);
SuiteResult diff_suite(const Engine *const *engs, int n, const char *path,
                       int max_depth, int include_960, int moves_depth,
                       int mobility_reps, int csv, const char *csv_path);

typedef struct {
    int   cases;
    int   checks;
    int   failures;
    int   skipped;
} SearchSuiteResult;

SearchSuiteResult search_suite(const Engine *const *engs, int n, const char *path,
                               int max_depth, int runs, int warmup, int aspiration,
                               int movetime_ms, U64 max_nodes,
                               int csv, const char *csv_path);

extern const char *START_FEN;

/* ------------------------------------------------------------------ */
/* Search (search.c)                                                   */
/* ------------------------------------------------------------------ */
#define SEARCH_MAX_PLY 128

typedef struct {
    int   max_depth;
    U64   max_nodes;     /* 0 = unlimited */
    double max_time_s;   /* 0 = unlimited */
    int   aspiration;    /* window in cp (0 = off, e.g. 25) */
} SearchOpts;

typedef struct {
    int   best_move;   /* 0 if no legal move */
    int   depth;       /* depth reached */
    int   seldepth;    /* max ply reached in qsearch */
    U64   nodes;       /* total nodes searched */
    double time;       /* seconds */
    int   score;       /* score in centipawns, POV side to move at root */
    int   stopped;     /* 1 if stopped by time/node limit */
    int   pv[SEARCH_MAX_PLY];
    int   pv_len;
} SearchResult;

void search_opts_default(SearchOpts *o);

/* root_color = WHITE/BLACK. start_pos (optional) enables richer incremental eval. */
SearchResult search_run(const Engine *e, void *board, int root_color, const Fen8 *start_pos, const SearchOpts *opts);

/* All engines */
extern const Engine engine_8x8;     /* Mailbox 8x8, square centric */
extern const Engine engine_0x88;    /* 0x88 / 16x8 */
extern const Engine engine_10x12;   /* Mailbox 10x12 */
extern const Engine engine_15x15;   /* Vector Attacks 15x15 */
extern const Engine engine_plist;   /* Piece-Lists */
extern const Engine engine_pset;    /* Piece-Sets */
extern const Engine engine_magic;   /* Magic Bitboards */
extern const Engine engine_kinder;  /* Kindergarten Bitboards */
extern const Engine engine_rotated; /* Rotated Bitboards */
extern const Engine engine_rotpure;   /* Pure hyperbola (rbit), no rotated boards */
extern const Engine engine_oline;   /* Occupancy of any Line */
extern const Engine engine_16x16;   /* existing 16x16 mailbox (adapter) */
extern const Engine engine_kogge;   /* Kogge-Stone Algorithm */
extern const Engine engine_dumb7;   /* Dumb7Fill */
extern const Engine engine_rotidx;  /* Rotated Indices */
extern const Engine engine_classical; /* Ray Attacks / "Classical Approach" (rays + bitscan) */
extern const Engine engine_hyper;   /* Hyperbola Quintessence */
#if defined(__aarch64__)
extern const Engine engine_qbb;     /* Quad-Bitboards (NEON) */
#endif

#endif
