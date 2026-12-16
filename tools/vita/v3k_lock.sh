#!/bin/sh
# Runs a command in a Vita3K slot of its own: slot 1 is the tree vita3k-mina, slot k its copy
# vita3k-mina-k (made on first use, an APFS clone). Each tree has its own ux0: (env.txt, warp.txt,
# input.txt, mina.log, the installed MINA00001) and its own Vita3K process, so up to
# MINA_V3K_SLOTS runs go at once (default 3). Waits for a free slot; a slot whose holder is gone
# is taken over. The command gets MINA_VITA3K (its tree) and MINA_V3K_SLOT; every Vita3K script
# matches only its own tree's Vita3K.
# Profiles count guest instructions and the checks compare bytes, so runs side by side do not
# change what they measure (only the wall time).
# usage: tools/vita/v3k_lock.sh CMD [ARGS...]     e.g. tools/vita/v3k_lock.sh tools/vita/climb_profile.sh OUT
N=${MINA_V3K_SLOTS:-3}
BASE=${MINA_V3K_LOCK:-/tmp/mina-vita3k.lock}
TREE=$HOME/Documents/workspace/games/vita3k-mina
while :; do
    k=1
    while [ $k -le "$N" ]; do
        L=$BASE; [ $k -gt 1 ] && L=$BASE.$k
        if mkdir "$L" 2> /dev/null; then break 2; fi
        pid=$(cat "$L/pid" 2> /dev/null)
        if [ -n "$pid" ] && ! kill -0 "$pid" 2> /dev/null && mkdir "$L.take" 2> /dev/null; then
            # one waiter takes a dead holder's slot over: the pid read again under $L.take, so a
            # slot another waiter just took is never removed
            [ "$(cat "$L/pid" 2> /dev/null)" = "$pid" ] && rm -rf "$L"
            rmdir "$L.take"
            continue
        fi
        k=$((k + 1))
    done
    sleep 5
done
echo $$ > "$L/pid"
trap 'rm -rf "$L"' EXIT INT TERM
V3=$TREE; [ $k -gt 1 ] && V3=$TREE-$k
if [ ! -d "$V3" ]; then
    cp -cR "$TREE" "$V3.tmp" && rm -f "$V3.tmp/fs/ux0/data/mina/"*.ppm && mv "$V3.tmp" "$V3"
fi
MINA_VITA3K=$V3; MINA_V3K_SLOT=$k; export MINA_VITA3K MINA_V3K_SLOT
echo "[v3k_lock] slot $k: $V3" >&2
"$@"
