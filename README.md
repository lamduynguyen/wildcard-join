# Wildcard joins and filters: artifact

Code, data and binaries for the paper "Teach Your Database to LIKE Strings via Efficient Wildcard Joins and Filters". One command reruns the whole evaluation and checks the answers.

## Run it

You need an x86-64 Linux machine with Docker, 16 GB of memory and 15 GB of free disk.

### With the pre-built image

If you have the file `wildcard-join-artifact.tar.zst`, this is all you need. The image already contains the code, the binaries and the dataset, so nothing is downloaded.

```
zstd -dc wildcard-join-artifact.tar.zst | docker load
mkdir -p out work
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp \
  -v "$PWD/work:/work" -v "$PWD/out:/out" \
  wildcard-join-artifact run_all.sh --quick
```

`--quick` runs the five queries once each, which takes about 30 minutes. Leave it out to run everything as in the paper, which takes about RUNTIME_FULL. `run_all.sh --help` lists the other options.

### From this repository

```
./reproduce.sh --quick     # the five queries, once each
./reproduce.sh             # everything, as in the paper
```

This does the same as above. It uses `wildcard-join-artifact.tar.zst` if that file is next to this README, and otherwise builds the image first, which takes about 15 minutes and downloads the 1.5 GB dataset.

Either way, the run prints a summary at the end and puts everything in `out/`. A second run reuses the loaded databases in `work/`.

## Read the results

| file | what it is |
| - | - |
| `out/summary.md` | start here: are the answers right, how long each query took, the speed-ups |
| `out/results.csv` | one line per query and engine: rows, correctness check, median/min/max seconds |
| `out/figures/main.pdf` | the five queries, time per engine |
| `out/figures/sweep.pdf` | time against the number of patterns |
| `out/query-results/<engine>/<query>.csv` | the rows each query returned |
| `out/timings.csv` | every single timed run |
| `out/logs/` | machine description, progress log, raw engine output |

To look at a CSV in the terminal:

```
column -s, -t < out/results.csv
```

The figures are vector PDFs, ready for a paper, with PNG copies next to them. To redraw them, for example after changing colours or sizes in `docker/scripts/plot.py`, run `python3 docker/scripts/plot.py out/`. That needs only matplotlib, so it works outside the container too.

## What the run does

1. Loads the dataset (3.9 million HackerNews items, plus 1,000 block patterns and 1,000 topic patterns) into each engine using the same SQL.
2. Runs every query on every engine and checks that all three return exactly the same rows, and that those match `reproducibility/expected/results.csv`. Numbers are compared to 6 decimals and row order is ignored. If anything differs, the run fails.
3. Times every query the same way on every engine. Each engine runs the query once to warm up and then three more times, without printing the rows. We take the time the engine reports and use the median.
4. Writes the summary and the figures.

Options such as `--engines`, `--queries`, `--threads` and `--repeat` are listed by `./reproduce.sh --help`.

## The three engines

* `duckdb`: stock DuckDB 1.4.4, for reference.
* `umbraNaive`: the Umbra database system, evaluating `LIKE` the usual way.
* `umbraOurs`: the same Umbra build with the techniques from the paper.

Umbra is closed source, so the two Umbra engines come as binaries in `bin/`. The techniques themselves are open: `src/` is a standalone implementation, built and tested as part of the image. `docs/umbra-binaries.md` explains what the binaries need. In short, Ubuntu 26.04, which the image is based on.

## What is where

| path | content |
| - | - |
| `reproduce.sh` | the one command |
| `docker/` | `Dockerfile` and the scripts the run uses |
| `reproducibility/` | dataset download, schema, load script, the queries, expected results |
| `bin/` | the three engine binaries and their checksums |
| `src/`, `test/` | the standalone implementation of the techniques and its tests |
| `benchmark/` | microbenchmarks for the standalone implementation |

## Build the standalone implementation without Docker

```
cmake --preset release
cmake --build --preset release -j"$(nproc)"
ctest --preset release
```

This needs a C++23 compiler and CMake 3.25. Its dependencies are downloaded at configure time and checked against fixed checksums.

## License

MIT, see `LICENSE`. Third-party components are listed in `THIRD_PARTY_LICENSES.md`.
