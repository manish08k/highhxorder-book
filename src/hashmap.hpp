// hashmap.hpp - flat open-addressing id -> u32 index map. Linear probing,
// Fibonacci hashing (BLOCKED=false) or cache-line-blocked Fibonacci hashing (BLOCKED=true), backward-shift deletion (no tombstones), load <= 0.5.
// 16-byte slots: 4 per cache line. key 0 == empty (id 0 is invalid).
#pragma once
#include "common.hpp"
namespace lob {
template <bool BLOCKED>
class FlatIdMap {
public:
  struct Slot { u64 key; u32 val; u32 _; };
  explicit FlatIdMap(size_t max_live) {
    size_t n = 16; while (n < max_live * 2) n <<= 1;
    mask_ = n - 1; shift_ = 64 - __builtin_ctzll(n); shift4_ = 64 - (__builtin_ctzll(n) - 2);
    bytes_ = n * sizeof(Slot); slots_ = (Slot*)alloc_prefault(bytes_);
  }
  ~FlatIdMap() { free_region(slots_, bytes_); }
  FlatIdMap(const FlatIdMap&) = delete; FlatIdMap& operator=(const FlatIdMap&) = delete;
  size_t bytes() const { return bytes_; }

  // Blocked Fibonacci hash: 4 consecutive ids -> the 4 slots of ONE 64-byte cache line; groups scatter
  // randomly across the table. Keeps ITCH-style monotonic refs cache-local without primary clustering.
  LOB_INLINE size_t home(u64 k) const {
    if constexpr (BLOCKED) return ((((k >> 2) * 0x9E3779B97F4A7C15ull) >> shift4_) << 2) | (k & 3);
    else                   return (k * 0x9E3779B97F4A7C15ull) >> shift_;          // plain Fibonacci hashing
  }
  // returns slot index or SIZE_MAX
  LOB_INLINE size_t find(u64 k) const {
    size_t i = home(k);
    for (;;) {
      u64 sk = slots_[i].key;
      if (sk == k) return i;
      if (sk == 0) return (size_t)-1;
      i = (i + 1) & mask_;
    }
  }
  LOB_INLINE const Slot* slot_ptr(u64 k) const { return &slots_[home(k)]; }
  LOB_INLINE u32 val(size_t slot) const { return slots_[slot].val; }
  // false if duplicate
  LOB_INLINE bool insert(u64 k, u32 v) {
    size_t i = home(k);
    for (;;) {
      u64 sk = slots_[i].key;
      if (sk == 0) { slots_[i].key = k; slots_[i].val = v; return true; }
      if (sk == k) return false;
      i = (i + 1) & mask_;
    }
  }
  LOB_INLINE void erase_slot(size_t i) {
    size_t j = i;
    for (;;) {
      j = (j + 1) & mask_;
      u64 kj = slots_[j].key;
      if (!kj) break;
      size_t h = home(kj);
      bool in_range = (i <= j) ? (i < h && h <= j) : (i < h || h <= j);
      if (in_range) continue;
      slots_[i] = slots_[j]; i = j;
    }
    slots_[i].key = 0;
  }
private:
  Slot* slots_; size_t mask_, bytes_; unsigned shift_, shift4_;
};

// 3-level, 64-ary bitmap over MAXTICK (=2^17) prices -> O(1) best-price scan with ctz/clz.
struct TickBitmap {
  static constexpr u32 W0 = MAXTICK / 64, W1 = W0 / 64;  // 2048, 32
  u64 l0[W0]; u64 l1[W1]; u64 l2;
  TickBitmap() { memset(this, 0, sizeof *this); }
  LOB_INLINE void set(u32 i) {
    l0[i >> 6] |= 1ull << (i & 63); l1[i >> 12] |= 1ull << ((i >> 6) & 63); l2 |= 1ull << (i >> 12);
  }
  LOB_INLINE void clear(u32 i) {
    u64& w = l0[i >> 6]; w &= ~(1ull << (i & 63));
    if (w) return;
    u64& v = l1[i >> 12]; v &= ~(1ull << ((i >> 6) & 63));
    if (v) return;
    l2 &= ~(1ull << (i >> 12));
  }
  LOB_INLINE bool any() const { return l2 != 0; }
  LOB_INLINE u32 lowest() const {
    u32 a = __builtin_ctzll(l2); u32 b = __builtin_ctzll(l1[a]); u32 c = __builtin_ctzll(l0[a * 64 + b]);
    return (a * 64 + b) * 64 + c;
  }
  LOB_INLINE u32 highest() const {
    u32 a = 63 - __builtin_clzll(l2); u32 b = 63 - __builtin_clzll(l1[a]); u32 c = 63 - __builtin_clzll(l0[a * 64 + b]);
    return (a * 64 + b) * 64 + c;
  }
};
} // namespace lob
