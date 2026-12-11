#!/usr/bin/env python3
"""canon.py ENGINE_OUTPUT CANON_FILE [CSV_FILE] -> prints "rows<TAB>sha256".

Reads an engine's jsonlines output (other lines, such as Umbra's INFO line,
are ignored), puts every row in a canonical form and writes it sorted to
CANON_FILE. The digest is over that file, so two engines agree exactly when
their canonical files are byte-identical. If CSV_FILE is given, the rows are
also written there as a normal CSV with a header, values as the engine
printed them, in the engine's order: that is the file to look at.

Canonical form, the whole contract:
  * columns by position, names ignored (engines name unaliased columns
    differently);
  * NULL -> "NULL";
  * anything that parses as a number (engines differ on whether a decimal is
    a JSON number or a string) -> Decimal rounded half-even to 6 places,
    trailing zeros stripped, "-0" -> "0";
  * everything else: the string as is;
  * fields joined by TAB after escaping \\, TAB and newline; rows sorted.
Sorting makes the comparison a multiset comparison: queries that ORDER BY a
column with ties are allowed to return the tied rows in any order.
"""
import csv, decimal, hashlib, json, re, sys

NUM = re.compile(r"^[+-]?(\d+(\.\d*)?|\.\d+)([eE][+-]?\d+)?$")
Q = decimal.Decimal("0.000001")

def norm(v):
    if v is None:
        return "NULL"
    if isinstance(v, bool):
        return "true" if v else "false"
    s = v if isinstance(v, str) else json.dumps(v)
    if NUM.match(s.strip()):
        d = decimal.Decimal(s.strip()).quantize(Q, rounding=decimal.ROUND_HALF_EVEN)
        t = format(d.normalize(), "f")
        return "0" if t in ("-0", "0") else t
    return s.replace("\\", "\\\\").replace("\t", "\\t").replace("\n", "\\n").replace("\r", "\\r")

def main():
    src, dst = sys.argv[1], sys.argv[2]
    out_csv = sys.argv[3] if len(sys.argv) > 3 else None
    rows, raw, header = [], [], None
    with open(src, encoding="utf-8", errors="surrogateescape") as f:
        for line in f:
            if not line.startswith("{"):
                continue
            pairs = json.loads(line, object_pairs_hook=list)
            header = header or [k for k, _ in pairs]
            raw.append(["" if v is None else v for _, v in pairs])
            rows.append("\t".join(norm(v) for _, v in pairs))
    rows.sort()
    data = "".join(r + "\n" for r in rows).encode("utf-8", errors="surrogateescape")
    open(dst, "wb").write(data)
    if out_csv:
        with open(out_csv, "w", newline="", encoding="utf-8", errors="surrogateescape") as f:
            w = csv.writer(f)
            if header:
                w.writerow(header)
            w.writerows(raw)
    print(f"{len(rows)}\t{hashlib.sha256(data).hexdigest()}")

if __name__ == "__main__":
    main()
