#!/bin/sh
# Runs a command holding the Vita3K lock: there is one Vita3K tree (its ux0: env.txt, warp.txt,
# input.txt, mina.log, the installed MINA00001), so only one run at a time. Waits for the lock;
# a lock whose holder is gone is taken over.
# usage: tools/vita/v3k_lock.sh CMD [ARGS...]     e.g. tools/vita/v3k_lock.sh tools/vita/climb_profile.sh OUT
L=${MINA_V3K_LOCK:-/tmp/mina-vita3k.lock}
while ! mkdir "$L" 2> /dev/null; do
    pid=$(cat "$L/pid" 2> /dev/null)
    if [ -n "$pid" ] && ! kill -0 "$pid" 2> /dev/null; then
        rm -rf "$L"
        continue
    fi
    sleep 5
done
echo $$ > "$L/pid"
trap 'rm -rf "$L"' EXIT INT TERM
"$@"
