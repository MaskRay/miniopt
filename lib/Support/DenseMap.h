//===- DenseMap.h - Hash table with open addressing -------------*- C++ -*-===//
#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <new>
#include <type_traits>
#include <utility>

#ifndef __has_feature // GCC before 14
#define __has_feature(x) 0
#endif

namespace miniopt {
// splitmix64's multiplier and one xor-shift.
inline uint64_t denseMix(uint64_t x) {
  x *= 0xbf58476d1ce4e5b9u;
  return x ^ (x >> 31);
}
inline unsigned combineHashValue(unsigned a, unsigned b) { return unsigned(denseMix(uint64_t(a) << 32 | b)); }

template <class T, class = void> struct DenseMapInfo;
template <class T> struct DenseMapInfo<T *> {
  static unsigned getHashValue(const T *p) { return unsigned(denseMix(reinterpret_cast<uintptr_t>(p))); }
  static bool isEqual(const T *a, const T *b) { return a == b; }
};
template <class T> struct DenseMapInfo<T, std::enable_if_t<std::is_integral_v<T>>> {
  static unsigned getHashValue(const T &v) {
    if constexpr (std::is_unsigned_v<T> && sizeof(T) > sizeof(unsigned))
      return unsigned(denseMix(v));
    else
      return unsigned(v * std::make_unsigned_t<T>(37U));
  }
  static bool isEqual(const T &a, const T &b) { return a == b; }
};
template <class T, class U> struct DenseMapInfo<std::pair<T, U>> {
  static unsigned getHashValue(const std::pair<T, U> &p) {
    return combineHashValue(DenseMapInfo<T>::getHashValue(p.first), DenseMapInfo<U>::getHashValue(p.second));
  }
  static bool isEqual(const std::pair<T, U> &a, const std::pair<T, U> &b) { return a == b; }
};
template <class K, class V> struct DenseMapPair {
  K first;
  V second;
  template <class KA, class... A>
    requires(!std::is_same_v<std::remove_cvref_t<KA>, DenseMapPair>)
  DenseMapPair(KA &&k, A &&...a) : first(std::forward<KA>(k)), second(std::forward<A>(a)...) {}
  operator std::pair<K, V>() const { return {first, second}; }
};

// Has the interface of LLVM's. Inserting and erasing move entries, and
// invalidate iterators and references.
template <class K, class V, class Info = DenseMapInfo<K>, class Bucket = DenseMapPair<K, V>> class DenseMap {
  Bucket *buckets = nullptr;
  uint32_t *used = nullptr; // one bit per bucket, after the buckets
  unsigned num_entries = 0;
  unsigned num_buckets = 0;

  static bool isUsed(const uint32_t *u, unsigned i) { return u[i >> 5] >> (i & 31) & 1; }
  static size_t usedWords(unsigned n) { return (n + 31) / 32; }
  void allocate(unsigned n) {
    num_buckets = n;
    static_assert(alignof(Bucket) <= __STDCPP_DEFAULT_NEW_ALIGNMENT__);
    buckets = static_cast<Bucket *>(::operator new(sizeof(Bucket) * size_t(n) + usedWords(n) * 4));
    used = reinterpret_cast<uint32_t *>(buckets + n);
    memset(used, 0, usedWords(n) * 4);
  }
  template <class Fn> static void forEachUsed(const uint32_t *u, unsigned n, Fn fn) {
    for (unsigned w = 0, nw = usedWords(n); w != nw; ++w)
      for (uint32_t bits = u[w]; bits; bits &= bits - 1)
        fn((w << 5) + __builtin_ctz(bits));
  }
  void destroyAll() {
    if constexpr (!std::is_trivially_destructible_v<Bucket>)
      forEachUsed(used, num_buckets, [&](unsigned i) { buckets[i].~Bucket(); });
  }
  static void relocate(Bucket *dst, Bucket *src) {
    ::new (dst) Bucket(std::move(*src));
    src->~Bucket();
  }

  // Rehashes into max(8, n) buckets, visiting the old ones in order.
  [[gnu::noinline]] void grow(unsigned n) {
    Bucket *old_buckets = buckets;
    uint32_t *old_used = used;
    unsigned old_num = num_buckets;
    allocate(std::max(8u, n));
    unsigned mask = num_buckets - 1;
    forEachUsed(old_used, old_num, [&](unsigned j) {
      unsigned i = Info::getHashValue(old_buckets[j].first) & mask;
      while (isUsed(used, i))
        i = (i + 1) & mask;
      relocate(buckets + i, old_buckets + j);
      used[i >> 5] |= 1u << (i & 31);
    });
    ::operator delete(old_buckets);
  }

#if __has_feature(address_sanitizer)
  // Moves the buckets to a new allocation, so that ASan reports a reference
  // held across an insertion or erasure. O(n): small tables only.
  void moveBuckets(Bucket *&b) {
    if (num_buckets > 4096)
      return;
    Bucket *old = buckets;
    uint32_t *old_used = used;
    allocate(num_buckets);
    memcpy(used, old_used, usedWords(num_buckets) * 4);
    forEachUsed(used, num_buckets, [&](unsigned i) { relocate(buckets + i, old + i); });
    ::operator delete(old);
    b = buckets + (b - old);
  }
#endif

  // The bucket holding `k`, or the empty bucket ending its probe sequence.
  template <class L> bool lookupBucketFor(const L &k, Bucket *&found) const {
    if (!num_buckets) {
      found = nullptr;
      return false;
    }
    unsigned mask = num_buckets - 1;
    for (unsigned i = Info::getHashValue(k) & mask;; i = (i + 1) & mask) {
      found = buckets + i;
      if (!isUsed(used, i))
        return false;
      if (Info::isEqual(k, found->first))
        return true;
    }
  }
  template <class L> Bucket *doFind(const L &k) const {
    Bucket *b;
    return num_entries && lookupBucketFor(k, b) ? b : nullptr;
  }
  template <class KA, class... A> std::pair<Bucket *, bool> tryEmplace(KA &&k, A &&...a) {
    Bucket *b;
    if (lookupBucketFor(k, b))
      return {b, false};
    if ((num_entries + 1) * 4 >= num_buckets * 3) [[unlikely]] {
      grow(num_buckets * 2);
      lookupBucketFor(k, b);
    }
#if __has_feature(address_sanitizer)
    else
      moveBuckets(b);
#endif
    unsigned i = b - buckets;
    used[i >> 5] |= 1u << (i & 31);
    ++num_entries;
    ::new (b) Bucket(std::forward<KA>(k), std::forward<A>(a)...);
    return {b, true};
  }
  // Fills the hole at `hole` by shifting back later entries of its cluster.
  [[gnu::noinline]] void eraseBucket(Bucket *hole) {
#if __has_feature(address_sanitizer)
    moveBuckets(hole);
#endif
    hole->~Bucket();
    --num_entries;
    unsigned mask = num_buckets - 1, i = hole - buckets, j = i;
    while (true) {
      j = (j + 1) & mask;
      if (!isUsed(used, j))
        break;
      unsigned ideal = Info::getHashValue(buckets[j].first);
      if (((i - ideal) & mask) < ((j - ideal) & mask)) {
        relocate(buckets + i, buckets + j);
        i = j;
      }
    }
    used[i >> 5] &= ~(1u << (i & 31));
  }

public:
  template <bool IsConst> class Iterator {
    friend class DenseMap;
    using P = std::conditional_t<IsConst, const Bucket *, Bucket *>;
    P ptr = nullptr, base = nullptr;
    const uint32_t *used = nullptr;
    unsigned n = 0;
    Iterator(P ptr, P base, const uint32_t *used, unsigned n) : ptr(ptr), base(base), used(used), n(n) {}
    // Moves ptr to the first used bucket at or after it, 32 buckets a step.
    void advance() {
      size_t i = ptr - base;
      if (i >= n) {
        ptr = base + n;
        return;
      }
      size_t w = i >> 5, nw = usedWords(n);
      uint32_t bits = used[w] & (~0u << (i & 31));
      while (!bits) {
        if (++w == nw) {
          ptr = base + n;
          return;
        }
        bits = used[w];
      }
      ptr = base + (w << 5) + __builtin_ctz(bits);
    }

  public:
    using difference_type = ptrdiff_t;
    using value_type = std::conditional_t<IsConst, const Bucket, Bucket>;
    using pointer = value_type *;
    using reference = value_type &;
    using iterator_category = std::forward_iterator_tag;
    Iterator() = default;
    operator Iterator<true>() const { return {ptr, base, used, n}; }
    reference operator*() const { return *ptr; }
    pointer operator->() const { return ptr; }
    bool operator==(const Iterator &o) const { return ptr == o.ptr; }
    Iterator &operator++() {
      ++ptr;
      advance();
      return *this;
    }
  };
  using iterator = Iterator<false>;
  using const_iterator = Iterator<true>;

  DenseMap() = default;
  DenseMap(DenseMap &&o) { swap(o); }
  DenseMap(const DenseMap &o) {
    if (o.empty())
      return;
    allocate(o.num_buckets);
    memcpy(used, o.used, usedWords(num_buckets) * 4);
    num_entries = o.num_entries;
    forEachUsed(used, num_buckets, [&](unsigned i) { ::new (buckets + i) Bucket(o.buckets[i]); });
  }
  ~DenseMap() {
    destroyAll();
    ::operator delete(buckets);
  }
  DenseMap &operator=(DenseMap o) {
    swap(o);
    return *this;
  }
  void swap(DenseMap &o) {
    std::swap(buckets, o.buckets);
    std::swap(used, o.used);
    std::swap(num_entries, o.num_entries);
    std::swap(num_buckets, o.num_buckets);
  }

  iterator begin() {
    iterator it(buckets, buckets, used, num_buckets);
    if (num_entries)
      it.advance();
    else
      it.ptr = buckets + num_buckets;
    return it;
  }
  iterator end() { return {buckets + num_buckets, buckets, used, num_buckets}; }
  const_iterator begin() const { return const_cast<DenseMap *>(this)->begin(); }
  const_iterator end() const { return const_cast<DenseMap *>(this)->end(); }

  bool empty() const { return num_entries == 0; }
  unsigned size() const { return num_entries; }
  // Makes room for n entries.
  void reserve(unsigned n) {
    if (unsigned b = std::bit_ceil(uint64_t(n) * 4 / 3 + 1); b > num_buckets)
      grow(b);
  }
  // Shrinks a table that is less than 1/4 full to twice the entries rounded
  // up to a power of two, at least 64.
  void clear() {
    if (!num_entries)
      return;
    destroyAll();
    unsigned n = num_buckets;
    if (num_entries * 4 < n && n > 64)
      n = std::max<unsigned>(64, std::bit_ceil(num_entries) * 2);
    num_entries = 0;
    if (n == num_buckets) {
      memset(used, 0, usedWords(n) * 4);
      return;
    }
    ::operator delete(buckets);
    allocate(n);
  }

  bool contains(const K &k) const { return doFind(k); }
  unsigned count(const K &k) const { return contains(k); }
  iterator find(const K &k) {
    Bucket *b = doFind(k);
    return b ? iterator(b, buckets, used, num_buckets) : end();
  }
  const_iterator find(const K &k) const { return const_cast<DenseMap *>(this)->find(k); }
  V lookup(const K &k) const {
    Bucket *b = doFind(k);
    return b ? b->second : V();
  }

  template <class... A> std::pair<iterator, bool> try_emplace(const K &k, A &&...a) {
    auto [b, inserted] = tryEmplace(k, std::forward<A>(a)...);
    return {iterator(b, buckets, used, num_buckets), inserted};
  }
  template <class... A> std::pair<iterator, bool> try_emplace(K &&k, A &&...a) {
    auto [b, inserted] = tryEmplace(std::move(k), std::forward<A>(a)...);
    return {iterator(b, buckets, used, num_buckets), inserted};
  }
  std::pair<iterator, bool> insert(std::pair<K, V> &&kv) {
    return try_emplace(std::move(kv.first), std::move(kv.second));
  }
  V &operator[](const K &k) { return tryEmplace(k).first->second; }
  V &operator[](K &&k) { return tryEmplace(std::move(k)).first->second; }

  bool erase(const K &k) {
    Bucket *b = doFind(k);
    if (!b)
      return false;
    eraseBucket(b);
    return true;
  }
  void erase(iterator it) { eraseBucket(it.ptr); }
};

struct DenseSetEmpty {};
template <class K> struct DenseSetPair {
  K first;
  template <class KA>
    requires(!std::is_same_v<std::remove_cvref_t<KA>, DenseSetPair>)
  DenseSetPair(KA &&k) : first(std::forward<KA>(k)) {}
};

template <class K, class Info = DenseMapInfo<K>> class DenseSet {
  using Map = DenseMap<K, DenseSetEmpty, Info, DenseSetPair<K>>;
  Map map;

public:
  class iterator {
    friend class DenseSet;
    typename Map::const_iterator it;
    iterator(typename Map::const_iterator it) : it(it) {}

  public:
    using difference_type = ptrdiff_t;
    using value_type = K;
    using pointer = const K *;
    using reference = const K &;
    using iterator_category = std::forward_iterator_tag;
    iterator() = default;
    const K &operator*() const { return it->first; }
    bool operator==(const iterator &o) const { return it == o.it; }
    iterator &operator++() {
      ++it;
      return *this;
    }
    iterator operator++(int) {
      iterator old = *this;
      ++it;
      return old;
    }
  };

  iterator begin() const { return map.begin(); }
  iterator end() const { return map.end(); }
  bool empty() const { return map.empty(); }
  unsigned size() const { return map.size(); }
  void reserve(unsigned n) { map.reserve(n); }
  void clear() { map.clear(); }
  bool contains(const K &k) const { return map.contains(k); }
  unsigned count(const K &k) const { return map.count(k); }
  std::pair<iterator, bool> insert(K k) {
    auto [it, inserted] = map.try_emplace(std::move(k));
    return {iterator(it), inserted};
  }
  bool erase(const K &k) { return map.erase(k); }
};
} // namespace miniopt
