#!/bin/sh
# Closes this port's Vita3K session in this tree (MINA_VITA3K, set by v3k_lock.sh; default
# vita3k-mina): by pid, and only the Vita3K started with this tree's config (other slots run on)
V3=${MINA_VITA3K:-$HOME/Documents/workspace/games/vita3k-mina}
for p in $(pgrep -f "MacOS/Vita3K -c $V3/config.yml -r MINA00001"); do kill -9 "$p"; done
exit 0
