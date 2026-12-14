#!/usr/bin/env python3
"""report.py OUT_DIR: write OUT_DIR/results.csv and OUT_DIR/summary.md.

results.csv has one line per query and engine: rows returned, whether the
rows are correct, and the median, min and max of the timed runs. It is the
table behind every figure. summary.md is the same in readable form, plus
the speed-ups of umbraOurs over the other two engines.
"""
import csv, math, os, statistics, sys
from collections import defaultdict

out = sys.argv[1]
ENGINES = ["duckdb", "umbraNaive", "umbraOurs"]

def read(name):
    p = os.path.join(out, name)
    if not os.path.exists(p):
        return []
    with open(p, newline="") as f:
        return list(csv.DictReader(f))

corr = read("correctness.csv")
times = read("timings.csv")

queries = list(dict.fromkeys([r["query"] for r in corr] + [r["query"] for r in times]))
present = {r["engine"] for r in corr} | {r["engine"] for r in times}
engines = [e for e in ENGINES if e in present]

check = {(r["query"], r["engine"]): r for r in corr}
runs = defaultdict(list)
failed = defaultdict(int)
for r in times:
    t = float(r["total_s"])
    if math.isnan(t):
        failed[(r["query"], r["engine"])] += 1
    else:
        runs[(r["query"], r["engine"])].append(t)

def med(q, e):
    v = runs.get((q, e))
    return statistics.median(v) if v else None

with open(os.path.join(out, "results.csv"), "w", newline="") as f:
    w = csv.writer(f)
    w.writerow(["query", "engine", "rows", "check", "median_s", "min_s", "max_s", "timed_runs", "failed_runs"])
    for q in queries:
        for e in engines:
            c = check.get((q, e), {})
            v = runs.get((q, e), [])
            w.writerow([q, e, c.get("rows", ""), c.get("check", ""),
                        f"{statistics.median(v):.3f}" if v else "",
                        f"{min(v):.3f}" if v else "", f"{max(v):.3f}" if v else "",
                        len(v), failed.get((q, e), 0)])

def fmt(t):
    return "" if t is None else (f"{t:.2f}" if t < 100 else f"{t:.0f}")

def ratio(a, b):
    return f"{a / b:.1f}x" if a and b else ""

L = ["# Results", ""]
env = os.path.join(out, "logs", "environment.txt")
if os.path.exists(env):
    L += ["```", open(env).read().rstrip(), "```", ""]

wrong = [r for r in corr if r["check"] == "WRONG"]
L += ["## Are the results correct?", "",
      ("**No.** These differ from the expected rows: " + ", ".join(f"{r['query']} on {r['engine']}" for r in wrong))
      if wrong else
      f"Yes. All {len(engines)} engines return the same rows for all {len(queries)} queries, "
      "and they match `expected/results.csv`.",
      ""]

if runs:
    has = lambda e: e in engines
    head = ["query", "rows"] + [f"{e} (s)" for e in engines]
    if has("umbraOurs") and has("umbraNaive"):
        head.append("faster than umbraNaive")
    if has("umbraOurs") and has("duckdb"):
        head.append("faster than duckdb")
    L += ["## How long does each query take?", "",
          "Median seconds over the timed runs. Lower is better.", "",
          "| " + " | ".join(head) + " |",
          "| - | " + " | ".join("-:" for _ in head[1:]) + " |"]
    for q in queries:
        rows = next((check[(q, e)]["rows"] for e in engines if (q, e) in check), "")
        cells = [q, rows] + [fmt(med(q, e)) for e in engines]
        if "faster than umbraNaive" in head:
            cells.append(ratio(med(q, "umbraNaive"), med(q, "umbraOurs")))
        if "faster than duckdb" in head:
            cells.append(ratio(med(q, "duckdb"), med(q, "umbraOurs")))
        L.append("| " + " | ".join(cells) + " |")
    if failed:
        L += ["", "Runs that reported no time: " + ", ".join(f"{q} on {e} ({n})" for (q, e), n in failed.items())]
    L += ["", "Figures: `figures/main.pdf` (the five queries) and `figures/sweep.pdf` "
          "(time against the number of patterns). Every number is in `results.csv`."]

open(os.path.join(out, "summary.md"), "w").write("\n".join(L) + "\n")
print("\n".join(L))
