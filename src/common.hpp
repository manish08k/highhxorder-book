// common.hpp - shared types, fill sink, timing, memory helpers
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <sys/mman.h>

#if defined(__APPLE__)
#include <malloc/malloc.h>
#include <mach/mach.h>
#elif defined(__linux__)
#include <malloc.h>
#endif

#if defined(__x86_64__)
#include <x86intrin.h>
#endif

namespace lob {
using u8 = uint8_t; using u16 = uint16_t; using u32 = uint32_t; using u64 = uint64_t;
using i32 = int32_t;

// Price domain: integer ticks. Valid resting/limit price: [PX_MIN, PX_MAX].
// (Array-indexed books cover the whole domain; ticks outside are rejected,
//  exactly like an exchange price band.)
constexpr u32 MAXTICK = 1u << 17;          // 131072 levels per side
constexpr u32 PX_MIN  = 1;
constexpr u32 PX_MAX  = MAXTICK - 2;

enum Side : u8 { BUY = 0, SELL = 1 };
enum Op   : u8 { OP_ADD = 0, OP_CANCEL = 1, OP_REDUCE = 2, OP_REPLACE = 3, OP_MARKET = 4 };
enum Status : u8 { OK = 0, REJECT = 1 };

// Normalised command (what the ITCH decoder produces).
//  ADD     : id, side, px, qty            limit order (GTC), may cross
//  CANCEL  : id                           full delete (ITCH 'D')
//  REDUCE  : id, qty = shares to cancel   partial cancel keeps priority (ITCH 'X')
//  REPLACE : id -> new_id, px, qty        cancel/replace, loses priority (ITCH 'U')
//  MARKET  : id, side, qty                IOC at any price
struct Cmd {
  u64 id; u64 new_id; u32 px; u32 qty; u8 op; u8 side; u16 _pad; u32 _pad2;
};
static_assert(sizeof(Cmd) == 32);

// Fill sink: order-dependent hash of the trade tape (used for differential testing)
struct HashSink {
  u64 h = 0x1234567; u64 fills = 0; u64 volume = 0;
  inline void on_fill(u64 taker, u64 maker, u32 px, u32 qty, u32 maker_left) {
    u64 x = taker * 0x9E3779B97F4A7C15ull + maker * 0xC2B2AE3D27D4EB4Full +
            ((u64)px << 32 | qty) * 0x165667B19E3779F9ull + maker_left;
    h = (((h << 7) | (h >> 57)) ^ x) * 0xFF51AFD7ED558CCDull;
    ++fills; volume += qty;
  }
};

// Resting-state hash accumulator (order-dependent)
struct StateHash {
  u64 h = 0xABCDEF;
  inline void mix(u64 a, u64 b) {
    h = (((h << 11) | (h >> 53)) ^ (a * 0x9E3779B97F4A7C15ull + b)) * 0xC2B2AE3D27D4EB4Full;
  }
};

// ---- timing --------------------------------------------------------------
#if defined(__x86_64__)
static inline u64 tsc_begin() { _mm_lfence(); u64 t = __rdtsc(); _mm_lfence(); return t; }
static inline u64 tsc_end()   { unsigned aux; u64 t = __rdtscp(&aux); _mm_lfence(); return t; }
#elif defined(__aarch64__)
// ARM64 virtual counter: fixed frequency (24 MHz on Apple Silicon, ~41 ns/tick),
// NOT CPU cycles. Convert with tsc_freq() before reporting.
static inline u64 tsc_begin() {
  u64 t; asm volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(t) :: "memory"); return t;
}
static inline u64 tsc_end() {
  u64 t; asm volatile("mrs %0, cntvct_el0\n\tisb" : "=r"(t) :: "memory"); return t;
}
static inline u64 tsc_freq() {
  u64 f; asm volatile("mrs %0, cntfrq_el0" : "=r"(f)); return f;
}
#else
#error "Unsupported architecture for tsc_begin/tsc_end"
#endif

// ---- memory --------------------------------------------------------------
#if defined(__APPLE__)
static inline size_t rss_bytes() {
  mach_task_basic_info_data_t info; mach_msg_type_number_t cnt = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &cnt) != KERN_SUCCESS) return 0;
  return (size_t)info.resident_size;
}
static inline size_t heap_inuse() {
  malloc_statistics_t s; malloc_zone_statistics(nullptr, &s);
  return s.size_in_use;
}
#else
static inline size_t rss_bytes() {
  FILE* f = fopen("/proc/self/statm", "r"); if (!f) return 0;
  unsigned long a, b; if (fscanf(f, "%lu %lu", &a, &b) != 2) b = 0; fclose(f);
  return (size_t)b * 4096;
}
static inline size_t heap_inuse() { struct mallinfo2 m = mallinfo2(); return m.uordblks + m.hblkhd; }
#endif

// Page-aligned zeroed region, THP-hinted and pre-faulted so the hot path never page-faults.
static inline void* alloc_prefault(size_t bytes) {
  size_t a = (bytes + (2u << 20) - 1) & ~((size_t)(2u << 20) - 1);
  void* p = mmap(nullptr, a, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) { perror("mmap"); exit(1); }
#ifdef MADV_HUGEPAGE
  madvise(p, a, MADV_HUGEPAGE);
#endif
  volatile char* c = (volatile char*)p;
  for (size_t i = 0; i < a; i += 4096) c[i] = 0;
  return p;
}
static inline void free_region(void* p, size_t bytes) {
  size_t a = (bytes + (2u << 20) - 1) & ~((size_t)(2u << 20) - 1); munmap(p, a);
}
#define LOB_INLINE inline __attribute__((always_inline))
#define LIKELY(x)   __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
} // namespace lob
