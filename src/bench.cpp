// bench.cpp - replay an ITCH-style feed through one engine version and report
//   throughput (orders/s), per-operation latency (median/p99/p99.9/p99.99/max),
//   memory (RSS delta, structural bytes, bytes per live order), decode speed, end-to-end speed.
// Usage: bench <feed.itch> <version 0..3 | 4=v4 5=v1-pmr 6=v3-all-branchless 7=v2h> [runs=5] [cpu=0] [out.json]
#include "book_v0.hpp"
#include "book_v1.hpp"
#include "book_v1_pmr.hpp"
#include "book_v2.hpp"
#include "book_v3.hpp"
#include "itch.hpp"
#include <chrono>
#include <vector>
// ---- portable CPU pinning (Linux: hard affinity; macOS: no pinning API, request P-core via QoS)
#if defined(__linux__)
#include <sched.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#endif
static inline bool pin_to_cpu(int cpu) {
#if defined(__linux__)
  cpu_set_t set; CPU_ZERO(&set); CPU_SET(cpu, &set);
  return sched_setaffinity(0, sizeof set, &set) == 0;
#elif defined(__APPLE__)
  (void)cpu;
  return pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0) == 0;   // hint only
#else
  (void)cpu; return false;
#endif
}
#include <sched.h>
using namespace lob;
using Clock = std::chrono::steady_clock;
static double secs(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double>(b - a).count(); }

template <class B> static LOB_INLINE void pf(B* b, const Cmd* c, size_t i, size_t n) {
  if constexpr (requires { b->prefetch1(*c); }) {
    constexpr size_t D = B::D;
    if (LIKELY(i + 2 * D < n)) { b->prefetch1(c[i + 2 * D]); b->prefetch2(c[i + D]); }
  }
}
enum Cat { ADD_REST, ADD_CROSS, CANCEL, REDUCE, REPLACE, MARKET, NCAT };
static const char* CATN[NCAT] = {"add (rests)", "add (crosses)", "cancel", "reduce", "replace", "market"};
static double pct(const std::vector<u32>& v, double p) { return v.empty() ? 0 : v[std::min(v.size() - 1, (size_t)(p * v.size()))]; }

