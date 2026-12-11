# Vulkan host backend: portable-first plan

Status: **draft**, updated 2026-12-08. This copy is canonical; the copy in
the fork clone (`larp/docs/vulkan-backend-plan.md`) is the first draft and
is not maintained. Progress: [`status.md`](status.md).
- Surveyed against `larpcity/larp` `main` at `9135afc` (v1.3.0 integration)
  on 2026-12-08.
- **Lock-down point:** when the upstream C++ rewrite is released, this
  plan is revisited, the interfaces are frozen against the rewrite's real
  architecture, and full backend work begins (§7).

---

## 1. The rule every work item must pass

> **Would this still be worth having if the Rust fork disappeared tomorrow
> and the C++ rewrite turned out to be built differently from what we
> guessed?**

If not, it waits until lock-down. In practice:

| Build now (survives the rewrite) | Defer until lock-down (likely outdone) |
|---|---|
| Facts about the **console** and about **Vulkan**. Neither changes, so specs written in those terms stay true. | Facts about the **Rust fork's internals**. They change daily: 147 branches, PRs past #4000. |
| **Standalone C++ libraries** with a small C interface and their own tests. | Refactors inside `larp-gpu` / `larp-shader` (the old "narrow the seam" phase). |
| **Test data and harnesses** that any implementation can be checked against. | Performance tuning, frame pacing, VRAM budgets: tied to a host design that will be replaced. |
| **Thin, disposable adapters** in the Rust fork, used only to run the libraries against the real game. | Vendor SDK integration (DLSS, FSR, Streamline, Reflex), settings/UI, release packaging, pipeline-cache policy. |

The aim is for anything made today to have something to **plug into**
later, not something to **be rewritten** later.

### 1.1 We follow the fork's approach: one game, one build, rules per program

larp's performance comes from narrowing the problem as far as it goes:
- **one title, one fixed retail build** that is never updated;
- so **per-program rules keyed by hash** hold for good
  (`larp-shader/src/emit/by_hash/`: replaced code, lowering rules,
  chosen forms);
- **hand-written replacement shaders** for the programs that matter most
  (`shaders/replace/`, 86 programs);
- engine-specific fixes at known offsets in the retail executable.

The Vulkan backend keeps all of this. It is not a general-purpose layer.
Concretely:
- the translator keeps the fork's lowering and its by-hash rules (W4
  option A drives a SPIR-V builder from that same lowering, so rules
  apply unchanged);
- the replacement shaders compile to SPIR-V with DXC's descriptor-heap
  mode (70 of 86 already do: `docs/reports/replacement-shaders.md`). They run
  unchanged if the backend also supplies the fork's host tables (`t252`
  table lists, `t253` shifts, `t255` strides, heap-layout constants) as a
  compatibility layer. Porting each to the simpler S1 contract is
  optional, later work;
- the conformance corpus (W2) is keyed by program hash from that one
  build.

Nothing is spent on other titles, other builds, or general robustness
the title does not need.

### 1.2 Target hardware for now: the maintainer's machine

Development and every verification run on **one machine**: an RTX 5070
(Blackwell) on Linux. The title runs as a Windows program under
Wine/Proton, which is the shipping path. Native Windows and AMD/Intel are
**not tested** and nobody is available to test them. The specs mark
anything about them as *assumed*, and they block nothing. Features that
only those platforms need are deferred. RTX 3000+ remains the stated
minimum; Blackwell is the only one tested.

---

## 2. Why Vulkan, and what it does not change

Today on Linux, everything runs inside Wine/Proton:
- **API:** title → D3D12.X calls → `larp-gpu` → host D3D12 →
  **vkd3d-proton** → Vulkan → driver.
- **Shaders:** GFX10 ISA → `larp-shader` → DXIL → **dxil-spirv** →
  SPIR-V → driver.

A Vulkan backend removes the two bold hops: one API translation and one
shader translation instead of two each. It also gives lower-level control
than D3D12 exposes: descriptor buffers, explicit memory types, pipeline
libraries or shader objects, and queue families.

**It does not remove Wine.** The loader and the HLE layer are Win32
throughout. Under Proton, Vulkan calls pass through Wine's thin
`winevulkan` thunk. A native Linux build is a separate project, out of
scope here.

