#!/usr/bin/env python3
"""Aggregate results/*.json -> results/REPORT.md + results/summary.png (asserts all engines agree)."""
import json, sys, os
R = os.path.join(os.path.dirname(__file__), '..', 'results')
order = [(0,'V0 baseline'),(5,'V1x pmr pool (rejected)'),(1,'V1 pool allocator'),(2,'V2 flat layout'),(7,'V2h + blocked id hash'),
         (6,'V3x all-branchless (rejected)'),(3,'V3 branch-reduced'),(4,'V4 +prefetch')]
d = {k: json.load(open(f'{R}/v{k}.json')) for k,_ in order}
assert len({(x['tape'], x['state']) for x in d.values()}) == 1, 'ENGINES DISAGREE'
base = d[0]['orders_per_s_median']
L = []
L.append('Throughput = interleaved A/B (results/ab_all.txt, randomised round-robin inside one process, 12 rounds); ratios are PAIRED per round vs the baseline.')
L.append('')
ab = {}
for line in open(f'{R}/ab_all.txt').read().split('\n\n')[0].splitlines()[2:]:
    t = line[30:].split(); ab[line[:30].strip()] = (float(t[0].rstrip('M')), float(t[4].rstrip('x')))
nm = {0:'v0-baseline',5:'v1x-pmr-pool (rejected)',1:'v1-pool-alloc',2:'v2-flat-layout',7:'v2h-blocked-hash',3:'v3-branch-reduced',4:'v4-prefetch'}
L.append('| step | orders/s (median) | vs baseline (paired) |'); L.append('|---|---:|---:|')
for k, n in order:
    if k in nm: L.append(f"| {n} | {ab[nm[k]][0]:.2f} M | {ab[nm[k]][1]:.2f}x |")
L.append('')
L.append('Latency in ns (net of rdtsc timer floor), all ops, post warm-up:')
L.append('')
L.append('| step | p50 | p90 | p99 | p99.9 | p99.99 |'); L.append('|---|---:|---:|---:|---:|---:|')
for k, n in order:
    a = d[k]['lat']['ALL']; L.append(f"| {n} | {a['p50']:.0f} | {a['p90']:.0f} | {a['p99']:.0f} | {a['p999']:.0f} | {a['p9999']/1000:.1f} µs |")
for op in ['add (rests)','add (crosses)','cancel','reduce','replace','market']:
    L.append(''); L.append(f'**{op}** (ns): p50 / p99 / p99.9')
    L.append(''); L.append('| step | p50 | p99 | p99.9 |'); L.append('|---|---:|---:|---:|')
    for k, n in order:
        if 'rejected' in n: continue
        a = d[k]['lat'][op]; L.append(f"| {n} | {a['p50']:.0f} | {a['p99']:.0f} | {a['p999']:.0f} |")
L.append(''); L.append('Memory (peak, 510 k live orders, 1 M-order capacity for V1-V4):'); L.append('')
L.append('| step | RSS delta | structural | RSS bytes / live order |'); L.append('|---|---:|---:|---:|')
for k, n in order:
    x = d[k]; L.append(f"| {n} | {x['rss_delta_mb']:.1f} MB | {x['struct_mb'] or x['heap_delta_mb']:.1f} MB | {x['rss_delta_mb']*1e6/x['live_peak']:.0f} B |")
open(f'{R}/REPORT.md','w').write('\n'.join(L)+'\n'); print('\n'.join(L))
try:
    import matplotlib; matplotlib.use('Agg'); import matplotlib.pyplot as plt
    names = [n.replace(' (rejected)','\n(rejected)').replace('V','V',1) for _, n in order]
    col = ['#888' if 'rejected' in n else '#2a6fdb' for _, n in order]
    fig, ax = plt.subplots(1, 3, figsize=(17, 4.6))
    ax[0].bar(range(8), [ab[nm[k]][0] if k in nm else 0 for k,_ in order], color=col); ax[0].set_title('Throughput, interleaved A/B (M orders/s)')
    ax[1].bar(range(8), [d[k]['lat']['ALL']['p50'] for k,_ in order], color=col); ax[1].set_title('p50 latency, all ops (ns, isolated-op timing)')
    ax[2].bar(range(8), [d[k]['lat']['ALL']['p999'] for k,_ in order], color=col); ax[2].set_title('p99.9 latency, all ops (ns)')
    for a in ax: a.set_xticks(range(8)); a.set_xticklabels([n.split(' ')[0] for _, n in order], fontsize=9); a.spines[['top','right']].set_visible(False)
    plt.tight_layout(); plt.savefig(f'{R}/summary.png', dpi=130)
except Exception as e: print('chart skipped:', e)
