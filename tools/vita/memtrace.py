#!/usr/bin/env python3
"""Reads the game thread's memory trace (runtime/src/memtrace.c, a MINA_MEMTRACE build).

memtrace.py TRACE segs                 per traced fixed update: each site's segments, words read / written
memtrace.py TRACE block PATTERN [k]    the segments whose function's name contains PATTERN (e.g.
                                       ycRenderPass::Update) against every other segment of the same
                                       traced frames: words the block reads that another writes (RAW if
                                       the other runs before the block in the frame, WAR after), words
                                       both write (WAW); also between the block's own segments. By the
                                       other side's function; k: how many to show (20).
Words of the game thread's stack (around the segments' stack pointers) are left out.
"""
import os
import struct
import subprocess
import sys
from collections import defaultdict

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MACHO = os.path.join(ROOT, "gamedata", "app", "Contents", "MacOS", "MinaTheHollower")
HEAD = struct.Struct("<8I")
PAGE = 4 + 32 * 4 * 2


def names():
    out = subprocess.run(["nm", "-arch", "arm64", MACHO], capture_output=True, text=True).stdout.splitlines()
    syms = {}
    for line in out:
        p = line.split()
        if len(p) == 3 and p[1] in "tT":
            syms[int(p[0], 16) - 0x100000000] = p[2]
    dem = subprocess.run(["c++filt"], input="\n".join(syms.values()), capture_output=True, text=True).stdout.splitlines()
    return dict(zip(syms.keys(), dem))


class Seg:
    __slots__ = ("frame", "site", "kind", "obj", "sp", "seq", "pages")


def load(path):
    segs = []
    with open(path, "rb") as f:
        data = f.read()
    at = 0
    while at + HEAD.size <= len(data):
        magic, frame, site, kind, obj, sp, seq, n = HEAD.unpack_from(data, at)
        if magic != 0x4D54524D:
            raise SystemExit("bad segment at %d" % at)
        at += HEAD.size
        if at + n * PAGE > len(data):     # (a trace cut while being written: its last segment)
            break
        s = Seg()
        s.frame, s.site, s.kind, s.obj, s.sp, s.seq = frame, site, kind, obj, sp, seq
        s.pages = {}
        for _ in range(n):
            no = struct.unpack_from("<I", data, at)[0]
            r = int.from_bytes(data[at + 4:at + 4 + 128], "little")
            w = int.from_bytes(data[at + 132:at + 132 + 128], "little")
            s.pages[no] = (r, w)
            at += PAGE
        segs.append(s)
    return segs


def drop_stack(segs):
    sps = [s.sp for s in segs if s.sp]
    if not sps:
        return
    lo, hi = (min(sps) - (1 << 20)) >> 12, (max(sps) + (64 << 10)) >> 12
    for s in segs:
        for no in [no for no in s.pages if lo <= no <= hi]:
            del s.pages[no]


def count(pages, which):
    return sum(bin(v[which]).count("1") for v in pages.values())


def overlap(a, b, wa, wb):
    """words with bit wa in a's pages and wb in b's (0: read, 1: written)"""
    n = 0
    small, big = (a, b) if len(a) < len(b) else (b, a)
    for no in small:
        if no in big:
            x = a[no][wa] & b[no][wb]
            if x:
                n += bin(x).count("1")
    return n


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    segs = load(sys.argv[1])
    drop_stack(segs)
    nm = names()
    label = lambda s: "glue" if s.site == 0 else nm.get(s.site, "%#x" % s.site)
    frames = sorted({s.frame for s in segs})
    if sys.argv[2] == "segs":
        for fr in frames:
            by = defaultdict(lambda: [0, 0, 0])
            for s in segs:
                if s.frame == fr:
                    b = by[label(s)]
                    b[0] += 1
                    b[1] += count(s.pages, 0)
                    b[2] += count(s.pages, 1)
            print("== fixed update %d: %d segments" % (fr, sum(v[0] for v in by.values())))
            for name, (n, r, w) in sorted(by.items(), key=lambda x: -(x[1][1] + x[1][2]))[:40]:
                print("%6d  %9d read  %9d written  %s" % (n, r, w, name[:110]))
        return
    if sys.argv[2] == "block":
        pat = sys.argv[3]
        k = int(sys.argv[4]) if len(sys.argv) > 4 else 20
        raw, war, waw = defaultdict(int), defaultdict(int), defaultdict(int)
        own = [0, 0]
        nblock = 0
        for fr in frames:
            fs = [s for s in segs if s.frame == fr]
            blk = [s for s in fs if pat in label(s)]
            nblock += len(blk)
            for b in blk:
                for o in fs:
                    if o is b:
                        continue
                    if pat in label(o):
                        if o.seq > b.seq:
                            own[0] += overlap(b.pages, o.pages, 1, 0) + overlap(b.pages, o.pages, 0, 1)
                            own[1] += overlap(b.pages, o.pages, 1, 1)
                        continue
                    n_rw = overlap(b.pages, o.pages, 0, 1)   # the block reads what o writes
                    n_wr = overlap(b.pages, o.pages, 1, 0)   # o reads what the block writes
                    n_ww = overlap(b.pages, o.pages, 1, 1)
                    key = label(o)
                    if o.seq < b.seq:
                        raw[key] += n_rw + n_ww
                        war[key] += n_wr
                    else:
                        war[key] += n_rw
                        raw[key] += n_wr
                    waw[key] += n_ww
        print("%d segments of %r in %d traced fixed updates" % (nblock, pat, len(frames)))
        print("between the block's own segments: %d words one writes and another reads, %d both write" % tuple(own))
        for title, d in (("the block depends on (written before it, read or written by it; or it writes what a later one reads)", raw),
                         ("a later segment overwrites what the block read (the block must read first, or a copy)", war),
                         ("both write", waw)):
            tot = sum(d.values())
            print("\n== %s: %d words" % (title, tot))
            for name, n in sorted(d.items(), key=lambda x: -x[1])[:k]:
                if n:
                    print("%9d  %s" % (n, name[:110]))
        return
    raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
