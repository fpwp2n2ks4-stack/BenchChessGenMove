#!/bin/sh
# bench_quality.sh -- quality validation on the integrated search suite.
# Checks: bestmove exists, is legal, and matches expected bm when provided.
# Usage: ./bench_quality.sh [filter] [suite] [runs] [warmup] [max_nodes] [aspiration]
# Examples:
#   ./bench_quality.sh
#   ./bench_quality.sh "Rotated,Magic,Hyperbola RBIT,Quad"
#   ./bench_quality.sh "" tests/search-suite.epd 1 0 0 25
set -eu
cd "$(dirname "$0")"

FILTER=${1:-}
SUITE=${2:-tests/search-suite.epd}
RUNS=${3:-1}
WARMUP=${4:-0}
MAX_NODES=${5:-0}
ASPIRATION=${6:-25}

EFLAG=""
if [ -n "$FILTER" ]; then EFLAG="-e $FILTER"; fi

TMP=${TMPDIR:-/tmp}
CSV="$TMP/boards_search_quality.csv"
LOG="$TMP/boards_search_quality.log"

# shellcheck disable=SC2086
./boards suite search "$SUITE" $EFLAG --runs "$RUNS" --warmup "$WARMUP" --max-nodes "$MAX_NODES" --aspiration "$ASPIRATION" --csv "$CSV" | tee "$LOG"

echo ""
echo "== TOP 5 (quality suite, by geometric mean NPS median; excludes failures) =="
python3 - "$CSV" <<'PY'
import csv, math, sys
path=sys.argv[1]
by={}
fails={}
with open(path) as f:
    for r in csv.DictReader(f):
        if r.get('mode')!='searchsuite': continue
        e=r['engine']
        by.setdefault(e,[]).append(float(r['nps_med'] or 0))
        if r.get('ok','1')!='1': fails[e]=fails.get(e,0)+1
rows=[]
for e,vals in by.items():
    vals=[v for v in vals if v>0]
    if not vals: continue
    gm=math.exp(sum(math.log(v) for v in vals)/len(vals))
    rows.append((gm, fails.get(e,0), e, len(vals)))
rows.sort(reverse=True)
for i,(gm,fl,e,n) in enumerate(rows[:5],1):
    flag = f"  [FAILS={fl}]" if fl else ""
    print(f"{i}. {e:30s} GM_NPS={gm:12.0f}  cases={n}{flag}")
PY
echo "CSV: $CSV"