**Upstream status:** the Rust fork's maintainers closed #882 ("isn't
planned"). This is our own work, aimed at the C++ rewrite.

---

## 3. Workstreams

Five streams, in order of how long they will stay valuable. W1 and W2
need no C++ code at all and can start immediately.

### W1. Specifications: console → Vulkan (most durable)

Markdown documents in the new repository (§5). Each one states the
console behavior, the Vulkan mapping, and the evidence for it. Sources
are the console behavior the Rust translator already encodes and the
Vulkan spec. The Rust code is cited as *evidence*, never as the design.

| Spec | Content | Where today's knowledge lives |
|---|---|---|
| **S1 Binding model** | Console user-data dwords, 32-byte view and 16-byte sampler descriptors, descriptor tables and heaps, root CBV/SRV, vertex fetch, in Vulkan terms: push constants, descriptor buffer (or bindless set), buffer device address. Fallbacks for each. | `larp-shader/src/emit/mod.rs` (header), `resource.rs`, `descriptor/host.rs` |
| **S2 Resource states → sync** | Every console resource state and barrier (legacy and enhanced) → `VkImageLayout`, `VkAccessFlags2` and `VkPipelineStageFlags2`. Covers the console-only state bits above bit 25, and queue-ownership transfer. | `larp-gpu/src/barriers.rs`, `host.rs` (`pc_state`, `texture_state`) |
| **S3 Formats** | Console texture/buffer formats and typed-load formats → `VkFormat`; view-compatibility classes; BC/compression; format support fallbacks. | `formatviews.rs`, `texture.rs`, `emit/` typed loads |
| **S4 Samplers** | Console sampler words → `VkSamplerCreateInfo`: border colors, anisotropy, comparison, LOD bias and clamp. | `emit/sampler.rs` |
| **S5 Memory model** | How the GPU sees the title's unified memory, and the Vulkan options for it: memory types, ReBAR, `VK_EXT_external_memory_host`, sparse binding for reserved resources. | `pager.rs`, `regions.rs`, `memory.rs`, `sparse.rs`, `heaps.rs` *(not yet traced; first task)* |
| **S6 Shader semantics** | GFX10 semantics the emitter must reproduce, in SPIR-V terms: wave64 on 32-lane hosts, scalar/vector registers, EXEC masking, LDS, DPP/permute, float controls (`NoContraction`, denormals, NaN min/max), ray query, mesh output. | `emit/lower.rs`, `emit/own_bits.rs`, `emit/bitcode/pairs.rs`, `emit/rayquery.rs` |
| **S7 Feature matrix** | Appendix A, kept current, with every row marked verified or open. | grep evidence |

Done when each spec has a reviewer's sign-off and every claim cites
either the Vulkan spec or a console-behavior test from W2.

### W2. Conformance corpus and harness (durable)

The aim is a way to prove that *any* implementation (Rust fork, our
libraries, the C++ rewrite) translates a console program or command
sequence correctly.

- **Start with synthetic cases.** These are small console programs with
  known inputs, in the style of the fork's existing
  `larp-shader/src/emit/buffer_tests.rs`. That file already translates
  synthetic console programs, runs them on the host GPU and on WARP, and
  compares results bit for bit. Synthetic cases contain no game data, so
  they can go in git.
- **Real programs come second and stay local.** Game shaders and data are
  copyrighted, and AGENTS.md forbids committing them. The repository holds
  only:
  - a **manifest** (program hashes, stage, wave size, which rules apply);
  - an **extractor tool** that builds the corpus from the user's own
    game files.

  Capturing a live dispatch's inputs is not proven to be possible. With
  direct heap indexing and title memory read in place, a dispatch can
  reach memory that no list of bindings describes. Check this before
  promising it.
- **Reference outputs** come from today's working path. On Linux that
  path is D3D12 through vkd3d-proton under Wine; on Windows it is native
  D3D12. Every dump header records the adapter, the driver, which path
  was used and the fork's commit. Each case is stored in a plain,
  documented format: a header plus the raw input buffers, user data and
  outputs, with no Rust types.
- **Harness:**
  - a C++ test runner that loads a case, runs it on Vulkan through W3 and
    W4, and compares bit for bit, or within a ULP tolerance where S6
    allows it;
  - it reports results per program hash;
  - it runs wave32 and wave64 hosts separately.

