#!/usr/bin/env python3
"""Edit the text form of an LLVM pass pipeline.

  pipeline.py count  FILE            number of occurrences of each pass
  pipeline.py remove FILE NAME...    the pipeline without these passes
  pipeline.py keep   FILE NAME...    the pipeline with only these passes

A pipeline is a tree: 'name<params>(children)'. Adaptors that become empty are
removed. 'require<...>' and 'invalidate<...>' are named with their parameter.
"""
import collections
import re
import sys

ADAPTORS = {"module", "cgscc", "function", "loop", "loop-mssa", "devirt", "machine-function"}


def parse(text):
    pos = 0

    def seq():
        nonlocal pos
        out = []
        while pos < len(text) and text[pos] != ")":
            if text[pos] == ",":
                pos += 1
                continue
            start = pos
            depth = 0
            while pos < len(text) and (depth or text[pos] not in ",()"):
                depth += {"<": 1, ">": -1}.get(text[pos], 0)
                pos += 1
            name, kids = text[start:pos], None
            if pos < len(text) and text[pos] == "(":
                pos += 1
                kids = seq()
                assert text[pos] == ")"
                pos += 1
            out.append((name, kids))
        return out

    tree = seq()
    assert pos == len(text), text[pos:pos + 40]
    return tree


def base(name):
    return name if name.startswith(("require<", "invalidate<")) else re.sub(r"<.*", "", name)


def unparse(tree):
    return ",".join(n if k is None else f"{n}({unparse(k)})" for n, k in tree)


def select(tree, pred):
    out = []
    for name, kids in tree:
        if kids is not None:
            kids = select(kids, pred)
            if kids:
                out.append((name, kids))
        elif pred(base(name)):
            out.append((name, None))
    return out


def names(tree):
    c = collections.Counter()
    for name, kids in tree:
        if kids is None:
            c[base(name)] += 1
        else:
            c += names(kids)
    return c


def main():
    cmd, path, *args = sys.argv[1:]
    tree = parse(open(path).read().strip())
    known = names(tree)
    for a in args:
        if a not in known:
            sys.exit(f"no pass '{a}' in {path}")
    if cmd == "count":
        for n, k in sorted(known.items(), key=lambda x: (-x[1], x[0])):
            print(k, n)
    elif cmd == "remove":
        print(unparse(select(tree, lambda n: n not in args)))
    elif cmd == "keep":
        print(unparse(select(tree, lambda n: n in args)))
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
