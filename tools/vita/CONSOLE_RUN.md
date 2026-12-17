# Console run: the tower climb on the real PS Vita

A checklist for a session with the console, in order. The Mac does everything over VitaShell's
FTP (port 1337); the person on the console only opens VitaShell, starts the game and plays.

Commands run from the repository root. `BUILD` is the build to test (a release-candidate dir
has `RC.txt` with its commit, sizes and sha256).

## 0. Before the console is on

- The build: `BUILD=<dir>` with `eboot.bin`, `mina.vpk`, `mina` (the ELF), built from a known
  commit. Check `cat $BUILD/RC.txt` (commit, sizes, hashes) when it is an RC dir.
- The release candidate of 2026-12-17: `build-vita-rc/` of the worktree agent-a04dde74bc79073bd
  (`.claude/worktrees/agent-a04dde74bc79073bd/build-vita-rc`), master 75e7966:

  | file | bytes | sha256 |
  |---|---|---|
  | eboot.bin | 22234829 | 0f0ae6d2d467519ce269bd300fa687da599e220f591c0654babe35013eda633b |
  | mina.vpk | 22420898 | c5ed925bd460622bcb926a9851e1ae8f35a8340b2e07fd39ef701a68b9550857 |
  | mina | 50546756 | cda8e9c83fe59760a7a1d0074312798bde6064dad9fa337a377c8ac4ed5b1c55 |

  In Vita3K, default env (par on): the climb (tools/vita/climb.sh, 300 s) 16 attempts, 0 invalid,
  0 fatal; the 5-level warp tour (overworld/hub, core/mansion, core/astralOrrery,
  overworld/bayou_overworld, extra/tower_septemburg) 0 invalid, 0 fatal, the same tour with
  MINA_AFFINITY=dec=4 (decoders at cores 0x40000) 0 invalid, 0 fatal; every run ended "stopped" in runs/.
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

## 6. An A/B run with the decoders on core 2 (optional, a second run)

`MINA_AFFINITY` moves the background threads between the game's three cores (a mask: 1 core 0,
2 core 1, 4 core 2; unset: as built). `dec=4` puts the two Ogg decoders on core 2 alone (default
5, cores 0 and 2). Run 3-5 twice, the same way, the second time with it:

```sh
BUILD=<dir> TOWER_TEST=1 tools/vita/tower_console.sh $IP prepare                           # A
...play, then finish...
BUILD=<dir> TOWER_TEST=1 ENV=MINA_AFFINITY=dec=4 tools/vita/tower_console.sh $IP prepare  # B
...play, then finish...
```

`ENV` adds KEY=VALUE lines to env.txt (space-separated, several at once; a key given there has
its other lines left out, so a MINA_AFFINITY the console's own env.txt had does not mix in).
prepare prints the env.txt it sent ("env.txt: ... MINA_AFFINITY=dec=4"), and finish puts the
console's own env.txt back as before. In the log, `[thread] audio decoder: ... cores 0x40000`
(twice, one line a decoder) is core 2 alone; without it `cores 0x50000`. By hand instead: in
VitaShell edit `ux0:data/mina/env.txt` and add a line `MINA_AFFINITY=dec=4` (one KEY=VALUE a
line; the game reads them in order, the last line of a key wins); take it out after.

Compare the two summaries' climb stretch (fps median, worst 3 in a row, fixed updates a frame
and their ms). One run each is noisy: if they are close, repeat both in the order A, B.

## 7. An audio-trace run (optional: sounds missing, stutters)

`ENV=MINA_AUDIOTRACE=1` on prepare (with the usual timers, MINA_LOG_TIME among them): the log
gets an `[atrace]` line a second while the decoders work (decodes by thread, Oggs opened and
their time, calls over 8 ms, the decoder queues' depth, the mixer's sources in use, the sound
banks' card reads and their waits), each Ogg open over 15 ms (`[atrace] ov_open ...`) and the
banks' loading at boot (LoadEvents / CacheEvents, lazy_fixup). Play a stretch where a sound was
missing or the game stuttered and note the time on the clock (the log's times count from the
game's start). In Vita3K's climb (2026-12-17): queues at most 9, sources at most 12 of 64, the
slow opens only the music's (~50 ms, on a decoder thread): nothing dropped there.

## 8. A breakdown run (optional, another run)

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
