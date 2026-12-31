#!/usr/bin/env python3
"""Split the samples of an llvm-bench run by mechanism, owner and root pass.

  attribute.py record EVENT PERIOD OUT.data LLVM_BENCH PIPELINE INPUT.bc
  attribute.py report LLVM_SYMBOLIZER LLVM_BENCH OUT.data...

A sample is a stack of functions, inlined ones included, each with its source
file. Classification is by file, because line tables do not have the class of
an inlined member function.
  mechanism  the innermost frame that is not in a neutral header
  owner      the innermost frame in lib/Analysis, lib/Transforms, lib/IR or a
             dominator tree header
  root       the outermost frame in lib/Transforms
Samples outside of the pass pipeline do not count.
"""
import collections
import json
import re
import subprocess
import sys

BASE = 0x555555554000  # of a PIE without address space randomization

# Containers and casts say nothing by themselves: look at the caller.
NEUTRAL = re.compile(r"/c\+\+/|/bits/|llvm/ADT/(SmallVector|ArrayRef|STLExtras|STLForwardCompat|STLFunctionalExtras|iterator|iterator_range|bit|PointerIntPair|PointerUnion|Bitfields|"
                     r"BitmaskEnum|Sequence|PointerEmbeddedInt|EpochTracker|fallible_iterator|identity|ADL|StringRef|Twine|FunctionExtras|TypeSwitch|SmallVectorExtras|Bitset)\.h|"
                     r"llvm/Support/(Casting|MathExtras|Compiler|TrailingObjects|PointerLikeTypeTraits|type_traits|AlignOf|Alignment|CheckedArithmetic|ErrorHandling|CastInfo)\.h|SmallVector\.cpp")
ALLOC = re.compile(r"^(_int_|malloc|cfree|free|calloc|realloc|operator new|operator delete|_Zn[wa]|_Zd[la]|unlink_chunk|sysmalloc|tcache|brk|sbrk|__libc_|alloc_perturb|checked_request)")
MECHANISMS = [
    ("allocation", r"Support/(Allocator|AllocatorBase|MemAlloc|RecyclingAllocator|Recycler|ArrayRecycler)\.|Support/MemAlloc\.cpp"),
    ("hash table", r"ADT/(DenseMap|DenseSet|DenseMapInfo\w*|DenseMapStorage|SmallPtrSet|SmallSet|SetVector|MapVector|FoldingSet|UniquingSet|StringMap|StringSet|Hashing|ScopedHashTable|StableHashing|EquivalenceClasses)\.|"
                   r"Support/(xxhash|SmallPtrSet|FoldingSet|StringMap|DJB|DenseMap)\.|IR/ValueMap\.h"),
    ("value handle", r"IR/ValueHandle\.h"),
    ("attributes and metadata", r"IR/(Attribute\w*|Metadata\w*|DebugLoc|DebugInfo\w*|DebugProgramInstruction|MDBuilder|TrackingMDRef|LLVMContextImpl|FixedMetadataKinds)\."),
    ("operands, uses, lists, CFG edges", r"IR/(Use|User|UseListOrder|CFG|SymbolTableListTraits\w*|PredIteratorCache|OperandTraits)\.|ADT/(ilist\w*|simple_ilist|GraphTraits|PostOrderIterator|DepthFirstIterator|SCCIterator|BreadthFirstIterator)\."),
    ("fields of values and types", r"IR/(Value|Instruction|Instructions|InstrTypes|Operator|Type|DerivedTypes|Constant|Constants|ConstantRange|GlobalValue|GlobalVariable|GlobalObject|GlobalAlias|Function|BasicBlock|Argument|IntrinsicInst|"
                                   r"Intrinsics|PatternMatch|GetElementPtrTypeIterator|InstIterator|InstVisitor|DataLayout|FMF|GEPNoWrapFlags|CmpPredicate|ModRef|Module|CallingConv|InstrInfo)\.(h|def|inc)|IR/Instruction\.def"),
    ("bit vectors and integers", r"ADT/(APInt|APSInt|APFloat|BitVector|SmallBitVector|SparseBitVector|SparseSet)\.|Support/(APInt|APFloat|KnownBits|KnownFPClass)\."),
]
MECH = [(n, re.compile(p)) for n, p in MECHANISMS]
DOM = re.compile(r"GenericDomTree|GenericDomTreeConstruction|IR/Dominators|DomTreeUpdater|GenericIteratedDominanceFrontier|IteratedDominanceFrontier|CFGUpdate|CFGDiff|Analysis/PostDominators")
OWNER = re.compile(r"(?:lib|llvm)/((?:Analysis|Transforms|IR)/.*|Support/Generic\w+\.h|Passes/.*)")
IO = re.compile(r"Bitcode/|IRReader/|Support/CommandLine|lib/IR/AsmWriter|LLVMContext\.cpp|TargetRegistry|lib/Support/InitLLVM|lib/Target/X86/X86Subtarget")


