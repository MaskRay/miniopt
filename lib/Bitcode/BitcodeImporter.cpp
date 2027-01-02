//===- BitcodeImporter.cpp - Functions from bitcode -----------------------===//
#include "Bitcode/Bitcode.h"
#include "Bitcode/BitcodeCodes.h"

namespace miniopt {
using namespace bitcode;

constexpr unsigned max_operands = 1u << 20;

// An alignment as its logarithm + 1. LLVM has none above 1 << 32.
static bool isAlignment(uint64_t x) { return x - 1 <= 32; }

// Without LLVM's bit 0, which old versions wrote for all flags.
static unsigned toFMF(uint64_t flags) { return (flags & 0x7e) | (flags >> 7 & 1); }

static unsigned toGEPFlags(uint64_t flags) {
  return (flags & 1 ? InBounds : 0) | (flags & 3 ? NSW : 0) | (flags & 4 ? NUW : 0);
}

//===----------------------------------------------------------------------===//
// Records, in the order of the file
//===----------------------------------------------------------------------===//

const char *BitcodeImporter::import(uint32_t function, Func &f) {
  body = &b.bodies[function];
  out = &f;
  failure = nullptr;
  fields.clear();
  insts.clear();
  records.clear();
  block_starts.clear();
  value_types.clear();
  local_constants.clear();
  local_fields.clear();
  global_constants.clear();
  instance_ids.clear();
  first_local = b.numValues();
  while (module_ops.size() < first_local)
    module_ops.push(OpId::None);

  const Bitcode::Global &g = b.globals[body->global];
  auto has_attribute = [&](auto key) { return b.findAttribute(g.attributes, Bitcode::function_index, key) != nullptr; };
  is_freestanding = has_attribute(std::string_view("no-builtins"));
  f.is_null_valid = has_attribute(unsigned(AttrNullPointerIsValid));
  std::span<const uint64_t> type = b.fieldsOf(b.types[g.type]);
  if (type.size() < 2)
    return "malformed type";
  num_args = type.size() - 2;
  value_types.append(type.subspan(2));

  if (readBody()) {
    num_insts += insts.size();
    local_ops.assign(value_types.size(), OpId::None);
    phis.clear();
    createArgs();
    createBlocks();
    for (uint32_t block : rpo)
      for (uint32_t i = block_starts[block]; i != endOf(block) && !failure; ++i)
        createOp(i, block_ids[block]);
    if (!failure)
      setPhiOperands();
    if (!failure)
      findCaptures();
  }
  for (uint32_t v : used_module_ops)
    module_ops[v] = OpId::None;
  used_module_ops.clear();
  return failure;
}

uint32_t BitcodeImporter::typeOf(uint32_t value) const {
  if (value >= first_local)
    return value - first_local < value_types.size() ? value_types[value - first_local] : none;
  return value < b.globals.size() ? b.ptr_type : b.constant(value).type;
}

template <class Fn> void BitcodeImporter::forEachSuccessor(const Inst &i, Fn fn) const {
  std::span<const uint64_t> f = fields.slice(i.fields);
  if (i.code == InstBr) {
    fn(f[0]);
    if (f.size() > 1)
      fn(f[1]);
  } else if (i.code == InstInvoke) {
    fn(f[4]);
    fn(f[5]);
  } else if (i.code == InstSwitch) {
    for (size_t j = 1; j < f.size(); j += 2)
      fn(f[j]);
  }
}

bool BitcodeImporter::readBody() {
  BitReader r = b.in.nested();
  r.pos = body->pos;
  r.enter(&b.block_abbrevs[FunctionBlock]);
  uint32_t num_blocks = 0;
  bool is_start = true, has_bundles = false;
  for (;;) {
    unsigned id = r.readItemId();
    if (r.has_failed)
      return fail("malformed bitstream");
    if (id == EndBlock)
      break;
    if (id == EnterBlock) {
      id = r.readBlockId();
      BitReader block = r.nested();
      r.skip();
      if (r.has_failed || id >= b.block_abbrevs.size())
        return fail("malformed bitstream");
      block.enter(&b.block_abbrevs[id]);
      if (id == ConstantsBlock                                   ? !readConstants(block)
          : id == MetadataBlock || id == MetadataAttachmentBlock ? !readMetadata(block)
                                                                 : id != ValueSymtabBlock && id != UseListBlock)
        return fail("block of a function");
      continue;
    }
    record.clear();
    unsigned code = r.readRecord(id, record);
    if (r.has_failed)
      return fail("malformed bitstream");
    std::span<const uint64_t> f = record;
    switch (code) {
    case DeclareBlocks:
      if (f.size() != 1 || num_blocks)
        return fail("malformed function");
      num_blocks = f[0];
      continue;
    case DebugLoc: {
      if (f.size() < 7 || !f[2] || f[6] > 7 || insts.empty())
        return fail("malformed location");
      if (f.size() > 7 && f[7])
        return fail("layers of a location");
      insts.back().location = body->first_location + body->locations.size();
      body->locations.push({uint32_t(f[0]), uint32_t(f[1]), globalNode(f[2] - 1), f[3] ? globalNode(f[3] - 1) + 1 : 0,
                            f[4] != 0, f[5] << 3 | f[6]});
      continue;
    }
    case DebugLocAgain:
      if (insts.empty() || body->locations.empty())
        return fail("malformed location");
      insts.back().location = body->first_location + body->locations.size() - 1;
      continue;
    case RecordValue:
    case RecordDeclare:
    case RecordAssign:
    case RecordValueSimple:
    case RecordLabel:
    case RecordDeclareValue: {
      if (insts.empty() || f.size() < (code == RecordLabel ? 2 : 4))
        return fail("malformed debug record");
      Slice s = fields.append(f);
      if (code == RecordValueSimple)
        fields[s.begin + 3] = uint32_t(first_local + value_types.size() - f[3]);
      Inst &last = insts.back();
      if (!last.records.size)
        last.records.begin = records.size();
      records.push({code, s});
      ++last.records.size;
      continue;
    }
    case OperandBundle:
      has_bundles = true;
      continue;
    default:
      break;
    }
    if (is_start)
      block_starts.push(insts.size());
    is_start = code == InstRet || code == InstBr || code == InstSwitch || code == InstInvoke ||
               code == InstUnreachable || code == InstResume;
    if (!readInst(code, f))
      return fail("malformed instruction");
    if (std::exchange(has_bundles, false)) {
      if (code != InstCall || fields.back() >= b.globals.size() || b.nameOf(fields.back()) != "llvm.assume")
        return fail("operand bundle");
      // An assumption may be dropped.
      insts.back().code = OperandBundle;
    }
  }
  // A branch to a block that is missing would be out of range below.
  if (block_starts.size() != num_blocks || !is_start || !num_blocks)
    return fail("malformed function");
  for (const Inst &i : insts) {
    if (i.type != none && value_types.size() > UINT32_MAX - first_local)
      return fail("size");
    std::span<const uint64_t> f = fields.slice(i.fields);
    bool ok = true;
    // The entry block has no predecessors.
    forEachSuccessor(i, [&](uint64_t block) { ok &= block && block < num_blocks; });
    for (size_t j = 2; i.code == InstPhi && j < f.size(); j += 2)
      ok &= f[j] < num_blocks;
    if (!ok)
      return fail("malformed branch");
  }
  return true;
}

// Appends the fields `s` of the next record to `to`. Returns false at the end of
// the block, or if there is something else.
static bool readRecord(BitReader &r, OwnedVec<uint64_t> &to, unsigned &code, Slice &s) {
  unsigned id = r.readItemId();
  if (id == EndBlock || r.has_failed)
    return false;
  s.begin = to.size();
  if (id == EnterBlock)
    r.has_failed = true;
  else
    code = r.readRecord(id, to);
  s.size = to.size() - s.begin;
  return !r.has_failed;
}

bool BitcodeImporter::readConstants(BitReader &r) {
  uint32_t type = none;
  unsigned code;
  Slice s;
  while (readRecord(r, local_fields, code, s)) {
    if (code == SetType) {
      type = s.size ? local_fields[s.begin] : none;
      if (type >= b.types.size() || b.types[type].code == Metadata)
        return false;
      local_fields.shrink(s.begin);
      continue;
    }
    if (type == none || !forEachValue(code, local_fields.slice(s), [](uint64_t) {}))
      return false;
    local_constants.push({type, code, s});
    value_types.push(type);
  }
  return !r.has_failed;
}

// Reads the nodes of the function or the attachments.
bool BitcodeImporter::readMetadata(BitReader &r) {
  uint32_t num_module_nodes = b.numModuleNodes(), base = body->first_node - num_module_nodes;
  OwnedVec<uint64_t> &all = body->node_fields;
  // A node may name a later one.
  uint64_t max_node = 0;
  unsigned code;
  Slice s;
  while (readRecord(r, all, code, s)) {
    const uint32_t begin = s.begin;
    if (code == MDStrings) {
      if (s.size != 2 || !body->strings.empty() || body->nodes.size() || all[begin + 1] > r.blob.size())
        return false;
      uint64_t count = all[begin], offset = all[begin + 1];
      all.shrink(begin);
      BitReader lengths(r.blob.first(offset));
      const char *chars = reinterpret_cast<const char *>(r.blob.data()) + offset;
      uint64_t rest = r.blob.size() - offset;
      for (; count; --count) {
        uint64_t size = lengths.readVBR(6);
        if (lengths.has_failed || size > rest)
          return false;
        body->strings.push({chars, size});
        chars += size, rest -= size;
      }
    } else if (code == MDAttachment) {
      // An odd number of fields: the first is an instruction.
      uint32_t first = s.size % 2;
      if (first && all[begin] >= insts.size())
        return false;
      for (uint32_t i = begin + first + 1; i < all.size(); i += 2)
        all[i] = globalNode(all[i]);
      if (first)
        insts[all[begin]].attachments = {begin + 1, s.size - 1};
      else
        body->attachments.append(all.slice(s));
    } else {
      bool ok = forEachNode(code, all.slice(s), [&](uint64_t &x, unsigned plus_one) {
        if (x >= uint64_t(num_module_nodes) + plus_one) {
          max_node = std::max(max_node, x - plus_one);
          x += base;
        }
      });
      if (!ok)
        return false;
      body->nodes.push({code, s});
    }
  }
  return !r.has_failed && (!max_node || max_node - num_module_nodes < body->numNodes());
}

// Appends an instruction whose values are absolute numbers. Its fields are
//   Binop: a, b, opcode, flags      Cast: a, opcode, flags    Unop, Freeze, Resume: a, flags
//   GEP: type, flags, then a value and its type for each operand
//   VSelect: condition, a, b, flags  ExtractElt, InsertElt, ShuffleVec: the operands
//   Cmp2: a, b, predicate, flags    Ret: the operand if any
//   Br: target, or the targets and the condition  Switch: condition, default, then value and block
//   Call, Invoke: attributes, convention, flags, function type, normal, unwind, arguments, callee
//   Phi: flags, then value and block  Alloca: type, size, flags
//   Load: address, alignment, volatile  Store: address, value, alignment, volatile
//   ExtractVal, InsertVal: number of operands, the operands, the indices
//   LandingPad: cleanup, clauses
//   atomic: number of operands, the operands as LLVM orders them, all else
bool BitcodeImporter::readInst(unsigned code, std::span<const uint64_t> r) {
  uint32_t next = first_local + value_types.size(), begin = fields.size();
  size_t n = 0;
  bool ok = true;
  auto field = [&]() -> uint64_t { return n < r.size() ? r[n++] : (ok = false, 0); };
  auto read_typed = [&](uint32_t &type) -> uint32_t {
    uint32_t v = next - uint32_t(field());
    type = v < next ? typeOf(v) : field();
    if (type >= b.types.size())
      type = 0, ok = false;
    return v;
  };
  uint32_t type, result_type = none;
  auto typed_value = [&] { fields.push(read_typed(type)); };
  auto value = [&] { fields.push(next - uint32_t(field())); };
  auto copy = [&](unsigned count) {
    while (count--)
      fields.push(field());
  };
  // Those that are 0 may be missing.
  auto flags = [&] { fields.push(n < r.size() ? r[n++] : 0); };
  auto elements_of = [&](uint32_t t) { return b.fieldsOf(b.types[t]); };
  // The type at the indices that are left.
  auto type_at_indices = [&](uint32_t t) {
    ok &= n != r.size();
    while (n != r.size() && ok) {
      uint64_t index = r[n++];
      fields.push(index);
      const Bitcode::Type &aggregate = b.types[t];
      std::span<const uint64_t> e = b.fieldsOf(aggregate);
      if (aggregate.code == ArrayType && index < UINT32_MAX)
        t = e[1];
      else if ((aggregate.code == StructAnon || aggregate.code == StructNamed) && index < e.size() - 1)
        t = e[index + 1];
      else
        ok = false;
    }
    return t;
  };
  auto comparison_type = [&](uint32_t t) {
    return b.types[t].code == Vector ? b.findVector(b.int1_type, elements_of(t)[0]) : b.int1_type;
  };

  switch (code) {
  case InstBinop:
    typed_value();
    result_type = type;
    value();
    copy(1);
    flags();
    break;
  case InstCast:
    typed_value();
    result_type = field();
    copy(1);
    flags();
    break;
  case InstUnop:
    typed_value();
    result_type = type;
    ok &= field() == 0;
    flags();
    break;
  case InstFreeze:
    typed_value();
    result_type = type;
    fields.push(0);
    break;
  case InstResume:
    typed_value();
    fields.push(0);
    break;
  case InstGEP: {
    uint64_t gep_flags = field();
    copy(1);
    fields.push(gep_flags);
    while (n != r.size() && ok) {
      typed_value();
      fields.push(type);
      if (b.types[type].code == Vector)
        return fail("vector of pointers");
    }
    ok &= fields.size() - begin >= 4 && fields[begin] < b.types.size();
    result_type = b.ptr_type;
    if (ok && fields[begin + 3] != result_type)
      return fail("address space");
    break;
  }
  case InstVSelect: {
    typed_value();
    result_type = type;
    value();
    typed_value();
    uint32_t cond = fields.pop(), no = fields.pop(), yes = fields.pop();
    fields.append({cond, yes, no});
    flags();
    break;
  }
  case InstExtractElt:
    typed_value();
    ok &= b.types[type].code == Vector;
    result_type = ok ? elements_of(type)[1] : 0;
    typed_value();
    break;
  case InstInsertElt:
    typed_value();
    result_type = type;
    value();
    typed_value();
    break;
  case InstShuffleVec: {
    typed_value();
    uint32_t from = type;
    value();
    typed_value();
    ok &= b.types[from].code == Vector && b.types[type].code == Vector && b.types[type].fields.size == 2;
    result_type = ok ? b.findVector(elements_of(from)[1], elements_of(type)[0]) : 0;
    break;
  }
  case InstCmp2:
    typed_value();
    result_type = comparison_type(type);
    value();
    copy(1);
    ok &= fields.back() < 16 || fields.back() - 32 < 10;
    flags();
    break;
  case InstRet:
    if (!r.empty())
      typed_value();
    break;
  case InstBr:
    copy(1);
    if (r.size() > 1) {
      copy(1);
      value();
    }
    break;
  case InstSwitch:
    field();
    value();
    copy(1);
    while (n != r.size() && ok)
      copy(2);
    break;
  case InstInvoke:
  case InstCall: {
    bool is_invoke = code == InstInvoke;
    uint64_t list = field(), convention = field(), normal = 0, unwind = 0, fmf = 0;
    if (is_invoke) {
      normal = field();
      unwind = field();
      ok &= convention >> InvokeExplicitType & 1;
    } else {
      if (convention >> CallFMF & 1)
        fmf = field();
      ok &= convention >> CallExplicitType & 1;
    }
    uint64_t function_type = field();
    if (function_type >= b.types.size() || b.types[function_type].code != FunctionType)
      return false;
    fields.append({list, convention, fmf, function_type, normal, unwind});
    uint32_t callee = read_typed(type);
    std::span<const uint64_t> f = elements_of(function_type);
    for (uint64_t param : f.subspan(2)) {
      ok &= b.types[param].code != Label;
      value();
    }
    while (f[0] && n != r.size() && ok)
      typed_value();
    fields.push(callee);
    if (b.types[f[1]].code != Void)
      result_type = f[1];
    if (f.size() > max_operands)
      return false;
    break;
  }
  case InstUnreachable:
    break;
  case InstPhi: {
    result_type = field();
    fields.push(r.size() % 2 ? 0 : r.back());
    for (; n + 1 < r.size(); ++n) {
      uint64_t x = r[n++];
      fields.push(uint32_t(next - uint32_t(x & 1 ? -(x >> 1) : x >> 1)));
      fields.push(r[n]);
    }
    n = r.size();
    break;
  }
  case InstLandingPad: {
    result_type = field();
    copy(1);
    for (uint64_t count = field(); count && ok; --count) {
      field();
      typed_value();
    }
    break;
  }
  case InstAlloca: {
    copy(1);
    field();
    copy(2);
    // Not for inalloca or swifterror.
    ok &= (fields.back() & 0xe0) == 0x40 && fields[begin] < b.types.size();
    if (n != r.size())
      return fail("kind of alloca");
    result_type = b.ptr_type;
    break;
  }
  case InstLoad:
    typed_value();
    result_type = field();
    copy(2);
    ok &= isAlignment(fields[begin + 1]);
    break;
  case InstStore:
    typed_value();
    typed_value();
    copy(2);
    ok &= isAlignment(fields[begin + 2]);
    break;
  case InstExtractVal:
    fields.push(1);
    typed_value();
    result_type = type_at_indices(type);
    break;
  case InstInsertVal:
    fields.push(2);
    typed_value();
    result_type = type;
    typed_value();
    type_at_indices(result_type);
    break;
  case InstLoadAtomic:
    fields.push(1);
    typed_value();
    result_type = r.size() > n ? r[n] : none;
    break;
  case InstStoreAtomic: {
    fields.push(2);
    uint32_t ptr = read_typed(type);
    typed_value();
    fields.push(ptr);
    break;
  }
  case InstAtomicRMW:
    fields.push(2);
    typed_value();
    typed_value();
    result_type = type;
    break;
  case InstCmpXchg:
    fields.push(3);
    typed_value();
    typed_value();
    value();
    // The value and whether it was replaced.
    for (uint32_t t = 0; t != b.types.size() && result_type == none; ++t)
      if (std::span<const uint64_t> e = elements_of(t);
          b.types[t].code == StructAnon && e.size() == 3 && !e[0] && e[1] == type && e[2] == b.int1_type)
        result_type = t;
    ok &= result_type != none;
    break;
  case InstFence:
    fields.push(0);
    break;
  default:
    return fail("instruction");
  }
  if (code == InstLoadAtomic || code == InstStoreAtomic || code == InstAtomicRMW || code == InstCmpXchg ||
      code == InstFence) {
    ok &= code == InstFence || r.size() - n >= 4;
    while (n != r.size())
      fields.push(r[n++]);
  }
  if (!ok || n != r.size())
    return false;
  if (result_type != none) {
    if (result_type >= b.types.size())
      return false;
    const Bitcode::Type &t = b.types[result_type];
    if (t.code == Token)
      return fail("type");
    value_types.push(result_type);
  }
  insts.push({code, result_type, value_types.size() - 1, {begin, fields.size() - begin}, 0, {}, {}});
  return true;
}

//===----------------------------------------------------------------------===//
// Ops, in reverse post-order
//===----------------------------------------------------------------------===//

void BitcodeImporter::createArgs() {
  uint32_t list = b.globals[body->global].attributes;
  for (uint32_t i = 0; i != num_args; ++i) {
    TypeId type = TypeId(value_types[i]);
    unsigned flags = 0;
    uint64_t size = 0;
    if (b.types[value_types[i]].code == OpaquePointer) {
      auto find = [&](unsigned kind) { return b.findAttribute(list, i + 1, kind); };
      const Bitcode::Attribute *by_val = find(AttrByVal), *struct_ret = find(AttrStructRet),
                               *dereferenceable = find(AttrDereferenceable);
      if (const Bitcode::Attribute *a = find(AttrAlignment))
        flags = std::countr_zero(a->value);
      else if (struct_ret)
        flags = b.types[struct_ret->value].align;
      flags &= AlignMask;
      if (by_val || find(AttrNoAlias))
        flags |= NoAlias;
      if (by_val)
        flags |= ByVal;
      if (by_val && value_types[i] == b.ptr_type)
        size = b.allocSize(by_val->value);
      else if (!by_val && dereferenceable)
        size = dereferenceable->value;
    }
    OpId op = out->create(Opcode::Arg, type, flags, {}, i);
    out->setDereferenceable(op, std::min<uint64_t>(size, UINT32_MAX));
    local_ops[i] = op;
  }
  out->num_args = num_args;
  out->void_type = TypeId(b.void_type);
  out->index = b.info.symbols[body->global].function;
}

// Creates the blocks that the entry reaches, in the order of the file, and
// their edges. A block with phis has its predecessors in the order of the first
// phi.
void BitcodeImporter::createBlocks() {
  constexpr BlockId reached = BlockId(~1u);
  uint32_t num_blocks = block_starts.size();
  // The successors of block n begin at starts[n].
  Vec<uint32_t> starts, targets;
  Temp &temp = out->temp();
  for (uint32_t i = 0; i != num_blocks; ++i) {
    starts.push(temp, targets.size());
    forEachSuccessor(insts[endOf(i) - 1], [&](uint32_t s) { targets.push(temp, s); });
  }
  starts.push(temp, targets.size());

  block_ids.assign(num_blocks, BlockId::None);
  rpo.clear();
  struct Frame {
    uint32_t block, next;
  };
  Vec<Frame> stack;
  stack.push(temp, {0, starts[0]});
  block_ids[0] = reached;
  while (!stack.empty()) {
    Frame &top = stack.back();
    if (top.next == starts[top.block + 1]) {
      rpo.push(top.block);
      stack.pop();
      continue;
    }
    uint32_t s = targets[top.next++];
    if (block_ids[s] == BlockId::None) {
      block_ids[s] = reached;
      stack.push(temp, {s, starts[s]});
    }
  }
  std::ranges::reverse(rpo);

  for (BlockId &id : block_ids)
    if (id != BlockId::None)
      id = out->addBlock();
  auto starts_with_phi = [&](uint32_t block) { return insts[block_starts[block]].code == InstPhi; };
  Vec<BlockId> preds, succs;
  for (uint32_t n : rpo) {
    succs.clear();
    for (uint32_t s : targets.slice(starts[n], starts[n + 1] - starts[n]))
      succs.push(temp, block_ids[s]);
    out->setSuccs(block_ids[n], succs);
  }
  out->linkPreds();
  for (uint32_t n : rpo) {
    if (!starts_with_phi(n))
      continue;
    preds.clear();
    Slice s = insts[block_starts[n]].fields;
    for (uint32_t i = 2; i < s.size; i += 2)
      if (BlockId p = block_ids[fields[s.begin + i]]; p != BlockId::None)
        preds.push(temp, p);
    if (!out->orderPreds(block_ids[n], preds)) {
      fail("malformed phi");
      return;
    }
  }
}

// The constant with this number and its fields, or null.
const Bitcode::Constant *BitcodeImporter::asConstant(uint32_t value, std::span<const uint64_t> &f) const {
  if (value < b.globals.size())
    return nullptr;
  if (value < first_local) {
    const Bitcode::Constant &c = b.constant(value);
    if (!Bitcode::isData(c.code))
      f = b.constantFieldsOf(value);
    return &c;
  }
  value -= first_local + num_args;
  if (value >= local_constants.size())
    return nullptr;
  const Bitcode::Constant &c = local_constants[value];
  f = local_fields.slice(c.fields);
  return &c;
}

bool BitcodeImporter::asInteger(uint32_t value, int64_t &x) const {
  std::span<const uint64_t> f;
  const Bitcode::Constant *c = asConstant(value, f);
  if (!c || b.types[c->type].code != Integer || (c->code != Null && c->code != ConstInteger && c->code != WideInteger))
    return false;
  x = c->code == Null ? 0 : decodeSigned(f[0]);
  return true;
}

uint32_t BitcodeImporter::globalNode(uint64_t n) {
  uint32_t num_module_nodes = b.numModuleNodes();
  if (n < num_module_nodes)
    return n;
  if (n - num_module_nodes >= body->numNodes()) {
    fail("malformed metadata");
    return body->first_node;
  }
  return n - num_module_nodes + body->first_node;
}

// The number in ModuleInfo::symbols of the constant `value`.
uint32_t BitcodeImporter::globalConstant(uint32_t value) {
  if (value < first_local)
    return value;
  std::span<const uint64_t> f;
  const Bitcode::Constant *c = asConstant(value, f);
  if (!c) {
    fail("malformed constant");
    return 0;
  }
  if (global_constants.empty())
    global_constants.assign(local_constants.size(), none);
  uint32_t n = value - first_local - num_args;
  if (global_constants[n] == being_added)
    fail("malformed constant");
  if (global_constants[n] != none)
    return global_constants[n];
  global_constants[n] = being_added;
  OwnedVec<uint64_t> copy;
  forEachValue(c->code, copy.slice(copy.append(f)), [&](uint64_t &x) { x = globalConstant(x); });
  std::lock_guard lock(b.mutex);
  return global_constants[n] = b.constantId(c->type, c->code, copy);
}

OpId BitcodeImporter::constantOp(uint32_t value) {
  if (value < b.globals.size())
    return out->getConst(Opcode::ConstSymbol, TypeId(b.ptr_type), uint64_t(value) << 32);
  std::span<const uint64_t> f;
  const Bitcode::Constant *c = asConstant(value, f);
  if (!c) {
    fail("use before the definition");
    return out->getConst(Opcode::ConstPoison, TypeId(b.ptr_type), 0);
  }
  TypeId type = TypeId(c->type);
  const TypeInfo &info = b.info.types[type];
  switch (c->code) {
  case Null:
    if (info.kind == TypeKind::Int)
      return out->getConst(Opcode::ConstInt, type, 0);
    if (info.kind == TypeKind::Float)
      return out->getConst(Opcode::ConstFP, type, 0);
    if (b.types[c->type].code == OpaquePointer)
      return out->getConst(Opcode::ConstNull, type, 0);
    break;
  case Poison:
    return out->getConst(Opcode::ConstPoison, type, 0);
  case Undef: {
    // undef => freeze poison, in the entry block for all uses of `value`
    const OpId poison = out->getConst(Opcode::ConstPoison, type, 0), first = out->first(BlockId(0));
    const OpId freeze = out->create(Opcode::Freeze, type, 0, {&poison, 1});
    if (first == OpId::None)
      out->append(BlockId(0), freeze);
    else
      out->insertBefore(first, freeze);
    return freeze;
  }
  case ConstInteger:
    if (info.kind == TypeKind::Int)
      return out->getConst(Opcode::ConstInt, type, uint64_t(decodeSigned(f[0])) & lowBits(info.bits));
    break;
  case ConstFloat:
    if (info.kind == TypeKind::Float)
      return out->getConst(Opcode::ConstFP, type, f[0]);
    break;
  case CEGEP: {
    if (f[3] >= b.globals.size() || f[0] >= b.types.size())
      break;
    uint32_t t = f[0];
    int64_t offset = 0, x = 0, step = 0;
    bool is_known = true;
    for (size_t i = 5; i < f.size() && is_known; i += 2) {
      is_known = asInteger(f[i], x) && (i == 5 || b.enterPart(t, x, step));
      offset += i == 5 ? uint64_t(x) * b.allocSize(t) : uint64_t(step);
    }
    if (is_known && int32_t(offset) == offset)
      return out->getConst(Opcode::ConstSymbol, type, f[3] << 32 | uint32_t(offset), toGEPFlags(f[1]));
    break;
  }
  default:
    break;
  }
  return out->getConst(Opcode::ConstOpaque, type, uint64_t(globalConstant(value)) << 32);
}

OpId BitcodeImporter::use(uint32_t value) {
  if (value >= first_local) {
    if (value - first_local >= local_ops.size()) {
      fail("malformed value");
      value = first_local;
    }
    OpId &op = local_ops[value - first_local];
    return op != OpId::None ? op : op = constantOp(value);
  }
  OpId &op = module_ops[value];
  if (op == OpId::None) {
    op = constantOp(value);
    used_module_ops.push(value);
  }
  return op;
}

OpId BitcodeImporter::useMetadata(uint32_t node) {
  node = globalNode(node);
  OwnedVec<uint64_t> f;
  uint32_t code = b.readNode(node, f);
  if (code == MDArgList || (code == MDValue && (f.size() != 2 || f[1] >= first_local)))
    fail("metadata of a local value");
  std::lock_guard lock(b.mutex);
  uint64_t field = node;
  return out->getConst(Opcode::ConstOpaque, TypeId(b.metadata_type),
                       uint64_t(b.constantId(b.metadata_type, Bitcode::as_metadata, {&field, 1})) << 32);
}

// Uses the content of operands.
OpId BitcodeImporter::create(Opcode opc, const Inst &i, BlockId at, unsigned flags, uint32_t extra) {
  OpId id = out->create(opc, i.type == none ? out->void_type : TypeId(i.type), flags, operands, extra);
  out->append(at, id);
  return id;
}

// One op for each variable index and for each run of constant indices.
OpId BitcodeImporter::createGEP(const Inst &i, BlockId at) {
  std::span<const uint64_t> f = fields.slice(i.fields);
  unsigned flags = toGEPFlags(f[1]);
  OpId ptr = use(f[2]);
  int64_t offset = 0;
  auto add = [&](OpId index, uint32_t scale) {
    operands.clear();
    operands.push(ptr);
    operands.push(index);
    ptr = create(Opcode::GEP, i, at, flags, scale);
  };
  TypeId index_type = TypeId(b.int64_type);
  auto add_offset = [&] {
    if (offset)
      add(out->getConst(Opcode::ConstInt, index_type, offset), 1);
    offset = 0;
  };
  uint32_t t = f[0];
  for (size_t j = 4; j < f.size(); j += 2) {
    int64_t x, delta;
    if (!asInteger(f[j], x)) {
      const uint64_t scale = j == 4 ? b.allocSize(t) : b.enterElements(t);
      if (scale > UINT32_MAX)
        return fail("step of a GEP"), ptr;
      if (!scale)
        continue;
      add_offset();
      OpId id = use(f[j]);
      if (f[j + 1] != b.int64_type) {
        id = out->create(b.types[f[j + 1]].bits > 64 ? Opcode::Trunc : Opcode::SExt, index_type, 0, {&id, 1});
        out->append(at, id);
      }
      add(id, scale);
      continue;
    }
    if (j == 4)
      delta = uint64_t(x) * b.allocSize(t);
    else if (!b.enterPart(t, x, delta))
      return fail("malformed GEP"), ptr;
    if (__builtin_add_overflow(offset, delta, &offset)) {
      offset = int64_t(uint64_t(offset) - uint64_t(delta));
      add_offset();
      offset = delta;
    }
  }
  add_offset();
  return ptr;
}

uint32_t BitcodeImporter::callId(const Bitcode::Call &c) {
  uint32_t n =
      call_ids.findOrAdd(c.hash(), known_calls.size(), [&](uint32_t i) { return known_calls[i].call.isEqual(c); });
  if (n == known_calls.size()) {
    std::lock_guard lock(b.mutex);
    known_calls.push({c, b.callId(c)});
  }
  return known_calls[n].id;
}

uint32_t BitcodeImporter::tagId(uint32_t node) {
  uint32_t n = tag_ids.findOrAdd(node, known_tags.size(), [&](uint32_t i) { return known_tags[i].node == node; });
  if (n == known_tags.size()) {
    std::lock_guard lock(b.mutex);
    known_tags.push({node, b.tagId(node)});
  }
  return known_tags[n].id;
}

OpId BitcodeImporter::createCall(const Inst &i, BlockId at) {
  std::span<const uint64_t> f = fields.slice(i.fields), args = f.subspan(6, f.size() - 7);
  std::span<const uint64_t> type = b.fieldsOf(b.types[f[3]]);
  for (size_t j = 0; j != args.size(); ++j)
    if (j + 2 < type.size() && type[j + 2] == b.metadata_type)
      operands.push(useMetadata(args[j]));
    else
      operands.push(use(args[j]));
  operands.push(use(f.back()));
  uint64_t convention = f[1];
  bool is_invoke = i.code == InstInvoke;
  Bitcode::Call c{};
  c.function_type = f[3];
  c.attributes = f[0];
  c.callee = f.back() < b.globals.size() && b.globals[f.back()].code == ModuleCode::Function ? f.back() : none;
  c.calling_conv = is_invoke ? convention & 0x3ff : (convention & 0x7ff) >> CallConv;
  c.is_musttail = !is_invoke && convention >> CallMustTail & 1;
  c.is_notail = !is_invoke && convention >> CallNoTail & 1;
  c.fmf = toFMF(f[2]);
  c.is_freestanding = is_freestanding;
  c.is_invoke = is_invoke;
  unsigned flags = !is_invoke && convention >> CallTail & 1 ? Tail : 0;
  const uint32_t call_id = callId(c);
  if (const Intrinsic kind = b.info.calls[call_id].kind;
      kind >= Intrinsic::SMin && kind <= Intrinsic::UMax && b.info.types[TypeId(i.type)].kind == TypeKind::Int) {
    operands.shrink(2);
    return create(Opcode(int(Opcode::SMin) + int(kind) - int(Intrinsic::SMin)), i, at);
  }
  OpId call = create(is_invoke ? Opcode::Invoke : Opcode::Call, i, at, flags, call_id);
  if (uint32_t callee = calleeOf(*out, b.info, call); callee != ~0u)
    out->addImportedCallee(callee);
  OperandRange operands = out->operands(call);
  for (OpId v : operands.first(operands.size() - 1))
    if (const Op &def = (*out)[v]; def.opc == Opcode::ConstSymbol)
      if (uint32_t function = b.info.symbols[def.extra].function; function != ~0u)
        out->addImportedArgument(function);
  return call;
}

OpId BitcodeImporter::createAtomic(const Inst &i, BlockId at) {
  std::span<const uint64_t> f = fields.slice(i.fields), rest = f.subspan(1 + f[0]);
  useAll(f.subspan(1, f[0]));
  operands.push(out->getConst(Opcode::ConstPoison, TypeId(b.ptr_type), 0)); // The callee.
  Bitcode::Call c{};
  c.atomic_code = i.code;
  // It follows the type and the alignment, only that, or the operation.
  if (i.code != InstFence)
    c.is_volatile = rest[i.code == InstLoadAtomic ? 2 : i.code == InstCmpXchg ? 0 : 1];
  std::lock_guard lock(b.mutex);
  c.atomic_fields = b.atomic_fields.append(rest);
  return create(Opcode::Call, i, at, 0, b.callId(c));
}

static Opcode toBinary(uint64_t opcode, bool is_fp) {
  static constexpr Opcode integer[] = {Opcode::Add,  Opcode::Sub,  Opcode::Mul, Opcode::UDiv, Opcode::SDiv,
                                       Opcode::URem, Opcode::SRem, Opcode::Shl, Opcode::LShr, Opcode::AShr,
                                       Opcode::And,  Opcode::Or,   Opcode::Xor};
  static constexpr Opcode floating[] = {Opcode::FAdd, Opcode::FSub, Opcode::FMul, Opcode::Dead,
                                        Opcode::FDiv, Opcode::Dead, Opcode::FRem};
  if (is_fp)
    return opcode < std::size(floating) ? floating[opcode] : Opcode::Dead;
  return opcode < std::size(integer) ? integer[opcode] : Opcode::Dead;
}

static Opcode toCast(uint64_t opcode) {
  static constexpr Opcode casts[] = {Opcode::Trunc,         Opcode::ZExt,     Opcode::SExt,     Opcode::FPToUI,
                                     Opcode::FPToSI,        Opcode::UIToFP,   Opcode::SIToFP,   Opcode::FPTrunc,
                                     Opcode::FPExt,         Opcode::PtrToInt, Opcode::IntToPtr, Opcode::BitCast,
                                     Opcode::AddrSpaceCast, Opcode::PtrToAddr};
  return opcode < std::size(casts) ? casts[opcode] : Opcode::Dead;
}

static bool isFPType(unsigned code) {
  return code == Half || code == BFloat || code == Float || code == Double || code == X86FP80 || code == FP128 ||
         code == PPCFP128;
}

static unsigned toBinaryFlags(Opcode opc, uint64_t flags) {
  switch (opc) {
  case Opcode::Add:
  case Opcode::Sub:
  case Opcode::Mul:
  case Opcode::Shl:
    return (flags & 1 ? NUW : 0) | (flags & 2 ? NSW : 0);
  case Opcode::UDiv:
  case Opcode::SDiv:
  case Opcode::LShr:
  case Opcode::AShr:
    return flags & 1 ? Exact : 0;
  default:
    return opc >= Opcode::FAdd ? toFMF(flags) : 0;
  }
}

static unsigned toCastFlags(Opcode opc, uint64_t flags) {
  switch (opc) {
  case Opcode::Trunc:
    return (flags & 1 ? NUW : 0) | (flags & 2 ? NSW : 0);
  case Opcode::ZExt:
    return flags & 1 ? NNeg : 0;
  case Opcode::UIToFP:
    return (flags & 1 ? NNeg : 0) | toFMF(flags >> 1);
  case Opcode::AddrSpaceCast:
    return 0;
  default:
    return toFMF(flags);
  }
}

bool BitcodeImporter::readShuffleMask(uint32_t value) {
  std::span<const uint64_t> f;
  const Bitcode::Constant *c = asConstant(value, f);
  words.clear();
  if (!c || b.types[c->type].code != Vector)
    return false;
  uint64_t size = b.fieldsOf(b.types[c->type])[0];
  if (c->code == Null || c->code == Undef || c->code == Poison) {
    words.assign(size, c->code == Null ? 0 : ~0u);
  } else if (c->code == Data && value < first_local) {
    words.extend(size);
    memcpy(words.begin(), &b.module_data[c->fields.begin], size * 4);
  } else if (c->code == Data) {
    words.append(f);
  } else if (c->code == Aggregate) {
    for (uint64_t x : f) {
      std::span<const uint64_t> g;
      const Bitcode::Constant *e = asConstant(x, g);
      if (!e)
        return false;
      words.push(e->code == Null ? 0 : e->code == ConstInteger ? decodeSigned(g[0]) : ~0u);
    }
  }
  return words.size() == size;
}

// Creates the ops of instruction `n`. They are the last ones of the block.
OpId BitcodeImporter::createOp(uint32_t n, BlockId at) {
  const Inst &i = insts[n];
  std::span<const uint64_t> f = fields.slice(i.fields);
  for (uint32_t j = 0; j != i.records.size; ++j)
    createRecord(records[i.records.begin + j], at);
  if (i.code == OperandBundle)
    return OpId::None;

  std::span<const uint64_t> attachments = body->node_fields.slice(i.attachments);
  auto get_tag = [&]() -> uint32_t {
    for (size_t j = 0; j != attachments.size(); j += 2)
      if (attachments[j] == KindTBAA)
        return tagId(attachments[j + 1]);
    return 0;
  };
  uint32_t first = out->numOps();
  operands.clear();
  OpId id = OpId::None;
  switch (i.code) {
  case InstPhi:
    id = out->createPhi(TypeId(i.type), toFMF(f[0]), out->numPreds(at));
    out->append(at, id);
    phis.push({n, id});
    break;
  case InstGEP:
    id = createGEP(i, at);
    break;
  case InstBr:
    if (f.size() > 1)
      operands.push(use(f[2]));
    id = create(f.size() > 1 ? Opcode::CondBr : Opcode::Br, i, at);
    break;
  case InstSwitch:
    operands.push(use(f[0]));
    for (size_t j = 2; j < f.size(); j += 2)
      operands.push(use(f[j]));
    id = create(Opcode::Switch, i, at);
    break;
  case InstAlloca: {
    if (int64_t size; !asInteger(f[1], size) || size != 1)
      operands.push(use(f[1]));
    // The upper three bits of the alignment, which is 0 or its log2 + 1, are
    // apart.
    uint32_t align = (f[2] & 31) | (f[2] >> 8 & 7) << 5;
    id = create(Opcode::Alloca, i, at, align ? align - 1 : b.types[f[0]].pref_align, f[0]);
    break;
  }
  case InstCall:
  case InstInvoke:
    id = createCall(i, at);
    break;
  case InstLoadAtomic:
  case InstStoreAtomic:
  case InstAtomicRMW:
  case InstCmpXchg:
  case InstFence:
    id = createAtomic(i, at);
    break;
  case InstLoad:
    useAll(f.first(1));
    id = create(Opcode::Load, i, at, (f[1] - 1) | (f[2] ? Volatile : 0), get_tag());
    break;
  case InstStore:
    operands.push(use(f[1]));
    operands.push(use(f[0]));
    id = create(Opcode::Store, i, at, (f[2] - 1) | (f[3] ? Volatile : 0), get_tag());
    break;
  case InstCmp2:
    useAll(f.first(2));
    if (f[2] < 32)
      id = create(Opcode::FCmp, i, at, toFMF(f[3]) | f[2] << PredShift);
    else
      id = create(Opcode::ICmp, i, at, (f[3] & 1 ? unsigned(SameSign) : 0) | (f[2] - 32) << PredShift);
    break;
  case InstExtractVal:
  case InstInsertVal:
    useAll(f.subspan(1, f[0]));
    words.clear();
    words.append(f.subspan(1 + f[0]));
    if (words.size() > Op::max_words)
      return fail("number of indices"), id;
    id = create(i.code == InstExtractVal ? Opcode::ExtractValue : Opcode::InsertValue, i, at, words.size(),
                out->addWords(words));
    break;
  case InstShuffleVec:
    useAll(f.first(2));
    if (!readShuffleMask(f[2]))
      return fail("shuffle mask"), id;
    if (words.size() > Op::max_words)
      return fail("length of a shuffle mask"), id;
    id = create(Opcode::ShuffleVector, i, at, words.size(), out->addWords(words));
    break;
  case InstLandingPad:
    useAll(f.subspan(1));
    id = create(Opcode::LandingPad, i, at, f[0] ? unsigned(Cleanup) : 0);
    break;
  case InstBinop: {
    useAll(f.first(2));
    const Bitcode::Type &t = b.types[i.type];
    Opcode opc = toBinary(f[2], isFPType(t.code == Vector ? b.types[b.fieldsOf(t)[1]].code : t.code));
    if (opc == Opcode::Dead)
      return fail("opcode"), id;
    // or disjoint x, y => add nuw nsw x, y
    if (opc == Opcode::Or && f[3] & 1)
      id = create(Opcode::Add, i, at, NUW | NSW);
    else
      id = create(opc, i, at, toBinaryFlags(opc, f[3]));
    break;
  }
  case InstCast: {
    operands.push(use(f[0]));
    Opcode opc = toCast(f[1]);
    if (opc == Opcode::Dead)
      return fail("opcode"), id;
    id = create(opc, i, at, toCastFlags(opc, f[2]));
    break;
  }
  default: {
    // The other instructions have only operands and fast-math flags.
    bool has_flags = i.code == InstUnop || i.code == InstFreeze || i.code == InstResume || i.code == InstVSelect;
    useAll(f.first(f.size() - has_flags));
    Opcode opc = i.code == InstUnop         ? Opcode::FNeg
                 : i.code == InstFreeze     ? Opcode::Freeze
                 : i.code == InstResume     ? Opcode::Resume
                 : i.code == InstVSelect    ? Opcode::Select
                 : i.code == InstExtractElt ? Opcode::ExtractElement
                 : i.code == InstInsertElt  ? Opcode::InsertElement
                 : i.code == InstRet        ? Opcode::Ret
                                            : Opcode::Unreachable;
    id = create(opc, i, at, has_flags ? toFMF(f.back()) : 0);
  }
  }
  if (i.type != none)
    local_ops[i.value] = id;

  uint32_t meta = 0;
  ModuleInfo::LoopFacts facts;
  if (!attachments.empty()) {
    Vec<uint64_t> list, without_scopes;
    OwnedVec<uint64_t> node, operand;
    for (size_t j = 0; j != attachments.size(); j += 2) {
      uint64_t kind = attachments[j];
      if (kind == KindTBAA && (i.code == InstLoad || i.code == InstStore))
        continue;
      // It may name a function that goes, for which LLVM wants null in the node.
      if (kind == KindInlineHistory)
        continue;
      if (kind == KindProf && i.code == InstBr && f.size() > 1)
        if (const uint32_t p = b.probabilityOf(attachments[j + 1])) {
          (*out)[id].extra = p;
          continue;
        }
      if (kind == KindLoop) {
        // Without debug info, a loop that has only locations has no metadata.
        b.readNode(attachments[j + 1], node);
        if (std::all_of(node.begin() + !node.empty(), node.end(),
                        [&](uint64_t x) { return x && b.readNode(x - 1, operand) == MDLocation; }))
          continue;
        for (uint64_t x : node)
          if (x)
            b.addLoopFacts(x - 1, facts);
      }
      list.append(out->temp(), {kind, attachments[j + 1]});
      if (kind != KindAliasScope && kind != KindNoAlias)
        without_scopes.append(out->temp(), {kind, attachments[j + 1]});
    }
    if (!list.empty()) {
      std::lock_guard lock(b.mutex);
      meta = b.metadataId(list);
      if (facts.is_scalar || facts.is_finite) {
        while (b.info.loop_facts.size() <= meta)
          b.info.loop_facts.push({});
        b.info.loop_facts[meta] = facts;
      }
      if (list.size() != without_scopes.size())
        b.info.addScopedMeta(meta, without_scopes.empty() ? 0 : b.metadataId(without_scopes));
    }
  }
  // A GEP becomes several ops, or none.
  for (uint32_t j = first; j != out->numOps(); ++j)
    out->attachments[OpId(j)] = {i.location, meta};
  return id;
}

void BitcodeImporter::setPhiOperands() {
  for (auto [n, id] : phis) {
    std::span<const uint64_t> f = fields.slice(insts[n].fields.begin + 1, insts[n].fields.size - 1);
    size_t count = f.size() / 2, k = 0;
    auto block_at = [&](size_t x) { return block_ids[f[2 * x + 1]]; };
    operands.clear();
    // Another order than in the first phi is rare.
    for (BlockId p : out->preds((*out)[id].block)) {
      while (k != count && block_at(k) == BlockId::None)
        ++k;
      size_t at = k++;
      if (at >= count || block_at(at) != p) {
        at = 0;
        while (at != count && block_at(at) != p)
          ++at;
        if (at == count) {
          fail("malformed phi");
          return;
        }
      }
      operands.push(use(f[2 * at]));
    }
    for (uint32_t x = 0; x != operands.size(); ++x)
      out->initOperand(id, x, operands[x]);
  }
}

// A location that is not understood becomes an unknown one.
void BitcodeImporter::createRecord(const Record &from, BlockId at) {
  std::span<const uint64_t> f = fields.slice(from.fields);
  OwnedVec<uint64_t> node;
  DebugRecord r{};
  r.value = OpId::None;
  if (b.readNode(globalNode(f[0]), node) != MDLocation) {
    fail("malformed debug record");
    return;
  }
  if (node.size() > 8 && node[8]) {
    fail("layers of a location");
    return;
  }
  uint32_t variable = globalNode(f[1]), inlined_at = node[4];
  r.instance = instance_ids.findOrAdd(uint64_t(variable) << 32 | inlined_at, out->numInstances(), [&](uint32_t i) {
    VariableInstance other = out->instance(i);
    return other.variable == variable && body->locations[other.loc - body->first_location].inlined_at == inlined_at;
  });
  if (r.instance == out->numInstances()) {
    out->addInstance({variable, uint32_t(body->first_location + body->locations.size()), from.code == RecordLabel});
    body->locations.push({uint32_t(node[1]), uint32_t(node[2]), uint32_t(node[3]), inlined_at, bool(node[5])});
  }
  if (from.code == RecordLabel) {
    out->addRecord(r, out->last(at), at);
    return;
  }
  r.is_address = from.code == RecordDeclare;
  uint32_t value = none;
  if (from.code == RecordValueSimple)
    value = f[3];
  else if ((from.code == RecordValue || from.code == RecordDeclare) && b.readNode(globalNode(f[3]), node) == MDValue &&
           node.size() == 2)
    value = node[1];
  bool is_known = value != none, has_fragment = false;
  if (b.readNode(globalNode(f[2]), node) != MDExpression || node.empty() || node[0] >> 1 != 3) {
    fail("version of an expression");
    return;
  }
  for (size_t i = 1; i < node.size();) {
    uint64_t op = node[i];
    unsigned size = 1;
    if (op == DwFragment || op == DwConvert || op == DwExtractBitsSExt || op == DwExtractBitsZExt || op == DwBregx)
      size = 3;
    else if (op == DwConstu || op == DwConsts || op == DwDerefSize || op == DwXDerefSize || op == DwPlusUconst ||
             op == DwTagOffset || op == DwEntryValue || op == DwArg || op == DwRegx ||
             (op >= DwBreg0 && op <= DwBreg31))
      size = 2;
    if (i + size > node.size())
      break;
    if (op == DwPlusUconst && !r.is_indirect)
      r.offset += node[i + 1];
    else if (op == DwPlusUconst && r.is_address && node[i + 1] <= UINT32_MAX - r.pointee_offset)
      r.pointee_offset += node[i + 1];
    else if (op == DwDeref && !r.is_indirect)
      r.is_indirect = true;
    else if (op == DwFragment)
      has_fragment = true, r.fragment_begin = node[i + 1], r.fragment_size = node[i + 2];
    else if (op != DwStackValue)
      is_known = false;
    i += size;
  }
  if (!has_fragment)
    if (uint64_t size = b.variableSize(variable); size <= UINT32_MAX)
      r.fragment_size = size;
  if (is_known) {
    std::span<const uint64_t> g;
    if (const Bitcode::Constant *c = asConstant(value, g);
        c ? c->code != Undef && c->code != Poison : value < b.globals.size())
      r.value = use(value);
    else if (!c && value >= first_local && value - first_local < local_ops.size())
      r.value = local_ops[value - first_local];
  }
  out->addRecord(r, out->last(at), at);
}

// Finds the global values that have other uses than Bitcode::Global::is_captured
// allows.
void BitcodeImporter::findCaptures() {
  auto capture = [&](OpId op) {
    std::atomic_ref(b.globals[(*out)[op].extra].is_captured).store(true, std::memory_order_relaxed);
  };
  auto is_access = [&](UseRef u) {
    const Op &def = (*out)[u.user];
    if (def.opc == Opcode::Load)
      return true;
    if (def.opc == Opcode::Store)
      return u.n == 1;
    if (def.opc != Opcode::Call)
      return false;
    const Op &callee = (*out)[out->operand(u.user, def.numOperands() - 1)];
    if (callee.opc == Opcode::ConstSymbol && callee.extra < b.globals.size())
      return b.globals[callee.extra].code == ModuleCode::Function && u.n + 1 != def.numOperands() &&
             b.nameOf(callee.extra).starts_with("llvm.mem");
    std::lock_guard lock(b.mutex);
    uint32_t code = b.calls[def.extra].atomic_code;
    return code == InstLoadAtomic || (code == InstStoreAtomic && u.n == 1);
  };
  for (uint32_t i = 0; i != out->numOps(); ++i) {
    const Op &def = (*out)[OpId(i)];
    if (isConstant(def.opc) || def.opc == Opcode::Arg || def.opc == Opcode::Dead)
      continue;
    OperandRange range = out->operands(OpId(i));
    for (uint32_t j = 0; j != range.size(); ++j) {
      OpId v = range[j];
      if ((*out)[v].opc != Opcode::ConstSymbol)
        continue;
      const Bitcode::Global &g = b.globals[(*out)[v].extra];
      if (g.code == ModuleCode::Function) {
        if (!isCall(def.opc) && !g.is_declaration)
          capture(v);
        continue;
      }
      if (!g.isLocal() || std::atomic_ref(const_cast<bool &>(g.is_captured)).load(std::memory_order_relaxed))
        continue;
      if (def.opc != Opcode::GEP) {
        if (!is_access({OpId(i), j}))
          capture(v);
        continue;
      }
      worklist.clear();
      worklist.push(OpId(i));
      while (!worklist.empty())
        for (UseRef u : out->uses(worklist.pop()))
          if ((*out)[u.user].opc == Opcode::GEP) {
            worklist.push(u.user);
          } else if (!is_access(u)) {
            capture(v);
            worklist.clear();
            break;
          }
    }
  }
}
} // namespace miniopt
