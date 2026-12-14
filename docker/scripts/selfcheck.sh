#!/usr/bin/env bash
# selfcheck.sh: every engine starts and answers a query (no database needed).
set -euo pipefail
. "$(dirname "$0")/common.sh"
"$BIN/duckdb" -csv -noheader -c "select 40 + 2;" | grep -qx 42 || die "duckdb failed"
for e in umbraNaive umbraOurs; do
  # No database file: the shell then runs on a temporary one, reading stdin.
  echo "select 40 + 2 as answer;" | "$BIN/$e" 2>&1 | grep -qx 42 \
    || { echo "select 40 + 2 as answer;" | "$BIN/$e" 2>&1 | head; die "$e failed"; }
done
echo "selfcheck: duckdb, umbraNaive, umbraOurs all start and answer"
