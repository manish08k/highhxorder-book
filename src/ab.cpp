// ab.cpp - interleaved A/B throughput comparison. All variants run round-robin inside ONE process so
// machine drift (noisy neighbours, frequency, thermal) hits every variant equally. Reports per-variant
// median/min/max and the median of PAIRED per-round ratios against the first variant listed.
// Usage: ab feed.itch rounds cpu v1 v2 v3 ...   (version ids as in bench)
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
#include <random>
static unsigned long long steal() {   // VM steal ticks from /proc/stat (Linux only; 0 elsewhere)
#if defined(__linux__)
  FILE* f = fopen("/proc/stat", "r"); if (!f) return 0; char l[512]; unsigned long long v[8] = {0};
  if (fgets(l, 512, f)) sscanf(l, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", v, v+1, v+2, v+3, v+4, v+5, v+6, v+7);
  fclose(f); return v[7];
#else
  return 0;
#endif
}
using namespace lob;
using Clock = std::chrono::steady_clock;
template <class B> static LOB_INLINE void pf(B* b, const Cmd* c, size_t i, size_t n) {
  if constexpr (requires { b->prefetch1(*c); }) { constexpr size_t D = B::D;
    if (LIKELY(i + 2 * D < n)) { b->prefetch1(c[i + 2 * D]); b->prefetch2(c[i + D]); } }
}
static std::vector<Cmd> cmds; static u64 ref_tape = 0;
template <class B> static double once() {
  B* b = new B(1 << 20); HashSink s; const size_t N = cmds.size(); auto a = Clock::now();
  for (size_t i = 0; i < N; ++i) { pf(b, cmds.data(), i, N); b->process(cmds[i], s); }
  double t = std::chrono::duration<double>(Clock::now() - a).count();
  if (ref_tape && s.h != ref_tape) { fprintf(stderr, "TAPE MISMATCH %s\n", B::name()); exit(2); }
  ref_tape = s.h; delete b; return N / t;
}
struct V { int id; const char* name; double (*fn)(); };
int main(int argc, char** argv) {
  if (argc < 5) return 1;
  int rounds = atoi(argv[2]); pin_to_cpu(atoi(argv[3]));
  FILE* f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); size_t n = ftell(f); fseek(f, 0, SEEK_SET);
  std::vector<u8> raw(n); if (fread(raw.data(), 1, n, f) != n) return 1; fclose(f);
  itch::decode_all(raw.data(), n, cmds);
  std::vector<V> all = {{0, BookV0::name(), once<BookV0>}, {1, BookV1::name(), once<BookV1>}, {2, BookV2::name(), once<BookV2>},
    {3, BookV3::name(), once<BookV3>}, {4, BookV4::name(), once<BookV4>}, {5, BookV1Pmr::name(), once<BookV1Pmr>},
    {6, BookV3BL::name(), once<BookV3BL>}, {7, BookV2H::name(), once<BookV2H>}};
  std::vector<V> sel; for (int i = 4; i < argc; ++i) sel.push_back(all[atoi(argv[i])]);
  std::vector<std::vector<double>> r(sel.size());
  for (auto& v : sel) v.fn();                                   // warm-up pass (page cache, THP, allocator)
  std::mt19937 rng(7); std::vector<size_t> ord(sel.size()); for (size_t j = 0; j < ord.size(); ++j) ord[j] = j;
  std::vector<std::vector<double>> byround(rounds, std::vector<double>(sel.size())); unsigned long long st0 = steal();
  for (int k = 0; k < rounds; ++k) { std::shuffle(ord.begin(), ord.end(), rng);          // random order each round: no position bias
    for (size_t j : ord) { double t = sel[j].fn(); r[j].push_back(t); byround[k][j] = t; } }
  fprintf(stderr, "steal ticks during run: %llu\n", steal() - st0);
  auto med = [](std::vector<double> v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
  printf("%-30s %9s %9s %9s %9s %14s %14s\n", "variant", "median", "p25", "best", "worst", "paired(median)", "best-of vs 1st");
  for (size_t j = 0; j < sel.size(); ++j) {
    std::vector<double> ratio; for (int k = 0; k < rounds; ++k) ratio.push_back(byround[k][j] / byround[k][0]);
    std::vector<double> s = r[j]; std::sort(s.begin(), s.end());
    std::vector<double> b0 = r[0]; std::sort(b0.begin(), b0.end());
    printf("%-30s %8.2fM %8.2fM %8.2fM %8.2fM %13.3fx %13.3fx\n", sel[j].name, med(r[j]) / 1e6, s[s.size() / 4] / 1e6, s.back() / 1e6, s.front() / 1e6, med(ratio), s.back() / b0.back());
  }
}
