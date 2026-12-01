// book_v3.hpp - STEP 3 (built on V2h = flat layout + blocked hash): branch removal (on top of V2's layout).
//  1. Side-agnostic code: each side keys its levels by "rank" (BUY: px, SELL: mirrored px)
//     so higher rank == better price on BOTH sides. One code path, side is just an array
//     index -> the 50/50 unpredictable buy/sell branch disappears. Crossing test becomes
//     rank_self + rank_best_opp >= MAXTICK-1; price flip is an XOR mask.
//  2. Circular lists with a per-level sentinel node living in the same node array ->
//     unlink/insert have no null checks (4 stores, zero branches).
//  3. Level total qty lives in the sentinel. Bitmap / best-price maintenance is only needed when a level
//     becomes empty / non-empty (~1-2 % of ops). BL=false keeps that as a rarely-taken, perfectly
//     predictable branch (final V3). BL=true makes it unconditional+arithmetic: MEASURED SLOWER
//     (replaces a predictable branch by ~30 always-executed instructions) -> kept as a rejected experiment.
//  4. Match loop: next maker prefetched; min() compiles to cmov.
//  V4 (BookV4) = V3 + software prefetch hooks driven by the (already parsed) command stream.
#pragma once
#include "common.hpp"
#include "hashmap.hpp"

namespace lob {
template <bool BL>
class BookV3T {
public:
  struct alignas(32) Node { u64 id; u32 px; u32 qty; u32 prev; u32 next; u8 side; u8 _p[7]; };
  static_assert(sizeof(Node) == 32);
  static constexpr i32 NONE = -(1 << 30);
  static constexpr u32 TOP = MAXTICK - 1;

  struct Bits {                                       // rank bitmap, branch-free updates
    u64 l0[TickBitmap::W0]; u64 l1[TickBitmap::W1]; u64 l2;
    Bits() { memset(this, 0, sizeof *this); }
    LOB_INLINE void update(u32 i, u64 set_mask, u64 clr_mask) {   // exactly one of masks is 1
      u64& w = l0[i >> 6]; w = (w | (set_mask << (i & 63))) & ~(clr_mask << (i & 63));
      u64& v = l1[i >> 12]; u32 b = (i >> 6) & 63;
      v = (v & ~(1ull << b)) | ((u64)(w != 0) << b);
      u32 c = i >> 12; l2 = (l2 & ~(1ull << c)) | ((u64)(v != 0) << c);
    }
    LOB_INLINE i32 highest() const {                  // NONE when empty, via cmov
      u32 a = 63 - __builtin_clzll(l2 | 1); u32 b = 63 - __builtin_clzll(l1[a] | 1);
      u32 c = 63 - __builtin_clzll(l0[a * 64 + b] | 1);
      i32 r = (i32)(((a * 64 + b) << 6) + c);
      return l2 ? r : NONE;
    }
  };

  explicit BookV3T(size_t max_orders) : cap_((u32)max_orders), ids_(max_orders) {
    sent0_ = cap_ + 1; total_ = sent0_ + 2 * (size_t)MAXTICK;
    nodes_ = (Node*)alloc_prefault(sizeof(Node) * total_);
    for (size_t i = sent0_; i < total_; ++i) { nodes_[i].prev = nodes_[i].next = (u32)i; nodes_[i].id = 0; }
    best_[0] = best_[1] = NONE;
  }
  ~BookV3T() { free_region(nodes_, sizeof(Node) * total_); }
  static const char* name() { return BL ? "v3x-all-branchless (rejected)" : "v3-branch-reduced"; }

  template <class S> Status process(const Cmd& c, S& s) {
    switch (c.op) {
      case OP_ADD:     return add_limit(c.id, c.side, c.px, c.qty, s);
      case OP_CANCEL:  return cancel(c.id);
      case OP_REDUCE:  return reduce(c.id, c.qty);
      case OP_REPLACE: return replace(c.id, c.new_id, c.px, c.qty, s);
      default:         return market(c.id, c.side, c.qty, s);
    }
  }
  template <class S> Status add_limit(u64 id, u8 side, u32 px, u32 qty, S& s) {
    if (UNLIKELY(!id | !qty | (px - PX_MIN > PX_MAX - PX_MIN))) return REJECT;
    u32 rank = px ^ flip(side);
    qty = match(side, id, rank, qty, s);
    return qty ? rest(id, side, rank, qty) : OK;
  }
  template <class S> Status market(u64 id, u8 side, u32 qty, S& s) {
    if (UNLIKELY(!id | !qty)) return REJECT;
    match(side, id, TOP, qty, s);
    return OK;
  }
  Status cancel(u64 id) {
    size_t sl = ids_.find(id); if (UNLIKELY(sl == (size_t)-1)) return REJECT;
    u32 idx = ids_.val(sl); ids_.erase_slot(sl); remove(idx); return OK;
  }
  Status reduce(u64 id, u32 cqty) {
    size_t sl = ids_.find(id); if (UNLIKELY(sl == (size_t)-1 || !cqty)) return REJECT;
    u32 idx = ids_.val(sl); Node& n = nodes_[idx];
    if (cqty >= n.qty) { ids_.erase_slot(sl); remove(idx); }
    else { n.qty -= cqty; nodes_[sent(n.side, n.px)].id -= cqty; }
    return OK;
  }
  template <class S> Status replace(u64 id, u64 nid, u32 px, u32 qty, S& s) {
    if (UNLIKELY(!nid | !qty | (px - PX_MIN > PX_MAX - PX_MIN))) return REJECT;
    size_t sl = ids_.find(id); if (UNLIKELY(sl == (size_t)-1)) return REJECT;
    u32 idx = ids_.val(sl); u8 side = nodes_[idx].side;
    ids_.erase_slot(sl); remove(idx);
    return add_limit(nid, side, px, qty, s);
  }

