#!/usr/bin/env python3
"""Reads the game thread's memory trace (runtime/src/memtrace.c, a MINA_MEMTRACE build).

memtrace.py TRACE segs                 per traced fixed update: each site's segments, words read / written
memtrace.py TRACE pslot               PhysicsManager::Update's phase 3 (physupd.c, sites 0xf0b000..2): each live
                                       slot's work by component; the components that move (ApplyMoveXY/Z) against
                                       each other and the rest: the words they share
memtrace.py TRACE rmp [k]              the tower remap prepass's first parts (site 0xf0a001) against what the prepass
                                       moves them ahead of or alongside: the words they would share (0: independent)
memtrace.py TRACE urf [k]              TowerScrollingBg::Update's UpdateRenderFrame calls (sites 0xf0c001/2):
                                       moved after the loop and alongside each other, the words they would
                                       share; where they write (their anim or elsewhere)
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
    if sys.argv[2] == "pslot":
        # phase 3 of PhysicsManager::Update: a slot's segments (0xf0b000, its ApplyMoveXY 0xf0b001 and
        # ApplyMoveZ 0xf0b002 nested, the rest of the slot after them) merged by component. A mover
        # (one with an ApplyMove) against every other component of the frame: words one writes that
        # the other reads or writes (either way: the order of the two would matter)
        sites = {0xf0b000, 0xf0b001, 0xf0b002}
        for fr in frames:
            objs, movers = {}, set()
            for sg in segs:
                if sg.frame != fr or sg.site not in sites:
                    continue
                d = objs.setdefault(sg.obj, {})
                for no, (r, w) in sg.pages.items():
                    a = d.get(no, (0, 0))
                    d[no] = (a[0] | r, a[1] | w)
                if sg.site != 0xf0b000:
                    movers.add(sg.obj)
            if not movers:
                continue
            mm = mo = 0
            mm_words = mo_words = 0
            pairs = []
            ml = sorted(movers)
            for i, m in enumerate(ml):
                for o, od in objs.items():
                    if o == m or (o in movers and o < m):
                        continue
                    n = overlap(objs[m], od, 1, 0) + overlap(objs[m], od, 1, 1) + overlap(objs[m], od, 0, 1)
                    if n:
                        if o in movers:
                            mm += 1
                            mm_words += n
                            pairs.append((n, m, o))
                        else:
                            mo += 1
                            mo_words += n
            print("frame %d: %d slots, %d movers; mover pairs sharing words %d (%d words), mover-other pairs %d (%d words)"
                  % (fr, len(objs), len(movers), mm, mm_words, mo, mo_words))
            for n, m, o in sorted(pairs, reverse=True)[:5]:
                pages = sorted(no for no in objs[m] if no in objs[o] and
                               (objs[m][no][1] & (objs[o][no][0] | objs[o][no][1]) or objs[m][no][0] & objs[o][no][1]))
                print("   %#x / %#x: %d words, pages %s" % (m, o, n, " ".join("%#x" % (no << 12) for no in pages[:6])))
        return
    if sys.argv[2] == "rmp":
        # the tower remap's prepass (tower.c, rmp_prepass): each per-thing call's first part (site
        # 0xf0a001: the new position and RefreshWorldTransform) moved before the set's loop and run on
        # two cores. Against every other segment of the remap's stretch of the frame (from its first
        # per-thing segment to its last: the other things' parts, the loop's code, the other first
        # parts) that it is moved ahead of or alongside (the segments before it, the other first parts):
        # words the first part writes that another reads or writes, words it reads that another
        # writes. 0 of each: the first parts can run first, in any order, on any core.
        k = int(sys.argv[3]) if len(sys.argv) > 3 else 20
        thing = 0x721200     # ApplyPositionRemapping(float, float, GameComponent*, ...): the per-thing call
        rm = set(range(0xf0a001, 0xf0a008))
        nfr = nset = npart = nempty = 0
        bad_w, bad_r = defaultdict(int), defaultdict(int)
        for fr in frames:
            fs = sorted((s for s in segs if s.frame == fr), key=lambda s: s.seq)
            idx = [i for i, s in enumerate(fs) if s.site == thing or s.site in rm]
            if not idx:
                continue
            nfr += 1
            span = fs[idx[0]:idx[-1] + 1]
            parts = [s for s in span if s.site == 0xf0a001]
            npart += len(parts)
            for p in parts:
                if not any(v[1] for v in p.pages.values()):
                    nempty += 1
                for o in span:
                    # what the prepass changes: p runs before the segments of the stretch that came
                    # before it (the earlier things' other parts, the loop's code) and alongside the
                    # other first parts; the segments after it stay after it
                    if o is p or (o.seq > p.seq and o.site != 0xf0a001):
                        continue
                    a = overlap(p.pages, o.pages, 1, 0) + overlap(p.pages, o.pages, 1, 1)   # p writes, o reads/writes
                    b = overlap(p.pages, o.pages, 0, 1)                                     # p reads, o writes
                    if a:
                        bad_w[label(o)] += a
                    if b:
                        bad_r[label(o)] += b
        print("%d traced fixed updates with the remap, %d first parts (%d writing nothing)" % (nfr, npart, nempty))
        for title, d in (("words a first part writes that a segment it is moved ahead of or alongside reads or writes", bad_w),
                         ("words a first part reads that a segment it is moved ahead of or alongside writes", bad_r)):
            print("\n== %s: %d" % (title, sum(d.values())))
            for name, n in sorted(d.items(), key=lambda x: -x[1])[:k]:
                print("%9d  %s" % (n, name[:110]))
        return
    if sys.argv[2] == "urf":
        # TowerScrollingBg::Update's calls where something moved (game.c, tower_full, a MINA_MEMTRACE
        # build): its UpdateRenderFrame calls (site 0xf0c001, the anim the object; with the frame's
        # InitTexture / InitVerts inside them, when they ran, merged in), its palette Sets (0xf0c002)
        # and its own code between them (0x721e44). Can the UpdateRenderFrames run after the loop, two
        # at a time? Each Update is either one with an anim called twice, a Set or a frame set up the
        # first time (InitTexture / InitVerts) -- run as the game's, in order -- or not; in those not:
        # against what each call would be moved after (the loop's code after it) and alongside (the
        # other calls): words it writes that the other reads or writes, words it reads that the other
        # writes (0: they can). And where a call writes: its own anim (obj .. obj + 0x400) or elsewhere.
        k = int(sys.argv[3]) if len(sys.argv) > 3 else 15
        UPD, URF, SET, ITEX, IVERT = 0x721e44, 0xf0c001, 0xf0c002, 0xd24ac, 0xd22f0
        inside = (URF, SET, ITEX, IVERT)
        stats = defaultdict(int)
        later, along = defaultdict(int), defaultdict(int)
        own_w = other_w = 0
        hot = defaultdict(int)
        def words(pg, mask):
            out = []
            while mask:
                b = mask & -mask
                out.append((pg << 12) + (b.bit_length() - 1) * 4)
                mask ^= b
            return out
        def shared(a, b):
            """word addresses a writes that b reads or writes, or a reads that b writes"""
            out = []
            for no, (ar, aw) in a.items():
                if no in b:
                    br, bw = b[no]
                    m = (aw & (br | bw)) | (ar & bw)
                    if m:
                        out += words(no, m)
            return out
        def merge(d, pages):
            for no, (r, w) in pages.items():
                x = d.get(no, (0, 0))
                d[no] = (x[0] | r, x[1] | w)
        for fr in frames:
            fs = sorted((s for s in segs if s.frame == fr), key=lambda s: s.seq)
            i = 0
            while i < len(fs):
                if not (fs[i].site == UPD and fs[i].kind == 0):
                    i += 1
                    continue
                j = i + 1
                while j < len(fs) and (fs[j].site in inside or (fs[j].site == UPD and fs[j].kind == 2)):
                    j += 1
                span = fs[i:j]
                i = j
                # units: [kind, obj, pages, rare]; a call's pieces (its kind 2 rest, InitTexture/Verts) merged
                units = []
                for sg in span:
                    if sg.kind == 0 and sg.site in (URF, SET):
                        units.append([sg.site, sg.obj, {}, 0])
                    elif sg.site in (ITEX, IVERT) or (sg.kind == 2 and sg.site in (URF, SET)):
                        if units and units[-1][0] in (URF, SET):
                            # (the recompiled UpdateRenderFrame calls them each time; they return at once on
                            # the frame's flag 4 / 2: a frame set up is one where they write)
                            if sg.site in (ITEX, IVERT) and any(w for r, w in sg.pages.values()):
                                units[-1][3] |= 1 if sg.site == ITEX else 2
                        else:
                            units.append([sg.site, sg.obj, {}, 0])
                    else:
                        units.append([UPD, 0, {}, 0])
                    merge(units[-1][2], sg.pages)
                us = [u for u in units if u[0] == URF]
                if not us:
                    continue
                objs = defaultdict(int)
                for u in us:
                    objs[u[1]] += 1
                dup = any(v > 1 for v in objs.values())
                nset = sum(1 for u in units if u[0] == SET)
                tex = sum(1 for u in us if u[3] & 1)
                vert = sum(1 for u in us if u[3] & 2)
                stats["updates"] += 1
                stats["calls"] += len(us)
                stats["sets"] += nset
                stats["init texture"] += tex
                stats["init verts"] += vert
                serial = dup or nset or tex or vert
                stats["serial updates" if serial else "parallel updates"] += 1
                stats["serial calls" if serial else "parallel calls"] += len(us)
                # as game.c's tower_full runs them: the calls are put off until the first Set, call with
                # InitTexture / InitVerts, or anim called again (T); those put off run there (in order if
                # T is one of those, else at the end on two cores); from T on, all in their places
                seen, T = set(), len(units)
                for y, o in enumerate(units):
                    if o[0] == SET or (o[0] == URF and (o[3] or o[1] in seen)):
                        T = y
                        break
                    if o[0] == URF:
                        seen.add(o[1])
                head = units[:T]
                put_off = [u for u in head if u[0] == URF]
                stats["put off" if not serial else "put off before a serial one"] += len(put_off)
                for u in put_off:
                    for no, (r, w) in u[2].items():
                        for a in words(no, w):
                            if u[1] <= a < u[1] + 0x400:
                                own_w += 1
                            else:
                                other_w += 1
                    ux = head.index(u)
                    for y, o in enumerate(head):
                        if o is u:
                            continue
                        if o[0] == URF:
                            if y < ux or serial:
                                continue
                            sh = set(shared(u[2], o[2]) + shared(o[2], u[2]))
                            if sh:
                                along["UpdateRenderFrame / UpdateRenderFrame"] += len(sh)
                        elif y > ux:
                            sh = set(shared(u[2], o[2]))
                            if sh:
                                later["the loop's own code" + (" (before a serial one)" if serial else "")] += len(sh)
                        else:
                            continue
                        for a in sh:
                            hot[a] += 1
        print("%(updates)d Updates where something moved traced, %(calls)d UpdateRenderFrame calls, %(sets)d palette Sets, "
              "%(init texture)d calls with InitTexture writing, %(init verts)d with InitVerts writing" % stats)
        print("run as the game's (an anim twice, a Set, a frame set up): %d Updates (%d calls); the others: %d Updates (%d calls)"
              % (stats["serial updates"], stats["serial calls"], stats["parallel updates"], stats["parallel calls"]))
        print("calls put off: %d in the others (to two cores), %d before the first serial one of an Update (run in order there)"
              % (stats["put off"], stats["put off before a serial one"]))
        print("words the calls put off write: %d in their own anim (obj .. +0x400), %d elsewhere" % (own_w, other_w))
        for title, d in (("the calls put off, moved after the loop's code: words shared", later),
                         ("in the others, alongside each other: words shared", along)):
            print("\n== %s: %d" % (title, sum(d.values())))
            for name, n in sorted(d.items(), key=lambda x: -x[1]):
                print("%9d  %s" % (n, name))
        if hot:
            print("\n== the words shared most (calls)")
            for a, n in sorted(hot.items(), key=lambda x: -x[1])[:k]:
                print("  %#010x  %d" % (a, n))
        return
    raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
