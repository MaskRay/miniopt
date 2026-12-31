//===- Simplify.cpp - Folds that create no instruction --------------------===//
#include "Passes/Simplify.h"
#include "Passes.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/GlobalVariable.h"
#include <cmath>

namespace arm {
using miniopt::Pred;

static uint64_t lowBits(unsigned n) { return n >= 64 ? ~0ull : (1ull << n) - 1; }

GEPNoWrapFlags mergeOffsetFlags(GEPNoWrapFlags a, GEPNoWrapFlags b) {
  GEPNoWrapFlags both = a & b;
  return both.isInBounds() ? both : both.withoutNoUnsignedSignedWrap();
}

static Value *foldBinary(unsigned opcode, Type *t, uint64_t a, uint64_t b, int64_t sa, int64_t sb) {
  unsigned bits = t->getIntegerBitWidth();
  switch (opcode) {
  case Instruction::Add:
    return getInt(t, a + b);
  case Instruction::Sub:
    return getInt(t, a - b);
  case Instruction::Mul:
    return getInt(t, a * b);
  case Instruction::And:
    return getInt(t, a & b);
  case Instruction::Or:
    return getInt(t, a | b);
  case Instruction::Xor:
    return getInt(t, a ^ b);
  case Instruction::UDiv:
    return b ? getInt(t, a / b) : nullptr;
  case Instruction::URem:
    return b ? getInt(t, a % b) : nullptr;
  case Instruction::SDiv:
  case Instruction::SRem:
    if (!b || sb == -1)
      return nullptr;
    return getInt(t, opcode == Instruction::SDiv ? sa / sb : sa % sb);
  case Instruction::Shl:
    return b < bits ? getInt(t, a << b) : PoisonValue::get(t);
  case Instruction::LShr:
    return b < bits ? getInt(t, a >> b) : PoisonValue::get(t);
  case Instruction::AShr:
    return b < bits ? getInt(t, sa >> b) : PoisonValue::get(t);
  default:
    return nullptr;
  }
}

static bool isFloat(const Type *t) { return t->isFloatTy() || t->isDoubleTy(); }

static double getFloat(const ConstantFP *c) {
  return c->getType()->isFloatTy() ? c->getValueAPF().convertToFloat() : c->getValueAPF().convertToDouble();
}

// Classifies `v` as a value of `t`.
static int classify(const Type *t, double v) { return t->isFloatTy() ? std::fpclassify(float(v)) : std::fpclassify(v); }

static Value *getFloatConst(Type *t, double v) {
  int fp_class = classify(t, v);
  if (fp_class == FP_NAN || fp_class == FP_SUBNORMAL)
    return nullptr;
  return t->isFloatTy() ? ConstantFP::get(t->getContext(), APFloat(float(v)))
                        : ConstantFP::get(t->getContext(), APFloat(v));
}

static Value *simplifyFloat(BinaryOperator *i) {
  Value *x = i->getOperand(0);
  auto *cy = dyn_cast<ConstantFP>(i->getOperand(1));
  if (!cy)
    return nullptr;
  unsigned opc = i->getOpcode();
  double b = getFloat(cy);
  auto *cx = dyn_cast<ConstantFP>(x);
  if (!cx) {
    if ((opc == Instruction::FMul || opc == Instruction::FDiv) && b == 1)
      return x;
    if (b == 0 && ((opc == Instruction::FAdd && std::signbit(b)) || (opc == Instruction::FSub && !std::signbit(b))))
      return x;
    return nullptr;
  }
  double a = getFloat(cx);
  Type *t = i->getType();
  if (classify(t, a) == FP_SUBNORMAL || classify(t, b) == FP_SUBNORMAL)
    return nullptr;
  switch (opc) {
  case Instruction::FAdd:
    return getFloatConst(t, a + b);
  case Instruction::FSub:
    return getFloatConst(t, a - b);
  case Instruction::FMul:
    return getFloatConst(t, a * b);
  case Instruction::FDiv:
    return b == 0 ? nullptr : getFloatConst(t, a / b);
  default:
    return nullptr;
  }
}

static Value *simplifyBinary(BinaryOperator *i) {
  Type *t = i->getType();
  if (isFloat(t))
    return simplifyFloat(i);
  if (!isInt(t))
    return nullptr;
  Value *x = i->getOperand(0), *y = i->getOperand(1);
  auto *cx = dyn_cast<ConstantInt>(x), *cy = dyn_cast<ConstantInt>(y);
  unsigned opc = i->getOpcode();
  if (cx && cy)
    return foldBinary(opc, t, cx->getZExtValue(), cy->getZExtValue(), cx->getSExtValue(), cy->getSExtValue());
  if (cx && i->isCommutative()) {
    std::swap(x, y);
    std::swap(cx, cy);
  }
  uint64_t ones = lowBits(t->getIntegerBitWidth());
  if (cy) {
    uint64_t c = cy->getZExtValue();
    switch (opc) {
    case Instruction::Add:
    case Instruction::Sub:
    case Instruction::Shl:
    case Instruction::LShr:
    case Instruction::AShr:
    case Instruction::Xor:
      if (!c)
        return x;
      break;
    case Instruction::Or:
      if (!c || c == ones)
        return c ? y : x;
      break;
    case Instruction::And:
      if (!c || c == ones)
        return c ? x : y;
      if (auto *z = dyn_cast<ZExtInst>(x); z && isInt(z->getSrcTy())) {
        uint64_t kept = lowBits(z->getSrcTy()->getIntegerBitWidth());
        if ((c & kept) == kept)
          return x;
      }
      break;
    case Instruction::Mul:
      if (c <= 1)
        return c ? x : y;
      break;
    case Instruction::UDiv:
    case Instruction::SDiv:
      if (c == 1)
        return x;
      break;
    case Instruction::URem:
    case Instruction::SRem:
      if (c == 1)
        return getInt(t, 0);
      break;
    default:
      break;
    }
  } else if (cx && cx->isZero()) {
    if (i->isIntDivRem() || i->isShift())
      return x;
  }
  if (x == y)
    switch (opc) {
    case Instruction::And:
    case Instruction::Or:
      return x;
    case Instruction::Xor:
    case Instruction::Sub:
    case Instruction::URem:
    case Instruction::SRem:
      return getInt(t, 0);
    case Instruction::UDiv:
    case Instruction::SDiv:
      return getInt(t, 1);
    default:
      break;
    }
  auto other = [&](Value *v, unsigned inner, Value *known) -> Value * {
    auto *bo = dyn_cast<BinaryOperator>(v);
    if (!bo || bo->getOpcode() != inner)
      return nullptr;
    if (bo->getOperand(1) == known)
      return bo->getOperand(0);
    return inner != Instruction::Sub && bo->getOperand(0) == known ? bo->getOperand(1) : nullptr;
  };
  if (opc == Instruction::Add) {
    if (Value *r = other(x, Instruction::Sub, y))
      return r;
    return other(y, Instruction::Sub, x);
  }
  if (opc == Instruction::Sub)
    return other(x, Instruction::Add, y);
  if (opc == Instruction::Xor) {
    if (Value *r = other(x, Instruction::Xor, y))
      return r;
    return other(y, Instruction::Xor, x);
  }
  return nullptr;
}

static Value *simplifyCast(CastInst *i) {
  Value *x = i->getOperand(0);
  Type *t = i->getType(), *from = x->getType();
  unsigned opc = i->getOpcode();
  auto *c = asInt(x);
  if (c && isInt(t))
    return getInt(t, opc == Instruction::SExt ? uint64_t(c->getSExtValue()) : c->getZExtValue());
  auto *cf = isFloat(from) ? dyn_cast<ConstantFP>(x) : nullptr;
  if (opc == Instruction::BitCast) {
    if (t == from)
      return x;
    if (c && isFloat(t))
      return ConstantFP::get(t->getContext(), APFloat(t->getFltSemantics(), c->getValue()));
    if (cf && isInt(t))
      return ConstantInt::get(t->getContext(), cf->getValueAPF().bitcastToAPInt());
  }
  if (cf && isFloat(t) && (opc == Instruction::FPExt || opc == Instruction::FPTrunc))
    return classify(from, getFloat(cf)) == FP_SUBNORMAL ? nullptr : getFloatConst(t, getFloat(cf));
  if (c && isFloat(t) && (opc == Instruction::SIToFP || opc == Instruction::UIToFP)) {
    int64_t v = opc == Instruction::SIToFP ? c->getSExtValue() : int64_t(c->getZExtValue());
    if (v >= (opc == Instruction::SIToFP ? -(1ll << 53) : 0) && v <= 1ll << 53)
      return getFloatConst(t, double(v));
  }
  if (opc == Instruction::Trunc && isa<ZExtInst, SExtInst>(x) && cast<CastInst>(x)->getSrcTy() == t)
    return cast<CastInst>(x)->getOperand(0);
  return nullptr;
}

static uint64_t takeOffset(const DataLayout &dl, Value *&ptr) {
  uint64_t offset = 0;
  if (auto *gep = dyn_cast<GetElementPtrInst>(ptr); gep && gep->getNumIndices() == 1)
    if (auto *index = dyn_cast<ConstantInt>(gep->getOperand(1))) {
      offset = index->getSExtValue() * dl.getTypeAllocSize(gep->getSourceElementType());
      ptr = gep->getPointerOperand();
    }
  if (isa<Constant>(ptr)) {
    APInt more(64, 0);
    ptr = ptr->stripAndAccumulateConstantOffsets(dl, more, /*AllowNonInbounds=*/true);
    offset += more.getZExtValue();
  }
  return offset;
}

static Value *simplifyICmp(const DataLayout &dl, ICmpInst *i) {
  CmpInst::Predicate p = i->getPredicate();
  Value *x = i->getOperand(0), *y = i->getOperand(1);
  Type *t = i->getType(), *compared = x->getType();
  if (!isInt(t))
    return nullptr;
  if (x == y)
    return getInt(t, CmpInst::isTrueWhenEqual(p));
  if (!isInt(compared)) {
    if (!CmpInst::isEquality(p) || !compared->isPointerTy())
      return nullptr;
    if (isa<ConstantPointerNull>(x))
      std::swap(x, y);
    auto *go = dyn_cast<GlobalObject>(x);
    if (isa<ConstantPointerNull>(y) && (isa<AllocaInst>(x) || (go && !go->hasExternalWeakLinkage() &&
                                                               !go->isAbsoluteSymbolRef() && !go->getAddressSpace())))
      return getInt(t, p == CmpInst::ICMP_NE);
    uint64_t c1 = takeOffset(dl, x), c2 = takeOffset(dl, y);
    return x == y ? getInt(t, (c1 == c2) == (p == CmpInst::ICMP_EQ)) : nullptr;
  }
  if (isa<ConstantInt>(x)) {
    std::swap(x, y);
    p = CmpInst::getSwappedPredicate(p);
  }
  auto *cy = dyn_cast<ConstantInt>(y);
  if (!cy)
    return nullptr;
  if (auto *cx = dyn_cast<ConstantInt>(x))
    return getInt(t, ICmpInst::compare(cx->getValue(), cy->getValue(), p));
  uint64_t c = cy->getZExtValue();
  unsigned bits = compared->getIntegerBitWidth();
  uint64_t min = 1ull << (bits - 1), max = min - 1, ones = lowBits(bits);
  switch (p) {
  case CmpInst::ICMP_ULT:
  case CmpInst::ICMP_UGE:
    if (c == 0)
      return getInt(t, p == CmpInst::ICMP_UGE);
    break;
  case CmpInst::ICMP_UGT:
  case CmpInst::ICMP_ULE:
    if (c == ones)
      return getInt(t, p == CmpInst::ICMP_ULE);
    break;
  case CmpInst::ICMP_SLT:
  case CmpInst::ICMP_SGE:
    if (c == min)
      return getInt(t, p == CmpInst::ICMP_SGE);
    break;
  case CmpInst::ICMP_SGT:
  case CmpInst::ICMP_SLE:
    if (c == max)
      return getInt(t, p == CmpInst::ICMP_SLE);
    break;
  default:
    break;
  }
  if (auto *z = dyn_cast<ZExtInst>(x); z && isInt(z->getSrcTy()))
    if (c > lowBits(z->getSrcTy()->getIntegerBitWidth()) && !CmpInst::isSigned(p))
      return getInt(t, p == CmpInst::ICMP_NE || p == CmpInst::ICMP_ULT || p == CmpInst::ICMP_ULE);
  return nullptr;
}

static Value *simplifyFCmp(FCmpInst *i) {
  auto *cx = dyn_cast<ConstantFP>(i->getOperand(0)), *cy = dyn_cast<ConstantFP>(i->getOperand(1));
  if (!cx || !cy || !isFloat(cx->getType()) || !isInt(i->getType()))
    return nullptr;
  double a = getFloat(cx), b = getFloat(cy);
  if (classify(cx->getType(), a) == FP_SUBNORMAL || classify(cx->getType(), b) == FP_SUBNORMAL)
    return nullptr;
  unsigned outcome = std::isunordered(a, b) ? 8 : a == b ? 1 : a > b ? 2 : 4;
  return getInt(i->getType(), (i->getPredicate() & outcome) != 0);
}

static Value *simplifySelect(SelectInst *i) {
  Value *c = i->getCondition(), *x = i->getTrueValue(), *y = i->getFalseValue();
  if (auto *cc = dyn_cast<ConstantInt>(c))
    return cc->isZero() ? y : x;
  if (x == y)
    return x;
  auto *cx = asInt(x), *cy = asInt(y);
  if (cx && cy && i->getType() == c->getType() && !cx->isZero() && cy->isZero())
    return c;
  return nullptr;
}

static Value *simplifyGEP(const DataLayout &dl, GetElementPtrInst *i) {
  auto *index = asInt(i->getOperand(1));
  if (!index)
    return nullptr;
  Value *base = i->getPointerOperand();
  uint64_t c = index->getZExtValue();
  if (!c)
    return base;
  if (!isa<Constant>(base))
    return nullptr;
  int64_t first = 0;
  GEPNoWrapFlags flags = i->getNoWrapFlags();
  Constant *symbol = dyn_cast<GlobalValue>(base);
  if (auto *gep = dyn_cast<GEPOperator>(base); gep && !symbol) {
    auto *k = dyn_cast<ConstantInt>(gep->getOperand(1));
    if (!k || gep->getNumOperands() != 2 || gep->getInRange())
      return nullptr;
    symbol = dyn_cast<GlobalValue>(gep->getPointerOperand());
    first = k->getSExtValue() * int64_t(dl.getTypeAllocSize(gep->getSourceElementType()));
    flags = mergeOffsetFlags(flags, gep->getNoWrapFlags());
  }
  if (!symbol || first != int32_t(first))
    return nullptr;
  int64_t offset = first + int64_t(c * dl.getTypeAllocSize(i->getSourceElementType()));
  if (offset != int32_t(offset))
    return nullptr;
  if (!offset)
    return symbol;
  return ConstantExpr::getPtrAdd(symbol, ConstantInt::getSigned(dl.getIndexType(i->getType()), offset), flags);
}

static Value *simplifyExtractElement(ExtractElementInst *i) {
  auto *index = asInt(i->getIndexOperand());
  if (!index)
    return nullptr;
  Value *v = i->getVectorOperand();
  while (auto *insert = dyn_cast<InsertElementInst>(v)) {
    auto *k = asInt(insert->getOperand(2));
    if (!k)
      return nullptr;
    if (k->getZExtValue() == index->getZExtValue())
      return insert->getOperand(1);
    v = insert->getOperand(0);
  }
  return nullptr;
}

static Value *simplifyExtractValue(ExtractValueInst *i) {
  ArrayRef<unsigned> wanted = i->getIndices();
  for (auto *insert = dyn_cast<InsertValueInst>(i->getAggregateOperand()); insert;
       insert = dyn_cast<InsertValueInst>(insert->getAggregateOperand())) {
    ArrayRef<unsigned> inserted = insert->getIndices();
    auto [a, b] = std::mismatch(wanted.begin(), wanted.end(), inserted.begin(), inserted.end());
    if (a == wanted.end() && b == inserted.end())
      return insert->getInsertedValueOperand();
    if (a == wanted.end() || b == inserted.end())
      return nullptr;
  }
  return nullptr;
}

static Value *simplifyPhi(PHINode *i) {
  Value *same = nullptr;
  for (Value *v : i->incoming_values())
    if (v != i && v != same) {
      if (same)
        return nullptr;
      same = v;
    }
  return same;
}

// The constant data from `ptr` on.
static StringRef getData(const DataLayout &dl, Value *ptr) {
  if (!isa<Constant>(ptr))
    return {};
  uint64_t offset = takeOffset(dl, ptr);
  auto *gv = dyn_cast<GlobalVariable>(ptr);
  if (!gv || !gv->isConstant() || !gv->hasDefinitiveInitializer())
    return {};
  auto *data = dyn_cast<ConstantDataSequential>(gv->getInitializer());
  return data ? data->getRawDataValues().drop_front(std::min(offset, data->getRawDataValues().size())) : StringRef();
}

static Value *simplifyLoad(const DataLayout &dl, LoadInst *i) {
  Type *t = i->getType();
  if (i->isVolatile() || !(isInt(t) || isFloat(t)))
    return nullptr;
  uint32_t bits = t->getPrimitiveSizeInBits(), size = bits / 8;
  StringRef data = getData(dl, i->getPointerOperand());
  if (bits % 8 || !isPowerOf2_32(size) || data.size() < size)
    return nullptr;
  uint64_t v = 0;
  for (uint32_t j = size; j--;)
    v = v << 8 | uint8_t(data[j]);
  if (isInt(t))
    return getInt(t, v);
  return ConstantFP::get(t, APFloat(t->getFltSemantics(), APInt(bits, v)));
}

bool isLibraryCall(CallTable &calls, const CallBase &cb, miniopt::Intrinsic kind) {
  return calls.get(cb).kind == kind && !cb.getFunction()->hasFnAttribute("no-builtins");
}

// strlen of constant data.
static Value *simplifyCall(const DataLayout &dl, CallTable &calls, CallInst *i) {
  if (i->arg_size() != 1 || !isa<Constant>(i->getArgOperand(0)) ||
      !isLibraryCall(calls, *i, miniopt::Intrinsic::Strlen))
    return nullptr;
  size_t length = getData(dl, i->getArgOperand(0)).find('\0');
  return length == StringRef::npos ? nullptr : getInt(i->getType(), length);
}

Value *simplify(const DataLayout &dl, CallTable &calls, Instruction *i) {
  if (auto *bo = dyn_cast<BinaryOperator>(i))
    return simplifyBinary(bo);
  if (auto *cast = dyn_cast<CastInst>(i))
    return simplifyCast(cast);
  switch (i->getOpcode()) {
  case Instruction::ICmp:
    return simplifyICmp(dl, cast<ICmpInst>(i));
  case Instruction::FCmp:
    return simplifyFCmp(cast<FCmpInst>(i));
  case Instruction::Select:
    return simplifySelect(cast<SelectInst>(i));
  case Instruction::GetElementPtr:
    return simplifyGEP(dl, cast<GetElementPtrInst>(i));
  case Instruction::ExtractElement:
    return simplifyExtractElement(cast<ExtractElementInst>(i));
  case Instruction::ExtractValue:
    return simplifyExtractValue(cast<ExtractValueInst>(i));
  case Instruction::PHI:
    return simplifyPhi(cast<PHINode>(i));
  case Instruction::Load:
    return simplifyLoad(dl, cast<LoadInst>(i));
  case Instruction::Call:
    return simplifyCall(dl, calls, cast<CallInst>(i));
  case Instruction::Freeze: {
    Value *x = i->getOperand(0);
    return asInt(x) || isa<ConstantPointerNull>(x) || (isa<ConstantFP>(x) && isFloat(x->getType())) ? x : nullptr;
  }
  default:
    return nullptr;
  }
}
} // namespace arm
