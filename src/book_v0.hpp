// book_v0.hpp - BASELINE as specified:
//   * price levels in a sorted structure (std::map)
//   * orders in intrusive doubly-linked lists (price-time priority)
//   * hash map id -> Order* (std::unordered_map) for O(1) cancel
//   * new/delete per order (no pooling, pointer-based, no layout work)
#pragma once
#include "common.hpp"
#include <map>
#include <functional>
#include <unordered_map>

namespace lob {
class BookV0 {
public:
  struct Level;
  struct Order { u64 id; Order *prev, *next; Level* lvl; u32 qty; u32 px; u8 side; };
  struct Level { Order *head = nullptr, *tail = nullptr; u64 qty = 0; u32 px = 0; };

  explicit BookV0(size_t max_orders) { ids_.reserve(max_orders * 2); }
  ~BookV0() { for (auto& kv : ids_) delete kv.second; }
  static const char* name() { return "v0-baseline"; }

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
    Order* o = it->second; ids_.erase(it); unlink(o); delete o; return OK;
  }
  Status reduce(u64 id, u32 cqty) {
    auto it = ids_.find(id); if (it == ids_.end() || !cqty) return REJECT;
    Order* o = it->second;
    if (cqty >= o->qty) { ids_.erase(it); unlink(o); delete o; }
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
          ids_.erase(m->id); delete m;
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
    Level& L = side == BUY ? level_for(bids_, px) : level_for(asks_, px);
    Order* o = new Order{id, L.tail, nullptr, &L, qty, px, side};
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
  std::map<u32, Level, std::greater<u32>> bids_;
  std::map<u32, Level> asks_;
  std::unordered_map<u64, Order*> ids_;
};
} // namespace lob
