//===- BitcodeReader.cpp - What a module has besides functions ------------===//
#include "Bitcode/Bitcode.h"
#include "Bitcode/BitcodeCodes.h"

namespace miniopt {
using namespace bitcode;

template <class RecordFn, class BlockFn> bool Bitcode::readBlock(BitReader &r, RecordFn on_record, BlockFn on_block) {
  OwnedVec<uint64_t> fields;
  for (;;) {
    uint64_t begin = r.pos;
    unsigned id = r.readAbbrevId();
    if (r.has_failed)
      return fail("malformed bitstream");
    if (id == EndBlock) {
      block_end = begin;
      return true;
    }
    if (id == DefineAbbrev) {
      r.defineAbbrev();
      continue;
    }
    if (id == EnterBlock) {
      if (!on_block(r.readBlockId()))
        return fail("block");
      continue;
    }
    fields.clear();
    unsigned code = r.readRecord(id, fields);
    if (r.has_failed)
      return fail("malformed bitstream");
    if (!on_record(code, std::span<const uint64_t>(fields), begin))
      return fail("record");
  }
}

static std::string toString(std::span<const uint64_t> chars) { return {chars.begin(), chars.end()}; }

// Whether `fields` has the letters of `s`.
static bool isText(std::span<const uint64_t> fields, std::string_view s) {
  return std::ranges::equal(fields, s, [](uint64_t x, char c) { return x == uint8_t(c); });
}

const char *Bitcode::read(std::span<const uint8_t> bytes, std::string_view producer) {
  static const uint8_t magic[] = {'B', 'C', 0xc0, 0xde};
  if (bytes.size() < 8 || bytes.size() % 4 || memcmp(bytes.data(), magic, 4))
    return "not bitcode";
  in = BitReader(bytes);
  BitReader r = in.nested();
  bool has_module = false;
  for (r.pos = 32; r.pos != r.size();) {
    if (r.read(2) != EnterBlock)
      return "malformed bitstream";
    unsigned id = r.readBlockId();
    BitReader block = r.nested();
    r.skip();
    Item item{id, true, block.pos, r.pos};
    if (r.has_failed)
      return "malformed bitstream";
    block.enter(nullptr);
    if (id == IdentificationBlock && !identification.end) {
      identification = item;
      if (!readBlock(block, [&](unsigned code, std::span<const uint64_t> f, uint64_t) {
            return code == 1 ? isText(f, producer) : code == 2 && f.size() == 1 && !f[0];
          }))
        return "another producer";
    } else if (id == ModuleBlock && identification.end && !has_module) {
      has_module = true;
      if (!readModule(block))
        return failure;
    } else if (id == StrtabBlock && !strtab.data()) {
      if (!readBlock(block, [&](unsigned code, std::span<const uint64_t>, uint64_t) { return code == 1; }))
        return failure;
      strtab = {reinterpret_cast<const char *>(block.blob.data()), block.blob.size()};
    } else if (id != SymtabBlock) {
      return "block of the file";
    }
  }
  if (!has_module || !strtab.data())
    return "several modules or none";
  auto is_name = [&](Slice s) { return s.begin <= strtab.size() && s.size <= strtab.size() - s.begin; };
  for (const Global &g : globals)
    if (!is_name(g.name) || g.comdat > comdats.size())
      return "malformed name";
  if (!std::ranges::all_of(comdats, is_name))
    return "malformed name";
  addSymbols();
  addFunctions();
  return failure;
}

bool Bitcode::readModule(BitReader &r) {
  tag_nodes.push(none);
  info.tbaa_tags.push({none, none, 0});
  module_width = r.width;
  OwnedVec<uint64_t> fields;
  uint32_t num_bodies = 0, next_location = 1, next_node = 0;
  for (;;) {
    uint64_t begin = r.pos;
    unsigned id = r.readAbbrevId();
    if (r.has_failed)
      return fail("malformed bitstream");
    if (id == EndBlock) {
      module_reader = std::move(r);
      if (num_bodies != bodies.size())
        return fail("function without a body");
      return num_bodies || layOutTypes();
    }
    if (id == DefineAbbrev) {
      r.defineAbbrev();
      items.push({~0u, false, begin, r.pos});
      continue;
    }
    if (id == EnterBlock) {
      id = r.readBlockId();
      BitReader block = r.nested();
      r.skip();
      items.push({id, true, block.pos, r.pos});
      if (r.has_failed || id >= block_abbrevs.size())
        return fail("malformed bitstream");
      if (id == FunctionBlock) {
        if (num_bodies == bodies.size())
          return fail("body without a function");
        if (!num_bodies) {
          if (!layOutTypes())
            return false;
          next_node = numModuleNodes();
        }
        // A string or a node takes six bits at least, and a location with its
        // instruction more than a word.
        uint64_t num_words = (r.pos - block.pos) / 32;
        Body &b = bodies[num_bodies++];
        b.pos = block.pos;
        b.first_location = next_location;
        b.first_node = next_node;
        location_owners.add(next_location);
        node_owners.add(next_node);
        if (next_node + num_words * 6 >= Func::first_inlined_loc)
          return fail("size");
        next_location += num_words;
        next_node += num_words * 6;
        continue;
      }
      block.enter(&block_abbrevs[id]);
      bool ok = true;
      switch (id) {
      case BlockInfoBlock:
        ok = readBlockInfo(block);
        break;
      case TypeBlock:
        ok = readTypes(block);
        break;
      case ParamAttrGroupBlock:
        ok = readAttributeGroups(block);
        break;
      case ParamAttrBlock:
        ok = readAttributeLists(block);
        break;
      case ConstantsBlock:
        ok = constants.empty() && readConstants(block);
        break;
      case MetadataKindBlock:
        ok = readMetadataKinds(block);
        break;
      case MetadataBlock:
        ok = !numModuleNodes() && readMetadata(block);
        break;
      case ValueSymtabBlock:
      case UseListBlock:
      case OperandBundleTagsBlock:
      case SyncScopeNamesBlock:
        break;
      default:
        ok = false;
      }
      if (!ok)
        return fail("block of the module");
      items.back().last = block_end;
      continue;
    }

    fields.clear();
    Abbrev abbrev = r.getAbbrev(id);
    bool is_patchable = !abbrev.empty() && abbrev.back() == AbbrevOp{AbbrevOp::Fixed, 32};
    unsigned code = r.readRecord(id, fields);
    if (r.has_failed)
      return fail("malformed bitstream");
    std::span<const uint64_t> f = fields;
    bool ok = true;
    switch (code) {
    case Version:
      ok = f.size() == 1 && f[0] == 2;
      break;
    case Triple:
      triple = toString(f);
      break;
    case ModuleCode::DataLayout:
      data_layout = toString(f);
      break;
    case GlobalVar:
    case ModuleCode::Function:
    case Alias:
    case IFunc:
      ok = readGlobal(code, f, begin, r.pos);
      break;
    case VSTOffset:
    case GUIDList: // The writer changes them in place.
      ok = is_patchable;
      break;
    case Asm:
    case AsmProperty:
    case SectionName:
    case GCName:
    case SourceFilename:
    case Hash:
      break;
    case Comdat:
      ok = f.size() == 3;
      if (ok)
        comdats.push({uint32_t(f[0]), uint32_t(f[1])});
      break;
    default:
      ok = false;
    }
    if (!ok)
      return fail("record of the module");
    items.push({code, false, begin, r.pos});
  }
}

bool Bitcode::readBlockInfo(BitReader &r) {
  uint32_t current = none;
  OwnedVec<uint64_t> fields;
  for (;;) {
    unsigned id = r.readAbbrevId();
    if (id == EndBlock || r.has_failed)
      return !r.has_failed;
    if (id == DefineAbbrev) {
      if (current == none)
        return false;
      r.readAbbrev(block_abbrevs[current]);
      continue;
    }
    fields.clear();
    if (id != Unabbreviated || r.readRecord(id, fields) != 1 || fields.empty() || fields[0] >= block_abbrevs.size())
      return false;
    current = fields[0];
  }
}

//===----------------------------------------------------------------------===//
// Types
//===----------------------------------------------------------------------===//

bool Bitcode::readTypes(BitReader &r) {
  return readBlock(r, [&](unsigned code, std::span<const uint64_t> f, uint64_t) {
    if (code == NumEntry || code == StructName)
      return true;
    types.push({uint8_t(code), 0, 0, type_fields.append(f)});
    return true;
  });
}

static bool readNumber(std::string_view &s, uint32_t &x) {
  size_t n = 0;
  for (x = 0; n != s.size() && s[n] >= '0' && s[n] <= '9' && x < 1u << 24; ++n)
    x = x * 10 + (s[n] - '0');
  s.remove_prefix(n);
  return n;
}

bool Bitcode::readDataLayout(std::string_view layout) {
  static constexpr AlignSpec default_specs[] = {{'i', 8, 0, 0},  {'i', 16, 1, 1},  {'i', 32, 2, 2}, {'i', 64, 2, 3},
                                                {'f', 16, 1, 1}, {'f', 32, 2, 2},  {'f', 64, 3, 3}, {'f', 128, 4, 4},
                                                {'v', 64, 3, 3}, {'v', 128, 4, 4}, {'a', 0, 0, 3}};
  align_specs.append(default_specs);
  pointer_specs.push({0, 64, 3});
  while (!layout.empty()) {
    std::string_view s = layout.substr(0, layout.find('-'));
    layout.remove_prefix(std::min(s.size() + 1, layout.size()));
    if (s.empty())
      return false;
    char kind = s[0];
    s.remove_prefix(1);
    if (kind == 'e' || kind == 'm' || kind == 'n' || kind == 'S' || kind == 'F')
      continue;
    uint32_t bits = 0, align, pref_align, size = 0;
    if (kind != 'p' && kind != 'i' && kind != 'f' && kind != 'v' && kind != 'a')
      return false;
    readNumber(s, bits);
    auto read_field = [&](uint32_t &x) { return s.starts_with(':') && (s.remove_prefix(1), readNumber(s, x)); };
    if ((kind == 'p' && (!read_field(size) || size % 8 || size > 64)) || !read_field(align) || (align && align < 8))
      return false;
    if (!read_field(pref_align))
      pref_align = align;
    if (align & (align - 1) || pref_align & (pref_align - 1))
      return false;
    uint8_t align_log = align ? std::countr_zero(align / 8) : 0,
            pref_log = pref_align ? std::countr_zero(pref_align / 8) : 0;
    if (kind == 'p') {
      // The index type has the width of the pointer.
      if (!s.empty() && s != ":" + std::to_string(size))
        return false;
      auto is_replaced = [&](PointerSpec p) { return p.space == bits; };
      pointer_specs.shrink(std::remove_if(pointer_specs.begin(), pointer_specs.end(), is_replaced) -
                           pointer_specs.begin());
      pointer_specs.push({bits, size, align_log});
      continue;
    }
    if (!s.empty())
      return false;
    auto is_replaced = [&](AlignSpec a) { return a.kind == kind && a.bits == bits; };
    align_specs.shrink(std::remove_if(align_specs.begin(), align_specs.end(), is_replaced) - align_specs.begin());
    align_specs.push({kind, bits, align_log, pref_log});
  }
  std::ranges::sort(align_specs,
                    [](AlignSpec a, AlignSpec b) { return std::pair(a.kind, a.bits) < std::pair(b.kind, b.bits); });
  return std::ranges::any_of(pointer_specs, [](PointerSpec p) { return !p.space && p.bits == 64; });
}

uint8_t Bitcode::alignOf(char kind, uint32_t bits, bool is_preferred) const {
  const AlignSpec *last = nullptr;
  for (const AlignSpec &a : align_specs)
    if (a.kind == kind) {
      last = &a;
      if (a.bits == bits || (kind == 'i' && a.bits > bits))
        break;
    }
  if (kind != 'i' && kind != 'a' && last->bits != bits)
    return std::countr_zero(std::bit_ceil((bits + 7) / 8));
  return is_preferred ? last->pref_align : last->align;
}

// Fills ModuleInfo::types.
bool Bitcode::layOutTypes() {
  bool is_x86 = triple.starts_with("x86_64") || (triple.size() > 3 && triple.substr(2, 2) == "86");
  // LLVM's reader completes a layout of an older version.
  if (is_x86 && (data_layout.find("-p270:32:32-p271:32:32-p272:64:64") == data_layout.npos ||
                 data_layout.find("-i128:128") == data_layout.npos || data_layout.find("f80:") == data_layout.npos))
    return fail("old data layout");
  if (!readDataLayout(data_layout))
    return fail("data layout");
  num_file_types = types.size();
  for (uint32_t id = 0; id != num_file_types; ++id)
    if (!layOutType(id))
      return false;
  info.has_relative_tables =
      !has_code_model && (triple.empty() || triple.starts_with("x86_64") || triple.starts_with("aarch64"));
  // Passes and constants need these.
  if (void_type == none)
    addType(Void, {});
  if (metadata_type == none)
    addType(Metadata, {});
  if (ptr_type == none)
    addType(OpaquePointer, {0});
  if (int8_type == none)
    addType(Integer, {8});
  if (int32_type == none)
    addType(Integer, {32});
  if (int64_type == none)
    addType(Integer, {64});
  return true;
}

uint32_t Bitcode::addType(unsigned code, std::initializer_list<uint64_t> fields) {
  types.push({uint8_t(code), 0, 0, type_fields.append(fields)});
  layOutType(types.size() - 1);
  return types.size() - 1;
}

bool Bitcode::layOutType(uint32_t id) {
  Type &t = types[id];
  std::span<const uint64_t> f = fieldsOf(t);
  TypeInfo new_type{TypeKind::Other, 0, 0};
  auto set_number = [&](char kind, uint32_t bits) {
    t.is_sized = true;
    t.bits = bits;
    t.align = alignOf(kind, bits, false);
    t.pref_align = alignOf(kind, bits, true);
  };
  // The elements come first, as a type names another through pointers only.
  auto is_known = [&](uint64_t n) { return n < id; };
  uint64_t padded = 0;
  switch (t.code) {
  case Void:
    void_type = id;
    new_type.kind = TypeKind::Void;
    break;
  case Half:
  case BFloat:
    set_number('f', 16);
    break;
  case Float:
  case Double:
    set_number('f', t.code == Float ? 32 : 64);
    new_type.kind = TypeKind::Float, new_type.bits = t.bits;
    break;
  case X86FP80:
    set_number('f', 80);
    break;
  case FP128:
  case PPCFP128:
    set_number('f', 128);
    break;
  case Integer:
  case Byte:
    if (f.size() != 1 || !f[0] || f[0] >= 1 << 23)
      return fail("malformed type");
    set_number('i', f[0]);
    if (t.code == Integer && f[0] <= 64)
      new_type.kind = TypeKind::Int, new_type.bits = t.bits;
    break;
  case OpaquePointer: {
    if (f.size() != 1)
      return fail("malformed type");
    const PointerSpec *spec = &pointer_specs[0];
    for (const PointerSpec &p : pointer_specs)
      if (p.space == f[0] || (p.space == 0 && spec->space != f[0]))
        spec = &p;
    t.is_sized = true;
    t.bits = spec->bits;
    t.align = t.pref_align = spec->align;
    if (!f[0]) {
      new_type.kind = TypeKind::Ptr, new_type.bits = t.bits;
      ptr_type = id;
    }
    break;
  }
  case ArrayType: {
    if (f.size() != 2 || !is_known(f[1]))
      return fail("malformed type");
    const Type &e = types[f[1]];
    t.is_sized = e.is_sized;
    t.bits = f[0] * allocSize(f[1]) * 8;
    t.align = e.align, t.pref_align = e.pref_align;
    break;
  }
  case Vector: {
    if (f.size() < 2 || !is_known(f[1]))
      return fail("malformed type");
    if (f.size() > 2)
      return fail("scalable vector");
    t.is_sized = true;
    t.bits = f[0] * types[f[1]].bits;
    t.align = alignOf('v', t.bits, false);
    t.pref_align = alignOf('v', t.bits, true);
    new_type.element = TypeId(f[1]);
    break;
  }
  case StructAnon:
  case StructNamed: {
    if (f.empty() || !std::all_of(f.begin() + 1, f.end(), is_known))
      return fail("malformed type");
    t.is_sized = std::all_of(f.begin() + 1, f.end(), [&](uint64_t e) { return types[e].is_sized; });
    if (!t.is_sized)
      break;
    new_type.first_field = info.fields.size();
    uint64_t offset = 0;
    for (uint64_t e : f.subspan(1)) {
      uint8_t align = f[0] ? 0 : types[e].align;
      t.align = std::max(t.align, align);
      offset = (offset + (uint64_t(1) << align) - 1) >> align << align;
      info.fields.push({TypeId(e), uint32_t(offset)});
      offset += allocSize(e);
    }
    offset = (offset + (uint64_t(1) << t.align) - 1) >> t.align << t.align;
    t.bits = offset * 8;
    t.pref_align = std::max(t.align, alignOf('a', 0, true));
    if (offset > UINT32_MAX)
      return fail("size of a type");
    new_type.num_fields = f.size() - 1;
    break;
  }
  case X86AMX:
    t.is_sized = true;
    t.bits = 8192;
    t.align = t.pref_align = 6;
    break;
  case Metadata:
    metadata_type = id;
    break;
  case Label:
  case Opaque:
  case Token:
    break;
  case FunctionType:
    if (f.size() < 2 || !std::all_of(f.begin() + 1, f.end(), is_known))
      return fail("malformed type");
    break;
  default:
    return fail("type");
  }
  padded = ((t.bits + 7) / 8 + (uint64_t(1) << t.align) - 1) >> t.align << t.align;
  new_type.size = padded;
  if (t.code == Vector && t.is_sized) {
    const TypeInfo &e = info.types[new_type.element];
    if (e.bits && e.bits == 8 * e.size && padded == e.size * f[0])
      new_type.kind = TypeKind::Vector, new_type.bits = 8 * padded;
  } else if (new_type.num_fields) {
    auto fields = info.fields.slice(new_type.first_field, new_type.num_fields);
    if (!padded)
      new_type.num_fields = 0;
    else if (std::ranges::all_of(fields, [&](Field e) { return info.types[e.type].size != 0; }))
      new_type.kind = TypeKind::Struct;
  }
  if (t.code == Integer) {
    if (t.bits == 1)
      int1_type = id;
    else if (t.bits == 8)
      int8_type = id;
    else if (t.bits == 32)
      int32_type = id;
    else if (t.bits == 64)
      int64_type = id;
  }
  info.types.push(new_type);
  return true;
}

uint64_t Bitcode::enterElements(uint32_t &type) const {
  const Type &from = types[type];
  if (from.code != ArrayType && from.code != Vector)
    return ~0ull;
  type = fieldsOf(from)[1];
  return from.code == Vector ? (types[type].bits + 7) / 8 : allocSize(type);
}

bool Bitcode::enterPart(uint32_t &type, uint64_t x, int64_t &offset) const {
  if (types[type].code != StructAnon && types[type].code != StructNamed) {
    const uint64_t size = enterElements(type);
    offset = x * size;
    return size != ~0ull;
  }
  const TypeInfo &t = info.types[TypeId(type)];
  std::span<const uint64_t> f = fieldsOf(types[type]);
  if (x >= f.size() - 1)
    return false;
  offset = t.num_fields ? info.fields[t.first_field + x].offset : 0;
  type = f[x + 1];
  return true;
}

uint32_t Bitcode::findVector(uint32_t element, uint64_t count) const {
  for (uint32_t id = element + 1; id != types.size(); ++id)
    if (types[id].code == Vector && types[id].fields.size == 2 && fieldsOf(types[id])[0] == count &&
        fieldsOf(types[id])[1] == element)
      return id;
  return none;
}

//===----------------------------------------------------------------------===//
// Attributes
//===----------------------------------------------------------------------===//

bool Bitcode::readAttributeGroups(BitReader &r) {
  bool ok = readBlock(r, [&](unsigned code, std::span<const uint64_t> f, uint64_t) {
    if (code != 3 || f.size() < 2 || f[0] >= 1u << 24)
      return false;
    uint32_t first = attributes.size(), begin = attribute_fields.append(f).begin;
    char *chars = attribute_chars.emplace_back(new char[f.size()]).get();
    for (size_t i = 0; i != f.size(); ++i)
      chars[i] = f[i];
    for (size_t i = 2; i != f.size();) {
      size_t start = i;
      Attribute a{uint32_t(f[i]), 0, 0, {}, {}, {}};
      auto read_text = [&](std::string_view &s) {
        size_t from = i;
        while (i != f.size() && f[i])
          ++i;
        s = {chars + from, i - from};
        return i != f.size() && ++i;
      };
      if (++i == f.size())
        return false;
      if (a.form == 3 || a.form == 4) {
        if (!read_text(a.key) || (a.form == 4 && !read_text(a.text)))
          return false;
      } else {
        a.kind = f[i++];
        size_t rest = f.size() - i, size = 0;
        if (a.form == 1 || a.form == 6)
          size = 1;
        else if (a.form == 7)
          size = rest && f[i] <= 64 ? 3 : ~size_t(0); // Width, begin, end.
        else if (a.form == 8)
          size = rest > 1 && f[i + 1] <= 64 && f[i] < rest ? 2 + 2 * f[i] : ~size_t(0);
        else if (a.form && a.form != 5)
          return false;
        if (size > rest)
          return false;
        if (size)
          a.value = f[i];
        if (a.form == 6 && a.value >= types.size())
          return false;
        i += size;
      }
      a.fields = {uint32_t(begin + start), uint32_t(i - start)};
      attributes.push(a);
    }
    while (group_ids.size() <= f[0])
      group_ids.push(none);
    group_ids[f[0]] = groups.size();
    groups.push({uint32_t(f[0]), uint32_t(f[1]), {first, uint32_t(attributes.size() - first)}});
    return true;
  });
  num_file_groups = group_ids.size();
  return ok;
}

bool Bitcode::readAttributeLists(BitReader &r) {
  bool ok = readBlock(r, [&](unsigned code, std::span<const uint64_t> f, uint64_t) {
    attribute_lists.push({list_groups.size(), uint32_t(f.size())});
    for (uint64_t g : f) {
      if (g >= group_ids.size() || group_ids[g] == none)
        return false;
      list_groups.push(group_ids[g]);
    }
    return code == 2;
  });
  num_file_lists = attribute_lists.size();
  return ok;
}

std::span<const uint32_t> Bitcode::groupsOf(uint32_t list) const {
  if (!list || list > attribute_lists.size())
    return {};
  return list_groups.slice(attribute_lists[list - 1]);
}

std::span<const Bitcode::Attribute> Bitcode::attributesOf(uint32_t list, uint32_t index) const {
  for (uint32_t g : groupsOf(list))
    if (groups[g].index == index)
      return attributes.slice(groups[g].attributes);
  return {};
}

const Bitcode::Attribute *Bitcode::findAttribute(uint32_t list, uint32_t index, unsigned kind) const {
  for (const Attribute &a : attributesOf(list, index))
    if (a.kind == kind)
      return &a;
  return nullptr;
}

const Bitcode::Attribute *Bitcode::findAttribute(uint32_t list, uint32_t index, std::string_view key) const {
  for (const Attribute &a : attributesOf(list, index))
    if (!a.kind && a.key == key)
      return &a;
  return nullptr;
}

// The attributes that must be equal for inlining.
std::string Bitcode::featuresOf(uint32_t list) const {
  std::string s;
  for (const Attribute &a : attributesOf(list, function_index)) {
    if (!a.kind) {
      if (a.key == "target-cpu" || a.key == "target-features" || a.key.starts_with("denormal") ||
          a.key.starts_with("no-builtin") || a.key == "use-sample-profile" ||
          a.key.starts_with("sign-return-address") || a.key == "branch-protection-pauth-lr")
        s.append(a.key).append("=").append(a.text).append(";");
    } else if (a.kind == AttrStrictFP || a.kind == AttrSafeStack || a.kind == AttrShadowCallStack ||
               a.kind == AttrNoProfile || a.kind == AttrDenormalFPEnv || contains(sanitizer_attributes, a.kind)) {
      s += std::to_string(a.kind) + "=" + std::to_string(a.value) + ";";
    }
  }
  return s;
}

//===----------------------------------------------------------------------===//
// Constants
//===----------------------------------------------------------------------===//

bool Bitcode::isData(unsigned code) { return code == String || code == CString || code == Data; }

bool Bitcode::readConstants(BitReader &r) {
  uint32_t type = none;
  bool ok = readBlock(r, [&](unsigned code, std::span<const uint64_t> f, uint64_t) {
    if (code == SetType) {
      type = f.empty() ? none : f[0];
      return type < types.size() && types[type].code != Metadata;
    }
    Constant c{type, code, {}};
    if (type == none)
      return false;
    if (isData(code)) {
      unsigned element_size = 1;
      if (code == Data) {
        const Type &t = types[type];
        if ((t.code != ArrayType && t.code != Vector) || t.fields.size < 2 || fieldsOf(t)[1] >= types.size())
          return false;
        const Type &e = types[fieldsOf(t)[1]];
        if ((e.code == Integer || e.code == Byte) && !e.fields.size)
          return false;
        element_size = e.code == Half || e.code == BFloat    ? 2
                       : e.code == Float                     ? 4
                       : e.code == Double                    ? 8
                       : e.code == Integer || e.code == Byte ? fieldsOf(e)[0] / 8
                                                             : 0;
        if (element_size != 1 && element_size != 2 && element_size != 4 && element_size != 8)
          return false;
      }
      c.fields = {module_data.size(), uint32_t((f.size() + (code == CString)) * element_size)};
      uint8_t *to = &module_data[module_data.extend(c.fields.size + 8)];
      for (size_t i = 0; i != f.size(); ++i)
        memcpy(to + i * element_size, &f[i], element_size);
      if (code == CString)
        to[f.size()] = 0;
      module_data.shrink(c.fields.begin + c.fields.size);
    } else {
      c.fields = constant_fields.append(f);
      if (!forEachValue(code, f, [](uint64_t) {}))
        return false;
    }
    constants.push(c);
    return true;
  });
  return ok;
}

bool Bitcode::isInteger(uint32_t value, int64_t &x) const {
  if (value < globals.size() || value - globals.size() >= constants.size())
    return false;
  const Constant &c = constant(value);
  if (types[c.type].code != Integer || (c.code != Null && c.code != ConstInteger))
    return false;
  x = c.code == Null ? 0 : decodeSigned(constant_fields[c.fields.begin]);
  return true;
}

bool Bitcode::isIntegerNode(uint64_t field, int64_t &x) const {
  OwnedVec<uint64_t> f;
  return field && readNode(field - 1, f) == MDValue && f.size() == 2 && isInteger(f[1], x);
}

// The initializer of a variable can be read: only its other uses matter.
void Bitcode::markCaptured(uint32_t symbol) {
  const Constant &c = constant(symbol);
  if (c.code == as_metadata || isData(c.code))
    return;
  forEachValue(c.code, constantFieldsOf(symbol), [&](uint64_t v) {
    if (v < globals.size())
      std::atomic_ref(globals[v].is_captured).store(true, std::memory_order_relaxed);
  });
}

uint32_t Bitcode::constantId(uint32_t type, uint32_t code, std::span<const uint64_t> fields) {
  uint32_t new_id = numValues() + added_constants.size();
  uint32_t id = constant_ids.findOrAdd(hashFields(type * 31 + code, fields), new_id, [&](uint32_t other) {
    const Constant &c = constant(other);
    return c.type == type && c.code == code && std::ranges::equal(constantFieldsOf(other), fields);
  });
  if (id == new_id) {
    added_constants.push({type, code, added_fields.append(fields)});
    markCaptured(id);
  }
  return id;
}

//===----------------------------------------------------------------------===//
// Global values
//===----------------------------------------------------------------------===//

bool Bitcode::readGlobal(unsigned code, std::span<const uint64_t> f, uint64_t begin, uint64_t end) {
  if (f.size() < (code == GlobalVar ? 8 : code == ModuleCode::Function ? 19 : 6) || !constants.empty())
    return false;
  // A name of a partition would be the only other use of the string table.
  if (uint32_t n = partitionField(code); f.size() > n + 1 && f[n + 1])
    return false;
  Global g{};
  g.code = code;
  g.name = {uint32_t(f[0]), uint32_t(f[1])};
  g.type = f[2];
  g.begin = begin, g.end = end;
  if (g.type >= types.size())
    return false;
  g.linkage = f[5];
  // The others are of old versions.
  static constexpr uint8_t linkages[] = {0, 2, 3, 7, 8, 9, 12, 16, 17, 18, 19};
  if (!contains(linkages, g.linkage))
    return false;
  if (code == GlobalVar) {
    if (!(f[3] & 2))
      return false;
    g.is_constant = f[3] & 1;
    g.address_space = f[3] >> 2;
    g.initializer = f[4];
    g.is_declaration = !f[4];
    g.align = f[6];
    if (f.size() > 14) {
      g.is_externally_initialized = f[11];
      g.comdat = f[13];
      g.attributes = f[14];
    }
  } else if (code == ModuleCode::Function) {
    if (types[g.type].code != FunctionType || f[12] || f[15])
      return false; // No prologue data or prefix data.
    g.calling_conv = f[3];
    g.is_declaration = f[4];
    g.attributes = f[6];
    g.align = f[7];
    g.has_gc = f[10];
    g.comdat = f[14];
    g.personality = f[16];
    g.address_space = f[18];
    if (!g.is_declaration)
      bodies.emplace_back().global = globals.size();
  } else {
    g.address_space = f[3];
    g.initializer = f[4] + 1;
  }
  // As LLVM infers it for local symbols and those with another visibility than the default.
  const uint32_t preemption = code == GlobalVar ? 15 : 17;
  g.is_thread_local = code == GlobalVar && f.size() > 9 && f[9];
  g.is_dso_local = g.isLocal() || (code <= ModuleCode::Function && f.size() > preemption && f[preemption]) ||
                   (code <= ModuleCode::Function && f.size() > 9 && f[code == GlobalVar ? 8 : 9] && g.linkage != 7);
  globals.push(g);
  return !g.address_space;
}

// Fills ModuleInfo::symbols.
void Bitcode::addSymbols() {
  for (uint32_t i = globals.size(); i != numValues(); ++i)
    markCaptured(i);
  for (const Global &g : globals)
    for (uint32_t v : {g.initializer, g.personality})
      if (v && v <= globals.size())
        globals[v - 1].is_captured = true;
  for (Global &g : globals) {
    SymbolInfo s{};
    s.is_object = g.code == GlobalVar || g.code == ModuleCode::Function;
    s.is_non_null = g.code != Alias && g.linkage != 7;
    s.is_near = s.is_object && s.is_non_null && g.is_dso_local && !g.is_thread_local && !(g.isLocal() && g.comdat);
    if (g.code == GlobalVar) {
      const Type &t = types[g.type];
      s.is_constant = g.is_constant;
      if (g.align) {
        s.align = g.align - 1;
      } else if (t.is_sized) {
        bool is_strong = !g.is_declaration && g.linkage != 12 && !g.isInterposable() && !g.isODR();
        s.align = is_strong ? t.pref_align : t.align;
        if (is_strong && t.bits > 128)
          s.align = std::max<uint8_t>(s.align, 4);
      }
      if (t.is_sized && g.linkage != 7)
        s.size = (t.bits + 7) / 8;
      if (g.is_constant && !g.is_declaration && !g.isInterposable() && !g.is_externally_initialized &&
          g.initializer > globals.size() && g.initializer <= numValues()) {
        static constexpr uint8_t zeros[64] = {};
        if (const Constant &c = constant(g.initializer - 1); isData(c.code))
          s.data = &module_data[c.fields.begin];
        else if (c.code == Null && s.size <= sizeof(zeros))
          s.data = zeros;
      }
    }
    info.symbols.push(s);
  }
  for (uint32_t i = 0; i != constants.size(); ++i)
    info.symbols.push({});
}

// Fills ModuleInfo::functions.
void Bitcode::addFunctions() {
  OwnedVec<uint32_t> comdat_users;
  for (const Global &g : globals) {
    while (comdat_users.size() <= g.comdat)
      comdat_users.push(0);
    ++comdat_users[g.comdat];
  }
  std::vector<std::string> features;
  OwnedVec<uint32_t> features_of_list;
  features_of_list.assign(attribute_lists.size() + 1, none);
  for (const Body &b : bodies) {
    const Global &g = globals[b.global];
    if (g.attributes > attribute_lists.size()) {
      fail("malformed attributes");
      return;
    }
    auto has = [&](unsigned kind) { return findAttribute(g.attributes, function_index, kind) != nullptr; };
    uint32_t &id = features_of_list[g.attributes];
    if (id == none) {
      std::string s = featuresOf(g.attributes);
      id = std::ranges::find(features, s) - features.begin();
      if (id == features.size())
        features.push_back(std::move(s));
    }
    FunctionInfo i{};
    i.signature = signatureId(g.type, g.calling_conv);
    i.features = id;
    i.personality = g.personality;
    i.no_inline = g.isInterposable() || has(AttrNoInline) || has(AttrOptimizeNone) || has(AttrNaked) ||
                  has(AttrPresplitCoroutine) || has(AttrNoIPA) || g.has_gc;
    i.is_exact = !g.isInterposable() && !g.isODR() && g.linkage != 12 && !has(AttrOptimizeNone) && !has(AttrNaked) &&
                 !has(AttrPresplitCoroutine) && !has(AttrNoIPA);
    i.always_inline = has(AttrAlwaysInline);
    i.inline_hint = has(AttrInlineHint);
    i.is_cold = has(AttrCold);
    i.is_local = g.isLocal() || (g.linkage == 19 && has(AttrLikelyModuleLocal));
    i.is_discardable = (g.isLocal() || g.linkage == 12 || g.linkage == 18 || g.linkage == 19) &&
                       (!g.comdat || comdat_users[g.comdat] == 1);
    auto is_true = [&](std::string_view name) {
      const Attribute *a = findAttribute(g.attributes, function_index, name);
      return a && a->text == "true";
    };
    i.no_jump_tables = is_true("no-jump-tables");
    const Attribute *target = findAttribute(g.attributes, function_index, "target-features");
    i.optimizes_size = has(AttrMinSize) || has(AttrOptimizeForSize);
    i.no_vectorize = i.optimizes_size || has(AttrNoImplicitFloat) || has(AttrOptimizeNone) ||
                     !hasVectorRegisters(triple, target ? target->text : std::string_view());
    i.no_tail_recursion = fieldsOf(types[g.type])[0] || is_true("disable-tail-calls");
    info.symbols.update(b.global, [&](SymbolInfo &s) { s.function = info.functions.push(i); });
  }
}

const char *Bitcode::import(std::span<Func> cores, ThreadPool &pool) {
  std::vector<BitcodeImporter> importers;
  for (unsigned i = 0; i != pool.size(); ++i)
    importers.emplace_back(*this);
  std::atomic<const char *> reason = nullptr;
  pool.parallelFor(cores.size(), [&](unsigned thread, uint32_t i) {
    cores[i].setArena(pool.arena(thread));
    if (!reason)
      if (const char *why = importers[thread].import(i, cores[i]))
        reason = why;
    pool.arena(thread).temp.reset();
  });
  for (const BitcodeImporter &i : importers)
    num_insts += i.num_insts;

  for (uint32_t i = 0; i != added_constants.size(); ++i)
    info.symbols.push({});
  // Now it is known how the functions use the globals.
  for (uint32_t i = 0; i != globals.size(); ++i)
    if (globals[i].code == GlobalVar && globals[i].isLocal() && !globals[i].is_captured)
      info.symbols.update(i, [](SymbolInfo &s) { s.is_uncaptured = true; });
  for (uint32_t i = 0; i != bodies.size(); ++i)
    if (globals[bodies[i].global].is_captured)
      info.functions[i].is_discardable = false;
  return reason;
}

uint32_t Bitcode::signatureId(uint32_t function_type, uint32_t calling_conv) {
  uint32_t id = signature_ids.findOrAdd(function_type * 1024ull + calling_conv, signatures.size(), [&](uint32_t other) {
    return signatures[other].type == function_type && signatures[other].calling_conv == calling_conv;
  });
  if (id == signatures.size())
    signatures.push({function_type, calling_conv});
  return id;
}

uint32_t Bitcode::callId(const Call &c) {
  uint32_t new_id = calls.size();
  if (!c.atomic_code)
    if (uint32_t id = call_ids.findOrAdd(c.hash(), new_id, [&](uint32_t other) { return calls[other].isEqual(c); });
        id != new_id)
      return id;
  calls.push(c);
  if (c.atomic_code) {
    // Passes see a call of an unknown function.
    CallInfo i;
    i.may_not_return = c.is_volatile;
    i.may_unwind = false;
    i.is_intrinsic = true;
    info.calls.push(i);
  } else {
    CallInfo i = getCallInfo(c);
    i.signature = signatureId(c.function_type, c.calling_conv);
    if (c.callee < globals.size())
      i.callee = c.callee;
    if (i.kind == Intrinsic::Memcpy && nameOf(c.callee) == "llvm.memcpy.p0.p0.i64")
      info.memcpy_symbol = c.callee;
    info.has_expect |= i.kind == Intrinsic::Expect || i.kind == Intrinsic::ExpectWithProbability;
    info.calls.push(i);
  }
  return new_id;
}

CallInfo Bitcode::getCallInfo(const Call &c) const {
  const Global *callee =
      c.callee < globals.size() && globals[c.callee].code == ModuleCode::Function ? &globals[c.callee] : nullptr;
  // LLVM looks at the attributes of the result and the arguments only if the
  // function has the type of the call.
  const Global *called = callee && callee->type == c.function_type ? callee : nullptr;
  uint32_t callee_list = callee ? callee->attributes : 0, called_list = called ? called->attributes : 0;
  auto has = [&](uint32_t index, unsigned kind) {
    return findAttribute(c.attributes, index, kind) ||
           findAttribute(index == function_index ? callee_list : called_list, index, kind);
  };
  auto has_fn = [&](unsigned kind) { return has(function_index, kind); };
  // Two bits for each kind of memory: reads and writes.
  auto effects_of = [&](uint32_t list) -> uint32_t {
    const Attribute *a = findAttribute(list, function_index, AttrMemory);
    return a ? a->value & 0xfff : 0xfff;
  };
  constexpr uint32_t reads = 0x555, writes = 0xaaa, arg_mem = 3, inaccessible_mem = 3 << 2, errno_mem = 3 << 4;
  uint32_t effects = effects_of(c.attributes) & effects_of(callee_list), reachable = effects & ~inaccessible_mem;
  std::string_view name = callee ? nameOf(c.callee) : std::string_view();
  bool is_intrinsic = called && name.starts_with("llvm.");
  auto is_named = [&](std::string_view s) {
    return is_intrinsic && name.starts_with(s) && (name.size() == s.size() || name[s.size()] == '.');
  };
  bool is_scope_decl = is_named("llvm.experimental.noalias.scope.decl");

  CallInfo i;
  bool will_return = has_fn(AttrWillReturn), does_not_throw = has_fn(AttrNoUnwind);
  i.reads = reachable & reads;
  i.writes = reachable & writes;
  i.writes_hidden = effects & inaccessible_mem & writes;
  i.arg_mem_only = !(reachable & ~arg_mem);
  i.writes_only_errno = i.writes && !(reachable & ~errno_mem & writes) && !c.is_freestanding;
  i.may_not_return = !will_return;
  i.may_unwind = !does_not_throw;
  i.may_free = effects & writes && !has_fn(AttrNoFree);
  i.is_intrinsic = is_intrinsic && !c.is_invoke;
  auto callee_has = [&](unsigned kind) { return findAttribute(callee_list, function_index, kind) != nullptr; };
  i.no_inline = has_fn(AttrNoInline) || (callee_has(AttrOptimizeNone) && !callee_has(AttrAlwaysInline));
  i.always_inline = has_fn(AttrAlwaysInline);
  i.no_tail = c.is_notail;
  bool cannot_duplicate = has_fn(AttrNoDuplicate);
  i.is_pinned = c.is_musttail || has_fn(AttrReturnsTwice) || cannot_duplicate || is_scope_decl ||
                is_named("llvm.va_start") || is_named("llvm.localescape");
  i.returns_no_alias = has(0, AttrNoAlias);
  i.no_duplicate = cannot_duplicate || has_fn(AttrConvergent) || is_scope_decl;

  std::span<const uint64_t> type = fieldsOf(types[c.function_type]);
  bool implies_ub = false;
  // Variable arguments have attributes, too.
  uint32_t num_indices = type.size() - 1;
  for (uint32_t list : {c.attributes, callee_list})
    for (uint32_t g : groupsOf(list))
      if (uint32_t n = groups[g].index; n != function_index) {
        num_indices = std::max(num_indices, n + 1);
        implies_ub |= has(n, AttrNoUndef) || has(n, AttrDereferenceable) || has(n, AttrDereferenceableOrNull);
      }
  // An index can be any number, and the masks have 32 bits.
  for (uint32_t j = 1; j < std::min(num_indices, 33u); ++j) {
    const Attribute *a = findAttribute(c.attributes, j, AttrCaptures), *b = findAttribute(callee_list, j, AttrCaptures);
    // Its low and its next four bits say how the result and all else capture.
    uint32_t captures = (a ? a->value : 0xff) & (b ? b->value : 0xff);
    if ((!captures || has(j, AttrByVal)) && (j + 1 >= type.size() || types[type[j + 1]].code == OpaquePointer))
      i.no_capture |= 1u << (j - 1);
    if (has(j, AttrByVal) || has(j, AttrReadOnly) || has(j, AttrReadNone))
      i.no_write |= 1u << (j - 1);
  }
  i.speculatable = has_fn(AttrSpeculatable) && !effects && !implies_ub;

  static constexpr std::pair<std::string_view, Intrinsic> intrinsics[] = {
      {"llvm.lifetime.start", Intrinsic::LifetimeStart},
      {"llvm.lifetime.end", Intrinsic::LifetimeEnd},
      {"llvm.fmuladd", Intrinsic::FMulAdd},
      {"llvm.fabs", Intrinsic::FAbs},
      {"llvm.expect", Intrinsic::Expect},
      {"llvm.expect.with.probability", Intrinsic::ExpectWithProbability},
      {"llvm.is.constant", Intrinsic::IsConstant},
      {"llvm.sadd.with.overflow", Intrinsic::SAddOverflow},
      {"llvm.uadd.with.overflow", Intrinsic::UAddOverflow},
      {"llvm.ssub.with.overflow", Intrinsic::SSubOverflow},
      {"llvm.usub.with.overflow", Intrinsic::USubOverflow},
      {"llvm.smul.with.overflow", Intrinsic::SMulOverflow},
      {"llvm.umul.with.overflow", Intrinsic::UMulOverflow},
      {"llvm.abs", Intrinsic::Abs},
      {"llvm.ctlz", Intrinsic::Ctlz},
      {"llvm.cttz", Intrinsic::Cttz},
      {"llvm.ctpop", Intrinsic::Ctpop},
      {"llvm.bswap", Intrinsic::Bswap},
      {"llvm.fshl", Intrinsic::Fshl},
      {"llvm.fshr", Intrinsic::Fshr},
      {"llvm.smin", Intrinsic::SMin},
      {"llvm.smax", Intrinsic::SMax},
      {"llvm.umin", Intrinsic::UMin},
      {"llvm.umax", Intrinsic::UMax}};
  static constexpr std::pair<std::string_view, Intrinsic> mem_intrinsics[] = {
      {"llvm.memcpy", Intrinsic::Memcpy}, {"llvm.memmove", Intrinsic::Memmove}, {"llvm.memset", Intrinsic::Memset}};
  // A longer name that starts with another one comes behind it.
  for (auto [prefix, kind] : intrinsics)
    if (is_named(prefix))
      i.kind = kind;
  for (auto [prefix, kind] : mem_intrinsics)
    if (is_named(prefix)) {
      // Those with a constant size or with atomic elements have names of their own.
      if (name.substr(prefix.size()).starts_with(".p"))
        i.kind = kind;
      auto align_of = [&](uint32_t j) -> uint8_t {
        const Attribute *a = findAttribute(c.attributes, j, AttrAlignment);
        return a ? std::countr_zero(a->value) : 0;
      };
      i.dst_align = align_of(1);
      if (kind != Intrinsic::Memset)
        i.src_align = align_of(2);
    }
  if (called && called->is_declaration && !c.is_invoke && !c.is_freestanding && !has_fn(AttrStrictFP) &&
      (!has_fn(AttrNoBuiltin) || has_fn(AttrBuiltin))) {
    auto is_type = [&](std::initializer_list<uint32_t> expected) { return std::ranges::equal(type, expected); };
    if (name == "strlen" && is_type({0, int64_type, ptr_type}))
      i.kind = Intrinsic::Strlen;
    else if (name == "strnlen" && is_type({0, int64_type, ptr_type, int64_type}))
      i.kind = Intrinsic::Strnlen;
    else if (name == "strcpy" && is_type({0, ptr_type, ptr_type, ptr_type}))
      i.kind = Intrinsic::Strcpy;
    else if (name == "strcmp" && is_type({0, int32_type, ptr_type, ptr_type}))
      i.kind = Intrinsic::Strcmp;
    else if (name == "strncmp" && is_type({0, int32_type, ptr_type, ptr_type, int64_type}))
      i.kind = Intrinsic::Strncmp;
    else if ((name == "memcmp" || name == "bcmp") && is_type({0, int32_type, ptr_type, ptr_type, int64_type}))
      i.kind = Intrinsic::Memcmp;
    else if (name == "pow" && type.size() == 4 && !type[0] && types[type[1]].code == Double && type[2] == type[1] &&
             type[3] == type[1])
      i.kind = Intrinsic::Pow;
    // Passes replace the arguments by constants of any alignment.
    if (isStringFunction(i.kind) && (has(1, AttrAlignment) || has(2, AttrAlignment)))
      i.kind = Intrinsic::None;
    // strcpy returns its first argument; none of the others keeps one.
    if (isStringFunction(i.kind))
      i.no_capture |= i.kind == Intrinsic::Strcpy ? 2 : 3;
  }
  return i;
}

//===----------------------------------------------------------------------===//
// Metadata
//===----------------------------------------------------------------------===//

bool Bitcode::readMetadataKinds(BitReader &r) {
  return readBlock(r, [&](unsigned, std::span<const uint64_t> f, uint64_t) {
    if (f.empty())
      return false;
    static constexpr std::pair<uint64_t, std::string_view> known[] = {{KindDbg, "dbg"},
                                                                      {KindTBAA, "tbaa"},
                                                                      {KindProf, "prof"},
                                                                      {KindAliasScope, "alias.scope"},
                                                                      {KindNoAlias, "noalias"},
                                                                      {KindLoop, "llvm.loop"},
                                                                      {KindAbsoluteSymbol, "absolute_symbol"}};
    for (auto [id, name] : known)
      if (f[0] == id && !isText(f.subspan(1), name))
        return false;
    return true;
  });
}

constexpr std::string_view loop_width = "llvm.loop.vectorize.width", loop_progress = "llvm.loop.mustprogress",
                           branch_weights = "branch_weights";

bool Bitcode::readMetadata(BitReader &r) {
  uint64_t index_begin = 0;
  bool is_errno = false;
  node_width = r.width;
  bool ok = readBlock(r, [&](unsigned code, std::span<const uint64_t> f, uint64_t begin) {
    switch (code) {
    case MDStrings: {
      if (f.size() != 2 || f[0] > UINT32_MAX || f[1] > r.blob.size() || numModuleNodes())
        return false;
      num_strings = f[0];
      std::string_view text(reinterpret_cast<const char *>(r.blob.data()), r.blob.size());
      // memmem looks at fewer bytes than find().
      auto contains = [&](std::string_view s) { return memmem(text.data(), text.size(), s.data(), s.size()); };
      if (contains("llvm.loop.") || contains(branch_weights)) {
        BitReader lengths(r.blob.first(f[1]));
        for (uint64_t i = 0, at = f[1]; i != num_strings && at <= text.size(); ++i) {
          uint64_t size = lengths.readVBR(6);
          if (lengths.has_failed)
            return false;
          if (text.substr(at, size) == loop_width)
            width_string = i;
          else if (text.substr(at, size) == loop_progress)
            progress_string = i;
          else if (text.substr(at, size) == branch_weights)
            weights_string = i;
          at += size;
        }
      }
      // The module flag of clang for each code model but the default one.
      has_code_model = contains("Code Model");
      // LLVM's isInterposable() depends on this flag.
      return !contains("SemanticInterposition");
    }
    case MDIndexOffset:
      if (f.size() != 2 || index_begin)
        return false;
      index_begin = r.pos;
      r.pos += f[0] | f[1] << 32;
      return r.pos <= r.size();
    case MDIndex: {
      uint64_t pos = index_begin;
      if (!index_begin || node_bits.size())
        return false;
      node_bits.extend(f.size());
      for (size_t i = 0; i != f.size(); ++i)
        node_bits[i] = pos += f[i];
      return pos < r.size();
    }
    case MDName:
      is_errno = isText(f, "llvm.errno.tbaa");
      return true;
    case MDNamedNode:
      if (is_errno && f.size() == 1)
        errno_node = f[0];
      return true;
    case MDGlobalDeclAttachment:
      for (size_t i = 1; i + 1 < f.size(); i += 2)
        if (f[i] == KindAbsoluteSymbol)
          return false;
      return true;
    default:
      if (index_begin)
        return false;
      node_bits.push(begin);
      return true;
    }
  });
  for (const AbbrevList *list : {r.shared, &std::as_const(r.own)})
    for (uint32_t i = 0; i != list->size(); ++i)
      node_abbrevs.push((*list)[i]);
  if (ok && errno_node < numModuleNodes())
    info.errno_tag = tagId(errno_node);
  return ok;
}

uint32_t Bitcode::ownerOf(uint32_t n) const { return n < numModuleNodes() ? none : node_owners.find(n); }

bool Bitcode::isString(uint32_t n) const {
  uint32_t owner = ownerOf(n);
  return owner == none ? n < num_strings : n - bodies[owner].first_node < bodies[owner].strings.size();
}

uint32_t Bitcode::readNode(uint32_t n, OwnedVec<uint64_t> &fields) const {
  fields.clear();
  if (isString(n))
    return 0;
  if (uint32_t owner = ownerOf(n); owner != none) {
    const Body &b = bodies[owner];
    n -= b.first_node + b.strings.size();
    if (n >= b.nodes.size())
      return 0;
    fields.append(b.node_fields.slice(b.nodes[n].fields));
    return b.nodes[n].code;
  }
  BitReader r({in.bytes(), in.size() / 8});
  r.pos = node_bits[n - num_strings];
  r.width = node_width;
  r.shared = &node_abbrevs;
  uint32_t code = r.readRecord(r.readAbbrevId(), fields);
  bool ok = !r.has_failed;
  bool is_known = forEachNode(code, std::span<const uint64_t>(fields),
                              [&](uint64_t x, unsigned plus_one) { ok &= x < uint64_t(numModuleNodes()) + plus_one; });
  if (ok && is_known)
    return code;
  fields.clear();
  return 0;
}

// Index of a type node in the old format; none for anything else.
uint32_t Bitcode::tbaaType(uint32_t node) {
  auto is_node = [&](uint32_t i) { return tbaa_nodes[i].node == node; };
  if (uint32_t i = tbaa_type_ids.findOrAdd(node, none, is_node); i != none)
    return tbaa_nodes[i].type;
  OwnedVec<uint64_t> f;
  uint32_t code = readNode(node, f);
  if ((code != MDNode && code != MDDistinctNode) || f.empty() || !f[0] || !isString(f[0] - 1))
    return none;
  // The type of a node that names itself is none.
  uint32_t entry = tbaa_nodes.size();
  tbaa_type_ids.findOrAdd(node, entry, is_node);
  tbaa_nodes.push({node, none});
  // Fields come first: a node is a child of the types that it names.
  OwnedVec<TBAAField> fields;
  uint32_t id = none;
  for (uint32_t i = 1; i < f.size(); i += 2) {
    uint32_t t = f[i] ? tbaaType(f[i] - 1) : none;
    if (t == none)
      break;
    int64_t offset = 0;
    if (i + 1 != f.size())
      isIntegerNode(f[i + 1], offset);
    fields.push({t, uint64_t(offset)});
  }
  if (fields.size() == f.size() / 2) {
    uint32_t begin = info.tbaa_fields.append(fields).begin;
    id = info.tbaa_types.size();
    info.tbaa_types.push({begin, fields.size(), fields.empty() ? id : info.tbaa_types[fields[0].type].root});
  }
  tbaa_nodes[entry].type = id;
  return id;
}

uint32_t Bitcode::tagId(uint32_t node) {
  uint32_t new_id = tag_nodes.size();
  uint32_t id = tag_ids.findOrAdd(node, new_id, [&](uint32_t other) { return tag_nodes[other] == node; });
  if (id != new_id)
    return id;
  tag_nodes.push(node);
  TBAATag tag{none, none, 0};
  OwnedVec<uint64_t> f;
  uint32_t code = readNode(node, f);
  if ((code == MDNode || code == MDDistinctNode) && (f.size() == 3 || f.size() == 4)) {
    tag.base = f[0] ? tbaaType(f[0] - 1) : none;
    tag.access = f[1] ? tbaaType(f[1] - 1) : none;
    int64_t offset;
    if (isIntegerNode(f[2], offset))
      tag.offset = offset;
    if (tag.access == none)
      tag.base = none;
  }
  info.tbaa_tags.push(tag);
  return id;
}

bool Bitcode::beginsWith(std::span<const uint64_t> node, std::string_view s, uint32_t in_module) const {
  if (node.empty() || !node[0] || !isString(node[0] - 1))
    return false;
  const uint32_t name = node[0] - 1, owner = ownerOf(name);
  return owner == none ? name == in_module : bodies[owner].strings[name - bodies[owner].first_node] == s;
}

void Bitcode::addLoopFacts(uint32_t n, ModuleInfo::LoopFacts &facts) const {
  OwnedVec<uint64_t> f;
  if (readNode(n, f) != MDNode)
    return;
  int64_t width;
  if (f.size() == 1)
    facts.is_finite |= beginsWith(f, loop_progress, progress_string);
  else if (f.size() == 2 && beginsWith(f, loop_width, width_string))
    facts.is_scalar |= isIntegerNode(f[1], width) && width == 1;
}

uint32_t Bitcode::probabilityOf(uint32_t n) const {
  OwnedVec<uint64_t> f;
  int64_t weight, other_weight;
  // !{!"branch_weights", i32 1, i32 9} or !{!"branch_weights", !"expected", i32 1, i32 9}
  if (readNode(n, f) != MDNode || f.size() < 3 || f.size() > 4 || !beginsWith(f, branch_weights, weights_string) ||
      !isIntegerNode(f[f.size() - 2], weight) || !isIntegerNode(f[f.size() - 1], other_weight))
    return 0;
  return toProbability(weight, other_weight);
}

uint32_t Bitcode::metadataId(std::span<const uint64_t> list) {
  if (metadata_lists.empty())
    metadata_lists.push({}); // None
  uint32_t new_id = metadata_lists.size();
  uint32_t id = metadata_ids.findOrAdd(hashFields(0, list), new_id, [&](uint32_t other) {
    return std::ranges::equal(metadata_fields.slice(metadata_lists[other]), list);
  });
  if (id == new_id)
    metadata_lists.push(metadata_fields.append(list));
  return id;
}

uint64_t Bitcode::variableSize(uint32_t variable) const {
  OwnedVec<uint64_t> f;
  uint32_t code = readNode(variable, f);
  if (code != MDLocalVar || f.size() < 6)
    return 0;
  uint64_t type = f[5];
  // Types can form a cycle.
  for (unsigned depth = 0; type && depth != max_metadata_depth; ++depth) {
    code = readNode(type - 1, f);
    unsigned size_at = code == MDDerivedType || code == MDCompositeType  ? 7
                       : code == MDBasicType || code == MDFixedPointType ? 3
                       : code == MDStringType                            ? 6
                       : code == MDSubrangeType                          ? 5
                                                                         : 0;
    if (!size_at || f.size() <= size_at)
      return 0;
    // The size is a node if bit 1 of the first field is set.
    int64_t size = f[size_at];
    if (f[0] & 2) {
      size = 0;
      isIntegerNode(f[size_at], size);
    }
    if (size)
      return size;
    type = code == MDDerivedType ? f[6] : 0;
  }
  return 0;
}
} // namespace miniopt
