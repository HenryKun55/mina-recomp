#!/usr/bin/env python3
"""
Drives a running Vita3K session of the game to gameplay by looking at its
window: each screenshot is matched against reference thumbnails (48x27 gray,
in build/vita-screens/<state>.png: made from screenshots of the game, never
committed) and the state's keys are sent (tools/vita/vkey.sh: arrows = d-pad,
x = cross, enter = start). Unknown screens (intro, letter, loading) get
"cross, hold start" (shows the skip prompt, then skips). Ends at "[play]" in
the game log.

usage: tools/vita/drive.py [timeout seconds] [--until state]
       (--until title: stops at the title screen, e.g. to warp from there)
"""
import os
import shutil, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
V3 = os.environ.get("MINA_VITA3K", os.path.expanduser("~/Documents/workspace/games/vita3k-mina"))
LOG = os.path.join(V3, "fs/ux0/data/mina/mina.log")
REF = os.path.join(ROOT, "build/vita-screens")
VKEY = os.path.join(ROOT, "tools/vita/vkey.sh")
V3PID = os.path.join(ROOT, "tools/vita/v3k_pid.sh")
TMP = os.path.join(ROOT, "build/drive-shot-%s.png" % os.environ.get("MINA_V3K_SLOT", "1"))
ACTIONS = {
    "title": ["x", "wait:3"],
    "name": ["x", "down", "down", "down", "down", "right", "x", "wait:3"],
    "profile": ["x", "wait:2"],
    "confirm": ["x", "wait:6"],
}

def gray(path):
    crop = "+0+64"                     # (the window's title bar)
    out = subprocess.run(["magick", path, "-crop", crop, "+repage", "-resize", "48x27!", "-colorspace", "Gray",
                          "-depth", "8", "gray:-"], capture_output=True).stdout
    return out

def in_play():
    try:
        with open(LOG, "rb") as f:
            return b"[play] gameplay" in f.read()   # (anywhere: MINA_LOG_TIME puts the time first)
    except OSError:
        return False

def main():
    args = sys.argv[1:]
    until = None
    if "--until" in args:
        k = args.index("--until")
        until = args[k + 1]
        del args[k:k + 2]
    limit = float(args[0]) if args else 900
    refs = {}
    for name in ACTIONS:
        p = os.path.join(REF, name + ".png")
        if os.path.exists(p):
            refs[name] = subprocess.run(["magick", p, "-depth", "8", "gray:-"], capture_output=True).stdout
    start = time.time()
    nopic = 0
    while time.time() - start < limit:
        if not subprocess.run([V3PID], capture_output=True).stdout.strip():
            print("no Vita3K running", file=sys.stderr)
            return 2
        if in_play():
            print("gameplay after %d s" % (time.time() - start))
            return 0
        # (vkey.sh writes no picture while the window is not up: the last run's, left here, was
        # taken for this one's title screen right after the start)
        try:
            os.remove(TMP)
        except OSError:
            pass
        subprocess.run([VKEY, TMP])
        if not os.path.exists(TMP):
            # (said every 20 s: a run that never reaches the title shows why - in 3 climbs of
            # 2026-12-17 01:46-01:59 no picture came for 240 s, the game running, and nothing said so)
            nopic += 1
            if nopic % 10 == 1:
                ids = subprocess.run([os.path.join(ROOT, "build", "winid")], capture_output=True, text=True).stdout
                pid = subprocess.run([V3PID], capture_output=True, text=True).stdout.split()
                mine = [l for l in ids.splitlines() if pid and l.split()[1:2] == pid[:1]]
                print("[drive] %4ds no picture of the window (Vita3K %s; its windows: %s)" %
                      (time.time() - start, pid[0] if pid else "?", "; ".join(mine) or "none"), flush=True)
            time.sleep(2)
            continue
        g = gray(TMP)
        best, dist = None, 1e9
        for name, r in refs.items():
            if len(r) == len(g):
                d = sum(abs(a - b) for a, b in zip(r, g)) / len(g)
                if d < dist:
                    best, dist = name, d
        state = best if dist < 15 else None
        print("[drive] %4ds %s (%.1f)" % (time.time() - start, state or "other, nearest " + str(best), dist), flush=True)
        if until and state == until:
            print("%s after %d s" % (until, time.time() - start))
            return 0
        if until == "title":
            # Only looked at, never pressed, until the screen asked for is seen (under 15 from its
            # reference): on 2026-12-17/18 a title still fading in (25-33 from its reference, the
            # machine loaded) took the blind "x, start" of an unknown screen, which chose the
            # title's first item: a new game (name, profile, its intro) or the save's game, the
            # pause menu open; the climb then stood there with no warp. The title comes by itself
            # (7-25 s after the boot); a screen not known is kept and the run ends at the timeout.
            if not state:
                shutil.copyfile(TMP, TMP[:-4] + "-other.png")
            time.sleep(1)
            continue
        if state:
            subprocess.run([VKEY, ""] + ACTIONS[state])
        else:
            # (the last screen known as none of the references, kept: a boot stuck on one shows it)
            shutil.copyfile(TMP, TMP[:-4] + "-other.png")
            subprocess.run([VKEY, "", "x", "wait:0.5", "enter:3", "wait:2"])
    if until == "title":
        print("ABORT: no %s screen seen in %d s (no key sent; the last unknown screen: %s)" %
              (until, limit, TMP[:-4] + "-other.png"), file=sys.stderr)
        return 3
    print("no gameplay after %d s" % limit, file=sys.stderr)
    return 1

if __name__ == "__main__":
    sys.exit(main())
