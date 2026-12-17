#!/bin/sh
# Runs the Vita build in Vita3K: installs build-vita/mina.vpk as MINA00001
# (eboot.bin, sce_sys and the shader cache), links the game data into ux0:data/mina (once),
# starts Vita3K in its PS Vita speed mode (the patched fork) and follows
# ux0:data/mina/mina.log. Speed mode: CPU at the Vita's clock, 3 cores, the
# user/cdram/phycont memory budgets, microSD reads, the GPU model calibrated
# on a Vita 1000 (scale 37), and the guest sampling profiler.
#
# usage: tools/run_vita3k.sh [seconds]     (default 120; then this Vita3K is closed)
# env:   VITA3K   Vita3K binary (default the slot's Vita3K-vblank.app, else its Vita3K.app)
#        MHZ      emulated CPU clock (default 444; 0 = full host speed, no speed mode)
#        GPU_SCALE  GPU model scale (default 37; 0 = off)
#        GPU_LOG  1 = GPU model per 60 frames, 2 = also each scene of a frame
#        GPU_MEDIAN  a scene costs the median of its last n timings (default 31; 0 = each its own)
#        PROFILE  guest profile output (default $BUILD/vita3k-profile.txt)
#        BUILD    Vita build directory (default build-vita)
#        MINA_RUNS  where each run is kept (default runs/ of the main checkout, shared by the worktrees)
#        MINA_RUNS_KEEP  how many runs it keeps (default 50; the oldest go)
# Every run, however it ends (time limit, the game's own end, Vita3K gone, this script killed
# by TERM/INT/HUP), is kept in $MINA_RUNS/<date>-<time>-s<slot>-<end>/: mina.log, vita3k.log,
# env.txt / warp.txt / input.txt of the run, and run.txt (BUILD, its eboot's size and md5, the
# worktree's HEAD, Vita3K binary, seconds asked and run, how it ended, mina.log's last line).
# <end>: limit (the time limit), stopped (Vita3K SIGKILLed from outside: stop.sh, a tool's end),
# closed (the game ended, Vita3K back at its app list), crash-trap/abort/bus/segv (Vita3K died of
# that signal; its Vita3K-*.ips copied in), exited<status>, killed (this script TERM/INT/HUP).
set -u
[ -n "${MINA_VITA3K:-}" ] || { echo "$0: no MINA_VITA3K: run it through tools/vita/v3k_lock.sh (a Vita3K slot of its own)" >&2; exit 1; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SECS=${1:-120}
BUILD=${BUILD:-$ROOT/build-vita}
# MINA_VITA3K: this port's own Vita3K tree (Vita3K.app, config.yml, fs/ with the firmware)
V3=${MINA_VITA3K:-$HOME/Documents/workspace/games/vita3k-mina}
# Vita3K-vblank.app when the slot has it (the fork + tools/vita/vita3k-icount.patch +
# tools/vita/vita3k-vblank.patch: no boot stuck on a lost vblank wakeup), else Vita3K.app.
# VITA3K=<slot>/Vita3K-icount.app/... is taken as the vblank one too (it counts instructions as well).
VB=$V3/Vita3K-vblank.app/Contents/MacOS/Vita3K
case "${VITA3K:-}" in
    "" | */Vita3K-icount.app/Contents/MacOS/Vita3K)
        if [ -x "$VB" ]; then VITA3K=$VB; else VITA3K=${VITA3K:-$V3/Vita3K.app/Contents/MacOS/Vita3K}; fi;;
esac
UX0="$V3/fs/ux0"
APP="$UX0/app/MINA00001"
DATA="$UX0/data/mina"

[ -x "$VITA3K" ] || { echo "no Vita3K at $VITA3K" >&2; exit 1; }
[ -f "$BUILD/mina.vpk" ] || { echo "no $BUILD/mina.vpk" >&2; exit 1; }
! [ "$BUILD/mina" -nt "$BUILD/mina.vpk" ] || { echo "$BUILD/mina.vpk is older than the binary (did the vpk step fail?)" >&2; exit 1; }

mkdir -p "$APP" "$DATA"
(cd "$APP" && rm -rf sce_sys shader_cache && unzip -oq "$BUILD/mina.vpk" eboot.bin 'sce_sys/*' 'shader_cache/*' 2>/dev/null || unzip -oq "$BUILD/mina.vpk" eboot.bin 'sce_sys/*')
if [ ! -e "$DATA/Contents" ]; then
    ln -s "$ROOT/gamedata/app/Contents" "$DATA/Contents"
fi
rm -f "$DATA/mina.log"

