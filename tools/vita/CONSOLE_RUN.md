# Console run: the tower climb on the real PS Vita

A checklist for a session with the console, in order. The Mac does everything over VitaShell's
FTP (port 1337); the person on the console only opens VitaShell, starts the game and plays.

Commands run from the repository root. `BUILD` is the build to test (a release-candidate dir
has `RC.txt` with its commit, sizes and sha256).

## 0. Before the console is on

- The build: `BUILD=<dir>` with `eboot.bin`, `mina.vpk`, `mina` (the ELF), built from a known
  commit. Check `cat $BUILD/RC.txt` (commit, sizes, hashes) when it is an RC dir.
- The test save: `../mina-saves/tower-test/saveData.yc` (+ `saveData.bak.yc`), a save that loads
  into play. The console's own save is past the tower: it is never used for the test, and
  `prepare`/`finish` keep it safe.

## 1. Find the console

In VitaShell press SELECT (FTP on). The IP changes between sessions:

```sh
for i in $(seq 2 20); do nc -z -G 1 192.168.1.$i 1337 2>/dev/null && echo 192.168.1.$i; done
IP=192.168.1.x
```

## 2. Send the build

Only the eboot when the game is already installed (the usual case):

```sh
BUILD=<dir> tools/vita/deploy_ftp.sh $IP eboot
```

It checks the size in the console's own listing and sends it again (3 tries) if it was cut short
(a cut eboot fails to start with C1-9654-4). A new install (new bubble or sce_sys): `vpk`, then
in VitaShell open `ux0:mina.vpk` and install it. `data` only when the game's files changed
(it skips files already there with the same size).

## 3. Prepare the run

```sh
BUILD=<dir> TOWER_TEST=1 tools/vita/tower_console.sh $IP prepare
```

What it does, and what to expect:
- stops with "the console's eboot is N bytes, ..." if the console's eboot is not this build's:
  go back to step 2;
- copies the console's saves and env.txt to `../mina-saves/vita-<time>/`
  ("the console's saves -> ...");
- puts the test save on the console, writes env.txt (MINA_WARP=play, the timers MINA_FPS,
  MINA_LOG_TIME, MINA_ZONES, MINA_PU_TIME, MINA_PHYS_STATS; with TOWER_TEST=1 also
  MINA_TOWER_TEST) and warp.txt (the tower);
- "ready: open the game ...".

TOWER_TEST=1 makes the climb start by itself at the tower's device (the same each time) and marks
it in the log, which the summary needs to separate the climb from the rest. Without it the
person climbs by hand and the summary has one stretch.

## 4. On the console

1. Close VitaShell's FTP only if it gets in the way (the game does not need it); start the game.
2. Continue / load the save, walk for a few seconds: the game warps to the tower by itself.
3. With TOWER_TEST=1 the climb starts by itself; play it to the top (or as far as it goes).
4. Note anything seen: stutter, black frames, sound cuts. If it crashes, note the error code.
5. Quit the game (PS button, close), open VitaShell, SELECT (FTP on again).

## 5. Collect and put the console back

```sh
BUILD=<dir> tools/vita/tower_console.sh $IP finish
```

- the log goes to `$BUILD/vita-tower-<time>.log`, its summary to `...-summary.txt` (printed);
- the console's saves come back exactly (a test file the console did not have is deleted),
  env.txt as it was, warp.txt deleted: "the console's saves put back from ...".

After a crash: run `finish` all the same (the log of the crashed run is mina.log). The run
before it is in mina-prev.log: `BUILD=<dir> tools/vita/deploy_ftp.sh $IP log` fetches both.

## 6. A breakdown run (optional, a second run)

MINA_BREAKDOWN times the game thread by part with timers of its own: it costs time, so its fps
is not the one to quote. Repeat 3-5 with `BREAKDOWN=1 TOWER_TEST=1`; the summary then shows the
last `[bd] per frame` and `[bd] medians` lines of each stretch.

## Reading the numbers

`python3 tools/vita/console_summary.py <log>` (finish runs it) prints, after the last warp:

- **steady**: the tower's base, from the warp (its first two reports, the load, left out) to the
  climb's start (`[tower] device state 6`). Light: should be near 60 fps.
- **climb**: from `device state 6` to the device's next state 0 (the climb over): the heaviest
  part of the game, the release blocker.

For each stretch (one `[fps]` report every ~2 s):

| field | meaning |
|---|---|
| fps mean / median / worst report | frames shown a second; the median is the typical, the worst report the dips |
| worst 3 in a row | the worst ~6 s: a stretch the player feels |
| ms a frame (worst frame) | frame time; the worst frame is the longest single hitch |
| fixed updates a frame, ms of them | world steps (60 a second of game time) per shown frame and their cost: 1.0 at 60 fps; near 2 means each frame pays two steps to keep game time (a slow frame makes the next one slower); for 60 fps one step must fit in ~16 ms with the rest |
| updates, ms | Game::Update (once a frame), the per-frame logic |

Baselines (what to compare against):
- console, 2026-12-15 (master of that day): steady 49.5 fps; climb 11.2 fps mean (11.0 median,
  worst 3 in a row 8.6), 1.95 fixed updates a frame, 77.2 ms of them;
- Vita3K is not a speed reference (its fps depends on the host's load); use it only for
  "same as before or not".

A better build shows: climb fps up, fixed updates a frame down toward 1.0, their ms down.
`fatal lines` must be 0. Anything odd: the full log has `[spike]` lines (slow fixed updates and
their parts), `[zones]` and `[phys]`.
