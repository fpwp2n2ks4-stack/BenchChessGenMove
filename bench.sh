#!/bin/sh
# bench.sh -- eval + search benchmark protocol.
# Usage: ./bench.sh [depth] [eval_reps] [filter]
#   depth      search depth (default 6)
#   eval_reps  eval benchmark iterations (default 2000000)
#   filter     comma-separated -e prefixes (default: all engines;
#              engines without eval/in_check show up as "n/a")
# Examples:
#   ./bench.sh                          # all engines, depth 6, 2M reps
#   ./bench.sh 7 2000000 "8x8 Mailbox,Magic,Rotated Bitboards,Piece-Lists,Quad"

cd "$(dirname "$0")"

DEPTH=${1:-6}
REPS=${2:-2000000}
FILTER=${3:-}

if [ -n "$FILTER" ]; then
    EFLAG="-e $FILTER"
else
    EFLAG=""
fi

POSITIONS="
startpos|rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1
kiwipete|r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1
wac|r1bqk2r/pppp1ppp/2n2n2/2b1p3/2B1P3/2N2N2/PPPP1PPP/R1BQK2R w KQkq - 0 1
endgame|8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1
"

echo "$POSITIONS" | while IFS='|' read -r name fen; do
    [ -z "$name" ] && continue
    echo ""
    echo "########## Position: $name ##########"
    echo "FEN: $fen"
    echo ""
    echo "--- EVAL BENCH ($REPS reps) ---"
    # shellcheck disable=SC2086
    ./boards eval "$REPS" "$fen" $EFLAG
    echo ""
    echo "--- SEARCH BENCH (depth $DEPTH) ---"
    # shellcheck disable=SC2086
    ./boards search "$DEPTH" "$fen" $EFLAG
done
