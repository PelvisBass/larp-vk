# CFG structurizer: dxil-spirv's, evaluated (2026-12-08)

The fork's shader builder emits an **unstructured but reducible** control
flow graph: DXIL allows any branches. SPIR-V for Vulkan requires
structured control flow, with merge and continue blocks declared and
regions nested (worklist §1). So a direct GFX10 → SPIR-V emitter needs a
structurizer. Option (a) in the worklist was to take dxil-spirv's,
since the fork's graphs already pass through it today (vkd3d-proton
translates the fork's DXIL with dxil-spirv). This note tests that option.

## Result

dxil-spirv's `CFGStructurizer`, built standalone at commit
`7ce4a2d2aae9` (2026-12-02), was fed hand-built graphs through its own
IR (`CFGNode`, `Operation`, `PHI`). Each structurized module was checked
three ways:
1. `spirv-val` (Vulkan 1.3);
2. run on the RTX 5070 (`larpvk_rig cfg`, validation layers on for the
   500-graph batch);
3. compared, for each of 4096 threads, with a CPU walk of the
   **unstructured** graph. Each thread hashes the path of blocks it took
   and counts its steps, with branch decisions from a hash of (thread,
   steps, block). A wrong merge, a lost edge or a wrong phi changes the
   result.

| Set | Graphs | Values between blocks | Structurized | Valid | Match on GPU |
|---|---:|---|---:|---:|---:|
| Hand-written shapes: if/else, while, break from the middle, an inner block that continues the outer loop, a loop exiting to both a return and the code after, a break out of two loops, early continue, **the fork's shared-latch test graph**, **a header with two back edges** | 9 | Private variables | 9 | 9 | 9 |
| The same 9 | 9 | **SSA phis** | 9 | 9 | 9 |
| Random reducible, 4–20 blocks, seed 1 | 300 | variables | 300 | 300 | 300 |
| Random reducible, 4–20 blocks, seed 2, validation layers | 500 | variables | 500 | 500 | 500 |
| Random reducible, 4–20 blocks, seed 1 | 300 | **phis** (4,228 `OpPhi`, 484 loops in the output) | 300 | 300 | 300 |
| Random reducible, 4–40 blocks, seed 7 | 100 | phis | 100 | 100 | 100 |
| Forward-biased (the shape of compiled code), 4–160 blocks drawn, seed 11 | 200 | phis | 200 | 200 | 200 |

**1,418 runs over 1,109 distinct graphs, no failure.** The seed-1 set
and the hand shapes ran twice, once with variables and once with phis.
The negative control works: one changed bit in an expected result is
reported as a mismatch.

### The shapes the fork reshapes

The fork reshapes two patterns before handing its DXIL to dxil-spirv
(`Module::single_latches` in `bitcode.rs`), because dxil-spirv "never
finished" on them:
- a **shared latch**: a block whose two targets are both loop headers
  above it ("continue the outer loop" from inside the inner one);
