//===- Arena.h - Allocators -------------------------------------*- C++ -*-===//
#pragma once

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <utility>

#ifndef __has_feature // GCC before 14
#define __has_feature(x) 0
#endif
#if __has_feature(address_sanitizer)
#include <sanitizer/common_interface_defs.h>
#endif

namespace miniopt {
inline void *checkedMalloc(size_t size) {
  void *p = malloc(size);
  if (!p)
    abort();
  return p;
}

// Tells ASan that the first `n` of the `size` bytes at `p` are in use, not the
// first `old_n`. __asan_poison_memory_region would do nothing: LLVM, which is not
// instrumented, needs allow_user_poisoning=0.
#if __has_feature(address_sanitizer)
inline void setUsedBytes(const void *p, size_t size, size_t old_n, size_t n) {
  const char *begin = static_cast<const char *>(p);
  if (p)
    __sanitizer_annotate_contiguous_container(begin, begin + size, begin + old_n, begin + n);
}
#else
inline void setUsedBytes(const void *, size_t, size_t, size_t) {}
#endif

// Allocators have grow(p, old_size, size), which returns a block of `size` bytes
// that starts with the `old_size` bytes of `p`, and release(p, size). Sizes are
// powers of two from 64 on, or 0 for a null `p`.

struct Malloc {
  const void *identity() const { return this; }
  // realloc would wait for the lock of the thread that allocated the block.
  void *grow(void *p, size_t old_size, size_t size) const {
    void *new_block = checkedMalloc(size);
    if (old_size)
      memcpy(new_block, p, old_size);
    free(p);
    return new_block;
  }
  void release(void *p, size_t) const { free(p); }
};
inline constexpr Malloc malloc_allocator;

// A stack of blocks for what dies with the current pass; reset() frees it. The
// last block can grow in place. With ASan, each block comes from malloc.
class Temp {
  struct Chunk {
    Chunk *next;
    size_t size;
  };
  static constexpr size_t first_chunk = 1 << 16;
  char *cur = nullptr, *end = nullptr;
  Chunk *chunks = nullptr;

  void addChunk(size_t size) {
    Chunk *chunk = static_cast<Chunk *>(checkedMalloc(sizeof(Chunk) + size));
    *chunk = {chunks, size};
    chunks = chunk;
    cur = reinterpret_cast<char *>(chunk + 1);
    end = cur + size;
  }
  void freeAfter(Chunk *&first) {
    while (Chunk *chunk = first) {
      first = chunk->next;
      free(chunk);
    }
  }

public:
  Temp() = default;
  Temp(const Temp &) = delete;
  ~Temp() { freeAfter(chunks); }
  const void *identity() const { return this; }

  void *grow(void *p, size_t old_size, size_t size) {
#if __has_feature(address_sanitizer)
    addChunk(size);
    void *new_block = cur;
#else
    if (old_size && static_cast<char *>(p) + old_size == cur && size - old_size <= size_t(end - cur)) {
      cur += size - old_size;
      return p;
    }
    if (size > size_t(end - cur))
      addChunk(std::max(size, chunks ? chunks->size * 2 : first_chunk));
    void *new_block = std::exchange(cur, cur + size);
#endif
    if (old_size)
      memcpy(new_block, p, old_size);
    setUsedBytes(p, old_size, old_size, 0);
    return new_block;
  }
  // Keeps the last chunk, which is the largest.
  void reset() {
    if (!chunks)
      return;
#if __has_feature(address_sanitizer)
    freeAfter(chunks);
#else
    freeAfter(chunks->next);
    cur = reinterpret_cast<char *>(chunks + 1);
#endif
  }
};

// Blocks whose sizes are powers of two, for one thread at a time. A freed block
// serves the next request of its size. Large ones come from malloc, with ASan
// all, so that it sees each use after release().
class alignas(64) Arena {
  static constexpr size_t min_size = 16, max_size = 1 << 15, first_chunk = 1 << 12, max_chunk = 1 << 18;
#if __has_feature(address_sanitizer)
  static constexpr bool isLarge(size_t) { return true; }
#else
  static constexpr bool isLarge(size_t size) { return size > max_size; }
#endif
  struct Link {
    Link *next;
  };
  char *cur = nullptr, *end = nullptr;
  size_t chunk_size = first_chunk;
  Link *chunks = nullptr;
  Link *freed[std::countr_zero(max_size / min_size) + 1] = {};

  Link *&freedOf(size_t size) { return freed[std::countr_zero(size / min_size)]; }

  void *allocate(size_t size) {
    assert(std::has_single_bit(size) && size >= min_size);
    if (isLarge(size))
      return checkedMalloc(size);
    if (Link *&list = freedOf(size)) {
      Link *block = list;
      list = block->next;
      return block;
    }
    if (size_t(end - cur) < size) {
      chunk_size = std::max(chunk_size, size);
      Link *chunk = static_cast<Link *>(checkedMalloc(min_size + chunk_size));
      chunk->next = chunks;
      chunks = chunk;
      cur = reinterpret_cast<char *>(chunk) + min_size;
      end = cur + chunk_size;
      chunk_size = std::min(chunk_size * 2, max_chunk);
    }
    return std::exchange(cur, cur + size);
  }

public:
  // For the thread that uses this arena.
  Temp temp;

  Arena() = default;
  Arena(const Arena &) = delete;
  ~Arena() {
    while (Link *chunk = chunks) {
      chunks = chunk->next;
      free(chunk);
    }
  }

  // Any arena may have the next block of an array.
  static const void *identity() {
    static constexpr char id = 0;
    return &id;
  }
  void *grow(void *p, size_t old_size, size_t size) {
    void *new_block = allocate(size);
    if (old_size) {
      memcpy(new_block, p, old_size);
      release(p, old_size);
    }
    return new_block;
  }

  void release(void *p, size_t size) {
    if (isLarge(size))
      return free(p);
    Link *block = static_cast<Link *>(p);
    block->next = std::exchange(freedOf(size), block);
  }
};
} // namespace miniopt
