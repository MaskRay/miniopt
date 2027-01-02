//===- BitcodeWriter.cpp - Copies a module with new functions -------------===//
#include "Bitcode/Bitcode.h"
#include "Bitcode/BitcodeCodes.h"
#include "IR/DomTree.h"
#include <set>

namespace miniopt {
using namespace bitcode;

//===----------------------------------------------------------------------===//
// Attributes
//===----------------------------------------------------------------------===//

Bitcode::Attribute Bitcode::makeAttribute(uint32_t kind, uint64_t value) {
  return {1, kind, value, {}, {}, attribute_fields.append({1, kind, value})};
}

uint32_t Bitcode::addAttributeList(const Vec<uint32_t> &list) {
  attribute_lists.push(list_groups.append(list));
  return attribute_lists.size();
}

uint32_t Bitcode::changeAttributes(uint32_t list, uint32_t index, std::span<const Attribute *const> removed,
                                   std::span<const Attribute> added) {
  OwnedVec<uint32_t> new_list;
  OwnedVec<Attribute> all;
  for (uint32_t g : groupsOf(list)) {
    if (groups[g].index != index) {
      new_list.push(g);
      continue;
    }
    Slice s = groups[g].attributes;
    for (uint32_t j = s.begin; j != s.begin + s.size; ++j)
      if (!contains(removed, &attributes[j]))
        all.push(attributes[j]);
  }
  all.append(added);
  if (!all.empty()) {
    new_list.push(groups.size());
    groups.push({group_ids.size(), index, attributes.append(all)});
    group_ids.push(groups.size() - 1);
  }
  return addAttributeList(new_list);
}

// Follows the rules in LLVM's Attributes.td.
uint32_t Bitcode::mergeLists(uint32_t caller, uint32_t callee) {
  OwnedVec<const Attribute *> removed;
  OwnedVec<Attribute> added;
  auto find = [&](uint32_t list, auto key) { return findAttribute(list, function_index, key); };
  auto is_true = [&](uint32_t list, std::string_view key) {
    const Attribute *a = find(list, key);
    return a && a->text == "true";
  };
  auto replace = [&](std::string_view key, const Attribute *from) {
    if (const Attribute *old = find(caller, key))
      removed.push(old);
    added.push(*from);
  };
  auto number_of = [](const Attribute *a) { return std::strtoull(std::string(a->text).c_str(), nullptr, 0); };

  std::string_view no_signed_zeros = "no-signed-zeros-fp-math";
  if (is_true(caller, no_signed_zeros) && !is_true(callee, no_signed_zeros)) {
    removed.push(find(caller, no_signed_zeros));
    uint32_t begin = attribute_fields.size();
    attribute_fields.push(4);
    for (std::string_view s : {no_signed_zeros, std::string_view("false")}) {
      attribute_fields.append(s);
      attribute_fields.push(0);
    }
    added.push({4, 0, 0, no_signed_zeros, "false", {begin, attribute_fields.size() - begin}});
  }
  for (std::string_view key : {std::string_view("no-jump-tables"), std::string_view("profile-sample-accurate")})
    if (!is_true(caller, key) && is_true(callee, key))
      replace(key, find(callee, key));
  for (unsigned kind : {AttrNoImplicitFloat, AttrSpeculativeLoadHardening, AttrNullPointerIsValid})
    if (!find(caller, kind) && find(callee, kind))
      added.push(*find(callee, kind));
  if (const Attribute *a = find(caller, unsigned(AttrMustProgress)); a && !find(callee, unsigned(AttrMustProgress)))
    removed.push(a);

  // A function without a stack protector keeps none.
  static constexpr unsigned protectors[] = {AttrStackProtect, AttrStackProtectStrong, AttrStackProtectReq};
  auto level_of = [&](uint32_t list) {
    int level = 2;
    while (level >= 0 && !find(list, protectors[level]))
      --level;
    return level;
  };
  int level = level_of(caller), new_level = level_of(callee);
  if (level >= 0 && new_level > level) {
    for (unsigned kind : protectors)
      if (const Attribute *a = find(caller, kind))
        removed.push(a);
    added.push(*find(callee, protectors[new_level]));
  }

  if (const Attribute *a = find(callee, std::string_view("probe-stack")); a && !find(caller, a->key))
    added.push(*a);
  if (const Attribute *a = find(callee, std::string_view("stack-probe-size")))
    if (const Attribute *old = find(caller, a->key); !old || number_of(old) > number_of(a))
      replace(a->key, a);
  if (const Attribute *old = find(caller, std::string_view("min-legal-vector-width"))) {
    const Attribute *a = find(callee, old->key);
    if (!a)
      removed.push(old);
    else if (number_of(old) < number_of(a))
      replace(a->key, a);
  }
  return removed.empty() && added.empty() ? caller : changeAttributes(caller, function_index, removed, added);
}

void Bitcode::mergeAttributes(uint32_t caller, uint32_t callee) {
  bodies[caller].has_inlined = true;
  if (Body &from = bodies[callee]; from.hoisted.empty())
    from.hoisted.assign(from.numNodes(), 0);
  Global &g = globals[bodies[caller].global];
  const Global &from = globals[bodies[callee].global];
  if (!g.personality)
    g.personality = from.personality;
  auto [it, is_new] = merged_lists.try_emplace(uint64_t(g.attributes) << 32 | from.attributes);
  if (is_new)
    it->second = mergeLists(g.attributes, from.attributes);
  g.attributes = it->second;
}

// The attribute list of a memory intrinsic that a pass created.
uint32_t Bitcode::memIntrinsicList(const CallInfo &c) {
  Attribute dst = makeAttribute(AttrAlignment, uint64_t(1) << c.dst_align);
  uint32_t list = changeAttributes(0, 1, {}, {&dst, 1});
  if (c.kind == Intrinsic::Memset)
    return list;
  Attribute src = makeAttribute(AttrAlignment, uint64_t(1) << c.src_align);
  return changeAttributes(list, 2, {}, {&src, 1});
}

//===----------------------------------------------------------------------===//
// Functions
//===----------------------------------------------------------------------===//

namespace {
// Numbers of the abbreviations of a function block.
enum : unsigned {
  AbbrevLoad = FirstAbbrev,
  AbbrevStore,
  AbbrevBinop,
  AbbrevBinopFlags,
  AbbrevCast,
  AbbrevCmp,
  AbbrevGEP,
  AbbrevBr,
  AbbrevCondBr,
  AbbrevRetVoid,
  AbbrevRet,
  AbbrevCall,
  AbbrevPhi,
  AbbrevDebugLoc,
  AbbrevDebugLocAgain,
  AbbrevRecordValue,
};
constexpr unsigned function_width = 5;
} // namespace

// In the order of the enumeration. A type has `type_bits` bits.
static AbbrevList functionAbbrevs(unsigned type_bits) {
  auto literal = [](unsigned x) { return AbbrevOp{AbbrevOp::Literal, x}; };
  auto fixed = [](unsigned n) { return AbbrevOp{AbbrevOp::Fixed, n}; };
  AbbrevOp vbr4{AbbrevOp::VBR, 4}, vbr6{AbbrevOp::VBR, 6}, vbr8{AbbrevOp::VBR, 8}, array{AbbrevOp::Array, 0};
  AbbrevOp type = fixed(type_bits);
  AbbrevList list;
  auto add = [&](std::initializer_list<AbbrevOp> ops) { list.push(ops); };
  add({literal(InstLoad), vbr6, type, vbr4, fixed(1)});
  add({literal(InstStore), vbr6, vbr6, vbr4, fixed(1)});
  add({literal(InstBinop), vbr6, vbr6, fixed(4)});
  add({literal(InstBinop), vbr6, vbr6, fixed(4), fixed(8)});
  add({literal(InstCast), vbr6, type, fixed(4)});
  add({literal(InstCmp2), vbr6, vbr6, fixed(6)});
  add({literal(InstGEP), fixed(3), type, vbr6, vbr6});
  add({literal(InstBr), vbr6});
  add({literal(InstBr), vbr6, vbr6, vbr6});
  add({literal(InstRet)});
  add({literal(InstRet), vbr6});
  add({literal(InstCall), vbr6, vbr6, type, array, vbr6});
  add({literal(InstPhi), type, array, vbr6});
  add({literal(DebugLoc), vbr8, vbr6, vbr8, vbr8, fixed(1), vbr6, fixed(3)});
  add({literal(DebugLocAgain)});
  add({literal(RecordValueSimple), vbr6, vbr6, vbr6, vbr6});
  return list;
}

static unsigned fromFMF(unsigned flags) { return (flags & 0x7e) | (flags & 1) << 7; }

static unsigned gepFlags(unsigned flags) {
  return (flags & InBounds ? 1 : 0) | (flags & (InBounds | NSW) ? 2 : 0) | (flags & NUW ? 4 : 0);
}

// The operations on integers and on floating-point numbers share the codes.
static unsigned binaryCode(Opcode opc) {
  static_assert(unsigned(Opcode::Xor) - unsigned(Opcode::Add) == 12);
  if (opc < Opcode::FAdd)
    return unsigned(opc) - unsigned(Opcode::Add);
  static constexpr uint8_t codes[] = {0, 1, 2, 4, 6}; // FAdd, FSub, FMul, FDiv, FRem
  return codes[unsigned(opc) - unsigned(Opcode::FAdd)];
}

// Writes functions. Each needs the numbers of the nodes that others use, too.
class BitcodeExporter {
  static constexpr uint32_t none = ~0u;
  // In Bitcode::Body::hoisted: prepare() found a use by another function.
  static constexpr uint32_t wanted = ~0u - 1;
  // Nodes from here on are those of new_nodes.
  static constexpr uint32_t first_new = Func::first_inlined_loc;
  // Values from here on are indices in constants.
  static constexpr uint64_t first_constant = uint64_t(1) << 40;

