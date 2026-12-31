//===- TraceVariables.cpp - Let a program report its variables ------------===//
// -sync puts a call of trace_sync before each statement. Otherwise, after each
// such call, the program reports each integer or floating point part of a
// variable whose location the debug records give. tools/debug-values.py
// compares the reports of the unoptimized and of the optimized program.
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/IR/DebugInfo.h"
#include "llvm/IR/DebugProgramInstruction.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Option/LibraryOptions.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/LibraryOptionsContext.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/ToolOutputFile.h"
#include <map>

using namespace llvm;

#define OPTIONS_STRUCT_DECL
#define OPTIONS_STRUCT_DEFS
#include "TraceVariablesOptions.inc"

// Bits of a variable.
struct Part {
  uint64_t begin, size;
};

// What the expression of a record does to its value.
struct Expression {
  uint64_t offset = 0;
  bool is_indirect = false, is_known = true;
};

static void collectParts(const DIType *t, uint64_t begin, SmallVectorImpl<Part> &parts) {
  if (!t || parts.size() >= 32)
    return;
  uint64_t size = t->getSizeInBits();
  if (auto *basic = dyn_cast<DIBasicType>(t)) {
    if (size && size <= 64 && size % 8 == 0)
      parts.push_back({begin, size});
  } else if (auto *derived = dyn_cast<DIDerivedType>(t)) {
    if (derived->isStaticMember() || derived->isBitField())
      return;
    switch (derived->getTag()) {
    case dwarf::DW_TAG_member:
    case dwarf::DW_TAG_inheritance:
      if (derived->getFlags() & DINode::FlagVirtual)
        return;
      return collectParts(derived->getBaseType(), begin + derived->getOffsetInBits(), parts);
    case dwarf::DW_TAG_typedef:
    case dwarf::DW_TAG_const_type:
    case dwarf::DW_TAG_volatile_type:
      return collectParts(derived->getBaseType(), begin, parts);
    default:
      return;
    }
  } else if (auto *composite = dyn_cast<DICompositeType>(t)) {
    switch (composite->getTag()) {
    case dwarf::DW_TAG_enumeration_type:
      if (size && size <= 64)
        parts.push_back({begin, size});
      return;
    case dwarf::DW_TAG_structure_type:
    case dwarf::DW_TAG_class_type:
      for (const DINode *e : composite->getElements())
        if (auto *member = dyn_cast_or_null<DIDerivedType>(e))
          collectParts(member, begin, parts);
      return;
    default:
      return;
    }
  }
}

static Expression parse(const DbgVariableRecord &r) {
  Expression e;
  if (r.hasArgList() || r.isKillLocation()) {
    e.is_known = false;
    return e;
  }
  std::optional<uint64_t> constant;
  for (auto op : r.getExpression()->expr_ops())
    switch (op.getOp()) {
    case dwarf::DW_OP_plus_uconst:
      e.offset += op.getArg(0);
      e.is_known &= !e.is_indirect;
      break;
    case dwarf::DW_OP_constu:
      constant = op.getArg(0);
      break;
    case dwarf::DW_OP_plus:
    case dwarf::DW_OP_minus:
      e.is_known &= constant && !e.is_indirect;
      e.offset += op.getOp() == dwarf::DW_OP_plus ? constant.value_or(0) : -constant.value_or(0);
      constant.reset();
      break;
    case dwarf::DW_OP_deref:
      e.is_known &= !e.is_indirect;
      e.is_indirect = true;
      break;
    case dwarf::DW_OP_stack_value:
    case dwarf::DW_OP_LLVM_fragment:
      break;
    default:
      e.is_known = false;
    }
  e.is_known &= !constant;
  return e;
}

static void insertSyncs(Module &m) {
  FunctionCallee sync =
      m.getOrInsertFunction("trace_sync", Type::getVoidTy(m.getContext()), Type::getInt32Ty(m.getContext()));
  auto *callee = cast<Function>(sync.getCallee());
  callee->setDoesNotThrow();
  callee->setWillReturn();
  callee->setMemoryEffects(MemoryEffects::inaccessibleMemOnly());
  for (Function &f : m)
    for (BasicBlock &bb : f) {
      unsigned line = 0;
      for (Instruction &i : make_early_inc_range(bb)) {
        const DebugLoc &loc = i.getDebugLoc();
        if (isa<PHINode, AllocaInst, LandingPadInst>(i) || !loc || !loc.getLine() || loc.getLine() == line)
          continue;
        line = loc.getLine();
        CallInst::Create(sync, {ConstantInt::get(Type::getInt32Ty(m.getContext()), line)}, "", i.getIterator())
            ->setDebugLoc(loc);
      }
    }
}