Done when compute programs can be dumped from the fork and replayed by
the runner, with a pass/fail report.

### W3. `vktranslate`: stateless console → Vulkan translators (durable), plus a test rig (disposable)

The only interface that is truly fixed is the title's D3D12.X surface. A
backend behind that surface is a host object model: lists, memory,
residency, descriptor management. Building it means redoing most of
`larp-gpu` (145k lines), and the rewrite's own design will decide what
it looks like. So W3 builds only the parts with no host design in them:

- **Durable (`vktranslate` library):** pure functions from console
  descriptions to Vulkan structures, with no device and no state. The
  input is the **D3D12.X description** the title passes (DXGI formats,
  view descriptions), plus the console-only sampler and placed-view
  words. Heap slots do not hold RDNA2 hardware descriptor words (S1 §1,
  correction of 2026-12-09). Shader code does, for immediate samplers
  (S#) and buffer descriptors built around addresses (V#), so S4 and the
  emitter also decode hardware words.
  - console resource states and barriers → `VkImageLayout`, access and
    stage masks (S2);
  - console formats → `VkFormat` and view compatibility (S3);
  - console sampler words → `VkSamplerCreateInfo` (S4);
  - console view descriptors → the descriptor-buffer encoding of S1;
  - console resource descriptions → `VkImageCreateInfo` /
    `VkBufferCreateInfo`.

  Each function is checked by table tests. Whatever the rewrite's host
  looks like, it needs these exact answers.
- **Disposable (test rig, lives with the W2 runner):** the minimum
  Vulkan setup to replay a case:
  - Vulkan 1.3, VMA, one compute queue;
  - a descriptor buffer and buffer device address;
  - dispatch, then read back.

  It is not a backend and is not meant to become one.
- **Interface style:** C++20, plus a thin C interface used only by the
  Rust adapter.

Done when `vktranslate`'s table tests cover S2–S4 and the rig replays W2
compute cases with Khronos validation (synchronization validation
included) clean.

### W4. `spirv-emit`: C++ SPIR-V emission library (durable in its lower half)

Most of the translator's value is the console semantics in `emit/lower.rs`
(16.5k lines). That code reaches DXIL only through the LLVM-style builder
in `emit/bitcode.rs` (`V`, `Bin`, `Cast`, `Rmw`, `Term`) and about 28
`dx.op` call sites. That gives three options:

| Option | What it costs | Portability |
|---|---|---|
| **A. Builder only (chosen before lock-down)** | A C++ SPIR-V module builder with S1's binding layout. The Rust lowering drives it in place of `bitcode.rs`; `dx.op` calls get SPIR-V forms. | High. Any lowering, Rust or C++, needs a SPIR-V builder. |
| B. C++ lowering from GFX10 opcodes | Re-derives `lower.rs` in C++: the largest single job in the project. | Medium. Duplicates what the rewrite must contain anyway. |
| C. dxil-spirv on today's DXIL | Small. | Low. Adds a second binding model; useful only as a stopgap. **And it keeps the fork's shadow copies** (checked 2026-12-09): DXIL has no load from an integer address, so the fork reaches title memory through a "memory directory" handle (`lower.rs`, `root_srv_handle(SLOT_MEMORY)` → `rawBufferLoad`) that points at its copies. Translating that DXIL would carry the copies along, against D1. Useful only as a reference to diff against |

**Before lock-down, build A only:**
- types, constants and structured control flow with merge/continue
  annotations;
- **a CFG structurizer**: the fork's builder emits an unstructured
  reducible CFG, which SPIR-V does not accept (finding of M1,
  `docs/reports/m1-emitter-worklist.md` §1). dxil-spirv's structurizer (MIT),
  tested on 1,109 graphs with no failure, and able to emit the S1 heap
  model with a 55-line patch (`docs/reports/structurizer-eval.md`);
- decorations, entry points, and the S1 binding layout;
- small helpers that are pure SPIR-V idioms, such as float-control
  decorations and subgroup ops.

**Defer the console semantics in C++** (wave64 emulation, typed-format
conversions, and so on) until the rewrite shows whether it keeps a
DXIL-style lowering, or has its own lowering that could target the
builder.

**Validation:** `spirv-val` on every output, plus W2 bit-exact replays
driven from the fork's Rust lowering.

Start with **compute** programs (the simplest stage, and the one W2
covers first), then vertex/pixel, then mesh, then ray query.

Done when the W2 synthetic compute cases pass through the Rust lowering
→ C++ builder → rig, on wave32 and wave64 hosts.

### W5. Rust-fork adapter (disposable by design)

This exists only so W2–W4 can be exercised against the real game before
the rewrite exists.

- The W2 dump hook.
- A path from the Rust lowering into `spirv-emit`'s builder (W4 option A)
  through the C interface. The fork already builds C++
  (`crates/larp-gpu/build.rs` compiles the D3D12 Memory Allocator), so no
  new build machinery is needed.
- **No rendering through the fork.** Running the title screen on Vulkan
  inside the fork would need a full backend, and that waits for
  lock-down.
- Lives on a branch of our fork, rebased on **release tags only**, never
  continuously. It may break between rebases, and that is accepted.
- Kept small: if it grows past a few hundred lines, that is a sign work
  is going into the wrong place.
- **As built (2026-12-09):** the fork writes each program in the
  probe's skeleton text plus its signature line and hands both to
  `larpvk_emit.dll` (`libs/emit`, C interface `emit.h`) loaded at run
  time, instead of compiling our C++ into the fork through `cc`. About
  100 lines in the probe patch; the fork's build is unchanged. A native
  path (the Rust lowering calling the builder op by op) is for the
  rewrite, not this adapter.

---

## 4. Explicitly deferred until lock-down

- Any refactor of `larp-gpu` or `larp-shader` internals.
- A full backend: ray tracing pipelines, ExecuteIndirect / command
  signatures, sparse tuning.
- DLSS / DLSS-FG / Streamline, FSR / FSR-FG, Reflex, NvAPI replacements.
- Pipeline caching and its PR #376-style scoping (vendor, driver,
  `pipelineCacheUUID`).
