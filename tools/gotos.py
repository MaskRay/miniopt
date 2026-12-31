#!/usr/bin/env python3
"""Print a C program with random gotos, which has irreducible loops: csmith has none.

  gotos.py SEED
"""
import random
import sys

r = random.Random(int(sys.argv[1]))
VARS = "abcd"


def expr(names):
    x, y = r.choice(names), r.choice(names + [str(r.choice([0, 1, 2, 3, 7, 8, 100, -1]))])
    return r.choice([f"{x} + {y}", f"{x} - {y}", f"{x} * {y}", f"{x} ^ {y}", f"{x} & {y}", f"{x} >> {r.randrange(5)}",
                     f"{x} < {y} ? {x} : {y}", str(r.randrange(-2, 9))])


def cond(names):
    if r.random() < 0.4:
        return r.choice("pqr")
    x = r.choice(names)
    y = r.choice(names) if r.random() < 0.2 else r.choice([0, 1, 2, 3, 7, 8, 100])
    return f"{x} {r.choice(['==', '!=', '<', '>', '<=', '>='])} {y}"


def body(callees):
    n = r.randrange(2, 16)
    # Few loops leave more to jump threading.
    looping = r.choice([0.1, 0.7])
    names = list(VARS)
    out = []
    for b in range(n):
        out.append(f"L{b}:")
        # A block that does not count its runs only goes down, so all loops end.
        first = 0
        if r.random() < looping:
            out.append("  if (--fuel < 0) return a;")
        else:
            first = b + 1
        for _ in range(r.randrange(4)):
            kind = r.random()
            v = r.choice(names)
            if kind < 0.6:
                out.append(f"  {v} = {expr(names)};")
            elif kind < 0.65:
                out.append(f"  {r.choice('pqr')} = {r.choice(['0', '1', cond(names)])};")
            elif kind < 0.7:
                out.append(f"  m[{v} & 3] = {r.choice(names)};")
            elif kind < 0.8:
                out.append(f"  {v} = m[{r.choice(names)} & 3];")
            elif kind < 0.9 and callees:
                args = ", ".join(r.choice([r.choice(names), str(r.randrange(9))]) for _ in range(2))
                out.append(f"  {v} = {r.choice(callees)}({args});")
            else:
                out.append(f"  sum = sum * 31 + {v};")
        label = lambda: f"L{r.randrange(first, n)}" if first < n and r.random() < 0.9 else "out"
        kind = r.random()
        if kind < 0.15:
            cases = " ".join(f"case {k}: goto {label()};" for k in r.sample(range(8), r.randrange(1, 6)))
            out.append(f"  switch ({r.choice(names)} & 7) {{ {cases} default: goto {label()}; }}")
        elif kind < 0.8:
            out.append(f"  if ({cond(names)}) goto {label()}; else goto {label()};")
        else:
            out.append(f"  goto {label()};")
    return "\n".join(out)


print("#include <stdio.h>\nstatic int fuel = 3000;\nstatic unsigned sum, m[4];")
functions = []
for k in range(r.randrange(2, 7)):
    name = f"f{k}"
    print(f"static unsigned {name}(unsigned a, unsigned b) {{\n  unsigned c = {r.randrange(9)}, d = {r.randrange(9)};")
    print("  _Bool p = a & 1, q = b > 3, r = b & 1;")
    print(body(functions))
    print("out:\n  sum += b + c + d;\n  return a;\n}")
    functions.append(name)
print("int main(void) {")
for _ in range(r.randrange(2, 6)):
    print(f"  fuel = 3000;\n  sum += {r.choice(functions)}({r.randrange(9)}, {r.randrange(9)});")
    print('  printf("%u %u %u %u %u\\n", sum, m[0], m[1], m[2], m[3]);')
print("}")