namespace {
class Tracer {
  Module &m;
  Function &f;
  DominatorTree dt;
  IRBuilder<> irb;
  Type *i64, *i1;
  FunctionCallee trace;
  // Allocas for a part. `value` has the value that a #dbg_value gives. `address` points to the part: to `value`, or to
  // the memory of the variable. `is_known` is false if the last record gives neither.
  struct Shadow {
    AllocaInst *value, *address, *is_known;
  };
  struct Variable {
    SmallVector<Part> parts;
    SmallVector<Shadow> shadows;
    SmallVector<DbgVariableRecord *> addresses;
  };
  using Key = std::pair<const DILocalVariable *, const DILocation *>;
  std::map<Key, Variable> variables;

  void addValue(const DbgVariableRecord &r, Instruction *at, Variable &v);
  Value *loadPart(const DbgVariableRecord &r, Instruction *at, Part p);

public:
  explicit Tracer(Function &f)
      : m(*f.getParent()), f(f), dt(f), irb(*f.getParent()), i64(irb.getInt64Ty()), i1(irb.getInt1Ty()),
        trace(m.getOrInsertFunction("trace_value", irb.getVoidTy(), irb.getPtrTy(), i64, i64)) {}
  void run();
};
} // namespace

static DbgVariableFragmentInfo fragmentOf(const DbgVariableRecord &r) {
  auto fragment = r.getFragment();
  return fragment ? *fragment : DbgVariableFragmentInfo(r.getVariable()->getSizeInBits().value_or(0), 0);
}

void Tracer::addValue(const DbgVariableRecord &r, Instruction *at, Variable &v) {
  irb.SetInsertPoint(at);
  Expression e = parse(r);
  auto fragment = fragmentOf(r);
  Value *value = nullptr, *address = nullptr;
  unsigned bits = 0;
  if (e.is_known && e.is_indirect && r.getValue()->getType()->isPointerTy() &&
      (!isa<Instruction>(r.getValue()) || dt.dominates(cast<Instruction>(r.getValue()), at)))
    address = irb.CreatePtrAdd(r.getValue(), irb.getInt64(e.offset));
  if (e.is_known && !e.is_indirect) {
    value = r.getValue();
    bits = m.getDataLayout().getTypeSizeInBits(value->getType());
    bool is_dominated = !isa<Instruction>(value) || dt.dominates(cast<Instruction>(value), at);
    if (!is_dominated || !(value->getType()->isIntegerTy() || value->getType()->isFloatingPointTy()))
      value = nullptr;
    else
      value = irb.CreateBitCast(value, irb.getIntNTy(bits));
  }
  for (auto [p, shadow] : zip(v.parts, v.shadows)) {
    if (p.begin + p.size <= fragment.OffsetInBits || p.begin >= fragment.OffsetInBits + fragment.SizeInBits)
      continue;
    uint64_t skipped = p.begin - fragment.OffsetInBits;
    bool is_known = (address || (value && skipped < bits)) && p.begin >= fragment.OffsetInBits &&
                    p.begin + p.size <= fragment.OffsetInBits + fragment.SizeInBits;
    irb.CreateStore(is_known && address ? irb.CreateIsNotNull(r.getValue()) : irb.getInt1(is_known), shadow.is_known);
    if (!is_known)
      continue;
    irb.CreateStore(address ? irb.CreatePtrAdd(address, irb.getInt64(skipped / 8)) : shadow.value, shadow.address);
    if (address)
      continue;
    Value *x = irb.CreateAdd(value, ConstantInt::get(value->getType(), e.offset, false, true));
    x = irb.CreateZExtOrTrunc(irb.CreateLShr(x, skipped), i64);
    irb.CreateStore(irb.CreateFreeze(x), shadow.value);
  }
}

Value *Tracer::loadPart(const DbgVariableRecord &r, Instruction *at, Part p) {
  Expression e = parse(r);
  auto fragment = fragmentOf(r);
  if (!e.is_known || p.begin < fragment.OffsetInBits || p.begin + p.size > fragment.OffsetInBits + fragment.SizeInBits)
    return nullptr;
  Value *address = r.getValue();
  if (auto *i = dyn_cast<Instruction>(address); i && !dt.dominates(i, at))
    return nullptr;
  address = irb.CreatePtrAdd(address, irb.getInt64(e.offset));
  if (e.is_indirect)
    address = irb.CreateLoad(irb.getPtrTy(), address);
  address = irb.CreatePtrAdd(address, irb.getInt64((p.begin - fragment.OffsetInBits) / 8));
  return irb.CreateZExt(irb.CreateAlignedLoad(irb.getIntNTy(p.size), address, Align(1)), i64);
}