- Device-loss reporting (`VK_EXT_device_fault`, Aftermath for Vulkan),
  overlay, capture tooling.
- Backend selection, settings, release channels.
- Native Linux (port of the loader and HLE).

Each item gets *notes* in W1 when we learn something about it, but no
code.

---

## 5. Repository and tooling

| Choice | Decision | Why |
|---|---|---|
| Location | **A new standalone repository** (e.g. `larp-vk`), not a branch of the Rust fork | Nothing in it depends on the fork's churn. The rewrite can pull it in as a submodule or copy it whole. |
| Language | C++20 | Expected to match the rewrite. Confirm the standard at lock-down. |
| Build | CMake | The common denominator. Easy to wrap from `cc`/Cargo for W5. |
| Dependencies | Vulkan-Headers, VMA, SPIRV-Headers, SPIRV-Tools (validation), a unit-test framework (Catch2 or GoogleTest) | All permissively licensed and widely used. |
| Licence | GPL-3.0-or-later | Same as the fork, so knowledge and code can move in both directions. |
| CI | Linux build + unit tests + `spirv-val`; Vulkan tests on lavapipe (software) where possible | Real-GPU runs are manual, with results posted per program hash. |
| Content rules | No game data, dumps or titles, matching the fork's AGENTS.md | Legal safety, and lets the rewrite adopt the repository unchanged. |

---

## 6. Milestones (pre-lock-down)

| # | Milestone | Streams | Exit criteria |
|---|---|---|---|
| M0 | Repository skeleton, CI, licence, content rules | — | Builds empty libraries; CI green |
| M1 | S1 binding model and S5 memory model drafted; work list of every `dx.op` and builder construct `lower.rs` uses | W1 | Reviewed; open questions listed; work list sizes W4 |
| M2 | Dump format and dump hook for synthetic cases | W2, W5 | Fork dumps the same case twice and the dumps match byte for byte (proves the harness without throwaway replay code) |
| M3 | `vktranslate` S2–S4 tables + test rig compute replay | W3 | Rig replays one hand-written SPIR-V compute case; table tests pass; validation clean |
| M4 | `spirv-emit` builder, driven by the Rust lowering | W4, W5 | W2 synthetic compute cases pass on wave32 + wave64 |
| M5 | Graphics-stage cases | W1, W2, W4 | Replayed vertex/pixel cases (no live rendering) pass; S6 complete |
| M6 | Pre-lock-down report | all | Pass rates per stage, the open items from Appendix A, and a list of interface questions for the rewrite |

