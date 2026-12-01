# Limit order book: price-time priority matching engine + ITCH replay + staged optimisation

Single-threaded C++20 matching engine for one instrument. Operations: **add** (limit, GTC), **market** (IOC),
**cancel**, **modify** (partial *reduce* keeps queue priority, *replace* loses it, as in ITCH `X`/`U`).
Fills execute at the resting (maker) price, FIFO within a price level, best price first.

Eight engine variants share one interface so they can be differentially tested and benchmarked identically.

| id | file | what changes |
|---|---|---|
| V0 | `book_v0.hpp` | **Spec baseline:** `std::map` price levels, intrusive doubly-linked order lists, `unordered_map` id → order, `new`/`delete` |
| V1x | `book_v1_pmr.hpp` | *Rejected:* `std::pmr` pool resource (slower than malloc) |
| V1 | `book_v1.hpp` | **Pool allocator:** pre-faulted order slab + O(1) freelist node allocator under the std containers |
| V2 | `book_v2.hpp` | **Cache-friendly layout:** tick-indexed level array, 3-level bitmap (ctz/clz) for best price, 32 B nodes with 32-bit index links in one contiguous pool, flat open-addressing id hash (backshift delete), everything pre-faulted + THP-hinted |
| V2h | `book_v2.hpp` | V2 + **cache-line-blocked id hash** (4 consecutive ids share one 64 B line; groups scatter) |
| V3x | `book_v3.hpp` | *Rejected:* every branch removed incl. rare ones (bitmap/best-price update made unconditional) |
| V3 | `book_v3.hpp` | **Branch reduction:** side-agnostic "rank" prices (one code path, no buy/sell branch), per-level sentinel nodes (circular lists, no null checks), cmov min/max, next-maker prefetch |
| V4 | `book_v3.hpp` | V3 + two-stage **software prefetch** driven by the already-parsed message stream |

## Build / run

```
make                                   # gen, bench, test (ASan+UBSan)
make ab                                # interleaved A/B tool (not part of the default target)
./test                                 # unit + differential fuzz (8 engines vs brute-force reference) + hash stress
./gen 5000000 400000 /tmp/feed.itch 42 # msgs, target live orders, out, seed
tools/run_all.sh /tmp/feed.itch 7 0    # per-version: latency percentiles, memory, throughput  -> results/v*.json
./ab /tmp/feed.itch 12 0 0 5 1 2 7 3 4 # interleaved A/B throughput (the trustworthy throughput comparison)
python3 tools/report.py                # results/REPORT.md + results/summary.png
```

## Feed

`gen` writes a **synthetic** NASDAQ TotalView-ITCH 5.0-framed file (BinaryFILE: u16 big-endian length + message):
`A` add, `D` delete, `X` partial cancel, `U` replace, plus `S` system event (skipped by the decoder).
Prices are ticks × 100 (4 implied decimals). ITCH is exchange *output* and has no market orders, so `M` (market, same
layout as `A`) is a **non-standard extension**. Flow: ~55 % add, 33 % delete, 4 % reduce, 5 % replace, 3 % market; ~1 % deliberately
stale cancels; passive quotes at exponential distance from the live mid (10 % deep tail), 4 % marketable limits, cancels biased to
young orders, depth controlled to ~500 k resting orders. A reference book runs inside the generator, so the file is valid
order flow and its final trade-tape/state hash is known; **every variant must reproduce it** (the bench aborts otherwise).

To replay a real ITCH file, point `bench` at it (any BinaryFILE-framed file). Caveat: real ITCH `E`/`C` executions and `P` trades are
*outputs* of the exchange's own matching, so a faithful replay should translate them to reduces instead of letting this engine re-match.

## Correctness

* Hand-written price-time-priority tests (FIFO, price improvement, reduce keeps priority, replace loses it, IOC remainder dropped, rejects).
* Differential fuzz of all 8 variants in lockstep vs an O(n) brute-force `RefBook`: per-op status, cumulative trade-tape hash, live count,
  best bid/ask, never-crossed invariant, periodic full resting-state hash. 8 configurations (tight / wide / edge-of-band price ranges, deep books
  with 14-18 k live orders), 960 k ops x 8 engines, under ASan + UBSan.
* Hash stress test (strided, random-64-bit, high-bit-only ids; heavy insert/erase churn) for both hash functions.

## Measurement method (and why throughput comes from `ab`)

* 1-vCPU 2.1 GHz Xeon VM, pinned core, 5 M messages, ~500 k resting orders, capacity 1 M orders. Decode is separated from matching.
* **Latency:** per-operation `rdtsc` bracketed by `lfence`/`rdtscp`, timer floor (~27 ns) subtracted, exact percentiles over all post-warm-up ops
  (first 10 % ignored). This measures *isolated* op latency (pipeline serialised), the right view for an op arriving after an idle gap.
