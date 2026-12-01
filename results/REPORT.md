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