---

## 7. Lock-down (when the C++ rewrite is released)

1. **Read the rewrite's architecture**: how it models command lists,
   memory, descriptors, and the shader translator's front end.
2. **Interface fit review.** For each of `vktranslate`'s functions and
   `spirv-emit`'s builder API, decide one of:
   - adopt as is;
   - adapt with a shim;
   - re-cut.
   Record each decision.
3. **Freeze the interfaces** and retire the W5 adapter.
4. **Run W2 against the rewrite** to establish its D3D12 (or whatever it
   ships with) baseline.
5. **Start the full backend** in the rewrite, roughly:
   - graphics parity;
   - shader parity on all stages;
   - ray tracing / indirect / sparse;
   - vendor SDKs;
   - caching and device-loss reporting;
   - opt-in release on Proton, then per-platform default decisions from
     measured numbers.

   The deferred list in §4 becomes this backlog.

---

## 8. Risks

| Risk | Mitigation |
|---|---|
| The rewrite's architecture doesn't fit our interfaces | Only stateless translators and a SPIR-V builder are built, with no host object model; the specs (W1) and corpus (W2) survive regardless |
| Licence incompatibility: code derived from the GPL fork must stay GPL | If the rewrite is not GPL-compatible, only clean-room material ports: specs written from the console's behavior and the Vulkan spec, not from Rust code. Keep the W1 specs free of copied code, and track which C++ code is derived from the fork |
| The rewrite ships its own Vulkan backend | W1 specs and W2 conformance still help it. Offer them upstream instead of competing |
| Work in the fork gets outdone by upstream changes | Only W5 touches the fork; it is small, disposable, and rebased on release tags only |
| The corpus can't be shared (copyright) | Manifests + extractor + synthetic tests in git; real data stays on each contributor's machine |
| Bit-exact comparison is too strict across vendors | Float rules in S6; per-case ULP tolerances recorded in the manifest |
| Solo-developer pace | Each milestone stands alone. Even M1–M2 (specs + harness) are useful to the rewrite if nothing else gets done |

---

## 9. Open questions

1. **Watch for these from the rewrite, and adjust as soon as they
   appear** (none is public as of 2026-12-08: the fork's README, docs and
   issues say nothing about it):
   - its licence (§8);
   - C++ standard and build system (§5);
   - whether its shader translator keeps a DXIL-style lowering (W4);
   - its host API.
2. ~~descriptor_buffer or descriptor_heap?~~ **Answered:** descriptor
   heap (NVIDIA 610+, RADV/ANV from Mesa 26.2, exposed under Wine);
   descriptor buffer only as a fallback (S0, S1).
3. ~~How does the GPU see title memory?~~ **Answered:** the fork uses
   shadow copies (S5 §2). Vulkan can map the title's memory at its GPU
   address, so CPU address = GPU address, natively and under
   Wine/Proton (S5 §3, demonstrated on an RTX 5070).
4. Needs AMD hardware: RADV device addresses, placed and aliased mapping,
   and the 64-byte RDNA2 heap stride (S5 A2, S1).

## 10. Decisions (2026-12-09)

The maintainer asked me to make the technical calls. Each is recorded
with its reasoning, and each can be reversed if a later measurement says
so.

