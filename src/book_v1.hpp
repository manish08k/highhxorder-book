// book_v1_pmr.hpp - REJECTED first attempt at step 1 (std::pmr pool): measured SLOWER than baseline.  Same algorithms/structures as V0, but:
//   * Orders come from a pre-faulted slab with an intrusive free list (no malloc/free)
//   * std::map / std::unordered_map nodes come from a pre-sized pmr pool resource
//   * hash buckets are reserved up-front (no rehash spikes)
#pragma once
#include "common.hpp"
#include <map>
#include <functional>
#include <unordered_map>
#include <vector>

namespace lob {
// ---- O(1) fixed-size node pool: bump-allocated 1 MB pre-faulted slabs + LIFO intrusive free list.
// Single-threaded by design (one book == one thread). n>1 requests (hash bucket array) go to operator new.
struct NodeArena {
  struct Pool { size_t sz = 0; void* free = nullptr; char *cur = nullptr, *end = nullptr; };
  Pool pools[4]; std::vector<void*> slabs;
  ~NodeArena() { for (void* p : slabs) ::free(p); }
  Pool& pool_for(size_t sz) { for (Pool& p : pools) { if (p.sz == sz) return p; if (!p.sz) { p.sz = sz; return p; } } abort(); }
  void* grab(Pool& p) {
    if (LIKELY(p.free)) { void* r = p.free; p.free = *(void**)r; return r; }
    size_t step = (p.sz + 15) & ~size_t(15);
    if (UNLIKELY(p.cur == nullptr || (size_t)(p.end - p.cur) < step)) {
      const size_t SLAB = 1 << 20; char* m = (char*)aligned_alloc(64, SLAB); memset(m, 0, SLAB);   // pre-fault
      slabs.push_back(m); p.cur = m; p.end = m + SLAB;
    }
    void* r = p.cur; p.cur += step; return r;
  }
};
template <class T> struct PoolAlloc {
  using value_type = T; NodeArena* a;
  explicit PoolAlloc(NodeArena* x) : a(x) {}
  template <class U> PoolAlloc(const PoolAlloc<U>& o) : a(o.a) {}
  T* allocate(size_t n) { if (n != 1) return (T*)::operator new(n * sizeof(T)); return (T*)a->grab(a->pool_for(sizeof(T))); }
  void deallocate(T* p, size_t n) { if (n != 1) { ::operator delete(p); return; } NodeArena::Pool& pl = a->pool_for(sizeof(T)); *(void**)p = pl.free; pl.free = p; }
  template <class U> bool operator==(const PoolAlloc<U>& o) const { return a == o.a; }
  template <class U> bool operator!=(const PoolAlloc<U>& o) const { return a != o.a; }
};
class BookV1 {
public:
  struct Level;
  struct Order { u64 id; Order *prev, *next; Level* lvl; u32 qty; u32 px; u8 side; };
  struct Level { Order *head = nullptr, *tail = nullptr; u64 qty = 0; u32 px = 0; };

  explicit BookV1(size_t max_orders)
      : cap_(max_orders), bids_(std::greater<u32>{}, PoolAlloc<std::pair<const u32, Level>>(&arena_)),
        asks_(std::less<u32>{}, PoolAlloc<std::pair<const u32, Level>>(&arena_)),
        ids_(0, std::hash<u64>{}, std::equal_to<u64>{}, PoolAlloc<std::pair<const u64, Order*>>(&arena_)) {
    slab_ = (Order*)alloc_prefault(sizeof(Order) * cap_);
    ids_.reserve(max_orders * 2);
  }
  ~BookV1() { free_region(slab_, sizeof(Order) * cap_); }
  static const char* name() { return "v1-pool-alloc"; }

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
    qty = sweep(side, id, px, qty, s, true);
    if (!qty) return OK;
    return rest(id, side, px, qty);
  }
  template <class S> Status market(u64 id, u8 side, u32 qty, S& s) {
    if (!id || !qty) return REJECT;
    sweep(side, id, 0, qty, s, false);
    return OK;
  }
  Status cancel(u64 id) {
    auto it = ids_.find(id); if (it == ids_.end()) return REJECT;
    Order* o = it->second; ids_.erase(it); unlink(o); free_order(o); return OK;
  }
  Status reduce(u64 id, u32 cqty) {
    auto it = ids_.find(id); if (it == ids_.end() || !cqty) return REJECT;
    Order* o = it->second;
    if (cqty >= o->qty) { ids_.erase(it); unlink(o); free_order(o); }
    else { o->qty -= cqty; o->lvl->qty -= cqty; }
    return OK;
  }
  template <class S> Status replace(u64 id, u64 nid, u32 px, u32 qty, S& s) {
    if (!nid || !qty || px < PX_MIN || px > PX_MAX) return REJECT;
    auto it = ids_.find(id); if (it == ids_.end()) return REJECT;
    u8 side = it->second->side; cancel(id);
    return add_limit(nid, side, px, qty, s);
  }

