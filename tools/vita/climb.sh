#!/bin/sh
# The spark tower's climb in Vita3K, the same each run, for measurements (MINA_*_AB lines,
# MINA_BREAKDOWN, MINA_HLECOUNT...): the warp to tower_septemburg, the climb started by
# MINA_TOWER_TEST, the pad (the game's input file: never the user's desktop or keyboard) as
# tools/vita/climb_profile.sh drives it, and the same again at every new attempt, for MEASURE s.
#
# What a run does (seen in the logs, 4 runs): the player rides the device up from -346 through the
# ivy (the heaviest part) to about -293, stands there (player state 25) and the device goes back
# to 0: the player is put back at the bottom (states 98/99/96), MINA_TOWER_TEST burrows it on the
# device again after 600 updates and a new attempt starts (device 1..6). Seldom (1 run in 4) the
# climb goes on to the top (device state 7, y -141). An attempt without the pad keys stops lower
# (about -301 to -308) and later runs had only those after the first: a fixed time past the first
# attempt measured mostly the bottom (fixed updates ~2 ms). Here every attempt gets the keys, so a
# run is attempts alike: the ascent through the ivy, the stand, the way back down; the summary
# lists each attempt's highest point so a run that differs shows.
#
# usage: tools/vita/v3k_lock.sh tools/vita/climb.sh OUT [ENV=VALUE ...]
# env:   BUILD (default build-vita-hot), MEASURE (s of attempts after the first, default 240),
#        START_WAIT (s to wait for the first attempt, default 400),
#        IVY_PROFILE=1: a guest profile of the ascents only: Vita3K's profile copied
#        (tools/vita/profile_snap.sh) when an attempt starts (device state 6, after its keys) and when
#        the player is up at the ivy's top (y >= -294) or the attempt ends; OUT/ivy/a<N>.txt and
#        b<N>.txt each attempt, OUT/ivy-profile.txt their differences summed
#        (tools/vita/profile_sum.py), for tools/vita/profile.py OUT/ivy-profile.txt (no -b)
# out:   OUT/mina.log (all), OUT/climb.log (from the first attempt on), OUT/vita3k.log,
#        OUT/summary.txt (also printed: attempts, fps, the last [lkab] and [hle] reports, invalid)
set -u
[ -n "${MINA_VITA3K:-}" ] || { echo "$0: no MINA_VITA3K: run it through tools/vita/v3k_lock.sh (a Vita3K slot of its own)" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$1; shift
mkdir -p "$OUT"
BUILD=${BUILD:-$ROOT/build-vita-hot}; export BUILD
D=$MINA_VITA3K/fs/ux0/data/mina
KEYS="up:2 left:1.2 left:0.6 left:0.8"
"$ROOT/tools/vita/stop.sh" > /dev/null 2>&1
# (the tour's STAY outlasts the run: it is ended with this script)
STAY=3000 "$ROOT/tools/vita/warp_tour.sh" extra/tower_septemburg MINA_TOWER_TEST=1 MINA_INPUT_FILE=1 "$@" > "$OUT/run.txt" 2>&1 &
wt=$!
trap 'pkill -P $wt 2> /dev/null; kill $wt 2> /dev/null' EXIT
trap 'exit 1' INT TERM
attempts() { grep -ac "device state 6" "$D/mina.log" 2> /dev/null; }
sleep 20
i=0
until [ "$(attempts)" -ge 1 ]; do
    sleep 1; i=$((i + 1))
    [ $i -gt "${START_WAIT:-400}" ] && { echo "the climb did not start" | tee "$OUT/summary.txt"; cp "$D/mina.log" "$OUT/" 2> /dev/null; "$ROOT/tools/vita/stop.sh"; exit 1; }
done
t0=$(date +%s)
seen=0
P=$BUILD/vita3k-profile.txt
[ -n "${IVY_PROFILE:-}" ] && mkdir -p "$OUT/ivy"
while [ $(($(date +%s) - t0)) -lt "${MEASURE:-240}" ]; do
    a=$(attempts)
    if [ "$a" -gt "$seen" ]; then
        seen=$a
        "$ROOT/tools/vita/vkey.sh" "" $KEYS
        if [ -n "${IVY_PROFILE:-}" ]; then
            n=$(grep -an "device state 6" "$D/mina.log" | tail -1 | cut -d: -f1)
            "$ROOT/tools/vita/profile_snap.sh" "$P" "$OUT/ivy/a$a.txt"
            k=0
            until tail -n +"$n" "$D/mina.log" | awk '/player state/ && $7 + 0 >= -294 { f = 1 } /device state [0-57]/ { f = 1 } END { exit !f }'; do
                sleep 0.5; k=$((k + 1)); [ $k -gt 120 ] && break
            done
            "$ROOT/tools/vita/profile_snap.sh" "$P" "$OUT/ivy/b$a.txt"
        fi
    fi
    sleep 1
done
cp "$D/mina.log" "$OUT/mina.log"
"$ROOT/tools/vita/stop.sh" > /dev/null 2>&1
sleep 2
cp "$BUILD/vita3k.log" "$OUT/vita3k.log" 2> /dev/null
[ -n "${IVY_PROFILE:-}" ] && python3 "$ROOT/tools/vita/profile_sum.py" "$OUT/ivy" > "$OUT/ivy-profile.txt"
L=$OUT/mina.log
n6=$(grep -an "device state 6" "$L" | head -1 | cut -d: -f1)
sed -n "${n6},\$p" "$L" > "$OUT/climb.log"
{
    awk '/device state 6/ { if (n) printf " %.1f", top; n++; top = -1000 }
         /player state/ && n { y = $7 + 0; if (y > top) top = y }
         /device state 7/ { top7 = 1 }
         END { printf " %.1f\n", top; printf "attempts: %d%s\n", n, top7 ? " (one reached the top, device state 7)" : "" }' \
        "$OUT/climb.log" | sed '1s/^/highest point of each attempt:/'
    grep -a '^\[fps\] [0-9]' "$OUT/climb.log" | awk '{ f += $2; n++ } END { if (n) printf "fps from the first attempt on: %.1f mean of %d reports\n", f / n, n }'
    grep -a '^\[lkab\]' "$OUT/climb.log" | tail -20
    grep -a '^\[hle\] .* per presented frame:' "$OUT/climb.log" | tail -2 | cut -c1-400
    echo "invalid: $(grep -ac 'Invalid read\|Invalid write' "$OUT/vita3k.log")"
} | tee "$OUT/summary.txt"