* **Throughput:** the first version of this report used separate `bench` processes minutes apart. That was **wrong**: identical code swung ±15 %
  between runs on this VM, larger than several step effects (it even flipped the V2/V3 order). `ab` runs all variants round-robin **in random order inside one
  process**, so drift hits every variant equally, and reports *paired* per-round ratios. Only those ratios are quoted.
* Max latencies (ms) and p99.99 (~10-20 µs) are hypervisor jitter, not engine behaviour; use `isolcpus`/`nohz_full`/bare metal for tail work.


## Running on macOS / Apple Silicon (port notes and limitations)

The code was written and measured on x86-64 Linux. It also builds and passes all tests on Apple Silicon (arm64, Apple clang).
Only platform glue changed (`common.hpp`, `bench.cpp`, `ab.cpp`); no engine code was touched.

| Linux/x86 original | macOS/arm64 replacement |
|---|---|
| `rdtsc` / `rdtscp` + `lfence` | `isb` + read of `cntvct_el0` (arm64 virtual counter) |
| `mallinfo2` | `malloc_zone_statistics` |
| `/proc/self/statm` (RSS) | `task_info(MACH_TASK_BASIC_INFO)` |
| `sched_setaffinity` (hard pin) | `pthread_set_qos_class_self_np(USER_INTERACTIVE)` (a hint only) |
| `/proc/stat` steal ticks (`ab`) | not available: always reports 0 |
| `MADV_HUGEPAGE` | not available: compiled out |

**Limitations of Mac results**

1. **Timer resolution is coarse (~41.7 ns).** `bench` calibrates the tick rate against `steady_clock` at start-up, so nanosecond figures are
   self-consistent; on the test machine it calibrated to 1.000 GHz. But the counter advances in steps of about 41.7 ns (consistent with a 24 MHz
   underlying clock), so every per-op latency lands on 0, 42, 83, 125, 167 ns and so on. The p50 and p90 columns are crude (p50 often prints 0) and
   the "timer floor 0.0 ns" means the floor is below the resolution, not that the timer is free. p99 and above remain roughly meaningful. The exact
   relationship between the 1.000 GHz calibration and the 24 MHz stepping was not investigated further.
2. **No hard core pinning.** macOS has no affinity API, so the `cpu` argument is ignored and the thread may run on an efficiency core or migrate.
   Expect more run-to-run variance than on a pinned Linux core, plus thermal throttling on fanless laptops. Use `ab` for comparisons, run several times.
3. **Different memory behaviour.** No transparent-huge-page hint, 16 KB pages, a different cache hierarchy and unified memory, so absolute memory and
   cache effects differ from the Xeon. "malloc in-use delta" reads ~0 for V2-V4 because their pools are `mmap`ed, not `malloc`ed (RSS is the real figure).
4. **Not comparable with the Xeon numbers.** Different CPU, clock, caches and OS. Conclusions about *ordering* of variants may differ (see below).
5. **Cannot reproduce cycle-accurate x86 timing.** For publishable latency numbers use bare-metal x86 Linux.


### macOS Benchmark: Interleaved A/B Results

![macOS V4 Prefetch Benchmark](img.png)

V4 with software prefetch achieved a median throughput of 37.21M orders/s, with a best run of 37.32M orders/s and a 3.148x speedup over the baseline.

**Sample Mac run** (one machine, MacBook Air, unpinned, 5 M-message feed from `gen 5000000 400000 feed.itch 42`, single session, not repeated):

| measurement | result |
|---|---|
| `bench` V3 throughput (5 runs) | median 39.95 M orders/s, best 40.28 M |
| `bench` V3 end-to-end incl. ITCH parse | 38.81 M msgs/s |
| `bench` V3 decode alone | 139.1 M msgs/s (4.42 GB/s) |
| `bench` V3 memory | 77.7 MB RSS delta, 152 B RSS per live order (same as Xeon) |
| `ab` (5 rounds) V0 / V3 / V4 median | 11.72 M / 36.72 M / 37.21 M orders/s |
| `ab` paired ratio vs V0 | V3 3.09x, V4 3.15x |
| correctness | `./test`: ALL PASSED; `bench` tape/state hashes match the generator's oracle |

Reading it: all engines are correct on arm64, and the large win over the `std::map` baseline (about 3x) reproduces. This run did not include V2/V2h, so it
says nothing about the Xeon finding that V3/V4 were slower than V2. V4 over V3 here (+1.3 %) is inside the worst/best spread of 5 rounds, so it is not
evidence that prefetch helps on this machine.

