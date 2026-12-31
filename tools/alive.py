#!/usr/bin/env python3
"""Check a pass on small modules with alive-tv.

  alive.py [-j N] [--timeout 100] [--unroll N]
           [--before PASSES] LLVM_BIN ALIVE_TV MINIOPT PASSES WORK INPUT.bc...

Compares the module after the passes of --before (none: import and export
alone) with the module after those and PASSES. A pass for loops sees no phi
unless sroa comes before. alive-tv knows neither TBAA nor scoped aliasing, so
that metadata is removed first: decisions that depend on it are not checked. A
function with a loop is an error of alive-tv without --unroll. Prints the first
error of each module that has one, the kinds of other errors, and the totals.
"""
import argparse
import collections
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor


def check(a, i, path):
    src, tgt = f"{a.work}/{i}.src.bc", f"{a.work}/{i}.tgt.bc"
    plain = f"{a.work}/{i}.ll"
    text = subprocess.run([a.llvm + "/llvm-dis", path, "-o", "-"], capture_output=True, text=True, check=True).stdout
    with open(plain, "w") as f:
        f.write(re.sub(r", !(tbaa|tbaa\.struct|alias\.scope|noalias|llvm\.loop|prof|inline_history|nosanitize) !\d+", "", text))
    for out, passes in ((src, a.before), (tgt, f"{a.before},{a.passes}".strip(","))):
        p = subprocess.run([a.miniopt, "-verify", *([f"-passes={passes}"] if passes else []), plain, "-o", out], capture_output=True, text=True, timeout=100)
        if p.returncode:
            return collections.Counter(crashed=1), "crashed: " + p.stderr[-300:].replace("\n", " ")
    try:
        p = subprocess.run(["bash", "-c", 'ulimit -v 8000000; exec "$@"', "-", a.alive_tv, "--smt-to=3000", "--disable-undef-input",
                            f"--src-unroll={a.unroll}", f"--tgt-unroll={a.unroll}", src, tgt],
                           capture_output=True, text=True, timeout=a.timeout)
        out = p.stdout
    except subprocess.TimeoutExpired as e:
        out = (e.stdout or b"").decode(errors="replace")
    n = collections.Counter(correct=out.count("Transformation seems to be correct"),
                            incorrect=out.count("Transformation doesn't verify"),
                            other=len(re.findall(r"^ERROR: (?!Value mismatch|Target is more|Source is more|Mismatch|Memory)", out, re.M)))
    for m in re.findall(r"^ERROR: (?!Value mismatch|Target is more|Source is more|Mismatch|Memory)([^:'\n]*)", out, re.M):
        n["other: " + m] += 1
    first = ""
    if n["incorrect"]:
        part = out[:out.index("Transformation doesn't verify")]
        name = re.findall(r"^define .*?(@[^ (]+)\(", part, re.M)
        msg = re.search(r"ERROR: .*", out[len(part):])
        first = f"{name[-1] if name else '?'}: {msg[0] if msg else ''}"
    if not a.keep:
        for f in (src, tgt, plain):
            os.unlink(f)
    return n, first


def main():
    p = argparse.ArgumentParser()
    p.add_argument("-j", type=int, default=8)
    p.add_argument("--timeout", type=int, default=100)
    p.add_argument("--before", default="")
    p.add_argument("--unroll", type=int, default=0)
    p.add_argument("--keep", action="store_true")
    for k in ("llvm", "alive_tv", "miniopt", "passes", "work"):
        p.add_argument(k)
    p.add_argument("inputs", nargs="+")
    a = p.parse_args()
    os.makedirs(a.work, exist_ok=True)
    total = collections.Counter()
    with ThreadPoolExecutor(a.j) as ex:
        for path, (n, first) in zip(a.inputs, ex.map(lambda x: check(a, *x), enumerate(a.inputs))):
            total += n
            if first:
                print("BAD", path, first)
    print(dict(total))
    return bool(total["incorrect"] or total["crashed"])


if __name__ == "__main__":
    sys.exit(main())
