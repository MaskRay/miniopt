#!/usr/bin/env python3
"""Compile the corpus to unoptimized bitcode, with and without debug info.

  corpus.py LLVM_BUILD OUT COMPILE_COMMANDS.json...

OUT/{nodebug,debug}/PROGRAM/FILE.bc and OUT/manifest.json are written. Every
input is what 'clang -O2' hands to its first LLVM pass.
"""
import concurrent.futures
import hashlib
import json
import os
import re
import resource
import shlex
import subprocess
import sys

LLVM_SOURCES = {"SLPVectorizer.cpp", "X86ISelLowering.cpp"}


def limit():
    resource.setrlimit(resource.RLIMIT_AS, (8 << 30, 8 << 30))


def entries(path):
    for e in json.load(open(path)):
        src = os.path.normpath(os.path.join(e["directory"], e["file"]))
        args = shlex.split(e["command"]) if "command" in e else e["arguments"]
        m = re.search(r"/CTMark/([^/]+)/(.*)", src)
        if m:
            yield m[1], m[2], src, args, e["directory"]
        elif os.path.basename(src) in LLVM_SOURCES:
            yield "llvm", os.path.basename(src), src, args, e["directory"]


def flags(args):
    """Drops wrappers of the compiler and the output, optimization and debug options."""
    text = "\0".join(args)
    args = re.sub(r"-Xclang\0-include-pch\0-Xclang\0[^\0]*\0", "", text).split("\0")
    out, skip = [], False
    cc = next(i for i, a in enumerate(args) if re.fullmatch(r"(.*/)?clang(\+\+)?", a))
    for a in args[cc + 1:]:
        if skip:
            skip = False
        elif a in ("-o", "-MF", "-MT", "-MQ"):
            skip = True
        elif a in ("-c", "-MD", "-MMD") or re.fullmatch(r"-O.|-g.*|-save-temps.*|-Werror.*", a):
            pass
        else:
            out.append(a)
    return out


def compile_one(job):
    cc, variant, prog, name, src, args, cwd, out = job
    bc = f"{out}/{variant}/{prog}/{name.replace('/', '_')}.bc"
    os.makedirs(os.path.dirname(bc), exist_ok=True)
    cmd = [cc] + [a for a in flags(args) if a != src] + ["-w", "-O2"]
    if variant == "debug":
        cmd.append("-g")
    cmd += ["-Xclang", "-disable-llvm-passes", "-emit-llvm", "-c", src, "-o", bc]
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=600, preexec_fn=limit)
    if r.returncode:
        return None, f"{src}: {r.stderr[-600:]}"
    data = open(bc, "rb").read()
    return dict(variant=variant, program=prog, source=src, bc=bc, bytes=len(data),
                sha256=hashlib.sha256(data).hexdigest(), command=shlex.join(cmd), cwd=cwd), None


def main():
    build, out, *dbs = sys.argv[1:]
    jobs = []
    for db in dbs:
        for prog, name, src, args, cwd in entries(db):
            cc = build + ("/bin/clang" if src.endswith(".c") else "/bin/clang++")
            for v in ("nodebug", "debug"):
                jobs.append((cc, v, prog, name, src, args, cwd, os.path.abspath(out)))
    done, errors = [], []
    with concurrent.futures.ThreadPoolExecutor(int(os.environ.get("JOBS", "12"))) as ex:
        for ok, err in ex.map(compile_one, jobs):
            done.append(ok) if ok else errors.append(err)
    done.sort(key=lambda e: e["bc"])
    json.dump(done, open(out + "/manifest.json", "w"), indent=1)
    for v in ("nodebug", "debug"):
        es = [e for e in done if e["variant"] == v]
        print(f"{v}: {len(es)} files, {sum(e['bytes'] for e in es) / 1e6:.1f} MB")
    print(f"errors: {len(errors)}")
    print("\n".join(errors[:10]))
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main())
