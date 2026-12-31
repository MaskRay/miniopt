#!/usr/bin/env python3
"""Compile CTMark through pass pipelines, run it and measure the result.

  quality.py --llvm BUILD --ts TEST_SUITE_BUILD --corpus DIR --bench LLVM_BENCH
             --work DIR --json OUT [-j 12] [--miniopt MINIOPT]
             [--variant nodebug] NAME=PIPELINE...

PIPELINE is a file with a pipeline of LLVM, or 'miniopt:' and the passes of
miniopt, or several of these with '+' between them, which run one after another. VARIANT is the directory of the corpus with the inputs.
For each pipeline: instructions executed by the passes, .text bytes, user
instructions of the programs, and whether their output is the reference one.
Everything is an instruction count, so other jobs may run at the same time.
OUT is extended; pipelines that are in it already are skipped.
"""
import argparse
import concurrent.futures
import json
import os
import re
import resource
import shutil
import subprocess
import sys

P_CORES = "0-15"
SKIP = {"beman-execution"}  # coroutines are out of scope


def limit():
    resource.setrlimit(resource.RLIMIT_AS, (12 << 30, 12 << 30))
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def sh(cmd, timeout=300, **kw):
    return subprocess.run(cmd, capture_output=True, timeout=timeout, preexec_fn=limit, **kw)


def compile_one(a, pipeline, src, out):
    """Returns (instructions of the passes, .text bytes) or raises."""
    insts = 0
    for step in pipeline.split("+"):
        if step.startswith("miniopt:"):
            cmd = [a.miniopt, "-print-stats", "-passes=" + step[8:]]
        else:
            cmd = [a.bench, "-pipeline=@" + step]
        r = sh(["numactl", "--physcpubind=" + P_CORES, *cmd, src, "-o", out + ".bc"], text=True)
        if r.returncode:
            raise RuntimeError(f"opt {src}: {r.stderr[-300:]}")
        insts += json.loads(r.stdout)["run"]["instructions"]
        src = out + ".bc"
    r = sh([a.llvm + "/bin/llc", "-O2", "-relocation-model=pic", "-filetype=obj", out + ".bc", "-o", out + ".o"], text=True)
    if r.returncode:
        raise RuntimeError(f"llc {src}: {r.stderr[-300:]}")
    size = sh([a.llvm + "/bin/llvm-size", out + ".o"], text=True).stdout.splitlines()[1].split()[0]
    os.remove(out + ".bc")
    return insts, int(size)


def tests(ts):
    """program -> (directory, binary name, RUN line, VERIFY lines)"""
    res = {}
    for prog in sorted(os.listdir(ts + "/CTMark")):
        d = f"{ts}/CTMark/{prog}"
        for f in sorted(os.listdir(d)) if os.path.isdir(d) else []:
            if f.endswith(".test") and prog not in SKIP:
                lines = open(f"{d}/{f}").read().splitlines()
                run = next(l[5:] for l in lines if l.startswith("RUN: "))
                res[prog] = d, f[:-5], run, [l[8:] for l in lines if l.startswith("VERIFY: ")]
    return res


def execute(a, prog, test, objs, work):
    d, binary, run, verify = test
    rd = f"{work}/{prog}"
    shutil.copytree(d, rd, symlinks=True, ignore=shutil.ignore_patterns("CMakeFiles", "*.o", "*.time", binary))
    os.makedirs(rd + "/Output", exist_ok=True)  # lit creates it, lencod writes there
    exe = f"{rd}/{binary}"
    r = sh([a.llvm + "/bin/clang++", "-fuse-ld=lld", *objs, "-lm", "-pthread", "-o", exe], text=True)
    if r.returncode:
        return dict(ok=False, why="link: " + r.stderr[-300:])
    if prog == "7zip":
        run = run.rstrip() + " 2 -mmt1 -md20"
    prefix = f"numactl --physcpubind={P_CORES} perf stat -x, -o {rd}/perf.txt -e cpu_core/instructions/u -- "
    cmd = run.replace("%S/" + binary, prefix + "%S/" + binary, 1).replace("%S", rd)
    out = f"{rd}/run.out"
    try:
        r = sh(["bash", "-c", f"( {cmd} ) > {out} 2>&1; echo exit $? >> {out}"], timeout=180)
    except subprocess.TimeoutExpired:
        return dict(ok=False, why="timeout")
    m = re.search(r"^(\d+),", open(f"{rd}/perf.txt").read(), re.M)
    if not m:
        return dict(ok=False, why="no counter")
    for v in verify:
        c = v.replace("%b", a.ts + "/tools").replace("%S", rd).replace("%o", out)
        r = sh(["bash", "-c", c], text=True)
        if r.returncode:
            return dict(ok=False, why="output differs: " + (r.stdout + r.stderr)[-200:], instructions=int(m[1]))
    return dict(ok=not verify and open(out).read().endswith("exit 0\n") or bool(verify), instructions=int(m[1]))


def main():
    p = argparse.ArgumentParser()
    for o in ("llvm", "ts", "corpus", "bench", "work", "json"):
        p.add_argument("--" + o, required=True)
    p.add_argument("-j", type=int, default=12)
    p.add_argument("--no-run", action="store_true")
    p.add_argument("--miniopt")
    p.add_argument("--variant", default="nodebug")
    p.add_argument("pipelines", nargs="+")
    a = p.parse_args()
    results = json.load(open(a.json)) if os.path.exists(a.json) else {}
    manifest = [e for e in json.load(open(a.corpus + "/manifest.json")) if e["variant"] == "nodebug" and e["program"] not in SKIP]
    manifest.sort(key=lambda e: -e["bytes"])
    ts = tests(a.ts)
    with concurrent.futures.ThreadPoolExecutor(a.j) as ex:
        for name, path in (s.split("=", 1) for s in a.pipelines):
            if name in results:
                continue
            work = f"{a.work}/{name}"
            shutil.rmtree(work, ignore_errors=True)
            os.makedirs(work)
            futs = [(e, f"{work}/{i}", ex.submit(compile_one, a, path, e["bc"].replace("/nodebug/", f"/{a.variant}/"), f"{work}/{i}")) for i, e in enumerate(manifest)]
            res = {}
            for e, out, f in futs:
                d = res.setdefault(e["program"], dict(opt=0, text=0, objs=[]))
                try:
                    insts, size = f.result()
                    d["opt"] += insts
                    d["text"] += size
                    d["objs"].append(out + ".o")
                except (RuntimeError, subprocess.TimeoutExpired) as err:
                    d["error"] = str(err)[:400]
            runs = {q: ex.submit(execute, a, q, ts[q], d["objs"], work) for q, d in res.items() if q in ts and "error" not in d and not a.no_run}
            for q, f in runs.items():
                res[q]["run"] = f.result()
            for d in res.values():
                del d["objs"]
            shutil.rmtree(work)
            results[name] = res
            json.dump(results, open(a.json + ".tmp", "w"))
            os.replace(a.json + ".tmp", a.json)
            bad = [f"{q}: {d.get('error') or d['run'].get('why')}" for q, d in res.items() if "error" in d or "run" in d and not d["run"]["ok"]]
            print(f"{name}: opt {sum(d['opt'] for d in res.values()) / 1e9:.1f} G, text {sum(d['text'] for d in res.values()) / 1e6:.3f} MB, "
                  f"run {sum(d['run'].get('instructions', 0) for d in res.values() if 'run' in d) / 1e9:.2f} G {bad or ''}", flush=True)


if __name__ == "__main__":
    sys.exit(main())