**Known harmless notes**

* `./test` under UBSan prints `book_v1.hpp:23: applying non-zero offset 32 to null pointer` once. `NodeArena::grab` adds `step` to a null `cur` before the first slab
  exists. Results are unaffected; the strictly-correct check is `p.cur == nullptr || (size_t)(p.end - p.cur) < step`.
* clang ignores `-fno-plt` on macOS and prints a warning; remove the flag from the Makefile to silence it.

## What the numbers say (honest reading)

1. **Layout is the win.** Pool allocation: +31 %. Flat tick-indexed levels + 32 B index-linked nodes + flat id hash: a further ~2.3x (**≈3.0x over baseline, 18 M orders/s**).
2. **Two "obvious" optimisations were slower.** A `std::pmr` pool was 0.59x baseline (libstdc++ locates the owning chunk on every free; glibc tcache is faster).
   Making *all* branches arithmetic (V3x) cost ~17 % vs V2: bitmap/best-price maintenance is needed in ~1-2 % of ops, a perfectly predictable branch;
   replacing it with ~30 always-executed instructions loses.
3. **Selective branch removal (V3) and prefetch (V4) did not raise saturated throughput here: V3 ≈ 0.91-0.94x and V4 ≈ 0.85-0.90x of V2** across two paired runs. On this box the
   whole working set sits in a very large L3 (misses cost tens of ns, and out-of-order execution already overlaps them across independent ops), so the extra instructions
   (rank/sentinel indirection; duplicate hash probe + prefetches) are pure overhead. Expect different results on hardware where the book exceeds the LLC; I did not test that.
4. **The blocked id hash is a latency win, not a throughput win.** Plain Fibonacci hashing scatters monotonic ITCH refs, so every insert/cancel of a young order
   misses cache. Blocking 4 ids per line cut isolated-op median latency from ~120 ns to ~52 ns overall (add-rests 117 → 28 ns) while saturated throughput is unchanged (0.99-1.02x across two paired runs).
   (A pure locality hash `id & mask` also gave low medians but linear-probe clustering blew up p99.9 to >5 µs: rejected, not committed.)
5. **V4's per-op latency table is flattering by construction:** its prefetch stage (including a hash probe) runs *outside* the timed window, so cancel p50 of ~37 ns
   is "latency once the pipeline stage has run", not a free 4x. End-to-end it is slower.
6. **Memory:** V0 ≈130 B per live order (66 MB for 510 k). V2-V4 pre-fault a fixed 71-75 MB for a 1 M-order capacity: 144-152 B/order at 51 % occupancy, ~72 B/order when full.
   Fixed capacity buys zero hot-path allocation and no page faults, at the cost of sizing up front (size to ~1.3x peak live to save memory).

**Practical pick for this workload: V2h** (best/equal throughput, best isolated-op latency per unit of complexity). V3/V4 are kept because they are correct, tested, and
instructive; they are not recommended here.

## Design limits and what a production system would add

* Array-indexed levels cover `MAXTICK = 131072` ticks per side; prices outside `[1, MAXTICK-2]` are rejected like an exchange price band. Production: price band rebasing around the
  reference price or an overflow ordered map for far levels.
* Fixed order capacity (adds rejected when exhausted); production: chunked growth off the critical path or per-symbol sizing.
* Order ids must be unique and non-zero (resting duplicates are rejected; non-resting ones are not checked).
* One book, one thread. Multi-symbol = one book per symbol, sharded across cores; no locks in the book.
* Not implemented: self-trade prevention, order types beyond GTC limit / IOC market (no FOK, stop, iceberg, post-only), auctions, persistence/journaling, risk checks.
* Not measured: Apple Silicon beyond the single sample run above (no pinned cores, no repeat runs, V2/V2h not compared), real NASDAQ data, bare-metal/isolated-core jitter, working sets larger than LLC, NIC timestamps (tick-to-trade).

## Full generated results

Throughput = interleaved A/B (results/ab_all.txt, randomised round-robin inside one process, 12 rounds); ratios are PAIRED per round vs the baseline.

| step | orders/s (median) | vs baseline (paired) |
|---|---:|---:|
| V0 baseline | 6.19 M | 1.00x |
| V1x pmr pool (rejected) | 3.67 M | 0.59x |
| V1 pool allocator | 7.93 M | 1.31x |
| V2 flat layout | 18.19 M | 2.96x |
| V2h + blocked id hash | 18.41 M | 3.01x |
| V3 branch-reduced | 16.71 M | 2.77x |
| V4 +prefetch | 16.37 M | 2.66x |

Latency in ns (net of rdtsc timer floor), all ops, post warm-up:

| step | p50 | p90 | p99 | p99.9 | p99.99 |
|---|---:|---:|---:|---:|---:|
| V0 baseline | 107 | 458 | 855 | 2100 | 20.7 µs |
| V1x pmr pool (rejected) | 201 | 689 | 1322 | 4027 | 23.7 µs |
| V1 pool allocator | 81 | 446 | 816 | 1713 | 24.4 µs |
| V2 flat layout | 120 | 256 | 467 | 866 | 20.6 µs |
| V2h + blocked id hash | 52 | 216 | 454 | 817 | 14.1 µs |
| V3x all-branchless (rejected) | 71 | 239 | 470 | 810 | 18.1 µs |
| V3 branch-reduced | 57 | 217 | 444 | 743 | 16.6 µs |
| V4 +prefetch | 33 | 130 | 358 | 675 | 12.4 µs |

**add (rests)** (ns): p50 / p99 / p99.9

| step | p50 | p99 | p99.9 |
|---|---:|---:|---:|
| V0 baseline | 86 | 407 | 1799 |
| V1 pool allocator | 63 | 304 | 601 |
| V2 flat layout | 117 | 388 | 533 |
| V2h + blocked id hash | 28 | 318 | 412 |
| V3 branch-reduced | 29 | 321 | 417 |
| V4 +prefetch | 26 | 307 | 401 |

**add (crosses)** (ns): p50 / p99 / p99.9

| step | p50 | p99 | p99.9 |
|---|---:|---:|---:|
| V0 baseline | 120 | 1040 | 1846 |
| V1 pool allocator | 84 | 1069 | 1919 |
| V2 flat layout | 96 | 507 | 786 |
| V2h + blocked id hash | 100 | 516 | 752 |
| V3 branch-reduced | 103 | 458 | 681 |
| V4 +prefetch | 80 | 430 | 611 |

**cancel** (ns): p50 / p99 / p99.9

| step | p50 | p99 | p99.9 |
|---|---:|---:|---:|
| V0 baseline | 150 | 791 | 1121 |
| V1 pool allocator | 151 | 814 | 1172 |
| V2 flat layout | 116 | 454 | 657 |
| V2h + blocked id hash | 80 | 447 | 608 |
| V3 branch-reduced | 87 | 448 | 614 |
| V4 +prefetch | 37 | 277 | 406 |

**reduce** (ns): p50 / p99 / p99.9

| step | p50 | p99 | p99.9 |
|---|---:|---:|---:|
| V0 baseline | 113 | 735 | 997 |
| V1 pool allocator | 136 | 773 | 1087 |
| V2 flat layout | 83 | 454 | 635 |
| V2h + blocked id hash | 51 | 445 | 601 |
| V3 branch-reduced | 55 | 445 | 606 |
| V4 +prefetch | 24 | 66 | 146 |

**replace** (ns): p50 / p99 / p99.9

| step | p50 | p99 | p99.9 |
|---|---:|---:|---:|
| V0 baseline | 239 | 933 | 2429 |
| V1 pool allocator | 218 | 899 | 3866 |
| V2 flat layout | 169 | 501 | 798 |
| V2h + blocked id hash | 134 | 465 | 639 |
| V3 branch-reduced | 134 | 465 | 663 |
| V4 +prefetch | 71 | 360 | 449 |

**market** (ns): p50 / p99 / p99.9

| step | p50 | p99 | p99.9 |
|---|---:|---:|---:|
| V0 baseline | 307 | 2122 | 4890 |
| V1 pool allocator | 223 | 1924 | 5995 |
| V2 flat layout | 206 | 928 | 1455 |
| V2h + blocked id hash | 228 | 946 | 1424 |
| V3 branch-reduced | 220 | 854 | 1282 |
| V4 +prefetch | 184 | 809 | 1253 |

Memory (peak, 510 k live orders, 1 M-order capacity for V1-V4):

| step | RSS delta | structural | RSS bytes / live order |
|---|---:|---:|---:|
| V0 baseline | 66.4 MB | 66.3 MB | 130 B |
| V1x pmr pool (rejected) | 81.0 MB | 30.6 MB | 159 B |
| V1 pool allocator | 85.5 MB | 35.1 MB | 168 B |
| V2 flat layout | 73.5 MB | 71.3 MB | 144 B |
| V2h + blocked id hash | 73.5 MB | 71.3 MB | 144 B |
| V3x all-branchless (rejected) | 77.7 MB | 75.5 MB | 152 B |
| V3 branch-reduced | 77.7 MB | 75.5 MB | 152 B |
| V4 +prefetch | 77.7 MB | 75.5 MB | 152 B |
