#include "eng.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int magic_init_bench(void);   /* board_magic.c */

static void usage(const char *prog) {
    printf("usage: %s [depth] [fen] [-t] [-e prefix] [-M] [--csv file] [--runs N] [--warmup N]\n", prog);
    printf("       %s search <depth> [fen] [-e prefix] [--csv file] [--runs N] [--warmup N] [--movetime-ms MS] [--max-nodes N] [--aspiration CP]\n", prog);
    printf("       %s eval [reps] [fen] [-e prefix] [--csv file]\n", prog);
    printf("       %s suite <perft|diff|search|all> [suite.epd] [-d depth] [-e prefix] [--moves-depth N] [--mobility-reps N] [--include-960] [--csv file] [--runs N] [--warmup N] [--movetime-ms MS] [--max-nodes N] [--aspiration CP]\n", prog);
    printf("  depth   perft depth (default 6) / search depth\n");
    printf("  reps    eval benchmark iterations (default 1000000)\n");
    printf("  fen     position in FEN (default startpos)\n");
    printf("  -t      run the perft self-test against reference values\n");
    printf("  -e pref run only engines whose name contains pref (comma-separated)\n");
    printf("  -M      benchmark the two magic-init enumeration methods\n");
    printf("  --csv   write machine-readable rows to a CSV file (perft/eval/search/suite)\n");
    printf("  --no-bulk  disable perft leaf bulk-counting (measures make/unmake at leaves too)\n");
    printf("  --runs N / --warmup N  repeat benchmark runs and report median/min/max (search)\n");
    printf("  --movetime-ms MS       search time limit per run (0 = unlimited)\n");
    printf("  --max-nodes N          search node limit per run (0 = unlimited)\n");
    printf("  --aspiration CP        aspiration window in centipawns (0 = off, default 25 in search mode)\n");
    printf("  suite   run an EPD suite (perft, diff vs first selected engine, or search quality/bench)\n");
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

static void csv_escape(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const char *p = s; p && *p; p++) {
        if (*p == '"') fputc('"', fp);
        fputc(*p, fp);
    }
    fputc('"', fp);
}


