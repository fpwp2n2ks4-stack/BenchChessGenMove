#!/bin/sh
# bench_search_suite.sh -- stabilized search benchmark over the integrated position suite.
# Usage: ./bench_search_suite.sh [filter] [suite] [runs] [warmup] [max_nodes] [aspiration]
# Examples:
#   ./bench_search_suite.sh
#   ./bench_search_suite.sh "Rotated,Magic,Hyperbola RBIT,Quad,Kogge,Kindergarten" tests/search-suite.epd 9 2 0 25
#   ./bench_search_suite.sh "" tests/search-suite.epd 5 1 200000 25
set -eu
cd "$(dirname "$0")"

FILTER=${1:-}
SUITE=${2:-tests/search-suite.epd}
RUNS=${3:-9}
WARMUP=${4:-2}
MAX_NODES=${5:-0}
ASPIRATION=${6:-25}

EFLAG=""
if [ -n "$FILTER" ]; then EFLAG="-e $FILTER"; fi

TMP=${TMPDIR:-/tmp}
CSV="$TMP/boards_search_suite.csv"
LOG="$TMP/boards_search_suite.log"

# shellcheck disable=SC2086
./boards suite search "$SUITE" $EFLAG --runs "$RUNS" --warmup "$WARMUP" --max-nodes "$MAX_NODES" --aspiration "$ASPIRATION" --csv "$CSV" | tee "$LOG"

echo ""
echo "== TOP 5 (search suite, geometric mean of median NPS per case) =="
python3 - "$CSV" <<'PY'
import csv, math, sys
path=sys.argv[1]
by={}
fails={}
nodes={}
with open(path) as f:
    for r in csv.DictReader(f):
        if r.get('mode')!='searchsuite': continue
        e=r['engine']; case=r.get('id') or r.get('fen')
        by.setdefault(e,[]).append(float(r['nps_med'] or 0))
        nodes.setdefault(case,set()).add(r.get('nodes'))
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
# small stability note: nodes consistency
inconsistent=[c for c,s in nodes.items() if len(s)>1]
print(f"Node-consistency: {len(nodes)-len(inconsistent)}/{len(nodes)} cases identical across engines")
PY
echo "CSV: $CSV"
