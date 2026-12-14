# Start here (for AI assistants and new contributors)

This file is the entry point for any AI model or person picking up the
work. Read it fully, then [`docs/status.md`](docs/status.md). Last
updated 2026-12-14.

## 1. What this project is

larp is a compatibility layer, written by **cnf**, that runs one Xbox
Series game on PC. We measure against a Rust fork of it,
https://github.com/larpcity/larp (pinned at commit `9135afc`). That fork
translates the console's D3D12.X API and
GFX10 shaders to **host D3D12**, which on Linux runs through
vkd3d-proton.

**larp-vk** builds a **native Vulkan path** for it:
- a SPIR-V emitter that takes the fork's lowered shader programs;
- stateless translators from console/D3D12 state to Vulkan;
- specs written in console and Vulkan terms;
- a test rig that replays real recorded game work on the GPU and
  compares it with the game's own output byte for byte.

An official C++ rewrite of larp, by cnf, is expected; the work is kept portable so
it can move there. See [`docs/plan.md`](docs/plan.md) (the plan;
§1 "the rule every work item must pass", §10 decisions).

## 2. How the work is run

- **Technical decisions are delegated.** Decide, document the decision
  and why, and keep going; don't stall on choosing between technical
  options.
- **Keep [`docs/status.md`](docs/status.md) current** with dated
  entries (use `date`). Long session logs go in `docs/history/`.
- **Hardware scope:** the reference machine is an RTX 5070 on Linux,
  with the game under Wine/Proton (GE-Proton11-17). AMD and native
  Windows are "assumed" (untested); results from them are welcome.
- **Results are shown visually where possible.**
  `tools/game-case/showcase.py` makes pictures of game cases into a
  folder **outside** the repository.
- **Commits:** one topic per commit; say what changed and why. End the
  message with a co-author line if your tool adds one.

## 3. Hard rules (do not break these)

1. **No game content in git**: no shaders, dumps, captures, screenshots,
   or the game's title. Only derived numbers (counts, hashes, sizes).
   Case folders and captures live in `~/.cache/larp-vk/probe/`.
2. **Never commit to the fork.** The fork clone used for measurements is
   `~/.cache/larp-vk/probe/larp`. It carries our probe patch but stays
   uncommitted. After editing it, regenerate
   `tools/game-probe/larp-9135afc-probe.patch` with
   `git -C ~/.cache/larp-vk/probe/larp diff > tools/game-probe/larp-9135afc-probe.patch`.
3. **Provenance:** code derived from the fork carries
   `Derived from larp <path> @ 9135afc`. Specs may cite the fork as
   evidence but never copy its code ([`CONTRIBUTING.md`](CONTRIBUTING.md)).
4. **Don't touch the game install, saves, or launcher.**
   The probe runs on copies (`tools/game-probe/run-game.sh`).
5. **Don't file upstream bugs**; note them in `docs/status.md`
   ("Unfiled upstream notes").
6. **Only one probe game run at a time.** Stop it with
   `WINEPREFIX=~/.cache/larp-vk/probe/compatdata/pfx ~/.local/share/Steam/compatibilitytools.d/GE-Proton11-17/files/bin/wineserver -k`.
   Kill other processes by PID, never with `pkill -f`.

## 4. Traps we already fell into

Running the game: read [`docs/guides/running-the-game.md`](docs/guides/running-the-game.md) first.

- **A crashed probe run can wedge the NVIDIA driver** (2026-12-09). The
  dead process keeps the driver's lock; every later GPU or Wine process
  hangs in the kernel, `kill -9` fails, and only a reboot helps.
  - **Signs:** a run stuck at `ntsync: up and running`; processes in
    state `D`; `journalctl -k` showing `blocked on an rw-semaphore ...
    owned by task title-main`.
  - **While wedged:** run nothing on the GPU. That includes `ctest`;
    run only `ctest --test-dir build -E "^rig\.|^cfg\.structurizer"`.
  - **Not a sign:** the `NVRM: intermapRegisterDmaMapping` lines appear
    in every healthy run.
  - **Suspected trigger:** that run used heap slot 7423
    (`LARP_RECORD_HEAP=auto,7423`). Treat it as unsafe until proven
    otherwise.
- **GPU printf on many shaders ran the machine out of memory**
  (2026-12-14). Instrument one module, guard each print, keep the
  printf buffer at its default. See
  [`docs/guides/gpu-debugging.md`](docs/guides/gpu-debugging.md).
- **Single runs lie.** World-entry results were random per run; repeat
  every experiment 4–6 times and count, hangs separately.
- **A writer whose range covers an address did not necessarily write it.**
  Root views have no size; skip the suspect and re-measure before blaming.
- **`/tmp` is a 16 GB RAM disk.** Put large outputs in `~/.cache`.
- **`pgrep -f` matches your own shell loop.** Check by PID.
- **A "match" can check nothing.** The rig reports "checks nothing"
  when the game's draw changed no output; count only real matches. Also
  run negative controls (mutate an input; the comparison must fail).
