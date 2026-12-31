#!/usr/bin/env python3
"""Check the values that the debug records of an optimized program give to its variables.

  debug-values.py --llvm BIN --trace TOOL --work DIR --arm NAME=COMMAND [--arm ...] FILE.c...

Each source is run unoptimized and after each COMMAND, which reads {in} and
writes {out}. Before each statement both report the variables in scope
(bench/TraceVariables.cpp). Prints for each arm how many of the parts of
variables have a location, and how many of these have a wrong value.
"""
import argparse
import collections
import concurrent.futures
import os
import subprocess

RUNTIME = r"""
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
static unsigned n;
static FILE *out;
void trace_sync(int line) {
  if (!out)
    out = fopen(getenv("TRACE_OUT"), "w");
  if (n++ == LIMIT) {
    fclose(out);
    _exit(0);
  }
  fprintf(out, "%d\n", line);
  fflush(out);
}
void trace_value(const char *name, unsigned long value, long size) {
  if (name)
    fprintf(out, "%s %lx\n", name, value);
}
"""


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=60, **kw)


def read(path):
    steps = []
    with open(path, errors="replace") as f:
        for line in f:
            words = line.split()
            if len(words) == 1:
                steps.append((words[0], {}))
            elif len(words) == 2 and steps:
                steps[-1][1][words[0]] = words[1]
    return steps[:-1]  # The last one may be cut.


def check(source):
    base = os.path.join(args.work, source.strip("/").replace("/", "_"))
    clang = os.path.join(args.llvm, "clang++" if source.endswith(("cpp", "cc", "C")) else "clang")
    flags = ["-w", "-O2", "-g", "-Xclang", "-disable-llvm-passes", "-ftrivial-auto-var-init=zero", "-emit-llvm"]
    result = {}
    files = [base + ".0.bc", base + ".s.bc"]
    try:
        if run([clang, *flags, *args.cflags.split(), "-c", source, "-o", files[0]]).returncode:
            return source, "does not compile"
        run([args.trace, "-sync", files[0], "-o", files[1]], check=True)
        steps = {}
        for name, command in [("none", "cp {in} {out}")] + arms:
            opt, traced, exe, log = (f"{base}.{name}.{x}" for x in ("bc", "t.bc", "exe", "log"))
            files += [opt, traced, exe, log]
            for cmd in (command.replace("{in}", files[1]).replace("{out}", opt),
                        f"{args.trace} {opt} -o {traced}",
                        f"{clang} -w -O1 {traced} {args.work}/runtime.o -lm -o {exe}"):
                if p := run(cmd, shell=True).returncode:
                    return source, f"{name}: exit {p} of {cmd[:200]}"
            with open(os.devnull) as null:
                run([exe], stdin=null, env={**os.environ, "TRACE_OUT": log}, cwd=args.work)
            if not os.path.exists(log):
                return source, "no steps"
            steps[name] = read(log)
        for name, _ in arms:
            count = collections.Counter()
            wrong = collections.Counter()
            if [s[0] for s in steps[name]] != [s[0] for s in steps["none"]]:
                return source, f"{name}: other steps, {len(steps[name])} instead of {len(steps['none'])}"
            for k, ((line, want), (_, got)) in enumerate(zip(steps["none"], steps[name])):
                for v, x in want.items():
                    count["all"] += 1
                    if v in got:
                        count["known"] += 1
                        if got[v] != x:
                            count["wrong"] += 1
                            wrong[f"line {line}, {v}"] += 1
                            wrong.setdefault("first", f"step {k}, line {line}: {v} is {x}, not {got[v]}")
            result[name] = count, wrong
    except subprocess.TimeoutExpired:
        return source, "timeout"
    finally:
        if not args.keep:
            for f in files:
                if os.path.exists(f):
                    os.remove(f)
    return source, result


parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument("--llvm", required=True)
parser.add_argument("--trace", required=True)
parser.add_argument("--work", required=True)
parser.add_argument("--arm", action="append", required=True)
parser.add_argument("--cflags", default="")
parser.add_argument("--limit", type=int, default=5000, help="number of statements")
parser.add_argument("--jobs", type=int, default=16)
parser.add_argument("--keep", action="store_true")
parser.add_argument("--show", type=int, default=5)
parser.add_argument("files", nargs="+")
args = parser.parse_args()
arms = [a.split("=", 1) for a in args.arm]
os.makedirs(args.work, exist_ok=True)
with open(args.work + "/runtime.c", "w") as f:
    f.write(RUNTIME.replace("LIMIT", str(args.limit)))
subprocess.run([args.llvm + "/clang", "-O2", "-c", args.work + "/runtime.c", "-o", args.work + "/runtime.o"], check=True)

total = {name: collections.Counter() for name, _ in arms}
bad = {name: [] for name, _ in arms}
other = collections.Counter()
errors = []
with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
    for source, result in pool.map(check, args.files):
        if isinstance(result, str):
            other[result if len(result) < 20 else "error"] += 1
            if len(result) >= 20:
                errors.append(f"{source}: {result}")
            continue
        for name, (count, wrong) in result.items():
            total[name] += count
            total[name]["files"] += 1
            if count["wrong"]:
                bad[name].append((count["wrong"], source, wrong["first"]))
for name, c in total.items():
    print(f"{name}: {c['files']} files, {c['all']} values, {c['known'] / max(c['all'], 1):.4f} known, "
          f"{c['wrong']} wrong ({c['wrong'] / max(c['known'], 1):.6f}) in {len(bad[name])} files")
    for n, source, first in sorted(bad[name])[:args.show]:
        print(f"  {n} {source}: {first}")
print(dict(other))
for e in errors[:args.show]:
    print(" ", e)
