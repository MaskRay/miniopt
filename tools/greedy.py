#!/usr/bin/env python3
"""Build a pipeline from nothing: each round adds the pass that helps most.

  greedy.py ROUNDS BASE_PIPELINE DIR QUALITY.json CANDIDATE... -- QUALITY_COMMAND...

A round evaluates every candidate next to the passes chosen so far and keeps
the one with the lowest geometric mean of executed instructions. The order of
the passes is that of BASE_PIPELINE. always-inline is always there: libstdc++
does not export its always_inline members, so nothing links without it. QUALITY.json makes it resumable.
"""
import json
import os
import subprocess
import sys

import pipeline
from importlib import import_module

gm = import_module("ablation-table").gm


def main():
    k = sys.argv.index("--")
    rounds, base, out, results, *cands = sys.argv[1:k]
    command = sys.argv[k + 1:]
    tree = pipeline.parse(open(base).read().strip())
    os.makedirs(out, exist_ok=True)

    def evaluate(sets):
        specs = []
        for s in sets:
            t = pipeline.select(tree, lambda n: n in s or n == "always-inline" or n.startswith(("require<", "invalidate<")))
            name = "g:" + "+".join(s)
            path = f"{out}/{name.replace(':', '_')}.txt"
            with open(path, "w") as f:
                f.write(pipeline.unparse(t) + "\n")
            specs.append(f"{name}={path}")
        for i in range(0, len(specs), 8):
            subprocess.run([*command, "--", *specs[i:i + 8]], check=True, stdout=subprocess.DEVNULL)
        data = json.load(open(results))
        return {s: score(data, "g:" + "+".join(s)) for s in sets}

    def score(data, name):
        ref, d = data["base"], data[name]
        if any("error" in x or "run" in x and not x["run"]["ok"] for x in d.values()):
            return None
        return (gm([d[p]["run"]["instructions"] / ref[p]["run"]["instructions"] for p in ref if "run" in ref[p]]),
                gm([d[p]["text"] / ref[p]["text"] for p in ref]), sum(d[p]["opt"] for p in ref) / sum(ref[p]["opt"] for p in ref))

    chosen = ()
    print("start", evaluate([chosen])[chosen], flush=True)
    for r in range(int(rounds)):
        res = evaluate([(*chosen, c) for c in cands if c not in chosen])
        good = sorted((v, s) for s, v in res.items() if v)
        print(f"round {r + 1}: " + "  ".join(f"{s[-1]} {v[0]:.4f}" for v, s in good), flush=True)
        for s, v in res.items():
            if not v:
                print("  failed or wrong:", s[-1])
        v, chosen = good[0]
        print(f"  chosen {chosen[-1]}: run {v[0]:.4f} text {v[1]:.4f} opt {v[2]:.4f}", flush=True)


if __name__ == "__main__":
    main()
