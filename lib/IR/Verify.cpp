//===- Verify.cpp - Structural checks and dominance -----------------------===//
#include "IR/DomTree.h"
#include <algorithm>

namespace miniopt {
namespace {
struct Verifier {
  const Func &f;
  const ModuleInfo &m;
  std::string error;
  OwnedVec<uint32_t, OpId> uses, order;
  DomTree dt;

  bool fail(const std::string &msg, OpId op) {
    error = msg + " at %" + std::to_string(uint32_t(op));
    return false;
  }
  bool fail(const std::string &msg, BlockId b) {
    error = msg + " in b" + std::to_string(uint32_t(b));
    return false;
  }

  bool checkBlock(BlockId b);
  bool checkEdges();
  bool dominates(BlockId a, BlockId b) const;
  bool checkOperand(OpId op, OpId v, BlockId use_block, uint32_t use_order);
  bool checkDominance();
  bool run();
};
} // namespace

static unsigned numSuccs(const Op &def) {
  switch (def.opc) {
  case Opcode::Br:
    return 1;
  case Opcode::CondBr:
  case Opcode::Invoke:
    return 2;
  case Opcode::Switch:
    return def.numOperands();
  default:
    return 0;
  }
}

bool Verifier::checkBlock(BlockId b) {
  // removeUnreachable() leaves such blocks.
  if (f.first(b) == OpId::None)
    return (!f.numPreds(b) && !f.numSuccs(b) && b != BlockId(0)) || fail("empty block", b);
  OpId prev = OpId::None;
  bool seen_non_phi = false;
  uint32_t n = 0;
  for (OpId op = f.first(b); op != OpId::None; prev = op, op = f.next(op)) {
    if (uint32_t(op) >= f.numOps())
      return fail("op out of range", op);
    const Op &def = f[op];
    if (order[op])
      return fail("op is in two places", op);
    order[op] = ++n;
    if (def.block != b || f.prev(op) != prev)
      return fail("broken list", op);
    if (def.opc == Opcode::Dead || def.opc == Opcode::Arg || isConstant(def.opc))
      return fail("not an instruction", op);
    if (isTerminator(def.opc) != (op == f.last(b)))
      return fail("terminator is not the last op", op);
    if (def.opc != Opcode::Phi)
      seen_non_phi = true;
    else if (seen_non_phi || def.numOperands() != f.numPreds(b))
      return fail("misplaced phi or wrong number of operands", op);
    for (OpId v : f.operands(op)) {
      if (uint32_t(v) >= f.numOps() || f[v].opc == Opcode::Dead)
        return fail("invalid operand", op);
      ++uses[v];
    }
    if (isBinary(def.opc) || def.opc == Opcode::FNeg || def.opc == Opcode::Phi || def.opc == Opcode::Freeze ||
        isMinMax(def.opc))
      for (OpId v : f.operands(op))
        if (f[v].type != def.type)
          return fail("operand type differs from the result type", op);
    if (uint32_t(def.type) >= m.types.size())
      return fail("invalid type", op);
    if ((isTerminator(def.opc) || def.opc == Opcode::Store) && def.opc != Opcode::Invoke && def.type != f.void_type)
      return fail("type is not void", op);
    if ((def.opc == Opcode::ICmp || def.opc == Opcode::FCmp) && f[f.operand(op, 0)].type != f[f.operand(op, 1)].type)
      return fail("compared types differ", op);
    if (def.opc == Opcode::Select && (f[f.operand(op, 1)].type != def.type || f[f.operand(op, 2)].type != def.type))
      return fail("select types differ", op);
    if (def.opc == Opcode::PtrToInt || def.opc == Opcode::IntToPtr || def.opc == Opcode::BitCast) {
      TypeKind from = m.types[f[f.operand(op, 0)].type].kind, to = m.types[def.type].kind;
      if (def.opc == Opcode::IntToPtr)
        std::swap(from, to);
      // Vectors, integers of more than 64 bits and pointers to other address spaces have kinds after Ptr. ptrtoint and
      // inttoptr may have them on both sides.
      if (def.opc == Opcode::BitCast ? (from == TypeKind::Ptr) != (to == TypeKind::Ptr)
                                     : from < TypeKind::Ptr || (to != TypeKind::Int && to <= TypeKind::Ptr))
        return fail("wrong types of a cast", op);
    }
  }
  if (prev != f.last(b))
    return fail("broken list", b);
  if (f.numSuccs(b) != numSuccs(f[f.last(b)]))
    return fail("wrong number of successors", b);
  return true;
}

// Each successor and one predecessor name each other.
bool Verifier::checkEdges() {
  uint32_t num_out = 0, num_in = 0;
  for (uint32_t i = 0; i != f.numBlocks(); ++i) {
    BlockId b = BlockId(i);
    num_out += f.numSuccs(b);
    num_in += f.numPreds(b);
    for (uint32_t j = 0; j != f.numSuccs(b); ++j) {
      BlockId s = f.succs(b)[j];
      if (uint32_t(s) >= f.numBlocks())
        return fail("invalid successor", b);
      uint32_t n = f.predIndex(b, j);
      if (n >= f.numPreds(s) || f.predEdge(s, n).block != b || f.predEdge(s, n).index != j)
        return fail("a successor does not know its edge", b);
    }
  }
  if (num_out != num_in) {
    error = "more predecessors than successors";
    return false;
  }
  if (f.numPreds(BlockId(0)))
    return fail("the entry has a predecessor", BlockId(0));
  return true;
}

bool Verifier::dominates(BlockId a, BlockId b) const {
  uint32_t na = dt.number[a];
  return na != DomTree::none && dt.dominates(na, dt.number[b]);
}

bool Verifier::checkOperand(OpId op, OpId v, BlockId use_block, uint32_t use_order) {
  BlockId def_block = f[v].block;
  if (def_block == BlockId::None)
    return f[v].opc == Opcode::Arg || isConstant(f[v].opc) || fail("operand is in no block", op);
  if (f[v].opc == Opcode::Invoke) {
    // The result exists only on the normal edge.
    BlockId normal = f.succs(def_block)[0];
    if (def_block == use_block)
      return f[op].opc == Opcode::Phi || fail("invoke does not dominate", op);
    if (f.numPreds(normal) == 1)
      return dominates(normal, use_block) || fail("invoke does not dominate", op);
  }
  if (def_block == use_block ? order[v] < use_order : dominates(def_block, use_block))
    return true;
  return fail("operand does not dominate", op);
}

bool Verifier::checkDominance() {
  dt.compute(f);
  // The index of an edge from each block to the current one, if there is one.
  OwnedVec<uint32_t, BlockId> edge_from;
  edge_from.assign(f.numBlocks(), 0);
  for (BlockId b : dt.rpo)
    for (OpId op : f.ops(b)) {
      OperandRange operands = f.operands(op);
      for (uint32_t i = 0; i != operands.size(); ++i) {
        bool is_phi = f[op].opc == Opcode::Phi;
        BlockId use_block = is_phi ? f.preds(b)[i] : b;
        if (is_phi) {
          uint32_t &j = edge_from[use_block];
          if (j >= i || f.preds(b)[j] != use_block)
            j = i;
          else if (operands[j] != operands[i])
            return fail("phi has two values for one predecessor", op);
        }
        if (dt.number[use_block] != DomTree::none &&
            !checkOperand(op, operands[i], use_block, is_phi ? ~0u : order[op]))
          return false;
      }
    }
  return true;
}

bool Verifier::run() {
  if (!f.numBlocks() || f.attachments.size() != f.numOps()) {
    error = "no blocks, or wrong size of a side array";
    return false;
  }
  uses.assign(f.numOps(), 0);
  order.assign(f.numOps(), 0);
  uint32_t num_live = 0;
  for (uint32_t b = 0; b != f.numBlocks(); ++b) {
    if (!checkBlock(BlockId(b)))
      return false;
    num_live += f.first(BlockId(b)) != OpId::None;
  }
  if (num_live != f.numLiveBlocks()) {
    error = "wrong number of live blocks";
    return false;
  }
  for (uint32_t i = 0; i != f.numOps(); ++i)
    if (!isConstant(f[OpId(i)].opc) && !f.checkUses(OpId(i), uses[OpId(i)]))
      return fail("wrong use list", OpId(i));
  return checkEdges() && checkDominance();
}

std::string verify(const Func &f, const ModuleInfo &m) {
  Verifier v{f, m, {}, {}, {}, {}};
  v.run();
  return v.error;
}
} // namespace miniopt
