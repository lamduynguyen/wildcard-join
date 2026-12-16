#!/usr/bin/env python3
"""Build Hyperscan-ready Topics and BlockLists tables from SQL LIKE patterns.

SQL LIKE patterns use % and _ with backslash as the escape character. Hyperscan
takes anchored regular expressions, so this writes separate
topics_hyperscan.csv and blocklists_hyperscan.csv tables retaining the original
columns alongside a regex column.
"""

import argparse
import csv
import os

REGEX_META = set(r"\.^$|?*+()[]{}")


def _escape_literal(ch: str) -> str:
    return "\\" + ch if ch in REGEX_META else ch


def like_to_hyperscan_regex(pattern: str, escape_char: str = "\\") -> str:
    out = ["\\A"]
    i = 0
    while i < len(pattern):
        ch = pattern[i]
        if escape_char and ch == escape_char:
            if i + 1 >= len(pattern):
                raise ValueError(f"trailing escape character in LIKE pattern {pattern!r}")
            i += 1
            out.append(_escape_literal(pattern[i]))
        elif ch == "%":
            out.append(".*")
        elif ch == "_":
            out.append(".")
        else:
            out.append(_escape_literal(ch))
        i += 1
    out.append("\\z")
    return "".join(out)


def read_from_csv(dataset_dir: str):
    topics_path = os.path.join(dataset_dir, "topics.csv")
    blocklists_path = os.path.join(dataset_dir, "blocklists.csv")
    with open(topics_path, newline="", encoding="utf-8") as f:
        topics = [(row["topic_id"], row["pattern"]) for row in csv.DictReader(f)]
    with open(blocklists_path, newline="", encoding="utf-8") as f:
        blocklists = [
            (row["block_id"], row["host_pattern"], row["category"])
            for row in csv.DictReader(f)
        ]
    return topics, blocklists


def read_from_duckdb(db_path: str):
    import duckdb

    con = duckdb.connect(db_path, read_only=True)
    try:
        topics = con.execute(
            "SELECT topic_id, pattern FROM topics ORDER BY topic_id"
        ).fetchall()
        blocklists = con.execute(
            "SELECT block_id, host_pattern, category FROM blocklists ORDER BY block_id"
        ).fetchall()
    finally:
        con.close()
    return topics, blocklists


def write_tables(out_dir: str, topics, blocklists) -> None:
    os.makedirs(out_dir, exist_ok=True)
    topics_path = os.path.join(out_dir, "topics_hyperscan.csv")
    blocklists_path = os.path.join(out_dir, "blocklists_hyperscan.csv")

    with open(topics_path, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["topic_id", "pattern", "regex"])
        for topic_id, pattern in topics:
            w.writerow([topic_id, pattern, like_to_hyperscan_regex(pattern)])

    with open(blocklists_path, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["block_id", "host_pattern", "category", "regex"])
        for block_id, host_pattern, category in blocklists:
            w.writerow(
                [block_id, host_pattern, category, like_to_hyperscan_regex(host_pattern)]
            )

    print(f"Wrote {len(topics)} topics to {topics_path}")
    print(f"Wrote {len(blocklists)} blocklists to {blocklists_path}")


def main() -> None:
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser(description=__doc__)
    src = ap.add_mutually_exclusive_group()
    src.add_argument(
        "--dataset",
        default=os.path.join(os.path.dirname(here), "dataset"),
        help="directory containing topics.csv and blocklists.csv",
    )
    src.add_argument(
        "--duckdb",
        help="read topics and blocklists tables from this DuckDB database instead",
    )
    ap.add_argument(
        "--out",
        default=here,
        help="output directory for topics_hyperscan.csv and blocklists_hyperscan.csv",
    )
    args = ap.parse_args()

    if args.duckdb:
        topics, blocklists = read_from_duckdb(args.duckdb)
    else:
        topics, blocklists = read_from_csv(args.dataset)

    write_tables(args.out, topics, blocklists)


if __name__ == "__main__":
    main()
