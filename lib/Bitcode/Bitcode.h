//===- Bitcode.h - Modules in LLVM's bitcode --------------------*- C++ -*-===//
#pragma once

#include "Bitcode/Bitstream.h"
#include "IR/IR.h"
#include "Support/DenseMap.h"
#include "Support/IdTable.h"
#include "Support/Parallel.h"
#include <array>
#include <memory>
#include <mutex>
#include <string_view>

namespace miniopt {
// Finds the range that has an id among consecutive ones.
class RangeTable {
  static constexpr unsigned page_shift = 8;
  OwnedVec<uint32_t> begins;
  // By page of ids: the last range that begins at or before its first id.
  OwnedVec<uint32_t> pages;

public:
  // `begin` is not less than that of the range before.
  void add(uint32_t begin) {
    while (uint64_t(pages.size()) << page_shift < begin)
      pages.push(begins.empty() ? 0 : begins.size() - 1);
    begins.push(begin);
  }
  uint32_t find(uint32_t id) const {
    uint32_t page = id >> page_shift, n = page < pages.size() ? pages[page] : begins.size() - 1;
    while (n + 1 != begins.size() && begins[n + 1] <= id)
      ++n;
    return n;
  }
};

// A module in the bitcode of one version of LLVM, whose newer or rarer parts
// are not understood. Types, global values, constants of the module, attribute
// lists and metadata keep the numbers of the file, so that write() can copy the
// blocks that define them. Thus the ids of ModuleInfo::types and ModuleInfo::symbols
// are the numbers of types and of global values and constants.
class Bitcode {
public:
  // Reads all but the function bodies. `bytes` stays alive, and eight more
  // bytes are readable. Returns why the module is not understood, or null.
  const char *read(std::span<const uint8_t> bytes, std::string_view producer);
  uint32_t numFunctions() const { return bodies.size(); }
  std::string_view name(uint32_t function) const { return nameOf(bodies[function].global); }
  // Fills `cores`, one for each function. Returns why one is not understood, or
  // null.
  const char *import(std::span<Func> cores, ThreadPool &pool);
  // Changes the attributes of `caller`, which has a copy of `callee`.
  void mergeAttributes(uint32_t caller, uint32_t callee);
  // The output does not depend on the number of threads.
  void write(BitWriter &out, std::span<const Func> cores, const Vec<bool> &is_dead, ThreadPool &pool);

  ModuleInfo info;
  // The instructions of all functions.
  uint64_t num_insts = 0;

private:
  friend class BitcodeImporter;
  friend class BitcodeExporter;
  static constexpr uint32_t none = ~0u;
  // Longer chains of nodes are taken for cycles.
  static constexpr unsigned max_metadata_depth = 1000;

