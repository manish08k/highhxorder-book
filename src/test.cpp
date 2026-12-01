// test.cpp - (1) hand-written price-time-priority tests, (2) differential fuzz of every
// engine against a brute-force reference book (independent, O(n) per op, obviously correct).
#include "book_v0.hpp"
#include <unordered_map>
#include "book_v1.hpp"
#include "book_v1_pmr.hpp"
#include "book_v2.hpp"
#include "book_v3.hpp"
#include <vector>
#include <tuple>
using namespace lob;

struct RefBook {
  struct O { u64 id, seq; u32 px, qty; u8 side; };
  std::vector<O> v; u64 seq = 0;
  template <class S> Status add_limit(u64 id, u8 side, u32 px, u32 qty, S& s) {
    if (!id || !qty || px < PX_MIN || px > PX_MAX) return REJECT;
    qty = sweep(side, id, px, qty, s, true);
    if (!qty) return OK;
    for (auto& o : v) if (o.id == id) return REJECT;
    v.push_back({id, seq++, px, qty, side}); return OK;
  }
  template <class S> Status market(u64 id, u8 side, u32 qty, S& s) { if (!id || !qty) return REJECT; sweep(side, id, 0, qty, s, false); return OK; }
  template <class S> u32 sweep(u8 side, u64 taker, u32 limit, u32 qty, S& s, bool lim) {
    while (qty) {
      int b = -1;
      for (int i = 0; i < (int)v.size(); ++i) { if (v[i].side == side) continue;
        if (b < 0) { b = i; continue; }
        bool better = side == BUY ? v[i].px < v[b].px : v[i].px > v[b].px;
        if (better || (v[i].px == v[b].px && v[i].seq < v[b].seq)) b = i; }
      if (b < 0) break;
      if (lim && (side == BUY ? v[b].px > limit : v[b].px < limit)) break;
      u32 f = std::min(qty, v[b].qty); qty -= f; v[b].qty -= f;
      s.on_fill(taker, v[b].id, v[b].px, f, v[b].qty);
      if (!v[b].qty) v.erase(v.begin() + b);
    }
    return qty;
  }
  int idx(u64 id) { for (int i = 0; i < (int)v.size(); ++i) if (v[i].id == id) return i; return -1; }
  Status cancel(u64 id) { int i = idx(id); if (i < 0) return REJECT; v.erase(v.begin() + i); return OK; }
  Status reduce(u64 id, u32 c) { int i = idx(id); if (i < 0 || !c) return REJECT; if (c >= v[i].qty) v.erase(v.begin() + i); else v[i].qty -= c; return OK; }
  template <class S> Status replace(u64 id, u64 nid, u32 px, u32 qty, S& s) {
    if (!nid || !qty || px < PX_MIN || px > PX_MAX) return REJECT;
    int i = idx(id); if (i < 0) return REJECT;
    u8 side = v[i].side; v.erase(v.begin() + i); return add_limit(nid, side, px, qty, s); }
  template <class S> Status process(const Cmd& c, S& s) {
    switch (c.op) { case OP_ADD: return add_limit(c.id, c.side, c.px, c.qty, s); case OP_CANCEL: return cancel(c.id);
      case OP_REDUCE: return reduce(c.id, c.qty); case OP_REPLACE: return replace(c.id, c.new_id, c.px, c.qty, s);
      default: return market(c.id, c.side, c.qty, s); } }
  size_t live() const { return v.size(); }
  u32 best_bid() const { u32 b = 0; for (auto& o : v) if (o.side == BUY) b = std::max(b, o.px); return b; }
  u32 best_ask() const { u32 b = 0; for (auto& o : v) if (o.side == SELL && (!b || o.px < b)) b = o.px; return b; }
  u64 state_hash() const {
    StateHash h;
    for (u32 side = 0; side < 2; ++side) {
      std::vector<O> s; for (auto& o : v) if (o.side == side) s.push_back(o);
      std::sort(s.begin(), s.end(), [&](const O& a, const O& b) { if (a.px != b.px) return side == BUY ? a.px > b.px : a.px < b.px; return a.seq < b.seq; });
      for (size_t i = 0; i < s.size();) { size_t j = i; u64 q = 0; while (j < s.size() && s[j].px == s[i].px) q += s[j++].qty;
        h.mix(s[i].px, q); for (size_t k = i; k < j; ++k) h.mix(s[k].id, (u64)s[k].qty << 8 | side); i = j; }
    }
    return h.h;
  }
};

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

struct Rec { std::vector<std::tuple<u64, u64, u32, u32>> f; // taker, maker, px, qty
  void on_fill(u64 t, u64 m, u32 px, u32 q, u32) { f.emplace_back(t, m, px, q); } };

