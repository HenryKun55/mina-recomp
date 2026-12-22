#!/bin/sh
# The spark tower's climb in Vita3K, the same each time, and a guest profile of it: the warp to
# tower_septemburg, the climb started by MINA_TOWER_TEST, the pad driven up to the ivy (the
# heaviest part), a profile of the game thread taken there.
#
# usage: tools/vita/climb_profile.sh OUTDIR [ENV=VALUE ...]
#        OUTDIR gets p0.txt / p1.txt (the cumulative profile before and after the measured part),
#        top.txt (tools/vita/profile.py of the difference, the game thread), fps.txt (MINA_FPS
#        lines of the measured part), ivy.png
# env:   BUILD (default build-vita-hot), MEASURE (seconds measured at the ivy, default 6),
#        THREAD (the game thread's id in the profile, default 281),
#        START_WAIT (seconds to wait for the climb to start, default 240)
set -u
[ -n "${MINA_VITA3K:-}" ] || { echo "$0: no MINA_VITA3K: run it through tools/vita/v3k_lock.sh (a Vita3K slot of its own)" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$1; shift
mkdir -p "$OUT"
BUILD=${BUILD:-$ROOT/build-vita-hot}; export BUILD
D=${MINA_VITA3K:-$HOME/Documents/workspace/games/vita3k-mina}/fs/ux0/data/mina
P=$BUILD/vita3k-profile.txt
"$ROOT/tools/vita/stop.sh" > /dev/null 2>&1
STAY=${STAY:-90} "$ROOT/tools/vita/warp_tour.sh" extra/tower_septemburg MINA_TOWER_TEST=1 MINA_INPUT_FILE=1 "$@" > "$OUT/run.txt" 2>&1 &
wt=$!
# The tour stays on (its STAY) past the measure: it ends with this script. Left on, it outlived the
# slot's lock and, its STAY over, closed the slot's Vita3K (stop.sh) and rewrote env.txt: the next
# run's ("the game is gone", "the climb did not start").
trap 'pkill -P $wt 2> /dev/null; kill $wt 2> /dev/null' EXIT
trap 'exit 1' INT TERM
sleep 20
i=0
until grep -aq "device state 6" "$D/mina.log" 2> /dev/null; do
    sleep 1; i=$((i + 1))
    # (the tour gone before the climb: its drive saw no title and sent no key - said at once)
    kill -0 $wt 2> /dev/null || i=99999
    [ $i -gt ${START_WAIT:-240} ] && { echo "the climb did not start ($(grep -c '^\[warp\]' "$D/mina.log" 2> /dev/null) warps; the drive's last: $(tail -1 "$BUILD/drive.txt" 2> /dev/null))" >&2; "$ROOT/tools/vita/stop.sh"; exit 1; }
done
"$ROOT/tools/vita/vkey.sh" "" up:2 left:1.2 left:0.6
"$ROOT/tools/vita/profile_snap.sh" "$P" "$OUT/p0.txt"
n0=$(wc -l < "$D/mina.log" | tr -d " ")
"$ROOT/tools/vita/vkey.sh" "$OUT/ivy.png" left:0.8 "wait:${MEASURE:-6}"
"$ROOT/tools/vita/profile_snap.sh" "$P" "$OUT/p1.txt"
tail -n +"$n0" "$D/mina.log" | grep -a '^\[fps\]' > "$OUT/fps.txt"
grep -a "player state" "$D/mina.log" | tail -1
"$ROOT/tools/vita/stop.sh" > /dev/null 2>&1
python3 "$ROOT/tools/vita/profile.py" -b "$OUT/p0.txt" -t "${THREAD:-281}" "$OUT/p1.txt" 60 > "$OUT/top.txt"
head -45 "$OUT/top.txt" | cut -c1-120