  using Location = Bitcode::Location;
  // Metadata of instruction `inst`, or of the function if it is none.
  struct NodeAttachment {
    uint32_t inst, kind, node;
  };
  struct Record {
    // Follows this instruction.
    uint32_t inst;
    uint32_t code, loc, variable, expression;
    OpId value;
    // The node of the value unless the code is RecordValueSimple.
    uint32_t value_node;
  };

  Bitcode &b;
  Temp &temp;
  const Func *in = nullptr;
  Bitcode::Body *body = nullptr;

  // The order of the blocks and instructions of the output.
  OwnedVec<uint32_t, BlockId> block_numbers;
  OwnedVec<BlockId> blocks;
  OwnedVec<OpId> insts;
  OwnedVec<uint32_t, OpId> value_ids;
  uint32_t inst_id = 0;

  // Those that the function block defines. Their fields may be values.
  OwnedVec<Bitcode::Constant> constants;
  OwnedVec<uint64_t> constant_fields;
  OwnedVec<uint32_t> constant_order, constant_numbers;
  // An entry for the op, or for the number in ModuleInfo::symbols.
  struct OpConstant {
    OpId op;
    uint32_t constant;
  };
  OwnedVec<OpConstant> op_constants;
  IdTable constant_table;

  // The nodes to write, in post-order.
  OwnedVec<uint32_t> strings, nodes;
  // By node: 0 or wanted if it is not in these lists; later its number + 1.
  OwnedVec<uint32_t> own_ids, new_ids;
  OwnedVec<Bitcode::Node> new_nodes;
  OwnedVec<uint64_t> new_fields;
  IdTable new_table;
  struct Visit {
    uint32_t node;
    bool is_done;
  };
  OwnedVec<Visit> stack;
  OwnedVec<uint32_t> call_nodes;
  OwnedVec<NodeAttachment> attachments;
  OwnedVec<Record> records;
  DomTree dt;
  struct LoopCopy {
    uint32_t id, call, copy;
  };
  OwnedVec<LoopCopy> loop_copies;
  OwnedVec<bool> seen_locs;

  unsigned set_type_abbrev = 0, set_type_bits = 0, integer_abbrev = 0, null_abbrev = 0;
  OwnedVec<uint64_t> fields;
  // The arrays of bytes that arrayType() returned.
  IdTable array_types;

  uint32_t typeOf(OpId op) const { return b.numberOf((*in)[op].type); }
  // Passes give a terminator any type.
  bool hasResult(OpId op) const {
    const Op &def = (*in)[op];
    return (!isTerminator(def.opc) || def.opc == Opcode::Invoke) && b.info.types[def.type].kind != TypeKind::Void;
  }
  uint32_t arrayType(uint64_t size);

  uint32_t addConstant(uint32_t type, uint32_t code, std::span<const uint64_t> fields);
  uint32_t addInteger(uint32_t type, int64_t x);
  uint64_t symbolValue(uint32_t symbol);
  void addOperand(OpId op);
  uint64_t shuffleMask(OpId op);
  void writeConstants(BitWriter &out);

  uint32_t *slotOf(uint32_t node);
  std::span<const uint64_t> fieldsOf(uint32_t node, uint32_t &code);
  void require(uint32_t node) {
    if (node >= b.numModuleNodes() && (!*slotOf(node) || *slotOf(node) == wanted))
      requireAll(node);
  }
  void requireAll(uint32_t node);
  void numberNodes(uint32_t first);
  void writeNodes(BitWriter &out);
  uint32_t finalId(uint32_t node) { return node < b.numModuleNodes() ? node : *slotOf(node) - 1; }
  // Returns the number of a node with `fields`. The code MDStrings, without fields, stands for the string
  // branch_weights.
  uint32_t addNode(uint32_t code, std::span<const uint64_t> fields, bool is_distinct = false);
  bool isString(uint32_t node) const {
    return node < first_new ? b.isString(node) : new_nodes[node - first_new].code == MDStrings;
  }
  Location baseLocation(uint32_t id) const;
  Location location(uint32_t id);
  uint32_t callNode(uint32_t call);
  uint32_t locationNode(const Location &l);
  uint32_t weightsNode(uint32_t probability);
  uint32_t subprogramOf(uint32_t location);
  uint32_t loopId(uint32_t id, uint32_t loc);
  void addRecord(const DebugRecord &r, BlockId at);
  void hoistNode(const Bitcode::Body &own, uint32_t node);
  void hoistLocation(const Bitcode::Body &own, uint32_t id);

