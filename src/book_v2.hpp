// book_v2.hpp - STEP 2: cache-friendly layout.
//   * price levels: dense array indexed by tick (no tree walk), 16 B/level, per side
//   * best price: cached + 3-level bitmap (ctz/clz) when a level empties
//   * orders: 32 B nodes (2 per cache line) in one contiguous pool, 32-bit index links
//   * id lookup: flat open-addressing hash (16 B slots) instead of node-based unordered_map
//   * everything pre-faulted & THP-hinted, zero allocation on the hot path
#pragma once
#include "common.hpp"
#include "hashmap.hpp"

namespace lob {
template <bool H>
class BookV2T {
public:
  struct alignas(32) Node { u64 id; u32 px; u32 qty; u32 prev; u32 next; u8 side; u8 _p[7]; };
  struct Level { u32 head, tail; u64 qty; };
  static_assert(sizeof(Node) == 32 && sizeof(Level) == 16);

  explicit BookV2T(size_t max_orders) : cap_((u32)max_orders), ids_(max_orders) {
    nodes_ = (Node*)alloc_prefault(sizeof(Node) * ((size_t)cap_ + 1));
    lv_[0] = (Level*)alloc_prefault(sizeof(Level) * MAXTICK);
    lv_[1] = (Level*)alloc_prefault(sizeof(Level) * MAXTICK);
    bm_[0] = new TickBitmap; bm_[1] = new TickBitmap;
  }
  ~BookV2T() {
    free_region(nodes_, sizeof(Node) * ((size_t)cap_ + 1));
    free_region(lv_[0], sizeof(Level) * MAXTICK); free_region(lv_[1], sizeof(Level) * MAXTICK);
    delete bm_[0]; delete bm_[1];
  }
  static const char* name() { return H ? "v2h-blocked-hash" : "v2-flat-layout"; }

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
    if (!id || !qty || px < PX_MIN || px > PX_MAX) return REJECT;
    qty = match(side, id, px, qty, s);
    return qty ? rest(id, side, px, qty) : OK;
  }
  template <class S> Status market(u64 id, u8 side, u32 qty, S& s) {
    if (!id || !qty) return REJECT;
    match(side, id, side == BUY ? PX_MAX : PX_MIN, qty, s);
    return OK;
  }
  Status cancel(u64 id) {
    size_t sl = ids_.find(id); if (sl == (size_t)-1) return REJECT;
    u32 idx = ids_.val(sl); ids_.erase_slot(sl); remove(idx); return OK;
  }
  Status reduce(u64 id, u32 cqty) {
    size_t sl = ids_.find(id); if (sl == (size_t)-1 || !cqty) return REJECT;
    u32 idx = ids_.val(sl); Node& n = nodes_[idx];
    if (cqty >= n.qty) { ids_.erase_slot(sl); remove(idx); }
    else { n.qty -= cqty; lv_[n.side][n.px].qty -= cqty; }
    return OK;
  }
  template <class S> Status replace(u64 id, u64 nid, u32 px, u32 qty, S& s) {
    if (!nid || !qty || px < PX_MIN || px > PX_MAX) return REJECT;
    size_t sl = ids_.find(id); if (sl == (size_t)-1) return REJECT;
    u32 idx = ids_.val(sl); u8 side = nodes_[idx].side;
    ids_.erase_slot(sl); remove(idx);
    return add_limit(nid, side, px, qty, s);
  }

