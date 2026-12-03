#!/usr/bin/env python3
"""Compare per-pin timing from this engine against a reference STA dump.

Both inputs are TSV files with the columns written by `sta -dump_pins` and
scripts/tempus_ref.tcl: pin, arrival_{max,min}_{rise,fall},
slew_{max,min}_{rise,fall}, slack_max, slack_min. "NC" means not timed.
A difference within --tol (half of the reference's last printed digit) counts
as an exact match. Tempus prints arrivals and slews to 0.1 ps and slacks to
0.01 ps (the default tolerances); PrimeTime is dumped with 4 decimals and
ours with 3, so use --tol 0.0006 for it.

usage: compare.py ours.tsv ref_pins.tsv [ref_ports.tsv ...] [--tol T]
                  [--exclude pins.txt] [--worst N] [--csv out.csv]
"""
import argparse
import csv
import math
import sys


def load(paths):
    rows = {}
    cols = None
    for p in paths:
        with open(p) as f:
            r = csv.reader(f, delimiter="\t")
            head = next(r)
            if cols is None:
                cols = head[1:]
            elif head[1:] != cols:
                sys.exit(f"{p}: columns differ from the first file")
            for line in r:
                if not line:
                    continue
                rows[line[0]] = [parse(x) for x in line[1:]]
    return cols, rows


def parse(x):
    if x in ("NC", "", "no_value"):
        return None
    if x in ("inf", "INF"):
        return math.inf
    if x in ("-inf", "-INF"):
        return -math.inf
    return float(x)


def col_tol(col, tol):
    if tol is not None:
        return tol
    return 0.0051 if col.startswith("slack") else 0.051


def pct(sorted_vals, q):
    if not sorted_vals:
        return float("nan")
    k = min(len(sorted_vals) - 1, max(0, int(round(q * (len(sorted_vals) - 1)))))
    return sorted_vals[k]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ours")
    ap.add_argument("ref", nargs="+")
    ap.add_argument("--worst", type=int, default=5, help="list the N largest differences per column")
    ap.add_argument("--csv", help="write the per-column summary as CSV")
    ap.add_argument("--tol", type=float, help="exact-match tolerance for every column "
                    "(default 0.051 for arrivals/slews, 0.0051 for slacks)")
    ap.add_argument("--exclude", help="file with pin names to skip, one per line "
                    "(e.g. the clock network from sta -dump_clock_pins)")
    a = ap.parse_args()

    cols, ours = load([a.ours])
    rcols, ref = load(a.ref)
    if cols != rcols:
        sys.exit("column names differ between the two dumps")

    excluded = set()
    if a.exclude:
        with open(a.exclude) as f:
            excluded = {ln.strip() for ln in f if ln.strip()}
        print(f"excluding {len(excluded)} pins listed in {a.exclude}")
    common = sorted((set(ours) & set(ref)) - excluded)
    only_ref = sorted(set(ref) - set(ours) - excluded)
    only_ours = sorted(set(ours) - set(ref) - excluded)
    print(f"pins: {len(common)} in both, {len(only_ref)} only in reference, {len(only_ours)} only in ours")
    for name, lst in (("only in reference", only_ref), ("only in ours", only_ours)):
        if lst:
            print(f"  e.g. {name}: {', '.join(lst[:5])}")

    summary = []
    print(f"\n{'column':18} {'both timed':>10} {'timed one side':>14} {'exact':>8} {'mean |d|':>9} "
          f"{'p99 |d|':>9} {'max |d|':>10}")
    worst_lists = {}
    for ci, c in enumerate(cols):
        tol = col_tol(c, a.tol)
        diffs = []
        one_side = 0
        for pin in common:
            x, y = ours[pin][ci], ref[pin][ci]
            if c.startswith("slack"):  # unconstrained: NC here, inf in PrimeTime
                x = None if x == math.inf else x
                y = None if y == math.inf else y
            if x is None and y is None:
                continue
            if x is None or y is None:
                one_side += 1
                continue
            if math.isinf(x) or math.isinf(y):
                if x != y:
                    one_side += 1
                continue
            diffs.append((abs(x - y), pin, x, y))
        d = sorted(v[0] for v in diffs)
        exact = sum(1 for v in d if v <= tol)
        mean = sum(d) / len(d) if d else float("nan")
        row = dict(column=c, both=len(d), one_side=one_side, exact_pct=100.0 * exact / len(d) if d else float("nan"),
                   mean=mean, p99=pct(d, 0.99), max=d[-1] if d else float("nan"))
        summary.append(row)
        print(f"{c:18} {len(d):10d} {one_side:14d} {row['exact_pct']:7.2f}% {mean:9.4f} {row['p99']:9.4f} "
              f"{row['max']:10.3f}")
        worst_lists[c] = sorted(diffs, reverse=True)[: a.worst]

    if a.worst:
        print()
        for c in cols:
            if worst_lists[c] and worst_lists[c][0][0] > col_tol(c, a.tol):
                print(f"largest differences in {c}:")
                for dd, pin, x, y in worst_lists[c]:
                    print(f"  {pin:70} ours {x:12.3f}  ref {y:12.3f}  diff {x - y:+.3f}")

    if a.csv:
        with open(a.csv, "w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=list(summary[0].keys()))
            w.writeheader()
            w.writerows(summary)


if __name__ == "__main__":
    main()
