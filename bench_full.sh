#!/bin/sh
# bench_full.sh -- complete benchmark + rankings for a selection of engines.
# Runs: perft (2 positions), eval (2 positions), stabilized search (3 positions),
# perft suite (correctness + NPS), diff suite (cross-check + mobility),
# search suite (quality + NPS, 12 positions). Then prints raw metrics,
# per-metric rankings, per-group rankings (bitboards vs non-bitboards),
# an equal-weight global ranking and a weighted ranking (weights and
# qualitative scores are editable below, in the python block).
#
# Usage: ./bench_full.sh [filter] [out_dir]
#   filter  comma-separated -e prefixes; empty (default) = ALL engines
# Examples:
#   ./bench_full.sh                      # all 18 engines, group analysis
#   ./bench_full.sh "Rotated,Magic" run1 # custom filter + output dir
set -eu
cd "$(dirname "$0")"

FILTER=${1:-}
OUT_DIR=${2:-"results/bench_full_$(date +%Y%m%d_%H%M%S)"}
mkdir -p "$OUT_DIR"

EFLAG=""
if [ -n "$FILTER" ]; then EFLAG="-e $FILTER"; fi

STARTFEN="rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"
KIWI="r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1"
MID="r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10"

echo "== bench_full =="
echo "filter=${FILTER:-<all engines>}"
echo "output=$OUT_DIR"
echo

echo "== build =="
make -j4 >/dev/null
echo "Build OK"
echo

# shellcheck disable=SC2086
echo "== 1/6 perft (startpos d6, kiwipete d5) =="
./boards 6 "$STARTFEN" $EFLAG --csv "$OUT_DIR/perft_startpos.csv" > "$OUT_DIR/perft_startpos.txt" 2>&1
./boards 5 "$KIWI"      $EFLAG --csv "$OUT_DIR/perft_kiwipete.csv" > "$OUT_DIR/perft_kiwipete.txt" 2>&1

echo "== 2/6 eval (2M reps x 2 positions) =="
./boards eval 2000000 "$STARTFEN" $EFLAG --csv "$OUT_DIR/eval_startpos.csv"  > "$OUT_DIR/eval_startpos.txt" 2>&1
./boards eval 2000000 "$KIWI"      $EFLAG --csv "$OUT_DIR/eval_kiwipete.csv" > "$OUT_DIR/eval_kiwipete.txt" 2>&1

echo "== 3/6 search stabilise (3 positions, runs=5 warmup=1) =="
./boards search 6 "$STARTFEN" $EFLAG --runs 5 --warmup 1 --aspiration 25 --csv "$OUT_DIR/search_startpos.csv" > "$OUT_DIR/search_startpos.txt" 2>&1
./boards search 6 "$KIWI"      $EFLAG --runs 5 --warmup 1 --aspiration 25 --csv "$OUT_DIR/search_kiwipete.csv" > "$OUT_DIR/search_kiwipete.txt" 2>&1
./boards search 6 "$MID"       $EFLAG --runs 5 --warmup 1 --aspiration 25 --csv "$OUT_DIR/search_midgame.csv"  > "$OUT_DIR/search_midgame.txt" 2>&1

echo "== 4/6 suite perft (validation + NPS, profondeurs du fichier) =="
./boards suite perft tests/perft-suite.epd $EFLAG --csv "$OUT_DIR/suite_perft.csv" > "$OUT_DIR/suite_perft.txt" 2>&1

echo "== 5/6 suite diff (correctness croisee + mobilite) =="
./boards suite diff tests/perft-suite.epd $EFLAG --mobility-reps 200 --csv "$OUT_DIR/suite_diff.csv" > "$OUT_DIR/suite_diff.txt" 2>&1

echo "== 6/6 suite search (qualite + NPS, 12 positions, runs=5 warmup=1) =="
./boards suite search tests/search-suite.epd $EFLAG --runs 5 --warmup 1 --aspiration 25 --csv "$OUT_DIR/suite_search.csv" > "$OUT_DIR/suite_search.txt" 2>&1

echo
echo "== Rankings =="
python3 - "$OUT_DIR" <<'PY'
import csv, math, os, sys

out = sys.argv[1]

def rows(name):
    p = os.path.join(out, name)
    if not os.path.exists(p):
        return []
    with open(p) as f:
        return list(csv.DictReader(f))

def gm(vals):
    vals = [v for v in vals if v and v > 0]
    if not vals:
        return 0.0
    return math.exp(sum(math.log(v) for v in vals) / len(vals))

# ---- collect metrics per engine ----
M = {}

def eng(r):
    return r['engine']

ss_nps, ss_fail, ss_cases = {}, {}, {}
for r in rows('suite_search.csv'):
    if r.get('mode') != 'searchsuite':
        continue
    e = eng(r)
    ss_nps.setdefault(e, []).append(float(r['nps_med'] or 0))
    ss_cases[e] = ss_cases.get(e, 0) + 1
    if r.get('ok', '1') != '1':
        ss_fail[e] = ss_fail.get(e, 0) + 1

