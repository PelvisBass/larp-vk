# Running the game for tests (for AI assistants)

How the game was run safely for measurements and captures, 2026-12-09/10,
on the RTX 5070 under GE-Proton11-17. Read [`AGENTS.md`](../../AGENTS.md)
first. Game paths and the full capture command are in
`~/.cache/larp-vk/LOCAL-NOTES.md` (outside git on purpose).

## 1. The `NVRM: intermapRegisterDmaMapping: Failed to insert new mapping node` line is NOT the problem

It appears in `dmesg` / `journalctl -k` during **every** run, including
completely healthy ones. Do not stop, debug or "fix" anything because of
it. If the machine freezes, the cause is something else (section 4).

## 2. Never run the game on the user's own install

- Use the probe build of the fork and copies:
  - the fork clone: `~/.cache/larp-vk/probe/larp`;
  - a copied Wine prefix: `.../probe/compatdata`;
  - a copied data and save folder: `.../probe/data`.
- Never touch the user's own launcher, its prefix, or
  their saves. The game folder is read only.
- `tools/game-probe/run-game.sh` sets all of this up.

## 3. How to start, watch and stop a run

**Start it in the background, with a time limit, and return at once.**
Never run the game in the foreground of a tool call: the call blocks and
the session looks frozen.

```bash
cd <larp-vk repo>; P=~/.cache/larp-vk/probe
LARPVK_GAME_DIR=<game folder> LARPVK_GAME_EXE=<executable> nohup bash tools/game-probe/run-game.sh 600 $P/gameNN.log > /dev/null 2>&1 &
```

The first argument is the run's length in seconds; the script stops
the game when it runs out. The game runs windowed (`LARP_DISPLAY_MODE=windowed`).

**Watch the log, not the screen.** Check it every 30–60 s with
`tail`/`grep`, and look for:
- **Frames are coming:** the frame counter and the "pass recorder, per
  frame" lines.
- **Stall:** `stall: no frame begun for 20 s`. Stop the run at once.

To press A through menus without a person at the controller, use
`LARP_INPUT_SCRIPT` (see LOCAL-NOTES).

**Stop it:**

```bash
WINEPREFIX=~/.cache/larp-vk/probe/compatdata/pfx \
  ~/.local/share/Steam/compatibilitytools.d/GE-Proton11-17/files/bin/wineserver -k
```

**Rules:**
- Run **one game run at a time.** Before starting, make sure no
  `wine`, `larp.exe` or `wineserver` process is left: `ps -eo pid,stat,comm`.
- Kill processes **by PID**. Never use `pkill -f`. Note that `pgrep -f`
  matches your own shell loop.
- Don't run GPU tests (`ctest`, `larpvk_rig`) while a game run is going.

## 4. The real freeze: a wedged NVIDIA driver

This happened once (2026-12-09, 23:42). A probe run crashed, and its last
thread (`title-main`) kept spinning inside the NVIDIA driver while holding
the driver's lock.

**What happens afterwards:**
- Every later GPU or Wine process hangs in the kernel (state `D`), and
  `kill -9` does nothing.
- The desktop can freeze.
- **Only a reboot fixes it.** The user has to do the reboot.

**Signs:**
- A new run stops at `ntsync: up and running` and never gets further.
- `ps -eo stat,comm | grep '^D'` lists processes.
- `journalctl -k` shows `blocked on an rw-semaphore ... owned by task title-main`.

**What to do if you see this:**
1. Stop at once. Start **nothing** that touches the GPU: no game, no
   Wine, no `ctest`, no `larpvk_rig`, no `vulkaninfo`. Each one adds
   another stuck process. If tests are needed, run the CPU-only set:
   `ctest --test-dir build -E "^rig\.|^cfg\.structurizer"`.
2. Write the state into `docs/status.md`.
3. Ask the user to reboot.

**Known trigger (suspected):** recording heap slot 7423
(`LARP_RECORD_HEAP=auto,7423`). Don't use it without the user's go-ahead.

## 5. After every run

- Confirm no process is left (`ps`), and none in state `D`.
- Keep captures and cases in `~/.cache/larp-vk/probe/`. Never put them
  in git: no game content goes in the repository.
- Log what you ran and what happened in `docs/status.md`, with the real
  time (`date`).
