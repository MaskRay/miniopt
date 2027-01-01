#!/usr/bin/env python3
"""Run passes on random functions and check the output with alive-tv.

  fuzz-alive.py [-j N] [--passes PASSES] [--functions N]
                [--loops | --calls] LLVM_BIN ALIVE_TV MINIOPT WORK FIRST LAST
  fuzz-alive.py [--loops | --calls] --print SEED

The functions have branches, loops, phis, memory and calls. An operand is any
value that dominates it; expressions come again with other flags, and accesses
of the same address. Without --passes, a seed picks up to three passes, or all.
With --loops, a function is one loop for loop-vectorize, and "vectors" counts
those that got some. With --calls, functions call others, and the output of the
inliner is compared with copies of the text. Keeps a bad module, the output, and what alive-tv says as WORK/SEED.*.

alive-tv unrolls loops, and is wrong about some values that are used after a
loop: both sides get LCSSA form first. It is also wrong if a dead call goes away
before a call that may not return, so a function has only one of these kinds.
"""
import argparse
import collections
import os
import random
import re
import subprocess
from concurrent.futures import ThreadPoolExecutor

PASSES = ("sroa simplifycfg tail-recursion loop-rotate loop-unroll instcombine expand-strcmp jump-threading gvn licm "
          "register-promotion indvar-widen").split()
ALL = ("sroa,simplifycfg,tail-recursion,loop-rotate,loop-unroll,sroa,instcombine,expand-strcmp,jump-threading,gvn,licm,"
       "register-promotion,indvar-widen,simplifycfg,loop-vectorize,simplifycfg")
PREDICATES = "eq ne ugt uge ult ule sgt sge slt sle".split()
HEADER = """@g = global [4 x i32] zeroinitializer, align 16
@c = internal constant [4 x i8] c"\\01\\02\\03\\04", align 4
@a = global [160 x i8] zeroinitializer, align 16
declare void @writes(ptr)
declare void @unknown()
declare i32 @reads(ptr) memory(read) nounwind willreturn
declare i32 @pure(i32) memory(none) nounwind willreturn
declare i32 @may_stop(i32) memory(none) nounwind
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
"""