sp_nps, sp_fail = {}, {}
for r in rows('suite_perft.csv'):
    e = eng(r)
    if r.get('ok', '1') != '1':
        sp_fail[e] = sp_fail.get(e, 0) + 1
        continue
    sp_nps.setdefault(e, []).append(float(r['nps'] or 0))

ev = {}
for fn in ('eval_startpos.csv', 'eval_kiwipete.csv'):
    for r in rows(fn):
        if r.get('mode') != 'eval':
            continue
        ev.setdefault(eng(r), []).append(float(r['evals_per_s'] or 0))

s3 = {}
for fn in ('search_startpos.csv', 'search_kiwipete.csv', 'search_midgame.csv'):
    for r in rows(fn):
        if r.get('mode') != 'search':
            continue
        s3.setdefault(eng(r), []).append(float(r['nps_med'] or r['nps'] or 0))

pf, mob = {}, {}
for fn in ('perft_startpos.csv', 'perft_kiwipete.csv'):
    for r in rows(fn):
        if r.get('mode') != 'perft':
            continue
        e = eng(r)
        pf.setdefault(e, []).append(float(r['nps'] or 0))
        mob.setdefault(e, []).append(float(r['mobility_ms'] or 0))

df_fail = {}
for r in rows('suite_diff.csv'):
    e = eng(r)
    if r.get('ok', '1') != '1':
        df_fail[e] = df_fail.get(e, 0) + 1

engines = sorted(set(list(ss_nps) + list(sp_nps) + list(ev)))
for e in engines:
    M[e] = {
        'search_suite': gm(ss_nps.get(e, [])),
        'perft_suite':  gm(sp_nps.get(e, [])),
        'eval':         gm(ev.get(e, [])),
        'search3':      gm(s3.get(e, [])),
        'perft2':       gm(pf.get(e, [])),
        'mob_ms':       (sum(mob.get(e, [0])) / max(1, len(mob.get(e, [])))),
        'fails':        ss_fail.get(e, 0) + sp_fail.get(e, 0) + df_fail.get(e, 0),
        'cases':        ss_cases.get(e, 0),
    }

# ---- groups (EDIT HERE if engines are added) ----
# bitboards: state = U64 bitboards per piece type (U64 by[2][6]).
# non-bitboards: mailbox arrays / piece-centric lists.
GROUPS = {
    'Rotated Bitboards':           'bitboards',
    'Hyperbola RBIT':              'bitboards',
    'Rotated Indices':             'bitboards',
    'Occupancy of any Line':       'bitboards',
    'Ray Attacks':                 'bitboards',
    'Kogge-Stone Algorithm':       'bitboards',
    'Dumb7Fill':                   'bitboards',
    'Hyperbola Quintessence':      'bitboards',
    'Magic Bitboards':             'bitboards',
    'Kindergarten Bitboards':      'bitboards',
    'Quad-Bitboards (NEON)':       'bitboards',
    'Piece-Lists':                 'non-bitboards',
    'Piece-Sets':                  'non-bitboards',
    '8x8 Mailbox (square centric)': 'non-bitboards',
    '0x88 board (16x8)':           'non-bitboards',
    'Mailbox 10x12':               'non-bitboards',
    '16x16':                       'non-bitboards',
    'Vector Attacks 15x15':        'non-bitboards',
}

# ---- qualitative scores (EDIT HERE) ----
# portability: 5 = portable C partout; 1 = une seule architecture.
#   Hyperbola RBIT: avantage basé sur l'instruction ARM64 rbit -> 2.
#   Quad: NEON/aarch64 uniquement -> 1.
# simplicity: 5 = code simple à maintenir; 1 = très complexe.
#   Magic: génération/init des magics -> 3. Rotated Indices: maintenance
#   incrémentale des index sur make/unmake (source de bugs) -> 3.
#   Mailboxes 8x8/0x88/10x12: les plus simples -> 5.
QUAL = {
    'Rotated Bitboards':           {'portability': 5, 'simplicity': 4},
    'Hyperbola RBIT':              {'portability': 2, 'simplicity': 3},
    'Rotated Indices':             {'portability': 5, 'simplicity': 3},
    'Occupancy of any Line':       {'portability': 5, 'simplicity': 3},
    'Ray Attacks':                 {'portability': 5, 'simplicity': 4},
    'Kogge-Stone Algorithm':       {'portability': 5, 'simplicity': 3},
    'Dumb7Fill':                   {'portability': 5, 'simplicity': 4},
    'Hyperbola Quintessence':      {'portability': 5, 'simplicity': 3},
    'Magic Bitboards':             {'portability': 5, 'simplicity': 3},
    'Kindergarten Bitboards':      {'portability': 5, 'simplicity': 4},
    'Quad-Bitboards (NEON)':       {'portability': 1, 'simplicity': 2},
    'Piece-Lists':                 {'portability': 5, 'simplicity': 4},
    'Piece-Sets':                  {'portability': 5, 'simplicity': 4},
    '8x8 Mailbox (square centric)': {'portability': 5, 'simplicity': 5},
    '0x88 board (16x8)':           {'portability': 5, 'simplicity': 5},
    'Mailbox 10x12':               {'portability': 5, 'simplicity': 5},
    '16x16':                       {'portability': 5, 'simplicity': 4},
    'Vector Attacks 15x15':        {'portability': 5, 'simplicity': 4},
}