def record(event, period, out, binary, pipeline, inp):
    mem = ["-d"] if "mem_load" in event else []
    cmd = ["setarch", "-R", "numactl", "--physcpubind=2", "perf", "record", "-q", "-e", event, "-c", period, *mem,
           "--call-graph", "lbr", "--user-callchains", "-o", out, "--", binary, "-pipeline=" + pipeline, inp]
    sys.exit(subprocess.run(cmd, timeout=400).returncode)


def stacks(data):
    """Yields each sample as [(address, symbol, dso)], innermost first."""
    p = subprocess.Popen(["perf", "script", "--no-inline", "-i", data, "-F", "ip,sym,dso"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    cur = []
    for line in p.stdout:
        line = line.strip()
        if not line:
            if cur:
                yield cur
            cur = []
            continue
        m = re.match(r"([0-9a-f]+) (.*?)(?: \(([^()]*)\))?$", line)
        cur.append((int(m[1], 16), m[2], m[3] or ""))
    if cur:
        yield cur


def symbolize(tool, binary, addrs):
    """address -> [(function, file:line)], innermost first"""
    r = subprocess.run([tool, "--obj=" + binary, "--inlines", "--output-style=JSON", "--no-demangle"],
                       input="".join(f"{a:#x}\n" for a in sorted(addrs)), capture_output=True, text=True, check=True)
    res = {}
    for line in r.stdout.splitlines():
        d = json.loads(line)
        res[int(d["Address"], 16)] = [(s["FunctionName"], s["FileName"], s["Line"]) for s in d.get("Symbol", [])]
    return res


def hash_kind(frames):
    """What a hash table is keyed by, from the frames inside the container."""
    for fn, path, _ in frames:
        if re.search(r"SmallPtrSet", path):
            return "pointer set (SmallPtrSet)"
        if re.search(r"FoldingSet|UniquingSet", path):
            return "structural uniquing (FoldingSet, UniquingSet)"
        if re.search(r"StringMap|StringSet", path):
            return "string"
        m = re.match(r"(?:LookupBucketFor|doFind|find|try_emplace|lookupOrInsert\w*|findOrInsert\w*)<(.*)>$", fn) or re.search(r"DenseMapPairI(\w+)|DenseSetPairI(\w+)", fn)
        if m:
            k = next((g for g in m.groups() if g), "")
            if "AnalysisKey" in k:
                return "analysis cache"
            if re.match(r"(const )?llvm::(\w+) \*( const)?$|PK?N4llvm\d+[A-Z]\w*?E", k):
                e = re.search(r"llvm::(\w+) \*|PK?N4llvm\d+([A-Z]\w*?)E", k)
                return "one pointer: " + (e[1] or e[2])
            return "compound or other key"
    return "not resolved"


BUILD = re.compile(r"\d+(\w+?Analysis)3run|(MemorySSA)7(?:OptimizeUses|buildMemorySSA)|(DominatorTreeBase)\w*?11recalculate|(SemiNCAInfo)\w*?(?:CalculateFromScratch|ApplyUpdates|InsertEdge|DeleteEdge)|"
                   r"(LoopInfoBase)\w*?7analyze|(AssumptionCache)13scanFunction|(BlockFrequencyInfoImpl)\w*?9calculate|(BranchProbabilityInfo)9calculate|(LazyCallGraph)\w*?(?:update|switch|insert|build)")
INVALIDATE = re.compile(r"10invalidate|\d+clear\w*Analys")


def short(path):
    m = OWNER.search(path)
    return m[1] if m else "/".join(path.split("/")[-2:])


def main():
    if sys.argv[1] == "record":
        record(*sys.argv[2:])
    tool, binary, *datas = sys.argv[2:]
    samples = [s for d in datas for s in stacks(d)]
    name = binary.split("/")[-1]
    addrs = {ip - BASE - (i > 0) for s in samples for i, (ip, _, dso) in enumerate(s) if dso.endswith(name)}
    sym = symbolize(tool, binary, addrs)

    mech, owner, root, where, by_owner = (collections.Counter() for _ in range(5))
    keys, builds = collections.Counter(), collections.Counter()
    total = outside = 0
    for s in samples:
        frames = []
        for i, (ip, fn, dso) in enumerate(s):
            if dso.endswith(name):
                frames += sym[ip - BASE - (i > 0)] or [(fn, "", 0)]
            else:
                frames.append((fn, "libc", 0))
        if any(IO.search(f[1]) for f in frames):
            outside += 1
            continue
        total += 1
        m = site = None
        for fn, path, line in frames:
            if path == "libc":
                if ALLOC.search(fn):
                    m, site = "allocation", fn
                    break
                if fn != "[unknown]":
                    m = m or "libc: memcpy and others"
                continue
            if NEUTRAL.search(path):
                continue
            m = m or next((n for n, r in MECH if r.search(path)), None)
            if not m:
                m = "dominator tree code" if DOM.search(path) else "other code"
            site = f"{short(path)}:{line} {fn[:60]}"
            break
        m = m or "unresolved"
        mech[m] += 1
        where[m, site] += 1
        if m == "hash table":
            keys[hash_kind(frames)] += 1
        seen = set()
        for fn, _, _ in frames:
            b = BUILD.search(fn)
            if b:
                seen.add(next(g for g in b.groups() if g))
            elif INVALIDATE.search(fn):
                seen.add("(invalidation)")
        for b in seen:
            builds[b] += 1
        builds["(any of these)"] += bool(seen)
        o = next((("dominators" if DOM.search(p) else short(p)) for _, p, _ in frames if DOM.search(p) or re.search(r"/lib/(Analysis|Transforms|IR)/", p)), "unknown")
        owner[o] += 1
        by_owner[o.split("/")[0], m] += 1
        root[next((short(p) for _, p, _ in reversed(frames) if "/lib/Transforms/" in p), "none (analysis manager or truncated stack)")] += 1
    print(f"{total} samples in the pipeline, {outside} outside")
    for title, c, n in (("mechanism", mech, 20), ("owner: innermost .cpp", owner, 40), ("root: outermost file in lib/Transforms", root, 40)):
        print(f"\n{title}")
        for k, v in c.most_common(n):
            print(f"  {v / total * 100:6.2f}%  {k}")
    for title, c in (("hash tables by key", keys), ("building and invalidating analyses, inclusive, overlapping", builds)):
        print(f"\n{title}")
        for k, v in c.most_common(30):
            print(f"  {v / total * 100:6.2f}%  {k}")
    print("\nowner group x mechanism")
    for (o, m), v in by_owner.most_common(30):
        print(f"  {v / total * 100:6.2f}%  {o:12} {m}")
    print("\ntop places of each mechanism")
    for m, _ in mech.most_common():
        print(f" {m}")
        for (_, f), v in [x for x in where.most_common() if x[0][0] == m][:10]:
            print(f"  {v / total * 100:6.2f}%  {f}")


if __name__ == "__main__":
    main()
