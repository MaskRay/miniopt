//===- Bitstream.h - LLVM's container of blocks and records -----*- C++ -*-===//
#pragma once

#include "Support/Vec.h"
#include <string_view>

namespace miniopt {
// How a field of a record is encoded. Array: the next one is its element.
struct AbbrevOp {
  enum Kind : uint8_t { Literal, Fixed, VBR, Array, Char6, Blob } kind;
  // The literal, or the width in bits.
  uint64_t value = 0;
  bool operator==(const AbbrevOp &) const = default;
};
using Abbrev = std::span<const AbbrevOp>;

class AbbrevList {
  OwnedVec<AbbrevOp> ops;
  OwnedVec<uint32_t> ends;

public:
  uint32_t size() const { return ends.size(); }
  Abbrev operator[](uint32_t i) const {
    uint32_t begin = i ? ends[i - 1] : 0;
    return ops.slice(begin, ends[i] - begin);
  }
  void push(Abbrev a) {
    ops.append(a);
    ends.push(ops.size());
  }
  void clear() {
    ops.clear();
    ends.clear();
  }
};

// The numbers of abbreviations that every block has.
enum : unsigned { EndBlock, EnterBlock, DefineAbbrev, Unabbreviated, FirstAbbrev };

inline constexpr char char6[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._";

// Reads bits. Past the end it reads zeros and sets has_failed.
class BitReader {
  const uint8_t *data = nullptr;
  uint64_t end = 0;

  uint64_t readField(const AbbrevOp &op) {
    switch (op.kind) {
    case AbbrevOp::Literal:
      return op.value;
    case AbbrevOp::Fixed:
      return read(op.value);
    case AbbrevOp::VBR:
      return readVBR(op.value);
    default:
      return char6[read(6)];
    }
  }

public:
  uint64_t pos = 0;
  // Width of the numbers of abbreviations.
  unsigned width = 2;
  bool has_failed = false;
  // Those of BLOCKINFO for this kind of block, and then its own.
  const AbbrevList *shared = nullptr;
  AbbrevList own;
  // The blob of the last record.
  std::span<const uint8_t> blob;

  BitReader() = default;
  // Seven more bytes than `bytes` must be readable.
  BitReader(std::span<const uint8_t> bytes) : data(bytes.data()), end(bytes.size() * 8) {}
  // A reader at this position without the abbreviations of this block.
  BitReader nested() const {
    BitReader r({data, end / 8});
    r.pos = pos;
    r.has_failed = has_failed;
    return r;
  }
  const uint8_t *bytes() const { return data; }
  uint64_t size() const { return end; }

  // `n` is at most 57.
  uint64_t read(unsigned n) {
    if (n > end - pos) {
      pos = end;
      has_failed = true;
      return 0;
    }
    uint64_t x;
    memcpy(&x, data + pos / 8, 8);
    x >>= pos % 8;
    pos += n;
    return x & ((uint64_t(1) << n) - 1);
  }
  uint64_t readVBR(unsigned n) {
    uint64_t more = uint64_t(1) << (n - 1), x = read(n);
    if (!(x & more))
      return x;
    x &= more - 1;
    for (unsigned shift = n - 1;; shift += n - 1) {
      uint64_t part = read(n);
      if (shift < 64)
        x |= (part & (more - 1)) << shift;
      if (!(part & more))
        return x;
    }
  }
  void align() { pos = std::min((pos + 31) & ~uint64_t(31), end); }

  unsigned readAbbrevId() { return read(width); }
  // After EnterBlock: reads the number of the block, whose contents follow the
  // call of enter() or skip().
  unsigned readBlockId() { return readVBR(8); }
  // `shared`: the abbreviations of BLOCKINFO for this block.
  void enter(const AbbrevList *block_abbrevs) {
    width = readVBR(4);
    align();
    read(32);
    shared = block_abbrevs;
    own.clear();
    if (!width || width > 32) {
      has_failed = true;
      width = 2;
    }
  }
  void skip() {
    readVBR(4);
    align();
    uint64_t size = read(32) * 32;
    if (size > end - pos)
      has_failed = true;
    pos = std::min(pos + size, end);
  }

  // Empty if there is none.
  Abbrev getAbbrev(unsigned id) const {
    id -= FirstAbbrev;
    unsigned num_shared = shared ? shared->size() : 0;
    if (id < num_shared)
      return (*shared)[id];
    return id - num_shared < own.size() ? own[id - num_shared] : Abbrev();
  }
  void readAbbrev(AbbrevList &list) {
    OwnedVec<AbbrevOp> a;
    for (unsigned i = readVBR(5); i && !has_failed; --i) {
      if (read(1)) {
        a.push({AbbrevOp::Literal, readVBR(8)});
        continue;
      }
      auto kind = AbbrevOp::Kind(read(3));
      uint64_t bits = kind == AbbrevOp::Fixed || kind == AbbrevOp::VBR ? readVBR(5) : 0;
      if (kind < AbbrevOp::Fixed || kind > AbbrevOp::Blob || bits > 57 || (kind == AbbrevOp::VBR && bits < 2))
        has_failed = true;
      if (kind == AbbrevOp::Fixed && !bits)
        a.push({AbbrevOp::Literal, 0});
      else
        a.push({kind, bits});
    }
    if (a.empty())
      has_failed = true;
    list.push(a);
  }
  // The abbreviation id of the next item that is not a definition of one.
  unsigned readItemId() {
    unsigned id = readAbbrevId();
    for (; id == DefineAbbrev && !has_failed; id = readAbbrevId())
      defineAbbrev();
    return id;
  }
  void defineAbbrev() { readAbbrev(own); }

  // Appends the fields of a record to `fields` and returns its code.
  unsigned readRecord(unsigned abbrev_id, OwnedVec<uint64_t> &fields) {
    if (abbrev_id == Unabbreviated) {
      unsigned code = readVBR(6);
      uint32_t n = readVBR(6);
      if (n > (end - pos) / 6) {
        has_failed = true;
        return 0;
      }
      uint32_t begin = fields.extend(n);
      for (uint64_t &x : fields.slice(begin, n))
        x = readVBR(6);
      return code;
    }
    Abbrev a = getAbbrev(abbrev_id);
    if (a.empty()) {
      has_failed = true;
      return 0;
    }
    unsigned code = readField(a[0]);
    for (unsigned i = 1; i != a.size(); ++i) {
      const AbbrevOp &op = a[i];
      if (op.kind == AbbrevOp::Array) {
        uint32_t n = readVBR(6);
        if (i + 2 != a.size() || n > end - pos) {
          has_failed = true;
          return 0;
        }
        uint32_t begin = fields.extend(n);
        for (uint64_t &x : fields.slice(begin, n))
          x = readField(a[i + 1]);
        break;
      }
      if (op.kind == AbbrevOp::Blob) {
        uint32_t n = readVBR(6);
        align();
        if (n > (end - pos) / 8) {
          has_failed = true;
          return 0;
        }
        blob = {data + pos / 8, n};
        pos += uint64_t(n) * 8;
        align();
        break;
      }
      fields.push(readField(op));
    }
    return code;
  }
};

class BitWriter {
  OwnedVec<uint32_t> words;
  uint64_t current = 0;
  unsigned used = 0;
  struct Block {
    unsigned width;
    uint32_t size_at;
  };
  OwnedVec<Block> blocks;

  void writeField(const AbbrevOp &op, uint64_t x) {
    if (op.kind == AbbrevOp::VBR)
      return writeVBR(x, op.value);
    if (op.kind == AbbrevOp::Fixed) {
      assert(x >> op.value == 0);
      return write(x, op.value);
    }
    assert(op.kind == AbbrevOp::Literal && x == op.value);
  }

public:
  unsigned width = 2;

  uint64_t pos() const { return uint64_t(words.size()) * 32 + used; }
  // `n` is at most 32.
  void write(uint64_t x, unsigned n) {
    current |= x << used;
    used += n;
    if (used >= 32) {
      words.push(uint32_t(current));
      current >>= 32;
      used -= 32;
    }
  }
  void writeVBR(uint64_t x, unsigned n) {
    uint64_t more = uint64_t(1) << (n - 1);
    for (; x >= more; x >>= n - 1)
      write((x & (more - 1)) | more, n);
    write(x, n);
  }
  void align() {
    if (used)
      write(0, 32 - used);
  }
  // The aligned contents.
  std::span<const uint32_t> contents() const {
    assert(!used);
    return words;
  }
  void clear() { words.clear(); }
  void appendWords(const void *from, uint32_t n) {
    assert(!used);
    uint32_t begin = words.extend(n);
    if (n)
      memcpy(&words[begin], from, size_t(n) * 4);
  }
  // Copies the bits [begin, end) of what `in` reads.
  void appendBits(const BitReader &in, uint64_t begin, uint64_t end) {
    BitReader r = in.nested();
    for (r.pos = begin; end - r.pos >= 32;)
      write(r.read(32), 32);
    if (unsigned n = end - r.pos)
      write(r.read(n), n);
  }
  // Overwrites 32 bits before the current word.
  void patch(uint64_t at, uint32_t x) {
    unsigned shift = at % 32;
    uint32_t i = at / 32;
    words[i] = (words[i] & ((uint64_t(1) << shift) - 1)) | x << shift;
    if (shift)
      words[i + 1] = (words[i + 1] & ~uint32_t(0) << shift) | x >> (32 - shift);
  }

  void enter(unsigned id, unsigned new_width) {
    write(EnterBlock, width);
    writeVBR(id, 8);
    writeVBR(new_width, 4);
    align();
    blocks.push({width, words.push(0)});
    width = new_width;
  }
  void exit() {
    write(EndBlock, width);
    align();
    close();
  }
  // The same for a block whose end is there.
  void close() {
    Block b = blocks.pop();
    words[b.size_at] = words.size() - b.size_at - 1;
    width = b.width;
  }
  void defineAbbrev(Abbrev a) {
    write(DefineAbbrev, width);
    writeVBR(a.size(), 5);
    for (const AbbrevOp &op : a) {
      write(op.kind == AbbrevOp::Literal, 1);
      if (op.kind == AbbrevOp::Literal) {
        writeVBR(op.value, 8);
        continue;
      }
      write(op.kind, 3);
      if (op.kind <= AbbrevOp::VBR)
        writeVBR(op.value, 5);
    }
  }
  void writeRecord(unsigned code, std::span<const uint64_t> fields) {
    write(Unabbreviated, width);
    writeVBR(code, 6);
    writeVBR(fields.size(), 6);
    for (uint64_t x : fields)
      writeVBR(x, 6);
  }
  void writeRecord(unsigned code, std::initializer_list<uint64_t> fields) {
    writeRecord(code, std::span(fields.begin(), fields.size()));
  }
  // With an abbreviation `id` for the code and a blob.
  void writeBlob(unsigned id, std::string_view blob) {
    write(id, width);
    writeVBR(blob.size(), 6);
    align();
    uint32_t begin = words.extend((blob.size() + 3) / 4);
    if (blob.size()) {
      words.back() = 0;
      memcpy(&words[begin], blob.data(), blob.size());
    }
  }
  // With abbreviation `id`, which is `a` unless it is Unabbreviated. `a` has no
  // Char6 and no blob.
  void writeRecord(unsigned code, std::span<const uint64_t> fields, unsigned id, Abbrev a) {
    if (id == Unabbreviated)
      return writeRecord(code, fields);
    write(id, width);
    writeField(a[0], code);
    for (unsigned i = 1; i != a.size(); ++i) {
      if (a[i].kind == AbbrevOp::Array) {
        writeVBR(fields.size() - (i - 1), 6);
        for (uint64_t x : fields.subspan(i - 1))
          writeField(a[i + 1], x);
        break;
      }
      writeField(a[i], fields[i - 1]);
    }
  }
};
} // namespace miniopt