"$ROOT/tools/vita/stop.sh"
rm -f "${PROFILE:-$BUILD/vita3k-profile.txt}"
# this run's Vita FS, whatever Vita3K's config.yml points at (other ports share the emulator)
# SDL_MAC_BACKGROUND_APP: the emulator never takes the focus from the user's desktop
# Started as this script's own child and watched by its pid: a watcher that looked for "a Vita3K of
# this slot" outlived its run (stop.sh closes the emulator, not this script) and, at the next
# run's start, found none for a moment and closed the slot's Vita3K: the next run's.
SDL_MAC_BACKGROUND_APP=${VITA3K_BG:-1} VITA3K_PREF_PATH="$(dirname "$UX0")/" VITA3K_CPU_MHZ=${MHZ:-444} VITA3K_GPU_SCALE=${GPU_SCALE:-37} VITA3K_GPU_LOG=${GPU_LOG:-1} VITA3K_GPU_MEDIAN=${GPU_MEDIAN:-31} \
 VITA3K_PROFILE="${PROFILE:-$BUILD/vita3k-profile.txt}" "$VITA3K" -c "$V3/config.yml" -r MINA00001 > "$BUILD/vita3k.log" 2>&1 &
vpid=$!
echo "Vita3K started (log: $BUILD/vita3k.log, game log: ux0:data/mina/mina.log)"

MAIN=$(dirname "$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir 2> /dev/null || echo "$ROOT/.git")")
RUNS=${MINA_RUNS:-$MAIN/runs}
KEEP=${MINA_RUNS_KEEP:-50}
START=$(date +%Y%m%d-%H%M%S)
waited=0
how=running
kept=0
keep_run() {
    [ $kept = 1 ] && return
    kept=1
    kill -9 "$vpid" 2> /dev/null
    d="$RUNS/$START-s${MINA_V3K_SLOT:-1}-$how"
    mkdir -p "$d" || return
    for f in mina.log env.txt warp.txt input.txt; do
        [ -f "$DATA/$f" ] && cp "$DATA/$f" "$d/"
    done
    cp "$BUILD/vita3k.log" "$d/" 2> /dev/null
    # a crash: its report (Vita3K-*.ips with this pid; macOS writes it some seconds after)
    case $how in crash-*)
        i=0
        while [ $i -lt 20 ]; do
            ips=$(grep -l "\"pid\" : $vpid," "$HOME"/Library/Logs/DiagnosticReports/Vita3K-*.ips 2> /dev/null | tail -1)
            [ -n "$ips" ] && { cp "$ips" "$d/"; break; }
            sleep 1; i=$((i + 1))
        done;;
    esac
    {
        echo "build: $BUILD"
        echo "eboot: $(unzip -p "$BUILD/mina.vpk" eboot.bin 2> /dev/null | wc -c | tr -d ' ') bytes, md5 $(unzip -p "$BUILD/mina.vpk" eboot.bin 2> /dev/null | md5 -q)"
        echo "head: $(git -C "$ROOT" rev-parse --short HEAD 2> /dev/null) ($ROOT)$(git -C "$ROOT" diff --quiet HEAD 2> /dev/null || echo ', uncommitted changes')"
        echo "vita3k: $VITA3K (slot ${MINA_V3K_SLOT:-1}: $V3)"
        echo "seconds: asked $SECS, ran $waited; end: $how"
        echo "mina.log's last line: $(tail -1 "$DATA/mina.log" 2> /dev/null)"
        echo "MHZ=${MHZ:-444} GPU_SCALE=${GPU_SCALE:-37}"
    } > "$d/run.txt"
    echo "run kept in $d"
    # the oldest beyond KEEP go (names sort by date); only directories named like a run
    if [ -n "$RUNS" ] && [ "$KEEP" -gt 0 ] 2> /dev/null; then
        ls -1d "$RUNS"/20[0-9][0-9][01][0-9][0-3][0-9]-* 2> /dev/null | sort | awk -v k="$KEEP" '{ a[NR] = $0 } END { for (i = 1; i <= NR - k; i++) print a[i] }' |
            while IFS= read -r old; do
                case "$old" in "$RUNS"/20*-s*) rm -rf "$old";; esac
            done
    fi
}
trap 'how=killed; keep_run; exit 143' TERM INT HUP
while [ $waited -lt "$SECS" ]; do
    sleep 5
    waited=$((waited + 5))
    if ! kill -0 "$vpid" 2> /dev/null; then
        wait "$vpid"
        st=$?
        # 137: SIGKILL from outside (tools/vita/stop.sh, a tool's end); another signal: Vita3K crashed
        case $st in
            0) how=exited0;;
            137) how=stopped;;
            133) how=crash-trap;;
            134) how=crash-abort;;
            138) how=crash-bus;;
            139) how=crash-segv;;
            *) how=exited$st;;
        esac
        echo "Vita3K exited after ${waited}s (status $st)"
        break
    fi
    # the game ended (a fatal ends the process: rt_fatal) and Vita3K went back to its app list
    if grep -aq "Game closed:" "$BUILD/vita3k.log" 2> /dev/null; then
        how=closed
        echo "the game ended after ${waited}s (Vita3K closed)"
        break
    fi
done
[ $how = running ] && how=limit
kill -9 "$vpid" 2> /dev/null
keep_run
echo "---- mina.log (tail) ----"
tail -40 "$DATA/mina.log" 2>/dev/null
