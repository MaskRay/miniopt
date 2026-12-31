#!/usr/bin/env python3
"""Import and export a corpus, and compare the assembly with that of the input.

  roundtrip.py [-j N] LLVM_BIN MINIOPT WORK_DIR INPUT.bc...

For each input: miniopt -verify converts it; a second conversion must not
change anything; llc -O2 must give the same assembly for each function.
Prints the functions that differ and the totals.
"""
import argparse
import collections
import json
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor


def run(cmd):
    p = subprocess.run(["bash", "-c", 'ulimit -v 12000000; exec timeout 500 "$@"', "-", *cmd],
                       capture_output=True, text=True, env={**os.environ, "LLVM_DISABLE_SYMBOLIZATION": "1"})
    if p.returncode:
        raise RuntimeError(f"{' '.join(cmd)}: exit {p.returncode}: {p.stderr[-400:]}")
    return p


def functions(path):
    """Name -> body, with local labels and constant pool entries renumbered."""
    res, name, body, data = {}, None, [], {}
    label = None
    for line in open(path, errors="replace"):
        s = line.split("#")[0].strip()
        if m := re.match(r"\.type\s+(\S+),@function", s):
            name, body = m[1], []
        elif name and s.startswith(name + " ="):
            name = None  # An alias.
        elif name and s.startswith(".size"):
            res[name] = body
            name = None
        elif name is None and (m := re.match(r"(\.LCPI\S+):", s)):
            label = m[1]
            data[label] = []
        elif label and s.startswith("."):
            if s.startswith((".section", ".text", ".globl", ".p2align")):
                label = None
            else:
                data[label].append(s)
        # .Ltmp labels mark the places of debug records.
        if name and s and not s.startswith((".loc", ".file", ".cfi", ".p2align", ".Ltmp")):
            body.append(s)
    for f, body in res.items():
        ids = {}

        def rename(m):
            if m[0] in data:
                return "CP(" + ";".join(data[m[0]]) + ")"
            return ".L" + str(ids.setdefault(m[0], len(ids)))

        res[f] = [re.sub(r"\.L[\w$.]+", rename, x) for x in body]
    return res


def check(a, path, i):
    out = [f"{a.work}/{i}.{k}" for k in ("1.bc", "2.bc", "0.s", "1.s")]
    try:
        stats = json.loads(run([a.miniopt, "-verify", "-print-stats", path, "-o", out[0]]).stdout)
        run([a.miniopt, "-verify", out[0], "-o", out[1]])
        stable = open(out[0], "rb").read() == open(out[1], "rb").read()
        llc = [a.llvm + "/llc", "-O2", "-relocation-model=pic", "-o"]
        run([*llc, out[2], path])
        run([*llc, out[3], out[0]])
        old, new = functions(out[2]), functions(out[3])
        diff = [f for f in old if old[f] != new.get(f)]
        size = {f: (len(old[f]), len(new.get(f, []))) for f in diff}
        if not a.keep:
            for o in out:
                os.unlink(o)
        return path, stats, stable, len(old), size, None
    except Exception as e:
        return path, None, False, 0, {}, str(e)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-j", type=int, default=8)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--show", type=int, default=10)
    ap.add_argument("llvm")
    ap.add_argument("miniopt")
    ap.add_argument("work")
    ap.add_argument("inputs", nargs="+")
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)
    total = collections.Counter()
    shown = 0
    with ThreadPoolExecutor(a.j) as ex:
        for path, st, stable, n, size, err in ex.map(lambda x: check(a, x[1], x[0]), enumerate(a.inputs)):
            total["files"] += 1
            total["errors"] += err is not None
            if err:
                print("ERROR", path, err)
                continue
            total["unstable"] += not stable
            if not stable:
                print("UNSTABLE", path)
            total["functions"] += n
            total["different"] += len(size)
            total["lines_old"] += sum(x for x, _ in size.values())
            total["lines_new"] += sum(x for _, x in size.values())
            for k in ("insts", "ops", "bytes"):
                total[k] += st[k]
            for f, (x, y) in size.items():
                if shown < a.show:
                    print("DIFF", path, f, x, y)
                    shown += 1
    print(dict(total))
    return bool(total["errors"])


if __name__ == "__main__":
    sys.exit(main())