  size_t live() const { return live_; }
  size_t struct_bytes() const { return sizeof(Node) * ((size_t)cap_ + 1) + 2 * sizeof(Level) * MAXTICK + ids_.bytes() + 2 * sizeof(TickBitmap); }
  u32 best_bid() const { return bm_[BUY]->any() ? bm_[BUY]->highest() : 0; }
  u32 best_ask() const { return bm_[SELL]->any() ? bm_[SELL]->lowest() : 0; }
  u64 state_hash() const {
    StateHash h;
    for (u32 side = 0; side < 2; ++side) {
      const TickBitmap& bm = *bm_[side];
      u32 px = bm.any() ? (side == BUY ? bm.highest() : bm.lowest()) : 0;
      (void)px;
      // walk levels best->worst by scanning ticks (test/diagnostic path only)
      if (side == BUY) { for (i32 p = MAXTICK - 1; p >= 1; --p) dump(h, side, p); }
      else             { for (u32 p = 1; p < MAXTICK; ++p) dump(h, side, p); }
    }
    return h.h;
  }

private:
  void dump(StateHash& h, u32 side, u32 p) const {
    const Level& L = lv_[side][p]; if (!L.head) return;
    h.mix(p, L.qty);
    for (u32 i = L.head; i; i = nodes_[i].next) h.mix(nodes_[i].id, (u64)nodes_[i].qty << 8 | side);
  }
  u32 alloc_node() {
    if (free_) { u32 i = free_; free_ = nodes_[i].next; return i; }
    if (top_ == cap_) return 0;
    return ++top_;                       // index 0 reserved as "null"
  }
  // unlink node idx from its level, free it, maintain bitmap + cached best
  void remove(u32 idx) {
    Node& n = nodes_[idx]; Level& L = lv_[n.side][n.px];
    L.qty -= n.qty;
    if (n.prev) nodes_[n.prev].next = n.next; else L.head = n.next;
    if (n.next) nodes_[n.next].prev = n.prev; else L.tail = n.prev;
    if (!L.head) level_emptied(n.side, n.px);
    n.next = free_; free_ = idx; --live_;
  }
  void level_emptied(u32 side, u32 px) {
    TickBitmap& bm = *bm_[side]; bm.clear(px);
    if (side == BUY) { if (px == best_bid_) best_bid_ = bm.any() ? bm.highest() : 0; }
    else             { if (px == best_ask_) best_ask_ = bm.any() ? bm.lowest() : MAXTICK; }
  }
  Status rest(u64 id, u8 side, u32 px, u32 qty) {
    u32 idx = alloc_node(); if (!idx) return REJECT;
    if (!ids_.insert(id, idx)) { nodes_[idx].next = free_; free_ = idx; return REJECT; }
    Node& n = nodes_[idx]; Level& L = lv_[side][px];
    n.id = id; n.px = px; n.qty = qty; n.side = side; n.next = 0; n.prev = L.tail;
    if (L.tail) nodes_[L.tail].next = idx;
    else {                                           // level becomes non-empty
      L.head = idx; bm_[side]->set(px);
      if (side == BUY) { if (px > best_bid_) best_bid_ = px; }
      else             { if (px < best_ask_) best_ask_ = px; }
    }
    L.tail = idx; L.qty += qty; ++live_;
    return OK;
  }
  template <class S> u32 match(u8 side, u64 taker, u32 limit, u32 qty, S& s) {
    const u32 opp = side ^ 1;
    while (qty) {
      u32 bp = (side == BUY) ? best_ask_ : best_bid_;
      if (side == BUY ? bp > limit : bp < limit) break;   // also covers empty (sentinels)
      Level& L = lv_[opp][bp];
      while (qty && L.head) {
        u32 mi = L.head; Node& m = nodes_[mi];
        u32 f = std::min(qty, m.qty);
        qty -= f; m.qty -= f; L.qty -= f;
        s.on_fill(taker, m.id, bp, f, m.qty);
        if (!m.qty) {
          L.head = m.next; if (L.head) nodes_[L.head].prev = 0; else L.tail = 0;
          size_t sl = ids_.find(m.id); ids_.erase_slot(sl);
          m.next = free_; free_ = mi; --live_;
        }
      }
      if (!L.head) level_emptied(opp, bp);
    }
    return qty;
  }

  u32 cap_; u32 top_ = 0, free_ = 0; size_t live_ = 0;
  u32 best_bid_ = 0, best_ask_ = MAXTICK;
  Node* nodes_; Level* lv_[2]; TickBitmap* bm_[2]; FlatIdMap<H> ids_;
};
using BookV2 = BookV2T<false>;
using BookV2H = BookV2T<true>;
} // namespace lob
