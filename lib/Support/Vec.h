//===- Vec.h - Growable array of trivially copyable elements ----*- C++ -*-===//
#pragma once

#include "Support/Arena.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cassert>
#include <cstdint>
#include <mutex>
#include <span>
#include <type_traits>
#include <utility>

namespace miniopt {
// Elements of an array.
struct Slice {
  uint32_t begin = 0, size = 0;
};

template <class R, class T> bool contains(const R &range, const T &x) {
  return std::find(std::begin(range), std::end(range), x) != std::end(range);
}

// Indexed by `Id`, which is an enum class or an integer. The functions that may
// allocate take the allocator, an Arena or a Temp, always the same kind. There
// is no destructor: release() or the allocator frees the memory.
template <class T, class Id = uint32_t> class Vec {
  static_assert(std::is_trivially_copyable_v<T>);
  T *data = nullptr;
  uint32_t count = 0, capacity = 0;
#ifndef NDEBUG
  const void *allocator = nullptr;
#endif

  // Out of line, as it is rare and push() is everywhere.
  template <class A> [[gnu::noinline]] void grow(A &a, uint32_t min) {
#ifndef NDEBUG
    allocator = a.identity();
#endif
    size_t size = std::bit_ceil(std::max(size_t(min) * sizeof(T), size_t(64)));
    setUsedBytes(data, bytes(), count * sizeof(T), bytes());
    data = static_cast<T *>(a.grow(data, bytes(), size));
    setUsedBytes(data, size, size, count * sizeof(T));
    capacity = size / sizeof(T);
  }
  template <class A> void checkAllocator([[maybe_unused]] const A &a) const {
    assert((!allocator || allocator == a.identity()) && "not the allocator of the array");
  }
  void setSize(uint32_t n) {
    setUsedBytes(data, bytes(), count * sizeof(T), n * sizeof(T));
    count = n;
  }

public:
  Vec() = default;
  // `n` copies of `x`.
  template <class A> Vec(A &a, uint32_t n, T x) { assign(a, n, x); }
  Vec(Vec &&other) noexcept { swap(other); }
  Vec &operator=(Vec &&other) noexcept {
    swap(other);
    return *this;
  }
  void swap(Vec &other) {
    std::swap(data, other.data);
    std::swap(count, other.count);
    std::swap(capacity, other.capacity);
#ifndef NDEBUG
    std::swap(allocator, other.allocator);
#endif
  }
  template <class A> void release(A &a) {
    checkAllocator(a);
    if (data)
      a.release(data, bytes());
    *this = Vec();
  }

  uint32_t size() const { return count; }
  bool empty() const { return !count; }
  T *begin() { return data; }
  T *end() { return data + count; }
  const T *begin() const { return data; }
  const T *end() const { return data + count; }
  // The size of the memory: a power of two unless it is 0.
  size_t bytes() const { return capacity ? std::bit_ceil(size_t(capacity) * sizeof(T)) : 0; }

  T &operator[](Id i) {
    assert(uint32_t(i) < count);
    return data[uint32_t(i)];
  }
  const T &operator[](Id i) const {
    assert(uint32_t(i) < count);
    return data[uint32_t(i)];
  }
  T &back() {
    assert(count);
    return data[count - 1];
  }

  // By value: `x` may be an element of this array.
  template <class A> Id push(A &a, T x) {
    checkAllocator(a);
    if (count == capacity)
      grow(a, count + 1);
    uint32_t i = count;
    setSize(i + 1);
    data[i] = x;
    return Id(i);
  }
  T pop() {
    assert(count);
    T x = data[count - 1];
    setSize(count - 1);
    return x;
  }
  // Appends `n` elements with indeterminate values; returns the first index.
  template <class A> uint32_t extend(A &a, uint32_t n) {
    checkAllocator(a);
    if (n > capacity - count)
      grow(a, count + n);
    uint32_t begin = count;
    setSize(begin + n);
    return begin;
  }
  // `x` is not of this array.
  template <class A, class R = std::initializer_list<T>> Slice append(A &a, const R &x) {
    uint32_t n = std::size(x), begin = extend(a, n);
    std::copy(std::begin(x), std::end(x), data + begin);
    return {begin, n};
  }
  template <class A> void assign(A &a, uint32_t n, T x) {
    clear();
    extend(a, n);
    std::fill_n(data, n, x);
  }
  // Keeps the memory.
  void clear() { setSize(0); }
  void shrink(uint32_t n) {
    assert(n <= count);
    setSize(n);
  }
  // The span is invalid once the array grows.
  std::span<T> slice(uint32_t begin, uint32_t n) {
    assert(uint64_t(begin) + n <= count);
    return {data + begin, n};
  }
  std::span<const T> slice(uint32_t begin, uint32_t n) const {
    assert(uint64_t(begin) + n <= count);
    return {data + begin, n};
  }
  std::span<T> slice(Slice s) { return slice(s.begin, s.size); }
  std::span<const T> slice(Slice s) const { return slice(s.begin, s.size); }
};

// Allocates with malloc and frees its memory.
template <class T, class Id = uint32_t> class OwnedVec : public Vec<T, Id> {
  using Base = Vec<T, Id>;

public:
  OwnedVec() = default;
  OwnedVec(OwnedVec &&) = default;
  OwnedVec &operator=(OwnedVec &&) = default;
  ~OwnedVec() { release(); }
  void release() { Base::release(malloc_allocator); }
  Id push(T x) { return Base::push(malloc_allocator, x); }
  uint32_t extend(uint32_t n) { return Base::extend(malloc_allocator, n); }
  template <class R = std::initializer_list<T>> Slice append(const R &x) { return Base::append(malloc_allocator, x); }
  void assign(uint32_t n, T x) { Base::assign(malloc_allocator, n, x); }
};

// Indexed like Vec. Several threads may append elements while others read
// those they know of, which keep their address.
template <class T, class Id = uint32_t> class SharedArray {
  static_assert(std::is_trivially_copyable_v<T>);
  // The last one has all elements. The others stay for their readers.
  OwnedVec<T *> buffers;
  std::atomic<T *> data{nullptr};
  std::atomic<uint32_t> count{0};
  uint32_t capacity = 0;
  std::mutex mutex;

public:
  SharedArray() = default;
  SharedArray(const SharedArray &) = delete;
  ~SharedArray() {
    for (T *buffer : buffers)
      free(buffer);
  }

  uint32_t size() const { return count.load(std::memory_order_acquire); }
  const T &operator[](Id i) const {
    assert(uint32_t(i) < size());
    return data.load(std::memory_order_acquire)[uint32_t(i)];
  }

  // Returns the first element from `i` that `matches`, or else appends `x`.
  template <class Fn> Id findOrPush(uint32_t i, const T &x, Fn matches) {
    for (uint32_t n = size(); i != n; ++i)
      if (matches((*this)[Id(i)]))
        return Id(i);
    std::lock_guard<std::mutex> lock(mutex);
    for (uint32_t n = size(); i != n; ++i)
      if (matches((*this)[Id(i)]))
        return Id(i);
    if (i == capacity) {
      capacity = std::max(16u, capacity * 2);
      T *buffer = static_cast<T *>(checkedMalloc(size_t(capacity) * sizeof(T)));
      if (i)
        memcpy(buffer, data.load(std::memory_order_relaxed), size_t(i) * sizeof(T));
      buffers.push(buffer);
      data.store(buffer, std::memory_order_release);
    }
    data.load(std::memory_order_relaxed)[i] = x;
    count.store(i + 1, std::memory_order_release);
    return Id(i);
  }
  Id push(const T &x) {
    return findOrPush(size(), x, [](const T &) { return false; });
  }
  // No other thread may read element `i` at the same time.
  template <class Fn> void update(Id i, Fn change) {
    std::lock_guard<std::mutex> lock(mutex);
    change(data.load(std::memory_order_relaxed)[uint32_t(i)]);
  }
};
} // namespace miniopt
