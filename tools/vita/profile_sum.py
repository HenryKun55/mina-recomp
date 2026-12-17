#!/usr/bin/env python3
"""
Sums windows of Vita3K's cumulative guest profile: profile_sum.py DIR, where DIR has a<N>.txt and
b<N>.txt (copies by tools/vita/profile_snap.sh at a window's start and end, as tools/vita/climb.sh's
IVY_PROFILE=1 takes them). Prints a profile of the windows only, rows "thread pc lr weight" as
Vita3K writes them, for tools/vita/profile.py (without -b). Rows are matched by (thread, pc), as
profile.py -b does; the lr is the later copy's.
"""
import os
import re
import sys
from collections import defaultdict


def load(path):
    rows = {}
    for line in open(path):
        p = line.split()
        if len(p) == 4:
            rows[(p[0], int(p[1], 16))] = (int(p[3]), int(p[2], 16))
    return rows


d = sys.argv[1]
ns = sorted(int(m.group(1)) for f in os.listdir(d) for m in [re.match(r"b(\d+)\.txt$", f)] if m)
total = defaultdict(int)
lr = {}
used = 0
for n in ns:
    a, b = os.path.join(d, "a%d.txt" % n), os.path.join(d, "b%d.txt" % n)
    if not os.path.exists(a):
        continue
    ra, rb = load(a), load(b)
    for k, (w, l) in rb.items():
        dw = w - ra.get(k, (0, 0))[0]
        if dw > 0:
            total[k] += dw
            lr[k] = l
    used += 1
print("(%d windows)" % used, file=sys.stderr)
for (t, pc), w in total.items():
    print("%s %x %x %d" % (t, pc, lr[(t, pc)], w))
