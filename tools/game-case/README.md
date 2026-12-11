# Game cases: real programs, real data (W2)

A case is one execution of one of the game's programs, captured from the
running game by the probe build of the fork (`tools/game-probe`), replayed
on our path by `larpvk_rig gamecase <case folder>`, and compared bit for
bit with what the game produced under the fork.

Cases hold the game's own data (textures, constant blocks). They stay in
`~/.cache/larp-vk/probe/cases`, never in this repository. Only the tools
and derived counts live here.

## Capture

Run the probe build with, for the programs wanted (container hashes, as
the probe's `dispatches` census lines name them):

```bash
LARP_CAPTURE='Z:\…\capture' LARP_RECORD=<hash>,<hash> LARP_RECORD_FIRST=1 \
LARP_RECORD_TOGGLE_GB=2 LARP_RECORD_POOL_MB=256 LARP_RECORD_CHUNK_MB=64 \
LARPVK_GAME_DIR=… bash tools/game-probe/run-game.sh <seconds> <log>
```

Once the programs run, in the capture folder: `touch record` (the fork's
pass recorder starts: textures in and out, constant blocks as the card
read them), a few seconds later `touch now` (a frame dump: each
dispatch's user data and table entries), then `touch record` again to
stop. `LARP_INPUT_SCRIPT` presses buttons for runs nobody plays.

## Extract and replay

```bash
python3 tools/game-case/extract.py <capture> <hash> <emit_out>/emit.log <skeletons> <sigs> <cases>
larpvk_rig gamecase <cases>/<hash>-e<exec>
LARPVK_CASE_MUTATE=1 larpvk_rig gamecase …   # must report DIFFERS
```

`emit.log` comes from `larp translate` with `LARPVK_EMIT_OUT` (its `c=`
joins the container hash to our module); the skeleton and signature
files from `LARPVK_SKELETON_DUMP` / `LARPVK_SIG_DUMP`.

The table's user-data word is 32 × its first position, and the program
finds each view through the fork's `t252` list. In play, positions run
past a million, beyond the 2^20 heap slots NVIDIA gives. So the replay's
list maps the case's positions to heap slots 1, 2, … and every other
position to an empty slot 0.

## What it covers today

Compute programs with one or more descriptor tables whose entries are 2D,
2D-array, or 3D textures (storage or sampled, including depth SRVs),
constant blocks, untyped or typed buffer views (`raw` / `buf`), root
buffer views (`root`), and directly indexed heap buffer views (`tbuf`
from `LARP_RECORD_HEAP`). `--all` also takes executions outside the
dumped frame, with the user data of a dumped one. Draws: see below.
Not yet for compute: buffer UAV readback, immediate samplers, programs
reading title memory directly. The copies are linear, so detiling is not
exercised.

## Draw cases (graphics)

```bash
python3 tools/game-case/extract_draw.py <capture> <hash of any stage> <emit_out>/emit.log <skeletons> <sigs> <samplers> <cases>
larpvk_rig gamecase <cases>/<hash>-e<exec>
```

`<samplers>` is the probe's `LARPVK_SAMPLER_DUMP` file from
`larp translate`: per program, its immediate samplers and which user
dwords are tables. The rig sees a draw case by its `pixel-skeleton.txt` or `mesh-skeleton.txt`.
It then:
- lowers both programs and links the pixel inputs to the vertex outputs
  by semantic;
- places the views behind their positions, as compute cases do;
- makes the immediate samplers from the fork's static sampler values;
- draws into targets of the game's formats, with the game's viewport (a
  negative height: D3D's y runs down), scissor, cull mode, winding and
  blend.

Draws also cover:
- mesh programs, with no pixel stage;
- depth targets (loaded from the game's copy before the draw, compared
  after), depth bias, clamp and clip;
- per-target blend;
- targets prefilled with what they held before the draw.

The probe recorder copies targets and depth before the draw. It also
copies the indirect arguments and buffer views, root views to their
real extent (geometry pools, up to 256 MiB, once per frame and address),
and each execution's viewport, scissor, user data and pipeline state. A
program can have several pipelines: the shadow pass has one per cascade,
each with its own depth bias.

Case lines beyond the compute ones:
- `draw mesh x y z` or `draw v i fv fi`;
- `viewport`, `scissor`, `raster`, `blend`, `blendt k …`, `user`;
- `sampler` (pixel stage), `vsampler` (first stage);
- `target k fmt w h pitch out [before]`;
- `depth fmt w h pitch before out`;
- `depthstate test write func bias clamp slope clip`;
- `root t<n> file`: a root buffer view;
- `tbuf <heap slot> <fmt> <file>`: a typed buffer view at a title heap
  slot the program indexes directly, not through a table. The probe
  copies those slots when `LARP_RECORD_HEAP=<slot>,…` names them. The
  shadow pass reads its meshlet list this way, at slot 153. Format 0 is
  a raw (byte address) view, made as a storage buffer (supported, not
  yet used by any case).

Targets take the pipeline's render-target format when the frame dump
gives one (`rtv [...]`), not the resource's. A typeless resource drawn
through an `_SRGB` view must be encoded as sRGB. The G-buffer's target 0
is one: `R8G8B8A8_TYPELESS` drawn as `R8G8B8A8_UNORM_SRGB`.

Two facts the extractor relies on:
- the recorder's `t<n>` is root slot n, as the frame dump's `@s<n>`, and
  the stages share root slots;
- frame dump records can span lines (descriptor descriptions hold
  newlines).

Not yet: vertex buffers (draws whose vertex program has `POSITION`-style
inputs), indexed draws.

Debugging:
- `RIG_DETAIL=1` prints each stage's user data, root views, samplers
  and varyings.
- `LARPVK_CASE_SPIRV=<prefix>` writes both linked modules.
- `LARPVK_CASE_SPIRV_IN=<prefix>` reads them back instead, edited by
  hand. With the Khronos validation layer and debug printf
  (`VK_LOADER_LAYERS_ENABLE='*validation' VK_KHRONOS_VALIDATION_PRINTF_ENABLE=1
  VK_KHRONOS_VALIDATION_PRINTF_TO_STDOUT=1`), an
  `OpExtInst … NonSemantic.DebugPrintf` added to the module prints
  values per invocation. The layer works with our descriptor-heap
  pipelines.
- `LARPVK_CASE_SAVE=<prefix>` writes our targets and depth.
- `LARPVK_CASE_FILL=<byte>` fills every texture with one byte, which
  shows whether the textures reach the output at all.

## Replaying a program's cases

```bash
bash tools/game-case/replay-all.sh build/rig/larpvk_rig <cases> <hash>
```

Each case gets one of three verdicts:
- matches bit for bit;
- differs;
- checks nothing: the game's outputs equal the textures' contents
  before, so a dispatch that wrote nothing would also "match".

`LARPVK_CASE_MUTATE=1|all|two|zero` changes the constant blocks first.
It must then fail. `two` sets every dword to 2, so a size used only in a
clamp such as `UMin(x, size - 1)` binds; raising a size or zeroing it
never does, since 0 − 1 wraps. `LARPVK_CASE_INPUTS=<case>` takes the
textures' contents before from another case.

## Results

| Program, words of our SPIR-V | What it does | Executions | Result (RTX 5070) |
|---|---|---|---|
| `862232eb24a1ccfd`, 914 | Fills a float texture with one value from its constant block | 2 | 2 match |
| `f4ec8e2b4d2439f8`, 940 | Four 40×23 UAVs | 30 | 30 match |
| `57618bcd8cc9101e`, 1,069 | 320×180 RGBA16F | 30 | 30 match |
| `811d22a5c9d794db`, 2,783 | Two 256×256 in, two out | 29 | 27 match, 2 check nothing |
| `c3ed1564a33b2649`, 3,270 | 7×4 → 1×1 RGBA16F reduction | 30 | 30 match |
| `6aa0d2e1c65940f3`, 3,485 | 107×60 → 36×20 R11G11B10 downsample, min/max, FMad | 30 | 30 match |
| `ddff4833d895caf0`, 4,384 | 256×256, three outputs, rounding | 29 | 27 match, 2 check nothing |
| `ee153b918d4ef2c9`, 7,553 | 512×512, eight views, three constant blocks | 29 | 29 match (weak: every recorded output across all 31 cases clears to `0.0`; mutating constants drops lavapipe time 17×, confirming they are read, while every pixel still takes the write-zero path) |
| `773e5dd5d74eba77`, 8,288 | 853×480 R8 | 30 | 30 match |
| `92298455bb30ed0e`, 8,900 | Three 14×8 in, 5×1 RGBA32F out | 30 | 30 match |
| `052a2316a03b9ba1`, 31,667 | 33×33×33 RGBA16F colour lookup table, 717 FMads | 30 | 30 match (after the NoContraction fix) |
| `5bb23d336331db1d`, 5,173 | 64×64×64 RGBA16F volumes | 29 | 29 match |
| `eac3d51050d9cc0c`, 889 | 54×30 R32G32B32A32 UAVs | 30 | 30 match |
| `497f59fd986aaebb`, 6,420 | | 30 | 30 check nothing |
| `0560ac646b358460`, 1,163 | | 30 | 30 check nothing |
| `b6f96675c747d36a`, 759 | 256×256 RGBA32F | 29 | 29 check nothing |
| `bdf438d5731d36cc`, 3,111 | 512×512 | 2 | 2 check nothing |

### Draws (captures L, R, T, V)

| Program | What it does | Executions | Result (RTX 5070) |
|---|---|---|---|
| `0309a446…` + `4f4ec7b1…` | Final frame pass, 1706×960 (3.69M pixels), with a 64×64×32 noise array | 44 | 44 match |
| `088013d3…` (pixel) | Full-screen pass reading a buffer view | 44 | 44 match |
| `3fcf2e87…` (pixel) | 14×15 target, all zero | 44 | 44 match (weak: the output is zero) |
| `db875f50…` (mesh only) | Shadow map: indirect mesh draw, 1–67 groups, into a 1024×4096 D16 atlas, four cascades, slope bias, depth clamp | 150 | 150 match |
| `3a087a87…` + `89069e13…` | G-buffer: indirect mesh draw into six 1706×960 targets and D32S8 depth | 1 that draws (55 of 56 recorded have 0 groups) | Differs at 2 pixels the game covers and we do not (see below). Every pixel we cover matches once target 0 is the sRGB view (by a hand-edited case) |
| `857b2e13…` + `63051e97…`, `c962201c…` + `57a27c5e…` | G-buffer: direct mesh draws | 4 | 4 check nothing (they changed no visible pixel) |

The G-buffer's missing pixels: this program's mesh shader reads a heap
slot number out of the geometry pool, then the meshlet list from that
slot (7423 in the recorded execution, found by debug printf). The
recorder cannot see the slot ahead of time, so it must be named. That
capture has not run yet; see `docs/status.md`.

Not yet replayed: `10efcf59eb60cca7`, `3a56bc8c4389a473` and
`4e5d5eee2aaffd68` (an entry's copy missing), and `93fb87bdc7295d2b`
(a copy named in the index is not in the packs).

## Pictures

`showcase.py <out> <rig> <final-frame case> <shadow case> <G-buffer case> <LUT case>`
writes PNGs of the game's outputs beside ours, a difference map, and a
`facts.json`. They show game content, so `<out>` must be outside the
repository.

