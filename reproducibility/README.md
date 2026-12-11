# The HackerNews benchmark

Wildcard filters and wildcard joins over the HackerNews corpus. `../reproduce.sh` runs all of it. This page is for running parts by hand and for reading the queries.

## Data

Three CSV files, 1.5 GB in total:

| file | rows | what it is |
| - | -: | - |
| `hackernews.csv` | 3,886,492 | HackerNews items: stories and comments with title, text, url, score |
| `blocklists.csv` | 1,000 | `LIKE` patterns for spam and unwanted hosts |
| `topics.csv` | 1,000 | `LIKE` patterns for technical topics |

`./fetch_dataset.sh` downloads them into `dataset/` and checks each one against the SHA256 in the script and in `dataset.sha256`. `--verify` only checks, and `--force` downloads again. Set `DATASET_BASE_URL` to use a mirror. Because of the checksums, it doesn't matter where the files come from. The container image already contains them.

## Load by hand

`load.sql` uses bare file names, so run it from inside `dataset/`:

```
cd dataset
../../bin/duckdb hn.duckdb -c ".read ../schema.sql" -c ".read ../load.sql"
../../bin/umbraOurs -createdb hn.db ../schema.sql ../load.sql     # inside the image
```

## Queries

Each file starts with a comment saying what it asks and why.

| query | kind | what it asks |
| - | - | - |
| `filter1` | filter | engagement with stories about each GPT model generation |
| `filter2` | filter | which open-weights model variants people discuss |
| `join1` | join | which topics get the most attention among well-scored stories |
| `join2` | join | stories matching the spam blocklist patterns |
| `join3` | join | whether top-level comments stay on the story's topic |

`queries/microbench/` has `filter2` and `join2` with 1, 2, 4, 8, 16, 32 and 64 patterns, which is the sweep in `figures/sweep.pdf`.

## Expected results

`expected/results.csv` has, for each query, the number of rows and a SHA256 of the rows in canonical form. All three engines produced these on the reference machine. The canonical form is defined at the top of `../docker/scripts/canon.py`: columns by position, numbers to 6 decimals, rows sorted. This makes the check independent of the engine.

| query | rows |
| - | -: |
| filter1 | 4 |
| filter2 | 3 |
| join1 | 127 |
| join2 | 140,630 |
| join3 | 258 |

## The standalone implementation's golden file

`expected/baseline_workloads.tsv` holds the answers for the synthetic workloads in `../benchmark/workload.h`. They were computed once by the simple recursive matcher and checked in. `test/test_golden.cc` recomputes them with the automaton on every test run. The file has two digests per workload. `corpus_digest` covers the generated input and `result_digest` the matching pairs, so when the test fails it tells you whether the input changed or the answers did. The digest is defined in `test/test_golden.cc`.

Loading the data with the Hugging Face `datasets` library instead is covered in `hf/README.md` and `hf_load.py`.