void Tracer::run() {
  SmallVector<CallInst *> syncs;
  SmallVector<std::pair<DbgVariableRecord *, Instruction *>> values;
  for (Instruction &i : instructions(f)) {
    if (auto *call = dyn_cast<CallInst>(&i);
        call && call->getCalledFunction() && call->getCalledFunction()->getName() == "trace_sync")
      syncs.push_back(call);
    for (DbgVariableRecord &r : filterDbgVars(i.getDbgRecordRange())) {
      Variable &v = variables[{r.getVariable(), r.getDebugLoc().getInlinedAt()}];
      if (r.isDbgDeclare())
        v.addresses.push_back(&r);
      else
        values.push_back({&r, &i});
    }
  }
  if (syncs.empty())
    return;
  irb.SetInsertPoint(&f.getEntryBlock().front());
  for (auto &[key, v] : variables) {
    collectParts(key.first->getType(), 0, v.parts);
    for (unsigned i = 0; i != v.parts.size(); ++i) {
      v.shadows.push_back({irb.CreateAlloca(i64), irb.CreateAlloca(irb.getPtrTy()), irb.CreateAlloca(i1)});
      irb.CreateStore(v.shadows.back().value, v.shadows.back().address);
      irb.CreateStore(irb.getFalse(), v.shadows.back().is_known);
    }
  }
  for (auto [r, i] : values)
    addValue(*r, i, variables[{r->getVariable(), r->getDebugLoc().getInlinedAt()}]);

  for (CallInst *sync : syncs) {
    const DILocation *loc = sync->getDebugLoc();
    if (!loc)
      continue;
    auto contains = [&](const DIScope *scope) {
      for (const DIScope *s = loc->getScope(); s; s = s->getScope())
        if (s == scope)
          return true;
        else if (isa<DISubprogram>(s))
          return false;
      return false;
    };
    for (auto &[key, v] : variables) {
      const DILocalVariable *variable = key.first;
      if (v.parts.empty() || key.second != loc->getInlinedAt() || !contains(variable->getScope()) ||
          (!variable->isParameter() && variable->getLine() >= loc->getLine()))
        continue;
      std::string name = (variable->getScope()->getSubprogram()->getName() + ":" + variable->getName() + ":" +
                          Twine(variable->getLine()))
                             .str();
      for (char &c : name)
        c = c == ' ' ? '_' : c;
      for (auto [p, shadow] : zip(v.parts, v.shadows)) {
        irb.SetInsertPoint(sync->getNextNode());
        Constant *text = irb.CreateGlobalString(name + "+" + std::to_string(p.begin / 8));
        Value *x = nullptr;
        for (DbgVariableRecord *r : v.addresses)
          if (!x)
            x = loadPart(*r, sync, p);
        Value *is_known = irb.CreateLoad(i1, shadow.is_known);
        Value *address = irb.CreateSelect(is_known, irb.CreateLoad(irb.getPtrTy(), shadow.address), shadow.value);
        Value *value = irb.CreateZExt(irb.CreateAlignedLoad(irb.getIntNTy(p.size), address, Align(1)), i64);
        value = irb.CreateSelect(is_known, value, x ? x : irb.getInt64(0));
        is_known = x ? irb.getTrue() : is_known;
        irb.CreateCall(trace, {irb.CreateSelect(is_known, text, Constant::getNullValue(irb.getPtrTy())), value,
                               irb.getInt64(p.size)});
      }
    }
  }
}

int main(int argc, char **argv) {
  InitLLVM x(argc, argv);
  // Only cl::opt can be positional.
  cl::opt<std::string> input_file(cl::Positional, cl::Required, cl::desc("<bitcode>"));
  static constexpr opt::LibraryOptionsParser parser(std::in_place_type<TraceVariablesOptions>);
  cl::LibraryOptionsContext library_options;
  cl::parseCommandLineOptions(library_options, {&parser}, ArrayRef(argv, argc), "let a program report its variables\n");
  const TraceVariablesOptions &options = library_options.get<TraceVariablesOptions>();
  if (options.output_file.empty()) {
    errs() << "trace-variables: -o is required\n";
    return 1;
  }
  LLVMContext ctx(&library_options);
  SMDiagnostic err;
  std::unique_ptr<Module> m = parseIRFile(input_file, err, ctx);
  if (!m) {
    err.print("trace-variables", errs());
    return 1;
  }
  if (options.add_syncs) {
    insertSyncs(*m);
  } else {
    for (Function &f : *m) {
      // A variable is still in scope after the end of its lifetime.
      for (Instruction &i : make_early_inc_range(instructions(f)))
        if (i.isLifetimeStartOrEnd())
          i.eraseFromParent();
      if (!f.isDeclaration() && f.getSubprogram())
        Tracer(f).run();
    }
  }
  if (verifyModule(*m, &errs()))
    return 1;
  std::error_code ec;
  ToolOutputFile out(options.output_file, ec, sys::fs::OF_None);
  if (ec) {
    errs() << ec.message() << '\n';
    return 1;
  }
  WriteBitcodeToFile(*m, out.os());
  out.keep();
}
