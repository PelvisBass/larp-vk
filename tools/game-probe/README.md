# Game probe: measuring the fork against the real game

`larp-9135afc-probe.patch` adds logging to the larp fork at 9135afc. It
changes no behaviour. It is applied to a separate clone, never to the
fork checkout or the launcher's copy. It records:

| Environment variable | What is written | Answers |
|---|---|---|
| `LARPVK_CFG_DUMP=<file>` | Each emitted program's block graph before and after the fork's `single_latches`: `kind \| n t0 t1 … \| n t0 t1 …`, with terminators `r`, `b:<to>` or `c:<true>,<false>`. Edges only, no instructions or game data | The structurizer evaluation on real graphs; the `single_latches` port check |
| `LARPVK_SKELETON_PRE=1` | With `LARPVK_SKELETON_DUMP`: dump each program as it is *before* the fork's `single_latches` | Replays that exercise the builder's own latch pass |
| `LARPVK_SKELETON_DUMP=<file>` | Each emitted program's structure, after `single_latches` (unless `LARPVK_SKELETON_PRE`): types, constants, globals, blocks, phis, operations and operands; shader-model calls only as their opcode and result type. **Game shader structure: keep it outside the repository** (2.9 GB for the game) | The census (worklist §3.1); `tools/skeleton-replay` |
| `LARPVK_SIG_DUMP=<file>` | Each emitted program's kind and its input, output and per-primitive signature elements (`name:index:kind:comp:interp:row:col:cols`). With `LARPVK_SKELETON_DUMP` too, each line starts with the FNV-1a hash of the program's skeleton line, which `tools/skeleton-replay` reads with `REPLAY_SIGS=<file>`. Each line ends with the program's threads and (mesh) its vertex and primitive limits and topology: `t<x>,<y>,<z> m<vertices>,<primitives>,<topology> f<ShaderFlags, hex>` (the builder reads bit 3, early depth). Game-derived: keep it outside the repository | S8 stage interfaces |
| `LARPVK_EMIT_DLL=<path>`, `LARPVK_EMIT_OUT=<dir>` | Each program also goes through larp-vk's emitter in-process: the **pre-`single_latches`** skeleton and signature lines to `larpvk_emit.dll` (`libs/emit`, the C interface `larpvk/emit/emit.h`, built by the MinGW build). The SPIR-V goes to `<dir>/<hash>.spv` and a line to `<dir>/emit.log`: `<hash> <kind> ok <words> <opaque calls>` or `<hash> <kind> error <why>`. When comparing against `LARPVK_SKELETON_DUMP` + `larpvk_skeleton_replay`, also set `LARPVK_SKELETON_PRE=1` so both sides see the same pre-latch skeleton. Game-derived: keep `<dir>` outside the repository | W5 adapter |
| `LARPVK_UD_DUMP=<file>` | For each translated shader (`larp translate`): stage, user-data dwords, the indices read | S1 B3 |
| (log target `larpvk_probe`, `slot reuse` / `table fill reuse`) | Frame gaps between changes of one title slot and between fills of one table address, every 3,600 frames | S1 "Tables at draw time" |
| (log target `larpvk_probe`, `dispatches`) | Every 3,600 frames: each compute program dispatched so far (container hash), its count and its last group counts | W2: which programs a scene runs |
| `emit.log`'s `c=<hash>` (with `LARPVK_EMIT_OUT`, `larp translate`) | The container hash run logs name a program by, beside the skeleton hash that names its `.spv` | W2: joins a run's programs to our modules |
| `LARPVK_RECORD_AT=<frame>,<frames>`, or a file `record` in the capture folder | Starts (and at the second frame, or the next `record` file, stops) the fork's pass recorder's continuous recording (`LARP_RECORD`, normally F8) | W2 captures with nobody at the keyboard |
| `LARPVK_SAMPLER_DUMP=<file>` (`larp translate`) | Per program: container hash, stage, each user-data entry as `u<index>=<root slot>:<kind>:<dword>`, and each immediate sampler as `s<n>=<filter>,<u>,<v>,<w>,<bias>,<anisotropy>,<compare>,<border>,<min lod>,<max lod>` (D3D12 static sampler values) | W2 draw cases: samplers and which dwords are tables |
| (frame dumps) | Each user dword of a draw or dispatch also says the root slot it feeds and whether it is a table: `u8=0xa1da80@s0T` | W2 draw cases: which table a view is in |
| (pass recorder) | Tables whose entries the program computes: their first 8 entries' views are copied too (`record_views`). Buffer shader views and root buffer views (first 4 KiB, `root<slot>`) are copied as constants. Constants outside the fed heap are copied from the host copy the fork binds. Placed views held by the fork's texture registry (detiled title memory) are copied from the registry's host texture (every slice of an array; the place ends in ` array`) | W2: inputs the recorder used to skip |
| (pass recorder, since 2026-12-09 night) | Targets and depth before a draw (role `before`); indirect arguments; buffer views and root views copied whole (up to 256 MiB, once per frame and address, card copy only); each execution's viewport, scissor, user data and pipeline state after its `what`. `LARP_RECORD_HEAP=<slot>,…`: title heap slots the program indexes directly, as `t250+<slot>`; typed views also give `fmt<dxgi> dim<n>`. `auto` in the list adds each user dword with bit 28 set (and bit 27 clear) as slot `dword & 1023`. Slots the program reads out of memory (the G-buffer's meshlet list) have to be named. `LARP_RECORD_EVERY=<k>`: keep every k-th execution of a frame, not the first ones (up to `LARP_RECORD_FIRST` of them) | W2 draw cases |
| (frame dumps) | Mesh pipelines' state too; state strings end with `; bias <b> clamp <c> slope <s> clip <bool>; rtv [<dxgi> …]; targets [...]` (`rtv`: the pipeline's render-target formats, which can be sRGB views of typeless resources) | W2 draw cases |
| (log target `larpvk_probe`) | Every `XMemVirtualAlloc` (base, size, kind, flags, protect, result) and `XMemMapPhysicalPages` call | S5 §3.3 reserve/commit, A8 aliasing |

