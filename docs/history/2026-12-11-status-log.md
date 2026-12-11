# Status log, 2026-12-08 to 2026-12-11 (archived)

This is the full working status log up to 2026-12-11, 14:37 EST, kept
for its detail (measurements, dead ends, exact commands). It is written
in the first person by the people and AI assistants doing the work, and
some sections are addressed to the maintainer. The current summary is in
[`../status.md`](../status.md); the Milestone M6 summary is in
[`pre-lockdown-report.md`](../reports/pre-lockdown-report.md).

Scope at the time: one machine (RTX 5070, Linux, Wine/Proton). The work
follows the fork's approach: one game build, per-program rules keyed by
hash, and hand-written replacement shaders. AMD and native Windows stay
*assumed* and untested.

## Update 2026-12-11, 14:37 EST: Live Vulkan backend bring-up & empirical findings

An experimental full Vulkan 1.4 backend fork (not yet public,
linking `larp-vk`'s `emit`,
`vktranslate`, `texlayout`, `volk`, and `VMA`) is now running the title live
on the RTX 5070 under GE-Proton11-17 Wine:
- Renders crisp 4K (`3840x2160`) IIS, all setup/calibration/legal screens, and
  the 4K loading screen cleanly, and enters the 3D world pipeline (1,050+
  cached 3D world pipelines compile warm in ~0.7 s via disk SPIR-V +
  `VkPipelineCache`; reached submit 901 / Frame 444 with 29/32 lists passing
  in the 3D world submit).
- General-purpose pieces already back-ported to `larp-vk`:
  - `emit`: `Builder::set_root_view_base_bytes` (`54e9a51`) for disjoint
    VS/MS (`[144..192)`) vs PS (`[192..256)`) root-view push offsets.
  - `vktranslate`: `indirect.hpp` (`5434756`) and `copy.hpp` (`bd15f60`),
    bringing `vktranslate_tests` to 65/65 pass (gcc + clang `-Werror`).
- **Empirical RTX 5070 / Wine findings that apply to any future layer:**
  1. **True `nullDescriptor` is mandatory for null image slots (S1):** filling
     null resource heap slots with a non-null dummy storage-buffer descriptor
     causes `OpImageFetch` on a null slot to trigger NVIDIA `GPCCLIENT_GCC`
     texture-header faults (`Xid 31` + `Xid 109`). Emitting a true Vulkan
     `nullDescriptor` (`pAddressRange = nullptr`) eliminates this.
  2. **Incremental `MEM_COMMIT` growth (S5):** the title commits streaming
     arenas incrementally in 64 KiB steps; imported host-memory regions must
     detect grown adjacent `MEM_COMMIT` pages and re-coalesce (with deferred
     retirement of the old `VkBuffer`) or `PhysicalStorageBuffer` accesses
     will cross the old end boundary (`Xid 13 MMU Fault`).
  3. **Per-submit preemption timeout:** mega-compute command lists (6,400+
     dispatches including 346K-word shaders) exceed NVIDIA's ~4.3 s preemption
     watchdog (`Xid 109`) if submitted in one `VkCommandBuffer`; splitting
     into ~500-dispatch chunks resolves it.
  4. **Descriptor-heap staging races:** CPU-side staging descriptor writes
     must allocate immutable slots (or materialize directly on bind) rather
     than overwriting a fixed slot while earlier submits are in flight.

## Update 2026-12-11, 11:35 EST: `vktranslate` gains `indirect` and `copy`

Back-ported from an experimental Vulkan backend (the code path
where ExecuteIndirect drives the first in-world submits on the RTX 5070):
`larpvk/translate/indirect.hpp` plans a D3D12 command signature for
`vkCmd*Indirect(Count)`. It gives the action's offset and size in each
record, counts state-changing prefix arguments, and says whether the
records can go to Vulkan unchanged (`native`). D3D12's draw/dispatch/mesh
argument structs match Vulkan's byte for byte, so single-action
signatures (all the title uses so far) need no rewriting. 10 new GTests.

Also back-ported: `larpvk/translate/copy.hpp`, CopyTextureRegion between a
placed footprint and a texture subresource as one `VkBufferImageCopy`
(subresource split, mip clamping, block-compressed rows, volume slice
pitch, bytes touched for bounds checks). It also fixes two gaps that
backend still has: a source box (or destination X/Y/Z) inside the
*footprint* must move the buffer offset, and a byte row pitch that is not
whole elements (12-byte formats at a 256-byte pitch) cannot be one
region. 10 new GTests; `vktranslate_tests` 65/65 pass (gcc; clang
`-Wconversion -Wsign-conversion -Werror` clean).

## Where we are, in one page

- **The shader translator is essentially complete for this game.** All
  16,208 distinct programs (26,242 instances) lower to SPIR-V with no
  unhandled operation (18.5 million `dx.op` calls), all pass
  `spirv-val`, and all compile on the RTX 5070 with the validation layer
  clean. Since 2026-12-10 every module declares
  `SignedZeroInfNanPreserve`, so the driver may not assume NaN or
  infinity away (S6 §6.2); the corpus was re-checked with it:
  `spirv-val` 0 failures, and `rig gamecompile` (as pipelines, 12
  threads) compiled all 16,208 on the RTX 5070 on 2026-12-10, 0 failed.
  The same holds for the modules the DLL makes inside the fork
  (`emit_out4`, the ones the game would use): all 16,208 valid and
  compiled, 0 failed (03:28).
- **Real recorded game work replays bit for bit** on our path
  (2026-12-10 re-run after the reboot, with the current emitter):

  | Capture | What | Match | Checks nothing | Differ |
  |---|---|---|---|---|
  | D, E, F, G, K | 20 compute programs (colour LUT, post-processing, …) | 395 | 95 | 0 |
  | L | final frame pass + two pixel programs (3×44) | 132 | 0 | 0 |
  | R | shadow-map indirect mesh draws | 150 | 0 | 0 |
  | U | shadow-map draws, recorded later for the G-buffer work | 18 | 21 | 13 (recorder bug, superseded by X) |
  | X | shadow-map draws, 3 cascades, fixed recorder (2026-12-11) | 202 | 14 | 0 |
  | T | the G-buffer draw | 0 | 0 | 1 (2 of 5 pixels missing, known) |
  | V | G-buffer draws | 0 | 4 | 0 |
  | I, J | early development captures, inputs missing | 21 | 0 | 73 (not meaningful) |
  "Checks nothing" means the game's own execution changed no output, so
  it proves nothing either way; only matches count.
- **Draws proven:** the final full-screen pass (2560×1440, 0 pixels
  differ), the shadow map's indirect mesh draws (150 of 150), two pixel
  programs. **G-buffer:** every pixel we cover matches (with the sRGB
  view of target 0); 2 pixels are missing, see "Not done" item 1.
- **Translators** (`libs/vktranslate`): formats, samplers, views,
  vertex input, pipeline state (with the device features each needs),
  and barriers (S2) are written and table-tested. **Specs S0–S8** are
  all drafted (`specs/S7-feature-matrix.md` now supersedes `docs/plan.md`
  Appendix A).
