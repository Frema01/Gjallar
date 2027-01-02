#!/usr/bin/python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2027 Frema01
# Sums up what "run.sh compare" wrote.
import re, sys, statistics as st, collections
t = collections.defaultdict(list); c = collections.defaultdict(lambda: [0, 0])
h = collections.defaultdict(lambda: collections.defaultdict(list))
for l in open(sys.argv[1]):
    w = l.split()
    if len(w) < 3: continue
    if w[1] == 'switch': t[w[2], w[0]] += map(float, w[3:])
    elif w[1] == 'deaf': c['deaf', w[0]][0] += int(w[2]); c['deaf', w[0]][1] += int(w[4])
    elif w[1] == 'labels':
        r, f = map(int, re.findall(r'=(\d+)', l)); c['wrong label', w[0]][0] += f; c['wrong label', w[0]][1] += r + f
    elif w[1] == 'channel':
        h[w[2]][w[0]].append(sum(map(int, re.findall(r'(?:beacons|data)=(\d+)', l))))
    elif w[1] == 'heard': t['heard ' + w[2], w[0]].append(sum(map(int, re.findall(r'(?:beacons|data)=(\d+)', l))))
    elif w[1] in ('counters', 'refused', 'could'): print(l.strip())
for (k, d), (a, b) in sorted(c.items()): print(f'{k:16}{d:14}{a} of {b}')
for (k, d), v in sorted(t.items()):
    v.sort(); p = v[min(len(v) - 1, int(len(v) * .99))]
    print(f'{k:16}{d:14}n={len(v):4} min={v[0]:7.1f} median={st.median(v):7.1f} p99={p:7.1f} max={v[-1]:7.1f}')
if h:
    names = sorted({d for v in h.values() for d in v})
    print('channel', *names, sep='\t')
    for k, v in h.items(): print(k, *(' '.join(map(str, v[d])) for d in names), sep='\t')
    for d in names: print(d, 'heard nobody in', sum(not x for v in h.values() for x in v[d]), 'of', sum(len(v[d]) for v in h.values()), 'visits, frames', sum(sum(v[d]) for v in h.values()))