class Function:
    def __init__(self, r, name, callees=()):
        self.r = r
        self.name = name
        self.callees = callees
        self.count = 0
        self.width = r.choice([8, 8, 32, 32, 64])
        self.types = [f"i{self.width}"] * 3 + [f"i{r.choice([8, 16, 32])}", "i1"]
        self.memory = r.choice([0, 0.3, 0.5, 0.6])
        self.calls = r.choice([0, 0, 0.1])
        self.clobbers = r.random() < 0.5
        # All accesses are near each other.
        self.is_dense = r.random() < 0.2
        self.args = [(f"i{self.width}", "%x"), (f"i{self.width}", "%y"), (r.choice(["i8", "i16", "i32"]), "%z"),
                     ("i1", "%c"), ("ptr", "%p"), ("ptr", "%q")]
        # The counter of a loop, its start, step and bound.
        self.counter = None
        kind = r.random()
        if kind < 0.4:
            self.make_counted_loop()
        elif kind < 0.6:
            self.make_branches()
        else:
            self.make_blocks()
        self.find_dominators()
        self.fill()

    def make_counted_loop(self):
        # 0: entry, 1: header, 2 and 3: optional diamond and latch, last: exit.
        shape = self.r.random()
        if shape < 0.5:
            self.succs = [[1], [1, 2], []]
            self.latch = 1
        elif shape < 0.8:
            self.succs = [[1], [2, 3], [3], [1, 4], []]
            self.latch = 3
        else:
            self.succs = [[1], [2, 4], [3], [1], []]
            self.latch = 3
        self.counter = self.r.choice(["i8", "i32", "i32", "i64"])
        # Also where the counter wraps.
        limit = 1 << (int(self.counter[1:]) - 1)
        self.start = self.r.choice([0, 0, 0, 1, -2, limit - 2, None])

    def make_branches(self):
        # Each splits at b and joins at b + 2 or b + 3.
        self.succs = []
        for _ in range(self.r.randrange(1, 4)):
            b = len(self.succs)
            if self.r.random() < 0.6:
                self.succs += [self.r.choice([[b + 1, b + 2], [b + 2, b + 1]]), [b + 2]]
            else:
                self.succs += [[b + 1, b + 2], [b + 3], [b + 3]]
        self.succs.append([])

    def make_blocks(self):
        r = self.r
        n = r.randrange(2, 8)
        has_loops = r.random() < 0.6
        self.succs = []
        for b in range(n):
            first = 1 if has_loops and r.random() < 0.4 else b + 1
            if b + 1 == n or (b and r.random() < 0.1):
                self.succs.append([])
            elif (kind := r.random()) < 0.3:
                self.succs.append([r.randrange(b + 1, n)])
            else:
                self.succs.append([r.randrange(first, n) for _ in range(2 if kind < 0.93 else r.randrange(3, 5))])

    def find_dominators(self):
        order, seen = [], set()

        def walk(b):
            seen.add(b)
            for s in self.succs[b]:
                if s not in seen:
                    walk(s)
            order.append(b)

        walk(0)
        self.order = order[::-1]
        self.preds = {b: [] for b in self.order}
        for b in self.order:
            for s in self.succs[b]:
                self.preds[s].append(b)
        dominators = {b: set(self.order) for b in self.order}
        dominators[0] = {0}
        changed = True
        while changed:
            changed = False
            for b in self.order[1:]:
                new = set.intersection(*(dominators[p] for p in self.preds[b])) | {b}
                changed |= new != dominators[b]
                dominators[b] = new
        # From the entry to the block.
        self.dominators = {b: sorted(d, key=lambda x: len(dominators[x])) for b, d in dominators.items()}

    def constant(self, type):
        r = self.r
        if type == "i1":
            return r.choice(["true", "false"])
        if type == "ptr":
            return r.choice(["@g", "@g", "null"])
        w = int(type[1:])
        x = r.choice([0, 1, 1, 2, 3, 4, 7, 8, -1, -1, -2, 1 << (w - 1), (1 << (w - 1)) - 1, 1 << r.randrange(w),
                      r.randrange(256)]) & ((1 << w) - 1)
        return str(self.wrap(x, type))

    @staticmethod
    def wrap(x, type):
        half = 1 << (int(type[1:]) - 1)
        return (x + half) % (2 * half) - half

    def available(self, b, type):
        return [v for d in self.dominators[b] for t, v in self.values[d] if t == type]

    def value(self, b, type, constants=0.25):
        r = self.r
        if r.random() < constants:
            return self.constant(type)
        if known := self.available(b, type):
            return r.choice(known[-4:] if r.random() < 0.7 else known)
        if type == "i1" or type == "ptr":
            return self.constant(type)
        other = r.choice([t for t in self.types if t != "i1"] + ["i32"])
        known = self.available(b, other)
        if other == type or not known:
            return self.constant(type)
        kind = "trunc" if int(other[1:]) > int(type[1:]) else r.choice(["zext", "sext"])
        return self.add(b, type, f"{kind} {other} {r.choice(known[-4:])} to {type}")

    def add(self, b, type, text):
        self.count += 1
        v = f"%v{self.count}"
        self.body[b].append(f"{v} = {text}")
        self.values[b].append((type, v))
        return v

    def flags(self, opcode):
        if self.r.random() < 0.5:
            return ""
        return self.r.choice({"add": [" nsw", " nuw", " nuw nsw"], "sub": [" nsw", " nuw"], "mul": [" nsw", " nuw"],
                              "shl": [" nsw", " nuw"], "or": [" disjoint"], "udiv": [" exact"], "lshr": [" exact"],
                              "ashr": [" exact"], "icmp": [" samesign"], "getelementptr": [" inbounds", " nuw", " nusw"]
                              }.get(opcode, [""]))

    # opcode, the text after the flags, the type of the result
    def emit(self, b, opcode, rest, type):
        self.expressions[b].append((opcode, rest, type))
        return self.add(b, type, f"{opcode}{self.flags(opcode)} {rest}")

    def address(self, b):
        r = self.r
        if r.random() < 0.6:
            return self.value(b, "ptr", 0.15)
        base = self.value(b, "ptr", 0.15)
        if r.random() < 0.7:
            return self.emit(b, "getelementptr", f"i8, ptr {base}, i64 {r.choice([0, 1, 2, 4, 4, 8, 12, -4])}", "ptr")
        index = self.value(b, "i64", 0)
        if index[0] == "%" and r.random() < 0.7:
            index = self.emit(b, "and", f"i64 {index}, {r.choice([1, 3])}", "i64")
        return self.emit(b, "getelementptr", f"{r.choice(['i8', 'i32'])}, ptr {base}, i64 {index}", "ptr")

    def access(self, b):
        r = self.r
        kind = r.random()
        known = [a for d in self.dominators[b] for a in self.accesses[d]]
        if self.is_dense:
            address = self.emit(b, "getelementptr", f"i8, ptr %p, i64 {r.randrange(7)}", "ptr")
            type = r.choice(["i8", "i16", "i32"])
        elif known and r.random() < 0.4:
            address, type = r.choice(known)
            if r.random() < 0.3:
                # May overlap the known access in part.
                address = self.emit(b, "getelementptr", f"i8, ptr {address}, i64 {r.choice([1, 2, 3, 4, -1, -2])}", "ptr")
                type = r.choice([type, "i8", "i16"])
        else:
            address = self.address(b)
            type = r.choice([f"i{self.width}", f"i{self.width}", self.types[3], "i8", "i32"])
            self.accesses[b].append((address, type))
        align = r.choice([1, 1, 4])
        if kind < 0.5:
            facts = r.choice(["", "", "", ", !noundef !0", ", !range !1" if type == "i8" else ""])
            self.add(b, type, f"load {type}, ptr {address}, align {align}{facts}")
        elif kind < 0.92:
            self.body[b].append(f"store {type} {self.value(b, type)}, ptr {address}, align {align}")
        elif kind < 0.96:
            self.body[b].append(f"call void @llvm.memset.p0.i64(ptr align 1 {address}, i8 {self.value(b, 'i8')}, "
                                f"i64 {r.choice([1, 4, 8])}, i1 false)")
        else:
            self.body[b].append(f"call void @llvm.memcpy.p0.p0.i64(ptr align 1 {address}, ptr align 1 @c, "
                                f"i64 {r.choice([1, 2, 4])}, i1 false)")

    def call(self, b):
        r = self.r
        if self.clobbers:
            self.body[b].append(r.choice([f"call void @writes(ptr {self.address(b)})", "call void @unknown()"]))
        elif r.random() < 0.3:
            self.add(b, "i32", f"call i32 @reads(ptr {self.address(b)})")
        else:
            self.add(b, "i32", f"call i32 @{r.choice(['pure', 'may_stop'])}(i32 {self.value(b, 'i32')})")

    def operation(self, b):
        r = self.r
        if self.callees and r.random() < 0.15:
            callee = r.choice(self.callees)
            args = ", ".join(f"{t} {self.value(b, t)}" for t, _ in callee.args)
            return self.add(b, f"i{callee.width}", f"call i{callee.width} @{callee.name}({args})")
        kind = r.random()
        if kind < self.memory:
            return self.access(b)
        if r.random() < self.calls:
            return self.call(b)
        known = [e for d in self.dominators[b] for e in self.expressions[d]]
        if known and r.random() < 0.25:
            return self.emit(b, *r.choice(known))
        type = r.choice(self.types[:4])
        w, kind = int(type[1:]), r.random()
        if kind < 0.55:
            opcode = r.choice(["add", "add", "sub", "and", "or", "xor", "shl", "lshr", "ashr"] +
                              (["mul", "udiv", "sdiv", "srem"] if w == 8 else []))
            x, y = self.value(b, type, 0.05), self.value(b, type, 0.5)
            if opcode in ("shl", "lshr", "ashr") and r.random() < 0.8:
                y = r.randrange(1, w)
            elif opcode in ("udiv", "sdiv", "srem") and r.random() < 0.7:
                y = r.choice([2, 3, 8])
            self.emit(b, opcode, f"{type} {x}, {y}", type)
        elif kind < 0.75:
            self.compare(b, type)
        elif kind < 0.83:
            x, y = self.value(b, type), self.value(b, type)
            self.emit(b, "select", f"i1 {self.value(b, 'i1', 0)}, {type} {x}, {type} {y}", type)
        elif kind < 0.87:
            self.add(b, type, f"freeze {type} {self.value(b, type, 0)}")
        elif kind < 0.93:
            x, y = self.value(b, "i1", 0), self.compare(b, type)
            self.emit(b, r.choice(["and", "or", "xor"]), f"i1 {x}, {y}", "i1")
        else:
            x, y = self.value(b, "ptr"), self.value(b, "ptr")
            x = self.emit(b, "select", f"i1 {self.value(b, 'i1', 0)}, ptr {x}, ptr {y}", "ptr")
            if r.random() < 0.7:
                self.emit(b, "icmp", f"{r.choice(['eq', 'ne'])} ptr {x}, null", "i1")

    def compare(self, b, type):
        r = self.r
        x, y = self.value(b, type, 0), self.value(b, type, 0.6)
        known = [c[1:] for d in self.dominators[b] for c in self.compared[d] if c[0] == type]
        if known and r.random() < 0.6:
            x, y = r.choice(known)
            if y[0] != "%":
                y = self.wrap(int(y) + r.choice([-1, 0, 0, 1]), type)
        self.compared[b].append((type, x, str(y)))
        return self.emit(b, "icmp", f"{r.choice(PREDICATES)} {type} {x}, {y}", "i1")

    def count_iterations(self, b):
        """In the latch: the next value of the counter, and whether to go on."""
        r, type = self.r, self.counter
        step = r.choice([1, 1, 1, 2, 3, -1])
        # A pass looks at the flags; wrong ones are poison.
        flags = r.choice(["", " nsw", " nuw nsw", " nuw"]) if step > 0 else r.choice(["", " nsw"])
        self.body[b].append(f"%i.next = add{flags} {type} %i, {step}")
        self.values[b].append((type, "%i.next"))
        near = self.wrap((self.start or 0) + step * r.randrange(1, 6), type)
        bound = r.choice([str(near), str(near), "%n", self.value(b, type)])
        predicate = r.choice(PREDICATES[1:])
        self.body[b].append(f"%go = icmp {predicate} {type} {r.choice(['%i', '%i.next', '%i.next'])}, {bound}")
        self.values[b].append(("i1", "%go"))
        return "%go"

    def use_counter(self, b):
        r = self.r
        index = "%i"
        if self.counter != "i64":
            index = self.emit(b, r.choice(["sext", "zext"]), f"{self.counter} %i to i64", "i64")
        size = r.choice(["i8", "i32", f"i{self.width}"])
        address = self.add(b, "ptr", f"getelementptr{r.choice(['', ' inbounds'])} {size}, ptr "
                                     f"{r.choice(['%p', '%q', '@g'])}, i64 {index}")
        if r.random() < 0.5:
            self.add(b, size, f"load {size}, ptr {address}, align 1")
        else:
            self.body[b].append(f"store {size} {self.value(b, size, 0.1)}, ptr {address}, align 1")

    def fill(self):
        r = self.r
        self.values = {b: [] for b in self.order}
        self.body = {b: [] for b in self.order}
        self.expressions = {b: [] for b in self.order}
        self.accesses = {b: [] for b in self.order}
        self.compared = {b: [] for b in self.order}
        self.phis = {b: [] for b in self.order}
        self.values[0] = list(self.args)
        if r.random() < 0.5:
            self.values[0].append(("ptr", "%s"))
            self.body[0].append("%s = alloca [16 x i8], align 8")
            if r.random() < 0.7:
                self.body[0].append("store i64 0, ptr %s, align 8")
        if self.counter:
            narrow = self.add(0, f"i{self.width}", f"and i{self.width} %y, {r.choice([1, 3])}")
            w = int(self.counter[1:])
            kind = "trunc" if self.width > w else "zext"
            self.body[0].append(f"%n = {kind} i{self.width} {narrow} to {self.counter}" if self.width != w else
                                f"%n = add {self.counter} {narrow}, 0")
            self.values[0].append((self.counter, "%n"))
        for b in self.order:
            for i in range(r.randrange(4) if self.preds[b] else 0):
                type = r.choice(self.types + ["ptr"])
                self.phis[b].append((type, f"%p{b}.{i}"))
                self.values[b].append((type, f"%p{b}.{i}"))
            is_header = self.counter and b == 1
            if is_header:
                self.values[b].append((self.counter, "%i"))
            for _ in range(r.randrange(5)):
                if self.counter and 1 <= b <= self.latch and r.random() < 0.4:
                    self.use_counter(b)
                else:
                    self.operation(b)
            self.terminate(b)

    def terminate(self, b):
        r, succs, type = self.r, self.succs[b], f"i{self.width}"
        go = self.count_iterations(b) if self.counter and b == self.latch else None
        if not succs:
            x, y = self.value(b, type, 0), self.value(b, type, 0)
            if r.random() < 0.6:
                x = self.add(b, type, f"xor {type} {x}, {y}")
            text = f"ret {type} {x}"
        elif len(succs) == 1:
            text = f"br label %b{succs[0]}"
        elif len(succs) == 2:
            cond = go or (self.compare(b, type) if r.random() < 0.5 else self.value(b, "i1", 0.02))
            text = f"br i1 {cond}, label %b{succs[0]}, label %b{succs[1]}"
        else:
            cases = " ".join(f"{type} {i}, label %b{s}" for i, s in enumerate(succs[1:]))
            text = f"switch {type} {self.value(b, type, 0)}, label %b{succs[0]} [ {cases} ]"
        self.body[b].append(text)

    def __str__(self):
        r = self.r
        attributes = [r.choice(["", "", " dereferenceable(16) align 4"]) if t == "ptr" else "" for t, _ in self.args]
        args = ", ".join(f"{t}{a} {v}" for (t, v), a in zip(self.args, attributes))
        out = [f"define i{self.width} @{self.name}({args}) alwaysinline {{"]
        for b in self.order:
            out.append(f"b{b}:")
            if self.counter and b == 1:
                start = "%n" if self.start is None else self.start
                ways = ", ".join(f"[ {'%i.next' if p else start}, %b{p} ]" for p in self.preds[b])
                out.append(f"  %i = phi {self.counter} {ways}")
            for type, v in self.phis[b]:
                # Two edges from one block have to agree.
                chosen = {p: self.phi_operand(p, type) for p in self.preds[b]}
                out.append(f"  {v} = phi {type} " + ", ".join(f"[ {chosen[p]}, %b{p} ]" for p in self.preds[b]))
            out += ["  " + line for line in self.body[b]]
        return "\n".join(out + ["}"])

    def phi_operand(self, p, type):
        # Most often of the predecessor itself, so that its work is not dead.
        known = [v for t, v in self.values[p] if t == type] if self.r.random() < 0.6 else []
        known = known or self.available(p, type)
        return self.r.choice(known[-5:]) if known and self.r.random() < 0.8 else self.constant(type)


