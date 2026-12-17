#!/bin/sh
# The tower test on the console, the same each time: a save known to load into play, the
# game's own warp to the spark tower once a save is in play (MINA_WARP, runtime/src/game.c), the
# person playing the climb. The console's own save is kept aside and put back after.
#
# usage: tools/vita/tower_console.sh IP prepare   the console's saves -> $SAVES/vita-<time>;
#                                                 $SAVES/tower-test -> the console; env.txt
#                                                 (MINA_WARP=play and the timers: $TIMERS) and
#                                                 warp.txt (the tower)
#        tools/vita/tower_console.sh IP finish    the run's log -> $BUILD/vita-tower-<time>.log
#                                                 and its summary; the console's saves put back
#                                                 (the newest $SAVES/vita-*), env.txt as before
# env:   SAVES  where saves are kept (default ../mina-saves next to the repo)
#        LEVEL  the warp's level (default levels/extra/tower_septemburg)
#        BUILD  Vita build directory (default build-vita-hot)
#        TIMERS the analyses on (default: frame times, log times, the world step's parts,
#               GameAnim::PostUpdate, physics queries; none of them turns a fast path off)
#        BREAKDOWN=1  MINA_BREAKDOWN too (the game thread's time by part, with timers of its
#               own: a run of its own, not the one whose fps is quoted)
#        TOWER_TEST=1 MINA_TOWER_TEST too (the climb starts by itself at the tower's device and
#               the log marks it, "[tower] device state 6": the summary's climb stretch)
#        ENV    more KEY=VALUE lines for env.txt, space-separated (a key given here: its other
#               lines left out, the console's own included), e.g. ENV=MINA_AFFINITY=dec=4
# prepare stops if the console's eboot is not this build's (its size against $BUILD/eboot.bin:
# tools/vita/deploy_ftp.sh IP eboot first). finish puts back exactly the saves the console had (a
# test file it did not have is deleted), deletes a warp.txt left untaken, and prints
# tools/vita/console_summary.py of the log (the steady and the climb stretches).
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
[ $# -eq 2 ] || { sed -n 2,28p "$0" >&2; exit 1; }
IP=$1
URL="ftp://$IP:1337"
SAVES=${SAVES:-$(dirname "$ROOT")/mina-saves}
LEVEL=${LEVEL:-levels/extra/tower_septemburg}
BUILD=${BUILD:-$ROOT/build-vita-hot}
TIMERS=${TIMERS:-MINA_FPS MINA_LOG_TIME MINA_ZONES MINA_PU_TIME MINA_PHYS_STATS}
[ "${BREAKDOWN:-0}" = 1 ] && TIMERS="$TIMERS MINA_BREAKDOWN"
[ "${TOWER_TEST:-0}" = 1 ] && TIMERS="$TIMERS MINA_TOWER_TEST"
SAVEDIR="ux0:/data/Yacht%20Club%20Games/Mina%20the%20Hollower%20(recomp)"
FILES="saveData.yc saveData.bak.yc gamePrefs.yc"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
ftp() { curl --disable-epsv -sS --connect-timeout 10 "$@"; }
size() { ftp "$URL/${1%/*}/" | awk -v n="${1##*/}" '{ f = $0; sub(/^([^ ]+ +){8}/, "", f); if (f == n) print $5 }'; }
put() {     # put LOCAL REMOTE: and its size checked
    ftp --ftp-create-dirs -T "$1" "$URL/$2"
    [ "$(size "$2")" = "$(wc -c < "$1" | tr -d ' ')" ] || { echo "cannot send $1 -> $2" >&2; exit 1; }
}
nc -z -G 3 "$IP" 1337 > /dev/null 2>&1 || { echo "no FTP at $IP:1337 (VitaShell, SELECT)" >&2; exit 1; }

del() {     # del REMOTE: deleted if there (DELE in its directory)
    ftp -Q "-DELE ${1##*/}" "$URL/${1%/*}/" > /dev/null 2>&1 || true
}

case $2 in
prepare)
    [ -f "$SAVES/tower-test/saveData.yc" ] || { echo "no $SAVES/tower-test/saveData.yc" >&2; exit 1; }
    want=$(wc -c < "$BUILD/eboot.bin" | tr -d ' ')
    have=$(size "ux0:/app/MINA00001/eboot.bin")
    [ "$have" = "$want" ] || { echo "the console's eboot is ${have:-missing} bytes, $BUILD/eboot.bin $want: BUILD=$BUILD tools/vita/deploy_ftp.sh $IP eboot" >&2; exit 1; }
    echo "the console's eboot: $have bytes, this build's"
    keep="$SAVES/vita-$(date +%Y%m%d-%H%M%S)"
    mkdir -p "$keep"
    for f in $FILES; do
        ftp "$URL/$SAVEDIR/$f" -o "$keep/$f" 2> /dev/null || rm -f "$keep/$f"
    done
    ftp "$URL/ux0:/data/mina/env.txt" -o "$keep/env.txt" 2> /dev/null || : > "$keep/env.txt"
    # the console's own env.txt, once: not one this script wrote (MINA_WARP=play)
    grep -q '^MINA_WARP=play' "$keep/env.txt" || cp "$keep/env.txt" "$SAVES/env.console"
    if cmp -s "$keep/saveData.yc" "$SAVES/tower-test/saveData.yc"; then
        rm -rf "$keep"      # already the test's (prepare twice): the copy kept before stays the newest
        echo "the console already has the test save"
    else
        echo "the console's saves -> $keep: $(ls "$keep" | tr '\n' ' ')"
    fi
    for f in $FILES; do
        [ -f "$SAVES/tower-test/$f" ] && put "$SAVES/tower-test/$f" "$SAVEDIR/$f"
    done
    ftp "$URL/ux0:/data/mina/env.txt" -o "$TMP/env.old" 2> /dev/null || : > "$TMP/env.old"
    echo MINA_WARP=play > "$TMP/env.txt"
    for kv in $TIMERS; do echo "$kv=1" >> "$TMP/env.txt"; done
    grep -v -F -f "$TMP/env.txt" "$TMP/env.old" | grep -v -e '^MINA_WARP=' >> "$TMP/env.txt" || true
    for kv in ${ENV:-}; do      # (the key's other lines out: its value is this one)
        grep -v -e "^${kv%%=*}=" "$TMP/env.txt" > "$TMP/env.new" || true
        echo "$kv" >> "$TMP/env.new"
        mv "$TMP/env.new" "$TMP/env.txt"
    done
    echo "env.txt: $(tr '\n' ' ' < "$TMP/env.txt")"
    put "$TMP/env.txt" "ux0:/data/mina/env.txt"
    echo "$LEVEL" > "$TMP/warp.txt"
    put "$TMP/warp.txt" "ux0:/data/mina/warp.txt"
    echo "ready: open the game, load the save, walk a few seconds: the game goes to $LEVEL by itself"
    ;;
finish)
    log="$BUILD/vita-tower-$(date +%Y%m%d-%H%M%S).log"
    ftp "$URL/ux0:/data/mina/mina.log" -o "$log"
    echo "log -> $log"
    grep -a -E '\[boot\]|\[warp\]|menus.sndbnk.yc: 103' "$log" || true
    python3 -I "$ROOT/tools/vita/console_summary.py" "$log" | tee "${log%.log}-summary.txt"
    keep=$(ls -d "$SAVES"/vita-* 2> /dev/null | tail -1)
    [ -n "$keep" ] || { echo "no saved copy of the console's saves in $SAVES" >&2; exit 1; }
    for f in $FILES; do
        if [ -f "$keep/$f" ]; then
            put "$keep/$f" "$SAVEDIR/$f"
        else    # the console had none: the test's copy goes (a backup save of the test's is no backup)
            del "$SAVEDIR/$f"
        fi
    done
    [ -f "$SAVES/env.console" ] && put "$SAVES/env.console" "ux0:/data/mina/env.txt"
    del "ux0:/data/mina/warp.txt"
    echo "the console's saves put back from $keep"
    ;;
*)
    sed -n 2,28p "$0" >&2
    exit 1
    ;;
esac