template <class B> void unit(B& b) {
  Rec r; using T = std::tuple<u64, u64, u32, u32>;
  // FIFO within a level, best price first, trade at maker price
  b.add_limit(1, SELL, 100, 100, r); b.add_limit(2, SELL, 100, 100, r); b.add_limit(3, SELL, 100, 100, r); b.add_limit(4, SELL, 99, 100, r);
  b.market(10, BUY, 250, r);
  CHECK((r.f == std::vector<T>{T{10, 4, 99, 100}, T{10, 1, 100, 100}, T{10, 2, 100, 50}})); r.f.clear();
  CHECK(b.live() == 2 && b.best_ask() == 100);
  // reduce keeps priority (2 has 50 left, 3 has 100)
  b.reduce(2, 20); b.market(11, BUY, 40, r);
  CHECK((r.f == std::vector<T>{T{11, 2, 100, 30}, T{11, 3, 100, 10}})); r.f.clear();
  // replace loses priority: 3 (90 left) replaced -> new id 5 queued behind a new order 6
  b.add_limit(6, SELL, 100, 100, r); b.replace(3, 5, 100, 50, r);
  b.market(12, BUY, 120, r);
  CHECK((r.f == std::vector<T>{T{12, 6, 100, 100}, T{12, 5, 100, 20}})); r.f.clear();
  // price improvement + rest of unfilled remainder, then cross from other side
  b.add_limit(20, BUY, 105, 100, r);   // hits ask 5 (30 left) at 100, rests 70 @105
  CHECK((r.f == std::vector<T>{T{20, 5, 100, 30}})); r.f.clear();
  CHECK(b.best_bid() == 105 && b.best_ask() == 0 && b.live() == 1);
  b.add_limit(21, SELL, 106, 10, r); CHECK(r.f.empty() && b.best_ask() == 106);
  b.add_limit(22, SELL, 104, 100, r);  // sells into bid 105 at 105, 70 filled, 30 rests @104
  CHECK((r.f == std::vector<T>{T{22, 20, 105, 70}})); r.f.clear();
  CHECK(b.best_bid() == 0 && b.best_ask() == 104);
  CHECK(b.cancel(22) == OK && b.cancel(22) == REJECT && b.cancel(999) == REJECT);
  CHECK(b.add_limit(0, BUY, 5, 5, r) == REJECT && b.add_limit(30, BUY, 0, 5, r) == REJECT && b.add_limit(30, BUY, MAXTICK, 5, r) == REJECT);
  b.market(40, SELL, 1000, r); CHECK(b.live() == 1);   // empty bid side: IOC remainder discarded
}

template <class B> void run_unit() { B b(1 << 12); printf("unit  %-16s", B::name()); int f0 = fails; unit(b); printf("%s\n", fails == f0 ? "ok" : "FAILED"); }

struct Rng { u64 s; u64 n() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; } };

template <bool BL> void hash_stress(const char* nm) {
  const size_t N = 20000; int f0 = fails;
  for (int pat = 0; pat < 5; ++pat) {
    FlatIdMap<BL> m(N); std::unordered_map<u64, u32> ref; Rng R{0xDEADBEEFull + pat}; std::vector<u64> live; u64 seq = 1;
    for (int i = 0; i < 400000; ++i) {
      bool ins = live.size() < N / 2 || (R.n() % 100 < 50 && live.size() < N);
      if (ins) { u64 k = pat == 0 ? seq++ : pat == 1 ? (seq++ << 12) : pat == 2 ? (R.n() | 1) : pat == 3 ? (seq++ << 40) | 1 : (seq++ * 8) + 3;
                 bool a = m.insert(k, (u32)i), b = ref.emplace(k, (u32)i).second; CHECK(a == b); if (b) live.push_back(k); }
      else { size_t j = R.n() % live.size(); u64 k = live[j]; size_t sl = m.find(k); CHECK(sl != (size_t)-1 && m.val(sl) == ref[k]);
             m.erase_slot(sl); ref.erase(k); live[j] = live.back(); live.pop_back(); CHECK(m.find(k) == (size_t)-1); }
    }
    for (u64 k : live) { size_t sl = m.find(k); CHECK(sl != (size_t)-1 && m.val(sl) == ref[k]); }
  }
  printf("hash  %-16s%s\n", nm, fails == f0 ? "ok" : "FAILED");
}

