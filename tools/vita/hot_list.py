#!/usr/bin/env python3
"""The recompiled functions that ran in Vita3K profiles, for runtime/hot.txt (gen.py --hot).
usage: hot_list.py <mina ELF the profiles ran> <profile.txt>... > runtime/hot.txt
A profile: lines "thread pc caller weight" (hex addresses), as deck_bench.sh copies them;
the callers count too (a caller may never be sampled itself).
Names already in runtime/hot.txt are not kept: give every profile, or merge by hand."""
import bisect
import os
import subprocess
import sys

nm = os.path.join(os.environ.get("VITASDK", os.path.expanduser("~/vitasdk")), "bin/arm-vita-eabi-nm")
syms = []
for line in subprocess.run([nm, "-S", "-n", sys.argv[1]], capture_output=True, text=True, check=True).stdout.splitlines():
    p = line.split()
    if len(p) == 4 and p[2] in "tT":
        syms.append((int(p[0], 16) & ~1, int(p[1], 16), p[3]))
starts = [s[0] for s in syms]
seen = set()
for path in sys.argv[2:]:
    with open(path) as f:
        for line in f:
            p = line.split()
            if len(p) < 4:
                continue
            for w in p[1:3]:
                try:
                    a = int(w, 16) & ~1
                except ValueError:
                    continue
                i = bisect.bisect_right(starts, a) - 1
                if i >= 0 and a < syms[i][0] + syms[i][1] and syms[i][2].startswith("f_"):
                    seen.add(syms[i][2].split(".")[0])
print("# functions that ran in the profiles (tools/vita/hot_list.py); the rest is compiled for size")
for n in sorted(seen):
    print(n)