| # | Decision | Why | What would reverse it |
|---|---|---|---|
| D1 | **Memory model: design A-W under Proton (shared memory, imported and placed at the same address), design A natively** (S5 §3, §3.1a) | It removes the fork's ~15k lines of shadow copies, watching and copy-back. It is demonstrated up to 8 GiB under Wine 11.23, GE-Proton11-17 and Proton Experimental. The 32-bit heap fits below 4 GiB if allocated first (S5 A1) | The real process failing to place blocks at their GPU addresses (S5 A5), or the 55 GB/s system-memory read rate costing frames that a VRAM cache cannot win back |
| D2 | **Shader emitter: produce dxil-spirv IR and use its structurizer and `SPIRVModule`** (vendored with the 55-line descriptor-heap patch), with our op table writing through `DxilWriter` | The fork's 26,148 real programs pass through the same structurizer in production today. Our `single_latches` port gives the fork's exact result on all 5,657 distinct real graphs. The structurized real graphs are checked on the GPU (structurizer evaluation) | The structurizer failing real graphs that the fork's own vkd3d-proton path handles |
| D3 | **Descriptors: `VK_EXT_descriptor_heap`, title slot k = heap slot k; keep the fork's per-draw table lists for now** (S1) | The heap is proven slot for slot. Lists are the fork's tested answer to slots changing under in-flight draws. Removing them waits on a measurement | A game run showing that slots are never reused while their draws are in flight |
| D4 | **Replacement shaders: compile the fork's HLSL with DXC in heap mode after the four mechanical rewrites** | 86/86 compile and get pipelines; no hand edits, so new fork replacements follow automatically | DXC fixes that make a rewrite unnecessary (drop it then) |
| D5 | **Bugs found upstream are noted, not filed**: NVIDIA `OpSRem`, DXC scalar-swizzle out arguments | Filing is the maintainer's call (they may report the driver bug); both are worked around | — |

