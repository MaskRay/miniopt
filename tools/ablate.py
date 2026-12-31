#!/usr/bin/env python3
"""Write the pipelines of an ablation of BASE to DIR, one file each.

  ablate.py remove BASE DIR              BASE without one pass
  ablate.py add BASE DIR [NAME...]       only NAME... and one more pass

A pass is removed or kept at every place where BASE has it. Analyses that BASE
requires or invalidates explicitly stay. Prints NAME=FILE for quality.py.
"""
import os
import sys

import pipeline

ANALYSES = ("require<", "invalidate<")


def main():
    mode, base, out, *keep = sys.argv[1:]
    tree = pipeline.parse(open(base).read().strip())
    os.makedirs(out, exist_ok=True)
    passes = [n for n in pipeline.names(tree) if not n.startswith(ANALYSES)]
    for k in keep:
        if k not in passes:
            sys.exit(f"no pass '{k}'")
    prefix = "-" if mode == "remove" else "+".join(keep) + "+"
    todo = [("none" if mode == "remove" else "+".join(keep) or "empty", None)] + [(prefix + p, p) for p in passes if p not in keep]
    for name, p in todo:
        if mode == "remove":
            t = pipeline.select(tree, lambda n: n != p)
        else:
            t = pipeline.select(tree, lambda n: n == p or n in keep or n.startswith(ANALYSES))
        path = f"{out}/{mode}_{'+'.join(keep)}_{p}.txt"
        with open(path, "w") as f:
            f.write(pipeline.unparse(t) + "\n")
        print(f"{name}={path}")


if __name__ == "__main__":
    main()
