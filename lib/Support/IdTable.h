//===- IdTable.h - Hash table of ids of stored contents ---------*- C++ -*-===//
#pragma once

#include "Support/Vec.h"

namespace miniopt {
inline uint64_t hashFields(uint64_t hash, std::span<const uint64_t> fields) {
  for (uint64_t x : fields)
    hash = (hash ^ x) * 0x9e3779b97f4a7c15, hash ^= hash >> 32;
  return hash;
}

// Finds the entries of a table by their content.
class IdTable {
  struct Slot {
    uint32_t hash, id;
  };
  OwnedVec<Slot> slots;
  uint32_t count = 0;

public:
  void clear() {
    slots.clear();
    count = 0;
  }
  // Returns the entry that `is_equal` accepts, or else adds `new_id` unless
  // it is ~0u.
  template <class Fn> uint32_t findOrAdd(uint64_t hash, uint32_t new_id, Fn is_equal) {
    if (2 * count >= slots.size()) {
      OwnedVec<Slot> old = std::move(slots);
      slots.assign(std::max(64u, old.size() * 2), {0, ~0u});
      for (Slot s : old)
        if (s.id != ~0u) {
          uint32_t i = s.hash & (slots.size() - 1);
          while (slots[i].id != ~0u)
            i = (i + 1) & (slots.size() - 1);
          slots[i] = s;
        }
    }
    uint32_t h = (hash * 0x9e3779b97f4a7c15) >> 32, mask = slots.size() - 1;
    for (uint32_t i = h & mask;; i = (i + 1) & mask) {
      Slot &s = slots[i];
      if (s.id == ~0u) {
        if (new_id != ~0u) {
          s = {h, new_id};
          ++count;
        }
        return new_id;
      }
      if (s.hash == h && is_equal(s.id))
        return s.id;
    }
  }
};
} // namespace miniopt