int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    init_shared();

    int depth = 6;
    const char *fen = START_FEN;
    int selftest = 0;
    int search_mode = 0;
    int eval_mode = 0;
    int suite_mode = 0;
    int eval_reps = 1000000;
    const char *engFilter = NULL;
    const char *csv_path = NULL;
    const char *suite_kind = "perft";
    const char *suite_path = "tests/perft-suite.epd";
    int suite_max_depth = 0; /* 0 = use case depth */
    int suite_include_960 = 0;
    int suite_moves_depth = 1;
    int suite_mobility_reps = 10000;
    int runs = 1;
    int warmup = 0;
    int movetime_ms = 0;
    U64 max_nodes = 0;
    int aspiration = 25; /* search default */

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
    } else if (argc > 1 && !strcmp(argv[1], "suite")) {
        suite_mode = 1;
        argstart = 2;
        if (argc > argstart && argv[argstart][0] != '-') {
            suite_kind = argv[argstart++];
        }
        if (argc > argstart && argv[argstart][0] != '-') {
            /* Either suite path or depth; treat as path if contains '/' '.' or endswith .epd */
            const char *a = argv[argstart];
            if (strchr(a, '/') || strchr(a, '.') || strstr(a, "epd")) {
                suite_path = a;
                argstart++;
            }
        }
        if (!strcmp(suite_kind, "search") && !strcmp(suite_path, "tests/perft-suite.epd"))
            suite_path = "tests/search-suite.epd";
    }

    for (int i = argstart; i < argc; i++) {
        if (!strcmp(argv[i], "-t")) {
            selftest = 1;
        } else if (!strcmp(argv[i], "-M")) {
            return magic_init_bench();
        } else if (!strcmp(argv[i], "-e") && i + 1 < argc) {
            engFilter = argv[++i];
        } else if (!strcmp(argv[i], "--csv") && i + 1 < argc) {
            csv_path = argv[++i];
        } else if (!strcmp(argv[i], "-d") && i + 1 < argc) {
            if (suite_mode) suite_max_depth = atoi(argv[++i]);
            else depth = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--include-960")) {
            suite_include_960 = 1;
        } else if (!strcmp(argv[i], "--no-bulk")) {
            g_perft_bulk = 0;
        } else if (!strcmp(argv[i], "--runs") && i + 1 < argc) {
            runs = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--warmup") && i + 1 < argc) {
            warmup = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--movetime-ms") && i + 1 < argc) {
            movetime_ms = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--max-nodes") && i + 1 < argc) {
            max_nodes = (U64)strtoull(argv[++i], NULL, 10);
        } else if (!strcmp(argv[i], "--aspiration") && i + 1 < argc) {
            aspiration = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--moves-depth") && i + 1 < argc) {
            suite_moves_depth = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--mobility-reps") && i + 1 < argc) {
            suite_mobility_reps = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--suite") && i + 1 < argc) {
            suite_path = argv[++i];
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(argv[0]);
            return 0;
        } else if (is_number(argv[i])) {
            if (suite_mode && suite_max_depth == 0) suite_max_depth = atoi(argv[i]);
            else depth = atoi(argv[i]);
        } else {
            if (suite_mode) suite_path = argv[i];
            else fen = argv[i];
        }
    }
    if (depth < 1) depth = 1;
    if (suite_max_depth < 0) suite_max_depth = 0;
    if (suite_moves_depth < 0) suite_moves_depth = 0;
    if (suite_mobility_reps < 0) suite_mobility_reps = 0;
    if (runs < 1) runs = 1;
    if (warmup < 0) warmup = 0;
    if (movetime_ms < 0) movetime_ms = 0;
    if (aspiration < 0) aspiration = 0;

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

    if (suite_mode) {
        SuiteResult perft = {0,0,0,0};
        SuiteResult diff = {0,0,0,0};
        SearchSuiteResult srch = {0,0,0,0};
        int do_perft = (!strcmp(suite_kind, "perft") || !strcmp(suite_kind, "all"));
        int do_diff = (!strcmp(suite_kind, "diff") || !strcmp(suite_kind, "all"));
        int do_search = (!strcmp(suite_kind, "search"));
        if (!do_perft && !do_diff && !do_search) {
            fprintf(stderr, "unknown suite kind '%s' (expected perft|diff|search|all)\n", suite_kind);
            return 1;
        }
        if (do_search && !strcmp(suite_path, "tests/perft-suite.epd")) suite_path = "tests/search-suite.epd";
        if (do_perft)
            perft = perft_suite(engs, nEng, suite_path, suite_max_depth, suite_include_960, suite_moves_depth, csv_path != NULL, csv_path);
        if (do_diff) {
            const char *diff_csv = NULL;
            char diff_csv_buf[512];
            if (csv_path && do_perft) {
                snprintf(diff_csv_buf, sizeof diff_csv_buf, "%s.diff.csv", csv_path);
                diff_csv = diff_csv_buf;
            } else {
                diff_csv = csv_path;
            }
            diff = diff_suite(engs, nEng, suite_path, suite_max_depth, suite_include_960, suite_moves_depth, suite_mobility_reps, diff_csv != NULL, diff_csv);
        }
        if (do_search)
            srch = search_suite(engs, nEng, suite_path, suite_max_depth > 0 ? suite_max_depth : 0, runs, warmup, aspiration, movetime_ms, max_nodes, csv_path != NULL, csv_path);
        if (do_perft && do_diff) {
            printf("\nSuite totals: perft_failures=%d diff_failures=%d skipped(perft+diff)=%d+%d\n",
                   perft.failures, diff.failures, perft.skipped, diff.skipped);
        }
        return (perft.failures + diff.failures + srch.failures) ? 1 : 0;
    }

    if (eval_mode) {
        const char *sep = "+--------------------------------+--------------+----------+------------+-------+";
        FILE *cfp = NULL;
        if (csv_path) {
            cfp = fopen(csv_path, "w");
            if (!cfp) { fprintf(stderr, "cannot open csv output: %s\n", csv_path); return 1; }
            fprintf(cfp, "mode,engine,fen,reps,time_s,evals_per_s,score\n");
        }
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
                if (cfp) { fprintf(cfp, "eval,"); csv_escape(cfp, engs[i]->name); fputc(',', cfp); csv_escape(cfp, fen); fprintf(cfp, ",%d,,,,bad_fen\n", eval_reps); }
                free(b);
                continue;
            }
            if (!engs[i]->eval) {
                printf("| %-30s | %12s | %8s | %10s | %5s |\n",
                       engs[i]->name, "-", "-", "-", "-");
                if (cfp) { fprintf(cfp, "eval,"); csv_escape(cfp, engs[i]->name); fputc(',', cfp); csv_escape(cfp, fen); fprintf(cfp, ",%d,,,,no_eval\n", eval_reps); }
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
            if (cfp) {
                fprintf(cfp, "eval,"); csv_escape(cfp, engs[i]->name); fputc(',', cfp); csv_escape(cfp, fen);
                fprintf(cfp, ",%d,%.6f,%.3f,%d\n", eval_reps, t, (double)epsv, score);
            }
            free(b);
        }
        printf("%s\n", sep);
        if (cfp) fclose(cfp);
        return 0;
    }

    if (search_mode) {
        const char *sep = "+--------------------------------+----------+-------+---------+--------------+----------+--------------+----------+----------+----------+-------+";
        FILE *cfp = NULL;
        if (csv_path) {
            cfp = fopen(csv_path, "w");
            if (!cfp) { fprintf(stderr, "cannot open csv output: %s\n", csv_path); return 1; }
            fprintf(cfp, "mode,engine,fen,best,depth,seldepth,nodes,time_s,nps,score,time_min_s,time_max_s,time_med_s,nps_med,runs,warmup,stopped\n");
        }
        printf("\n== Search benchmark: depth %d (runs=%d warmup=%d movetime_ms=%d max_nodes=%llu aspiration=%d) ==\n",
               depth, runs, warmup, movetime_ms, (unsigned long long)max_nodes, aspiration);
        printf("%s\n\n", fen);
        printf("%s\n", sep);
        printf("| %-30s | %-8s | %5s | %7s | %12s | %8s | %12s | %8s | %8s | %8s | %5s |\n",
               "Board", "Best", "Depth", "SelDpth", "Nodes", "Time(s)", "NPS(med)", "Min(s)", "Med(s)", "Max(s)", "Eval");
        printf("%s\n", sep);
        for (int i = 0; i < nEng; i++) {
            void *b = calloc(1, engs[i]->size);
            engs[i]->init(b);
            if (!engs[i]->from_fen(b, fen)) {
                fprintf(stderr, "%s: bad FEN\n", engs[i]->name);
                if (cfp) { fprintf(cfp, "search,"); csv_escape(cfp, engs[i]->name); fputc(',', cfp); csv_escape(cfp, fen); fprintf(cfp, ",,0,0,0,0,0,0,0,0,0,0,%d,%d,0\n", runs, warmup); }
                free(b);
                continue;
            }
            if (!engs[i]->eval || !engs[i]->in_check) {
                printf("| %-30s | %-8s | %5s | %7s | %12s | %8s | %12s | %8s | %8s | %8s | %5s |\n",
                       engs[i]->name, "n/a", "-", "-", "-", "-", "-", "-", "-", "-", "-");
                if (cfp) { fprintf(cfp, "search,"); csv_escape(cfp, engs[i]->name); fputc(',', cfp); csv_escape(cfp, fen); fprintf(cfp, ",n/a,0,0,0,0,0,0,0,0,0,0,%d,%d,0\n", runs, warmup); }
                free(b);
                continue;
            }
            Fen8 f8;
            int root_color = WHITE;
            Fen8 *start_pos = NULL;
            if (fen_parse(fen, &f8)) { root_color = f8.turn; start_pos = &f8; }
            SearchOpts opt; search_opts_default(&opt);
            opt.max_depth = depth;
            opt.max_time_s = (movetime_ms > 0) ? ((double)movetime_ms / 1000.0) : 0.0;
            opt.max_nodes = max_nodes;
            opt.aspiration = aspiration;

            SearchResult last; memset(&last, 0, sizeof last);
            double times[64]; int nt = 0;
            double tmin = 1e30, tmax = 0.0, tsum = 0.0;
            for (int w = 0; w < warmup; w++) {
                void *bw = calloc(1, engs[i]->size);
                engs[i]->init(bw); engs[i]->from_fen(bw, fen);
                (void)search_run(engs[i], bw, root_color, start_pos, &opt);
                free(bw);
            }
            for (int rr = 0; rr < runs && rr < 64; rr++) {
                void *br = calloc(1, engs[i]->size);
                engs[i]->init(br); engs[i]->from_fen(br, fen);
                last = search_run(engs[i], br, root_color, start_pos, &opt);
                free(br);
                times[nt++] = last.time;
                if (last.time < tmin) tmin = last.time;
                if (last.time > tmax) tmax = last.time;
                tsum += last.time;
            }
            /* median */
            for (int a = 0; a < nt; a++) for (int c = a + 1; c < nt; c++) if (times[c] < times[a]) { double tmp=times[a]; times[a]=times[c]; times[c]=tmp; }
            double tmed = nt ? ((nt % 2) ? times[nt/2] : 0.5*(times[nt/2-1]+times[nt/2])) : 0.0;
            (void)tsum;

            char mv[16] = "----";
            if (last.best_move) engs[i]->move_to_uci(last.best_move, mv);
            char ns[40], ts[24], tminb[24], tmaxb[24], tmedb[24], npsbuf[40];
            fmt_num(last.nodes, ns, sizeof ns);
            snprintf(ts, sizeof ts, "%.3f", last.time);
            snprintf(tminb, sizeof tminb, "%.3f", tmin < 1e29 ? tmin : 0.0);
            snprintf(tmaxb, sizeof tmaxb, "%.3f", tmax);
            snprintf(tmedb, sizeof tmedb, "%.3f", tmed);
            U64 nps = (tmed > 0.0) ? (U64)((double)last.nodes / tmed) : 0;
            fmt_num(nps, npsbuf, sizeof npsbuf);
            printf("| %-30s | %-8s | %5d | %7d | %12s | %8s | %12s | %8s | %8s | %8s | %+5d |\n",
                   engs[i]->name, mv, last.depth, last.seldepth, ns, ts, npsbuf, tminb, tmedb, tmaxb, last.score);
            if (last.pv_len > 0) {
                printf("  PV: ");
                for (int k = 0; k < last.pv_len && k < 16; k++) {
                    char pmv[16]; engs[i]->move_to_uci(last.pv[k], pmv);
                    printf("%s%s", k ? " " : "", pmv);
                }
                if (last.stopped) printf("  [stopped]");
                printf("\n");
            }
            if (cfp) {
                fprintf(cfp, "search,"); csv_escape(cfp, engs[i]->name); fputc(',', cfp); csv_escape(cfp, fen); fputc(',', cfp);
                csv_escape(cfp, mv);
                fprintf(cfp, ",%d,%d,%llu,%.6f,%llu,%d,%.6f,%.6f,%.6f,%llu,%d,%d,%d\n",
                        last.depth, last.seldepth, (unsigned long long)last.nodes, last.time,
                        (unsigned long long)nps, last.score, tmin < 1e29 ? tmin : 0.0, tmax, tmed,
                        (unsigned long long)nps, runs, warmup, last.stopped);
            }
            free(b);
        }
        printf("%s\n", sep);
        if (cfp) fclose(cfp);
        return 0;
    }

    Report reps[sizeof all / sizeof all[0]];
    double mob[sizeof all / sizeof all[0]];
    FILE *cfp = NULL;
    if (csv_path) {
        cfp = fopen(csv_path, "w");
        if (!cfp) { fprintf(stderr, "cannot open csv output: %s\n", csv_path); return 1; }
        fprintf(cfp, "mode,engine,period,fen,depth,nodes,time_s,nps,time_nobulk_s,nps_nobulk,bulk_ratio,mobility_ms\n");
    }
    for (int i = 0; i < nEng; i++) {
        void *b = calloc(1, engs[i]->size);
        engs[i]->init(b);
        if (!engs[i]->from_fen(b, fen)) {
            fprintf(stderr, "%s: bad FEN\n", engs[i]->name);
            if (cfp) {
                fprintf(cfp, "perft,"); csv_escape(cfp, engs[i]->name); fputc(',', cfp); csv_escape(cfp, era_name[eras[i]]); fputc(',', cfp); csv_escape(cfp, fen); fprintf(cfp, ",%d,0,0,0,0\n", depth);
            }
            free(b);
            return 1;
        }
        reps[i] = perft_report(engs[i], b, depth);
        mob[i] = reps[i].mob_time * 1000.0;
        free(b);
    }

    const char *sep = "+----------+-------------------------------------+----------------+----------+--------------+------------+--------------+--------+--------------+";
    printf("\n== Comparison: perft %d ==\n", depth);
    printf("%s\n\n", fen);
    printf("%s\n", sep);
    printf("| %-8s | %-35s | %14s | %8s | %12s | %10s | %12s | %6s | %12s |\n",
           "Period", "Board", "Nodes", "Time (s)", "NPS(bulk)", "No-bulk(s)", "NPS(no-bulk)", "Ratio", "Mobility(ms)");
    printf("%s\n", sep);
    for (int i = 0; i < nEng; i++) {
        double t = reps[i].time;
        double tnb = reps[i].time_nobulk;
        U64 nps = (t > 0.0) ? (U64)((double)reps[i].nodes / t) : 0;
        U64 npsnb = (tnb > 0.0) ? (U64)((double)reps[i].nodes / tnb) : 0;
        char ns[40], ts[24], npsbuf[40], tsnb[24], npsnbbuf[40], ratio[16], msbuf[16];
        fmt_num(reps[i].nodes, ns, sizeof ns);
        snprintf(ts, sizeof ts, "%.3f", t);
        fmt_num(nps, npsbuf, sizeof npsbuf);
        snprintf(tsnb, sizeof tsnb, "%.3f", tnb);
        fmt_num(npsnb, npsnbbuf, sizeof npsnbbuf);
        if (tnb > 0.0 && t > 0.0) snprintf(ratio, sizeof ratio, "%.2fx", tnb / t);
        else snprintf(ratio, sizeof ratio, "-");
        snprintf(msbuf, sizeof msbuf, "%.1f", mob[i]);
        printf("| %-8s | %-35s | %14s | %8s | %12s | %10s | %12s | %6s | %12s |\n",
               era_name[eras[i]], engs[i]->name, ns, ts, npsbuf, tsnb, npsnbbuf, ratio, msbuf);
        if (cfp) {
            fprintf(cfp, "perft,"); csv_escape(cfp, engs[i]->name); fputc(',', cfp); csv_escape(cfp, era_name[eras[i]]); fputc(',', cfp); csv_escape(cfp, fen);
            fprintf(cfp, ",%d,%llu,%.6f,%llu,%.6f,%llu,%.3f,%.3f\n",
                   depth, (unsigned long long)reps[i].nodes, t, (unsigned long long)nps,
                   tnb, (unsigned long long)npsnb, (t > 0.0 ? tnb / t : 0.0), mob[i]);
        }
    }
    printf("%s\n", sep);
    if (cfp) fclose(cfp);
    return 0;
}
