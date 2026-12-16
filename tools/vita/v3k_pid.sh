#!/bin/sh
# Prints the pid of this slot's Vita3K (the tree MINA_VITA3K; the regular or the icount app), one
# per line, nothing when none runs. Only the emulator process itself: `pgrep -f` of the command
# line alone also matches every other process whose arguments hold it (another script's pgrep or
# pkill of the same pattern, a sample), and a script that took one of those for the game found it
# "gone" a moment later while the game ran on.
V3=${MINA_VITA3K:-$HOME/Documents/workspace/games/vita3k-mina}
for p in $(pgrep -f "MacOS/Vita3K -c $V3/config.yml -r MINA00001"); do
    case "$(ps -o stat=,comm= -p "$p" 2> /dev/null)" in
        Z*) ;;
        *Vita3K) echo "$p";;
    esac
done