  size_t live() const { return ids_.size(); }
  const Order* find(u64 id) const { auto it = ids_.find(id); return it == ids_.end() ? nullptr : it->second; }
  u32 best_bid() const { return bids_.empty() ? 0 : bids_.begin()->first; }
  u32 best_ask() const { return asks_.empty() ? 0 : asks_.begin()->first; }
  u64 state_hash() const {
    StateHash h;
    for (auto& kv : bids_) dump(h, kv.second);
    for (auto& kv : asks_) dump(h, kv.second);
    return h.h;
  }

private:
  static void dump(StateHash& h, const Level& L) {
    h.mix(L.px, L.qty);
    for (Order* o = L.head; o; o = o->next) h.mix(o->id, (u64)o->qty << 8 | o->side);
  }
  template <class M, class S>
  u32 sweep_map(M& opp, bool buy, u64 taker, u32 limit, u32 qty, S& s, bool limited) {
    while (qty && !opp.empty()) {
      auto it = opp.begin(); Level& L = it->second;
      if (limited && (buy ? L.px > limit : L.px < limit)) break;
      while (qty && L.head) {
        Order* m = L.head;
        u32 f = std::min(qty, m->qty);
        qty -= f; m->qty -= f; L.qty -= f;
        s.on_fill(taker, m->id, L.px, f, m->qty);
        if (!m->qty) {
          L.head = m->next; if (L.head) L.head->prev = nullptr; else L.tail = nullptr;
          ids_.erase(m->id); free_order(m);
        }
      }
      if (!L.head) opp.erase(it);
    }
    return qty;
  }
  template <class S> u32 sweep(u8 side, u64 id, u32 limit, u32 qty, S& s, bool limited) {
    return side == BUY ? sweep_map(asks_, true, id, limit, qty, s, limited)
                       : sweep_map(bids_, false, id, limit, qty, s, limited);
  }
  template <class M> Level& level_for(M& m, u32 px) {
    auto it = m.try_emplace(px).first; it->second.px = px; return it->second;
  }
  Status rest(u64 id, u8 side, u32 px, u32 qty) {
    auto ins = ids_.try_emplace(id, nullptr);
    if (!ins.second) return REJECT;                       // duplicate id
    Order* o = alloc_order();
    if (!o) { ids_.erase(ins.first); return REJECT; }
    Level& L = side == BUY ? level_for(bids_, px) : level_for(asks_, px);
    *o = Order{id, L.tail, nullptr, &L, qty, px, side};
    if (L.tail) L.tail->next = o; else L.head = o;
    L.tail = o; L.qty += qty; ins.first->second = o;
    return OK;
  }
  void unlink(Order* o) {
    Level& L = *o->lvl; L.qty -= o->qty;
    if (o->prev) o->prev->next = o->next; else L.head = o->next;
    if (o->next) o->next->prev = o->prev; else L.tail = o->prev;
    if (!L.head) { if (o->side == BUY) bids_.erase(o->px); else asks_.erase(o->px); }
  }
  Order* alloc_order() {
    if (free_) { Order* o = free_; free_ = o->next; return o; }
    if (top_ == cap_) return nullptr;                  // capacity exhausted -> reject
    return &slab_[top_++];
  }
  void free_order(Order* o) { o->next = free_; free_ = o; }

  size_t cap_; size_t top_ = 0; Order* slab_ = nullptr; Order* free_ = nullptr;
  NodeArena arena_;                                    // declared before the containers that use it
  std::map<u32, Level, std::greater<u32>, PoolAlloc<std::pair<const u32, Level>>> bids_;
  std::map<u32, Level, std::less<u32>, PoolAlloc<std::pair<const u32, Level>>> asks_;
  std::unordered_map<u64, Order*, std::hash<u64>, std::equal_to<u64>, PoolAlloc<std::pair<const u64, Order*>>> ids_;
};
} // namespace lob
