#!/usr/bin/env python3
"""parse_times.py LOG QUERY ENGINE WARMUP REPEAT -> CSV rows on stdout.

Reads the per-run times an engine printed while running one query
WARMUP + REPEAT times, drops the warm-up runs and prints one row per timed
run: query,engine,run,total_s,exec_s,compile_s. DuckDB prints
"Run Time (s): real X" (total = X). Umbra prints "exec: X s, comp: Y s"
(total = X + Y). A run that never reported a time (crash, out of memory) is
written as NaN, so it shows up instead of disappearing.
"""
import re, sys

log, q, e = sys.argv[1], sys.argv[2], sys.argv[3]
warm, rep = int(sys.argv[4]), int(sys.argv[5])
runs = []
for line in open(log, errors="replace"):
    m = re.match(r"Run Time \(s\): real ([0-9.]+)", line)
    if m:
        t = float(m.group(1)); runs.append((t, t, 0.0)); continue
    m = re.match(r"INFO:\s+exec: ([0-9.]+) s, comp: ([0-9.]+) s", line)
    if m:
        x, c = float(m.group(1)), float(m.group(2)); runs.append((x + c, x, c))
timed = runs[warm:]
for i in range(rep):
    if i < len(timed):
        t, x, c = timed[i]
        print(f"{q},{e},{i + 1},{t:.6f},{x:.6f},{c:.6f}")
    else:
        print(f"{q},{e},{i + 1},NaN,NaN,NaN")
