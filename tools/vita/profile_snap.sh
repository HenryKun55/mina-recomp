#!/bin/sh
# A whole copy of Vita3K's guest profile: profile_snap.sh PROFILE COPY
# Vita3K rewrites the profile (truncated, then written out) every 5 s while the game runs: a plain
# cp taken during a rewrite lacks rows, and profile.py -b then counts the missing rows' weight
# wrong. So: wait for the next rewrite to start (the file's time or size changes, at most 6 s),
# then until its size has held for 0.2 s and it ends in a whole line, and copy it then. The copy
# stands for the moment of that rewrite (up to 5 s after the call).
P=$1
C=$2
m0=$(stat -f %m:%z "$P" 2> /dev/null)
k=0
until [ "$(stat -f %m:%z "$P" 2> /dev/null)" != "$m0" ]; do
    sleep 0.05; k=$((k + 1))
    [ $k -gt 120 ] && break          # (no rewrite: the game is not running; the file is whole)
done
k=0
s0=-1
while :; do
    sleep 0.2
    s1=$(stat -f %z "$P" 2> /dev/null)
    if [ "$s1" = "$s0" ]; then
        cp "$P" "$C"
        [ "$(tail -c 1 "$C" | od -An -tx1 | tr -d ' ')" = "0a" ] && exit 0
    fi
    s0=$s1
    k=$((k + 1))
    [ $k -gt 50 ] && { echo "profile_snap: no whole copy of $P" >&2; cp "$P" "$C"; exit 1; }
done