  void collect();
  uint32_t idOf(OpId v) const { return value_ids[v]; }
  uint32_t relative(OpId v) const { return inst_id - value_ids[v]; }
  // Returns whether its type follows.
  bool pushTyped(OpId v) {
    fields.push(relative(v));
    if (value_ids[v] < inst_id)
      return false;
    fields.push(typeOf(v));
    return true;
  }
  void push(OpId v) { fields.push(relative(v)); }
  // Writes `fields`, with the abbreviation `abbrev` of function blocks.
  void writeRecord(BitWriter &out, unsigned code, unsigned abbrev) const {
    Abbrev a = abbrev == Unabbreviated ? Abbrev() : b.block_abbrevs[FunctionBlock][abbrev - FirstAbbrev];
    out.writeRecord(code, fields, abbrev, a);
  }
  void writeCall(BitWriter &out, OpId op, BlockId at);
  void writeInst(BitWriter &out, OpId op, BlockId at);

public:
  BitcodeExporter(Bitcode &b, Temp &temp);
  // Finds the types and the nodes of other functions that `f` needs.
  void prepare(const Func &f, uint32_t function);
  struct MissingType {
    unsigned code;
    uint32_t num_elements;
    auto operator<=>(const MissingType &) const = default;
  };
  OwnedVec<MissingType> missing_types;
  // Writes the nodes that any prepare() found, the first with the number
  // `first`, and returns how many there are.
  uint32_t writeHoisted(BitWriter &out, uint32_t first);
  // The module has all types by now.
  void run(const Func &f, uint32_t function, uint32_t first_node, BitWriter &out);
};

BitcodeExporter::BitcodeExporter(Bitcode &b, Temp &temp) : b(b), temp(temp) {
  const AbbrevList &a = b.block_abbrevs[ConstantsBlock];
  for (unsigned i = 0; i != a.size(); ++i) {
    auto is = [&](unsigned code, AbbrevOp::Kind kind) {
      return a[i].size() == 2 && a[i][0] == AbbrevOp{AbbrevOp::Literal, code} && a[i][1].kind == kind;
    };
    if (is(SetType, AbbrevOp::Fixed))
      set_type_abbrev = FirstAbbrev + i, set_type_bits = a[i][1].value;
    else if (is(ConstInteger, AbbrevOp::VBR) && a[i][1].value == 8)
      integer_abbrev = FirstAbbrev + i;
    else if (a[i].size() == 1 && a[i][0] == AbbrevOp{AbbrevOp::Literal, Null})
      null_abbrev = FirstAbbrev + i;
  }
}

// The type of `size` bytes in an array, or none.
uint32_t BitcodeExporter::arrayType(uint64_t size) {
  auto is_equal = [&](uint32_t id) {
    return b.types[id].code == ArrayType && b.fieldsOf(b.types[id])[0] == size &&
           b.fieldsOf(b.types[id])[1] == b.int8_type;
  };
  if (uint32_t id = array_types.findOrAdd(size, none, is_equal); id != none)
    return id;
  uint32_t id = b.int8_type + 1;
  while (id != b.types.size() && !is_equal(id))
    ++id;
  return id == b.types.size() ? none : array_types.findOrAdd(size, id, is_equal);
}

//===----------------------------------------------------------------------===//
// Constants
//===----------------------------------------------------------------------===//

uint32_t BitcodeExporter::addConstant(uint32_t type, uint32_t code, std::span<const uint64_t> f) {
  uint32_t new_id = constants.size();
  uint32_t id = constant_table.findOrAdd(hashFields(type * 31 + code, f), new_id, [&](uint32_t other) {
    const Bitcode::Constant &c = constants[other];
    return c.type == type && c.code == code && std::ranges::equal(f, constant_fields.slice(c.fields));
  });
  if (id == new_id)
    constants.push({type, code, constant_fields.append(f)});
  return id;
}

uint32_t BitcodeExporter::addInteger(uint32_t type, int64_t x) {
  uint64_t field = encodeSigned(x);
  return x ? addConstant(type, ConstInteger, {&field, 1}) : addConstant(type, Null, {});
}

// The number of a value of the module, or first_constant + the index of a
// constant.
uint64_t BitcodeExporter::symbolValue(uint32_t symbol) {
  if (symbol < b.numValues())
    return symbol;
  if (symbol >= b.firstCreatedSymbol())
    return b.numValues() + b.created_index[symbol - b.firstCreatedSymbol()];
  Bitcode::Constant c = b.constant(symbol);
  OwnedVec<uint64_t> f;
  forEachValue(c.code, f.slice(f.append(b.constantFieldsOf(symbol))), [&](uint64_t &x) { x = symbolValue(x); });
  return first_constant + addConstant(c.type, c.code, f);
}

// Numbers a constant of the module. The others get their numbers later.
void BitcodeExporter::addOperand(OpId op) {
  const Op &def = (*in)[op];
  if (!isConstant(def.opc) || value_ids[op] != none)
    return;
  uint32_t type = typeOf(op);
  uint64_t bits = in->constBits(op), value = 0;
  auto add = [&](unsigned code, std::initializer_list<uint64_t> f) {
    return first_constant + addConstant(type, code, f);
  };
  switch (def.opc) {
  case Opcode::ConstInt: {
    unsigned unused = 64 - b.info.types[def.type].bits;
    value = first_constant + addInteger(type, int64_t(bits << unused) >> unused);
    break;
  }
  case Opcode::ConstFP:
    value = bits ? add(ConstFloat, {bits}) : add(Null, {});
    break;
  case Opcode::ConstNull:
    value = add(Null, {});
    break;
  case Opcode::ConstSplat: {
    std::span<const uint64_t> vector = b.fieldsOf(b.types[type]);
    OwnedVec<uint64_t> f;
    f.assign(vector[0], bits);
    if (vector[1] != b.int1_type) {
      value = bits ? first_constant + addConstant(type, Data, f) : add(Null, {});
      break;
    }
    f.assign(vector[0], first_constant + addInteger(b.int1_type, -int64_t(bits)));
    value = first_constant + addConstant(type, Aggregate, f);
    break;
  }
  case Opcode::ConstPoison:
    value = add(Poison, {});
    break;
  case Opcode::ConstSymbol:
    value = symbolValue(def.extra);
    if (int64_t offset = in->symbolOffset(op)) {
      uint64_t index = first_constant + addInteger(b.int64_type, offset);
      value = add(CEGEP, {b.int8_type, gepFlags(def.flags), type, value, b.int64_type, index});
    }
    break;
  default:
    if (def.extra >= b.numValues() && b.constant(def.extra).code == Bitcode::as_metadata) {
      require(b.constantFieldsOf(def.extra)[0]);
      return;
    }
    value = symbolValue(def.extra);
  }
  if (value < first_constant)
    value_ids[op] = value;
  else
    op_constants.push({op, uint32_t(value - first_constant)}), value_ids[op] = none - 1;
}

uint64_t BitcodeExporter::shuffleMask(OpId op) {
  std::span<const uint32_t> w = in->words(op);
  uint32_t type = b.findVector(b.int32_type, w.size());
  OwnedVec<uint64_t> f;
  if (std::ranges::all_of(w, [](uint32_t x) { return !x; }))
    return addConstant(type, Null, {});
  bool is_whole = !contains(w, ~0u);
  for (uint32_t x : w)
    f.push(is_whole
               ? x
               : first_constant + (x == ~0u ? addConstant(b.int32_type, Poison, {}) : addInteger(b.int32_type, x)));
  return addConstant(type, is_whole ? Data : Aggregate, f);
}

// The constants of one type follow each other.
void BitcodeExporter::writeConstants(BitWriter &out) {
  uint32_t first = b.numOutputValues() + in->num_args;
  constant_order.clear();
  for (uint32_t i = 0; i != constants.size(); ++i)
    constant_order.push(i);
  std::ranges::sort(constant_order, [&](uint32_t x, uint32_t y) {
    return constants[x].type != constants[y].type ? constants[x].type < constants[y].type : x < y;
  });
  constant_numbers.assign(constants.size(), 0);
  for (uint32_t i = 0; i != constants.size(); ++i)
    constant_numbers[constant_order[i]] = first + i;
  if (constants.empty())
    return;
  out.enter(ConstantsBlock, 4);
  uint32_t type = none;
  for (uint32_t i : constant_order) {
    const Bitcode::Constant &c = constants[i];
    if (type != c.type) {
      type = c.type;
      if (set_type_abbrev && !(uint64_t(type) >> set_type_bits)) {
        out.write(set_type_abbrev, 4);
        out.write(type, set_type_bits);
      } else {
        out.writeRecord(SetType, {type});
      }
    }
    fields.clear();
    std::span<uint64_t> f = fields.slice(fields.append(constant_fields.slice(c.fields)));
    forEachValue(c.code, f, [&](uint64_t &x) {
      if (x >= first_constant)
        x = constant_numbers[x - first_constant];
    });
    if (c.code == ConstInteger && integer_abbrev) {
      out.write(integer_abbrev, 4);
      out.writeVBR(f[0], 8);
    } else if (c.code == Null && null_abbrev) {
      out.write(null_abbrev, 4);
    } else {
      out.writeRecord(c.code, f);
    }
  }
  out.exit();
}

//===----------------------------------------------------------------------===//
// Metadata
//===----------------------------------------------------------------------===//

// The entry of a node that is not of the module. Without a body, the entry is
// that of a node for all functions.
uint32_t *BitcodeExporter::slotOf(uint32_t node) {
  if (node >= first_new)
    return &new_ids[node - first_new];
  if (body && node >= body->first_node && node - body->first_node < body->numNodes()) {
    uint32_t n = node - body->first_node;
    return !body->hoisted.empty() && body->hoisted[n] ? &body->hoisted[n] : &own_ids[n];
  }
  Bitcode::Body &owner = b.bodies[b.ownerOf(node)];
  assert(!body || owner.hoisted[node - owner.first_node]);
  return &owner.hoisted[node - owner.first_node];
}

std::span<const uint64_t> BitcodeExporter::fieldsOf(uint32_t node, uint32_t &code) {
  if (node >= first_new) {
    const Bitcode::Node &n = new_nodes[node - first_new];
    code = n.code;
    return new_fields.slice(n.fields);
  }
  const Bitcode::Body &owner = b.bodies[b.ownerOf(node)];
  const Bitcode::Node &n = owner.nodes[node - owner.first_node - owner.strings.size()];
  code = n.code;
  return owner.node_fields.slice(n.fields);
}

// Adds a node and those that it names.
void BitcodeExporter::requireAll(uint32_t node) {
  stack.push({node, false});
  while (!stack.empty()) {
    Visit v = stack.pop();
    if (v.is_done) {
      nodes.push(v.node);
      continue;
    }
    if (v.node < b.numModuleNodes())
      continue;
    uint32_t *slot = slotOf(v.node);
    if (*slot && *slot != wanted)
      continue;
    *slot = none;
    if (isString(v.node)) {
      strings.push(v.node);
      continue;
    }
    stack.push({v.node, true});
    uint32_t code;
    std::span<const uint64_t> f = fieldsOf(v.node, code);
    forEachNode(code, f, [&](uint64_t x, unsigned plus_one) {
      if (x >= b.numModuleNodes() + plus_one)
        stack.push({uint32_t(x - plus_one), false});
    });
  }
}

void BitcodeExporter::numberNodes(uint32_t first) {
  for (uint32_t n : strings)
    *slotOf(n) = ++first;
  for (uint32_t n : nodes)
    *slotOf(n) = ++first;
}

void BitcodeExporter::writeNodes(BitWriter &out) {
  if (strings.empty() && nodes.empty())
    return;
  out.enter(MetadataBlock, 3);
  if (!strings.empty()) {
    static constexpr AbbrevOp strings_abbrev[] = {
        {AbbrevOp::Literal, MDStrings}, {AbbrevOp::VBR, 6}, {AbbrevOp::VBR, 6}, {AbbrevOp::Blob}};
    out.defineAbbrev(strings_abbrev);
    auto text_of = [&](uint32_t n) -> std::string_view {
      if (n >= first_new)
        return "branch_weights";
      const Bitcode::Body &owner = b.bodies[b.ownerOf(n)];
      return owner.strings[n - owner.first_node];
    };
    BitWriter lengths;
    std::string text;
    for (uint32_t n : strings)
      lengths.writeVBR(text_of(n).size(), 6);
    lengths.align();
    for (uint32_t n : strings)
      text += text_of(n);
    uint32_t offset = lengths.contents().size_bytes(), size = offset + text.size();
    out.write(FirstAbbrev, 3);
    out.writeVBR(strings.size(), 6);
    out.writeVBR(offset, 6);
    out.writeVBR(size, 6);
    out.align();
    out.appendWords(lengths.contents().data(), lengths.contents().size());
    text.append(-text.size() % 4, 0);
    out.appendWords(text.data(), text.size() / 4);
  }
  for (uint32_t n : nodes) {
    uint32_t code;
    fields.clear();
    std::span<uint64_t> f = fields.slice(fields.append(fieldsOf(n, code)));
    if (n >= first_new && code == MDValue)
      f[1] = f[1] >= first_constant ? constant_numbers[f[1] - first_constant] : idOf(OpId(f[1]));
    forEachNode(code, f, [&](uint64_t &x, unsigned plus_one) {
      if (x >= plus_one)
        x = finalId(x - plus_one) + plus_one;
    });
    out.writeRecord(code, f);
  }
  out.exit();
}

uint32_t BitcodeExporter::addNode(uint32_t code, std::span<const uint64_t> f, bool is_distinct) {
  uint32_t new_id = new_nodes.size();
  if (!is_distinct) {
    uint32_t id = new_table.findOrAdd(hashFields(code, f), new_id, [&](uint32_t other) {
      const Bitcode::Node &n = new_nodes[other];
      return n.code == code && std::ranges::equal(f, new_fields.slice(n.fields));
    });
    if (id != new_id)
      return first_new + id;
  }
  new_nodes.push({code, new_fields.append(f)});
  new_ids.push(0);
  return first_new + new_id;
}

BitcodeExporter::Location BitcodeExporter::baseLocation(uint32_t id) const {
  const Bitcode::Body *owner = body;
  if (!owner || id < owner->first_location || id - owner->first_location >= owner->locations.size())
    owner = &b.bodies[b.location_owners.find(id)];
  return owner->locations[id - owner->first_location];
}

BitcodeExporter::Location BitcodeExporter::location(uint32_t id) {
  if (id < Func::first_inlined_loc)
    return baseLocation(id);
  const InlinedLoc i = in->getInlinedLoc(id);
  const uint32_t at = i.call == none ? none : callNode(i.call);
  Location l = location(i.loc);
  if (at != none)
    l.inlined_at = at + 1;
  l.atom = 0;
  if (i.other_loc) {
    l.column = 0;
    if (i.other_loc == none || baseLocation(i.other_loc).line != l.line)
      l.line = 0;
  }
  return l;
}

// The distinct location of a call that was inlined.
uint32_t BitcodeExporter::callNode(uint32_t call) {
  if (call_nodes[call] == none) {
    Location l = location(in->inlined_calls[call]);
    uint64_t f[] = {1, l.line, l.column, l.scope, l.inlined_at, l.is_implicit, 0, 0};
    call_nodes[call] = addNode(MDLocation, f, /*is_distinct=*/true);
  }
  return call_nodes[call];
}

uint32_t BitcodeExporter::locationNode(const Location &l) {
  uint64_t f[] = {0, l.line, l.column, l.scope, l.inlined_at, l.is_implicit, l.atom >> 3, l.atom & 7};
  return addNode(MDLocation, f);
}

// Returns the number of !{!"branch_weights", i32 p, i32 2^31 - p}, where p is `probability`.
uint32_t BitcodeExporter::weightsNode(uint32_t probability) {
  OwnedVec<uint64_t> f;
  f.push(addNode(MDStrings, {}) + uint64_t(1));
  for (uint32_t weight : {probability, invertProbability(probability)}) {
    uint64_t value[] = {b.int32_type, first_constant + addInteger(b.int32_type, weight)};
    f.push(addNode(MDValue, value) + uint64_t(1));
  }
  return addNode(MDNode, f);
}

// The function that has the code of a node that is a location.
uint32_t BitcodeExporter::subprogramOf(uint32_t node) {
  OwnedVec<uint64_t> f;
  // Locations and scopes can form cycles.
  for (unsigned depth = 0; depth != Bitcode::max_metadata_depth; ++depth) {
    uint32_t code = b.readNode(node, f);
    uint64_t next;
    if (code == MDSubprogram)
      return node;
    if (code == MDLocation)
      next = f[4] ? f[4] : f[3] + 1;
    else if ((code == MDLexicalBlock || code == MDLexicalBlockFile) && f.size() > 1)
      next = f[1];
    else
      break;
    if (!next)
      break;
    node = next - 1;
  }
  return none;
}

// The locations in the !llvm.loop of an inlined loop must be inlined at the
// same call as its branch.
uint32_t BitcodeExporter::loopId(uint32_t id, uint32_t loc) {
  OwnedVec<uint64_t> f, g;
  b.readNode(id, f);
  auto is_location = [&](uint64_t x) { return x && b.readNode(x - 1, g) == MDLocation; };
  if (std::ranges::none_of(f, is_location))
    return id;
  uint32_t call = loc ? location(loc).inlined_at : 0;
  for (const LoopCopy &c : loop_copies)
    if (c.id == id && c.call == call)
      return c.copy;
  uint32_t subprogram = none;
  for (uint32_t i = 0; i + 1 < body->attachments.size(); i += 2)
    if (body->attachments[i] == KindDbg)
      subprogram = body->attachments[i + 1];
  OwnedVec<uint64_t> new_operands;
  new_operands.push(0);
  for (uint32_t i = 1; i < f.size(); ++i) {
    if (is_location(f[i]) && subprogramOf(f[i] - 1) != subprogram) {
      b.readNode(f[i] - 1, g);
      if (!call || g[4])
        continue;
      new_operands.push(locationNode({uint32_t(g[1]), uint32_t(g[2]), uint32_t(g[3]), call, false, 0}) + uint64_t(1));
    } else {
      new_operands.push(f[i]);
    }
  }
  new_operands[0] = uint64_t(first_new) + new_nodes.size() + 1; // The node itself.
  uint32_t copy = addNode(MDDistinctNode, new_operands, /*is_distinct=*/true);
  loop_copies.push({id, call, copy});
  return copy;
}

// The ops before the record have their numbers.
void BitcodeExporter::addRecord(const DebugRecord &r, BlockId at) {
  OwnedVec<uint64_t> f;
  auto [variable, loc, is_label, num_records] = in->instance(r.instance);
  Record out{insts.size() - 1, 0, locationNode(location(loc)), variable, 0, OpId::None, 0};
  if (is_label) {
    out.code = RecordLabel;
    require(out.loc);
    require(out.variable);
    records.push(out);
    return;
  }
  OpId v = OpId::None;
  if (r.value != OpId::None && (*in)[r.value].opc != Opcode::Dead) {
    // The passes keep the records of a value that no longer dominates them.
    BlockId def = (*in)[r.value].block;
    if (def == BlockId::None || (def == at ? value_ids[r.value] != none : dt.dominates(dt.number[def], dt.number[at])))
      v = r.value;
  }
  f.push(3 << 1); // The version.
  if (r.is_address) {
    if (v == OpId::None)
      return;
  } else if (v != OpId::None && !r.is_indirect && b.types[typeOf(v)].bits < r.fragment_size) {
    v = OpId::None;
  }
  if (v != OpId::None) {
    if (int64_t(r.offset) > 0)
      f.append({DwPlusUconst, r.offset});
    else if (r.offset)
      f.append({DwConstu, -r.offset, DwMinus});
    // LLVM takes a #dbg_value whose expression ends in DW_OP_deref for a variable in memory.
    if (r.is_indirect)
      f.push(DwDeref);
    else if (r.offset && !r.is_address)
      f.push(DwStackValue);
    if (r.pointee_offset)
      f.append({DwPlusUconst, r.pointee_offset});
  }
  if (r.fragment_begin || (r.fragment_size && r.fragment_size != b.variableSize(variable)))
    f.append({DwFragment, r.fragment_begin, r.fragment_size});
  out.expression = addNode(MDExpression, f);
  out.value = v;
  if (v != OpId::None)
    addOperand(v);
  // An instruction that comes later has no number yet.
  if (r.is_address || (v != OpId::None && value_ids[v] == none)) {
    out.code = r.is_address ? RecordDeclare : RecordValue;
    uint64_t value[] = {typeOf(v), uint64_t(v)};
    out.value_node = addNode(MDValue, value);
    require(out.value_node);
  } else {
    out.code = RecordValueSimple;
    if (v == OpId::None)
      out.value_node = addConstant(b.int32_type, Poison, {});
  }
  require(out.loc);
  require(out.variable);
  require(out.expression);
  records.push(out);
}

void BitcodeExporter::hoistNode(const Bitcode::Body &own, uint32_t node) {
  if (node - own.first_node >= own.numNodes() && node >= b.numModuleNodes())
    if (std::atomic_ref slot(*slotOf(node)); slot.load(std::memory_order_relaxed) != wanted)
      slot.store(wanted, std::memory_order_relaxed);
}

void BitcodeExporter::hoistLocation(const Bitcode::Body &own, uint32_t id) {
  if (id >= Func::first_inlined_loc) {
    if (std::exchange(seen_locs[id - Func::first_inlined_loc], true))
      return;
    const InlinedLoc i = in->getInlinedLoc(id);
    hoistLocation(own, i.loc);
    if (i.call != none)
      hoistLocation(own, in->inlined_calls[i.call]);
  } else if (id - own.first_location >= own.locations.size()) {
    Location l = baseLocation(id);
    hoistNode(own, l.scope);
    if (l.inlined_at)
      hoistNode(own, l.inlined_at - 1);
  }
}

void BitcodeExporter::prepare(const Func &f, uint32_t function) {
  const Bitcode::Body &own = b.bodies[function];
  in = &f;
  auto need_type = [&](unsigned code, uint32_t size) {
    MissingType type{code, size};
    if (!contains(missing_types, type) && (code == Vector ? b.findVector(b.int32_type, size) : arrayType(size)) == none)
      missing_types.push(type);
  };
  for (uint32_t i = 0; i != f.numOps(); ++i) {
    const Op &def = f[OpId(i)];
    if (def.opc == Opcode::GEP && def.extra != 1)
      need_type(ArrayType, def.extra);
    else if (def.opc == Opcode::ShuffleVector)
      need_type(Vector, f.words(OpId(i)).size());
  }
  if (!own.has_inlined)
    return;
  seen_locs.assign(f.inlined_locs.size(), false);
  auto add_records = [&](uint32_t list) {
    f.forEachRecord(list, [&](const DebugRecord &r) {
      auto [variable, loc, is_label, num_records] = f.instance(r.instance);
      hoistNode(own, variable);
      hoistLocation(own, loc);
    });
  };
  for (uint32_t i = 0; i != f.numBlocks(); ++i) {
    if (f.hasRecords())
      add_records(f.recordsAt(BlockId(i)));
    for (OpId op : f.ops(BlockId(i))) {
      const Op &def = f[op];
      Attachment a = f.attachments[op];
      if (a.loc >= Func::first_inlined_loc)
        hoistLocation(own, a.loc);
      if (a.meta) {
        Slice s = b.metadata_lists[a.meta];
        for (uint32_t j = 1; j < s.size; j += 2)
          hoistNode(own, b.metadata_fields[s.begin + j]);
      }
      if ((def.opc == Opcode::Load || def.opc == Opcode::Store) && def.extra)
        hoistNode(own, b.tag_nodes[def.extra]);
      if (isCall(def.opc))
        for (OpId v : f.operands(op))
          if (f[v].opc == Opcode::ConstOpaque && typeOf(v) == b.metadata_type)
            hoistNode(own, b.constantFieldsOf(f[v].extra)[0]);
      if (f.hasRecords())
        add_records(f.recordsAfter(op));
    }
  }
}

uint32_t BitcodeExporter::writeHoisted(BitWriter &out, uint32_t first) {
  for (const Bitcode::Body &owner : b.bodies)
    for (uint32_t i = 0; i != owner.hoisted.size(); ++i)
      if (owner.hoisted[i] == wanted)
        require(owner.first_node + i);
  numberNodes(first);
  writeNodes(out);
  return strings.size() + nodes.size();
}

//===----------------------------------------------------------------------===//
// Instructions
//===----------------------------------------------------------------------===//

// Finds the order and all that comes before the instructions.
void BitcodeExporter::collect() {
  const Func &f = *in;
  blocks.clear();
  if (f.hasRecords()) {
    dt.compute(f);
    blocks.append(dt.rpo);
  } else {
    Vec<BlockId> rpo;
    computeRPO(f, temp, rpo);
    blocks.append(rpo);
    temp.reset();
  }
  std::ranges::sort(blocks);
  block_numbers.assign(f.numBlocks(), none);
  for (uint32_t i = 0; i != blocks.size(); ++i)
    block_numbers[blocks[i]] = i;

  value_ids.assign(f.numOps(), none);
  uint32_t num_results = 0, last_loc = 0;
  for (BlockId at : blocks) {
    uint32_t at_start = f.recordsAt(at), after_last = ~0u;
    for (OpId op : f.ops(at)) {
      const Op &def = f[op];
      OperandRange operands = f.operands(op);
      // An atomic instruction has no callee.
      if (def.opc == Opcode::Call && def.extra < b.calls.size() && b.calls[def.extra].atomic_code)
        operands = operands.first(operands.size() - 1);
      for (OpId v : operands)
        addOperand(v);
      insts.push(op);
      if (f.hasRecords()) {
        // LLVM's LoopSimplify does not support records before a landing pad.
        if (def.opc != Opcode::Phi && def.opc != Opcode::LandingPad)
          for (uint32_t list : {std::exchange(at_start, ~0u), after_last})
            f.forEachRecord(list, [&](const DebugRecord &r) { addRecord(r, at); });
        after_last = f.recordsAfter(op);
      }
      if (hasResult(op))
        value_ids[op] = num_results++;

      Attachment a = f.attachments[op];
      if (a.loc && a.loc != last_loc) {
        last_loc = a.loc;
        Location l = location(a.loc);
        require(l.scope);
        if (l.inlined_at)
          require(l.inlined_at - 1);
      }
      uint32_t inst = insts.size() - 1;
      if ((def.opc == Opcode::Load || def.opc == Opcode::Store) && def.extra)
        attachments.push({inst, KindTBAA, b.tag_nodes[def.extra]});
      if (def.opc == Opcode::CondBr && def.extra)
        attachments.push({inst, KindProf, weightsNode(def.extra)});
      if (a.meta) {
        Slice s = b.metadata_lists[a.meta];
        for (uint32_t i = 0; i != s.size; i += 2) {
          uint32_t kind = b.metadata_fields[s.begin + i], node = b.metadata_fields[s.begin + i + 1];
          attachments.push({inst, kind, kind == KindLoop ? loopId(node, a.loc) : node});
        }
      }
    }
  }
}

void BitcodeExporter::writeCall(BitWriter &out, OpId op, BlockId at) {
  const Op &def = (*in)[op];
  OperandRange operands = in->operands(op);
  OpId callee = operands.back();
  std::span<const OpId> args = operands.first(operands.size() - 1);
  uint32_t function_type, list, convention, flags = 0;
  bool is_invoke = def.opc == Opcode::Invoke;
  if (def.extra >= b.calls.size()) {
    function_type = b.globals[(*in)[callee].extra].type;
    list = b.created_lists[def.extra - b.calls.size()];
    convention = 1 << CallExplicitType;
  } else {
    const Bitcode::Call &c = b.calls[def.extra];
    if (c.atomic_code) {
      if (c.atomic_code == InstStoreAtomic) {
        pushTyped(args[1]);
        pushTyped(args[0]);
      } else {
        // The two values of a cmpxchg have one type.
        for (uint32_t j = 0; j != args.size(); ++j)
          j == 2 ? push(args[j]) : void(pushTyped(args[j]));
      }
      fields.append(b.atomic_fields.slice(c.atomic_fields));
      return out.writeRecord(c.atomic_code, fields);
    }
    function_type = c.function_type;
    list = c.attributes;
    flags = fromFMF(c.fmf);
    convention = is_invoke
                     ? c.calling_conv | 1 << InvokeExplicitType
                     : c.calling_conv << CallConv | bool(def.flags & Tail) << CallTail | c.is_musttail << CallMustTail |
                           c.is_notail << CallNoTail | (flags != 0) << CallFMF | 1 << CallExplicitType;
  }
  fields.append({list, convention});
  if (is_invoke)
    for (BlockId s : in->succs(at))
      fields.push(block_numbers[s]);
  else if (flags)
    fields.push(flags);
  fields.push(function_type);
  pushTyped(callee);
  uint32_t num_params = b.types[function_type].fields.size - 2;
  for (uint32_t i = 0; i != args.size(); ++i) {
    const Op &arg = (*in)[args[i]];
    if (arg.opc == Opcode::ConstOpaque && typeOf(args[i]) == b.metadata_type)
      fields.push(inst_id - finalId(b.constantFieldsOf(arg.extra)[0]));
    else if (i < num_params)
      push(args[i]);
    else
      pushTyped(args[i]);
  }
  for (uint64_t &x : fields)
    x = uint32_t(x);
  if (is_invoke || flags)
    return out.writeRecord(is_invoke ? InstInvoke : InstCall, fields);
  writeRecord(out, InstCall, AbbrevCall);
}

void BitcodeExporter::writeInst(BitWriter &out, OpId op, BlockId at) {
  const Op &def = (*in)[op];
  OperandRange operands = in->operands(op);
  BlockRange succs = in->succs(at);
  fields.clear();
  // Adds the flags, which come last, unless they are 0.
  auto push_flags = [&](unsigned flags) {
    if (flags)
      fields.push(flags);
    return flags != 0;
  };
  // An operand with its type does not fit the abbreviation `abbrev`.
  auto write = [&](unsigned code, bool is_long = true, unsigned abbrev = Unabbreviated) {
    writeRecord(out, code, is_long ? Unabbreviated : abbrev);
  };
  unsigned fmf = fromFMF(def.flags & FMFMask), wrap = (def.flags & NUW ? 1 : 0) | (def.flags & NSW ? 2 : 0);
  if (isBinary(def.opc)) {
    bool is_long = pushTyped(operands[0]);
    push(operands[1]);
    fields.push(binaryCode(def.opc));
    bool has_flags = push_flags(def.opc >= Opcode::FAdd ? fmf : def.flags & Exact ? 1 : wrap);
    return write(InstBinop, is_long, has_flags ? AbbrevBinopFlags : AbbrevBinop);
  }
  if (isCast(def.opc)) {
    // In the order of the opcodes; LLVM's ptrtoaddr came last.
    static constexpr uint8_t codes[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 13, 10, 11, 12};
    unsigned non_negative = def.flags & NNeg ? 1 : 0;
    bool is_long = pushTyped(operands[0]);
    fields.append({typeOf(op), codes[unsigned(def.opc) - unsigned(Opcode::Trunc)]});
    is_long |= push_flags(def.opc == Opcode::Trunc    ? wrap
                          : def.opc == Opcode::ZExt   ? non_negative
                          : def.opc == Opcode::UIToFP ? non_negative | fmf << 1
                                                      : fmf);
    return write(InstCast, is_long, AbbrevCast);
  }
  unsigned align = (def.flags & AlignMask) + 1, is_volatile = def.flags & Volatile ? 1 : 0;
  switch (def.opc) {
  case Opcode::FNeg:
    pushTyped(operands[0]);
    fields.push(0);
    push_flags(fmf);
    return write(InstUnop);
  case Opcode::ICmp:
  case Opcode::FCmp: {
    bool is_int = def.opc == Opcode::ICmp, is_long = pushTyped(operands[0]);
    push(operands[1]);
    fields.push((def.flags >> PredShift) + (is_int ? 32 : 0));
    is_long |= push_flags(is_int ? def.flags & SameSign : fmf);
    return write(InstCmp2, is_long, AbbrevCmp);
  }
  case Opcode::Select:
    pushTyped(operands[1]);
    push(operands[2]);
    pushTyped(operands[0]);
    push_flags(fmf);
    return write(InstVSelect);
  case Opcode::Freeze:
    pushTyped(operands[0]);
    return write(InstFreeze);
  case Opcode::GEP: {
    fields.append({gepFlags(def.flags), def.extra == 1 ? b.int8_type : arrayType(def.extra)});
    bool is_long = pushTyped(operands[0]);
    is_long |= pushTyped(operands[1]);
    return write(InstGEP, is_long, AbbrevGEP);
  }
  case Opcode::ExtractValue:
  case Opcode::InsertValue:
    for (OpId v : operands)
      pushTyped(v);
    fields.append(in->words(op));
    return write(def.opc == Opcode::ExtractValue ? InstExtractVal : InstInsertVal);
  case Opcode::ExtractElement:
    pushTyped(operands[0]);
    pushTyped(operands[1]);
    return write(InstExtractElt);
  case Opcode::InsertElement:
    pushTyped(operands[0]);
    push(operands[1]);
    pushTyped(operands[2]);
    return write(InstInsertElt);
  case Opcode::ShuffleVector:
    pushTyped(operands[0]);
    push(operands[1]);
    fields.push(inst_id - constant_numbers[shuffleMask(op)]);
    return write(InstShuffleVec);
  case Opcode::Alloca:
    fields.push(b.numberOf(TypeId(def.extra)));
    if (operands.empty())
      fields.append({b.int32_type, constant_numbers[addInteger(b.int32_type, 1)]});
    else
      fields.append({typeOf(operands[0]), idOf(operands[0])});
    fields.push((align & 31) | 1 << 6 | (align >> 5) << 8);
    return write(InstAlloca);
  case Opcode::Load: {
    bool is_long = pushTyped(operands[0]);
    fields.append({typeOf(op), align, is_volatile});
    return write(InstLoad, is_long, AbbrevLoad);
  }
  case Opcode::Store: {
    bool is_long = pushTyped(operands[1]);
    is_long |= pushTyped(operands[0]);
    fields.append({align, is_volatile});
    return write(InstStore, is_long, AbbrevStore);
  }
  case Opcode::Call:
  case Opcode::Invoke:
    return writeCall(out, op, at);
  case Opcode::LandingPad:
    fields.append({typeOf(op), def.flags & Cleanup, operands.size()});
    for (OpId v : operands) {
      fields.push(b.types[typeOf(v)].code == ArrayType);
      pushTyped(v);
    }
    return write(InstLandingPad);
  case Opcode::Ret:
    if (operands.empty())
      return write(InstRet, false, AbbrevRetVoid);
    return write(InstRet, pushTyped(operands[0]), AbbrevRet);
  case Opcode::Br:
    fields.push(block_numbers[succs[0]]);
    return write(InstBr, false, AbbrevBr);
  case Opcode::CondBr:
    fields.append({block_numbers[succs[0]], block_numbers[succs[1]], relative(operands[0])});
    return write(InstBr, false, AbbrevCondBr);
  case Opcode::Switch:
    fields.push(typeOf(operands[0]));
    push(operands[0]);
    fields.push(block_numbers[succs[0]]);
    for (uint32_t i = 1; i != operands.size(); ++i)
      fields.append({idOf(operands[i]), block_numbers[succs[i]]});
    return write(InstSwitch);
  case Opcode::Resume:
    pushTyped(operands[0]);
    return write(InstResume);
  case Opcode::Phi: {
    BlockRange preds = in->preds(at);
    fields.push(typeOf(op));
    for (uint32_t i = 0; i != operands.size(); ++i)
      if (block_numbers[preds[i]] != none)
        fields.append({encodeSigned(int64_t(inst_id) - idOf(operands[i])), block_numbers[preds[i]]});
    return write(InstPhi, push_flags(fmf), AbbrevPhi);
  }
  default:
    assert(def.opc == Opcode::Unreachable);
    return write(InstUnreachable);
  }
}

void BitcodeExporter::run(const Func &f, uint32_t function, uint32_t first_node, BitWriter &out) {
  in = &f;
  body = &b.bodies[function];
  insts.clear();
  constants.clear();
  constant_fields.clear();
  op_constants.clear();
  constant_table.clear();
  strings.clear();
  nodes.clear();
  new_ids.clear();
  new_nodes.clear();
  new_fields.clear();
  new_table.clear();
  attachments.clear();
  records.clear();
  loop_copies.clear();
  own_ids.assign(body->numNodes(), 0);
  call_nodes.assign(f.inlined_calls.size(), none);

  for (uint32_t i = 0; i < body->attachments.size(); i += 2)
    attachments.push({none, uint32_t(body->attachments[i]), uint32_t(body->attachments[i + 1])});
  collect();
  for (const NodeAttachment &a : attachments)
    require(a.node);
  for (OpId op : insts)
    if (f[op].opc == Opcode::ShuffleVector)
      shuffleMask(op);
  if (f.numAllocas())
    addInteger(b.int32_type, 1);

  out.enter(FunctionBlock, function_width);
  out.writeRecord(DeclareBlocks, {blocks.size()});
  writeConstants(out);
  uint32_t first_arg = b.numOutputValues(), first_inst = first_arg + f.num_args + constants.size();
  for (uint32_t i = 0; i != f.num_args; ++i)
    value_ids[OpId(i)] = first_arg + i;
  for (OpConstant c : op_constants)
    value_ids[c.op] = constant_numbers[c.constant];
  for (OpId op : insts)
    if (value_ids[op] != none)
      value_ids[op] += first_inst;
  numberNodes(first_node);
  writeNodes(out);

  inst_id = first_inst;
  uint32_t record = 0;
  Location last{};
  bool has_last = false;
  BlockId at = BlockId::None;
  for (uint32_t i = 0; i != insts.size(); ++i) {
    OpId op = insts[i];
    at = f[op].block;
    writeInst(out, op, at);
    if (value_ids[op] != none)
      ++inst_id;
    if (uint32_t loc = f.attachments[op].loc) {
      Location l = location(loc);
      if (has_last && l == last) {
        out.write(AbbrevDebugLocAgain, function_width);
      } else {
        last = l, has_last = true;
        fields.clear();
        fields.append({l.line, l.column, finalId(l.scope) + 1, l.inlined_at ? finalId(l.inlined_at - 1) + 1 : 0,
                       l.is_implicit, l.atom >> 3, l.atom & 7});
        writeRecord(out, DebugLoc, AbbrevDebugLoc);
      }
    }
    for (; record != records.size() && records[record].inst == i; ++record) {
      const Record &r = records[record];
      uint32_t loc = finalId(r.loc), variable = finalId(r.variable);
      if (r.code == RecordLabel) {
        out.writeRecord(r.code, {loc, variable});
        continue;
      }
      uint32_t value = r.code != RecordValueSimple
                           ? finalId(r.value_node)
                           : inst_id - (r.value == OpId::None ? constant_numbers[r.value_node] : idOf(r.value));
      fields.clear();
      fields.append({loc, variable, finalId(r.expression), value});
      writeRecord(out, r.code, r.code == RecordValueSimple ? AbbrevRecordValue : unsigned(Unabbreviated));
    }
  }

  if (!attachments.empty()) {
    out.enter(MetadataAttachmentBlock, 3);
    for (uint32_t i = 0; i != attachments.size();) {
      uint32_t inst = attachments[i].inst;
      fields.clear();
      if (inst != none)
        fields.push(inst);
      for (; i != attachments.size() && attachments[i].inst == inst; ++i) {
        fields.push(attachments[i].kind);
        fields.push(finalId(attachments[i].node));
      }
      out.writeRecord(MDAttachment, fields);
    }
    out.exit();
  }
  out.exit();
}

//===----------------------------------------------------------------------===//
// The module
//===----------------------------------------------------------------------===//

// Threads that run passes add types and calls in any order. The output has them
// in a fixed one.

void Bitcode::addPassCalls() {
  OwnedVec<uint32_t> order;
  for (uint32_t id = calls.size(); id != info.calls.size(); ++id)
    order.push(id);
  std::ranges::sort(order, [&](uint32_t x, uint32_t y) {
    const CallInfo &a = info.calls[x], &b = info.calls[y];
    return std::tie(a.kind, a.dst_align, a.src_align) < std::tie(b.kind, b.dst_align, b.src_align);
  });
  created_lists.assign(order.size(), 0);
  for (uint32_t id : order)
    created_lists[id - calls.size()] = memIntrinsicList(info.calls[id]);
}

void Bitcode::addPassVariables(std::span<const Func> cores, const Vec<bool> &is_dead) {
  const uint32_t first = firstCreatedSymbol();
  created_index.assign(info.symbols.size() - first, none);
  for (uint32_t i = 0; i != cores.size() && !created_index.empty(); ++i)
    for (uint32_t j = 0; j != cores[i].numBlocks() && !is_dead[i]; ++j)
      for (OpId op : cores[i].ops(BlockId(j)))
        for (OpId v : cores[i].operands(op))
          if (const Op &def = cores[i][v]; def.opc == Opcode::ConstSymbol && def.extra >= first)
            if (uint32_t &n = created_index[def.extra - first]; n == none)
              n = created_variables.push(def.extra);
}

void Bitcode::addPassConstants() {
  const uint32_t num = created_variables.size(), first = numValues() + num;
  auto add = [&](uint32_t type, uint32_t code, std::initializer_list<uint64_t> fields) -> uint64_t {
    return first + pass_constants.push({type, code, pass_constant_fields.append(fields)});
  };
  // The initializers come first.
  for (uint32_t symbol : created_variables) {
    const SymbolInfo &s = info.symbols[symbol];
    if (s.num_addresses)
      add(addType(ArrayType, {s.num_addresses, int32_type}), Aggregate, {});
    else
      add(numberOf(info.getBytesType(s.size)), Data, {});
  }
  // trunc (sub (ptrtoint (symbol + offset), ptrtoint table))
  enum : uint64_t { TruncCast = 0, PtrToIntCast = 9, SubOperator = 1 };
  OwnedVec<uint64_t> entries;
  for (uint32_t i = 0; i != num; ++i) {
    const SymbolInfo &s = info.symbols[created_variables[i]];
    if (!s.num_addresses)
      continue;
    const uint64_t table = add(int64_type, CECast, {PtrToIntCast, ptr_type, numValues() + i});
    entries.clear();
    for (uint32_t j = 0; j != s.num_addresses; ++j) {
      const ModuleInfo::RelativeAddress a = info.relative_addresses[s.first_address + j];
      if (a.symbol == none) {
        entries.push(add(int32_type, Null, {}));
        continue;
      }
      uint64_t target = a.symbol;
      if (a.offset) {
        const uint64_t offset = add(int64_type, ConstInteger, {encodeSigned(a.offset)});
        target = add(ptr_type, CEGEP, {int8_type, 0, ptr_type, target, int64_type, offset});
      }
      const uint64_t address = add(int64_type, CECast, {PtrToIntCast, ptr_type, target});
      const uint64_t distance = add(int64_type, CEBinop, {SubOperator, address, table});
      entries.push(add(int32_type, CECast, {TruncCast, int64_type, distance}));
    }
    pass_constants[i].fields = pass_constant_fields.append(entries);
  }
}

// Writes private constants without a name, and their initializers.
void Bitcode::writePassVariables(BitWriter &out) {
  const uint32_t num = created_variables.size();
  for (uint32_t i = 0; i != num; ++i) {
    const uint64_t initializer = numValues() + num + i, align = info.symbols[created_variables[i]].align;
    // The name, the type, constant and with an explicit type, private linkage, the alignment, unnamed_addr.
    out.writeRecord(GlobalVar, {0, 0, pass_constants[i].type, 3, initializer + 1, 9, align + 1, 0, 0, 0, 1});
  }
  out.enter(ConstantsBlock, 4);
  OwnedVec<uint64_t> f;
  for (uint32_t i = 0; i != pass_constants.size(); ++i) {
    const Constant &c = pass_constants[i];
    f.clear();
    f.append(pass_constant_fields.slice(c.fields));
    if (c.code == Data) {
      const SymbolInfo &s = info.symbols[created_variables[i]];
      for (uint64_t j = 0; j != s.size; ++j)
        f.push(s.data[j]);
    }
    out.writeRecord(SetType, {c.type});
    out.writeRecord(c.code, f);
  }
  out.exit();
}

// Of the types that passes create, only vectors can be Other.
static bool isVector(const TypeInfo &t) { return t.kind == TypeKind::Vector || t.kind == TypeKind::Other; }

void Bitcode::addPassTypes() {
  first_pass_type = types.size();
  OwnedVec<uint32_t> order;
  for (uint32_t id = first_pass_type; id != info.types.size(); ++id)
    order.push(id);
  std::ranges::sort(order, [&](uint32_t x, uint32_t y) {
    const TypeInfo &a = info.types[TypeId(x)], &b = info.types[TypeId(y)];
    // Vectors have an element, which is before them.
    auto key = [&](const TypeInfo &t) {
      const TypeInfo &e = info.types[t.element];
      return std::tuple(t.kind, t.bits, t.size, isVector(t) ? e.kind : TypeKind::Void, isVector(t) ? e.bits : 0);
    };
    return key(a) < key(b);
  });
  pass_types.assign(order.size(), 0);
  for (uint32_t id : order) {
    pass_types[id - first_pass_type] = types.size();
    const TypeInfo &t = info.types[TypeId(id)];
    if (t.kind == TypeKind::Int)
      types.push({Integer, 0, 0, type_fields.append({t.bits}), true, t.bits});
    else if (isVector(t))
      types.push(
          {Vector, 0, 0, type_fields.append({t.bits / info.types[t.element].bits, numberOf(t.element)}), true, t.bits});
    else
      types.push({ArrayType, 0, 0, type_fields.append({t.size, int8_type}), true, t.size * 8});
  }
}

// Writes the header of block `i`. Returns where its contents begin.
uint64_t Bitcode::copyHeader(BitWriter &out, const Item &i) const {
  BitReader r = in.nested();
  r.pos = i.begin;
  out.enter(i.id, r.readVBR(4));
  r.align();
  return r.pos + 32;
}

void Bitcode::copyBlock(BitWriter &out, const Item &i) const {
  const uint64_t begin = copyHeader(out, i);
  out.appendWords(in.bytes() + begin / 8, (i.end - begin) / 32);
  out.close();
}

void Bitcode::writeTypes(BitWriter &out, const Item &i) const {
  BitReader r = in.nested();
  r.pos = i.begin;
  r.enter(nullptr);
  out.enter(i.id, r.width);
  OwnedVec<uint64_t> fields;
  const uint64_t begin = r.pos;
  uint64_t end = begin;
  unsigned id;
  for (; (id = r.readAbbrevId()) == DefineAbbrev; end = r.pos)
    r.defineAbbrev();
  out.appendBits(in, begin, end);
  // The first record is the number of types.
  r.readRecord(id, fields);
  out.writeRecord(NumEntry, {types.size()});
  out.appendBits(in, r.pos, i.last);
  for (uint32_t id = num_file_types; id != types.size(); ++id)
    out.writeRecord(types[id].code, fieldsOf(types[id]));
  out.exit();
}

// Writes block `i` of the module with what is new.
void Bitcode::writeBlock(BitWriter &out, const Item &i) const {
  OwnedVec<uint64_t> f;
  switch (i.id) {
  case BlockInfoBlock:
    out.enter(BlockInfoBlock, 2);
    for (uint64_t block = 0; block != block_abbrevs.size(); ++block) {
      const AbbrevList &abbrevs = block_abbrevs[block];
      if (!abbrevs.size())
        continue;
      out.writeRecord(1, {block});
      for (uint32_t j = 0; j != abbrevs.size(); ++j)
        out.defineAbbrev(abbrevs[j]);
    }
    out.exit();
    break;
  case TypeBlock:
    if (types.size() == num_file_types)
      copyBlock(out, i);
    else
      writeTypes(out, i);
    break;
  case ParamAttrGroupBlock:
    out.appendBits(in, copyHeader(out, i), i.last);
    for (const AttributeGroup &g : groups) {
      if (g.id < num_file_groups)
        continue;
      f.clear();
      f.append({g.id, g.index});
      for (const Attribute &a : attributes.slice(g.attributes))
        f.append(attribute_fields.slice(a.fields));
      out.writeRecord(3, f);
    }
    out.exit();
    break;
  case ParamAttrBlock:
    out.appendBits(in, copyHeader(out, i), i.last);
    for (uint32_t j = num_file_lists; j < attribute_lists.size(); ++j) {
      f.clear();
      for (uint32_t g : groupsOf(j + 1))
        f.push(groups[g].id);
      out.writeRecord(2, f);
    }
    out.exit();
    break;
  case ValueSymtabBlock:
  case UseListBlock:
    break;
  default:
    copyBlock(out, i);
  }
}

namespace {
// The string table of the output. It has only the names in use.
class NameTable {
  std::string_view in;
  IdTable ids;
  struct Name {
    uint64_t begin, size, new_begin;
  };
  OwnedVec<Name> names;

public:
  std::string out;