template <class B>
static int run(const char* path, int runs, const char* json) {
  // ---- load feed
  FILE* f = fopen(path, "rb"); if (!f) { perror("feed"); return 1; }
  fseek(f, 0, SEEK_END); size_t fsz = ftell(f); fseek(f, 0, SEEK_SET);
  std::vector<u8> raw(fsz); if (fread(raw.data(), 1, fsz, f) != fsz) return 1; fclose(f);
  // ---- decode (timed)
  std::vector<Cmd> cmds; cmds.reserve(fsz / 20);
  auto d0 = Clock::now(); size_t skipped = itch::decode_all(raw.data(), fsz, cmds); auto d1 = Clock::now();
  double dec_s = secs(d0, d1); const size_t N = cmds.size();
  const size_t CAP = 1 << 20, warm = N / 10;               // statistics ignore the first 10 % (book build-up + warm-up)

  // ---- TSC calibration + timer overhead floor
  auto c0 = Clock::now(); u64 t0 = tsc_begin(); while (secs(c0, Clock::now()) < 0.25) {} u64 t1 = tsc_end();
  double ghz = (double)(t1 - t0) / secs(c0, Clock::now()) / 1e9;
  std::vector<u32> fl(200000); for (auto& x : fl) { u64 a = tsc_begin(); u64 b = tsc_end(); x = (u32)(b - a); }
  std::sort(fl.begin(), fl.end()); const u32 floor_cyc = fl[fl.size() / 2];

  // ---- latency + memory run (fresh process state, cold start, per-op timing)
  std::vector<u32> lat(N); std::vector<u8> cat(N);
  size_t rss0 = rss_bytes(), heap0 = heap_inuse(), rss_peak = 0, heap_peak = 0, live_peak = 0, rej = 0;
  HashSink sink; u64 ref_state, ref_tape; size_t fin_live; u32 bb, ba; size_t structb = 0;
  {
    B* b = new B(CAP);
    size_t rss_built = rss_bytes();
    for (size_t i = 0; i < N; ++i) {
      const Cmd& c = cmds[i]; u64 fills0 = sink.fills;
      pf(b, cmds.data(), i, N);
      u64 a = tsc_begin(); Status st = b->process(c, sink); u64 e = tsc_end();
      lat[i] = (u32)(e - a); rej += st;
      cat[i] = c.op == OP_ADD ? (sink.fills != fills0 ? ADD_CROSS : ADD_REST) : c.op == OP_CANCEL ? CANCEL :
               c.op == OP_REDUCE ? REDUCE : c.op == OP_REPLACE ? REPLACE : MARKET;
      if (UNLIKELY((i & 0xFFFF) == 0)) { rss_peak = std::max(rss_peak, rss_bytes()); heap_peak = std::max(heap_peak, heap_inuse()); live_peak = std::max(live_peak, b->live()); }
    }
    rss_peak = std::max(rss_peak, rss_bytes()); heap_peak = std::max(heap_peak, heap_inuse());
    ref_state = b->state_hash(); ref_tape = sink.h; fin_live = b->live(); bb = b->best_bid(); ba = b->best_ask();
    if constexpr (requires { b->struct_bytes(); }) structb = b->struct_bytes();
    (void)rss_built; delete b;
  }
  const size_t rss_delta = rss_peak - rss0, heap_delta = heap_peak - heap0;
  std::vector<u32> per[NCAT];
  for (size_t i = warm; i < N; ++i) per[cat[i]].push_back(lat[i] > floor_cyc ? lat[i] - floor_cyc : 0);
  for (auto& v : per) std::sort(v.begin(), v.end());
  auto ns = [&](double cyc) { return cyc / ghz; };

  // ---- throughput runs (no per-op timing)
  std::vector<double> tp, e2e;
  for (int r = 0; r < runs; ++r) {
    B* b = new B(CAP); HashSink s; auto a = Clock::now();
    for (size_t i = 0; i < N; ++i) { pf(b, cmds.data(), i, N); b->process(cmds[i], s); }
    double t = secs(a, Clock::now());
    if (s.h != ref_tape || b->state_hash() != ref_state) { fprintf(stderr, "NONDETERMINISM / MISMATCH\n"); return 2; }
    tp.push_back(N / t); delete b;
  }
  for (int r = 0; r < std::max(3, runs / 2); ++r) {          // end-to-end: parse ITCH bytes + match
    B* b = new B(CAP); HashSink s; Cmd c{}; auto a = Clock::now();
    const u8* p = raw.data(); const u8* end = p + fsz; size_t n = 0;
    if constexpr (requires { b->prefetch1(c); }) {                    // e2e: parse a window of messages ahead, then process
      constexpr size_t W = 64; std::vector<Cmd> win; win.reserve(W);
      while (p + 2 <= end) {
        win.clear();
        while (win.size() < W && p + 2 <= end) { u16 len = itch::be16(p); if (itch::decode(p + 2, c)) win.push_back(c); p += 2 + len; }
        for (size_t i = 0; i < win.size(); ++i) { pf(b, win.data(), i, win.size()); b->process(win[i], s); ++n; }
      }
    } else
    while (p + 2 <= end) { u16 len = itch::be16(p); if (LIKELY(itch::decode(p + 2, c))) { b->process(c, s); ++n; } p += 2 + len; }
    double t = secs(a, Clock::now()); if (s.h != ref_tape) { fprintf(stderr, "E2E MISMATCH\n"); return 2; }
    e2e.push_back(n / t); delete b;
  }
  std::sort(tp.begin(), tp.end()); std::sort(e2e.begin(), e2e.end());
  double tp_med = tp[tp.size() / 2], tp_best = tp.back(), e2e_med = e2e[e2e.size() / 2];

  // ---- report
  printf("== %s ==  feed: %zu cmds (%zu non-order msgs skipped), %.1f MB | TSC %.3f GHz, timer floor %.1f ns\n", B::name(), N, skipped, fsz / 1e6, ghz, ns(floor_cyc));
  printf("throughput  : median %.2f M orders/s  (best %.2f)   end-to-end incl. ITCH parse: %.2f M msgs/s   decode alone: %.1f M msgs/s (%.2f GB/s)\n",
         tp_med / 1e6, tp_best / 1e6, e2e_med / 1e6, N / dec_s / 1e6, fsz / dec_s / 1e9);
  printf("%-14s %9s %8s %8s %8s %9s %9s %10s   (ns, net of timer floor; stats skip first %zu cmds)\n", "operation", "count", "p50", "p90", "p99", "p99.9", "p99.99", "max", warm);
  for (int k = 0; k < NCAT; ++k) { auto& v = per[k]; if (v.empty()) continue;
    printf("%-14s %9zu %8.0f %8.0f %8.0f %9.0f %9.0f %10.0f\n", CATN[k], v.size(), ns(pct(v, .5)), ns(pct(v, .9)), ns(pct(v, .99)), ns(pct(v, .999)), ns(pct(v, .9999)), ns(v.back())); }
  std::vector<u32> all; for (auto& v : per) all.insert(all.end(), v.begin(), v.end()); std::sort(all.begin(), all.end());
  printf("%-14s %9zu %8.0f %8.0f %8.0f %9.0f %9.0f %10.0f\n", "ALL", all.size(), ns(pct(all, .5)), ns(pct(all, .9)), ns(pct(all, .99)), ns(pct(all, .999)), ns(pct(all, .9999)), ns(all.back()));
  printf("memory      : RSS delta %.1f MB, malloc in-use delta %.1f MB, structural %.1f MB, peak live %zu orders -> %.0f B RSS/live order\n",
         rss_delta / 1e6, heap_delta / 1e6, structb / 1e6, live_peak, (double)rss_delta / live_peak);
  printf("check       : fills=%llu volume=%llu rejects=%zu final_live=%zu bid=%u ask=%u tape=%016llx state=%016llx\n",
         (unsigned long long)sink.fills, (unsigned long long)sink.volume, rej, fin_live, bb, ba, (unsigned long long)ref_tape, (unsigned long long)ref_state);

  if (json) { FILE* j = fopen(json, "w");
    fprintf(j, "{\"name\":\"%s\",\"cmds\":%zu,\"ghz\":%.4f,\"floor_ns\":%.2f,\"orders_per_s_median\":%.0f,\"orders_per_s_best\":%.0f,\"e2e_msgs_per_s\":%.0f,\"decode_msgs_per_s\":%.0f,",
            B::name(), N, ghz, ns(floor_cyc), tp_med, tp_best, e2e_med, N / dec_s);
    fprintf(j, "\"rss_delta_mb\":%.2f,\"heap_delta_mb\":%.2f,\"struct_mb\":%.2f,\"live_peak\":%zu,\"tape\":\"%016llx\",\"state\":\"%016llx\",\"lat\":{", rss_delta / 1e6, heap_delta / 1e6, structb / 1e6, live_peak, (unsigned long long)ref_tape, (unsigned long long)ref_state);
    for (int k = 0; k <= NCAT; ++k) { auto& v = k < NCAT ? per[k] : all; if (v.empty()) continue;
      fprintf(j, "%s\"%s\":{\"n\":%zu,\"p50\":%.1f,\"p90\":%.1f,\"p99\":%.1f,\"p999\":%.1f,\"p9999\":%.1f,\"max\":%.1f}", k ? "," : "", k < NCAT ? CATN[k] : "ALL", v.size(),
              ns(pct(v, .5)), ns(pct(v, .9)), ns(pct(v, .99)), ns(pct(v, .999)), ns(pct(v, .9999)), ns(v.back())); }
    fprintf(j, "}}\n"); fclose(j); }
  return 0;
}

int main(int argc, char** argv) {
  if (argc < 3) { fprintf(stderr, "usage: bench feed.itch version(0-3) [runs] [cpu] [out.json]\n"); return 1; }
  int v = atoi(argv[2]), runs = argc > 3 ? atoi(argv[3]) : 5, cpu = argc > 4 ? atoi(argv[4]) : 0;
  if (!pin_to_cpu(cpu)) perror("affinity (continuing unpinned)");
  const char* js = argc > 5 ? argv[5] : nullptr;
  switch (v) { case 0: return run<BookV0>(argv[1], runs, js); case 1: return run<BookV1>(argv[1], runs, js);
               case 2: return run<BookV2>(argv[1], runs, js); case 3: return run<BookV3>(argv[1], runs, js);
               case 4: return run<BookV4>(argv[1], runs, js); case 5: return run<BookV1Pmr>(argv[1], runs, js); case 6: return run<BookV3BL>(argv[1], runs, js); case 7: return run<BookV2H>(argv[1], runs, js); }
  return 1;
}
