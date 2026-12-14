# Sourced by the other scripts. Paths inside the image.
ART=${ART:-/artifact}
BIN=${BIN:-$ART/bin}
DATA=${DATA:-$ART/data}
SQL=${SQL:-$ART/sql}
QUERIES=${QUERIES:-$ART/queries}
WORK=${WORK:-/work}          # databases; mount a volume with >= 8 GB free
OUT=${OUT:-/out}             # results
ALL_ENGINES="duckdb umbraNaive umbraOurs"

die() { echo "error: $*" >&2; exit 1; }

# Database location per engine. The two engine builds each get their own
# database, loaded by themselves, so neither depends on the other's files.
db_of() {
  case "$1" in
    duckdb) echo "$WORK/duckdb/hn.duckdb" ;;
    umbraNaive|umbraOurs) echo "$WORK/$1/hn.db" ;;
    *) die "unknown engine $1" ;;
  esac
}

# The query list, in the order the paper presents it: main workloads, then
# the pattern-count sweeps.
query_list() {
  local set="${1:-all}"
  case "$set" in
    main)  ls "$QUERIES"/*.sql ;;
    micro) ls "$QUERIES"/microbench/*.sql ;;
    all)   ls "$QUERIES"/*.sql "$QUERIES"/microbench/*.sql ;;
    *)     for q in ${set//,/ }; do
             if [ -f "$QUERIES/$q.sql" ]; then echo "$QUERIES/$q.sql";
             elif [ -f "$QUERIES/microbench/$q.sql" ]; then echo "$QUERIES/microbench/$q.sql";
             else die "no query named $q"; fi
           done ;;
  esac
}

qname() { basename "$1" .sql; }

# engine_run ENGINE DB MODE SCRIPT... : run SQL files on ENGINE, read only.
# MODE is an output mode both shells know: jsonlines (results) or trash
# (timing, output discarded). For timing, both shells report per statement
# times on stdout: DuckDB via .timer, Umbra via its INFO line.
# THREADS (env) pins the degree of parallelism of every engine the same way.
engine_run() {
  local eng="$1" db="$2" mode="$3"; shift 3
  local pre; pre=$(mktemp)
  case "$eng" in
    duckdb)
      { echo ".mode $mode"
        [ -n "${THREADS:-}" ] && echo "SET threads=$THREADS;"
        [ "$mode" = trash ] && echo ".timer on"
        for f in "$@"; do echo ".read $f"; done; } > "$pre"
      "$BIN/duckdb" -readonly "$db" < "$pre" ;;
    umbra*)
      { printf '\\set mode %s\n' "$mode"
        [ -n "${THREADS:-}" ] && printf '\\set parallel %s\n' "$THREADS"
        for f in "$@"; do cat "$f"; echo; done; } > "$pre"
      "$BIN/$eng" -readonly "$db" "$pre" 2>&1 ;;
  esac
  local rc=$?; rm -f "$pre"; return $rc
}

engine_sql() {  # engine_sql ENGINE DB MODE "SQL"
  local f; f=$(mktemp --suffix .sql)
  echo "$4" > "$f"; engine_run "$1" "$2" "$3" "$f"; local rc=$?; rm -f "$f"; return $rc
}
