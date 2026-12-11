# Overnight log, 2026-12-10 (archived from docs/status.md)

The working log of the night of 2026-12-09/10, kept for its details.
Times are local (EST). The current state is in `docs/status.md`.

- **20:30: 13 programs, 354 executions, bit for bit.** Cases now hold
  3D textures. Two more programs match on every execution:
  `5bb23d33…` (64×64×64 volumes) and `eac3d510…`.
- **The game's largest compute program now matches on all 30 executions.**
  `052a2316…` is 31,667 words and builds a 33×33×33 colour lookup table
  with 717 fused multiply-adds.
  - **Before the fix:** it differed by 1 ulp in 10–19 of 35,937 texels in
    17 of 30 executions.
  - **The cause, an emitter bug:** the fork writes every float add, sub,
    mul, div and rem without fast-math flags. dxil-spirv, which runs the
    fork's programs today, then decorates each `NoContraction`, so the
    driver may not fuse them. Our emitter did not, and NVIDIA's compiler
    fused some.
  - **The fix:** the op table now marks those operations the same way
    (`llvm_ops` `emit_binary`).
  - **Follow-ups:** every game module changes slightly with this, so the
    "byte-identical inside the fork" check (W5) needs the probe's DLL
    rebuilt, and `gamecompile` needs rerunning.
- **20:10: all 16,208 game modules re-emitted with the fix**, none
  failing (11 minutes). They all compile on the driver too (21:30 entry).
- **`ee153…`'s "no change under mutation", explained.** The output
  checked (`out-3`) is a copy of two inputs (`in-5`, `in-7`), bit for bit.
  The constants only steer which texels go where, so mutating them changes
  nothing that case looks at. It matches, but it is weak evidence about
  the arithmetic.