- a **header with two or more back edges** ("continue" from two places;
  the title's irradiance-cache shading).

At the pinned commit, neither hangs:

| | Shared latch | Header with 2+ back edges |
|---|---:|---:|
| Hand shapes (the fork's own test graph, and a two-back-edge loop) | 1 | 1 |
| Random sets above (seeds 1, 2, 7, 11) | 204 graphs | 241 graphs |

All finished and all matched. The fork's notes name vkd3d-proton
builds from v3.1-83 on. The hang may have been fixed since, or may need
a larger real program to show.

**`single_latches` is ported** (`libs/cfg`, `larpvk::cfg`, with a
provenance note). It works on a minimal IR: blocks, head phis, and
Ret/Br/CondBr terminators. It has unit tests for both shapes, phi
rewriting and idempotence. With `CFG_LATCHES=1`, `cfg_eval` reshapes
every graph first and fails if either shape is left.

| Set (reshaped first) | Graphs | Shared latch / 2+ back edges before | Left after | Valid | Match on GPU |
|---|---:|---:|---:|---:|---:|
| Hand shapes, phis | 9 | 2 / 3 | 0 | 9 | 9 |
| Hand shapes, variables | 9 | 2 / 3 | 0 | 9 | 9 |
| Random, seed 1, variables | 300 | 44 / 60 | 0 | 300 | 300 |
| Random, seed 1, phis | 300 | 44 / 60 | 0 | 300 | 300 |
| Forward-biased, 160 blocks, seed 11, phis | 200 | 39 / 45 | 0 | 200 | 200 |

The expected results come from the **original** graphs, so the pass
changes no value. Over 509 distinct graphs (818 runs), 85 had a shared
latch and 108 a header with 2+ back edges. On the fork's own test
graph, the pass adds one block and dxil-spirv still emits a
byte-identical module. Why is not established: the structurizer may
build the same latch itself, or fold away blocks that only branch. `ctest -R cfg.structurizer`
includes the hand shapes and 100 random graphs reshaped.

### What this does not show

- **Size.** Random graphs that turn out reducible are mostly small. After
  structurizing, the 160-block batch has a median of 19 blocks (max 70)
  and 1 loop (max 5). Real shaders are bigger.
- **The fork's real graphs: done (2026-12-09).** The fork's translator,
  with the larp-vk probe (`tools/game-probe`), dumped the block graph of
  every program it emits for the game: 26,242 graphs, 5,657 distinct
  (median 50 blocks, the largest 24,291). Our `single_latches` port gives
  the fork's exact result on all 5,657. All 5,657 structurize
  (`cfg_eval <out> file cfg.txt`, with phis and latches first). Every
  module passes `spirv-val` and matches the CPU walk on the RTX 5070.
  1,082 graphs hold blocks unreachable from the entry; they are dropped
  first, as dxil-spirv's front end does. Without that, 11 of them failed a
  structurizer assertion, because unreachable blocks counted as
  predecessors. **The direct emitter must drop unreachable blocks before
  building `CFGNode`s.** The same 5,657 graphs built through
  `larpvk::emit::Builder` (`CFG_BUILDER=1`: phi form, LLVM codes, memory
  by device address) also all match on the RTX 5070.
- **Before that (kept for the record).** These already go through this structurizer
  in production today: vkd3d-proton translates the fork's DXIL with
  dxil-spirv. So the open question is narrower than "real graphs
  untested". It is whether the direct emitter hands it **the same
  reshaped graphs**. If it builds `CFGNode`s from the same blocks
  (`bitcode.rs` `Block` / `Term`, after `single_latches`), it does. A
  dump of each program's CFG (blocks, edges, phi sources only, no game
  content) through this harness would confirm it; that needs the shader
  corpus (W2).
- **Switches and kills: not needed.** The fork's terminators are only
  `Br`, `CondBr` and `Ret` (`bitcode.rs` `enum Term`).
- **Real values: now partly covered** (2026-12-09). With `CFG_OPS=1`,
  each block also runs instructions from the emitter's op table
  (`larpvk::spirv::llvm`). They are written into the block's dxil-spirv
  `Operation`s through a `DxilWriter`, the route the recommendation below
  takes. Each block runs a binary operator (all 13 integer codes,
  srem's two-instruction form included), a compare (all 10 integer
  predicates) feeding a select, and an i1 truncate/extend round trip.
  The expected results come from LLVM's semantics on the CPU.

  | Set (op table in every block) | Graphs | Valid | Match on GPU |
  |---|---:|---:|---:|
  | Hand shapes, variables | 9 | 9 | 9 |
  | Random, seed 1, phis | 300 | 300 | 300 |
  | Random, seed 2, variables | 300 | 300 | 300 |
  | Forward-biased, seed 11, phis, `single_latches` first | 200 | 200 | 200 |

  Negative control (`CFG_RAW_SREM=1`, a bare `OpSRem` in the srem
  blocks): 18 of 100 graphs are wrong on the RTX 5070 and none on
  lavapipe. That is the driver bug the table works around, so the check
  does see wrong values through structurized control flow.

## What it costs to take

### It can emit the descriptor-heap model (S1)

Everything S1 verified was emitted through our own `spirv-emit`. So the
question was whether dxil-spirv's `SPIRVModule` and its glslang builder
can produce the same constructs. Its pinned `spirv-headers` have all the
enums. The builder has `makeUntypedPointer` but lacks four constructs,
and dxil-spirv itself never emits them:
- `OpTypeBufferEXT`;
- `OpConstantSizeOfEXT`;
- `OpDecorateId` (for `ArrayStrideIdEXT`);
- `OpUntypedVariableKHR` registered with the entry point.

`tools/cfg-eval/dxil-spirv-descriptor-heap.patch` adds them: **55
lines** in `SpvBuilder` and `SPIRVModule`. With it, the rig's
heap shader (`heap_transform()`: two storage buffers from the resource
heap at slots given in push data) was rebuilt through `SPIRVModule` and
dxil-spirv IR (`cfg_eval <dir> heap`). The result:
- `spirv-val` clean (Vulkan 1.4);
- run with `larpvk_rig heap <file>` on the full NVIDIA heap (1,045,552
  slots, slots 1000 and 1,045,549): **65,536 of 65,536 correct**,
  validation layers clean.

The patch is ours to carry while dxil-spirv is vendored. It is small
and touches no structurizer code.

### Size

**The subset links alone** (verified): the harness built against only
the files below, without dxil-spirv's DXIL parser or LLVM bitcode
reader, structurizes and runs correctly. The one non-obvious build flag
is `-DAMD_EXTENSIONS`. This is now the `larpvk::structurizer` target
(`libs/structurizer`): fetched at the pinned commit, patched, never
copied into the repository. It cross-builds for Windows.

The structurizer cannot be taken alone. It emits into dxil-spirv's
`SPIRVModule` (`module.get_builder()` 37 times, `allocate_op` 25,
`allocate_id` 10, `create_variable` 5), which wraps glslang's SPIR-V
builder.

| Part | Lines | Licence |
|---|---:|---|
| `cfg_structurizer*.cpp/.hpp`, `node*.cpp/.hpp` | 5,955 | MIT (Hans-Kristian Arntzen for Valve) |
| `spirv_module*`, `descriptor_qa.*`, `ir.hpp` | 6,645 | MIT |
| glslang `SpvBuilder`, `thread_local_allocator`, `logging` | 4,459 | BSD-3 (LunarG, Google) and MIT |
| **Total** | **~17,000** | Both GPL-3.0-compatible; keep the notices |

The input it wants is simple: a `CFGNode` per block, with
`ir.operations` (opcode, result id, type id, arguments), `ir.phi`,
and a terminator (branch, condition, switch, return, kill). This is close
to the fork's `bitcode.rs` IR (`Op`, `Term`).

### Recommendation

1. **Take `SPIRVModule` and the structurizer as one unit**, vendored at a
   pinned commit, in `libs/` with its licence files, plus the 55-line
   descriptor-heap patch (verified above). The emitter then
   produces dxil-spirv IR (`CFGNode` / `Operation`) instead of SPIR-V
   words, and `SPIRVModule` writes the module. Our own
   `libs/spirv-emit` stays for the rig and for types, constants and
   declarations through `get_builder()`, or is dropped for shaders.
2. Not recommended: cutting the structurizer loose from `SPIRVModule` to
   emit through `spirv-emit`. It allocates ids, types and variables while
   it works, so this means rewriting about 80 call sites and keeping two
   id spaces in step. That costs more than vendoring 6,600 lines.
3. It is C++, so it carries into the rewrite unchanged.

## Reproduce

In the build: `ctest -R cfg.structurizer` runs the 9 hand shapes, 100
random graphs with phis, the same reshaped by `single_latches`, the op
table in every block (hand shapes and 100 random graphs), and the heap
shader through `SPIRVModule`. Each
module goes through `spirv-val` and is checked on the GPU (CI: lavapipe).
`larpvk_cfg_eval` takes the same arguments as below.

Or by hand, after `cmake --build build`:

```bash
tools/cfg-eval/run.sh <out>/hand                 # the 9 shapes
tools/cfg-eval/run.sh <out>/heap heap            # S1 heap shader via SPIRVModule
CFG_PHI=1 tools/cfg-eval/run.sh <out>/r1 300 1
CFG_PHI=1 CFG_FWD=1 CFG_MAX=160 tools/cfg-eval/run.sh <out>/f1 200 11
CFG_BUILDER=1 tools/cfg-eval/run.sh <out>/b1 300 1   # through larpvk::emit::Builder
```

`run.sh` uses the build's `larpvk_cfg_eval` (the build fetches
dxil-spirv at the pinned commit and applies the heap patch) and runs every
module through `spirv-val` and `larpvk_rig cfg`.
