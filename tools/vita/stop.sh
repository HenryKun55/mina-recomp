#!/bin/sh
# Closes this port's Vita3K session in this slot's tree (MINA_VITA3K, set by v3k_lock.sh): by pid,
# and only the Vita3K started with this tree's config (other slots run on). Returns once it is gone.
# Outside a slot it refuses: without MINA_VITA3K it would close slot 1, someone else's run.
# By hand: MINA_VITA3K=$HOME/Documents/workspace/games/vita3k-mina[-k] tools/vita/stop.sh
[ -n "${MINA_VITA3K:-}" ] || { echo "stop.sh: no MINA_VITA3K (run inside tools/vita/v3k_lock.sh, or set it to the slot's tree)" >&2; exit 1; }
HERE=$(dirname "$0")
i=0
while p=$("$HERE/v3k_pid.sh"); [ -n "$p" ] && [ $i -lt 50 ]; do
    kill -9 $p 2> /dev/null
    sleep 0.1; i=$((i + 1))
done
exit 0