The diagnostics feature (`--features diagnostics`) also logs the
highest title slot that device calls write (S1 B1).

## Build (about a minute once dependencies are built)

```bash
git clone <larp checkout> ~/.cache/larp-vk/probe/larp && cd ~/.cache/larp-vk/probe/larp
git checkout 9135afc && git apply <larp-vk>/tools/game-probe/larp-9135afc-probe.patch
cargo xwin build --locked --release --target x86_64-pc-windows-msvc --target-dir target-diag -p larp --features diagnostics
```

The build tree is about 5 GB, so it goes in `~/.cache`, not `/tmp`
(a RAM disk here).

## Offline: every shader, no game session

```bash
LARP_SHADER_REPLACE='Z:\…\target\shader-replace' LARPVK_CFG_DUMP='Z:\…\cfg.txt' LARPVK_UD_DUMP='Z:\…\ud.txt' \
LARP_HOST_MAX_WAVE=32 LARP_HOST_NVIDIA=1 wine larp.exe translate 'Z:\…\<game folder>'
```

About 2.5 minutes for 26,148 programs on a Ryzen 5 9600X. Then:

```bash
CFG_PORT_ONLY=1 larpvk_cfg_eval <out> file cfg.txt          # single_latches port vs the fork
CFG_PHI=1 CFG_LATCHES=1 larpvk_cfg_eval <out> file cfg.txt 2000   # structurize, then larpvk_rig cfg each
```

## A game run

`LARPVK_GAME_DIR=<game folder> LARPVK_GAME_EXE=<executable> bash run-game.sh <seconds> <log>`
starts the probe build as a umu-based launcher would (umu,
GE-Proton11-17); `LARPVK_GAME_ARGS` adds arguments for the game. It
uses a **copy** of the launcher's prefix and of the game's data folder,
so the player's saves and settings are untouched (progress saved in a
run stays in the copy). It runs until the game exits or `<seconds>`
pass. With `LARPVK_MAPS=<prefix>` it also saves the game process's host
address map every minute as `<prefix><n>.maps` (S5 A5).

It runs Proton's own Wine directly, not umu, because umu loses the
fork's log. It sets the DLL overrides Proton would set, so vkd3d-proton
provides D3D12. Only one run at a time: each run's end kills any probe
`larp.exe`. Then:

```bash
sed 's/\x1b\[[0-9;]*m//g' game.log > game.txt
python3 tools/game-probe/xmem_report.py game.txt     # reservations, mapping, aliasing
grep "title slots device calls wrote" game.txt | tail -1   # S1 B1
grep "memory of the alias pool: reserved" game.txt | tail -1   # the fork's own alias counts
```

Nothing from the game goes into this repository: only counts and
numbers derived from the logs.

## If a run hangs

A probe run that crashes can leave the NVIDIA driver wedged
(2026-12-09): the dying process's thread holds the driver's lock, and
every later GPU or Wine process hangs in the kernel, past `kill -9`.
A run that sits at `ntsync: up and running` is the sign. Check `ps` for
processes in state `D` and `journalctl -k` for `blocked on an
rw-semaphore ... owned by task title-main`. Only a reboot clears it. Do
not start more GPU processes meanwhile, including the rig's tests.

`intermapRegisterDmaMapping` / `gpu_vaspace.c` lines in the kernel log
come with every run, healthy ones too; they do not mean trouble.
