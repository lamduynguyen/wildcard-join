#!/usr/bin/env bash
# run_all.sh: from the data in the image to every number and figure.
#
# Options:
#   --quick           the five main queries, one run each (about 20 minutes)
#   --engines a,b     subset of: duckdb umbraNaive umbraOurs    (default: all)
#   --queries SET     main | micro | all | comma list of names  (default: all)
#   --warmup N        untimed runs before timing                 (default: 1)
#   --repeat N        timed runs, the median is reported         (default: 3)
#   --threads N       threads for every engine                   (default: all cores)
#   --skip-timing     check results only
#   --reload          reload the databases even if /work has them
#
# Steps: load the data into each engine, run every query on every engine and
# check that all engines return the same rows as expected/results.csv, time
# every query with the same protocol on every engine, then write the summary
# and figures to /out. Exits non-zero if any result is wrong.
set -euo pipefail
. "$(dirname "$0")/common.sh"

engines="$ALL_ENGINES"; qset=all; warmup=1; repeat=3; timing=1; reload=""
while [ $# -gt 0 ]; do
  case "$1" in
    --quick) qset=main; warmup=0; repeat=1 ;;
    --engines) engines="${2//,/ }"; shift ;;
    --queries) qset="$2"; shift ;;
    --warmup) warmup="$2"; shift ;;
    --repeat) repeat="$2"; shift ;;
    --threads) export THREADS="$2"; shift ;;
    --skip-timing) timing=0 ;;
    --reload) reload=--force ;;
    -h|--help) sed -n '2,18p' "$0"; exit 0 ;;
    *) die "unknown option $1 (try --help)" ;;
  esac
  shift
done

queries=$(query_list "$qset")
mkdir -p "$WORK" "$OUT/logs" "$OUT/query-results"
LOGS="$OUT/logs"
: > "$LOGS/run.log"
log() { echo "[$(date +%H:%M:%S)] $*" | tee -a "$LOGS/run.log"; }

# Machine and inputs, so numbers can be read in context.
{
  echo "date:     $(date -u +%FT%TZ)"
  echo "cpu:      $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | xargs)"
  echo "cores:    $(nproc)"
  echo "memory:   $(free -g | awk '/Mem:/ {print $2 " GB"}')"
  echo "kernel:   $(uname -r)"
  echo "threads:  ${THREADS:-all}"
  echo "warmup:   $warmup"
  echo "repeat:   $repeat"
  echo "duckdb:   $("$BIN/duckdb" -version)"
  echo "binaries:"; sed 's/^/  /' "$BIN/SHA256SUMS"
  echo "dataset:";  sed 's/^/  /' "$DATA/SHA256SUMS"
} > "$LOGS/environment.txt"
log "$(nproc) cores, $(free -g | awk '/Mem:/ {print $2}') GB memory, engines: $engines"

# 1. Load. ---------------------------------------------------------------------
for e in $engines; do log "$(load.sh "$e" $reload 2>&1 | tail -1)"; done

# 2. Results. Same rows from every engine, and the rows we expect. -------------
echo "query,engine,rows,sha256,check" > "$OUT/correctness.csv"
bad=0
for q in $queries; do
  n=$(qname "$q"); first=""
  want=$(awk -F, -v q="$n" '$1==q {print $2"\t"$3}' "$ART/expected/results.csv" 2>/dev/null || true)
  for e in $engines; do
    mkdir -p "$OUT/query-results/$e" "$LOGS/$e"
    engine_run "$e" "$(db_of "$e")" jsonlines "$q" > "$LOGS/$e/$n.out" 2>&1 || true
    got=$(canon.py "$LOGS/$e/$n.out" "$LOGS/$e/$n.canon" "$OUT/query-results/$e/$n.csv")
    rows=$(cut -f1 <<<"$got"); sha=$(cut -f2 <<<"$got")
    [ -z "$first" ] && first="$got"
    if [ -n "$want" ] && [ "$got" = "$want" ]; then check=ok
    elif [ -z "$want" ] && [ "$got" = "$first" ]; then check=ok-no-reference
    else check=WRONG; bad=1; fi
    echo "$n,$e,$rows,$sha,$check" >> "$OUT/correctness.csv"
    log "result  $n $e: $rows rows, $check"
  done
done

# 3. Timing. One process per engine and query, warm-up runs then timed runs,
# output discarded inside the engine, time as the engine reports it. ----------
echo "query,engine,run,total_s,exec_s,compile_s" > "$OUT/timings.csv"
if [ $timing = 1 ]; then
  for q in $queries; do
    n=$(qname "$q")
    files=(); for ((i = 0; i < warmup + repeat; i++)); do files+=("$q"); done
    for e in $engines; do
      engine_run "$e" "$(db_of "$e")" trash "${files[@]}" > "$LOGS/$e/$n.timing.log" 2>&1 || true
      parse_times.py "$LOGS/$e/$n.timing.log" "$n" "$e" "$warmup" "$repeat" >> "$OUT/timings.csv"
      log "timing  $n $e: $(awk -F, -v q="$n" -v e="$e" '$1==q && $2==e {printf "%s ", $4}' "$OUT/timings.csv")s"
    done
  done
fi

# 4. Summary and figures. -----------------------------------------------------
report.py "$OUT"
plot.py "$OUT" 2>&1 | tee -a "$LOGS/run.log" || log "plotting failed, the CSV files are complete"
log "done: $OUT/summary.md"
[ $bad = 0 ] || { log "SOME RESULTS ARE WRONG, see $OUT/correctness.csv"; exit 1; }
log "all results correct"
