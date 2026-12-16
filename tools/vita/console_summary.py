#!/usr/bin/env python3
"""A console run's numbers from its mina.log (tools/vita/tower_console.sh finish; any MINA_FPS log).

usage: python3 tools/vita/console_summary.py mina.log

Stretches (each MINA_FPS report is ~2 s):
  steady  after the last warp (its first two reports, the load, left out), up to the climb (the tower's base, or the whole level when the
          log has no "[tower] device state 6", i.e. no MINA_TOWER_TEST)
  climb   from "[tower] device state 6" (the climb started) to the device's next state 0
          (the climb over), the heaviest part of the game
For each: fps (mean, median, the worst report), ms a frame, fixed updates a frame and their ms,
and the worst stretch of 3 reports in a row. With MINA_BREAKDOWN the last [bd] per-frame and
medians lines of the stretch are shown too. Lines may carry MINA_LOG_TIME's time first."""
import re
import sys

FPS = re.compile(r'\[fps\] ([\d.]+) fps, ([\d.]+) ms/frame \(worst ([\d.]+)\).*?'
                 r'([\d.]+) updates \(([\d.]+) ms\), ([\d.]+) fixed updates \(([\d.]+) ms\)')


def main(path):
    lines = open(path, 'rb').read().decode('latin-1').splitlines()
    start = 0
    for i, s in enumerate(lines):
        if '[warp]' in s and '-> level' in s:
            start = i
    marks = [i for i in range(start, len(lines)) if '[tower] device state 6' in lines[i]]
    climb_lo = marks[0] if marks else None
    climb_hi = len(lines)
    if climb_lo is not None:
        for i in range(climb_lo + 1, len(lines)):
            if re.search(r'\[tower\] device state 0\b', lines[i]):
                climb_hi = i
                break
    warps = [s.split('[warp]')[1].strip() for s in lines if '[warp]' in s and '-> level' in s]
    print('warps: %s' % ('; '.join(warps) if warps else 'none'))
    fatal = [s for s in lines if re.search(r'(^|\] |^ *[\d.]+ )fatal:', s)]
    print('fatal lines: %d%s' % (len(fatal), (' (' + fatal[0].strip()[:160] + ')') if fatal else ''))
    stretches = [('steady', start, climb_lo if climb_lo is not None else len(lines))]
    if climb_lo is not None:
        stretches.append(('climb', climb_lo, climb_hi))
    else:
        print('no "[tower] device state 6" after the warp: one stretch (no climb marker)')
    for name, lo, hi in stretches:
        rep = []
        bd = []
        for s in lines[lo:hi]:
            m = FPS.search(s)
            if m:
                rep.append([float(x) for x in m.groups()])
            elif '[bd] per frame' in s or '[bd] medians' in s:
                bd.append(s.strip())
        if name == 'steady' and len(rep) > 4:
            rep = rep[2:]          # (the first two: the level's load)
        if not rep:
            print('%s: no [fps] reports' % name)
            continue
        fps = sorted(r[0] for r in rep)
        n = len(rep)
        mean = lambda k: sum(r[k] for r in rep) / n
        win = min((sum(r[0] for r in rep[i:i + 3]) / 3, i) for i in range(max(1, n - 2)))
        print('%s: %d reports (~%d s): %.1f fps mean, %.1f median, %.1f worst report, worst 3 in a row %.1f; '
              '%.1f ms a frame (worst frame %.0f ms); %.2f fixed updates a frame, %.1f ms of them; '
              '%.2f updates, %.1f ms' % (
                  name, n, n * 2, mean(0), fps[n // 2], fps[0], win[0], mean(1), max(r[2] for r in rep),
                  mean(5), mean(6), mean(3), mean(4)))
        for s in bd[-2:]:
            print('  ' + s[:300])


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