**D1 performance risk (recorded 2026-12-10; narrowed from gameplay logs).**
Under Wine the GPU reads imported shared memory at 55 GB/s (PCIe-bound)
against 668 GB/s for VRAM, under 1 GB per frame at 60 fps. Textures
(copied into Vulkan images) and the GPU-only aliasing pool already live in
VRAM. Open-world diagnostics from the 12½-minute driving session (S5 §3.5a)
show that two more classes must also stay in VRAM under A-W and cost almost
nothing to upload: **streamed geometry chunks** (1.12 GiB live, 11.5k
binds/frame, median **1.72 MB/frame** newly streamed) and **GPU-written
write-combined buffers** (298 MB live, 9.5k binds/frame, 0 CPU read locks
ever, median **7.99 MB/frame** uploaded at write-lock close). That narrows
the PCIe read risk to the **32-bit graphics heap** (median 29.8 MB/frame
written, eliminating `heapfeed`'s 7.8–11.7 ms/frame lock) and **`bufobj`**
(median 21.4 MB/frame written). Expected end state is mixed: alias pool +
streamed chunks + GPU-written WC buffers in VRAM; write-combined
reservations in host-visible VRAM via ReBAR when placed mapping is
available (native, or a small Wine patch); remaining CPU-visible memory in
A-W, with actual GPU read amplification measured in a counting build before
adding any VRAM cache for them.

---

## Appendix A. Feature matrix (input to S7)

> **Superseded by [`specs/S7-feature-matrix.md`](../specs/S7-feature-matrix.md)**
> (2026-12-10). Kept below as the initial pre-W1 baseline from `main`.

Status key:
- **✔** maps directly;
- **⚠** maps with work or caveats;
- **✖** no equivalent;
- **?** must be confirmed against the current Vulkan registry and
  drivers.

Every row is to be re-verified in W1. Hit counts are grep matches on
`main`.

| D3D12 feature (hits) | Where in the fork | Vulkan equivalent | Status | Before lock-down? |
|---|---|---|---|---|
| Device, queues, fences | `host.rs`, `queue.rs`, `fence.rs` | `VkDevice`, queue families, timeline semaphores (1.2) | ✔ | test rig only; backend deferred |
| Swap chain (11), HDR, output mode | `host.rs`, `hdr.rs`, `output_mode.rs` | `VK_KHR_swapchain`, `VK_EXT_swapchain_colorspace`, `VK_EXT_hdr_metadata` | ⚠ | deferred |
| GPU virtual addresses (64) | everywhere | buffer device address (1.2) | ⚠ address → buffer lookup for bind/copy | S1; backend deferred |
| SM 6.6 direct heap indexing | `emit/mod.rs`, `descriptor/host.rs` | `VK_EXT_descriptor_buffer` / `VK_EXT_descriptor_heap` / bindless set (1.2) | ⚠ ? | S1, W3 |
| Root signatures, root constants | `root.rs`, `rootsize.rs` | push constants + BDA | ⚠ check `user_data_dwords` vs `maxPushConstantsSize` | S1 |
| Static samplers | `emit/sampler.rs` | immutable samplers | ✔ | S4 |
| Barriers (enhanced: 36) + states | `barriers.rs`, `host.rs` | synchronization2 (1.3); every title texture in `GENERAL` with `VK_KHR_unified_image_layouts` (the title uses some textures in layouts D3D12 forbids) | ⚠ translator done (`vktranslate` `barrier`), not GPU-tested; split barriers open | S2, W3 |
| Placed resources (8), heaps, D3D12MA | `heaps.rs`, `poolheap.rs`, `texheap.rs` | VMA with aliasing | ✔ | test rig only; backend deferred |
| Write-back heaps, GPU_UPLOAD | `host.rs`, `heaps.rs` | host-cached / ReBAR memory types | ✔ | S5 |
| How title memory reaches the GPU | `pager.rs`, `regions.rs`, `memory.rs` | memory types or `VK_EXT_external_memory_host` | ? | S5 |
| Reserved resources (`UpdateTileMappings`: 5) | `sparse.rs` | sparse binding/residency | ⚠ | S5 notes only |
| Mesh shaders (8) | `draw.rs` | `VK_EXT_mesh_shader` | ✔ | W4 later stage |
| Ray tracing (26 / 2), ray query | `rt.rs`, `bvh.rs`, `emit/rayquery.rs` | `VK_KHR_acceleration_structure`, `_ray_query`, `_ray_tracing_pipeline` | ⚠ | ray query in W4; rest deferred |
| ExecuteIndirect (10), command signatures (6) | `indirect.rs`, `signature.rs` | `*IndirectCount`, `VK_EXT_device_generated_commands` | ⚠ signature planner done (`vktranslate` `indirect`: action offset/size, native vs. needs expansion, Vulkan stride rule); single-action signatures run on the RTX 5070 in an experimental backend (2026-12-11); state-changing signatures (root constants, VBV/IBV, root views) still need DGC or an expansion pass | W3 |
| WaveSize / wave64 | `emit/own_bits.rs`, `emit/alike.rs`, `emit/wave.rs` | subgroup size 32 (fixed on the RTX 5070; `requiredSubgroupSize` elsewhere) | ✔ on NVIDIA: the fork already lowers wave64 for 32-lane hosts (`LARP_HOST_MAX_WAVE=32`), so the programs we get assume 32 | S6 §1 |
| Float semantics | `emit/lower.rs` (exact GFX10 rules in plain arithmetic) | `NoContraction` on every add/sub/mul/div; `SignedZeroInfNanPreserve 32`; `MaximallyReconvergesKHR` for wave operations | ⚠ contraction verified on the GPU; NaN mode declared, GPU check pending; reconvergence and fp32 denormals open | S6 §2, §6 |
| `WriteBufferImmediate` (6) | `list.rs` | `VK_AMD_buffer_marker` / `vkCmdUpdateBuffer` | ⚠ marker semantics | deferred |
| Computed barycentrics | `emit/` | `VK_KHR_fragment_shader_barycentric` | ✔ | W4 |
| Query heaps | `query.rs` | query pools | ✔ | deferred |
| Sampler feedback | not used (struct field only) | n/a | ✔ | — |
| DirectStorage | emulated in `larp-hle` with CPU decoding | n/a | ✔ no host dependency | — |
| PSO blob cache (PR #376) | `pipeline/*.rs`, `shader_cache.rs` | `VkPipelineCache`, GPL / shader objects | ⚠ | deferred |
| DLSS / NGX (18), Streamline FG | `dlss.rs`, `dlssfg.rs`, `slfg.rs` | NGX Vulkan, Streamline Vulkan | ? | deferred |
| FSR / FidelityFX (148) | `fsr.rs`, `ffx.rs`, `fsrfg.rs` | FidelityFX SDK Vulkan | ? per version | deferred |
| Reflex (84) | `reflex.rs` | `VK_NV_low_latency2` | ⚠ | deferred |
| NvAPI (44), `nv-profile` | `nvapi.rs` | mostly not needed on Vulkan | ✖ / n/a | deferred |
| DRED, Aftermath, PIX | `askwhy.rs`, `aftermath.rs`, `pix/` | `VK_EXT_device_fault`, Aftermath, RenderDoc | ⚠ | deferred |
| Layer's own HLSL passes | `overlay.rs`, `sharpen.rs`, `shaders/` | `dxc -spirv` | ✔ | deferred |
