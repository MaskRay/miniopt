#!/usr/bin/env python3
"""Compare the programs of llvm-test-suite's SingleSource compiled by miniopt with
clang -O0 and -O2.

  singlesource.py [-j N] [--dirs DIR,...] --suite SINGLESOURCE --llvm BIN
                  --miniopt MINIOPT --work DIR PASSES

A program whose output or exit code differs is bisected like in fuzz.py. Programs
that clang does not build for this host, or that behave differently under -O0 and
-O2, are only counted.
"""
import argparse
import collections
import os
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

from fuzz import check, must, run


def test(a, src):
    d = a.work + "/" + os.path.relpath(src, a.suite).replace("/", "_")
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    cxx = not src.endswith(".c")
    clang = [a.llvm + ("/clang++" if cxx else "/clang"), "-w", *(() if cxx else ("-std=gnu89",)),
             "-I" + os.path.dirname(src), "-I" + a.suite + "/Benchmarks/Polybench/utilities", "-DPOLYBENCH_DUMP_ARRAYS",
             "-ffp-contract=off", src]
    refs = []
    try:
        for level in "-O0", "-O2":
            must([*clang, level, "-fuse-ld=lld", "-lm", "-pthread", "-o", d + "/ref"])
            try:
                refs.append(run([d + "/ref"], 10)[:2])
            except (subprocess.TimeoutExpired, UnicodeDecodeError):
                refs.append(None)
        if None in refs or refs[0] != refs[1]:
            shutil.rmtree(d)
            return "slow or unstable", ""
        must([*clang, "-O2", "-Xclang", "-disable-llvm-passes", "-c", "-emit-llvm", "-o", d + "/in.bc"])
    except (RuntimeError, subprocess.TimeoutExpired):
        shutil.rmtree(d)
        return "not built", ""
    try:
        return check(a, d, refs[1])
    except (RuntimeError, subprocess.TimeoutExpired) as e:
        return "failed", str(e)[:300]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("-j", type=int, default=12)
    p.add_argument("--dirs", default="Benchmarks,Regression,UnitTests")
    for k in ("suite", "llvm", "miniopt", "work"):
        p.add_argument("--" + k, required=True)
    p.add_argument("passes")
    a = p.parse_args()
    sources = sorted(os.path.join(root, f) for top in a.dirs.split(",") for root, _, fs in os.walk(f"{a.suite}/{top}")
                     for f in fs if f.endswith((".c", ".cpp", ".cc")))
    total = collections.Counter()
    with ThreadPoolExecutor(a.j) as ex:
        for src, (what, msg) in zip(sources, ex.map(lambda s: test(a, s), sources)):
            total[what] += 1
            if msg or what == "bad without passes":
                print(os.path.relpath(src, a.suite), what, msg, flush=True)
    print(dict(total))
    return bool(set(total) & {"WRONG", "failed", "bad without passes"})


if __name__ == "__main__":
    sys.exit(main())