  size_t live() const { return live_; }
  size_t struct_bytes() const { return sizeof(Node) * total_ + ids_.bytes() + 2 * sizeof(Bits); }
  u32 best_bid() const { return best_[BUY] == NONE ? 0 : (u32)best_[BUY]; }
  u32 best_ask() const { return best_[SELL] == NONE ? 0 : (u32)best_[SELL] ^ TOP; }
  u64 state_hash() const {
    StateHash h;
    for (u32 side = 0; side < 2; ++side)
      for (i32 r = TOP; r >= 1; --r) {
        u32 si = sent(side, r); const Node& S = nodes_[si]; if (S.next == si) continue;
        h.mix((u32)r ^ flip(side), S.id);
        for (u32 i = S.next; i != si; i = nodes_[i].next) h.mix(nodes_[i].id, (u64)nodes_[i].qty << 8 | side);
      }
    return h.h;
  }

protected:
  static LOB_INLINE u32 flip(u32 side) { return TOP & (0u - side); }
  LOB_INLINE u32 sent(u32 side, u32 rank) const { return sent0_ + side * MAXTICK + rank; }
  u32 alloc_node() {
    if (free_) { u32 i = free_; free_ = nodes_[i].next; return i; }
    if (UNLIKELY(top_ == cap_)) return 0;
    return ++top_;
  }
  LOB_INLINE void remove(u32 idx) {
    Node& n = nodes_[idx]; u32 si = sent(n.side, n.px);
    nodes_[n.prev].next = n.next; nodes_[n.next].prev = n.prev;      // no null checks
    Node& S = nodes_[si]; S.id -= n.qty;
    if constexpr (BL) {
      u64 empty = (S.next == si); bm_[n.side].update(n.px, 0, empty); best_[n.side] = bm_[n.side].highest();
    } else {
      if (UNLIKELY(S.next == si)) { bm_[n.side].update(n.px, 0, 1); best_[n.side] = bm_[n.side].highest(); }
    }
    n.next = free_; free_ = idx; --live_;
  }
  Status rest(u64 id, u8 side, u32 rank, u32 qty) {
    u32 idx = alloc_node(); if (UNLIKELY(!idx)) return REJECT;
    if (UNLIKELY(!ids_.insert(id, idx))) { nodes_[idx].next = free_; free_ = idx; return REJECT; }
    u32 si = sent(side, rank); Node& S = nodes_[si]; Node& n = nodes_[idx];
    u32 last = S.prev;
    n.id = id; n.px = rank; n.qty = qty; n.side = side; n.prev = last; n.next = si;
    nodes_[last].next = idx; S.prev = idx; S.id += qty;
    if constexpr (BL) { bm_[side].update(rank, 1, 0); best_[side] = std::max(best_[side], (i32)rank); }
    else if (UNLIKELY(last == si)) { bm_[side].update(rank, 1, 0); best_[side] = std::max(best_[side], (i32)rank); }
    ++live_;
    return OK;
  }
  template <class S> u32 match(u8 side, u64 taker, u32 limit_rank, u32 qty, S& s) {
    const u32 opp = side ^ 1u; const u32 fl = flip(opp);
    while (qty) {
      i32 ro = best_[opp];
      if (ro + (i32)limit_rank < (i32)TOP) break;                    // covers NONE
      u32 si = sent(opp, (u32)ro); Node& L = nodes_[si];
      u32 mi = L.next; const u32 px = (u32)ro ^ fl;
      do {
        Node& m = nodes_[mi]; u32 nxt = m.next;
        __builtin_prefetch(&nodes_[nxt]);
        u32 f = std::min(qty, m.qty);
        qty -= f; m.qty -= f; L.id -= f;
        s.on_fill(taker, m.id, px, f, m.qty);
        if (!m.qty) {
          L.next = nxt; nodes_[nxt].prev = si;
          ids_.erase_slot(ids_.find(m.id));
          m.next = free_; free_ = mi; --live_; mi = nxt;
        }
      } while (qty && mi != si);
      if (mi == si) { bm_[opp].update((u32)ro, 0, 1); best_[opp] = bm_[opp].highest(); }
    }
    return qty;
  }

  u32 cap_, sent0_; size_t total_; u32 top_ = 0, free_ = 0; size_t live_ = 0;
  i32 best_[2]; Node* nodes_; Bits bm_[2]; FlatIdMap<true> ids_;
};
using BookV3 = BookV3T<false>;
using BookV3BL = BookV3T<true>;

// V4: V3 + software prefetch. In a real handler the packet is parsed first (many messages per packet),
// so the next messages' keys are known ~100s of ns before they are processed. Two-stage pipeline:
//   stage 1 (distance 2D): prefetch the id-hash slot (cancel/reduce/replace) or the level sentinel (add)
//   stage 2 (distance  D): hash slot now cached -> read node index, prefetch the node itself
class BookV4 : public BookV3T<false> {
public:
  using BookV3T<false>::BookV3T;
  static const char* name() { return "v4-prefetch"; }
  static constexpr int D = 8;
  LOB_INLINE void prefetch1(const Cmd& c) const {
    if (c.op == OP_ADD) __builtin_prefetch(&nodes_[sent(c.side, c.px ^ flip(c.side))]);
    else if (c.op != OP_MARKET) __builtin_prefetch(ids_.slot_ptr(c.id));
  }
  LOB_INLINE void prefetch2(const Cmd& c) const {
    if (c.op == OP_CANCEL || c.op == OP_REDUCE || c.op == OP_REPLACE) {
      size_t sl = ids_.find(c.id); if (sl != (size_t)-1) __builtin_prefetch(&nodes_[ids_.val(sl)]);
    }
  }
};
} // namespace lob
