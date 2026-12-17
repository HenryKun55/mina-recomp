#!/usr/bin/env python3
"""A console run's numbers from its mina.log (tools/vita/tower_console.sh finish; any MINA_FPS log).

usage: python3 tools/vita/console_summary.py mina.log

Stretches (each MINA_FPS report is ~2 s):
  steady  after the last warp (its first two reports, the load, left out), up to the first climb
          attempt (the tower's base, or the whole level when the log has no "[tower] device
          state 6", i.e. no MINA_TOWER_TEST)
  climb   the longest climb attempt: from "[tower] device state 6" (the device rides up) to the
          device's next state 0 or -1 (the climb over, or given up). An attempt can end in a
          second or two (state 6, then -1 and 0: the player fell off and MINA_TOWER_TEST starts
          another); every attempt is listed with its length, and each other one of 10 s or more
          gets a stretch of its own ("climb, attempt N")
For each: fps (mean, median, the worst report), ms a frame, fixed updates a frame and their ms,
and the worst stretch of 3 reports in a row (of all of them when fewer). With MINA_BREAKDOWN the
last [bd] per-frame and medians lines of the stretch are shown too. Lines may carry
MINA_LOG_TIME's time first (then attempts are timed by it, else by their reports)."""
import re
import sys

FPS = re.compile(r'\[fps\] ([\d.]+) fps, ([\d.]+) ms/frame \(worst ([\d.]+)\).*?'
                 r'([\d.]+) updates \(([\d.]+) ms\), ([\d.]+) fixed updates \(([\d.]+) ms\)')
STATE = re.compile(r'\[tower\] device state (-?\d+)')
TIME = re.compile(r'^\s*(\d+\.\d+) ')


def attempts(lines, start):
    """(lo, hi, top) of each climb attempt after line start: state 6 to the next state 0 or -1"""
    out = []
    lo = None
    top = False
    for i in range(start, len(lines)):
        m = STATE.search(lines[i])
        if not m:
            continue
        st = int(m.group(1))
        if st == 6 and lo is None:
            lo, top = i, False
        elif st == 7 and lo is not None:
            top = True
        elif st in (0, -1) and lo is not None:
            out.append((lo, i, top))
            lo = None
    if lo is not None:
        out.append((lo, len(lines), top))
    return out


def seconds(lines, lo, hi):
    a, b = TIME.match(lines[lo]), TIME.match(lines[min(hi, len(lines) - 1)])
    if a and b:
        return float(b.group(1)) - float(a.group(1))
    return 2.0 * sum(1 for s in lines[lo:hi] if FPS.search(s))


def stretch(name, lines, lo, hi, skip_load=False):
    rep = []
    bd = []
    for s in lines[lo:hi]:
        m = FPS.search(s)
        if m:
            rep.append([float(x) for x in m.groups()])
        elif '[bd] per frame' in s or '[bd] medians' in s:
            bd.append(s.strip())
    if skip_load and len(rep) > 4:
        rep = rep[2:]          # (the first two: the level's load)
    if not rep:
        print('%s: no [fps] reports' % name)
        return
    fps = sorted(r[0] for r in rep)
    n = len(rep)
    w = min(3, n)
    mean = lambda k: sum(r[k] for r in rep) / n
    win = min(sum(r[0] for r in rep[i:i + w]) / w for i in range(n - w + 1))
    print('%s: %d reports (~%d s): %.1f fps mean, %.1f median, %.1f worst report, worst %d in a row %.1f; '
          '%.1f ms a frame (worst frame %.0f ms); %.2f fixed updates a frame, %.1f ms of them; '
          '%.2f updates, %.1f ms' % (
              name, n, n * 2, mean(0), fps[n // 2], fps[0], w, win, mean(1), max(r[2] for r in rep),
              mean(5), mean(6), mean(3), mean(4)))
    for s in bd[-2:]:
        print('  ' + s[:300])


def main(path):
    lines = open(path, 'rb').read().decode('latin-1').splitlines()
    start = 0
    for i, s in enumerate(lines):
        if '[warp]' in s and '-> level' in s:
            start = i
    warps = [s.split('[warp]')[1].strip() for s in lines if '[warp]' in s and '-> level' in s]
    print('warps: %s' % ('; '.join(warps) if warps else 'none'))
    fatal = [s for s in lines if re.search(r'(^|\] |^ *[\d.]+ )fatal:', s)]
    print('fatal lines: %d%s' % (len(fatal), (' (' + fatal[0].strip()[:160] + ')') if fatal else ''))
    att = attempts(lines, start)
    if not att:
        print('no "[tower] device state 6" after the warp: one stretch (no climb marker)')
        stretch('steady', lines, start, len(lines), True)
        return
    stretch('steady', lines, start, att[0][0], True)
    secs = [seconds(lines, lo, hi) for lo, hi, _ in att]
    print('climb attempts: %s' % ', '.join('%d: %.1f s%s' % (k + 1, secs[k], ' (top)' if att[k][2] else '')
                                           for k in range(len(att))))
    best = max(range(len(att)), key=lambda k: secs[k])
    stretch('climb (attempt %d, the longest)' % (best + 1), lines, att[best][0], att[best][1])
    for k in range(len(att)):
        if k != best and secs[k] >= 10:
            stretch('climb, attempt %d' % (k + 1), lines, att[k][0], att[k][1])


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
