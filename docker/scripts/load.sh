#!/usr/bin/env bash
# load.sh ENGINE [--force]: create ENGINE's database from data/*.csv.
# Every engine runs the same sql/schema.sql and sql/load.sql.
set -euo pipefail
. "$(dirname "$0")/common.sh"
eng="$1"; force="${2:-}"
db=$(db_of "$eng"); dir=$(dirname "$db")
if [ -e "$db" ] && [ "$force" != "--force" ]; then
  echo "$eng: using existing database $db"; exit 0
fi
rm -rf "$dir"; mkdir -p "$dir"
cd "$DATA"   # load.sql uses bare file names
t0=$(date +%s.%N)
case "$eng" in
  duckdb) "$BIN/duckdb" "$db" -c ".read $SQL/schema.sql" -c ".read $SQL/load.sql" > "$dir/load.log" 2>&1 ;;
  umbra*) "$BIN/$eng" -createdb "$db" "$SQL/schema.sql" "$SQL/load.sql" > "$dir/load.log" 2>&1 ;;
esac || { cat "$dir/load.log"; rm -rf "$dir"; die "$eng: load failed"; }
t1=$(date +%s.%N)
counts=$(engine_sql "$eng" "$db" jsonlines \
  "select (select count(*) from hackernews) as hn, (select count(*) from blocklists) as bl, (select count(*) from topics) as tp;" \
  | grep '^{' | python3 -c 'import sys,json; d=json.loads(sys.stdin.read()); print(*(int(d[k]) for k in ("hn","bl","tp")))')
want="3886492 1000 1000"
if [ "$counts" != "$want" ]; then rm -rf "$dir"; die "$eng: row counts '$counts', expected '$want'"; fi
printf '%s: loaded in %.1f s, rows %s\n' "$eng" "$(python3 -c "print($t1-$t0)")" "$counts"
