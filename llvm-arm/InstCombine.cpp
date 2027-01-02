//===- InstCombine.cpp - Combine instructions of LLVM IR ------------------===//
#include "Passes.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/IntrinsicInst.h"
#include <bit>

namespace arm {
using IC = miniopt::InstCombine;

static uint64_t lowBits(unsigned n) { return n >= 64 ? ~0ull : (1ull << n) - 1; }

static bool fitsSigned(__int128 v, unsigned bits) {
  return v >= -(__int128(1) << (bits - 1)) && v < __int128(1) << (bits - 1);
}

// Erases the instructions of `dead`, and operands whose last use goes with
// them.
void InstCombine::erase(SmallVector<Instruction *, 8> dead) {
  while (!dead.empty()) {
    Instruction *i = dead.pop_back_val();
    for (Use &u : i->operands()) {
      Value *v = u;
      u.set(nullptr);
      if (isDead(v))
        dead.push_back(cast<Instruction>(v));
    }
    i->eraseFromParent();
  }
}

bool InstCombine::isDead(Value *v) {
  auto *i = dyn_cast_or_null<Instruction>(v);
  return i && !isa<PHINode>(i) && i->use_empty() && isRemovable(calls, i);
}

void InstCombine::eraseIfDead(Value *v) {
  if (isDead(v))
    erase({cast<Instruction>(v)});
}

void InstCombine::replace(Instruction *i, Value *by) {
  i->replaceAllUsesWith(by);
  if (isa<PHINode>(i))
    i->eraseFromParent();
  else
    erase({i});
}

// `new_inst` takes the place of `i`.
Instruction *InstCombine::become(Fold kind, Instruction *i, Instruction *new_inst) {
  new_inst->insertBefore(i->getIterator());
  new_inst->setDebugLoc(i->getDebugLoc());
  replace(i, new_inst);
  ++counts[kind];
  return new_inst;
}

Instruction *InstCombine::setOperands(Fold kind, Instruction *i, Value *x, Value *y) {
  Value *old_x = i->getOperand(0), *old_y = i->getOperand(1);
  if (x != old_x)
    i->setOperand(0, x);
  if (y != old_y)
    i->setOperand(1, y);
  // One may be an operand of the other.
  SmallVector<Instruction *, 8> dead;
  if (isDead(old_x))
    dead.push_back(cast<Instruction>(old_x));
  if (old_y != old_x && isDead(old_y))
    dead.push_back(cast<Instruction>(old_y));
  erase(std::move(dead));
  if (i->hasMetadataOtherThanDebugLoc())
    i->dropUnknownNonDebugMetadata();
  ++counts[kind];
  return i;
}

// x if `v` is !x, a value of one bit.
static Value *matchNot(Value *v) {
  auto *bo = dyn_cast<BinaryOperator>(v);
  if (!bo || bo->getOpcode() != Instruction::Xor || !bo->getType()->isIntegerTy(1))
    return nullptr;
  auto *c = dyn_cast<ConstantInt>(bo->getOperand(1));
  return c && !c->isZero() ? bo->getOperand(0) : nullptr;
}

static Instruction *createNot(Value *v) { return BinaryOperator::CreateXor(v, getInt(v->getType(), ~0ull)); }

// A bound of the integer `v`, taken as unsigned.
static uint64_t upperBound(const Value *v, unsigned depth = 0) {
  uint64_t all = lowBits(v->getType()->getIntegerBitWidth());
  if (auto *c = dyn_cast<ConstantInt>(v))
    return c->getZExtValue();
  auto *i = dyn_cast<Instruction>(v);
  if (!i || depth == 4)
    return all;
  auto of_operand = [&](unsigned j) { return upperBound(i->getOperand(j), depth + 1); };
  switch (i->getOpcode()) {
  case Instruction::ZExt:
    return isInt(i->getOperand(0)->getType()) ? of_operand(0) : all;
  case Instruction::And:
    return std::min(of_operand(0), of_operand(1));
  case Instruction::LShr:
    if (auto *by = dyn_cast<ConstantInt>(i->getOperand(1)); by && by->getZExtValue() < by->getBitWidth())
      return of_operand(0) >> by->getZExtValue();
    return all;
  default:
    return all;
  }
}

Instruction *InstCombine::foldBinary(BinaryOperator *i) {
  Type *t = i->getType();
  Value *x = i->getOperand(0), *y = i->getOperand(1);
  auto opc = i->getOpcode();
  if (i->isCommutative() && isa<Constant>(x) && !isa<Constant>(y)) {
    i->swapOperands();
    ++counts[IC::ConstantRight];
    return i;
  }
  if (!isInt(t))
    return nullptr;
  unsigned bits = t->getIntegerBitWidth();
  if (opc == Instruction::Add && x == y && bits > 1) {
    auto *new_inst = BinaryOperator::CreateShl(x, getInt(t, 1));
    new_inst->setHasNoUnsignedWrap(i->hasNoUnsignedWrap());
    new_inst->setHasNoSignedWrap(i->hasNoSignedWrap());
    return become(IC::Double, i, new_inst);
  }
  auto *cy = dyn_cast<ConstantInt>(y);
  if (bits == 1 && !cy && (opc == Instruction::And || opc == Instruction::Or))
    return foldRangeTests(i, x, y, opc == Instruction::And);
  if (auto *ext = dyn_cast<ZExtInst>(x); ext && i->isBitwiseLogicOp() && ext->hasOneUse()) {
    Value *a = ext->getOperand(0), *b = nullptr;
    Type *small = a->getType();
    if (auto *ext_y = dyn_cast<ZExtInst>(y); ext_y && ext_y->hasOneUse() && ext_y->getSrcTy() == small)
      b = ext_y->getOperand(0);
    else if (cy && isInt(small) && cy->getZExtValue() <= lowBits(small->getIntegerBitWidth()))
      b = getInt(small, cy->getZExtValue());
    if (b) {
      auto *logic = BinaryOperator::Create(opc, a, b);
      logic->insertBefore(i->getIterator());
      logic->setDebugLoc(i->getDebugLoc());
      return become(IC::NarrowLogic, i, new ZExtInst(logic, t));
    }
  }
  if (!cy)
    return nullptr;
  uint64_t c = cy->getZExtValue();
  int64_t sc = cy->getSExtValue();

  if (opc == Instruction::Sub) {
    auto *new_inst = BinaryOperator::CreateAdd(x, getInt(t, -c));
    new_inst->setHasNoSignedWrap(i->hasNoSignedWrap() && fitsSigned(-__int128(sc), bits));
    return become(IC::SubConstant, i, new_inst);
  }

  if (std::has_single_bit(c) && bits > 1) {
    if (opc == Instruction::Mul) {
      auto *new_inst = BinaryOperator::CreateShl(x, getInt(t, std::countr_zero(c)));
      new_inst->setHasNoUnsignedWrap(i->hasNoUnsignedWrap());
      new_inst->setHasNoSignedWrap(i->hasNoSignedWrap() && sc >= 0);
      return become(IC::PowerOfTwo, i, new_inst);
    }
    if (opc == Instruction::UDiv) {
      auto *new_inst = BinaryOperator::CreateLShr(x, getInt(t, std::countr_zero(c)));
      new_inst->setIsExact(i->isExact());
      return become(IC::PowerOfTwo, i, new_inst);
    }
    if (opc == Instruction::URem)
      return become(IC::PowerOfTwo, i, BinaryOperator::CreateAnd(x, getInt(t, c - 1)));
  }

  if (opc == Instruction::Xor && bits == 1 && x->hasOneUse())
    if (auto *cmp = dyn_cast<CmpInst>(x)) {
      auto *new_inst =
          CmpInst::Create(cmp->getOpcode(), cmp->getInversePredicate(), cmp->getOperand(0), cmp->getOperand(1));
      if (isa<FCmpInst>(cmp))
        new_inst->copyFastMathFlags(cmp);
      return become(IC::NotOfCompare, i, new_inst);
    }

  auto *inner = dyn_cast<BinaryOperator>(x);
  auto *ci = inner ? dyn_cast<ConstantInt>(inner->getOperand(1)) : nullptr;
  if (!ci)
    return nullptr;
  Value *z = inner->getOperand(0);
  uint64_t c1 = ci->getZExtValue();
  if (inner->getOpcode() == opc) {
    switch (opc) {
    case Instruction::Add:
      i->setHasNoUnsignedWrap(i->hasNoUnsignedWrap() && inner->hasNoUnsignedWrap());
      i->setHasNoSignedWrap(i->hasNoSignedWrap() && inner->hasNoSignedWrap() &&
                            fitsSigned(__int128(sc) + ci->getSExtValue(), bits));
      return setOperands(IC::Reassociate, i, z, getInt(t, c + c1));
    case Instruction::Mul:
      i->setHasNoUnsignedWrap(false);
      i->setHasNoSignedWrap(false);
      return setOperands(IC::Reassociate, i, z, getInt(t, c * c1));
    case Instruction::And:
      return setOperands(IC::Reassociate, i, z, getInt(t, c & c1));
    case Instruction::Or:
      cast<PossiblyDisjointInst>(i)->setIsDisjoint(false);
      return setOperands(IC::Reassociate, i, z, getInt(t, c | c1));
    case Instruction::Xor:
      return setOperands(IC::Reassociate, i, z, getInt(t, c ^ c1));
    case Instruction::Shl:
    case Instruction::LShr:
    case Instruction::AShr:
      if (c >= bits || c1 >= bits)
        return nullptr;
      if (c + c1 < bits) {
        i->andIRFlags(inner);
        return setOperands(IC::ShiftOfShift, i, z, getInt(t, c + c1));
      }
      if (opc != Instruction::AShr)
        return nullptr;
      i->setIsExact(false);
      return setOperands(IC::ShiftOfShift, i, z, getInt(t, bits - 1));
    default:
      return nullptr;
    }
  }
  if (c != c1 || c >= bits)
    return nullptr;
  if (opc == Instruction::LShr && inner->getOpcode() == Instruction::Shl)
    return become(IC::ShiftOfShift, i, BinaryOperator::CreateAnd(z, getInt(t, lowBits(bits - c))));
  if (opc == Instruction::Shl && (inner->getOpcode() == Instruction::LShr || inner->getOpcode() == Instruction::AShr))
    return become(IC::ShiftOfShift, i, BinaryOperator::CreateAnd(z, getInt(t, ~lowBits(c))));
  return nullptr;
}

Instruction *InstCombine::foldCast(CastInst *i) {
  auto *inner = dyn_cast<CastInst>(i->getOperand(0));
  Type *t = i->getType();
  if (!inner || !isInt(t) || !isInt(inner->getType()) || !isa<TruncInst, ZExtInst, SExtInst>(inner))
    return nullptr;
  Value *y = inner->getOperand(0);
  if (!isInt(y->getType()))
    return nullptr;
  auto create_ext = [&](Instruction::CastOps opc) {
    Instruction *new_inst = CastInst::Create(opc, y, t);
    if (isa<ZExtInst>(new_inst))
      new_inst->setNonNeg(inner->hasNonNeg());
    return become(IC::CastOfCast, i, new_inst);
  };
  unsigned to = t->getIntegerBitWidth(), from = y->getType()->getIntegerBitWidth();
  if (isa<TruncInst>(i)) {
    if (!isa<TruncInst>(inner) && to > from)
      return create_ext(inner->getOpcode());
    auto *new_inst = new TruncInst(y, t);
    if (isa<TruncInst>(inner)) {
      new_inst->setHasNoUnsignedWrap(i->hasNoUnsignedWrap() && inner->hasNoUnsignedWrap());
      new_inst->setHasNoSignedWrap(i->hasNoSignedWrap() && inner->hasNoSignedWrap());
    }
    return become(IC::CastOfCast, i, new_inst);
  }
  if (isa<ZExtInst>(i) && isa<TruncInst>(inner) && to == from)
    return become(IC::MaskOfTrunc, i,
                  BinaryOperator::CreateAnd(y, getInt(t, lowBits(inner->getType()->getIntegerBitWidth()))));
  if (isa<ZExtInst, SExtInst>(i) && (inner->getOpcode() == i->getOpcode() || isa<ZExtInst>(inner)))
    return create_ext(inner->getOpcode());
  return nullptr;
}

Instruction *InstCombine::foldICmpConstant(ICmpInst *i, const ConstantInt *y) {
  CmpInst::Predicate p = i->getPredicate();
  Value *x = i->getOperand(0);
  Type *t = x->getType();
  unsigned bits = t->getIntegerBitWidth();
  uint64_t c = y->getZExtValue();
  int64_t sc = y->getSExtValue();
  auto compare = [&](Fold kind, CmpInst::Predicate q, Value *a, uint64_t b) {
    i->setPredicate(q);
    i->setSameSign(false);
    return setOperands(kind, i, a, getInt(a->getType(), b));
  };
  switch (p) {
  case CmpInst::ICMP_UGE:
    return compare(IC::StrictPredicate, CmpInst::ICMP_UGT, x, c - 1);
  case CmpInst::ICMP_ULE:
    return compare(IC::StrictPredicate, CmpInst::ICMP_ULT, x, c + 1);
  case CmpInst::ICMP_SGE:
    return compare(IC::StrictPredicate, CmpInst::ICMP_SGT, x, c - 1);
  case CmpInst::ICMP_SLE:
    return compare(IC::StrictPredicate, CmpInst::ICMP_SLT, x, c + 1);
  case CmpInst::ICMP_UGT:
    if (!c)
      return compare(IC::StrictPredicate, CmpInst::ICMP_NE, x, 0);
    break;
  case CmpInst::ICMP_ULT:
    if (c == 1)
      return compare(IC::StrictPredicate, CmpInst::ICMP_EQ, x, 0);
    break;
  default:
    break;
  }
  if (bits == 1 && i->isEquality()) {
    if ((p == CmpInst::ICMP_NE) == !c) {
      ++counts[IC::CompareBool];
      replace(i, x);
      return nullptr;
    }
    return become(IC::CompareBool, i, createNot(x));
  }

  if (auto *ext = dyn_cast<CastInst>(x); ext && isa<ZExtInst, SExtInst>(ext)) {
    Value *z = ext->getOperand(0);
    if (!isInt(z->getType()))
      return nullptr;
    unsigned small = z->getType()->getIntegerBitWidth();
    bool is_zext = isa<ZExtInst>(ext);
    if (is_zext ? c <= lowBits(small) : fitsSigned(sc, small))
      return compare(IC::CompareExtended, is_zext ? ICmpInst::getUnsignedPredicate(p) : p, z, c);
    return nullptr;
  }

  if (auto *phi = dyn_cast<PHINode>(x)) {
    for (Value *v : phi->incoming_values())
      if (!isa<ConstantInt>(v))
        return nullptr;
    PHINode *new_inst = PHINode::Create(i->getType(), phi->getNumIncomingValues(), "", phi->getIterator());
    for (unsigned j = 0; j != phi->getNumIncomingValues(); ++j)
      new_inst->addIncoming(
          getInt(i->getType(),
                 ICmpInst::compare(cast<ConstantInt>(phi->getIncomingValue(j))->getValue(), y->getValue(), p)),
          phi->getIncomingBlock(j));
    new_inst->setDebugLoc(phi->getDebugLoc());
    ++counts[IC::ComparePhi];
    replace(i, new_inst);
    return nullptr;
  }

  if (auto *sel = dyn_cast<SelectInst>(x)) {
    Value *cond = sel->getCondition();
    auto *a = dyn_cast<ConstantInt>(sel->getTrueValue()), *b = dyn_cast<ConstantInt>(sel->getFalseValue());
    if (!a || !b || cond->getType() != i->getType())
      return nullptr;
    bool if_true = ICmpInst::compare(a->getValue(), y->getValue(), p),
         if_false = ICmpInst::compare(b->getValue(), y->getValue(), p);
    if (!if_true && if_false)
      return become(IC::CompareSelect, i, createNot(cond));
    ++counts[IC::CompareSelect];
    replace(i, if_true == if_false ? getInt(i->getType(), if_true) : cond);
    return nullptr;
  }

  auto *bo = dyn_cast<BinaryOperator>(x);
  if (!bo)
    return nullptr;
  Value *a = bo->getOperand(0), *b = bo->getOperand(1);
  auto *cb = dyn_cast<ConstantInt>(b);
  uint64_t d = cb ? cb->getZExtValue() : 0;
  if (bo->getOpcode() == Instruction::Add && cb) {
    if (i->isEquality() ||
        (i->isSigned() && bo->hasNoSignedWrap() && fitsSigned(__int128(sc) - cb->getSExtValue(), bits)) ||
        (!i->isSigned() && bo->hasNoUnsignedWrap() && c >= d))
      return compare(IC::CompareOffset, p, a, c - d);
    return nullptr;
  }
  if (!i->isEquality())
    return nullptr;
  if (bo->getOpcode() == Instruction::Xor && cb)
    return compare(IC::CompareOffset, p, a, c ^ d);
  if (bo->getOpcode() == Instruction::Sub && isa<ConstantInt>(a))
    return compare(IC::CompareOffset, p, b, cast<ConstantInt>(a)->getZExtValue() - c);
  if ((bo->getOpcode() == Instruction::Xor || bo->getOpcode() == Instruction::Sub) && !c) {
    i->setSameSign(false);
    return setOperands(IC::CompareToZero, i, a, b);
  }
  return nullptr;
}

static Value *matchNext(CmpInst::Predicate p, Value *y) {
  auto *add = dyn_cast<BinaryOperator>(y);
  if (!add || add->getOpcode() != Instruction::Add ||
      !(CmpInst::isSigned(p) ? add->hasNoSignedWrap() : add->hasNoUnsignedWrap()))
    return nullptr;
  bool is_up = p == CmpInst::ICMP_SGE || p == CmpInst::ICMP_SLT || p == CmpInst::ICMP_UGE || p == CmpInst::ICMP_ULT;
  auto *c = dyn_cast<ConstantInt>(add->getOperand(1));
  if (!c || (!is_up && !CmpInst::isSigned(p)) || c->getBitWidth() == 1)
    return nullptr;
  return (is_up ? c->isOne() : c->isMinusOne()) ? add->getOperand(0) : nullptr;
}

Instruction *InstCombine::foldICmp(ICmpInst *i) {
  Value *x = i->getOperand(0), *y = i->getOperand(1);
  if (isa<Constant>(x) && !isa<Constant>(y)) {
    i->swapOperands();
    i->setSameSign(false);
    ++counts[IC::ConstantRight];
    return i;
  }
  if (isInt(x->getType())) {
    if (auto *c = dyn_cast<ConstantInt>(y))
      return foldICmpConstant(i, c);
    CmpInst::Predicate p = i->getPredicate();
    for (bool swapped : {false, true})
      if (Value *z = matchNext(swapped ? CmpInst::getSwappedPredicate(p) : p, swapped ? x : y)) {
        i->setPredicate(CmpInst::getFlippedStrictnessPredicate(p));
        i->setSameSign(false);
        return setOperands(IC::CompareNext, i, swapped ? z : x, swapped ? y : z);
      }
    auto *cx = dyn_cast<CastInst>(x), *cy = dyn_cast<CastInst>(y);
    if (!cx || !cy || cx->getOpcode() != cy->getOpcode() || !isa<ZExtInst, SExtInst>(cx) ||
        cx->getSrcTy() != cy->getSrcTy() || !isInt(cx->getSrcTy()))
      return nullptr;
    if (isa<ZExtInst>(cx))
      i->setPredicate(i->getUnsignedPredicate());
    i->setSameSign(false);
    return setOperands(IC::CompareExtended, i, cx->getOperand(0), cy->getOperand(0));
  }
  if (!i->isEquality() || !x->getType()->isPointerTy())
    return nullptr;
  if (auto *select = dyn_cast<SelectInst>(x); select && isa<ConstantPointerNull>(y))
    for (uint32_t j = 1; j != 3; ++j)
      if (isa<ConstantPointerNull>(select->getOperand(j))) {
        auto *test = new ICmpInst(i->getIterator(), i->getPredicate(), select->getOperand(3 - j), y);
        test->setDebugLoc(i->getDebugLoc());
        Value *known = ConstantInt::getBool(i->getType(), i->getPredicate() == CmpInst::ICMP_EQ);
        Instruction *new_inst =
            become(IC::CompareSelectNull, i,
                   SelectInst::Create(select->getCondition(), j == 1 ? known : test, j == 1 ? test : known));
        visit(test);
        return new_inst;
      }
  auto as_exact = [&](Value *v) -> GetElementPtrInst * {
    auto *gep = dyn_cast<GetElementPtrInst>(v);
    return gep && gep->hasNoUnsignedSignedWrap() && !dl.getTypeAllocSize(gep->getSourceElementType()).isZero()
               ? gep
               : nullptr;
  };
  GetElementPtrInst *gx = as_exact(x), *gy = as_exact(y);
  if (!gx && gy) {
    std::swap(x, y);
    std::swap(gx, gy);
  }
  if (!gx)
    return nullptr;
  Value *base = gx->getPointerOperand(), *index = gx->getOperand(1);
  if (base == y)
    return setOperands(IC::CompareGEP, i, index, getInt(index->getType(), 0));
  if (gy && gy->getPointerOperand() == base && gy->getSourceElementType() == gx->getSourceElementType() &&
      gy->getOperand(1)->getType() == index->getType())
    return setOperands(IC::CompareGEP, i, index, gy->getOperand(1));
  return nullptr;
}

// If this returns null, `i` may be gone.
Instruction *InstCombine::foldRangeTests(Instruction *i, Value *a, Value *b, bool is_and) {
  auto *cmp_a = dyn_cast<ICmpInst>(a), *cmp_b = dyn_cast<ICmpInst>(b);
  auto *ca = cmp_a ? dyn_cast<ConstantInt>(cmp_a->getOperand(1)) : nullptr;
  auto *cb = cmp_b ? dyn_cast<ConstantInt>(cmp_b->getOperand(1)) : nullptr;
  if (!ca || !cb || ca->getType() != cb->getType() || !isInt(ca->getType()))
    return nullptr;
  Type *t = ca->getType();
  unsigned bits = ca->getBitWidth();
  auto get_range = [&](ICmpInst *cmp, Value *&x) {
    CmpInst::Predicate p = is_and ? cmp->getInversePredicate() : cmp->getPredicate();
    miniopt::ValueRange r(miniopt::Pred(p - CmpInst::ICMP_EQ), cast<ConstantInt>(cmp->getOperand(1))->getZExtValue(),
                          bits);
    x = cmp->getOperand(0);
    if (auto *add = dyn_cast<BinaryOperator>(x); add && add->getOpcode() == Instruction::Add)
      if (auto *c = dyn_cast<ConstantInt>(add->getOperand(1))) {
        r.begin = (r.begin - c->getZExtValue()) & r.mask;
        x = add->getOperand(0);
      }
    return r;
  };
  Value *x, *y;
  miniopt::ValueRange r = get_range(cmp_a, x), s = get_range(cmp_b, y);
  if (x != y || !r.size || !s.size)
    return nullptr;
  if (((s.begin - r.begin) & r.mask) > r.size)
    std::swap(r, s);
  uint64_t distance = (s.begin - r.begin) & r.mask;
  if (distance > r.size)
    return nullptr;
  if (s.size > r.mask - distance) {
    ++counts[IC::CompareRange];
    replace(i, ConstantInt::getBool(i->getType(), !is_and));
    return nullptr;
  }
  uint64_t begin = r.begin, end = (begin + std::max(r.size, distance + s.size)) & r.mask;
  if (is_and)
    std::swap(begin, end);
  uint64_t size = (end - begin) & r.mask, min = 1ull << (bits - 1);
  auto compare = [&](CmpInst::Predicate p, uint64_t c) {
    return become(IC::CompareRange, i, new ICmpInst(p, x, getInt(t, c)));
  };
  if (size == 1)
    return compare(CmpInst::ICMP_EQ, begin);
  if (size == r.mask)
    return compare(CmpInst::ICMP_NE, end);
  if (!begin || begin == min)
    return compare(begin ? CmpInst::ICMP_SLT : CmpInst::ICMP_ULT, end);
  if (!end || end == min)
    return compare(end ? CmpInst::ICMP_SGT : CmpInst::ICMP_UGT, begin - 1);
  if (!a->hasOneUse() && !b->hasOneUse())
    return nullptr;
  auto *add = BinaryOperator::CreateAdd(x, getInt(t, -begin));
  add->insertBefore(i->getIterator());
  add->setDebugLoc(i->getDebugLoc());
  x = add;
  return compare(CmpInst::ICMP_ULT, size);
}

Instruction *InstCombine::foldSelect(SelectInst *i) {
  Value *cond = i->getCondition(), *x = i->getTrueValue(), *y = i->getFalseValue();
  if (!cond->getType()->isIntegerTy())
    return nullptr;
  if (Value *z = matchNot(cond); z && !i->hasMetadataOtherThanDebugLoc()) {
    i->setCondition(z);
    i->swapValues();
    eraseIfDead(cond);
    ++counts[IC::SelectNot];
    return i;
  }
  auto *cx = asInt(x), *cy = asInt(y);
  Type *t = i->getType();
  if (t == cond->getType() && !cx && cy && cy->isZero())
    return foldRangeTests(i, cond, x, true);
  if (t == cond->getType() && !cy && cx && !cx->isZero())
    return foldRangeTests(i, cond, y, false);
  if (!cx || !cy)
    return nullptr;
  if (t->isIntegerTy(1))
    return become(IC::SelectBool, i, createNot(cond));
  if (cy->isZero() && cx->isOne())
    return become(IC::SelectBool, i, new ZExtInst(cond, t));
  if (cy->isZero() && cx->isMinusOne())
    return become(IC::SelectBool, i, new SExtInst(cond, t));
  if (cx->isZero() && cy->isOne()) {
    Instruction *inverse = createNot(cond);
    inverse->insertBefore(i->getIterator());
    inverse->setDebugLoc(i->getDebugLoc());
    return become(IC::SelectBool, i, new ZExtInst(inverse, t));
  }
  return nullptr;
}

Instruction *InstCombine::splitOffset(GetElementPtrInst *i) {
  Value *index = i->getOperand(1);
  auto *ext = dyn_cast<CastInst>(index);
  if (ext && !isa<ZExtInst, SExtInst>(ext))
    ext = nullptr;
  auto *sum = dyn_cast<BinaryOperator>(ext ? ext->getOperand(0) : index);
  if (!sum || sum->getOpcode() != Instruction::Add || !index->hasOneUse() || !sum->hasOneUse() ||
      !index->getType()->isIntegerTy(64))
    return nullptr;
  auto *offset = dyn_cast<ConstantInt>(sum->getOperand(1));
  if (!offset)
    return nullptr;
  Value *x = sum->getOperand(0);
  unsigned bits = offset->getBitWidth();
  uint64_t c = offset->getZExtValue(), max = upperBound(x);
  bool goes_up;
  if (isa_and_nonnull<ZExtInst>(ext)) {
    if (!sum->hasNoUnsignedWrap() && max > lowBits(bits) - c)
      return nullptr;
    goes_up = true;
  } else {
    if (ext && !sum->hasNoSignedWrap())
      return nullptr;
    goes_up = sum->hasNoSignedWrap() && c <= lowBits(bits - 1) && max <= lowBits(bits - 1);
    c = offset->getSExtValue();
  }
  GEPNoWrapFlags flags = goes_up && i->isInBounds() ? i->getNoWrapFlags() : GEPNoWrapFlags::none();
  auto insert = [&](Instruction *new_inst) {
    new_inst->insertBefore(i->getIterator());
    new_inst->setDebugLoc(i->getDebugLoc());
    return new_inst;
  };
  if (ext) {
    bool non_neg = isa<ZExtInst>(ext) && ext->hasNonNeg();
    x = insert(CastInst::Create(ext->getOpcode(), x, index->getType()));
    if (non_neg)
      cast<Instruction>(x)->setNonNeg();
  }
  Type *element = i->getSourceElementType();
  auto *base = GetElementPtrInst::Create(element, i->getPointerOperand(), x);
  base->setNoWrapFlags(flags);
  insert(base);
  auto *new_inst = GetElementPtrInst::Create(Type::getInt8Ty(i->getContext()), base,
                                             getInt(index->getType(), c * dl.getTypeAllocSize(element)));
  new_inst->setNoWrapFlags(flags);
  return become(IC::SplitOffset, i, new_inst);
}

Instruction *InstCombine::foldGEP(GetElementPtrInst *i) {
  auto *index = dyn_cast<ConstantInt>(i->getOperand(1));
  if (!index)
    return splitOffset(i);
  if (index->getBitWidth() != 64)
    return nullptr;
  Value *base = i->getPointerOperand();
  Type *byte = Type::getInt8Ty(i->getContext());
  uint64_t scale = dl.getTypeAllocSize(i->getSourceElementType());
  uint64_t offset = index->getZExtValue() * scale;
  if (scale != 1) {
    i->setSourceElementType(byte);
    i->setResultElementType(byte);
    return setOperands(IC::ConstantScale, i, base, getInt(index->getType(), offset));
  }
  auto *inner = dyn_cast<GetElementPtrInst>(base);
  if (!inner || dl.getTypeAllocSize(inner->getSourceElementType()) != 1)
    return nullptr;
  auto *first = dyn_cast<ConstantInt>(inner->getOperand(1));
  if (!first)
    return nullptr;
  i->setNoWrapFlags(mergeOffsetFlags(i->getNoWrapFlags(), inner->getNoWrapFlags()));
  return setOperands(IC::OffsetOfOffset, i, inner->getPointerOperand(),
                     getInt(index->getType(), offset + first->getZExtValue()));
}

Instruction *InstCombine::foldPhi(PHINode *i) {
  auto *first = dyn_cast<Instruction>(i->getIncomingValue(0));
  auto at = i->getParent()->getFirstNonPHIIt();
  if (!first || !isa<BinaryOperator, CastInst, ICmpInst, GetElementPtrInst>(first) || isa<LandingPadInst>(*at))
    return nullptr;
  unsigned num = first->getNumOperands(), other = num;
  for (Value *in : i->incoming_values()) {
    auto *v = dyn_cast<Instruction>(in);
    if (!v || !v->isSameOperationAs(first) || v->getRawSubclassOptionalData() != first->getRawSubclassOptionalData() ||
        !v->hasOneUse())
      return nullptr;
    for (unsigned j = 0; j != num; ++j) {
      Value *x = first->getOperand(j), *y = v->getOperand(j);
      if (x == y)
        continue;
      if ((other != num && other != j) || isa<Constant>(x) || isa<Constant>(y))
        return nullptr;
      other = j;
    }
  }
  Instruction *new_inst = first->clone();
  new_inst->dropUnknownNonDebugMetadata();
  if (other != num) {
    PHINode *phi =
        PHINode::Create(first->getOperand(other)->getType(), i->getNumIncomingValues(), "", i->getIterator());
    for (unsigned j = 0; j != i->getNumIncomingValues(); ++j)
      phi->addIncoming(cast<Instruction>(i->getIncomingValue(j))->getOperand(other), i->getIncomingBlock(j));
    phi->setDebugLoc(i->getDebugLoc());
    new_inst->setOperand(other, phi);
  }
  new_inst->insertBefore(at);
  ++counts[IC::SinkBelowPhi];
  replace(i, new_inst);
  return new_inst;
}

Instruction *InstCombine::foldPow(CallInst *i) {
  Value *x = i->getArgOperand(0), *y = i->getArgOperand(1);
  auto is_const = [](Value *v, double c) {
    auto *cf = dyn_cast<ConstantFP>(v);
    return cf && cf->getValueAPF().convertToDouble() == c;
  };
  if (is_const(y, 2) && !calls.get(*i).writes) {
    auto *mul = BinaryOperator::CreateFMul(x, x);
    mul->insertBefore(i->getIterator());
    mul->setDebugLoc(i->getDebugLoc());
    replace(i, mul);
    ++counts[IC::Power];
    return mul;
  }
  if (is_const(x, 1) || is_const(y, 0) || is_const(y, 1)) {
    ++counts[IC::Power];
    replace(i, is_const(y, 0) ? ConstantFP::get(i->getType(), 1.0) : x);
  }
  return nullptr;
}

Instruction *InstCombine::foldCall(CallInst *i) {
  if (isLibraryCall(calls, *i, miniopt::Intrinsic::Pow))
    return foldPow(i);
  auto *mi = dyn_cast<MemIntrinsic>(i);
  if (!mi || isa<MemSetInst>(mi)) {
    auto *ms = dyn_cast<MemSetInst>(i);
    auto *zero = ms ? dyn_cast<ConstantInt>(ms->getLength()) : nullptr;
    if (!zero || !zero->isZero() || ms->isVolatile())
      return nullptr;
    ++counts[IC::EmptyCopy];
    replace(i, PoisonValue::get(i->getType()));
    return nullptr;
  }
  const miniopt::CallInfo info = calls.get(*i);
  auto *length = dyn_cast<ConstantInt>(mi->getLength());
  if ((info.kind != miniopt::Intrinsic::Memcpy && info.kind != miniopt::Intrinsic::Memmove) || !length ||
      mi->isVolatile())
    return nullptr;
  uint64_t size = length->getZExtValue();
  if (!size) {
    ++counts[IC::EmptyCopy];
    replace(i, PoisonValue::get(i->getType()));
    return nullptr;
  }
  if (size > 8 || !std::has_single_bit(size))
    return nullptr;
  auto *value = new LoadInst(Type::getIntNTy(i->getContext(), size * 8), i->getArgOperand(1), "", /*isVolatile=*/false,
                             Align(1ull << info.src_align), i->getIterator());
  value->setDebugLoc(i->getDebugLoc());
  auto *store = new StoreInst(value, i->getArgOperand(0), /*isVolatile=*/false, Align(1ull << info.dst_align));
  store->insertBefore(i->getIterator());
  store->setDebugLoc(i->getDebugLoc());
  replace(i, PoisonValue::get(i->getType()));
  ++counts[IC::SmallCopy];
  return store;
}

Instruction *InstCombine::foldBranch(CondBrInst *i) {
  Value *cond = i->getCondition(), *x = matchNot(cond);
  if (!x || i->hasMetadataOtherThanDebugLoc())
    return nullptr;
  i->swapSuccessors();
  i->setCondition(x);
  eraseIfDead(cond);
  ++counts[IC::BranchNot];
  return i;
}

// Returns the instruction to look at again; null if no fold applies or none is
// left.
Instruction *InstCombine::fold(Instruction *i) {
  if (auto *bo = dyn_cast<BinaryOperator>(i))
    return foldBinary(bo);
  if (auto *cast = dyn_cast<CastInst>(i))
    return foldCast(cast);
  switch (i->getOpcode()) {
  case Instruction::PHI:
    return foldPhi(cast<PHINode>(i));
  case Instruction::ICmp:
    return foldICmp(cast<ICmpInst>(i));
  case Instruction::Select:
    return foldSelect(cast<SelectInst>(i));
  case Instruction::GetElementPtr:
    return foldGEP(cast<GetElementPtrInst>(i));
  case Instruction::Call:
    return foldCall(cast<CallInst>(i));
  case Instruction::CondBr:
    return foldBranch(cast<CondBrInst>(i));
  case Instruction::Store: {
    auto *store = cast<StoreInst>(i);
    if (!isa<PoisonValue>(store->getValueOperand()) || !store->isSimple())
      return nullptr;
    ++counts[IC::StorePoison];
    Value *pointer = store->getPointerOperand();
    i->eraseFromParent();
    eraseIfDead(pointer);
    return nullptr;
  }
  default:
    return nullptr;
  }
}

bool InstCombine::visit(Instruction *i) {
  bool changed = false;
  while (true) {
    if (i->use_empty() && !isa<PHINode>(i) && isRemovable(calls, i)) {
      eraseIfDead(i);
      return true;
    }
    if (Value *v = simplify(dl, calls, i)) {
      ++counts[IC::Simplify];
      replace(i, v);
      return true;
    }
    Instruction *next = fold(i);
    if (!next)
      return changed;
    i = next;
    changed = true;
  }
}

bool InstCombine::run(Function &f) {
  dt.require(f);
  bool changed = false;
  for (BasicBlock *bb : dt.rpo)
    for (Instruction &i : make_early_inc_range(*bb))
      changed |= visit(&i);
  if (changed)
    removeDeadInsts(calls, dt.rpo);
  return changed;
}
} // namespace arm