  // The code of its record is a TYPE_CODE.
  struct Type {
    uint8_t code;
    // Log2 of the alignments.
    uint8_t align = 0, pref_align = 0;
    Slice fields;
    bool is_sized = false;
    // Without padding.
    uint64_t bits = 0;
  };
  struct Global {
    // The code of its record is a MODULE_CODE.
    uint8_t code;
    uint8_t linkage;
    bool is_declaration, is_constant;
    // Has a use other than an access by a load, a store or a memory intrinsic, or if it is a function, as the callee or
    // an argument of a call.
    bool is_captured = false;
    bool is_externally_initialized = false;
    bool has_gc = false;
    bool is_dso_local = false, is_thread_local = false;
    uint8_t align;
    uint32_t type, address_space, attributes = 0, comdat = 0, calling_conv = 0, personality = 0, initializer = 0;
    Slice name;
    // The bits of the record.
    uint64_t begin, end;
    bool isLocal() const { return linkage == 3 || linkage == 9; }
    bool isInterposable() const { return linkage == 16 || linkage == 18 || linkage == 7 || linkage == 8; }
    bool isODR() const { return linkage == 17 || linkage == 19; }
  };
  // The code of its record is a CST_CODE; as_metadata has the number of a node.
  struct Constant {
    uint32_t type, code;
    Slice fields;
  };
  static constexpr uint32_t as_metadata = 1000;
  struct Attribute {
    // 0: enum, 1: integer, 3 and 4: strings, 5 and 6: type, 7 and 8: ranges.
    uint32_t form, kind;
    uint64_t value;
    std::string_view key, text;
    // In attribute_fields.
    Slice fields;
  };
  struct AttributeGroup {
    // In the file.
    uint32_t id;
    // The return value is 0, the parameters follow, ~0 is the function.
    uint32_t index;
    Slice attributes;
  };
  struct Location {
    uint32_t line, column;
    // A node.
    uint32_t scope;
    // A node + 1, or 0.
    uint32_t inlined_at;
    bool is_implicit;
    // The group, and in the low bits the rank.
    uint64_t atom = 0;
    bool operator==(const Location &) const = default;
  };
  struct Node {
    // METADATA_CODE
    uint32_t code;
    Slice fields;
  };
  struct Body {
    uint32_t global;
    // Where the header of the block goes on after its number.
    uint64_t pos;
    // The ids of its locations and nodes begin here.
    uint32_t first_location, first_node;
    OwnedVec<std::string_view> strings;
    // Their ids follow those of the strings.
    OwnedVec<Node> nodes;
    OwnedVec<uint64_t> node_fields;
    OwnedVec<Location> locations;
    // Pairs of a kind and a node.
    OwnedVec<uint64_t> attachments;
    // Has copies of others, which use their nodes.
    bool has_inlined = false;
    // For each string and node: 0, or if other functions use it, its number in
    // the output + 1. Empty if this function was not inlined.
    OwnedVec<uint32_t> hoisted;
    uint32_t numNodes() const { return strings.size() + nodes.size(); }
  };
  struct Call {
    uint32_t function_type, attributes, callee, calling_conv, fmf;
    bool is_freestanding, is_invoke, is_musttail, is_notail;
    // FUNC_CODE of an atomic instruction, or 0.
    uint32_t atomic_code = 0;
    bool is_volatile = false;
    // What follows its operands.
    Slice atomic_fields;
    uint64_t hash() const {
      uint64_t h = function_type;
      for (uint32_t x : {attributes, callee, calling_conv, fmf, is_freestanding * 2u + is_invoke})
        h = h * 0x9e3779b97f4a7c15 + x;
      return h;
    }
    bool isEqual(const Call &c) const {
      return function_type == c.function_type && attributes == c.attributes && callee == c.callee &&
             calling_conv == c.calling_conv && fmf == c.fmf && is_musttail == c.is_musttail &&
             is_notail == c.is_notail && is_freestanding == c.is_freestanding && is_invoke == c.is_invoke &&
             !atomic_code && !c.atomic_code;
    }
  };
  // A block or a record; the bits of a block follow its number.
  struct Item {
    uint32_t id;
    bool is_block;
    uint64_t begin, end;
    // Where the end marker of a block is.
    uint64_t last = 0;
  };

  BitReader in;
  const char *failure = nullptr;
  std::array<AbbrevList, 32> block_abbrevs;
  OwnedVec<Item> items;
  unsigned module_width = 0;
  // Has the abbreviations of the module.
  BitReader module_reader;
  // Where the end marker of the last block that readBlock() read is.
  uint64_t block_end = 0;
  Item identification{};
  std::string_view strtab;

  OwnedVec<Type> types;
  OwnedVec<uint64_t> type_fields;
  uint32_t num_file_types = 0;
  uint32_t void_type = none, int1_type = none, int8_type = none, int32_type = none, int64_type = none, ptr_type = none,
           metadata_type = none;

  struct AlignSpec {
    char kind;
    uint32_t bits;
    uint8_t align, pref_align;
  };
  OwnedVec<AlignSpec> align_specs;
  struct PointerSpec {
    uint32_t space, bits;
    uint8_t align;
  };
  OwnedVec<PointerSpec> pointer_specs;
  std::string triple, data_layout;

  OwnedVec<uint64_t> attribute_fields;
  OwnedVec<Attribute> attributes;
  OwnedVec<AttributeGroup> groups;
  // By the number of the group in the file.
  OwnedVec<uint32_t> group_ids;
  // Attribute list n + 1: a slice of list_groups.
  OwnedVec<Slice> attribute_lists;
  OwnedVec<uint32_t> list_groups;
  uint32_t num_file_groups = 0, num_file_lists = 0;

  OwnedVec<Global> globals;
  // Their names.
  OwnedVec<Slice> comdats;
  // Those of the module.
  OwnedVec<Constant> constants;
  OwnedVec<uint64_t> constant_fields;
  // Those of functions that ModuleInfo::symbols has.
  OwnedVec<Constant> added_constants;
  OwnedVec<uint64_t> added_fields;
  IdTable constant_ids;
  // The strings and arrays of numbers of the module are here, not in
  // constant_fields.
  OwnedVec<uint8_t> module_data;
  static bool isData(unsigned code);
  std::vector<std::unique_ptr<char[]>> attribute_chars;