# ---- weights (EDIT HERE) ----
W = {
    'search_suite': 0.35,   # charge de travail réelle d'un moteur
    'perft_suite':  0.25,   # génération de coups brute
    'eval':         0.15,   # débit d'évaluation
    'portability':  0.15,   # réutilisable sur x86/ARM sans perte
    'simplicity':   0.10,   # maintenabilité pour construire dessus
}

def qual(e, k):
    return QUAL.get(e, {}).get(k, 3) / 5.0

def group(e):
    return GROUPS.get(e, 'other')

maxes = {k: max(M[e][k] for e in engines) or 1.0 for k in ('search_suite', 'perft_suite', 'eval')}
score = {}
for e in engines:
    s = {k: M[e][k] / maxes[k] for k in maxes}
    s['portability'] = qual(e, 'portability')
    s['simplicity'] = qual(e, 'simplicity')
    score[e] = s

raw = {e: math.exp(sum(math.log(max(score[e][k], 1e-9)) for k in maxes) / len(maxes)) for e in engines}
weighted = {e: sum(W[k] * score[e][k] for k in W) for e in engines}

def fmt(v):
    return f"{v:,.0f}".replace(',', ' ')

print()
print("== Raw metrics (tous moteurs) ==")
print(f"{'Engine':30s} {'Group':14s} {'SearchSuite':>12s} {'PerftSuite':>12s} {'Eval/s':>12s} {'Search3pos':>12s} {'Mob(ms)':>8s} {'Fails':>6s}")
for e in sorted(engines, key=lambda x: -M[x]['search_suite']):
    m = M[e]
    print(f"{e:30s} {group(e):14s} {fmt(m['search_suite']):>12s} {fmt(m['perft_suite']):>12s} {fmt(m['eval']):>12s} {fmt(m['search3']):>12s} {m['mob_ms']:8.2f} {m['fails']:6d}")

print()
print("== Classement par metrique (top 5) ==")
for k, label in (('search_suite', 'Search suite NPS'), ('perft_suite', 'Perft suite NPS'), ('eval', 'Eval/s')):
    order = sorted(engines, key=lambda x: -M[x][k])
    print(f"-- {label} --")
    for i, e in enumerate(order[:5], 1):
        print(f"  {i}. {e:30s} [{group(e)}] {fmt(M[e][k])}")

print()
print("== Classement global brut (moy. geometrique des 3 metriques normalisees, poids egaux) ==")
for i, e in enumerate(sorted(engines, key=lambda x: -raw[x]), 1):
    print(f"  {i:2d}. {e:30s} [{group(e):14s}] score={raw[e]:.4f}")

for g in ('bitboards', 'non-bitboards'):
    members = [e for e in engines if group(e) == g]
    if not members:
        continue
    print()
    print(f"== Groupe {g} ({len(members)} moteurs) ==")
    print(f"{'#':>3s} {'Engine':30s} {'SearchSuite':>12s} {'PerftSuite':>12s} {'Eval/s':>12s} {'Pondere':>8s}")
    for i, e in enumerate(sorted(members, key=lambda x: -weighted[x]), 1):
        m = M[e]
        print(f"{i:3d} {e:30s} {fmt(m['search_suite']):>12s} {fmt(m['perft_suite']):>12s} {fmt(m['eval']):>12s} {weighted[e]:8.4f}")
    gw = max(members, key=lambda x: weighted[x])
    gsearch = gm([M[e]['search_suite'] for e in members])
    gperft = gm([M[e]['perft_suite'] for e in members])
    print(f"--> Vainqueur groupe {g}: {gw} (pondere={weighted[gw]:.4f})")
    print(f"    Moyennes geometriques du groupe: search={fmt(gsearch)} perft={fmt(gperft)}")

print()
print("== Classement pondere global (poids: " + ", ".join(f"{k}={v}" for k, v in W.items()) + ") ==")
for i, e in enumerate(sorted(engines, key=lambda x: -weighted[x]), 1):
    s = score[e]
    detail = " ".join(f"{k}={s[k]:.2f}" for k in W)
    print(f"  {i:2d}. {e:30s} [{group(e):14s}] total={weighted[e]:.4f}  [{detail}]")

print()
best = max(engines, key=lambda x: weighted[x])
print(f"Recommandation (classement pondere global): {best}")
print("Details CSV dans: " + out)
PY

echo
echo "Outputs saved in: $OUT_DIR"
