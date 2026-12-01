// gen.cpp - synthetic ITCH-style order-flow generator.
// A reference book (V0) runs alongside so that cancels/reduces/replaces target orders that are
// really live (except ~1% deliberately stale cancels, as race conditions in real flow).
// Flow model: reference price random walk; passive orders at exponential distance from it
// (90% near touch / 10% deep tail); 4% marketable limits; cancels biased to young orders.
#include "book_v0.hpp"
#include "itch.hpp"
#include <cmath>
#include <vector>
using namespace lob;
struct Rng { u64 s; u64 next() { u64 z = (s += 0x9E3779B97F4A7C15ull); z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; return z ^ (z >> 31); }
  double u() { return (next() >> 11) * (1.0 / 9007199254740992.0); }
  double expo(double mean) { return -mean * std::log(1.0 - u()); } };

int main(int argc, char** argv) {
  size_t N = argc > 1 ? strtoull(argv[1], 0, 10) : 5000000;
  size_t target = argc > 2 ? strtoull(argv[2], 0, 10) : 400000;
  const char* out = argc > 3 ? argv[3] : "feed.itch";
  Rng R{argc > 4 ? strtoull(argv[4], 0, 10) : 42};
  BookV0 oracle(target * 2); HashSink sink;
  std::vector<u8> buf; buf.resize(N * 40 + 64); size_t off = 0;
  u64 ts = 34200ull * 1000000000ull, next_id = 1000000; double ref = 60000; std::vector<u64> cand; cand.reserve(N);
  size_t cnt[5] = {0}, stale = 0, msgs = 0;
  off += itch::enc_sys(&buf[off], ts, 'Q'); ++msgs;                       // "start of market hours"
  auto clampt = [](double p) { return (u32)std::min<double>(std::max<double>(p, 200), MAXTICK - 200); };
  auto qty100 = [&](u32 m) { return 100u * (1 + (u32)(R.next() % m)); };
  auto anchor = [&]() { u32 b = oracle.best_bid(), a = oracle.best_ask(); return (b && a) ? (double)((b + a) / 2) : ref; };
  auto passive_px = [&](u8 side) { double d = 1 + std::floor(R.u() < 0.9 ? R.expo(12) : R.expo(200)); double m = anchor();
                                   return clampt(side == BUY ? m - d : m + d); };
  auto pick = [&]() -> long {
    for (int t = 0; t < 12 && !cand.empty(); ++t) {
      size_t n = cand.size(), i = R.u() < 0.7 ? n - 1 - std::min<size_t>(n - 1, (size_t)R.expo(1500)) : R.next() % n;
      if (oracle.find(cand[i])) return (long)i;
      cand[i] = cand.back(); cand.pop_back();
    }
    return -1;
  };
  auto drop = [&](long i) { cand[i] = cand.back(); cand.pop_back(); };
  auto do_add = [&](bool crossing) {
    u8 side = R.next() & 1; u32 bb = oracle.best_bid(), ba = oracle.best_ask();
    u32 px = crossing && bb && ba ? clampt(side == BUY ? ba + (R.next() % 3) : bb - (R.next() % 3)) : passive_px(side);
    u64 id = next_id++; u32 q = qty100(10);
    off += itch::enc_add(&buf[off], 'A', ts, id, side, q, px);
    oracle.add_limit(id, side, px, q, sink); cand.push_back(id); ++cnt[OP_ADD];
  };
  while (msgs < N) {
    ts += 500 + R.next() % 4000; ++msgs; if (getenv("GENDBG") && msgs % 250000 == 0) fprintf(stderr, "msgs=%zu live=%zu bid=%u ask=%u ref=%.0f\n", msgs, oracle.live(), oracle.best_bid(), oracle.best_ask(), ref);
    if (R.u() < 0.004) { ref += (R.next() & 1) ? 1 : -1; if (ref > 90000) ref -= 2; if (ref < 30000) ref += 2; }
    double r = R.u(); bool seed = oracle.live() < target * 8 / 10 && msgs < target * 2;     // fast book build-up
    double err = ((double)target - (double)oracle.live()) / (double)target;           // proportional depth controller
    double p_add = seed ? 1.0 : std::min(0.85, std::max(0.40, 0.58 + 0.30 * err));
    if (r < p_add) { do_add(!seed && R.u() < 0.04); continue; }
    r = R.u();
    if (r < 0.06) {                                                                // market order
      u8 side = R.next() & 1; u32 q = qty100(30); u64 id = next_id++;
      off += itch::enc_add(&buf[off], 'M', ts, id, side, q, 0); oracle.market(id, side, q, sink); ++cnt[OP_MARKET]; continue; }
    long i = pick();
    if (i < 0) { do_add(false); continue; }
    u64 id = cand[i];
    if (r < 0.14) {                                                                // partial cancel
      const BookV0::Order* o = oracle.find(id); u32 cq = 1 + (u32)(R.next() % o->qty);
      off += itch::enc_cxl(&buf[off], ts, id, cq); oracle.reduce(id, cq); ++cnt[OP_REDUCE];
    } else if (r < 0.26) {                                                         // replace (new ref)
      u8 side = oracle.find(id)->side; u32 px = passive_px(side), q = qty100(10); u64 nid = next_id++;
      off += itch::enc_rep(&buf[off], ts, id, nid, q, px); oracle.replace(id, nid, px, q, sink);
      cand[i] = nid; ++cnt[OP_REPLACE];
    } else {                                                                       // delete
      off += itch::enc_del(&buf[off], ts, id); oracle.cancel(id); drop(i); ++cnt[OP_CANCEL];
      if (R.u() < 0.01) { off += itch::enc_del(&buf[off], ts, id); oracle.cancel(id); ++stale; ++msgs; }  // stale
    }
  }
  FILE* f = fopen(out, "wb"); fwrite(buf.data(), 1, off, f); fclose(f);
  fprintf(stderr, "wrote %s: %zu msgs, %.1f MB (%.1f B/msg)\n", out, msgs, off / 1e6, (double)off / msgs);
  fprintf(stderr, "add=%zu cancel=%zu reduce=%zu replace=%zu market=%zu stale_cancel=%zu\n", cnt[0], cnt[1], cnt[2], cnt[3], cnt[4], stale);
  fprintf(stderr, "oracle: live=%zu fills=%llu volume=%llu bid=%u ask=%u state=%016llx tape=%016llx\n", oracle.live(),
          (unsigned long long)sink.fills, (unsigned long long)sink.volume, oracle.best_bid(), oracle.best_ask(),
          (unsigned long long)oracle.state_hash(), (unsigned long long)sink.h);
}
