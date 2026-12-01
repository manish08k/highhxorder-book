#!/bin/sh
# usage: tools/run_all.sh feed.itch [runs] [cpu]
# order = optimisation story: baseline, rejected pmr, pool, flat layout, rejected all-branchless, branch-reduced, prefetch
FEED=${1:-/tmp/feed.itch}; RUNS=${2:-7}; CPU=${3:-0}
mkdir -p results
for v in 0 5 1 2 7 6 3 4; do ./bench "$FEED" $v $RUNS $CPU results/v$v.json > results/v$v.txt; done
echo done > results/DONE
