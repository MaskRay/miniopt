#!/usr/bin/env python3
"""Rank the folds of InstCombine and InstructionSimplify by how often they fire.

  folds.py LLVM_COV COVERAGE_BINARY PROFDATA [SITES]

A site is a return statement that yields a new or an existing value. Its count
is that of the coverage region at the 'return', so a failed condition on the
same line does not count. Statements that return the result of another fold,
which may be null, are not sites.
"""
import bisect
import collections
import json
import re
import subprocess
import sys

RETURN = re.compile(r"\breturn\s+([^;]*)")
COMBINE = re.compile(r"replaceInstUsesWith|replaceOperand|eraseInstFromFunction|::Create\w*\(|\bnew \w+(Inst|Operator)\b|^&\w+$|^(SI|CI|II|GEP|Cmp|Sel|BO|Call)$|Builder\.Create")
SIMPLIFY = re.compile(r"^(Op\d|[XYABCV]|TrueVal|FalseVal|LHS|RHS|\w*Op|getTrue\(.*|getFalse\(.*|(llvm::)?Constant\w*::\w+\(.*|(Undef|Poison)Value::get\(.*|ConstantFold\w+\(.*)$")
HEADER = re.compile(r"^(?:static |template .*)?[\w:<>,\s*&]*?[\s*&]([\w:~]+)\(")


def functions(text):
    """line number -> name of the function around it, for LLVM's formatting"""
    res, cur = [], "?"
    for i, l in enumerate(text):
        if l and l[0] not in " }#/{\t)" and not l.startswith(("using ", "namespace", "STATISTIC", "static cl", "struct", "class", "enum", "#", "return")):
            m = HEADER.match(l) or re.match(r"([\w:]+)\(", l)
            if m:
                cur = re.sub(r"^(llvm::)?(InstCombinerImpl::)?", "", m[1])
        res.append(cur)
    return res


def main():
    cov, binary, prof = sys.argv[1:4]
    limit = int(sys.argv[4]) if len(sys.argv) > 4 else 45
    out = subprocess.run([cov, "export", "-format=text", "-instr-profile=" + prof, binary], capture_output=True, check=True).stdout
    sites = []
    for f in json.loads(out)["data"][0]["files"]:
        path = f["filename"]
        if not re.search(r"/InstCombine/[^/]*\.cpp$|/InstructionSimplify\.cpp$", path):
            continue
        simplify = path.endswith("InstructionSimplify.cpp")
        segs = [(s[0], s[1], s[2]) for s in f["segments"] if s[3]]
        keys = [s[:2] for s in segs]
        text = open(path).read().split("\n")
        fns = functions(text)
        for no, line in enumerate(text, 1):
            m = RETURN.search(line.split("//")[0])
            if not m:
                continue
            e = m[1].strip()
            if ":" in e.replace("::", "") and "nullptr" in e:
                continue
            if not (SIMPLIFY if simplify else COMBINE).search(e):
                continue
            k = bisect.bisect_right(keys, (no, m.start() + 1)) - 1
            if k >= 0 and segs[k][2]:
                sites.append((segs[k][2], path.split("/")[-1], no, fns[no - 1], line.strip()[:84], simplify))
    for simplify in (False, True):
        sel = sorted((s for s in sites if s[5] == simplify), reverse=True)
        tot = sum(s[0] for s in sel)
        print(f"\n{'InstructionSimplify' if simplify else 'InstCombine'}: {len(sel)} sites fired, {tot} times")
        acc, marks = 0, [0.5, 0.8, 0.9, 0.95, 0.99]
        for k, s in enumerate(sel, 1):
            acc += s[0]
            while marks and acc >= marks[0] * tot:
                print(f"  {marks.pop(0) * 100:.0f}% of the hits in {k} sites")
        by_fn = collections.Counter()
        for c, f, _, n, _, _ in sel:
            by_fn[f, n] += c
        acc = 0
        print("  by function")
        for (f, n), c in by_fn.most_common(limit):
            acc += c
            print(f"  {c:9} {acc / tot * 100:5.1f}%  {f[:-4]:28} {n}")
        print("  by site")
        for c, f, l, n, t, _ in sel[:limit]:
            print(f"  {c:9}  {f}:{l:<6} {n[:30]:30} {t}")


if __name__ == "__main__":
    main()
