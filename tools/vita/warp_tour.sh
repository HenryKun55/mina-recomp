#!/bin/sh
# One session through several levels (the game's own warp from each to the next): room loads and
# unloads, for crashes, leaks and the natives' checks. Stops at the first level that does not come up.
# usage: [BUILD=dir] [STAY=30] [SECS=3000 (Vita3K's limit)] tools/vita/warp_tour.sh "LEVEL ..." [ENV=VALUE ...]
#        e.g. tools/vita/warp_tour.sh "overworld/hub core/mansion" MINA_VERIFY_UQ=1
set -u
[ -n "${MINA_VITA3K:-}" ] || { echo "$0: no MINA_VITA3K: run it through tools/vita/v3k_lock.sh (a Vita3K slot of its own)" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
LEVELS=$1; shift
V3=${MINA_VITA3K:-$HOME/Documents/workspace/games/vita3k-mina}
D=$V3/fs/ux0/data/mina
BUILD=${BUILD:-$ROOT/build-vita}; export BUILD
{ echo MINA_FPS=1; echo MINA_WARP=1; for kv in "$@"; do echo "$kv"; done; } > "$D/env.txt"
"$ROOT/tools/vita/stop.sh"
rm -f "$D/warp.txt" "$D/mina.log"
(MHZ=${MHZ:-240} GPU_SCALE=0 "$ROOT/tools/run_vita3k.sh" "${SECS:-3000}" > "$BUILD/run.txt" 2>&1 &)
# (a loaded machine starts Vita3K slowly: wait for its process, not a fixed time)
pid=; t=0
until [ -n "$pid" ] || [ $t -gt 180 ]; do
    sleep 1; t=$((t + 1))
    pid=$("$ROOT/tools/vita/v3k_pid.sh" | head -1)
done
[ -n "$pid" ] || { echo "no Vita3K after 180 s"; "$ROOT/tools/vita/stop.sh"; exit 1; }
# (its every line kept in $BUILD/drive.txt: a boot that never reaches the title says why)
# (no title seen: drive.py sends no key and says so; the run ends here, no warp into a screen
# not known)
"$ROOT/tools/vita/drive.py" 300 --until title > "$BUILD/drive.txt" 2>&1
drv=$?
tail -1 "$BUILD/drive.txt"
if [ $drv -ne 0 ]; then
    "$ROOT/tools/vita/stop.sh"
    echo MINA_FPS=1 > "$D/env.txt"
    exit 1
fi
st=0; n=0
for l in $LEVELS; do
    n=$((n + 1))
    echo "levels/$l" > "$D/warp.txt"
    t=0
    until w=$(/usr/bin/grep -ac '^\[warp\] .* -> level' "$D/mina.log" 2>/dev/null); [ "${w:-0}" -ge $n ]; do
        kill -0 "$pid" 2>/dev/null || break
        sleep 1; t=$((t + 1)); [ $t -gt 90 ] && break
    done
    sleep "${STAY:-30}"
    if ! kill -0 "$pid" 2>/dev/null; then echo "$l: the game is gone"; st=1; break; fi
    if [ "$(/usr/bin/grep -ac '^\[warp\] .* -> level' "$D/mina.log")" -lt $n ]; then echo "$l: no warp"; st=1; break; fi
    echo "$l: $(/usr/bin/grep -a '^\[fps\] [0-9]' "$D/mina.log" | tail -1 | cut -c1-190)"
done
[ -n "${SHOT:-}" ] && "$ROOT/tools/vita/vkey.sh" "$SHOT"
"$ROOT/tools/vita/stop.sh"
bad=$(/usr/bin/grep -ac "Invalid read\|Invalid write" "$BUILD/vita3k.log")
echo "invalid memory accesses: $bad; fatal lines: $(/usr/bin/grep -aci 'fatal' "$D/mina.log")"
[ "$bad" -gt 0 ] && st=1
echo MINA_FPS=1 > "$D/env.txt"
exit $st
