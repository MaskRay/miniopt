#!/usr/bin/env python3
"""Compare arms on the same inputs, interleaved. Run it under heavy.py, alone.

  bench.py [-n 5] [--cpu 2] [--json OUT] --arm NAME=SPEC... INPUT.bc...

SPEC is 'bench:BINARY:PIPELINE' (llvm-bench; PIPELINE may be @file or empty),
'miniopt:BINARY:PASSES', 'passes:BINARY:PASSES' (llvm-arm) or 'cmd:COMMAND' with
{in} for the input. Arms run round-robin and each round
starts one arm later. The first arm is the reference of the ratios. For 'cmd'
the counters cover the whole process, for 'bench' only the pass pipeline.
"""
import argparse
import json
import math
import os
import resource
import shlex
import statistics
import subprocess
import sys

EVENTS = ("cycles", "instructions", "l3_misses")
PERF = "cpu_core/cycles/u,cpu_core/instructions/u,cpu_core/longest_lat_cache.miss/u"


def limit():
    resource.setrlimit(resource.RLIMIT_AS, (12 << 30, 12 << 30))


def run_bench(cpu, binary, option, inp, extra=()):
    cmd = ["numactl", f"--physcpubind={cpu}", binary, option, inp, *extra]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=300, preexec_fn=limit)
    if r.returncode:
        sys.exit(f"{shlex.join(cmd)[:400]}\n{r.stderr[-1500:]}")
    d = json.loads(r.stdout)
    if not d["valid"]:
        sys.exit("no performance counters")
    return d


def run_cmd(cpu, command, inp):
    argv = [a.replace("{in}", inp) for a in shlex.split(command)]
    cmd = ["numactl", f"--physcpubind={cpu}", "perf", "stat", "-x,", "-e", PERF, "--"] + argv
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=300, preexec_fn=limit)
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    if r.returncode:
        sys.exit(f"{shlex.join(cmd)[:400]}\n{r.stderr[-1500:]}")
    vals = [int(l.split(",")[0]) for l in r.stderr.splitlines() if "cpu_core/" in l]
    d = dict(zip(EVENTS, vals, strict=True))
    d["sys_ms"] = (after.ru_stime - before.ru_stime) * 1e3
    d["user_ms"] = (after.ru_utime - before.ru_utime) * 1e3
    return d


def measure(cpu, spec, inp):
    kind, rest = spec.split(":", 1)
    if kind == "cmd":
        return run_cmd(cpu, rest, inp)
    binary, pipeline = rest.split(":", 1)
    option = "-pipeline=" if kind == "bench" else "-passes="
    extra = ["-print-stats"] if kind == "miniopt" else []
    return run_bench(cpu, binary, option + pipeline, inp, extra)["run"]


def geomean(xs):
    return math.exp(sum(map(math.log, xs)) / len(xs))


def main():
    p = argparse.ArgumentParser()
    p.add_argument("-n", type=int, default=5)
    p.add_argument("--cpu", type=int, default=2)
    p.add_argument("--json")
    p.add_argument("--arm", action="append", required=True)
    p.add_argument("inputs", nargs="+")
    a = p.parse_args()
    arms = [s.split("=", 1) for s in a.arm]
    raw = {}
    with open("/proc/vmstat") as f:
        swap = sum(int(l.split()[1]) for l in f if l.startswith(("pswpin", "pswpout")))
    for r in range(a.n):
        order = arms[r % len(arms):] + arms[:r % len(arms)]
        for inp in a.inputs:
            for name, spec in order:
                raw.setdefault(inp, {}).setdefault(name, []).append(measure(a.cpu, spec, inp))
    with open("/proc/vmstat") as f:
        swap = sum(int(l.split()[1]) for l in f if l.startswith(("pswpin", "pswpout"))) - swap

    med = {i: {n: {k: statistics.median(s[k] for s in ss) for k in ss[0]} for n, ss in d.items()} for i, d in raw.items()}
    ref = arms[0][0]
    print(f"n={a.n} cpu={a.cpu} pages swapped during the run={swap}")
    print(f"{'input':34}{'arm':14}{'Mcyc':>10}{'Minst':>10}{'IPC':>6}{'L3m k':>9}{'sys ms':>8}{'cyc x':>8}{'inst x':>8}{'spread':>8}")
    for i in a.inputs:
        short = "/".join(i.split("/")[-3:])[-33:]
        for name, _ in arms:
            m, r0 = med[i][name], med[i][ref]
            cs = [s["cycles"] for s in raw[i][name]]
            print(f"{short:34}{name:14}{m['cycles']/1e6:10.1f}{m['instructions']/1e6:10.1f}{m['instructions']/m['cycles']:6.2f}"
                  f"{m['l3_misses']/1e3:9.0f}{m['sys_ms']:8.1f}{m['cycles']/r0['cycles']:8.3f}{m['instructions']/r0['instructions']:8.3f}"
                  f"{(max(cs)-min(cs))/m['cycles']*100:7.1f}%")
    for name, _ in arms:
        gc = geomean([med[i][name]["cycles"] / med[i][ref]["cycles"] for i in a.inputs])
        gi = geomean([med[i][name]["instructions"] / med[i][ref]["instructions"] for i in a.inputs])
        print(f"{'geomean':34}{name:14}{'':43}{gc:8.3f}{gi:8.3f}")
    if a.json:
        json.dump(dict(args=sys.argv, raw=raw, loadavg=os.getloadavg(), swapped=swap), open(a.json, "w"))


if __name__ == "__main__":
    main()
