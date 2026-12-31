#!/usr/bin/env python3
"""Print an ablation: ratios of geometric means over a reference pipeline.

  ablation-table.py QUALITY.json REFERENCE PREFIX

run: executed instructions; opt: instructions of the passes; both over all
programs. worst: the program whose executed instructions change most.
"""
import json
import math
import sys


def gm(xs):
    return math.exp(sum(map(math.log, xs)) / len(xs))


def main():
    data, ref, prefix = json.load(open(sys.argv[1])), sys.argv[2], sys.argv[3]
    base = data[ref]
    ran = [p for p in base if "run" in base[p]]
    rows = []
    for n, d in data.items():
        if not n.startswith(prefix) or n == ref:
            continue
        bad = [p for p in d if "error" in d[p] or "run" in d[p] and not d[p]["run"]["ok"]]
        ok = [p for p in ran if p not in bad]
        r = {p: d[p]["run"]["instructions"] / base[p]["run"]["instructions"] for p in ok}
        w = max(r, key=lambda p: abs(math.log(r[p])))
        t = gm([d[p]["text"] / base[p]["text"] for p in base if p not in bad])
        o = gm([d[p]["opt"] / base[p]["opt"] for p in base if p not in bad])
        rows.append((gm(r.values()), t, o, n[len(prefix):], w, r[w], bad))
    rows.sort(reverse=True)
    print(f"{'pass':34}{'run':>8}{'text':>8}{'opt':>8}  worst")
    for run, t, o, n, w, wr, bad in rows:
        print(f"{n:34}{run:8.4f}{t:8.4f}{o:8.4f}  {w} {wr:.3f}{'  WRONG: ' + ','.join(bad) if bad else ''}")


if __name__ == "__main__":
    main()
