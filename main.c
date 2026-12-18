#include "eng.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int magic_init_bench(void);   /* board_magic.c */

static void usage(const char *prog) {
    printf("usage: %s [depth] [fen] [-t] [-e prefix] [-M]\n", prog);
    printf("       %s search <depth> [fen] [-e prefix]\n", prog);
    printf("       %s eval [reps] [fen] [-e prefix]\n", prog);
    printf("  depth   perft depth (default 6) / search depth\n");
    printf("  reps    eval benchmark iterations (default 1000000)\n");
    printf("  fen     position in FEN (default startpos)\n");
    printf("  -t      run the perft self-test against reference values\n");
    printf("  -e pref run only engines whose name contains pref\n");
    printf("  -M      benchmark the two magic-init enumeration methods\n");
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

static int is_number(const char *s) {
    if (!s || !*s) return 0;
    for (const char *p = s; *p; p++)
        if (*p < '0' || *p > '9') return 0;
    return 1;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    init_shared();

    int depth = 6;
    const char *fen = START_FEN;
    int selftest = 0;
    int search_mode = 0;
    int eval_mode = 0;
    int eval_reps = 1000000;
    const char *engFilter = NULL;

    int argstart = 1;
    if (argc > 1 && !strcmp(argv[1], "search")) {
        search_mode = 1;
        argstart = 2;
        if (argc > 2 && is_number(argv[2])) {
            depth = atoi(argv[2]);
            argstart = 3;
        }
    } else if (argc > 1 && !strcmp(argv[1], "eval")) {
        eval_mode = 1;
        argstart = 2;
        if (argc > 2 && is_number(argv[2])) {
            eval_reps = atoi(argv[2]);
            argstart = 3;
        }
    }

    for (int i = argstart; i < argc; i++) {
        if (!strcmp(argv[i], "-t")) {
            selftest = 1;
        } else if (!strcmp(argv[i], "-M")) {
            return magic_init_bench();
        } else if (!strcmp(argv[i], "-e") && i + 1 < argc) {
            engFilter = argv[++i];
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(argv[0]);
            return 0;
        } else if (is_number(argv[i])) {
            depth = atoi(argv[i]);
        } else {
            fen = argv[i];
        }
    }
    if (depth < 1) depth = 1;

    typedef enum { ERA_1950, ERA_1970, ERA_1990, ERA_2000, ERA_2010, ERA_COUNT } Era;

    static const char *era_name[ERA_COUNT] = {
        "1950s", "1970s", "1990s", "2000s", "2010s+"
    };

    typedef struct { const Engine *eng; Era era; } BoardEntry;

    /* period-order: mailboxes and piece-centric first, modern bitboards last */
    static const BoardEntry all[] = {
        { &engine_plist,        ERA_1950 },
        { &engine_pset,         ERA_1950 },
        { &engine_8x8,          ERA_1950 },
        { &engine_0x88,         ERA_1970 },
        { &engine_10x12,        ERA_1970 },
        { &engine_16x16,        ERA_1970 },
        { &engine_rotated,      ERA_1990 },
        { &engine_rotpure,      ERA_2010 },
        { &engine_rotidx,       ERA_1990 },
        { &engine_oline,        ERA_1990 },
        { &engine_classical,    ERA_1990 },
        { &engine_kogge,        ERA_2000 },
        { &engine_dumb7,        ERA_2000 },
        { &engine_hyper,        ERA_2000 },
        { &engine_magic,        ERA_2000 },
        { &engine_kinder,       ERA_2000 },
#if defined(__aarch64__)
        { &engine_qbb,          ERA_2000 },
#endif
        { &engine_15x15,        ERA_2000 },
    };
    const Engine *engs[sizeof all / sizeof all[0]];
    Era eras[sizeof all / sizeof all[0]];
    int nEng = 0;
    for (int i = 0; i < (int)(sizeof all / sizeof all[0]); i++) {
        if (!engFilter) {
            engs[nEng] = all[i].eng;
            eras[nEng] = all[i].era;
            nEng++;
            continue;
        }
        /* engFilter may be a comma-separated list of prefixes */
        char filt[128];
        snprintf(filt, sizeof filt, "%s", engFilter);
        int match = 0;
        for (char *tok = strtok(filt, ","); tok; tok = strtok(NULL, ",")) {
            if (strstr(all[i].eng->name, tok)) { match = 1; break; }
        }
        if (match) {
            engs[nEng] = all[i].eng;
            eras[nEng] = all[i].era;
            nEng++;
        }
    }
    for (int i = 1; i < nEng; i++) {
        const Engine *e = engs[i];
        Era er = eras[i];
        int j = i - 1;
        while (j >= 0 && eras[j] > er) {
            engs[j + 1] = engs[j];
            eras[j + 1] = eras[j];
            j--;
        }
        engs[j + 1] = e;
        eras[j + 1] = er;
    }
    if (nEng == 0) {
        fprintf(stderr, "no engine matches '%s'\n", engFilter);
        return 1;
    }

    if (selftest) {
        int ok = selftest_engines(engs, nEng);
        printf(ok ? "SELFTEST PASS\n" : "SELFTEST FAIL\n");
        return ok ? 0 : 1;
    }

    if (eval_mode) {
        const char *sep = "+--------------------------------+--------------+----------+------------+-------+";
        printf("\n== Eval benchmark: %d reps ==\n", eval_reps);
        printf("%s\n\n", fen);
        printf("%s\n", sep);
        printf("| %-30s | %12s | %8s | %10s | %5s |\n",
               "Board", "Evals", "Time (s)", "Evals/s", "Score");
        printf("%s\n", sep);
        for (int i = 0; i < nEng; i++) {
            void *b = calloc(1, engs[i]->size);
            engs[i]->init(b);
            if (!engs[i]->from_fen(b, fen)) {
                fprintf(stderr, "%s: bad FEN\n", engs[i]->name);
                free(b);
                continue;
            }
            if (!engs[i]->eval) {
                printf("| %-30s | %12s | %8s | %10s | %5s |\n",
                       engs[i]->name, "-", "-", "-", "-");
                free(b);
                continue;
            }
            int score = 0;
            double t = eval_bench(engs[i], b, eval_reps, &score);
            char ns[40], ts[24], eps[40];
            fmt_num(eval_reps, ns, sizeof ns);
            snprintf(ts, sizeof ts, "%.3f", t);
            U64 epsv = (t > 0.0) ? (U64)((double)eval_reps / t) : 0;
            fmt_num(epsv, eps, sizeof eps);
            printf("| %-30s | %12s | %8s | %10s | %+5d |\n",
                   engs[i]->name, ns, ts, eps, score);
            free(b);
        }
        printf("%s\n", sep);
        return 0;
    }

    if (search_mode) {
        const char *sep = "+--------------------------------+----------+--------+--------------+----------+------------+-------+";
        printf("\n== Search benchmark: depth %d ==\n", depth);
        printf("%s\n\n", fen);
        printf("%s\n", sep);
        printf("| %-30s | %-8s | %-6s | %12s | %8s | %10s | %5s |\n",
               "Board", "Best", "Depth", "Nodes", "Time (s)", "NPS", "Eval");
        printf("%s\n", sep);
        for (int i = 0; i < nEng; i++) {
            void *b = calloc(1, engs[i]->size);
            engs[i]->init(b);
            if (!engs[i]->from_fen(b, fen)) {
                fprintf(stderr, "%s: bad FEN\n", engs[i]->name);
                free(b);
                continue;
            }
            if (!engs[i]->eval || !engs[i]->in_check) {
                printf("| %-30s | %-8s | %-6s | %12s | %8s | %10s | %5s |\n",
                       engs[i]->name, "n/a", "-", "-", "-", "-", "-");
                free(b);
                continue;
            }
            SearchResult r = search_run(engs[i], b, depth);
            char mv[16] = "----";
            if (r.best_move) engs[i]->move_to_uci(r.best_move, mv);
            char ns[40], ts[24], npsbuf[40];
            fmt_num(r.nodes, ns, sizeof ns);
            snprintf(ts, sizeof ts, "%.3f", r.time);
            U64 nps = (r.time > 0.0) ? (U64)((double)r.nodes / r.time) : 0;
            fmt_num(nps, npsbuf, sizeof npsbuf);
            printf("| %-30s | %-8s | %-6d | %12s | %8s | %10s | %+5d |\n",
                   engs[i]->name, mv, r.depth, ns, ts, npsbuf, r.score);
            free(b);
        }
        printf("%s\n", sep);
        return 0;
    }

    Report reps[sizeof all / sizeof all[0]];
    double mob[sizeof all / sizeof all[0]];
    for (int i = 0; i < nEng; i++) {
        void *b = calloc(1, engs[i]->size);
        engs[i]->init(b);
        if (!engs[i]->from_fen(b, fen)) {
            fprintf(stderr, "%s: bad FEN\n", engs[i]->name);
            free(b);
            return 1;
        }
        reps[i] = perft_report(engs[i], b, depth);
        mob[i] = reps[i].mob_time * 1000.0;
        free(b);
    }

    const char *sep = "+----------+-------------------------------------+----------------+----------+--------------+--------------+";
    printf("\n== Comparison: perft %d ==\n", depth);
    printf("%s\n\n", fen);
    printf("%s\n", sep);
    printf("| %-8s | %-35s | %14s | %8s | %12s | %12s |\n", "Period", "Board", "Nodes", "Time (s)", "NPS", "Mobility(ms)");
    printf("%s\n", sep);
    for (int i = 0; i < nEng; i++) {
        double t = reps[i].time;
        U64 nps = (t > 0.0) ? (U64)((double)reps[i].nodes / t) : 0;
        char ns[40], ts[24], npsbuf[40], msbuf[16];
        fmt_num(reps[i].nodes, ns, sizeof ns);
        snprintf(ts, sizeof ts, "%.3f", t);
        fmt_num(nps, npsbuf, sizeof npsbuf);
        snprintf(msbuf, sizeof msbuf, "%.1f", mob[i]);
        printf("| %-8s | %-35s | %14s | %8s | %12s | %12s |\n",
               era_name[eras[i]], engs[i]->name, ns, ts, npsbuf, msbuf);
    }
    printf("%s\n", sep);
    return 0;
}