  // Metadata of the module: strings, then nodes at these bits.
  uint32_t num_strings = 0;
  OwnedVec<uint64_t> node_bits;
  AbbrevList node_abbrevs;
  unsigned node_width = 0;
  uint32_t errno_node = ~0u;
  // Numbers of the strings llvm.loop.vectorize.width, llvm.loop.mustprogress and branch_weights, set by readMetadata().
  // ~0u: the module has no such string.
  uint32_t width_string = ~0u, progress_string = ~0u, weights_string = ~0u;
  uint32_t numModuleNodes() const { return num_strings + node_bits.size(); }

  std::vector<Body> bodies;
  // By the ids of nodes and of locations.
  RangeTable node_owners, location_owners;
  OwnedVec<Call> calls;
  OwnedVec<uint64_t> atomic_fields;
  IdTable call_ids, signature_ids, tag_ids, tbaa_type_ids, metadata_ids;
  struct Signature {
    uint32_t type, calling_conv;
  };
  OwnedVec<Signature> signatures;
  struct TBAANode {
    uint32_t node, type;
  };
  OwnedVec<TBAANode> tbaa_nodes;
  OwnedVec<uint32_t> tag_nodes;
  // Lists of a kind and a node.
  OwnedVec<Slice> metadata_lists;
  OwnedVec<uint64_t> metadata_fields;
  // Guards what functions add to the tables above and to info.
  std::mutex mutex;

  // The number in the output of each type that a pass created. In info, they
  // begin at first_pass_type.
  OwnedVec<uint32_t> pass_types;
  uint32_t first_pass_type = 0;
  // The attribute list of each call that a pass created.
  OwnedVec<uint32_t> created_lists;
  // The variables that passes created and the functions use, by their numbers in ModuleInfo::symbols. In the output
  // they follow the values of the file, and then their initializers.
  OwnedVec<uint32_t> created_variables;
  // The module flag "Code Model" is there.
  bool has_code_model = false;
  // Those initializers, and the constants that they need. The fields of the former are empty if SymbolInfo::data has
  // the contents.
  OwnedVec<Constant> pass_constants;
  OwnedVec<uint64_t> pass_constant_fields;
  // The index there of each that a pass created, or none.
  OwnedVec<uint32_t> created_index;

  bool fail(const char *why) {
    if (!failure)
      failure = why;
    return false;
  }
  template <class RecordFn, class BlockFn> bool readBlock(BitReader &r, RecordFn on_record, BlockFn on_block);
  template <class RecordFn> bool readBlock(BitReader &r, RecordFn on_record) {
    return readBlock(r, on_record, [&](unsigned) { return r.skip(), true; });
  }
  bool readModule(BitReader &r);
  bool readBlockInfo(BitReader &r);
  bool readDataLayout(std::string_view layout);
  bool readTypes(BitReader &r);
  bool layOutTypes();
  // Adds a type that the file does not have.
  uint32_t addType(unsigned code, std::initializer_list<uint64_t> fields);
  // Computes entry `id` of ModuleInfo::types, the next one.
  bool layOutType(uint32_t id);
  uint8_t alignOf(char kind, uint32_t bits, bool is_preferred) const;
  bool readAttributeGroups(BitReader &r);
  bool readAttributeLists(BitReader &r);
  bool readConstants(BitReader &r);
  bool readMetadataKinds(BitReader &r);
  bool readMetadata(BitReader &r);
  bool readGlobal(unsigned code, std::span<const uint64_t> fields, uint64_t begin, uint64_t end);
  void markCaptured(uint32_t constant);
  void addSymbols();
  void addFunctions();

  std::span<const uint64_t> fieldsOf(const Type &t) const { return type_fields.slice(t.fields); }
  uint64_t allocSize(uint32_t type) const { return info.types[TypeId(type)].size; }
  uint32_t findVector(uint32_t element, uint64_t count) const;
  // Replaces `type`, an array or a vector, by the type of its elements. Returns
  // how many bytes they are apart, or all ones for another type.
  uint64_t enterElements(uint32_t &type) const;
  // Replaces `type` by that of its part `x`, which begins at `offset`. Returns
  // false if there is none.
  bool enterPart(uint32_t &type, uint64_t x, int64_t &offset) const;
  std::string_view nameOf(uint32_t global) const {
    Slice name = globals[global].name;
    return strtab.substr(name.begin, name.size);
  }