- **20:45: draws (graphics) replay on our path, first time.**
  `rig gamecase` now also takes a *draw case*: a vertex program and a pixel
  program, the game's render-target formats, viewport (D3D's, so a
  negative height on Vulkan), scissor, cull, blend, and the pixel program's
  immediate samplers. Tool: `tools/game-case/extract_draw.py`. Nothing
  matches yet. What the first runs found:
  - **The recorder's `t<n>` is the root slot,** the same numbering as the
    dump's `@s<n>`. The two stages of a draw share root slots. I had
    assumed otherwise, and the views went to the wrong positions.
  - **The frame dump wraps lines** inside a descriptor's description, so a
    draw's later user dwords (and its "tables" list) were on the next
    lines. The extractor now joins them.
  - **The recorder missed two kinds of input**, both now patched in the
    probe build (fork untouched):
    - buffer views (a 16-byte exposure value the bloom pass reads);
    - constant blocks the card writes outside the "fed heap" (the final
      pass's 208 bytes, which were host pointers in title memory).
  - **Probe additions:** `LARPVK_SAMPLER_DUMP` (each program's immediate
    samplers and user-data entries, from `larp translate`), and root slots
    in the frame dump (`u8=…@s0T`).
  - **With a stand-in exposure of 1.0, the bloom pass's output follows the
    texture per pixel.** So sampling, samplers, varyings and the viewport
    work. A capture with the missing inputs is running.
- **20:55: the first game draw matches bit for bit: 21 of 21 executions.**
  The pair `2d539d4d…` / `088013d3…` is a full-screen pass. It samples a
  213×120 frame, multiplies by an exposure value from a 16-byte buffer,
  and writes log2 of the luminance to an R16_FLOAT target. Every pixel of
  every execution equals the game's, in a pipeline built entirely by our
  emitter and rig.
- **The final pass (the 2560×1440 frame you see) is off by 0–3 levels in
  every channel,** distributed 1:2:1 for 0, −1, −2. That is a dither
  pattern. The pass reads a 64×64 noise texture (slot 0, entry 21). It
  is a "placed" view, which the fork detiles from title memory into its
  texture registry, and the recorder did not copy it. The probe now copies
  registry textures, and capture K is running to get it.
- **21:15: the final frame matches the game bit for bit. 44 of 44
  executions, all 3,686,400 pixels each.** The final pass upscales the
  1706×960 frame to 2560×1440, tone maps it, and dithers it from a 64×64
  noise array of 32 slices. It now runs on our path with the same result
  as the game. I sent you a picture of one of them; it stays outside the
  repository.
  - **Capture L, all draw cases:** 132 of 132 match across three passes:
    - final pass `4f4ec7b1…`: 44 of 44;
    - bloom luminance `088013d3…`: 44 of 44;
    - `3fcf2e87…`: 44 of 44. This one is weak evidence: its 14×15 target
      is all zeros, though moving its root buffer moves the triangle off
      the target.
  - **Checks that it is not trivial:** filling the final pass's textures
    with one byte changes every pixel. The bloom pass's output depends on
    its exposure value.
  - **What it took:** two more probe fixes. The recorder copies placed
    textures from the fork's registry (every array slice), and copies root
    buffer views. The draw path takes volumes and arrays.
  - **What this proves:** the emitter, the binding model (lists,
    positions, push data), immediate samplers, stage linking, D3D
    viewports, and render-target formats all agree with the fork on real
    frames. **What it does not prove:** geometry. All three passes are
    full-screen triangles with no vertex buffers, depth or blending.
- **21:30: driver compile of all re-emitted modules (after the
  NoContraction fix).**
  - 10 of 12 shards finished with 0 failures, about 18 minutes each, one
    thread each.
  - The other two died inside NVIDIA's compiler with heap corruption
    ("free(): invalid size", "corrupted size vs. prev_size"). That is
    driver bug (d) again, this time with one compile thread per process.
    Both reran cleanly. **Total: all 16,208 modules compile, 0
    failures** (7,342 pixel, 4,813 mesh, 2,834 compute, 1,219 vertex).
  - So (d) is not only a multithreading problem. A backend that compiles
    shader objects must expect it.
- **What a frame draws (census of one frame dump, 21,354 records):**

  | Count | Kind |
  |---:|---|
  | 5,796 | indirect mesh + pixel, depth, opaque (the G-buffer) |
  | 2,816 | indirect mesh only, depth (shadow maps) |
  | 1,134 | direct mesh |
  | 6,061 | compute (half indirect) |
  | 1,244 | indirect vertex + pixel with depth |
  | about 600 | plain vertex draws, indexed or not, often blended |

  So the next replay target is an indirect mesh draw with depth. The
  vertex-buffer draws I had queued are a small minority.
- **Mesh and depth draw cases, built tonight:**
  - **Rig:** mesh programs (`vkCmdDrawMeshTasksEXT`), no pixel stage,
    depth targets loaded from the game's copy and compared, depth bias,
    per-target blend, and targets prefilled with what they held before the
    draw.
  - **Probe recorder:** copies targets and depth before the draw, the
    indirect arguments, and buffer views placed in title memory.
  - **Dump:** now has depth bias, clip and every target's blend.
  - **Capture M:** watches a shadow-map mesh draw (`db875f50…`) and the
    most common G-buffer draw (`3a087a87…`/`89069e13…`). It is running.
- **21:50: the first real geometry matches bit for bit.** The shadow-map
  draw `db875f50…` (capture N) is an indirect mesh draw with:
  - back-face culling;
  - slope-scaled depth bias (1.8125, clamp 0.003);
  - depth clip off;
  - a 16-bit depth atlas (1024×4096);
  - geometry read from a root buffer view.

  It matches on all 40 executions whose draw is one mesh group. Each
  changes about 7,000 depth texels. Controls:
  - scaling the geometry by 0.1% breaks 2,354 texels;
  - removing the depth bias shifts all 7,257.

  So the match depends on the geometry, the bias and the rasterizer.
  - **The other 15 differ** (4 or 40 groups). They draw into other
    cascades of the atlas (rows 1,201–1,729), and the case had the
    viewport of the frame dump's first draw (rows 0–1,023). The recorder
    now writes each execution's own viewport, scissor and user data.
    *(Corrected at 22:45: the viewport was only part of it; see the next
    entry.)*
  - **The G-buffer draws in capture M** were all the frame's first, and
    those have zero mesh groups. Capture O keeps 16 a frame.
  - **More probe fixes:** constant copies up to 1 MiB (one view was
    4,848 bytes, cut at 4,096). Root views up to what the host copy holds.
    The mesh pipelines' state in the dump (it was empty).
  - **Extractor fixes:** lines with `submission - (not readable)` were
    skipped silently (that lost a root view). It now refuses a case whose
    constants were cut short.
- **22:45: every shadow-map draw matches, 150 of 150** (capture R). That
  covers all four cascades and draws of 1 to 67 mesh groups; a 67-group
  draw writes 33,527 depth texels. Controls on that draw:
  - without the meshlet list, all 33,527 differ;
  - geometry scaled by 0.1% makes 309,387 differ.

  Three causes, none in our shader lowering:
  1. **One program, four pipelines.** Each shadow cascade has its own
     pipeline with its own slope bias (1.8125, 2.084, 2.266) and clamp.
     The extractor took the state of one frame-dump record for all of
     them, which left cascade 1's depth off by 1–2 units. The recorder
     now writes the pipeline's state with each execution.
  2. **A view the program finds by itself.** Bit 28 of a user dword
     sends the shader to a typed buffer: the list of which meshlet each
     group draws. It sits at a title heap slot the shader indexes
     directly (`u12 & 1023`, slot 153), not through a table. The
     recorder never saw it, so our replay read 0 there, and every group
     drew meshlet 0. One-group draws need meshlet index 0, which is why
     they matched anyway. The probe now copies heap slots named in
     `LARP_RECORD_HEAP`. The rig places typed buffer views (`tbuf`) at
     those heap slots.
  3. **Rig bugs found by the Vulkan validation layer:** the
     `depthClamp` and `depthBiasClamp` device features were never
     enabled, though the shadow pipelines use both. The layer now runs
     clean on these cases.

  **How it was found:** the validation layer's debug printf works with
  our descriptor-heap pipelines. A hand-edited copy of the module
  (`LARPVK_CASE_SPIRV_IN`) printed each group's vertex and primitive
  counts, then its clip-space positions. All four groups printed the
  same positions, which pointed at the meshlet index.

  **Probe cost:** root views are now copied to their real extent (up to
  128 MiB, once per frame and address). Most frames were dropped because
  the writer fell behind, but the frames that survived are complete.
- **23:45: G-buffer draws, first look.** No result yet; nothing here is a
  match.
  - **Most G-buffer executions draw nothing.** Of 56 recorded executions
    of the main pair (`3a087a87…`/`89069e13…`), 55 have zero mesh groups:
    GPU culling empties them. Four direct mesh draws into the G-buffer
    (`857b2e13…`, `c962201c…`) changed no visible pixel. The rig now
    calls such cases "checks nothing" instead of "matches".
  - **A counting bug I made and caught.** My first count of changed
    pixels included each row's padding (22 texels past the 1,706 visible
    ones), and showed 21,120 "changed" pixels where there were none. A
    negative control exposed it: filling every texture still "matched".
    Fixed; the comparison itself was right.
  - **The one draw that writes:** 5 pixels, a sub-pixel sliver of a
    distant object. It **differs**: target 0 at all 5 pixels, two other
    targets at 2 pixels each, and depth at 2 texels.
    - At the 2 depth texels we produce no fragment at all, even with
      depth test and discard turned off, so that part is coverage.
    - The target-0 difference also hits pixels we do cover, so something
      in the pixel shader's output differs too. **Explained at 23:55:**
      the game wrote 0x68 where we wrote 0x23, which is the sRGB
      encoding of 0x23. The resource is `R8G8B8A8_TYPELESS`, and the
      pipeline draws it through an `_UNORM_SRGB` view. The probe now
      writes the pipeline's RTV formats (`rtv [...]`), and the extractor
      uses them for targets. With that, every pixel we cover matches on
      all six targets. **Not yet verified end to end:** that match came
      from a hand-edited `case.txt` (target 0 as format 29). The probe →
      `rtv [...]` → extractor path has not run on a capture with colour
      targets; capture W was to be the first. The same goes for raw
      views at heap slots (`tbuf <slot> 0`, a storage buffer): the rig
      and extractor support them, but no case has used one yet.
    - **The 2 missing pixels: probably the same cause as the shadow
      pass, one level deeper (a hypothesis; capture W never ran).** Debug printf showed all six mesh groups emitting
      identical triangles. This shader's bit-27 path reads a heap slot
      number out of the geometry pool (slot 7423 here), then fetches the
      meshlet list from that slot. The recorder can't know the slot when
      it records, so capture W names it (`LARP_RECORD_HEAP=auto,7423`).
  - **A probe run crashed** (23:42) when recording 6 G-buffer draws a
    frame. The GPU hung for 20 s, then the game crashed writing to
    address 0. The next run stuck at Wine startup and had to be stopped.
    **00:15 update: the crash wedged the NVIDIA driver; the machine
    needs a reboot.** (Corrected at 00:50 after a closer look; my first
    reading blamed recording load, and that was wrong.)
    - **What is stuck.** The crashed game's process is a zombie, but its
      `title-main` thread keeps spinning inside the kernel, at a full CPU
      core of system time. It holds the NVIDIA driver's API lock (the
      kernel's hung-task report names it as the writer that owns the
      lock).
    - **Who is blocked behind it:** `nvidia-modeset`; the display thread
      for **DP-2**, so the desktop on that monitor is probably frozen;
      `nvidia-smi`; and every later GPU or Wine process. These all sit in
      uninterruptible sleep, and `kill -9` cannot remove them.
    - **Not the cause:** the `intermapRegisterDmaMapping` /
      `gpu_vaspace.c` lines. They appear in every game run since 18:22,
      healthy ones included, so they are routine for the fork under
      Wine.
    - **Not the load either.** game26 (capture V) recorded more per frame
      (8 executions in full, 651 MiB of copies) and ran cleanly. The GPU
      stall also began (about 23:41:33) before my `record` toggle
      (23:42).
    - **What was new in that run:** explicit heap slot **7423**
      (`LARP_RECORD_HEAP=auto,7423`), and a probe rebuilt only to add
      `rtv [...]` to a log string. The cause is unknown; **slot 7423 is
      the prime suspect.**
    - **What I did not do:** reboot, or reload the driver (that needs
      sudo).
    - **What stops tonight:** all GPU work: game runs, rig replays, Wine.
    - **My own slip afterwards:** I ran `ctest`, which includes the rig's
      GPU tests (`rig.*`, `cfg.structurizer`). Two more processes are now
      stuck in the driver (`larpvk_rig --validate smoke` and `cfg`).
      They are harmless and go with the reboot. Until then, run the CPU
      tests only: `ctest --test-dir build -E "^rig\.|^cfg\.structurizer"`
      (66 tests).
  - **After the reboot, in this order:**
    1. Run `ctest --test-dir build` in full (the 32 `rig.*` tests and
       `cfg.structurizer` are the ones not run since the rig changes).
    2. Check the machine with a known-good capture: capture T's exact
       settings, **without** slot 7423.
    3. If that is clean, capture W: the same settings plus
       `LARP_RECORD_HEAP=auto,7423`. If the GPU stalls ("no frame begun
       for 20 s" in the log), stop the run at once with `wineserver -k`.
       That run decides whether slot 7423 is the trigger.
    4. Re-extract casesT with the probe's `rtv` formats, replay, and
       check that target 0 comes out as format 29 without hand edits.
    5. W5 (the DLL inside the fork, byte for byte): run `larp
       translate` with `LARPVK_EMIT_DLL` into `emit_out4`, then compare
       the **set of unique** md5 sums with `replay_nc`'s.
       `~/.cache/larp-vk/probe/nc.md5` is ready: 16,208 files, 16,024
       not counts. **Changed at 00:42:** the emitter now declares
       `SignedZeroInfNanPreserve`, so every module changed. `nc.md5` is
       deleted. Regenerate `replay_nc` with the current native build
       (`larpvk_skeleton_replay`), and use the DLL rebuilt at 00:42,
       already copied to the probe folder.
    6. Verify the float mode on the GPU: `rig dxmath` (which now also
       prints, per operation, how many denormal cases the device kept
       and how many it flushed: the S6 §6.3 measurement), the game cases
       (casesR 150/150, casesL 3×44, the 40 compute programs), and
       `gamecompile` over all 16,208 modules.
- **00:41: S6 shader semantics, first draft** (`specs/S6-shader-semantics.md`).
  It covers what the fork resolves before DXIL and what our SPIR-V must
  keep. Most rows are verified by the rig and the game cases. Found
  while writing it, from the Vulkan spec:
  - **NaN handling (fixed, unverified on the GPU).** Without
    `SignedZeroInfNanPreserve`, a driver may assume no NaN, no infinity
    and no signed zero on any float operation. The fork's NaN rules
    depend on those. Our modules did not declare the mode; since 00:42
    the builder does. Checked by a unit test and 239 game programs
    through `spirv-val`; GPU verification is pending.
  - **Reconvergence (open).** No module declares
    `MaximallyReconvergesKHR`. Without it, which lanes are active at a
    wave operation after divergent code is not pinned down, and helper
    lanes may drop out of non-quad wave operations. The RTX 5070 has
    the extension; a GPU test comes first.
  - **Denormals (open).** The RTX 5070 can neither preserve nor flush
    fp32 denormals on request, so the hardware's fixed behaviour
    applies. It has not been measured: `dxmath` accepts both outcomes.
- **00:44: S2 resource states and barriers, first draft**
  (`specs/S2-sync.md`).
  - **What the game does, from the fork's per-frame statistics in a
    healthy run:** 876 barrier calls a frame (1,794 buffer entries and
    2,300 texture entries), only 56 distinct sync/access pairs, and the
    ten most frequent listed.
  - **The design:** sync and access map onto synchronization2. With
    `VK_KHR_unified_image_layouts` (the RTX 5070 and lavapipe have it),
    every title texture lives in `GENERAL`.
  - **Why `GENERAL`:** the title uses about 81 textures a frame in a
    layout that does not allow the use (unordered access while in
    direct-queue GENERIC_READ). That is harmless on the console and
    valid under `GENERAL`.
  - **Two design points from our binding model:** "shader resource"
    and "constant buffer" access must include storage reads (raw views
    are storage buffers; constant buffers are read by address).
    "Vertex shading" must include task and mesh stages, because the
    game draws with mesh pipelines.
  - **Not yet tested on the GPU:** the mappings. Split barriers have not
    been counted.
- **00:46: the S2 mappings as code** (`libs/vktranslate` `barrier.hpp`).
  - **What it translates:** D3D12 sync, access and layout values into
    synchronization2 stages, access flags and image layouts (unified or
    explicit), plus whole global and texture barriers.
  - **Device stages:** it takes the stages the device has enabled, and
    a sync left with no stage waits for everything.
  - **Tests:** 5 unit tests built on the game's own top pairs and its
    rule-breaking layout. 72 CPU tests pass; the Windows build compiles.
- **00:30: the state translator says which device features it needs**
  (`libs/vktranslate` `pipeline_state`).
  - **Blend:** `independentBlend`, `dualSrcBlend` and `logicOp`.
  - **Rasterizer:** `depthClamp`, `depthBiasClamp` and
    `fillModeNonSolid`.
  - **The non-obvious case:** D3D12 blend that is not independent still
    needs `independentBlend` when one target is an integer format,
    because the fork's rule turns its blending off.
  - **Tests:** two unit tests built on tonight's shadow and G-buffer
    states. All 66 CPU tests pass. This is what the validation layer
    caught in the rig tonight; a real backend must check these against
    the device before making the pipeline.
  - **More fixes from the validation layer:** `independentBlend` was not
    enabled; the D32S8 depth image used depth-only layouts; raw buffers
    were created smaller than their 16-byte view range.
  - **Probe additions:**
    - `LARP_RECORD_EVERY=k` keeps every k-th execution of a frame;
    - `LARP_RECORD_HEAP=auto` copies the heap slot that each user dword
      with bit 28 set names;
    - large buffer views are copied on the card only, with no host
      copies.