- **Vulkan backend:** `larp-vk` itself remains strictly portable translation,
  specs, and verification (`emit`, `vktranslate`, `texlayout`, `rig`). Live
  command-list / queue / presentation bring-up is underway in the sibling
  experimental Vulkan backend (see the 14:37 update above), with
  layer-agnostic pieces back-ported here.
- **2026-12-10 evening progress:**
  - **S6:** RTX 5070 flushes fp32 denormals in arithmetic (`Fma` 21/21,
    cannot be preserved, S6 §6.3). `MaximallyReconvergesKHR` is emitted
    on every wave/quad module and GPU-verified (`rig dxreconverge`:
    compute divergent branch/loop + pixel helper lanes in non-quad wave
    ops, 0 wrong, validation clean). Both morning puzzles (W5's 584
    latch programs and capture U's 13 shadow draws) are resolved.
  - **S2:** `VK_KHR_unified_image_layouts` enabled in `rig/vk.cpp`;
    `rig dxsync` verifies the 4-pass CS → indirect CS → GFX → CS chain
    with Khronos Validation + Sync Validation (negative control fails
    64/64). Open-world `game4.txt` census shows **0 `SPLIT` barriers**
    and median 760 barrier calls/frame. `rig framebarrier` replayed all
    **23,086 barrier calls / 107,196 real entries across all 17 recorded
    frame dumps** under Sync Validation with 0 unknown and 0 validation
    errors after fixing a real VUID gap (`ALL_SHADING` paired with
    `DEPTH_STENCIL_READ | SHADER_RESOURCE`, 196 real hits) by widening
    stage masks minimally in `vktranslate::barrier`.
  - **S5 / D1:** Open-world `game4.txt` memory breakdown (`S5` §3.5a)
    shows streamed geometry chunks (1.12 GiB live, 1.72 MB/frame churn)
    and GPU-written WC buffers (298 MB live, 0 CPU read locks, 7.99 MB/
    frame upload) should remain in VRAM under A-W, narrowing PCIe read
    risk to the 32-bit graphics heap (29.8 MB/frame) and `bufobj`
    (21.4 MB/frame).
  - **Rig, translators & extractors:** split
    `gamecase`/`gamecompile`/`framebarrier`/`framepasses`/`gamesamplers`
    out of `rig/main.cpp` into `rig/gamecase.{hpp,cpp}`; added `rtv_view`
    and `dsv_view` to `vktranslate` (completing SRV/UAV/RTV/DSV); enabled
    `dualSrcBlend` and `depthBounds` in `rig/vk.cpp` after a 17-frame
    census (`150,857` draws) found 2,446 dual-source draws and 126
    depth-bounds calls/frame; validated all **29,313 immediate samplers
    across 26,242 programs** (`rig gamesamplers`: 27 unique, 0 inexact, 0
    errors) and all **202 unique fixed-function pipeline states** across
    the 17 frames (`rig framepasses`: 17 RT + 4 DS formats, 5 dual-source,
    27 independent blend, Sync Validation clean on RTX 5070 & lavapipe);
    added typed/raw buffer views, root views, arrays, and multi-table
    support to `extract.py` + `rig gamecase` and typed table buffers
    (`buf`) to `extract_draw.py` + `gamecase_draw`; fixed sampled
    depth/stencil SRV handling and a `tbuf_bufs` leak in `gamecase_draw`;
    added `Builder::patch_dual_source_blend` (and C API
    `larpvk_patch_dual_source_blend`, moving `SV_Target1` from
    `Location 1` to `Location 0, Index 1` when `needs_dual_source`),
    BC1–BC7 sampled texture support in `extract*.py` + `rig gamecase`,
    and `rig dxdualblend`, `rig dxdepthbounds`, and `rig dxstencil` GPU
    tests (all 0/64 wrong on RTX 5070 & lavapipe, negative controls fail;
    **116/116** `ctest` passing on lavapipe). Closed the `ee153b91…` constant-mutation
    question (all 31 recorded executions write `0.0` to every output
    buffer; mutating constants changes execution time 17× on lavapipe,
    confirming they are read, while every pixel still writes `0.0`).
  - **2026-12-11 overnight (`00:30–01:11 EST`):**
    - Re-lowered, `spirv-val`-validated, and compiled **all 16,208/16,208
      distinct modules** (18,547,290 `dx.op` calls) on the RTX 5070 with
      `MaximallyReconvergesKHR` + `SignedZeroInfNanPreserve` +
      `NoContraction` (`LARPVK_COMPILE_PIPELINE=1 LARPVK_THREADS=12 rig
      --validate gamecompile`: 0 failed, 0 messages).
    - Rebuilt `target-diag/.../larp.exe` with the `passrec.rs`
      `ROOT_SEEN >= 16 MiB` fix.
    - Attempted Capture X (`db875f50a166bd91`): reached the open world
      cleanly in 1m41s (`frame-4089-ops.txt` 104 MB, 511 watched draws),
      but `LARP_RECORD_POOL_MB=512` was too small for 16 shadow
      executions/frame (`copy refused the pool was empty`). On teardown
      after `wineserver -k`, NVIDIA 620.85.02 wedged in
      `nvidia_close -> serverFreeResourceTree` (`nvidia-modeset/kthread_q`
      stuck in `D` state, blocking `kwin_wayland` and `Xwayland`). The
      4 GiB pool retry stalled at `ntsync: up and running.` and was stopped
      immediately by the 20 s stall watchdog. All GPU/Wine work is paused
      pending a reboot (see **Needs you**).
    - **After the reboot (01:15):** Capture X again with capture R/U's
      recorder settings (pool 4096 MiB, chunks 256 MiB, first 6). The
      1 s record window caught no shadow draws (it fell in the world-load
      spike, 11,474 draws/frame), and teardown was clean. The kernel's `NVRM: intermapRegisterDmaMapping: Failed to insert
      new mapping node` lines at the toggle are **not** the wedge: per
      [`running-the-game.md`](../guides/running-the-game.md) §1 they appear in every
      run, healthy ones included (a0938f9 said otherwise; retracted). Two
      real mistakes in tonight's runs, against that doc and
      `LOCAL-NOTES.md`: (1) the copy cap's variable is
      `LARP_RECORD_COPIES`, not `LARP_RECORD_MAX_COPIES`, so the cap
      stayed at 64 and copies were refused; (2) recording was started on
      `draws/frame` rather than on "pass recorder, per frame: N watched"
      with N > 3, and the game was stopped 12–25 s after recording instead
      of the ~100 s the pack writer needs. The 01:08 wedge followed a stop
      with the writer's backlog still at 422 MiB; whether that is the
      cause is not shown.
    - **Capture X done (01:25–01:33), following that doc** (script
      `~/.cache/larp-vk/probe/capture.sh`): recording started at 24
      watched/frame, game stopped 100 s later, no leftovers, no `D`
      state. 17 GB, 216 cases of `db875f50…` across cascades 0/1/2
      (144/55/17 by viewport). Replay on the RTX 5070: **202 match bit
      for bit, 0 differ, 14 check nothing**; spot checks under
      `--validate` clean. Capture U's 13 differences were the recorder's
      `ROOT_SEEN` bug; closed.

## The game's own programs, run on our path (W2)

**At first 10, now 13, of the game's compute programs, captured from the
running game, produce the game's results bit for bit on our path**
(emitter, descriptor heap, the fork's layer tables as push data) on the
RTX 5070. The first 10 came to 265 executions with 0 differences (see
the log above for the rest). The largest of those 10 are 8,900, 8,288
and 7,553 words of SPIR-V, with real arithmetic (texture loads and
stores, min/max, fused multiply-add, rounding, R11G11B10 and other packed
formats).

- **How.** The probe build of the fork recorded 20 programs over 30
  frames in the open world, unattended (scripted A presses). The fork's
  pass recorder copied their textures before and after, and the
  constant blocks as the card read them. A frame dump added each
  dispatch's user data and table entries.
  - `tools/game-case/extract.py` turns that into case folders, which
    stay in `~/.cache` because they hold game data.
  - `rig gamecase` lowers the program's skeleton with our emitter,
    puts each view in the heap behind its table position through the
    `t252` list, and compares every byte with the game's output.
- **What counts.** A case counts only if the game changed some output
  texels. Where its output equals the texture's contents before, the
  case checks nothing: 35 executions, including all of `b6f96675…` and
  `bdf438d5…`.
- **Mutation check.** Changing the constant blocks (one bit per dword,
  all 2s, or zeros) makes the comparison fail in 5 of the 6 programs
  that have them. Closed (2026-12-10): `ee153b91…`'s output is all
  `0.0` across all 31 recorded executions (clearing non-zero `in-3.bin`
  to zero); mutating constants drops its lavapipe runtime 17× (proving
  the constants are read) while every pixel still takes the write-zero
  branch, making it a weak all-zero case like `3fcf2e87…`.
- **Table positions are not heap slots.** Positions (`ud / 32 + entry`)
  reach 1.23 million in play. My first replay used them as heap slots
  directly. NVIDIA's heap stops at 2^20 slots, so 4 programs read nulls
  and wrote nothing.
  - For a while I read their results as a frame-lag quirk in the fork's
    recorder. That was wrong: the next execution's "before" copy simply
    already held the game's output. It was pushed in 32fa395 and is
    corrected here.
  - The replay now maps positions to a few slots through the list, as
    the fork does. The rig also now judges a match only against the
    contents it actually loaded.
  - This bears on S1: the list is a real indirection, and the identity
    model holds only while positions fit in the heap.
- **Not yet covered (updated 20:30).** 3D textures are now held. 5 of
  the 20 programs are still out: `93fb87bd…` (its copy is missing from
  the packs) and four refused for a missing copy.
  Also not covered: buffer views (the recorder does not copy them),
  samplers, and graphics stages.
- **A correction from earlier tonight.** A first census said 440 of 447
  programs read buffers. That counted the fork's own plumbing (`t252`,
  `b0`). Counting the views in the frame dump's tables instead, of 384
  programs in one frame: 232 bind buffer views, 45 only textures and
  constants, 36 add samplers, and 71 name no views.

## Headline findings

1. **The console's unified memory can be reproduced on PC.** A single
   number works as both the CPU address and the GPU address:
   - natively, through `VK_EXT_map_memory_placed`;
   - **under Wine and Proton**, where that extension is hidden, by
     mapping one shared-memory object twice. The GPU imports the first
     view, and the second view is placed at the GPU address.

   Tested under Wine 11.23, GE-Proton11-17 and Proton Experimental, up
   to **8 GiB in 256 MiB blocks**. This could remove most of the fork's
   shadow-copy machinery (about 15k lines). It is still a test process,
   not the game's. See `specs/S5-memory-model.md`.
2. **Its cost under Wine.** The GPU reads imported system memory at
   55 GB/s, against 668 GB/s for VRAM. Ways out: a VRAM cache for hot
   data, or a small Wine patch exposing placed mapping.
3. **Every required Vulkan feature passes through Wine**, including
   `VK_EXT_descriptor_heap`.
4. **The console's descriptor model maps onto `VK_EXT_descriptor_heap`
   slot for slot.** Verified on the GPU for:
   - storage buffers over the full NVIDIA heap (1,045,552 slots);
   - sampled images, sampler-heap samplers and embedded (static)
     samplers, each sampler confirmed by its filtering;
   - typed loads and null views (null images read all zeros);
   - the fork's clamp of out-of-range slots to the null slot.

   **Heap size, from your play log:** the title's view heap has
   1,245,184 slots. Today the fork gives it 606,782 on NVIDIA, and the
   game runs. Vulkan gives 1,045,552, so this is no worse and likely
   better. See `specs/S1-binding-model.md`.
5. **The fork's replacement shaders carry over** (`docs/reports/replacement-shaders.md`):
   - **all 86 compile** to SPIR-V in heap mode after four mechanical
     rewrites (70 after the first). The third makes ray-tracing scenes
     64-bit addresses, converted at each trace. It was checked on the GPU
     with real acceleration structures (RTX 5070, lavapipe, Wine). The
     fourth works around a DXC bug found by reducing the last 6 crashes:
     a swizzled scalar (`ret.x` on a `uint`) as an out argument;
   - all 86 get pipelines: validation clean natively, and also made
     under Wine and Proton Experimental:
     the 84 compute shaders and the 2 pixel shaders, which use a
     generated vertex shader;
   - their binding contract (user data, root views, `t252`/`t253`)
     maps onto Vulkan without changing the shaders.

   The fork's host tables shrink to four per-slot arrays (about 25 MB,
   with the new structure-address table).
   A static identity list could replace the table lists, and its
   mechanism is verified. But slots hold the layer's own records, which
   titles copy into each draw's table with plain CPU copies, so tables
   can only be read when the draw is submitted. A record's host view
   can also change under earlier draws (S1). The identity list then needs per-draw copies into place, at
   about the cost of today's lists. Keep the lists until a run of the
   game says otherwise (S1, "Tables at draw time").

   Push data is laid out per program, user data first. That fixes a
   rig bug that had addresses overlapping user data in 56 of the 70; the
   most any program needs is 152 of 256 bytes.
6. **The control-flow blocker has a tested answer**
   (`docs/reports/structurizer-eval.md`). dxil-spirv's structurizer (MIT),
   built standalone, ran on 1,109 graphs (1,418 runs). Every result was
   valid and matched a CPU walk on the RTX 5070, including the loop
   shapes the fork rewrites because older builds hung on them. A 55-line
   patch lets its SPIR-V writer emit our descriptor-heap model, also
   verified on the GPU. The emitter's op table now writes straight into
   its blocks: 809 more graphs with real LLVM operations in every block,
   all matching LLVM semantics on the GPU.
7. **Sparse buffers on the RTX 5070 take only plain VRAM.** So the
   console's reserve-then-commit cannot be mirrored for memory the CPU
   also sees. GPU-only memory can still use it. For CPU-visible
   memory, the default is to commit each reservation whole; the title's
   real pattern decides whether that is enough (S5 §3.3).
8. **A driver bug on your machine.** NVIDIA 620.85.02 computes the
   SPIR-V signed remainder (`OpSRem`) as unsigned: `-7 % 3` gives 0.
   DXC's own output shows it too. Our emitter works around it. None of
   the fork's code or its 70 replacement shaders uses it, but new HLSL
   should avoid `%` on negative ints (docs/reports/m1-emitter-worklist.md §2.1).
   Tested on 32-bit values in compute shaders; lavapipe gets the same
   binaries right.
   It could be reported to NVIDIA.

9. **Textures, the one copy design A keeps, now have a verified path.**
   The fork's GFX10 texture layout code is ported to C++
   (`libs/texlayout`) and matches the fork's own code on 10,097 cases.
   A GPU compute shader detiles textures straight from memory by
   address: 30 million elements correct on the RTX 5070, lavapipe, Wine
   and Proton. **Now also into real Vulkan images, from imported title
   memory** (`rig teximage`): 92 DXGI formats, depth and stencil planes,
   every mip and slice, 131 million elements, all correct natively,
   under Wine and under GE-Proton11-17. Not done: the 3 formats Vulkan
   holds in a different size (16-bit depth with stencil), and the XOR
   modes (they need the console's pipe configuration, as in the fork).
10. **The 32-bit graphics heap can sit below 4 GiB** if it is the first
    large Vulkan allocation (S5 A1, `rig low4g`).
11. **Measured from the real game** (2026-12-09, `tools/game-probe`: a
    logging-only patch to the fork, run on copies of your prefix and
    save folder; your own install and saves untouched). Offline over all
    26,148 programs, and in a 5-minute run (startup and menu, about
    60 fps, all drawn on the host):
    - **Real shader control flow: all 5,657 distinct graphs** structurize,
      validate and match on the GPU (`docs/reports/structurizer-eval.md`). The
      emitter must drop unreachable blocks first.
    - **User data:** at most 36 dwords are read, 23 or fewer by 99.9 %
      of shaders (S1 B3).
    - **Descriptor slots:** the highest written is 331,559 so far (S1 B1;
      gameplay not yet measured).
    - **Memory aliasing is live** but confined to one GPU-only pool of
      2.2 GiB of addresses over 397 MiB, which sparse VRAM buffers
      handle (S5 A8). The only other physically mapped range, the
      185 MiB 32-bit heap, is mapped once whole and never aliased: one
      ordinary block, allocated first (S5 A1). Reservations are
      committed whole or not through `XMemVirtualAlloc` at all
      (S5 §3.3).
12. **The emitter has started: a builder that takes the fork's program
    shape and writes SPIR-V** (`libs/emit`). It mirrors the fork's
    `bitcode.rs`, so the fork's lowering could drive its builder-level
    operations unchanged. For resources it cannot be unchanged: the C
    interface belongs at the fork's helper level (`memory`, `host_word`,
    `root_*_handle`, `heap_handle`), not per `dx.op` call,
    and runs the verified op table, `single_latches` and the structurizer.
    **All 16,208 distinct programs the fork emits for the game** were
    rebuilt through it from the probe's structure dump
    (`tools/skeleton-replay`) and all are valid SPIR-V: real control
    flow, phis, arithmetic, workgroup memory and atomics. Every program
    was lowered as a compute entry point, pixel, vertex and mesh ones
    included (their interfaces are S7's). Not shown yet:
    what the shader-model calls do. They are stand-ins for now, and the
    census lists exactly which ones the game needs
    (`docs/reports/m1-emitter-worklist.md` §3.1).
    **Since (morning of 2026-12-09):**
    - *Run on the GPU, not only validated:* the builder gained title
      memory by address (S5 design A: a load from a 64-bit address, no
      resource handle), push data and the invocation id. All 5,657
      distinct real control-flow graphs, built through it with phis
      (`CFG_BUILDER=1 cfg_eval … file`), match the CPU walk on the RTX
      5070. Its own `single_latches` adds blocks to exactly the 201
      graphs the fork reshapes.
    - *Before the fork's latch pass:* the probe can dump programs as they
      are before `single_latches` (`LARPVK_SKELETON_PRE=1`). All 16,208
      replay through the builder valid; it adds latch blocks to 584.
    - *The math operations have real forms:* 26 `dx.op` math operations
      (abs, saturate, sin/cos, exp/log, sqrt/rsqrt, rounding, bit
      reverse/count/scan, min/max, fused mad, half→float, double
      pack/unpack), each mapped as dxil-spirv maps it today. `rig
      dxmath` checks 29,696 cases against the D3D rules (signed zeros,
      infinities, NaN, denormals, extremes) on the RTX 5070 and lavapipe:
      0 wrong; with Round_ne deliberately mapped to Floor it fails 135.
      In the replay, 13.6 million math calls in the game's programs now
      use these forms (every call of these opcodes has a type they cover),
      and every module is still valid.
    - *Compute inputs and constant buffers:* thread, group and local ids
      (`dx.op` 93-96), and constant buffer rows (59). In the fork, 59 is
      mostly how user data is read (it binds user data as a constant
      buffer, in all 16,094 programs that read it), so 59 on that handle
      reads push data, as S1 §3.3 has it (the first 36 dwords, S1 B3);
      59 on a 64-bit address reads a buffer by address. `rig dxinputs`:
      512 threads, 0 wrong on the RTX 5070 and lavapipe; wrong mappings
      fail it.
    - *Atomics* (78/79, 32-bit) on heap raw views, storage textures and
      root views. `rig dxatomic`: adds, compare-exchange, exchange,
      unsigned max, or, signed min, and atomics past the view: 0 wrong
      on the RTX 5070 and lavapipe. NVIDIA lets out-of-range atomics
      land inside the buffer too (bug (c) again), so each heap atomic
      runs in a guarded block; without it 262 results are wrong.
      64-bit atomics on R64 storage textures (837 calls in the game) need
      `VK_EXT_shader_image_atomic_int64`; `rig dxatomic64` checks
      64-bit unsigned max and add (with carries) and signed 32-bit min:
      0 wrong on both drivers.
    - *Constant buffers from the heap* (59 on a heap CBV) as uniform
      buffers. `rig dxcbv`: rows in range right, rows past the view and
      past 64 KiB read 0 on the RTX 5070 and lavapipe: NVIDIA bounds
      heap uniform buffers, so they need no guard.
    - *Barriers* (80). `rig dxbarrier`: 64 groups of 256 threads passing
      values through group-shared memory for 8 rounds: 0 wrong on the
      RTX 5070 and lavapipe, 16,378 of 16,384 wrong with the barriers
      left out.
    - *Vertex and pixel inputs and outputs* (4/5, S8). Varyings at
      Location = row, Component = column; system values as built-ins
      (`SV_VertexID` and `SV_InstanceID` less their base, `SV_Position.w`
      inverted in pixel programs, front face as ~0 / 0, `SV_Target`n,
      `SV_Depth`). All 782 pixel input layouts in the game have a
      producer with the same rows and columns, so Location = row links
      them; `Builder::relocate` moves a pixel program's inputs to its
      producer's places by semantic, the fallback for a pair that
      disagrees. `rig dxio`: a vertex and a pixel program that put the
      same semantics on different rows and columns draw 256 pixels, 0
      wrong on the RTX 5070 and lavapipe once relocated; all 256 wrong
      without.
    - *Mesh programs* (168, 169, 171, S8): per-vertex output arrays,
      triangle indices, output counts, and clip distances (also in
      vertex and pixel programs). `rig dxmesh`: a 128-thread mesh
      program, the game's shape, draws a clipped triangle: 0 of 256
      pixels wrong on the RTX 5070 and lavapipe, 64 wrong without the
      clip distance.
    - *Ray queries* (178-215 but the 3x4 matrix getters, which the game
      does not use): a Private `RayQueryKHR` per `allocateRayQuery`, as
      dxil-spirv; the game passes its top-level structures as root SRVs,
      so `traceRayInline` converts the push-data address with
      `OpConvertUToAccelerationStructureKHR` (an SRV in the heap works
      too). `rig dxrayquery`: 64 rays at a non-opaque triangle instanced
      twice, committed in a `proceed` loop: 62 hits, status, instance ID
      and index, primitive, T and barycentrics 0 wrong on the RTX 5070
      and lavapipe; 62 wrong without the commit. Committed values are
      undefined without a committed hit (D3D12 and Vulkan alike);
      lavapipe crashes reading them on a miss, so the test reads them
      behind the status.
    - *GPU-tested since the afternoon of 2026-12-09* (all on the RTX 5070
      and lavapipe, each with a mutation check that fails):
      implicit `sample`, `sampleBias`, `calculateLOD` and `MinLod`
      (`rig dxlod`); quad operations in a pixel program (`rig dxquad`);
      cull distances (`rig dxcull`); early depth and conservative depth
      (`rig dxdepth`); vertex input from D3D12 input layouts
      (`rig dxvertex`, below). The fork's pixel flags now reach the
      builder: forced early depth becomes `EarlyFragmentTests` (2,424
      of the game's modules), and rasterizer-ordered views get one
      ordered pixel interlock around the program (8 modules; unit tests
      and validation, no GPU ordering test).
    - *Barycentrics*: `SV_Barycentrics` and `attributeAtVertex` (137)
      as per-vertex inputs (`VK_KHR_fragment_shader_barycentric`).
      `rig dxio`'s third draw: 0 of 256 pixels wrong on the RTX 5070.
      Also conservative depth (`SV_DepthLessEqual`/`GreaterEqual`, 15
      programs) and cull distances (2 programs), now GPU-tested too.
    - *Pixel-only operations*: `discard` (82, as demote), `IsHelperLane`
      (221), implicit `sample` (60), `sampleBias` (61), `calculateLOD`
      (81), and a variable LOD clamp as `MinLod` (which also lowers the
      19 `sampleGrad` calls that were refused before). `rig dxio` draws with a
      discard of half the pixels: 0 wrong, and 128 wrong without it.
    - *Buffer views (S1 B2 decided: through the heap):* a pass over every
      program traced each resource access to where its handle was made
      (S1 §3.2 has the table). Nearly all raw loads (2.5 million calls in
      15,715 programs) go through raw views in the heap; title memory by
      address (the memory directory) is in 81 programs; no handle passes
      through a phi or select. `rawBufferLoad`/`Store` on a heap raw
      view now lower to storage buffer access through the resource heap.
      The rig's heap test, built through the builder in the fork's DXIL
      shape: 65,536 values, 0 wrong on the RTX 5070 and lavapipe (a wrong
      word index fails half).
    - *Bounds on those views (found today):* the fork relies on D3D12's
      rules (a read past a view gives 0, a store past it is dropped). On
      the RTX 5070 the driver does not apply them to storage buffers
      reached through the descriptor heap, even with `robustBufferAccess2`
      on (`rig heaprobust`: reads past the end returned real data, a store
      past the end landed inside). Lavapipe does. The builder now checks
      bounds itself; 0 wrong on both. Also fixed: the builder had
      `createHandleFromHeap`'s sampler and non-uniform flags swapped, so
      non-uniform heap indices were not marked `NonUniform`.
    - *Typed buffer views:* `bufferLoad`/`bufferStore` (68/69) through
      texel buffer descriptors in the heap, as S1 has typed views. `rig
      dxtyped`: a 16-bit UNORM view read as floats, a 32-bit uint view,
      and a 4×32-bit storage view written, with reads and stores past
      the end: 0 wrong on the RTX 5070 and lavapipe (texel buffers are
      bounded by the driver; plain storage buffers are not). Reversing
      the stored components fails 254.
    - *Textures:* `textureLoad`/`textureStore` (66/67) from the heap.
      `rig dxtexture`: an 8×8 UNORM texture read at two mips and a
      storage texture written, half the threads outside it: 0 wrong on
      the RTX 5070 and lavapipe; reversed coordinates fail.
    - *Wave and quad operations* (110–123) as subgroup operations. `rig
      dxwave`: 20 results per thread against a host model of each
      subgroup, all right at subgroup size 32 (RTX 5070) and 8
      (lavapipe); swapping signed/unsigned min/max or the quad
      direction fails.
    - *Sampling:* `sampleLevel`, `sampleGrad`, `sampleCmpLevelZero`,
      `textureGather` (62/63/65/73) and `getDimensions` (72). Samplers
      come from the sampler heap or are immediate samplers (`s<n>`,
      which the replay showed every remaining sample uses), declared at
      set 0 binding n for the pipeline to map to embedded samplers, as
      `replacement-shaders.md` decided. `rig dxsample`: 19 results per
      texel (point, linear, LOD 1, gradients, gather, offset,
      comparison, sizes, both sampler kinds), all right on the RTX 5070
      and lavapipe (lavapipe's linear filtering is within 1/255).
      Mutations (gather channel, offset sign, swapped sampler bindings)
      fail it.
    - *Root views:* `rawBufferLoad`/`Store` on views bound by register
      in space 1 (the title's root views and the layer's own tables)
      read and write at a 64-bit address in push data, after the user
      data, as the replacement shaders' contract lays it out; the builder
      reports the layout for the host. `rig dxviews`: two root SRVs, a
      root UAV at an unaligned address and user data, 4,096 threads, 0
      wrong on the RTX 5070 and lavapipe; every view reading the first
      view's address fails all 4,096.
    - With all this, the replay (given each program's signatures from
      the probe's `LARPVK_SIG_DUMP`) sends all **18.55 million** `dx.op`
      operations through real forms (plus 1.74 million handle creations,
      which lower to nothing), refuses none, and all 16,208 programs
      still validate. The
      most push data any program needs is 208 of 256 bytes (8 root views, counting atomics on them).
      Real forms here mean exact SPIR-V for that operation; the replay
      cannot show the values are right for the game (its handles' slots
      and push data are stand-ins), only the GPU tests do, operation by
      operation. Also decided: no shortcut through
    dxil-spirv's own DXIL reader, since that would keep the fork's
    shadow copies (plan W4).

## Done

| Item | Where | Verified |
|---|---|---|
| Plan (canonical copy, updated with findings) | `docs/plan.md` | — |
| C++20 skeleton: CMake, CI (gcc/clang, lavapipe), warnings, licence | root | CI green |
| `spirv-emit` SPIR-V builder | `libs/spirv-emit` | every test module passes `spirv-val` |
| `vkprobe` device report | `tools/vkprobe` | RTX 5070, lavapipe, native and under Wine |
| Test rig: `smoke`, `addresses`, `placed`, `bandwidth`, `cpu`, `alias`, `alias-scale`, `heap [file]`, `contract [file]`, `views`, `graphics <ps>`, `cfg <file>`, `formats`, `samplers`, `imageviews`, `bufferviews`, `llvmops`, `structures`, `sparse`, `low4g`, `detile`, `teximage`, `dxmath`, `dxinputs`, `dxviews`, `heaprobust`, `dxtyped`, `dxtexture`, `dxwave`, `dxsample`, `dxatomic`, `dxcbv`, `dxbarrier`, `dxatomic64`, `dxio`, `dxmesh`, `dxrayquery`, `dxlod`, `dxcull`, `dxquad`, `dxvertex`, `dxdepth`, `dxblend`, `gamecompile <dir>` | `rig/` | RTX 5070 native with validation; most also under Wine/Proton; `views` and `graphics` also on lavapipe |
| Windows cross-build (mingw, static) | `cmake/mingw-w64-x86_64.cmake` | runs under Wine/Proton |
| Specs S0 (baseline), S1 (binding), S5 (memory) | `specs/` | NVIDIA only |
| Replacement shaders under Vulkan, with the four rewrite scripts | `docs/reports/replacement-shaders.md`, `tools/replace/` | 86/86 compile; all 86 get pipelines (validation clean natively; also made under Wine and Proton Experimental) |
| Acceleration structures by address: per-slot table (`t247`) and root scenes from push data (`b248`–`b250`) | `rig/hlsl/structure_address.hlsl`, `rig structures` | real structures traced correctly on the RTX 5070, lavapipe and Wine |
| Structurizer evaluation harness (pinned dxil-spirv, heap patch) | `tools/cfg-eval/`, `docs/reports/structurizer-eval.md` | 1,418 runs, no failure |
| Format table, DXGI → `VkFormat` (incl. console-only values, `t255` integer flags, target stand-ins) | `libs/vktranslate`, `specs/S3-formats.md` | unit tests; support measured on the RTX 5070 (`rig formats`) |
| Images and image views from D3D12 resource and view descriptions (depth families as depth/stencil aspects, stencil in G, per-view usage) | `libs/vktranslate/src/view.cpp`, S3 §3 | unit tests; 84 images and 511 views through the heap, validation clean, and depth/stencil read correctly on the GPU (RTX 5070, lavapipe, Wine) |
| Buffer views (raw, structured, typed, constant) with the `t253` shift and `t255` stride dwords | `libs/vktranslate/src/buffer.cpp`, S1 "Buffer views" | unit tests; typed view at an unaligned element and shifted structured view read correctly on the GPU (RTX 5070, lavapipe); found texel descriptors are 24 B on NVIDIA and title buffers need texel usages |
| Sampler translation: GPU sampler words, `D3D12_SAMPLER_DESC` and the console description → `VkSamplerCreateInfo` | `libs/vktranslate`, `specs/S4-samplers.md` | unit tests; 58,830 translated samplers (hardware words, D3D12 and console descriptions) written through the descriptor heap with validation on, RTX 5070 and lavapipe |
| `single_latches` ported in front of the structurizer | `libs/cfg` | unit tests; 509 distinct graphs (818 runs) reshaped, none left with either shape, all valid and matching on the GPU |
| Op table for the emitter: LLVM binary operators, casts, compares, atomics and cmpxchg → SPIR-V | `libs/spirv-emit` `llvm_ops`, worklist §2.1 | 82 operations × 4,096 threads checked against LLVM semantics on the RTX 5070 (native and Wine) and lavapipe; **found an NVIDIA 620.85 `OpSRem` bug** (worked around; the fork is unaffected) |
| The op table through the structurizer: helpers write into dxil-spirv blocks (`DxilWriter`), then `single_latches`, the structurizer and the GPU | `tools/cfg-eval` `CFG_OPS`, structurizer-eval "Real values" | 809 graphs valid and matching LLVM semantics on the RTX 5070; a bare `OpSRem` control fails 18 of 100 there |
| GFX10 texture layouts and addressing (every swizzle mode's layout; offsets for linear and non-XOR modes; tile/detile), ported from the fork's `texture.rs` (addrlib, MIT) | `libs/texlayout`, `tools/texture-golden`, S5 §3.5 | matches the fork's own code on 10,097 digested cases; offsets distinct, aligned and in bounds; negative control fails |
| GPU detile: a compute shader reads GFX10-tiled textures by device address with `texlayout`'s addressing | `rig/hlsl/detile.hlsl`, `rig detile`, S5 §3.5 | 169 layouts, 30.2 M elements, 0 wrong on the RTX 5070 (validation clean), lavapipe, Wine and Proton |
| M1 emitter worklist (every `dx.op` → SPIR-V) | `docs/reports/m1-emitter-worklist.md` | from source |
| Vertex input from D3D12 input layouts | `libs/vktranslate` `vertex_input` | unit tests; `rig dxvertex` on the RTX 5070 and lavapipe |
| Fixed-function state from D3D12 descriptions: blend (with the fork's rule of no blending on integer targets), rasterizer, depth-stencil, topology; structures with the D3D12 byte layouts | `libs/vktranslate` `pipeline_state` | unit tests; layouts checked against MinGW's `d3d12.h`; `rig dxblend` on the RTX 5070 and lavapipe |
| W2 game cases: `tools/game-case/extract.py` (probe capture → case folders outside the repo), `rig gamecase` (our emitter + heap + list, bit-for-bit comparison), `replay-all.sh` | `tools/game-case`, `rig gamecase` | **10 game compute programs, 265 executions, bit for bit with the game** on the RTX 5070, 0 differences; mutation check fails as it should in 5 of 6 (one open) |
| W5 adapter: the skeleton reader moved into `libs/emit` (`skeleton.hpp`), a C interface (`emit.h`) and `larpvk_emit.dll`; the probe build of the fork loads the DLL and hands it every program while translating | `libs/emit`, `tools/game-probe` | **inside the fork under Proton: all 16,208 programs lowered, all valid, byte-identical to the replay**; C interface unit tests |

Tests: `ctest --test-dir build`, 97 tests, all pass (including
`cfg.structurizer`). Under Proton
Experimental (Windows build): `contract`, `views`, `heap`, `structures`, `detile`, and pipelines for all 86 replacements (rerun
2026-12-09 after the register shifts). CI builds with gcc and
clang, runs the tests on lavapipe (with DXC, so `contract` and `views`
too), and cross-builds for Windows.

Bugs of mine caught along the way, all fixed:
- the rig's contract mapping keyed on binding alone, and DXC gives `t252`
  and `u252` one binding: in 6 replacements, read-write root views were
  mapped to other registers' addresses (pipelines still made, validation
  clean). Fixed with register shifts in space1 (found in review);
- push addresses placed over user data in 56 of the 70 replacements
  (the pipelines were still made; found in review);
- the bandwidth shader had a structural error; validation caught it,
  and the numbers were unchanged on rerun;
- a CI build break when DXC is missing;
- `dynamicRendering` not enabled for graphics pipelines.

Also answered on 2026-12-09: the title's 174 MiB 32-bit graphics heap
gets a GPU address below 4 GiB if it is allocated before any large
Vulkan allocation (VRAM-only memory shares the address space). NVIDIA hands out addresses upward from `0x6f40000`, and
after 4 GiB of other memory the block lands above 4 GiB. Same natively,
under Wine and under Proton, and for imported memory (S5 A1).

## Not done (next, in order)

1. **The host side.** Every `dx.op` call in the game's 16,208
   programs lowers to valid SPIR-V (18.55 million operations; none
   opaque), and since 2026-12-09 the fork itself hands each program to
   the builder in-process (W5, below).

   **Every game module compiles on the driver** (2026-12-09 afternoon):
   `rig gamecompile` compiled all 16,208 modules the emitter made inside
   the fork (7,342 pixel, 4,813 mesh, 2,834 compute, 1,219 vertex) on the
   RTX 5070, each stage alone as a shader object with the descriptor
   heap: 0 failures, and again with the validation layer on: 0
   messages. It found one gap in the rig (`shaderResourceMinLod`
   not enabled) and one driver bug (d, below). The paths only the
   replay had checked now have GPU tests, and the fork's pixel flags
   reach the builder (see the emitter section).

   Real game programs on the GPU with real inputs (as of 2026-12-10;
   `tools/game-case/README.md` has the table):
   - **Compute:** 17 programs replayed, every execution that writes
     something matches bit for bit.
   - **Draws:** the final frame pass, two pixel programs, and the
     shadow map's indirect mesh draw (150 of 150) match bit for bit.
   - **G-buffer:** every pixel we cover matches, once target 0 is
     treated as the sRGB view (shown by a hand-edited case). 2 pixels
     the game covers are missing, probably a meshlet list at heap slot
     7423 that the recorder must be told about.

   Next:
   - **the G-buffer's 2 missing pixels:** a capture with
     `LARP_RECORD_HEAP=auto,7423`. That setting is the suspect for the
     driver wedge (AGENTS.md §4). Run a known-good capture first (capture
     T's settings without 7423); then the 7423 run, watching the log
     and stopping at once with `wineserver -k` on "no frame begun for
     20 s". Re-extract with the probe's `rtv` formats and check that
     target 0 comes out as format 29 without hand edits;
   - **W5 byte-for-byte (resolved 2026-12-10, 21:15): 16,208 of 16,208
     identical, 0 differ.** Cause of the earlier 584 mismatch: `skel5.txt`
     / `sig5.txt` were dumped *without* `LARPVK_SKELETON_PRE=1`
     (`replay_f5.log`: `0 given latch blocks`, post-`single_latches`),
     whereas `LARPVK_EMIT_DLL` in `shader.rs` always sends the
     *pre*-`single_latches` skeleton to the DLL. Checking `emit_out4`'s
     hashes against pre-latch `sig3.txt` gives 0 differences (16,208 /
     16,208). Of the 584 latch programs in `emit_out4`, 384 match
     `replay_fz` (pre-latch `skel2.txt` without `f8`) byte for byte, and
     the remaining 200 are early-depth pixel shaders (`f8`) that match
     200/200 byte for byte when replayed from `skel2.txt` with `f8`.
     Documented the `LARPVK_SKELETON_PRE=1` requirement in
     `tools/game-probe/README.md`. (Note: with `MaximallyReconvergesKHR`
     added at 21:20, re-running the full 16,208 `gamecompile` and DLL
     comparison waits for the next batch run.)
   - **capture U's 13 shadow draws that differ (resolved 2026-12-10,
     21:16): recorder bug, fixed in probe patch.** In `passrec.rs`,
     `ROOT_SEEN` deduplicated any buffer with `len > CONST_MAX` (1 MiB)
     once per frame and address. In capture R, `buf` views were capped at
     1 MiB (`t250+153` was `1,048,576` bytes, not `> CONST_MAX`), so every
     execution got a fresh copy and all 150/150 matched; inspecting
     capture R frame 4021 proves `t250+153` (the 2 MiB meshlet list)
     changes 1,318 dwords between shadow cascades within one frame
     (including dword 82, `e283730`'s offset). Commit `6741273` raised
     `buf` copies to `ROOT_MAX` before capture U, making `t250+153` 2 MiB
     (`> CONST_MAX`), so later cascades in capture U got cascade 0's stale
     meshlet list — leaving `before-depth.bin` untouched on all 342
     changed texels of `e283730` (`0xbddc -> 0xbddb` etc.). All 13
     differing draws in capture U are later-cascade executions with
     reused `t250+153`. Fixed `passrec.rs` to deduplicate only huge pools
     (`len >= 16 << 20`, keeping 174–256 MiB geometry pools deduped while
     copying 2 MiB meshlet lists fresh per execution), regenerated
     `tools/game-probe/larp-9135afc-probe.patch`, and fixed
     `extract_draw.py` to use per-execution `ds['dtest']` instead of
     `d['dtest']`. (Needs a probe rebuild before the next capture.)
   - **reconvergence (done 2026-12-10, 21:22; S6 §2):** `Builder` now
     declares `SPV_KHR_maximal_reconvergence` + `MaximallyReconvergesKHR`
     on every module using wave/quad operations (`dx.op` 110–123);
     `rig/vk.cpp` enables `VK_KHR_shader_maximal_reconvergence`. Unit
     test `Builder.WaveOpsDeclareMaximalReconvergence` + `rig
     dxreconverge` pass with validation clean on the RTX 5070 (compute
     divergent branch/loop 0/1,536 wrong; pixel `discard` helper lanes in
     non-quad `waveActiveOp` 0/64 wrong; mutation checks fail on both)
     and compute passes on lavapipe (107/107 tests pass on lavapipe;
     Windows MinGW build green). 500 real game modules replayed and
     validated: 366 declare `MaximallyReconvergesKHR`, 0 invalid. Full
     16,208-module `gamecompile` pending.
   - **memory performance (D1 risk, plan §10):** measure how much the
     GPU reads per frame from CPU-visible memory; shared memory under
     Wine gives 55 GB/s against 668 GB/s for VRAM;
   - more draw programs;
   - then a frame-dump replay of whole host lists with their barriers,
     the first test of `vktranslate`'s `barrier` (S2).

   Pipeline state translators (`vertex_input`, `pipeline_state`, now
   with the device features each state needs, and `barrier`) are done
   as libraries. They assume viewports with a negative height, so
   winding is D3D's; that is for the backend to keep.

   **W5, how the fork reaches the builder.** The probe build of the
   fork writes each program as the skeleton text it already dumps, plus
   its signature line, and passes both to `larpvk_emit.dll` through a
   C interface (`libs/emit/include/larpvk/emit/emit.h`), loaded at run
   time with `LoadLibraryW`. I chose this over compiling our C++ into
   the fork with the `cc` crate: the fork's build is untouched, the
   boundary is plain C, and the text form is the adapter the plan calls
   disposable. It costs a text round trip per program, which only the
   probe pays. Result under GE-Proton: 26,242 programs translated,
   16,208 distinct, all lowered, all pass `spirv-val`, and every module
   matches the replay's byte for byte.
2. Copy-into-place vs lists (S1, "Tables at draw time"): **measured at
   the menu (2026-12-09 evening)**: the per-draw table ring is 3,154
   tables deep and no table address is refilled within 60 frames; the
   2 slots device calls keep changing alternate every 2 frames. Copy
   into place holds there. **In the open world (measured tonight) it
   does not, as is:** tables and device-call slots are refilled within
   1–2 frames (S1, "Gameplay"). Whether fences make that safe is not
   measured; keep the fork's lists until it is.
3. `vktranslate` for buffers needs nothing under design A (title
   addresses are used as they are); textures go through `rig teximage`'s path (headline 9).

Done since the first status: the 6 replacements that crashed DXC (a
fourth rewrite), the `sparse` experiment (S5 §3.3), the low-4 GiB heap
(S5 A1), the real shader graphs, the game measurements (item 11), textures
into Vulkan images (item 9), and the builder (item 12).

## Needs you

**Reboot needed before any more GPU / Wine work (2026-12-11, 01:08 EST):**
The NVIDIA 620.85.02 driver wedged during `larp.exe` teardown after
`wineserver -k` on Capture X (`journalctl -k`: `nvidia-modeset/kthread_q`
pid 690 blocked >122 s on `rmapiLockAcquire` / `rwsem_down_read_slowpath`
behind `nvidia_close -> serverFreeResourceTree`; `kwin_wayland` and
`Xwayland` are also in `D` state). All GPU and Wine runs were stopped
immediately.

After rebooting, the rebuilt probe binary (`target-diag/.../larp.exe`
with the `ROOT_SEEN >= 16 MiB` fix) and warmed NVIDIA shader cache are
already in place — only two short runs (~2 min each) remain to close the
last pre-lock-down capture items:
1. **Capture X (`db875f50a166bd91`):** run with `LARP_RECORD_FIRST=8`,
   `LARP_RECORD_HEAP=auto`, `LARP_RECORD_POOL_MB=4096`,
   `LARP_RECORD_CHUNK_MB=256`, `LARP_RECORD_TOGGLE_GB=8`,
   `LARP_RECORD_MAX_COPIES=1024`, then extract + replay to confirm 0
   cascade diffs.
2. **Capture Y (`89069e131eabee03`):** run with `LARP_RECORD_FIRST=4`,
   `LARP_RECORD_HEAP=auto,7423`, `LARP_RECORD_POOL_MB=4096`,
   `LARP_RECORD_CHUNK_MB=256`, `LARP_RECORD_TOGGLE_GB=8`,
   `LARP_RECORD_MAX_COPIES=1024` (keeping the 20 s stall watchdog), then
   extract + replay to confirm 0 missing G-buffer pixels.

(Previous driver wedge of 2026-12-09 23:42 was cleared by the reboot at
02:08 on 2026-12-10; details: `history/2026-12-10-overnight.md`.)

Earlier: the gameplay session (2026-12-09, you at the controller, 12½
minutes in the open world on a copy of your save) answered three of
the four gameplay items:
- the highest view slot: **341,782** (loading the world; play added
  none), under the fork's 606,782 (S1 B1);
- play adds **no** reservations or commits: every XMem call is in the
  first 10 seconds of startup (S5 §3.3);
- the real process's address map: the low 4 GiB is 99 % taken, and
  NVIDIA's first device address is inside a host mapping, so collision
  handling is required there; above 4 GiB little is not the title's
  (S5 A5).

Still open, and not answerable from play logs: whether the title's CPU
reads write-combined memory (S5 §3.2). The fork drops the flag; it
needs a counting build of our own backend. 3 of 15 reservations
(about 6 GiB) ask for write-combining.

Noted from that run, not filed: the fork logged about 600 "descriptors
of destroyed objects" errors (staged-view slots still pointing at freed
32×32 textures) and 37 reads of GPU-owned buffers by its own code
(`draw.rs`, `texture.rs`). Neither stopped the game.

Decided on your behalf (plan §10): the shared-address memory model is
the target (A-W under Proton), along with the emitter route, the
descriptor model and the replacement-shader route.

Noted for you, not filed:
- five bugs upstream? None is filed; the test cases carry no
  fork code. (a) DXC: a swizzled scalar (`ret.x` on a `uint`) passed as
  an out argument gives invalid SPIR-V, and a segfault with a heap
  texture (`docs/reports/replacement-shaders.md`, fourth rewrite). (b) NVIDIA
  620.85.02: `OpSRem` computes an unsigned remainder (worklist §2.1).
  (c) NVIDIA 620.85.02: storage buffers reached through
  `VK_EXT_descriptor_heap` do not get `robustBufferAccess2` (out-of-range
  reads return in-range data, stores and atomics land in range), with the
  feature on and asked per pipeline; `rig heaprobust` shows it (S1 §3.2),
  `rig dxatomic` for atomics. Texel buffers and images are bounded.
  Worked around in the builder. (d) NVIDIA 620.85.02: compiling shader
  objects (`vkCreateShadersEXT`, descriptor heap) on several threads at
  once corrupts the process heap (glibc aborts with "corrupted size vs.
  prev_size" or "double free", the other threads inside
  `libnvidia-gpucomp`). Each module compiles alone; the same 2,834
  compute modules as pipelines on twelve threads are fine. `rig
  gamecompile` with `LARPVK_ONLY=compute`, without
  `LARPVK_COMPILE_PIPELINE`, shows it within seconds. One of twelve
  single-threaded processes with the validation layer also died (a
  crash in an allocation inside the layer); its shard rerun was clean,
  so one compile thread makes it rare, not impossible. Matters only if
  the backend uses shader objects; pipelines on twelve threads showed
  nothing (one run of the compute modules, so not proven). (e) NVIDIA
  driver (2026-12-09 23:41), possibly: after the probe's game process
  crashed, its last thread kept spinning in the kernel inside the driver
  while holding the driver's API lock (the hung-task report names it the
  writer that owns the lock). That blocked `nvidia-modeset`, the
  display, and every later client until a reboot. It is not known what
  the game did to get there, so this is not reproducible yet.

## Commands

```bash
cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build
./build/rig/larpvk_rig --validate views
tools/cfg-eval/run.sh /tmp/cfg /tmp/cfg/hand
cmake -S . -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DLARPVK_BUILD_TESTS=OFF && cmake --build build-win
wine build-win/rig/larpvk_rig.exe alias
```
