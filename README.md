# Boards - Chess Board Representation Benchmarks

This repository compares several chess board representations implemented in C (mailbox, bitboards, magic bitboards, etc.) through a common engine interface.  
The goal is to measure and compare their performance on typical engine tasks: move generation/perft, mobility, evaluation, and search.

## Acknowledgments

Huge thanks to the contributors of the **Chess Programming Wiki** (https://chessprogramming.org).
The board representations benchmarked in this project — mailbox (8x8, 10x12, 16x16), 0x88,
piece-lists/piece-sets, rotated bitboards, rotated indices, hyperbola quintessence, magic
bitboards, kindergarten bitboards, Kogge-Stone, dumb7fill, occupancy of any line, and the
"classical" ray-attacks approach — are based on the algorithms, explanations and code
examples published by that community. This project would not exist without their freely
shared knowledge.

## Available Features (overview)

- **18 board representations** through a common `Engine` interface: 11 bitboards + 7 non-bitboards (mailbox / piece-centric).
- **Comparative multi-engine perft**: NPS, time, mobility, leaf bulk-counting (disable with `--no-bulk` to measure make/unmake at the leaves).
- **Perft self-test** (`-t`): validates all engines against reference values.
- **Eval benchmark**: evaluation throughput (evals/s) per engine.
- **Generic engine-like search**: fail-soft negamax alpha-beta, captures/promotions quiescence, iterative deepening + PV, incremental eval, PV/MVV-LVA/killers/history ordering, aspiration windows, `--movetime-ms` / `--max-nodes` limits, stabilized runs `--runs/--warmup` (min/median/max, median NPS).
- **EPD suites** (`suite perft|diff|search|all`): expected-node validation, cross-engine node + mobility diff, search quality validation (legal best move + expected `bm`) and multi-position NPS bench.
- **CSV export** for all modes (`--csv`), formats documented below.
- **Engine filtering** (`-e`, comma-separated substrings).
- **Magic initialization benchmark** (`-M`): compares occupancy enumeration methods.
- **Benchmark scripts**: `bench.sh`, `bench_all.sh`, `bench_quality.sh`, `bench_search_suite.sh`, `bench_full.sh` (full protocol + bitboards/non-bitboards group rankings + weighted ranking).
- **Portability**: `compat.h` layer (clang / GCC / MSVC), Windows build via `build_msvc.bat` or WSL2/MSYS2.
- **Man page**: `boards.1`.

## Contents

- `eng.h` - common interface (`Engine`), move encoding, piece types, shared structures.
- `compat.h` - portability layer (builtins wrappers, monotonic time) included from `eng.h`.
- `main.c` - CLI entry point (perft, self-test, eval bench, search bench, suites).
- `common.c` - shared utilities (piece/PST tables, FEN parsing, perft, mobility/eval benches, self-test, EPD suites).
- `search.c` - generic search (negamax alpha-beta, quiescence, iterative deepening) with an incremental eval (score maintained on a stack across make/unmake) and a caps-only quiescence generator.
- `board_*.c` - implementations of the different board representations.
- `tests/perft-suite.epd` - perft validation suite (25 positions with expected node counts).
- `tests/search-suite.epd` - search quality/bench suite (12 positions, optional expected best move).
- `bench.sh` - eval + search benchmark on 4 predefined positions.
- `bench_all.sh` - full per-engine protocol (perft/eval/search/suites), outputs to `results/`.
- `bench_quality.sh` - quality validation on the search suite + top 5.
- `bench_search_suite.sh` - stabilized search bench on the position suite + top 5.
- `bench_full.sh` - complete 6-step protocol + raw metrics + per-group and weighted rankings.
- `build_msvc.bat` - Windows MSVC (x64) build.
- `Makefile` - build rules (clang, `-O3 -march=native -flto`).
- `boards.1` - man page (`man -l boards.1` or `MANPATH=. man boards`).
- `results/` - benchmark outputs (CSV + logs), one directory per run.

## Included Engines / Representations

The binary registers the following engines (depending on platform), grouped as used by
`bench_full.sh` rankings:

**Bitboards** (state = `U64` bitboards per piece type):
- `Rotated Bitboards`, `Hyperbola RBIT` (pure hyperbola), `Rotated Indices`
- `Occupancy of any Line`, `Ray Attacks` (classical)
- `Kogge-Stone Algorithm`, `Dumb7Fill`, `Hyperbola Quintessence`
- `Magic Bitboards`, `Kindergarten Bitboards`
- `Quad-Bitboards (NEON)` (built only on `aarch64`)

**Non-bitboards** (mailbox arrays / piece-centric):
- `Piece-Lists`, `Piece-Sets`
- `8x8 Mailbox (square centric)`, `0x88 board (16x8)`, `Mailbox 10x12`, `16x16`
- `Vector Attacks 15x15`

The exact displayed names come from each engine's `name` field.

## Requirements

- `clang` (default in the `Makefile`)
- `make`
- A standard C toolchain on macOS/Linux

> Note: `board_qbb.c` is compiled only on `arm64/aarch64`.

## Portability (Windows / Linux / compilers)

A portability layer lives in `compat.h` (included from `eng.h`). All
GNU/Clang builtins used by the board implementations are wrapped:

| Wrapper | Clang | GCC | MSVC (x64) |
|---|---|---|---|
| `port_popcountll` | `__builtin_popcountll` | idem | `__popcnt64` |
| `port_ctzll` / `port_ctz` | `__builtin_ctzll/ctz` | idem | `_BitScanForward64` / `_BitScanForward` |
| `port_clzll` | `__builtin_clzll` | idem | `_BitScanReverse64` |
| `port_bitreverse64` | `__builtin_bitreverse64` | SWAR fallback (< GCC 17) | SWAR fallback |
| `port_now_s` | `clock_gettime(CLOCK_MONOTONIC)` | idem | QueryPerformanceCounter (old SDKs) |

- **Linux**: builds as-is with Clang. GCC works too (the SWAR bit-reverse
  fallback covers GCC < 17, which lacks `__builtin_bitreverse64`).
- **Windows**:
  - **WSL2**: nothing to change (Linux toolchain).
  - **MSYS2 / MinGW**: use the Clang package; `make` works as on Linux.
  - **MSVC (x64)**: run `build_msvc.bat` from a "x64 Native Tools Command
    Prompt" (VS 2019 16.8+ for `/std:c11`). No Makefile needed.
- `board_qbb.c` (Quad-Bitboards NEON) stays ARM64-only
  (`#if defined(__aarch64__)`); MSVC ARM64 defines `_M_ARM64` instead, so
  the engine is compiled out there as well.
- Define `PORT_FORCE_SWAR_BITREVERSE` to force the portable bit-reverse
  path even on Clang (used to validate the fallback against the builtin).

Verification done on the dev machine (Clang): full rebuild warning-free,
`./boards -t` self-test passes (also with `PORT_FORCE_SWAR_BITREVERSE`
forced project-wide), search suite 216/216 checks OK, and the SWAR
bit-reverse matches `__builtin_bitreverse64` on 1M+ random values.
The MSVC intrinsics paths could not be compile-tested on macOS.

## Build

```sh
make          # produces ./boards
make clean
```

On Windows MSVC: run `build_msvc.bat` (from a "x64 Native Tools Command Prompt").

## CLI Reference

```
./boards [depth] [fen] [-t] [-e prefix] [-M] [--csv file] [--no-bulk]
./boards search <depth> [fen] [-e prefix] [--csv file] [--runs N] [--warmup N]
           [--movetime-ms MS] [--max-nodes N] [--aspiration CP]
./boards eval [reps] [fen] [-e prefix] [--csv file]
./boards suite <perft|diff|search|all> [suite.epd] [-d depth] [-e prefix]
           [--moves-depth N] [--mobility-reps N] [--include-960] [--csv file]
           [--runs N] [--warmup N] [--movetime-ms MS] [--max-nodes N] [--aspiration CP]
```

### Global options

| Option | Effect |
|---|---|
| `-e prefix` | only run engines whose name contains one of the substrings (comma-separated list) |
| `--csv file` | machine-readable CSV export (formats below) |
| `--no-bulk` | disable perft leaf bulk-counting (measures make/unmake at the leaves) |
| `--runs N` / `--warmup N` | repeated runs + warmup, min/median/max statistics and median NPS (`search` mode) |
| `--movetime-ms MS` | search time limit per run (0 = unlimited) |
| `--max-nodes N` | search node limit per run (0 = unlimited) |
| `--aspiration CP` | aspiration window in centipawns (0 = off, default 25 in search mode) |

### Perft (engine comparison)

```sh
./boards [depth] [fen] [-e prefix] [--no-bulk] [--csv file]
# examples
./boards 5
./boards 6 -e Magic
./boards 5 "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1" -e "8x8,Magic,Rotated"
```

The summary table reports: era, engine, nodes, time, NPS (bulk and no-bulk,
ratio), mobility time. Default depth: 6, default position: startpos.

### Perft self-test

```sh
./boards -t              # all engines against reference values
./boards -t -e "8x8,Magic"
```

### Eval benchmark

```sh
./boards eval [reps] [fen] [-e prefix] [--csv file]
./boards eval 2000000
./boards eval 1000000 "<kiwipete>" -e Magic
```

### Search benchmark (engine-like)

The `search` mode compares representations on a workload closer to a real engine than perft:

- fail-soft negamax alpha-beta
- captures/promotions quiescence (`gen_caps` when available, otherwise filtered from `gen_legal`)
- iterative deepening + PV
- ordering: PV move, MVV-LVA, promotions, killers (2/ply), history heuristic
- **incremental eval**: white-POV score maintained on a stack across make/unmake (material + PST + bishop pair + pawn structure), O(1) per node
- quiescence: fail-soft stand-pat, simple delta pruning + light SEE-like filter
- optional **aspiration windows**, `--movetime-ms` / `--max-nodes` limits
- stabilized bench: `--runs N --warmup N` (min/median/max, median NPS)

```sh
./boards search 6 --runs 5 --warmup 1 --aspiration 25
./boards search 7 "<kiwipete>" --runs 9 --warmup 2
./boards search 6 --movetime-ms 200 --max-nodes 0 -e "Magic,Rotated,Hyper"
```

The table reports: best move (UCI), depth reached, nodes, time, NPS, score.

### Magic initialization benchmark

```sh
./boards -M    # compares occupancy enumeration methods (index/transform vs carry-rippler)
```

### EPD suites

```sh
./boards suite perft  tests/perft-suite.epd  [-d max_depth] [-e pref] [--include-960] [--csv file]
./boards suite diff   tests/perft-suite.epd  [-d max_depth] [-e pref] [--mobility-reps N] [--csv file]
./boards suite search tests/search-suite.epd [--runs N] [--warmup N] [--aspiration CP] [--max-nodes N] [--csv file]
./boards suite all    tests/perft-suite.epd  # = perft + diff
```

- **`suite perft`**: for each case, computes perft at the file depth (capped by `-d`) and validates against the expected nodes. Chess960 cases are skipped unless `--include-960`.
- **`suite diff`**: cross-checks each engine against the **first selected engine** (reference): identical nodes + identical white/black mobility counts (`--mobility-reps N` iterations, default 1000).
- **`suite search`**: for each case and engine, checks that a best move is produced, that it is **legal**, and that it matches the expected `bm` when provided; reports score, nodes, median time, median NPS. If the default suite path is given in search mode, it automatically switches to `tests/search-suite.epd`.
- **`--moves-depth N`**: accepted parameter (reserved, currently unused by the perft suite).

**`tests/perft-suite.epd` format** (semicolon-separated lines, `#` = comment):
```
fen;depth;expected_nodes;chess960(0/1)
```

**`tests/search-suite.epd` format**:
```
fen;depth;bm(optional uci);id(optional)
# empty bm = no best-move assertion (smoke bench/quality only)
```

### CSV formats

| Mode | Columns |
|---|---|
| perft | `mode,engine,period,fen,depth,nodes,time_s,nps,time_nobulk_s,nps_nobulk,bulk_ratio,mobility_ms` |
| eval | `mode,engine,fen,reps,time_s,evals_per_s,score` |
| search | `mode,engine,fen,best,depth,seldepth,nodes,time_s,nps,score,time_min_s,time_max_s,time_med_s,nps_med,runs,warmup,stopped` |
| suite perft | `mode,engine,fen,depth,expected,got,time_s,nps,ok,skipped,detail` |
| suite diff | `mode,engine,fen,depth,ref_nodes,got_nodes,ref_mob_w,ref_mob_b,got_mob_w,got_mob_b,ok,detail` |
| suite search | `mode,engine,fen,id,depth,best,score,nodes,time_med_s,nps_med,ok,detail` |

## Benchmark scripts

| Script | Role | Usage |
|---|---|---|
| `bench.sh` | eval + search on 4 predefined positions (startpos, kiwipete, wac, endgame) | `./bench.sh [depth=6] [eval_reps=2000000] [filter]` |
| `bench_all.sh` | full per-engine protocol (hardcoded list of 18 engines): perft, eval, search, perft suite, diff suite; outputs to `results/bench_<timestamp>/` | `./bench_all.sh [perft_depth=4] [eval_reps=100000] [search_depth=4] [suite_depth=2] [suite]` |
| `bench_quality.sh` | quality validation on the search suite + top 5 (GM of median NPS, failures excluded) | `./bench_quality.sh [filter] [suite] [runs=1] [warmup=0] [max_nodes=0] [aspiration=25]` |
| `bench_search_suite.sh` | stabilized search bench on the suite (default 9 runs / 2 warmup) + top 5 + node-consistency note across engines | `./bench_search_suite.sh [filter] [suite] [runs=9] [warmup=2] [max_nodes=0] [aspiration=25]` |
| `bench_full.sh` | **complete 6-step protocol** (perft 2 pos, eval 2 pos, stabilized search 3 pos, perft suite, diff suite, search suite) + raw metrics + rankings: per metric, per group (bitboards / non-bitboards), raw global (equal weights), **weighted global** (weights and qualitative scores editable at the top of the python block) | `./bench_full.sh [filter] [out_dir]` — empty filter (default) = **all engines** |
| `build_msvc.bat` | Windows MSVC x64 build | from a "x64 Native Tools Command Prompt" |

Examples:

```sh
./bench_full.sh                                    # all 18 engines, group analysis
./bench_full.sh "Rotated,Magic,Kindergarten" run1  # subset + output directory
./bench_quality.sh                                 # fast quality validation (~1 min)
./bench_search_suite.sh "Rotated,Magic,Quad"       # stabilized bench on 3 engines
```

CSV and logs from each run are kept in `results/<name>_<timestamp>/` (or `$TMPDIR` for the quality/search_suite scripts).

## Recent results

Latest full 18-engine bench (`results/bench_full_20261219_101213`, `bench_full.sh` protocol, 0 failures on 216 search checks + 360 perft checks + diff):

- **Bitboards group** (11 engines): winner **Rotated Bitboards** (weighted 0.934), then Kindergarten (0.849) and Magic (0.834). Group averages: search 8.15 M NPS, perft 121 M NPS.
- **Non-bitboards group** (7 engines): winner **16x16** (weighted 0.782; absolute perft leader at 212 M NPS but ~10x slower eval), then Piece-Lists (0.743). Group averages: search 6.65 M NPS (−18 %), perft 80.5 M NPS (−34 %).
- **Weighted global ranking** (weights: search 35 %, perft 25 %, eval 15 %, portability 15 %, simplicity 10 %): **1. Rotated Bitboards (0.934)**, 2. Kindergarten, 3. Magic, 4. Hyperbola RBIT, 5. Occupancy of any Line… best non-bitboard: 16x16 (9th, 0.782).
- **Recommended base for building an engine: Rotated Bitboards** (see Notes).

Kindergarten implementation measured against **sungorus** (local fork with hardware bitscan/popcount): near tie in no-bulk perft (±2 %); sungorus' pure-shift rank index was A/B tested in `board_kinder.c`: **no measurable gain** on modern CPUs (multiply latency hidden by out-of-order execution) — original code kept.

### Historical results (search depth 7, 3 positions, runs=9 warmup=2, aspiration=25)

Top 5 (geometric mean of median NPS):

| Rank | Board | GM NPS | Startpos | Kiwipete | Midgame |
|---:|---|---:|---:|---:|---:|
| 1 | Quad-Bitboards (NEON) | 10,736,353 | 9,050,379 | 10,870,294 | 12,579,470 |
| 2 | Rotated Bitboards | 10,256,050 | 9,384,398 | 9,823,427 | 11,702,294 |
| 3 | Kogge-Stone Algorithm | 10,127,381 | 8,708,400 | 10,073,453 | 11,840,626 |
| 4 | Magic Bitboards | 10,061,570 | 8,990,511 | 9,784,197 | 11,579,442 |
| 5 | Kindergarten Bitboards | 9,954,478 | 8,808,067 | 9,713,143 | 11,529,622 |

Notes:
- Identical nodes per position on this run (807,321 / 3,116,394 / 3,194,305), same best moves (`e2e4`, `e2a6`, `c3d5`) -> more reliable NPS comparison.
- Gaps remain tight; prefer `--max-nodes` / more positions to separate engines.

## Roadmap (evaluation & search)

- **Evaluation**: MG/EG phases + interpolation, mobility (safe attacks), king safety (shield pawns / attacks around the king), castling, finer pawn structure (backward, phalanx), open/semi-open rook files.
- **Search**: TT/Zobrist (requires position key/API), null-move pruning, LMR, futility/pruning, IID, full SEE, extensions (check, passed pawn), time management.
- **Quality**: extend `tests/search-suite.epd` (WAC/STS subset, mate-in-N, endgames), add expected-score assertions (window), and fixed-budget multi-position bench (`--max-nodes`/`--movetime-ms`).

## Engine Interface (Overview)

Each representation implements an `Engine` struct (see `eng.h`) with:

- `init`, `from_fen`
- `gen_legal`, `mobility`
- `make`, `unmake`, `perft`
- `move_to_uci`
- `eval`, `in_check` (required for `search` mode)
- `gen_caps` (optional): legal captures + promotions only, used by quiescence; `NULL` = derive from `gen_legal`

Move encoding is shared (32-bit); `from`/`to` use each engine's internal square coordinate system.

## Notes

- This project is a benchmark/comparison harness, not a full UCI chess engine.
- **Base engine choice**: when building on a single representation, use
  **Rotated Bitboards** — best weighted ranking in the full 18-engine bench
  (3rd in search within 0.7 % of the leader, 2nd in perft, fastest mobility,
  fully portable C). *Hyperbola RBIT* leads raw search NPS but its edge relies
  on the ARM64 `rbit` single-instruction bit reverse; on x86 the same builtin
  lowers to a software bit-reversal sequence, so it is not performance-portable
  across CPU families. (`board_qbb.c`/NEON is strictly `aarch64`-only, gated in
  the `Makefile`.) The best non-bitboard, **16x16**, leads raw perft (212 M NPS)
  but pays a ~10x slower eval, which hurts real search.
- **Rotated vs Magic**: Rotated Bitboards (1990s) edges out Magic Bitboards
  (2000s) in these benches. The idea of the era matters less than the constant
  factors: rotated sliders are 4 plain table lookups into precomputed rotated
  attack tables, while this magic implementation pays a multiply-shift hash +
  index computation per slider move. On modern CPUs the rotated tables fit in
  cache, so the "newer" trick does not automatically win.
- **Kindergarten vs sungorus**: both kindergarten implementations measure within
  ±2 % of each other in no-bulk perft; sungorus uses a pure-shift rank index
  (cheaper in theory) but maintains extra state (mailbox mirror, Zobrist key,
  incremental material/PST) in `DoMove`. A pure-shift rank index was A/B tested
  in `board_kinder.c`: no measurable gain on modern out-of-order CPUs.
- Performance depends heavily on hardware, compiler, and flags (`-O3 -march=native`).
- A `boards` binary may already be present; rebuild with `make` to reflect local changes.

## Sample Bench Result

Command:

```sh
./boards 4 -e "8x8 Mailbox,0x88,Magic Bitboards,Rotated Bitboards,Piece-Lists"
```

Result (summary table, start position, perft depth 4):

```text
== Comparison: perft 4 ==
rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1

+----------+-------------------------------------+----------------+----------+--------------+--------------+
| Period   | Board                               |          Nodes | Time (s) |          NPS | Mobility(ms) |
+----------+-------------------------------------+----------------+----------+--------------+--------------+
| 1950s    | Piece-Lists                         |        197,281 |    0.003 |   72,609,863 |         36.1 |
| 1950s    | 8x8 Mailbox (square centric)        |        197,281 |    0.002 |   95,304,830 |         35.1 |
| 1970s    | 0x88 board (16x8)                   |        197,281 |    0.002 |   81,757,563 |         40.8 |
| 1990s    | Rotated Bitboards                   |        197,281 |    0.001 |  148,108,858 |         16.5 |
| 2000s    | Magic Bitboards                     |        197,281 |    0.001 |  146,134,074 |         19.4 |
+----------+-------------------------------------+----------------+----------+--------------+--------------+
```

Notes:
- This sample was run on the local machine used for this repository; results will vary by CPU/compiler.
- The full command also prints per-engine perft breakdowns before this summary table.
