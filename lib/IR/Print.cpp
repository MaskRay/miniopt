//===- Print.cpp - Text of a function, for debugging ----------------------===//
#include "IR/IR.h"

namespace miniopt {
static std::string str(OpId op) { return op == OpId::None ? "%none" : "%" + std::to_string(uint32_t(op)); }

std::string print(const Func &f) {
  std::string s;
  auto print_op = [&](OpId op) {
    const Op &def = f[op];
    s += "  " + str(op) + " = " + getName(def.opc) + " t" + std::to_string(uint32_t(def.type));
    if (def.flags)
      s += " flags " + std::to_string(def.flags);
    if (isConstant(def.opc)) {
      s += " " + std::to_string(f.constBits(op));
    } else {
      for (OpId v : f.operands(op))
        s += " " + str(v);
      if (def.extra)
        s += " extra " + std::to_string(def.extra);
    }
    if (f.hasUses(op))
      s += "  ; used";
  };
  for (uint32_t i = 0; i != f.numOps(); ++i)
    if (f[OpId(i)].block == BlockId::None && f[OpId(i)].opc != Opcode::Dead) {
      print_op(OpId(i));
      s += '\n';
    }
  for (uint32_t b = 0; b != f.numBlocks(); ++b) {
    s += "b" + std::to_string(b) + ":  ; preds";
    for (BlockId p : f.preds(BlockId(b)))
      s += " b" + std::to_string(uint32_t(p));
    s += '\n';
    for (OpId op : f.ops(BlockId(b))) {
      print_op(op);
      if (isTerminator(f[op].opc))
        for (BlockId t : f.succs(BlockId(b)))
          s += " b" + std::to_string(uint32_t(t));
      s += '\n';
    }
  }
  return s;
}
} // namespace miniopt
