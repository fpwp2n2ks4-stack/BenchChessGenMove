# Boards — Chess Board Representation Benchmarks

This repository compares several chess board representations implemented in C (mailbox, bitboards, magic bitboards, etc.) through a common engine interface.  
The goal is to measure and compare their performance on typical engine tasks: move generation/perft, mobility, evaluation, and search.

## Contents

- `eng.h` — common interface (`Engine`), move encoding, piece types, shared structures.
- `main.c` — CLI entry point (perft, self-test, eval bench, search bench).
- `common.c` — shared utilities (piece/PST tables, FEN parsing, perft, mobility/eval benches, self-test).
- `search.c` — generic search (negamax alpha-beta, quiescence, iterative deepening).
- `board_*.c` — implementations of the different board representations.
- `bench.sh` — benchmark script (eval + search) across several FEN positions.
- `Makefile` — build rules.

## Included Engines / Representations

The binary registers the following engines (depending on platform):

- `Piece-Lists`, `Piece-Sets` (piece-centric approaches)
- `8x8 Mailbox`, `0x88`, `10x12`, `16x16` (mailbox representations)
- `Rotated Bitboards`, `Pure hyperbola`, `Rotated Indices`
- `Occupancy of any Line`, `Ray Attacks / Classical`
- `Kogge-Stone`, `Dumb7Fill`, `Hyperbola Quintessence`
- `Magic Bitboards`, `Kindergarten Bitboards`
- `Quad-Bitboards (NEON)` (built only on `aarch64`)
- `15x15` (vector attacks)

The exact displayed names come from each engine's `name` field.

## Requirements

- `clang` (default in the `Makefile`)
- `make`
- A standard C toolchain on macOS/Linux

> Note: `board_qbb.c` is compiled only on `arm64/aarch64`.

## Build

```sh
make
```

Clean:

```sh
make clean
```

This produces the `./boards` executable.

## Usage

### Help

```sh
./boards -h
```

### Perft (engine comparison)

Runs perft to the requested depth (default: `6`) from the start position, or from a provided FEN.

```sh
./boards [depth] [fen] [-e prefix]
```

Examples:

```sh
./boards 5
./boards 6 "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
./boards 6 -e Magic
./boards 5 "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1" -e "8x8,Magic,Rotated"
```

The summary table reports: period, engine name, nodes, time, NPS, mobility time.

### Perft self-test

Checks engines against reference perft values.

```sh
./boards -t
./boards -t -e "8x8,Magic"
```

### Evaluation benchmark

Measures `eval` throughput (evaluations per second) on a position.

```sh
./boards eval [reps] [fen] [-e prefix]
```

Examples:

```sh
./boards eval
./boards eval 2000000
./boards eval 1000000 "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1" -e Magic
```

### Search benchmark

Runs a generic search (negamax alpha-beta + quiescence, iterative deepening) to a given depth.

```sh
./boards search <depth> [fen] [-e prefix]
```

Examples:

```sh
./boards search 6
./boards search 7 "r1bqk2r/pppp1ppp/2n2n2/2b1p3/2B1P3/2N2N2/PPPP1PPP/R1BQK2R w KQkq - 0 1"
./boards search 6 -e "8x8,Magic,Hyper"
```

The table reports: best move (UCI), depth reached, nodes, time, NPS, score.

### Engine filtering (`-e`)

`-e` accepts a name prefix/substring, or a comma-separated list:

```sh
./boards 6 -e "Magic,8x8,Rotated"
```

Only engines whose names contain one of the filters are run.

### Magic initialization benchmark

Compares the enumeration methods used for magic bitboard initialization:

```sh
./boards -M
```

## Benchmark Script

`bench.sh` runs `eval` and `search` benchmarks on a predefined set of positions.

```sh
./bench.sh [depth] [eval_reps] [filter]
```

Examples:

```sh
./bench.sh
./bench.sh 6 2000000
./bench.sh 7 2000000 "8x8 Mailbox,Magic,Rotated Bitboards,Piece-Lists,Quad"
```

- `depth`: search depth (default: `6`)
- `eval_reps`: eval benchmark iterations (default: `2000000`)
- `filter`: optional comma-separated prefixes passed to `-e`

## Engine Interface (Overview)

Each representation implements an `Engine` struct (see `eng.h`) with:

- `init`, `from_fen`
- `gen_legal`, `mobility`
- `make`, `unmake`, `perft`
- `move_to_uci`
- `eval`, `in_check` (required for `search` mode)

Move encoding is shared (32-bit); `from`/`to` use each engine's internal square coordinate system.

## Notes

- This project is a benchmark/comparison harness, not a full UCI chess engine.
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