  const Attribute *findAttribute(uint32_t list, uint32_t index, unsigned kind) const;
  const Attribute *findAttribute(uint32_t list, uint32_t index, std::string_view key) const;
  std::span<const uint32_t> groupsOf(uint32_t list) const;
  std::span<const Attribute> attributesOf(uint32_t list, uint32_t index) const;
  static constexpr uint32_t function_index = ~0u;
  uint32_t memIntrinsicList(const CallInfo &c);
  void addPassTypes();
  void addPassCalls();
  void addPassVariables(std::span<const Func> cores, const Vec<bool> &is_dead);
  void addPassConstants();
  void writePassVariables(BitWriter &out);
  void copyBlock(BitWriter &out, const Item &i) const;
  uint64_t copyHeader(BitWriter &out, const Item &i) const;
  void writeBlock(BitWriter &out, const Item &i) const;
  void writeTypes(BitWriter &out, const Item &i) const;
  std::string featuresOf(uint32_t list) const;
  // Returns `list` without `removed` at `index`, and with `added`.
  uint32_t changeAttributes(uint32_t list, uint32_t index, std::span<const Attribute *const> removed,
                            std::span<const Attribute> added);
  Attribute makeAttribute(uint32_t kind, uint64_t value);
  uint32_t addAttributeList(const Vec<uint32_t> &list);
  // The list after inlining for a pair of a caller's list and a callee's.
  DenseMap<uint64_t, uint32_t> merged_lists;
  uint32_t mergeLists(uint32_t caller, uint32_t callee);

  uint32_t numValues() const { return globals.size() + constants.size(); }
  // The same for the output.
  uint32_t numOutputValues() const { return numValues() + created_variables.size() + pass_constants.size(); }
  uint32_t firstCreatedSymbol() const { return numValues() + added_constants.size(); }
  const Constant &constant(uint32_t symbol) const {
    return symbol < numValues() ? constants[symbol - globals.size()] : added_constants[symbol - numValues()];
  }
  std::span<const uint64_t> constantFieldsOf(uint32_t symbol) const {
    Slice s = constant(symbol).fields;
    return (symbol < numValues() ? constant_fields : added_fields).slice(s);
  }
  uint32_t numberOf(TypeId type) const {
    uint32_t n = uint32_t(type) - first_pass_type;
    return n < pass_types.size() ? pass_types[n] : uint32_t(type);
  }
  // The number of `c`, whose operands have such numbers.
  uint32_t constantId(uint32_t type, uint32_t code, std::span<const uint64_t> fields);
  uint32_t signatureId(uint32_t function_type, uint32_t calling_conv);
  uint32_t callId(const Call &c);
  CallInfo getCallInfo(const Call &c) const;

  // The function that node `n` is local to, or none.
  uint32_t ownerOf(uint32_t n) const;
  bool isString(uint32_t n) const;
  // Returns whether the first field of `node` is the string `s`. `in_module` is the number of `s` in the module or ~0u.
  bool beginsWith(std::span<const uint64_t> node, std::string_view s, uint32_t in_module) const;
  // Returns the probability of the first successor from node `n`, the !prof metadata of a CondBr, or 0 if `n` is not a
  // branch_weights node with two weights.
  uint32_t probabilityOf(uint32_t n) const;
  // Adds what `n`, a node in that of a loop, says.
  void addLoopFacts(uint32_t n, ModuleInfo::LoopFacts &facts) const;
  // Replaces `fields` by those of node `n` and returns its code, or 0 if it is
  // not understood. The nodes that it names exist.
  uint32_t readNode(uint32_t n, OwnedVec<uint64_t> &fields) const;
  uint32_t tagId(uint32_t node);
  uint32_t tbaaType(uint32_t node);
  uint32_t metadataId(std::span<const uint64_t> list);
  // The value of a constant integer.
  bool isInteger(uint32_t value, int64_t &x) const;
  // The same for the field of a node that is another node + 1, or 0.
  bool isIntegerNode(uint64_t field, int64_t &x) const;
  // 0 if it is not known.
  uint64_t variableSize(uint32_t variable) const;
};

// Creates functions. Each thread needs its own.
class BitcodeImporter {
public:
  BitcodeImporter(Bitcode &b) : b(b) {}
  // Fills the empty `f`. Returns why the function is not understood, or null.
  const char *import(uint32_t function, Func &f);
  // The instructions of all functions imported so far.
  uint64_t num_insts = 0;

private:
  static constexpr uint32_t none = Bitcode::none;
  struct Inst {
    // FUNC_CODE
    uint32_t code;
    // The type of the result, or none.
    uint32_t type;
    // The number of the result in local_ops.
    uint32_t value;
    // Values are absolute numbers.
    Slice fields;
    uint32_t location;
    Slice records;
    Slice attachments;
  };
  struct Record {
    uint32_t code;
    Slice fields;
  };

