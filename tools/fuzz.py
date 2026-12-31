#!/usr/bin/env python3
"""Compare programs of csmith compiled by miniopt with clang -O0.

  fuzz.py [-j N] [--seeds FIRST:LAST] --csmith DIR --llvm BIN --bench LLVM_BENCH
          --miniopt MINIOPT --work DIR [--gotos] [--noinline] PASSES

--gotos takes the programs from gotos.py instead. --noinline keeps all calls.

A wrong checksum is bisected with -bisect-limit to one pass and function; the
program stays in WORK/SEED.
"""
import argparse
import collections
import glob
import os
import re
import resource
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor


def limit():
    resource.setrlimit(resource.RLIMIT_AS, (8 << 30, 8 << 30))
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def run(cmd, timeout=60):
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, preexec_fn=limit)
    return p.returncode, p.stdout, p.stderr


def must(cmd):
    code, out, err = run(cmd)
    if code:
        raise RuntimeError(f"{os.path.basename(cmd[0])}: exit {code}: {err[-300:]}")
    return out


def build_and_run(a, d, limit_arg=()):
    must([a.miniopt, "-verify", "-passes=" + a.passes, *limit_arg, d + "/in.bc", "-o", d + "/opt.bc"])
    must([a.llvm + "/llc", "-O2", "-relocation-model=pic", "-filetype=obj", d + "/opt.bc", "-o", d + "/opt.o"])
    must([a.llvm + "/clang++", d + "/opt.o", "-fuse-ld=lld", "-lm", "-pthread", "-o", d + "/opt"])
    code, out, _ = run([d + "/opt"], 10)
    return code, out


def check(a, d, ref):
    """Whether d/in.bc still does what ref tells after the passes; if not, bisects."""
    def good(n):
        try:
            return build_and_run(a, d, (f"-bisect-limit={n}",)) == ref
        except (RuntimeError, subprocess.TimeoutExpired):
            return False
    if good(1 << 31):
        shutil.rmtree(d)
        return "ok", ""
    if not good(0):
        return "bad without passes", ""
    err = run([a.miniopt, "-print-bisect", "-passes=" + a.passes, d + "/in.bc"])[2]
    lines = re.findall(r"^bisect (\d+): (.*)", err, re.M)
    lo, hi = 0, len(lines)
    while hi - lo > 1:
        mid = (lo + hi) // 2
        lo, hi = (mid, hi) if good(mid) else (lo, mid)
    return "WRONG", f"-bisect-limit={hi}: {lines[hi - 1][1]}"


def test(a, seed):
    d = f"{a.work}/{seed}"
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    try:
        if a.gotos:
            with open(d + "/t.c", "w") as f:
                f.write(must([sys.executable, os.path.dirname(__file__) + "/gotos.py", str(seed)]))
        else:
            must([a.csmith + "/bin/csmith", "--seed", str(seed), "-o", d + "/t.c"])
        inc = os.path.dirname(glob.glob(a.csmith + "/include/**/csmith.h", recursive=True)[0])
        clang = [a.llvm + "/clang", "-w", "-I" + inc, d + "/t.c"]
        must([*clang, "-O0", "-fuse-ld=lld", "-o", d + "/ref"])
        try:
            ref = run([d + "/ref"], 3)[:2]
        except subprocess.TimeoutExpired:
            shutil.rmtree(d)
            return "slow", ""
        must([*clang, "-O2", "-Xclang", "-disable-llvm-passes", "-c", "-emit-llvm", "-o", d + "/raw.bc",
              *(["-fno-inline"] if a.noinline else [])])
        inline = "always-inline" if a.passes.startswith("inline") else "always-inline,cgscc(inline)"
        must([a.bench, "-pipeline=" + inline, d + "/raw.bc", "-o", d + "/in.bc"])
        return check(a, d, ref)
    except (RuntimeError, subprocess.TimeoutExpired) as e:
        return "failed", str(e)[:300]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("-j", type=int, default=12)
    p.add_argument("--seeds", default="1:100")
    p.add_argument("--gotos", action="store_true")
    p.add_argument("--noinline", action="store_true")
    for k in ("csmith", "llvm", "bench", "miniopt", "work"):
        p.add_argument("--" + k, required=True)
    p.add_argument("passes")
    a = p.parse_args()
    first, last = map(int, a.seeds.split(":"))
    total = collections.Counter()
    with ThreadPoolExecutor(a.j) as ex:
        seeds = range(first, last + 1)
        for seed, (what, msg) in zip(seeds, ex.map(lambda s: test(a, s), seeds)):
            total[what] += 1
            if msg or what not in ("ok", "slow"):
                print(seed, what, msg, flush=True)
    print(dict(total))
    return bool(set(total) - {"ok", "slow"})


if __name__ == "__main__":
    sys.exit(main())
