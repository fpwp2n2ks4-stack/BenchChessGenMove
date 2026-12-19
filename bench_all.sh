#!/bin/sh
set -eu

cd "$(dirname "$0")"

PERFT_DEPTH=${1:-4}
EVAL_REPS=${2:-100000}
SEARCH_DEPTH=${3:-4}
SUITE_DEPTH=${4:-2}
SUITE=${5:-tests/perft-suite.epd}
FEN="rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
OUT_DIR="results/bench_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$OUT_DIR"

echo "== Boards benchmark =="
echo "perft_depth=$PERFT_DEPTH eval_reps=$EVAL_REPS search_depth=$SEARCH_DEPTH suite_depth=$SUITE_DEPTH"
echo "suite=$SUITE"
echo "output=$OUT_DIR"
echo

echo "Building..."
make -j4 >/dev/null
echo "Build OK"
echo

ENGINES="Piece-Lists
Piece-Sets
8x8 Mailbox
0x88
10x12
16x16
Rotated Bitboards
Hyperbola RBIT
Rotated Indices
Occupancy of any Line
Ray Attacks
Kogge-Stone
Dumb7Fill
Hyperbola Quintessence
Magic Bitboards
Kindergarten Bitboards
Quad-Bitboards
15x15"

slug() {
  echo "$1" | tr '[:upper:]' '[:lower:]' | sed 's/[^a-z0-9][^a-z0-9]*/-/g; s/^-//; s/-$//'
}

csv_last() {
  # print last CSV data row
  tail -n 1 "$1" 2>/dev/null || true
}

printf "%-30s | %10s | %10s | %10s | %10s | %10s | %8s\n" "Engine" "Perft NPS" "Mob ms" "Eval/s" "Search NPS" "Nodes" "Best"
printf "%-30s-+-%10s-+-%10s-+-%10s-+-%10s-+-%10s-+-%8s\n" "------------------------------" "----------" "----------" "----------" "----------" "----------" "--------"

echo "$ENGINES" | while IFS= read -r name; do
  [ -z "$name" ] && continue
  s=$(slug "$name")

  # Check availability (skip silently if engine filter matches nothing)
  if ! ./boards 1 "$FEN" -e "$name" --csv "$OUT_DIR/_probe_${s}.csv" >/tmp/boards_probe_$$.txt 2>&1; then
    printf "%-30s | %10s | %10s | %10s | %10s | %10s | %8s\n" "$name" "-" "-" "-" "-" "-" "SKIP"
    rm -f "$OUT_DIR/_probe_${s}.csv"
    continue
  fi
  if grep -q "no engine matches" /tmp/boards_probe_$$.txt 2>/dev/null; then
    printf "%-30s | %10s | %10s | %10s | %10s | %10s | %8s\n" "$name" "-" "-" "-" "-" "-" "N/A"
    rm -f "$OUT_DIR/_probe_${s}.csv"
    continue
  fi
  rm -f "$OUT_DIR/_probe_${s}.csv"

  # Perft
  ./boards "$PERFT_DEPTH" "$FEN" -e "$name" --csv "$OUT_DIR/perft_${s}.csv" > "$OUT_DIR/perft_${s}.txt" 2>&1 || true
  perft_nps=$(python3 -c "import csv; rows=list(csv.DictReader(open('$OUT_DIR/perft_${s}.csv'))); r=rows[-1] if rows else {}; print(r.get('nps','-'))" 2>/dev/null || echo "-")
  mob_ms=$(python3 -c "import csv; rows=list(csv.DictReader(open('$OUT_DIR/perft_${s}.csv'))); r=rows[-1] if rows else {}; print(r.get('mobility_ms','-'))" 2>/dev/null || echo "-")

  # Eval
  ./boards eval "$EVAL_REPS" "$FEN" -e "$name" --csv "$OUT_DIR/eval_${s}.csv" > "$OUT_DIR/eval_${s}.txt" 2>&1 || true
  eval_eps=$(python3 -c "import csv; rows=list(csv.DictReader(open('$OUT_DIR/eval_${s}.csv'))); r=rows[-1] if rows else {}; print(r.get('evals_per_s','-'))" 2>/dev/null || echo "-")

  # Search
  ./boards search "$SEARCH_DEPTH" "$FEN" -e "$name" --csv "$OUT_DIR/search_${s}.csv" > "$OUT_DIR/search_${s}.txt" 2>&1 || true
  search_nps=$(python3 -c "import csv; rows=list(csv.DictReader(open('$OUT_DIR/search_${s}.csv'))); r=rows[-1] if rows else {}; print(r.get('nps','-'))" 2>/dev/null || echo "-")
  search_nodes=$(python3 -c "import csv; rows=list(csv.DictReader(open('$OUT_DIR/search_${s}.csv'))); r=rows[-1] if rows else {}; print(r.get('nodes','-'))" 2>/dev/null || echo "-")
  best=$(python3 -c "import csv; rows=list(csv.DictReader(open('$OUT_DIR/search_${s}.csv'))); r=rows[-1] if rows else {}; print(r.get('best','-'))" 2>/dev/null || echo "-")

  printf "%-30s | %10s | %10s | %10s | %10s | %10s | %8s\n" "$name" "$perft_nps" "$mob_ms" "$eval_eps" "$search_nps" "$search_nodes" "$best"
done

rm -f /tmp/boards_probe_$$.txt

echo
echo "=============================="
echo "Suite perft (all engines, depth=$SUITE_DEPTH)"
echo "=============================="
./boards suite perft "$SUITE" -d "$SUITE_DEPTH" --csv "$OUT_DIR/suite-perft.csv" > "$OUT_DIR/suite-perft.txt" 2>&1 || true
tail -n 6 "$OUT_DIR/suite-perft.txt"

echo
echo "=============================="
echo "Suite diff (all engines, depth=$SUITE_DEPTH)"
echo "=============================="
./boards suite diff "$SUITE" -d "$SUITE_DEPTH" --mobility-reps 1000 --csv "$OUT_DIR/suite-diff.csv" > "$OUT_DIR/suite-diff.txt" 2>&1 || true
tail -n 10 "$OUT_DIR/suite-diff.txt"

echo
echo "Outputs saved in: $OUT_DIR"