  Bitcode &b;
  // What this importer has found in the tables of the module, without the lock.
  struct KnownCall {
    Bitcode::Call call;
    uint32_t id;
  };
  OwnedVec<KnownCall> known_calls;
  struct KnownTag {
    uint32_t node, id;
  };
  OwnedVec<KnownTag> known_tags;
  IdTable call_ids, tag_ids;
  // Maps the variable and inlinedAt of a debug record to the VariableInstance of the current function.
  IdTable instance_ids;

  Bitcode::Body *body = nullptr;
  Func *out = nullptr;
  const char *failure = nullptr;

  OwnedVec<uint64_t> record, fields;
  OwnedVec<Inst> insts;
  OwnedVec<Record> records;
  OwnedVec<uint32_t> block_starts;
  uint32_t first_local = 0, num_args = 0;
  // The types of the values from first_local on: arguments, constants,
  // instructions.
  OwnedVec<uint32_t> value_types;
  OwnedVec<Bitcode::Constant> local_constants;
  OwnedVec<uint64_t> local_fields;
  // By local constant: what globalConstant() returned, none, or being_added.
  OwnedVec<uint32_t> global_constants;
  static constexpr uint32_t being_added = none - 1;
  // The ops of the values before first_local, and of those from it on.
  OwnedVec<OpId> module_ops, local_ops;
  OwnedVec<uint32_t> used_module_ops;
  OwnedVec<BlockId> block_ids;
  OwnedVec<uint32_t> rpo;
  struct Phi {
    uint32_t inst;
    OpId op;
  };
  OwnedVec<Phi> phis;
  OwnedVec<OpId> operands;
  OwnedVec<uint32_t> words;
  // GEPs whose uses are to be checked.
  OwnedVec<OpId> worklist;
  bool is_freestanding = false;

  bool fail(const char *why) {
    if (!failure)
      failure = why;
    return false;
  }
  uint32_t typeOf(uint32_t value) const;
  const Bitcode::Constant *asConstant(uint32_t value, std::span<const uint64_t> &fields) const;
  // Whether it is a constant integer, whose low 64 bits are `x`.
  bool asInteger(uint32_t value, int64_t &x) const;
  bool readBody();
  bool readConstants(BitReader &r);
  bool readMetadata(BitReader &r);
  bool readInst(unsigned code, std::span<const uint64_t> r);
  bool readShuffleMask(uint32_t value);
  void createArgs();
  void createBlocks();
  template <class Fn> void forEachSuccessor(const Inst &i, Fn fn) const;
  uint32_t endOf(uint32_t block) const {
    return block + 1 == block_starts.size() ? insts.size() : block_starts[block + 1];
  }
  // The id of node `n` of the file, which may be local.
  uint32_t globalNode(uint64_t n);
  uint32_t globalConstant(uint32_t value);
  OpId constantOp(uint32_t value);
  OpId use(uint32_t value);
  // Appends `values` to operands.
  void useAll(std::span<const uint64_t> values) {
    for (uint64_t v : values)
      operands.push(use(v));
  }
  OpId useMetadata(uint32_t node);
  OpId create(Opcode opc, const Inst &i, BlockId at, unsigned flags = 0, uint32_t extra = 0);
  uint32_t callId(const Bitcode::Call &c);
  uint32_t tagId(uint32_t node);
  OpId createCall(const Inst &i, BlockId at);
  OpId createAtomic(const Inst &i, BlockId at);
  OpId createGEP(const Inst &i, BlockId at);
  OpId createOp(uint32_t n, BlockId at);
  void createRecord(const Record &r, BlockId at);
  void setPhiOperands();
  void findCaptures();
};
} // namespace miniopt