int main() {
  hash_stress<false>("fibonacci"); hash_stress<true>("blocked");
  run_unit<BookV0>(); run_unit<BookV1>(); run_unit<BookV2>(); run_unit<BookV2H>(); run_unit<BookV3>(); run_unit<BookV4>(); run_unit<BookV3BL>(); run_unit<BookV1Pmr>();
  struct Cfg { u32 lo, hi; int ops; u32 pa; bool split; };
  Cfg cfgs[] = {{48, 52, 40000, 44, false}, {40, 80, 60000, 44, false}, {1, PX_MAX, 20000, 44, false}, {PX_MAX - 6, PX_MAX, 20000, 44, false},
                {1, 6, 20000, 44, false}, {1000, 1400, 80000, 44, false},
                {1000, 3000, 40000, 62, true}, {1, PX_MAX, 40000, 70, true}};   // deep books: thousands of live orders
  long total = 0;
  for (int ci = 0; ci < 8; ++ci) for (int seed = 1; seed <= 3; ++seed) {
    Rng R{0x9E3779B97F4A7C15ull * (ci * 8 + seed)};
    RefBook ref; BookV0 b0(1 << 16); BookV1 b1(1 << 16); BookV2 b2(1 << 16); BookV3 b3(1 << 16); BookV4 b4(1 << 16); BookV3BL b5(1 << 16); BookV1Pmr b6(1 << 16); BookV2H b7(1 << 16);
    HashSink sr, s0, s1, s2, s3, s4, s5, s6, s7; std::vector<u64> ids; u64 nid = 1; int bad = 0;
    for (int i = 0; i < cfgs[ci].ops && !bad; ++i) {
      Cmd c{}; u32 r = R.n() % 100; u32 span = cfgs[ci].hi - cfgs[ci].lo + 1;
      c.px = cfgs[ci].lo + R.n() % span; c.qty = 1 + R.n() % 50; c.side = R.n() & 1;
      if (cfgs[ci].split && R.n() % 50) { u32 mid = (cfgs[ci].lo + cfgs[ci].hi) / 2; u32 h = (cfgs[ci].hi - cfgs[ci].lo) / 2;
        c.px = c.side == BUY ? mid - 1 - R.n() % h : mid + R.n() % h; if (c.px < 1) c.px = 1; if (c.px > PX_MAX) c.px = PX_MAX; }
      if (!(R.n() % 200)) { c.px = (R.n() & 1) ? 0 : MAXTICK + R.n() % 3; }            // out-of-band price
      if (!(R.n() % 300)) c.qty = 0;
      u64 tgt = ids.empty() || !(R.n() % 15) ? 5000000 + R.n() % 100 : ids[R.n() % ids.size()];   // sometimes unknown
      u32 r2 = R.n() % 100;
      if (r < cfgs[ci].pa) { c.op = OP_ADD; c.id = nid++; ids.push_back(c.id); }
      else if (r2 < 55) { c.op = OP_CANCEL; c.id = tgt; }
      else if (r2 < 70) { c.op = OP_REDUCE; c.id = tgt; }
      else if (r2 < 92) { c.op = OP_REPLACE; c.id = tgt; c.new_id = nid++; ids.push_back(c.new_id); }
      else { c.op = OP_MARKET; c.id = nid++; c.qty *= 3; }
      Status a = ref.process(c, sr), x0 = b0.process(c, s0), x1 = b1.process(c, s1), x2 = b2.process(c, s2), x3 = b3.process(c, s3), x4 = b4.process(c, s4), x5 = b5.process(c, s5), x6 = b6.process(c, s6), x7 = b7.process(c, s7);
      bool ok = a == x0 && a == x1 && a == x2 && a == x3 && a == x4 && a == x5 && a == x6 && a == x7 && sr.h == s7.h && ref.live() == b7.live() &&
                sr.h == s0.h && sr.h == s1.h && sr.h == s2.h && sr.h == s3.h && sr.h == s4.h && sr.h == s5.h && sr.h == s6.h &&
                ref.live() == b0.live() && ref.live() == b1.live() && ref.live() == b2.live() && ref.live() == b3.live() && ref.live() == b4.live() && ref.live() == b5.live() && ref.live() == b6.live();
      if (ok && (i % 3001 == 0 || i + 1 == cfgs[ci].ops)) {
        u64 h = ref.state_hash();
        ok = h == b0.state_hash() && h == b1.state_hash() && h == b2.state_hash() && h == b3.state_hash() && h == b4.state_hash() && h == b5.state_hash() && h == b6.state_hash() && h == b7.state_hash() && ref.best_bid() == b7.best_bid() && ref.best_ask() == b7.best_ask() &&
             ref.best_bid() == b0.best_bid() && ref.best_bid() == b1.best_bid() && ref.best_bid() == b2.best_bid() && ref.best_bid() == b3.best_bid() &&
             ref.best_ask() == b0.best_ask() && ref.best_ask() == b1.best_ask() && ref.best_ask() == b2.best_ask() && ref.best_ask() == b3.best_ask() && ref.best_ask() == b4.best_ask() && ref.best_ask() == b5.best_ask() && ref.best_ask() == b6.best_ask() &&
             ref.best_bid() == b4.best_bid() && ref.best_bid() == b5.best_bid() && ref.best_bid() == b6.best_bid();
      }
      if (ok && ref.best_bid() && ref.best_ask() && ref.best_bid() >= ref.best_ask()) ok = false;   // book never crossed
      if (!ok) { printf("  MISMATCH cfg=%d seed=%d op#%d type=%d id=%llu\n", ci, seed, i, c.op, (unsigned long long)c.id); ++fails; bad = 1; }
      ++total;
    }
    printf("fuzz  cfg%d seed%d  live=%zu fills=%llu %s\n", ci, seed, ref.live(), (unsigned long long)sr.fills, bad ? "FAILED" : "ok");
  }
  printf("%ld fuzzed ops x 8 engine variants; %s\n", total, fails ? "FAILURES" : "ALL PASSED");
  return fails != 0;
}