- **Early captures I and J are development leftovers.** They predate
  the recorder copying every input (J's final-frame cases lack a 32-layer
  texture array; I's lack more), so `088013d3…` and `4f4ec7b1…`
  "differ" there. The same programs match in capture L. Use captures
  D–G, K, L, R, T, U and V.

## 5. Map of the repository

| Path | What |
|---|---|
| `docs/README.md` | Index of every document |
| `docs/status.md` | **Current state, next steps, open problems.** Read second. |
| `docs/plan.md` | The plan: workstreams W1–W5, milestones, decisions, feature matrix (Appendix A) |
| `docs/history/` | Full logs of earlier sessions, including the detailed status log (long; search, don't read whole) |
| `docs/guides/running-the-game.md` | How to run the game safely for measurements |
| `docs/reports/pre-lockdown-report.md` | Milestone M6 summary and lock-down checklist |
| `docs/reports/m1-emitter-worklist.md` | Every DXIL op the game uses and its SPIR-V form; the game census |
| `docs/reports/replacement-shaders.md` | The fork's hand-written replacement shaders under Vulkan |
| `docs/reports/structurizer-eval.md` | Control-flow structurizer (dxil-spirv's) evaluation |
| `docs/hardware/` | `vkprobe` reports (RTX 5070, lavapipe, under Wine) |
| `specs/` | S0 baseline, S1 binding, S2 sync, S3 formats, S4 samplers, S5 memory, S6 shader semantics, S8 stage interfaces. Each row: console / Vulkan / evidence / status |
| `libs/spirv-emit` | SPIR-V module builder and the LLVM-op table |
| `libs/emit` | The emitter: rebuilds a fork program from its skeleton text and lowers every `dx.op` to SPIR-V (`builder.cpp`); C interface `emit.h`, Windows `larpvk_emit.dll` |
| `libs/cfg`, `libs/structurizer` | `single_latches` port; dxil-spirv's structurizer, vendored |
| `libs/vktranslate` | Stateless translators: formats, samplers, views, buffers, vertex input, pipeline state (with required features), barriers |
| `libs/texlayout` | GFX10 texture tiling and addressing |
| `rig/` | `larpvk_rig`: GPU tests (`dx*` commands) and `gamecase` (replays a recorded game draw or dispatch, compares byte for byte) |
| `tools/game-probe/` | The probe patch for the fork, `run-game.sh`, capture how-to |
| `tools/game-case/` | `extract.py` (compute) and `extract_draw.py` (draws): capture → case folders; `replay-all.sh`; `showcase.py`; results table in its README |
| `tools/skeleton-replay/` | Rebuilds every game program from the skeleton dump; the corpus-wide check |
| `tools/cfg-eval`, `tools/vkprobe`, `tools/replace`, `tools/texture-golden` | Structurizer harness, device report, replacement-shader rewrites, tiling goldens |

## 6. Everyday commands

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug && cmake --build build
ctest --test-dir build                    # 105 tests; rig.* use the GPU
./build/rig/larpvk_rig --validate dxmath  # one GPU test, validation layer on
./build/rig/larpvk_rig gamecase ~/.cache/larp-vk/probe/casesR/<case>   # replay one game case
bash tools/game-case/replay-all.sh build/rig/larpvk_rig ~/.cache/larp-vk/probe/casesR <program hash>
cmake -S . -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DLARPVK_BUILD_TESTS=OFF && cmake --build build-win
```

Capturing from the running game, extracting cases and the probe's
environment variables: [`tools/game-probe/README.md`](tools/game-probe/README.md)
and [`tools/game-case/README.md`](tools/game-case/README.md).
Machine-specific paths (the game folder, the probe cache layout) are in
`~/.cache/larp-vk/LOCAL-NOTES.md`, which is outside the repository on
purpose.

## 7. Where to pick up

A live Vulkan backend built on these libraries (not public) reached the
3D world but stopped on title-thread crashes after world entry;
[`docs/status.md`](docs/status.md) findings 12–17 and
[`docs/guides/gpu-debugging.md`](docs/guides/gpu-debugging.md) hold what
it taught. Read them before building another backend.

See "Next" in [`docs/status.md`](docs/status.md) and "Not done (next,
in order)" in [`docs/history/2026-12-11-status-log.md`](docs/history/2026-12-11-status-log.md). In short:
1. **Rebuild the probe** (with the `passrec.rs` `ROOT_SEEN` >= 16 MiB fix),
   then **G-buffer's 2 missing pixels** (known-good capture T without 7423
   first to verify `rtv` formats end to end; then cautious 7423 run,
   reading §4 first).
2. **Full 16,208-module re-check** after `MaximallyReconvergesKHR` (`rig
   gamecompile` + rebuilt `larpvk_emit.dll` check with `LARPVK_SKELETON_PRE=1`).
3. **D1 memory traffic measurement:** GPU read volume per frame from
   CPU-visible memory (`docs/plan.md` §10).
4. **More draw programs** through `extract_draw.py` and `rig gamecase`.
5. **A first frame-dump replay of whole command lists with barriers,**
   using `vktranslate` `barrier` (S2); the start of a real backend.