class Loop:
    """One block that loop-vectorize may accept, run about as often as two vectors have lanes."""

    def __init__(self, r, name):
        self.r = r
        self.name = name
        self.count = 0
        self.body = []
        self.element = r.choice(["i64", "i64", "i32", "i32", "i16"])
        self.wider = r.choice([t for t in ("i16", "i32", "i64") if int(t[1:]) >= int(self.element[1:])])
        self.known = {"i1": ["%c"], "i16": [], "i32": [], "i64": []}
        self.phis = []
        self.entry = []
        self.wide = None
        # Of the ones that are needed after the loop.
        self.outs = []
        self.make_counter()
        self.bases = r.choice([["%p"], ["%p", "@a"], ["%p", "@a"], ["%p", "%q"], ["%p", "%p", "%q"]])
        for _ in range(r.choice([0, 0, 1, 1, 2])):
            type = r.choice([self.element, self.element, self.wider])
            self.phis.append((type, f"%r{len(self.phis)}", r.choice(["%x", "0", "-1", "3"])))
        for _ in range(r.randrange(1, 3)):
            self.load(r.choice([self.element, self.element, self.wider]))
        for _ in range(r.randrange(4)):
            self.compute(r.choice([self.element, self.wider]))
        for _ in range(r.choice([0, 1, 1, 2]) if self.phis else r.choice([1, 1, 2])):
            type = r.choice([self.element, self.element, self.wider])
            address = self.address(type)
            self.body.append(f"store {type} {self.value(type)}, ptr {address}, align {r.choice([1, 2])}")
            if r.random() < 0.3:
                self.load(type)
        for type, phi, _ in self.phis:
            self.reduce(type, phi)
        if r.random() < 0.3:
            type = r.choice([t for t in ("i16", "i32", "i64") if self.known[t]])
            self.outs.append((type, r.choice(self.known[type])))

    def add(self, type, text):
        self.count += 1
        v = f"%v{self.count}"
        self.body.append(f"{v} = {text}")
        self.known.setdefault(type, []).append(v)
        return v

    def make_counter(self):
        r = self.r
        lanes = 256 // int(self.element[1:])
        trips = min(r.choice([lanes // 2, lanes, lanes, lanes + 1, lanes + 2]), 10)
        if r.random() < 0.15:
            size = int(self.element[1:]) // 8
            self.counter, self.start, self.step = "ptr", "%p", 1
            self.next = f"getelementptr inbounds i8, ptr %i, i64 {size}"
            self.entry.append(f"%end = getelementptr inbounds i8, ptr %p, i64 {size * trips}")
            self.test = f"icmp {r.choice(['ne', 'ne', 'ult'])} ptr %i.next, %end"
            return
        self.counter = type = r.choice(["i64", "i64", "i32", "i16"])
        half = 1 << (int(type[1:]) - 1)
        self.step = step = r.choice([1, 1, 1, 1, -1, -1, 2, 3, -2])
        self.start = start = r.choice([0, 0, 0, 1, -3, 20, half - 4, half - trips * abs(step)])
        flags = r.choice(["", "", " nsw", " nuw"]) if step > 0 else r.choice(["", " nsw"])
        self.next = f"add{flags} {type} %i, {step}"
        tested = r.choice(["%i", "%i.next", "%i.next"])
        bound = start + step * (trips - (tested == "%i")) + r.choice([0, 0, 0, 0, 1, -1])
        predicate = r.choice(["ne", "ne", *(["ult", "slt", "ule", "sle"] if step > 0 else ["ugt", "sgt", "uge", "sge"])])
        bound = Function.wrap(bound, type)
        if r.random() < 0.4:
            # A few more or fewer.
            self.entry.append(f"%few = and i64 %n, {r.choice([1, 3])}")
            narrow = "%few"
            if type != "i64":
                self.entry.append(f"%narrow = trunc i64 %few to {type}")
                narrow = "%narrow"
            self.entry.append(f"%end = {r.choice(['add', 'sub'])} {type} {bound}, {narrow}")
            bound = "%end"
        self.test = f"icmp {predicate} {type} {tested}, {bound}"
        if type != "i64":
            # What indvar-widen leaves: addresses use a wide counter.
            self.wide = (r.choice([0, 0, 1, 20]), step)
            self.known["i64"].append("%j")
            self.known[type].append("%i")
            if tested == "%i" and r.random() < 0.5:
                self.wide = (start, step)
                self.test = f"icmp {predicate} {type} %t, {bound}"

    def index(self):
        return "%i" if self.counter == "i64" else "%j"

    def address(self, type):
        r = self.r
        if self.counter == "ptr":
            if r.random() < 0.6:
                return "%i"
            return self.add("ptr", f"getelementptr i8, ptr %i, i64 {r.choice([-8, -4, 2, 4, 8, 16])}")
        index, kind = self.index(), r.random()
        if kind < 0.3:
            index = self.add("i64", f"add i64 {index}, {r.choice([-9, -5, -4, -3, -2, -1, 1, 2, 3, 4, 5, 8])}")
        elif kind < 0.4:
            index = self.add("i64", f"mul i64 {index}, {r.choice([2, 3, -1])}")
        elif kind < 0.45:
            index = self.add("i64", f"sub i64 9, {index}")
        elif kind < 0.5:
            index = self.add("i64", f"add i64 {index}, %n")
        flags = r.choice(["", "", " inbounds", " nusw"])
        return self.add("ptr", f"getelementptr{flags} {type}, ptr {r.choice(self.bases)}, i64 {index}")

    def load(self, type):
        self.loaded = self.add(type, f"load {type}, ptr {self.address(type)}, align {self.r.choice([1, 2])}")

    def value(self, type):
        r = self.r
        if r.random() < 0.15:
            return str(r.choice([0, 1, 2, 7, -1, 100]))
        if known := self.known[type]:
            return r.choice(known[-5:])
        other = r.choice([t for t in ("i16", "i32", "i64") if self.known[t]])
        kind = "trunc" if int(other[1:]) > int(type[1:]) else r.choice(["zext", "sext"])
        return self.add(type, f"{kind} {other} {r.choice(self.known[other])} to {type}")

    def compute(self, type):
        r = self.r
        x, y, kind = self.value(type), self.value(type), r.random()
        if kind < 0.6:
            opcode = r.choice(["add", "add", "sub", "and", "or", "xor", "shl", "lshr", "ashr"])
            if "sh" in opcode:
                y = r.randrange(int(type[1:]))
            flags = r.choice(["", "", " nsw", " nuw"]) if opcode in ("add", "sub") else ""
            return self.add(type, f"{opcode}{flags} {type} {x}, {y}")
        c = "%c" if kind < 0.65 else self.add("i1", f"icmp {r.choice(PREDICATES)} {type} {x}, {y}")
        return self.add(type, f"select i1 {c}, {type} {self.value(type)}, {type} {self.value(type)}")

    def reduce(self, type, phi):
        r = self.r
        x, kind = self.value(type), r.random()
        if kind < 0.35:
            left, right = r.choice([(phi, x), (x, phi)])
            c = self.add("i1", f"icmp {r.choice(PREDICATES[2:])} {type} {left}, {right}")
            left, right = r.choice([(phi, x), (x, phi)])
            v = self.add(type, f"select i1 {c}, {type} {left}, {type} {right}")
        else:
            opcode = r.choice(["add", "add", "sub", "xor", "and", "or"])
            flags = r.choice(["", "", " nsw", " nuw"]) if opcode in ("add", "sub") else ""
            left, right = (phi, x) if r.random() < 0.8 else (x, phi)
            if r.random() < 0.3:
                c = self.add("i1", f"icmp {r.choice(PREDICATES)} {type} {x}, {self.value(type)}")
                w = self.add(type, f"{opcode}{flags} {type} {left}, {right}")
                v = self.add(type, f"select i1 {c}, {type} {w}, {type} {phi}")
            else:
                v = self.add(type, f"{opcode}{flags} {type} {left}, {right}")
        self.known[type] = [w for w in self.known[type] if w != v] or ["%x." + type]
        self.outs.append((type, v))
        self.body.append(f"; {phi} = {v}")

    def __str__(self):
        r = self.r
        nexts = dict(re.findall(r"^; (%r\d) = (%v\d+)$", "\n".join(self.body), re.M))
        out = [f"define i64 @{self.name}(ptr %p, ptr %q, i64 %x.i64, i32 %x.i32, i16 %x.i16, i64 %n, i1 %c) {{",
               "entry:", *self.entry, "br label %loop", "loop:",
               f"%i = phi {self.counter} [ {self.start}, %entry ], [ %i.next, %loop ]"]
        for type, phi, start in self.phis:
            out.append(f"{phi} = phi {type} [ {start + '.' + type if start == '%x' else start}, %entry ], "
                       f"[ {nexts[phi]}, %loop ]")
        if self.wide:
            out.insert(out.index("loop:") + 1, f"%j = phi i64 [ {self.wide[0]}, %entry ], [ %j.next, %loop ]")
            self.body += [f"%t = trunc i64 %j to {self.counter}", f"%j.next = add i64 %j, {self.wide[1]}"]
        out += self.body + [f"%i.next = {self.next}", f"%go = {self.test}", "br i1 %go, label %loop, label %exit", "exit:"]
        if self.counter != "ptr" and r.random() < 0.3:
            self.outs.append((self.counter, r.choice(["%i", "%i.next"])))
        result = "0"
        for k, (type, v) in enumerate(self.outs):
            if type != "i64":
                out.append(f"%o{k} = zext {type} {v} to i64")
                v = f"%o{k}"
            out.append(f"%s{k} = xor i64 {result}, {v}")
            result = f"%s{k}"
        return "\n".join(out + [f"ret i64 {result}", "}"])


def paste_callees(caller, callees):
    """Replaces the calls by copies of the callees, simplifying nothing: LLVM's inliner does."""
    out, slots, ends, label, count = [], [], {}, None, 0
    for line in caller.split("\n"):
        if m := re.match(r"(b\d+):$", line):
            label = m[1]
        m = re.match(r"  (%\S+) = call (i\d+) @(f\d+)\((.*)\)$", line)
        if not m:
            out.append(line)
            continue
        prefix = f"c{count}."
        count += 1
        ends[label] = prefix + "end"
        head, *body = callees[m[3]].split("\n")
        parameters = re.findall(r"(%\w+)[,)]", head)
        values = dict(zip(parameters, [x.split(" ", 1)[1] for x in m[4].split(", ")]))
        rename = lambda v: values.get(v[0], "%" + prefix + v[0][1:])
        returns = []
        out.append(f"  br label %{prefix}b0")
        for x in body[:-1]:
            if x.endswith(":"):
                at = x = prefix + x
            x = re.sub(r"%[\w.]+", rename, x)
            if " = alloca " in x:
                slots.append(x)
            elif x.startswith("  ret "):
                returns.append(f"[ {x.split(' ')[-1]}, %{at[:-1]} ]")
                out.append(f"  br label %{prefix}end")
            else:
                out.append(x)
        out += [prefix + "end:", f"  {m[1]} = phi {m[2]} {', '.join(returns)}" if returns else
                f"  {m[1]} = freeze {m[2]} poison"]
    # The second label of a phi entry is where the block ends now.
    out = [re.sub(r", %(b\d+) \]", lambda m: f", %{ends.get(m[1], m[1])} ]", x) if " = phi " in x else x for x in out]
    return "\n".join(out[:2] + slots + out[2:])


def generate(seed, a, paste=False):
    r = random.Random(seed)
    functions = []
    for i in range(a.functions):
        if a.loops:
            functions.append(Loop(r, f"f{i}"))
        else:
            # Those that may have calls call one that has none.
            functions.append(Function(r, f"f{i}", functions[::2] if a.calls and i % 2 else ()))
    texts = {f.name: str(f) for f in functions}
    if paste:
        texts = {name: paste_callees(text, texts) for name, text in texts.items()}
    return HEADER + "\n".join(texts.values()) + "\n!0 = !{}\n!1 = !{i8 0, i8 7}\n"


def pick_passes(seed):
    r = random.Random(-seed)
    return ALL if r.random() < 0.2 else ",".join(r.choice(PASSES) for _ in range(r.choice([1, 1, 2, 3])))


def run(timeout, *args):
    return subprocess.run(["timeout", str(timeout), "bash", "-c", 'ulimit -v 8000000; exec "$@"', "-", *args],
                          capture_output=True, text=True)


def check(a, seed):
    path, passes = f"{a.work}/{seed}", a.passes or pick_passes(seed)
    with open(path + ".ll", "w") as f:
        f.write(generate(seed, a))
    files = [path + s for s in (".ll", ".out.ll", ".src.ll", ".tgt.ll")]
    p = run(20, a.miniopt, "-verify", "-passes=" + passes, "-S", files[0], "-o", files[1])
    if p.returncode:
        return passes, collections.Counter(crashed=1), p.stderr[-300:].replace("\n", " ")
    if a.calls:
        with open(files[0], "w") as f:
            f.write(generate(seed, a, paste=True))
    for before, after in ((files[0], files[2]), (files[1], files[3])):
        p = run(20, a.llvm + "/opt", "-passes=loop-simplify,lcssa", "-S", before, "-o", after)
        if p.returncode:
            return passes, collections.Counter(invalid=1), p.stderr[-300:].replace("\n", " ")
    p = run(280, a.alive_tv, "--smt-to=3000", "--disable-undef-input", f"--src-unroll={a.unroll}", f"--tgt-unroll={a.unroll}", *files[2:])
    n = collections.Counter(correct=p.stdout.count("seems to be correct"), wrong=p.stdout.count("doesn't verify"),
                            stopped=p.returncode == 124)
    if a.loops:
        with open(files[1]) as f:
            n["vectors"] = sum(bool(re.search(r"<\d+ x i", x)) for x in f.read().split("\ndefine ")[1:])
        n["correct vectors"] = sum("seems to be correct" in x and bool(re.search(r"<\d+ x i", x))
                                   for x in p.stdout.split("\n--------"))
    for e in re.findall(r"^ERROR: (Timeout|The source program doesn't|Unsupported|Could not|SMT)", p.stdout, re.M):
        n[e] += 1
    first = ""
    if n["wrong"]:
        with open(path + ".txt", "w") as f:
            f.write(p.stdout)
        i = p.stdout.index("doesn't verify")
        first = re.findall(r"^define .*?(@\w+)\(", p.stdout[:i], re.M)[-1] + ": " + re.search("ERROR: .*", p.stdout[i:])[0]
    for f in files if not n["wrong"] else files[2:]:
        os.unlink(f)
    return passes, n, first


def main():
    p = argparse.ArgumentParser(formatter_class=argparse.RawDescriptionHelpFormatter, description=__doc__)
    p.add_argument("-j", type=int, default=8)
    p.add_argument("--passes")
    p.add_argument("--functions", type=int, default=12)
    p.add_argument("--loops", action="store_true")
    p.add_argument("--calls", action="store_true")
    p.add_argument("--print", type=int, metavar="SEED")
    p.add_argument("llvm", nargs="?")
    p.add_argument("alive_tv", nargs="?")
    p.add_argument("miniopt", nargs="?")
    p.add_argument("work", nargs="?")
    p.add_argument("first", type=int, nargs="?")
    p.add_argument("last", type=int, nargs="?")
    a = p.parse_args()
    a.unroll = 12 if a.loops else 5
    if a.loops or a.calls:
        a.passes = a.passes or ("loop-vectorize" if a.loops else "inline")
    if a.print is not None:
        print(generate(a.print, a), end="")
        return
    os.makedirs(a.work, exist_ok=True)
    total = collections.Counter()
    seeds = range(a.first, a.last + 1)
    with ThreadPoolExecutor(a.j) as pool:
        for seed, (passes, n, first) in zip(seeds, pool.map(lambda s: check(a, s), seeds)):
            total += n
            if first:
                print(f"{seed}: {passes}: {first}", flush=True)
    print(dict(total))


main()
