# Hyperscan wildcard-join baseline

This directory contains a Hyperscan implementation of the three wildcard-join
queries in `../queries/join{1,2,3}.sql`, together with the regex tables it reads
and the Umbra plans it follows.

## Contents

| Path | Purpose |
| - | - |
| `hyperscan_wildcard_join.cc` | C++ baseline implementing the three joins with Hyperscan |
| `topics_hyperscan.csv` | Topics table with the original SQL `LIKE` pattern and its Hyperscan regex |
| `blocklists_hyperscan.csv` | BlockLists table with the original SQL `LIKE` pattern and its Hyperscan regex |
| `make_hyperscan_tables.py` | Regenerates the two regex tables from the dataset or a DuckDB database |
| `umbra_query1_plan.json` | Umbra physical plan for `join1.sql` |
| `umbra_query2_plan.json` | Umbra physical plan for `join2.sql` |
| `umbra_query3_plan.json` | Umbra physical plan for `join3.sql` |

The plan JSON files were taken from `plots/join/umbra.raw/umbra.wildcardjoin.csv`
(Umbra `v0.2-2919-gf2f856381`).

## Regex tables

`topics_hyperscan.csv` keeps `topic_id`, the original `pattern` (needed for query
output), and a `regex` column. `blocklists_hyperscan.csv` keeps `block_id`,
`host_pattern`, `category`, and `regex`.

```bash
python3 reproducibility/reproducibility/hyperscan/make_hyperscan_tables.py \
  --dataset reproducibility/reproducibility/dataset
# or from an existing DuckDB database:
python3 reproducibility/reproducibility/hyperscan/make_hyperscan_tables.py \
  --duckdb ~/Workplace/duckdb/database.db
```

SQL `LIKE` semantics are converted as follows:

- the whole string is anchored: `\A...\z`
- `%` becomes `.*`, `_` becomes `.`
- backslash escapes the next character, which is emitted literally
- regex metacharacters `\ . ^ $ | ? * + ( ) [ ] { }` in literals are escaped
- patterns are compiled with `HS_FLAG_DOTALL | HS_FLAG_UTF8 | HS_FLAG_SINGLEMATCH`

The tables are loaded before query timing. Pattern matching itself is performed
with one `hs_compile_multi` database built during the Umbra wildcard-join build
pipeline on every query execution, matching Umbra's per-execution automaton
build.

## Build and run

```bash
g++ -O3 -march=native -std=c++20 \
  -Ireproducibility/third_party/csv-parser \
  reproducibility/reproducibility/hyperscan/hyperscan_wildcard_join.cc \
  -lhs -lpthread -o reproducibility/reproducibility/hyperscan/hyperscan_wildcard_join

reproducibility/reproducibility/hyperscan/hyperscan_wildcard_join \
  --data ~/path/to/hackernews.csv \
  --threads 32 --warmup 2 --runs 5 --query all
```

Options:

```text
--data FILE        hackernews.csv path
--topics FILE      topics_hyperscan.csv path
--blocklists FILE  blocklists_hyperscan.csv path
--threads N        worker threads (default: hardware concurrency)
--warmup N         untimed warmup runs per query (default: 2)
--runs N           timed runs per query (default: 5)
--query NAME       all, 1, 2 or 3 (default: all)
--emit DIR         write result CSVs into DIR after timing
```