  explicit NameTable(std::string_view in) : in(in) {}
  // Replaces the slice of the old table that a record begins with.
  void rename(OwnedVec<uint64_t> &fields) {
    uint32_t new_id = names.size();
    uint32_t id = ids.findOrAdd(fields[0], new_id, [&](uint32_t other) {
      return names[other].begin == fields[0] && names[other].size == fields[1];
    });
    if (id == new_id) {
      names.push({fields[0], fields[1], out.size()});
      out += in.substr(fields[0], fields[1]);
    }
    fields[0] = names[id].new_begin;
  }
};
} // namespace

void Bitcode::write(BitWriter &out, std::span<const Func> cores, const Vec<bool> &is_dead, ThreadPool &pool) {
  addPassTypes();
  addPassCalls();
  addPassVariables(cores, is_dead);
  addPassConstants();
  std::vector<BitcodeExporter> exporters;
  for (unsigned i = 0; i != pool.size(); ++i)
    exporters.emplace_back(*this, pool.arena(i).temp);
  pool.parallelFor(cores.size(), [&](unsigned thread, uint32_t i) {
    if (!is_dead[i])
      exporters[thread].prepare(cores[i], i);
  });
  std::set<BitcodeExporter::MissingType> missing_types;
  for (const BitcodeExporter &e : exporters)
    missing_types.insert(e.missing_types.begin(), e.missing_types.end());
  for (auto [code, size] : missing_types)
    addType(code, {size, code == Vector ? int32_type : int8_type});
  block_abbrevs[FunctionBlock] = functionAbbrevs(std::bit_width(types.size()));
  BitWriter hoisted;
  hoisted.width = module_width;
  uint32_t first_node = numModuleNodes() + exporters[0].writeHoisted(hoisted, numModuleNodes());

  std::vector<BitWriter> functions(pool.size());
  for (BitWriter &w : functions)
    w.width = module_width;
  // Where function i is.
  struct Part {
    unsigned thread;
    uint32_t begin, size;
  };
  OwnedVec<Part> parts;
  parts.assign(cores.size(), {});
  pool.parallelFor(cores.size(), [&](unsigned thread, uint32_t i) {
    if (is_dead[i])
      return;
    uint32_t begin = functions[thread].contents().size();
    exporters[thread].run(cores[i], i, first_node, functions[thread]);
    parts[i] = {thread, begin, uint32_t(functions[thread].contents().size()) - begin};
  });

  static const uint8_t magic[] = {'B', 'C', 0xc0, 0xde};
  out.appendWords(magic, 1);
  copyBlock(out, identification);
  out.enter(ModuleBlock, module_width);
  OwnedVec<bool> is_removed;
  is_removed.assign(globals.size(), false);
  for (uint32_t i = 0; i != cores.size(); ++i)
    is_removed[bodies[i].global] = is_dead[i];
  for (uint32_t i = 0; i != globals.size(); ++i)
    is_removed[i] = is_removed[i] || info.symbols[i].is_dead;
  // Their numbers begin with 1. Those that are not used have 0.
  OwnedVec<uint32_t> new_comdats;
  new_comdats.assign(comdats.size() + 1, 0);
  for (uint32_t i = 0; i != globals.size(); ++i)
    if (!is_removed[i])
      new_comdats[globals[i].comdat] = 1;
  new_comdats[0] = 0;
  uint32_t num_comdats = 0;
  for (uint32_t &n : new_comdats)
    n = n ? ++num_comdats : 0;
  NameTable names(strtab);
  BitReader &r = module_reader;
  OwnedVec<uint64_t> fields;
  uint32_t next_comdat = 1, next_global = 0;
  bool is_after_removed = false;
  uint64_t symtab_offset_end = 0, guid_list_end = 0;
  OwnedVec<uint64_t> guids;
  OwnedVec<uint32_t> offsets;
  offsets.assign(cores.size(), 0);
  auto write_functions = [&] {
    if (!created_variables.empty())
      writePassVariables(out);
    out.appendWords(hoisted.contents().data(), hoisted.contents().size());
    for (uint32_t i = 0; i != cores.size(); ++i) {
      offsets[i] = out.contents().size();
      out.appendWords(functions[parts[i].thread].contents().data() + parts[i].begin, parts[i].size);
    }
  };
  for (const Item &i : items) {
    bool is_global =
        !i.is_block && (i.id == GlobalVar || i.id == ModuleCode::Function || i.id == Alias || i.id == IFunc);
    // Write a poison constant for each global value that was removed: the values behind it keep their numbers, and
    // metadata that refers to it still finds a pointer.
    bool is_next_removed = is_global && is_removed[next_global];
    if (is_next_removed && !is_after_removed) {
      out.enter(ConstantsBlock, 4);
      out.writeRecord(SetType, {ptr_type});
    } else if (!is_next_removed && is_after_removed) {
      out.exit();
    }
    is_after_removed = is_next_removed;
    if (is_next_removed) {
      out.writeRecord(Poison, {});
      ++next_global;
      continue;
    }
    if (!i.is_block) {
      if (i.id == VSTOffset || i.id == GUIDList) {
        out.appendBits(in, i.begin, i.end);
        (i.id == VSTOffset ? symtab_offset_end : guid_list_end) = out.pos();
        if (i.id == GUIDList) {
          r.pos = i.begin;
          r.readRecord(r.readAbbrevId(), guids);
        }
        continue;
      }
      bool is_comdat = i.id == ModuleCode::Comdat;
      if (!is_global && !is_comdat) {
        out.appendBits(in, i.begin, i.end);
        continue;
      }
      if (is_comdat && !new_comdats[next_comdat++])
        continue;
      r.pos = i.begin;
      unsigned abbrev = r.readAbbrevId();
      fields.clear();
      r.readRecord(abbrev, fields);
      names.rename(fields);
      if (is_global) {
        const Global &g = globals[next_global++];
        if (uint32_t n = partitionField(i.id); n < fields.size())
          fields[n] = 0;
        if (g.comdat)
          fields[i.id == GlobalVar ? 13 : 14] = new_comdats[g.comdat];
        if (i.id == ModuleCode::Function) {
          fields[6] = g.attributes;
          fields[16] = g.personality;
        }
      }
      out.writeRecord(i.id, fields, abbrev, r.getAbbrev(abbrev));
      continue;
    }
    if (i.id != FunctionBlock)
      writeBlock(out, i);
    else if (offsets.empty() || !offsets[0])
      write_functions();
  }

  // Offsets count words from the word before the identification.
  uint32_t symtab_offset = out.pos() / 32;
  out.enter(ValueSymtabBlock, 4);
  for (uint32_t i = 0; i != cores.size(); ++i)
    if (!is_dead[i])
      out.writeRecord(3, {bodies[i].global, offsets[i]}); // VST_CODE_FNENTRY
  out.exit();
  out.exit();
  if (symtab_offset_end)
    out.patch(symtab_offset_end - 32, symtab_offset);
  // Two halves for each value.
  for (uint32_t i = 0; i != globals.size(); ++i)
    for (uint64_t n = 2 * uint64_t(i), half = n; is_removed[i] && half != n + 2; ++half)
      if (half < guids.size())
        out.patch(guid_list_end - 32 * (guids.size() - half), 0);
  out.enter(StrtabBlock, 3);
  static constexpr AbbrevOp names_abbrev[] = {{AbbrevOp::Literal, 1}, {AbbrevOp::Blob}};
  out.defineAbbrev(names_abbrev);
  out.writeBlob(FirstAbbrev, names.out);
  out.exit();
}
} // namespace miniopt
