#!/usr/bin/env python3
"""Change bits of bitcode files: miniopt may not crash or hang before it leaves
a file to LLVM's reader.

  fuzz-bitcode.py [-j N] [--seeds FIRST:LAST] MINIOPT WORK_DIR INPUT.bc...

Small inputs, such as the tests of LLVM, and a build with AddressSanitizer and
assertions find the most. A file that fails stays as WORK_DIR/SEED.bc. LLVM's
reader has bugs of its own and may take all memory: it is stopped when it starts.
"""
import argparse
import collections
import os
import random
import subprocess
import sys
import threading
from concurrent.futures import ThreadPoolExecutor


def test(a, seed):
    r = random.Random(seed)
    with open(r.choice(a.inputs), "rb") as f:
        data = bytearray(f.read())
    for _ in range(r.choice((1, 1, 2, 4))):
        data[r.randrange(4, len(data))] ^= 1 << r.randrange(8)
    if r.random() < 0.1:
        del data[r.randrange(4, len(data)):]
    path = f"{a.work}/{seed}.bc"
    with open(path, "wb") as f:
        f.write(data)
    p = subprocess.Popen([a.miniopt, "-bisect-limit=0", path, "-o", "/dev/null"],
                         stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    hangs = threading.Event()
    timer = threading.Timer(a.timeout, lambda: (hangs.set(), p.kill()))
    timer.start()
    rejected = any(b": not optimized: " in line for line in p.stderr)
    if rejected:
        p.kill()
    p.stderr.close()
    p.wait()
    timer.cancel()
    if rejected:
        result = "rejected"
    elif p.returncode == 0:
        result = "accepted"
    else:
        return seed, "hang" if hangs.is_set() else "crash"
    os.remove(path)
    return seed, result


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-j", type=int, default=8)
    ap.add_argument("--seeds", default="0:5000")
    ap.add_argument("--timeout", type=float, default=20)
    ap.add_argument("miniopt")
    ap.add_argument("work")
    ap.add_argument("inputs", nargs="+")
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)
    total = collections.Counter()
    with ThreadPoolExecutor(a.j) as ex:
        for seed, result in ex.map(lambda s: test(a, s), range(*map(int, a.seeds.split(":")))):
            total[result] += 1
            if result in ("crash", "hang"):
                print(result.upper(), f"{a.work}/{seed}.bc")
    print(dict(total))
    return bool(total["crash"] or total["hang"])


if __name__ == "__main__":
    sys.exit(main())