Every timed execution runs all pipelines, the Hyperscan pattern-database build,
tuple materialization at every pipeline breaker, and the final CSV output
pipeline (serialized to `/dev/null`, corresponding to Umbra's `\o -`). Data
loading happens before timing for all engines. Result rows and columns match
DuckDB: query 1 matches row-for-row including `avg_score`, and queries 2 and 3
match as row multisets with identical column headers and null handling; ORDER BY
tie order is unspecified in SQL.

## Umbra query plans and C++ mapping

The implementation follows the operator order and pipeline breakers shown by
the Umbra plans and by the C code Umbra generates with
`COMPILATIONMODE=C` (pipeline function names are noted below). Each pipeline
runs on all configured worker threads, then materializes its output tuples
before the next dependent pipeline starts.

### Query 1 (`join1.sql`)

Umbra plan (`umbra_query1_plan.json`):

```text
sort (order: total_score DESC, total_comments DESC)
  select (HAVING count(DISTINCT h.id) >= 10)
    groupby (keys: topic_id, pattern;
             aggs: count(DISTINCT id), count(DISTINCT id), sum(score),
                   sum(descendants), avg(score))
      wildcardjoin inner (condition: like(h.title, t.pattern, '\'))
        tablescan topics
        tablescan hackernews (score >= 21, deleted = 0, type IN (1, 5))
```

Pipelines and materialization:

1. `tablescan__topics__wildcardjoinbuild`: scan the in-memory topics table with
   `N` threads, materialize copied `(topic_id, pattern, regex)` tuples, and
   compile the Hyperscan multi-pattern database.
2. `tablescan__hackernews__wildcardjoin__hashgroupbybuild`: scan hackernews with
   the filters, probe titles against the topics database, update per-worker
   preaggregation fragments (two separate distinct `h.id` sets for select and
   HAVING, plus `sum(score)`, `sum(descendants)`, and `avg` state), then merge
   fragments and finish distinct aggregates into materialized group tuples.
3. `hashgroupbyscan__select__sortbuild`: read materialized groups, apply HAVING,
   project `(topic_id, pattern, story_count, total_score, total_comments,
   avg_score)` into per-worker sort buffers, sort locally and merge globally
   into a materialized sorted result.
4. `sort__`: read sorted tuples with `N` threads and serialize header and rows
   through the CSV output pipeline to `/dev/null`.

### Query 2 (`join2.sql`)

Umbra plan (`umbra_query2_plan.json`):

```text
sort (order: score DESC)
  wildcardjoin inner (condition: like(h.title, t.pattern, '\'))
    tablescan topics
    wildcardjoin rightanti (condition: like(h.text, b.host_pattern, '\'))
      groupby (key: host_pattern; values: host_pattern)
        tablescan blocklists
      tablescan hackernews (deleted = 0, type IN (1, 5))
```

Pipelines and materialization:

1. `tablescan__topics__wildcardjoinbuild`: scan topics, materialize pattern
   tuples, compile the topics Hyperscan database.
2. `tablescan__blocklists__hashgroupbybuild`: scan blocklists, group by
   `host_pattern` in per-worker hash fragments, merge fragments and materialize
   the distinct blocklist pattern rows (with the corresponding regex).
3. `hashgroupbyscan__wildcardjoinbuild`: scan the materialized distinct
   blocklist rows, materialize the anti-join pattern tuples, and compile the
   blocklist Hyperscan database.
4. `tablescan__hackernews__wildcardjoin__wildcardjoin__sortbuild`: scan filtered
   hackernews with `N` threads; probe text against the blocklist database and
   drop matching rows (right anti-join), probe non-null titles against the
   topics database, and for each matched topic materialize the projected output
   tuple `(topic_id, story_id, author, title, url, text, score)` with copied
   strings and null flags. Tuples enter per-worker sort buffers and are merged
   into a materialized result sorted by `score DESC`.
5. `sort__`: serialize sorted tuples through the CSV output pipeline to
   `/dev/null`.

### Query 3 (`join3.sql`)

Umbra plan (`umbra_query3_plan.json`):

```text
sort (order: on_topic_comments DESC)
  select (HAVING count(DISTINCT c.id) >= 5)
    groupby (keys: topic_id, pattern;
             aggs: count(DISTINCT c.id), count(DISTINCT c.parent),
                   count(DISTINCT c.id), count(DISTINCT c.by))
      wildcardjoin inner
        (condition: like(s.title, t.pattern, '\') AND
                    like(c.text, t.pattern, '\'))
        tablescan topics
        hashjoin inner (condition: c.parent = s.id)
          tablescan hackernews s (deleted = 0, type IN (1, 5))
          tablescan hackernews c (deleted = 0, type = 2,
                                  parent IS NOT NULL, joinfilter)
```

Pipelines and materialization:

1. `tablescan__topics__wildcardjoinbuild`: scan topics, materialize pattern
   tuples, compile the topics Hyperscan database.
2. `tablescan__hackernews__hashjoinbuild`: scan filtered stories, materialize
   copied `(s.id, s.title)` build tuples into partitioned hash tables (64
   partitions, built in parallel).
3. `tablescan__hackernews__hashjoin__wildcardjoin__hashgroupbybuild`: scan
   filtered comments; probe the story hash table on `c.parent = s.id`; for each
   joined pair evaluate both `LIKE` conditions with the topics Hyperscan
   database and intersect matching topic IDs; update per-worker group-by
   fragments keyed by `(topic_id, pattern)` with four distinct sets
   (`c.id` for HAVING, `c.parent` for distinct story count, `c.id` for comment
   count, `c.by` ignoring null for commenters). Merge fragments and finish
   distinct into materialized group tuples.
4. `hashgroupbyscan__select__sortbuild`: apply HAVING, project
   `(topic_id, pattern, stories_mentioning_topic, on_topic_comments,
   unique_commenters)`, sort locally and merge into materialized result ordered
   by `on_topic_comments DESC`.
5. `sort__`: serialize sorted tuples through the CSV output pipeline to
   `/dev/null`.
