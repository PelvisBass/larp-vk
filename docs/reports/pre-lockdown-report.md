# Pre-lock-down report (Milestone M6)

Date: **2026-12-10**. Fulfils Milestone M6 of [`docs/plan.md`](../plan.md) §6:
pass rates per stage, translator/harness verification scoreboard, remaining
open items from [`specs/S7-feature-matrix.md`](../../specs/S7-feature-matrix.md),
and the interface-fit checklist to execute when the upstream C++ rewrite lands.

Target machine verified: **NVIDIA GeForce RTX 5070** (driver 620.85.02, Linux,
Wine 11.23 / GE-Proton11-17 / Proton Experimental) + **Mesa lavapipe 26.3.1**
(CI: GCC, Clang `-Werror`, MinGW cross-build, 116/116 `ctest` passing).

---

## 1. Shader translation pass rates per stage

Corpus: every distinct program from the title's shader cache (16,208 distinct
modules across 26,242 instances; 18.5 million `dx.op` calls), lowered through
`libs/emit` (`dxil-spirv` structurizer + descriptor-heap patch).

| Stage | Distinct modules | Lowered (`0` unhandled) | `spirv-val` clean | RTX 5070 compile (`rig gamecompile`) | W5 DLL parity (`emit_out4` vs pre-latch replay) |
|---|---:|---:|---:|---:|---:|
| Pixel (`0`) | 7,342 | 7,342 (100%) | 7,342 (100%) | 7,342 (100%) | 7,342 (100%) |
| Mesh (`13`) | 4,813 | 4,813 (100%) | 4,813 (100%) | 4,813 (100%) | 4,813 (100%) |
| Compute (`5`) | 2,834 | 2,834 (100%) | 2,834 (100%) | 2,834 (100%) | 2,834 (100%) |
| Vertex (`1`) | 1,219 | 1,219 (100%) | 1,219 (100%) | 1,219 (100%) | 1,219 (100%) |
| **Total** | **16,208** | **16,208 (100%)** | **16,208 (100%)** | **16,208 (100%)** | **16,208 (100%)** |
| Fork replacement shaders (HLSL → DXC heap mode) | 86 | 86 (100%) | 86 (100%) | 86 (100%) | n/a |

Notes:
- **Float & wave semantics (S6):** `NoContraction` on arithmetic (`rig dxfloat`),
  `SignedZeroInfNanPreserve 32` (`rig dxmath` 29,696 cases + all 16,208 modules),
  `MaximallyReconvergesKHR` on wave/quad modules (`rig dxreconverge`: compute
  divergent branch/loop + pixel-discard helper lanes in non-quad wave ops, 0/64
  wrong on RTX 5070; all **16,208/16,208** real modules re-lowered,
  `spirv-val`-clean, and compiled as pipelines on RTX 5070 with `--validate`,
  0 failed, 0 messages). RTX 5070 hardware flushes fp32 denormals (`Fma` 21/21,
  cannot be overridden).
- **Dual-source pixel outputs (S8):** `Builder::patch_dual_source_blend` (and C
  API `larpvk_patch_dual_source_blend`) rewrites `SV_Target1` from `Location 1`
  to `Location 0, Index 1` when `vktranslate::blend_state` sets
  `needs_dual_source` (2,446 real draws across 17 frames; verified in
  `rig dxdualblend`).

---

## 2. Real recorded game replay scoreboard (W2)

Every passing case below executes the title's own shader, user data, descriptor
tables, textures, and constant/buffer views on our emitter + `vktranslate` +
`VK_EXT_descriptor_heap` path and compares outputs **bit for bit** against the
game's output under the Rust fork.

| Capture | Scope | Match | Checks nothing | Differ | Notes |
|---|---|---:|---:|---:|---|
| D, E, F, G, K | 20 compute programs (3D LUT, volumes, post-processing, reductions) | 395 | 95 | 0 | All constant-mutation checks closed (`ee153b91…` clears all outputs to `0.0` across all 31 cases; mutating constants drops lavapipe time 17×, confirming they are read) |
| L | Final frame pass (2560×1440 / 1706×960) + 2 pixel programs (3×44) | 132 | 0 | 0 | 0 pixels differ |
| R | Shadow-map indirect mesh draws (D16 atlas, 4 cascades, slope bias, depth clamp) | 150 | 0 | 0 | 0 texels differ |
| U | Multi-cascade shadow-map draws | 18 | 21 | 13* | *Recorder caching bug (`passrec.rs` `ROOT_SEEN`); superseded by X |
| X | Multi-cascade shadow-map draws, fixed recorder (2026-12-11) | 202 | 14 | 0 | Cascades 0/1/2 (144/55/17 cases); 0 texels differ |
| T | G-buffer indirect mesh draw (6 color targets + D32S8 depth) | 0 | 0 | 1* | *Every covered pixel matches bit-for-bit with sRGB target 0 (`rtv` format 29); 2 missing pixels need `LARP_RECORD_HEAP=auto,7423` capture |
| V | Direct G-buffer mesh draws | 0 | 4 | 0 | Game changed no visible pixel |

---

## 3. Stateless translator (`libs/vktranslate`) & corpus validation

All seven modules of `libs/vktranslate` are unit-tested (45 GTests) and
validated directly against real game captures on both RTX 5070 and lavapipe
under Khronos Validation + Synchronization Validation:

| Subsystem | Real-game corpus checked | Result |
|---|---|---|
| **Formats** (`format.cpp`, S3) | All **37** distinct DXGI formats across 17 open-world frames (incl. BC1–BC7, `R9G9B9E5`, integer RTs, depth-typeless `19/39/44/53`, sRGB `29`) | 37/37 present, 0 missing |
| **Buffers** (`buffer.cpp`, S1) | All **704,626** CBVs across 17 frames (`16 B` – `32,304 B`) | 100% within 64 KiB `cbv()` limit |
| **Samplers** (`sampler.cpp`, S4) | All **29,313** immediate samplers across all 26,242 programs (`rig gamesamplers`) | 27 unique, 0 inexact, 0 custom border, 0 validation errors |
| **Views** (`view.cpp`, S1/S3) | `image_for`, `srv_view`, `uav_view`, `rtv_view`, `dsv_view` (`rig framepasses`, `rig imageviews`) | All 17 RT + 4 DS real formats clean |
| **Pipeline state** (`pipeline_state.cpp`, S0/S7) | All **150,857** draws / **64,068** states across 17 frames (`rig framepasses`: **202** unique states, incl. 5 dual-source & 27 independent blend) + `rig dxblend`, `dxdualblend`, `dxdepth`, `dxdepthbounds`, `dxstencil` | 202/202 compile & execute with 0 validation or Sync Validation errors |
| **Vertex input** (`vertex_input.cpp`, S8) | All **2,192** distinct vertex signatures in `sig3.txt` (max 13 inputs, 9 semantics, `u32`/`f32` only) + `rig dxvertex` | Clean |
| **Barriers** (`barrier.cpp`, S2) | All **17** frame dumps (**23,086** calls / **107,196** entries: 46,965 buffer + 60,231 texture; `rig framebarrier`) + `rig dxsync` + 12.5-min open-world `game4.txt` (`0` `SPLIT` barriers, median 760 calls/frame) | 0 unknown, 0 validation/Sync Validation errors (after fixing real `ALL_SHADING` + `DEPTH_STENCIL_READ` VUID widening) |

---

## 4. Specs & architecture decisions ready at lock-down

All nine specs (`S0`–`S8`) are drafted in [`specs/`](../../specs/README.md). Key
technical decisions recorded in [`docs/plan.md`](../plan.md) §10:

- **D1 (Memory — S5):** Design A-W under Wine/Proton (`VK_EXT_external_memory_host`
  + shared memory, demonstrated up to 8 GiB), Design A natively (`VK_EXT_map_memory_placed`).
  Open-world `game4.txt` profiling (`S5` §3.5a) shows streamed geometry chunks
  (1.12 GiB live, 1.72 MB/frame churn) and GPU-written write-combined buffers
  (298 MB live, 0 CPU read locks, 7.99 MB/frame upload) should stay in VRAM,
  narrowing PCIe read risk to the 32-bit graphics heap (29.8 MB/frame) and
  `bufobj` (21.4 MB/frame).
- **D2 (Emitter — S6/S8):** `libs/emit` via `dxil-spirv` structurizer + 55-line
  descriptor-heap patch.
- **D3 (Descriptors — S1):** `VK_EXT_descriptor_heap` + `t252` layer lists
  (needed because title table positions reach 1.23M while NVIDIA's 32 MiB heap
  gives 1,045,552 usable 32 B slots).
- **D4 (Replacement shaders):** DXC `-spirv` in heap mode after 4 mechanical
  rewrites (86/86 build pipelines with no hand edits).
- **Required core features discovered from real frames (S0 §2):**
  `independentBlend`, `dualSrcBlend`, `depthClamp`, `depthBiasClamp`,
  `depthBounds`, `shaderClipDistance`, `shaderCullDistance`,
  `shaderResourceMinLod`, `shaderDrawParameters`, `shaderDemoteToHelperInvocation`,
  plus `VK_KHR_unified_image_layouts` (keeps all title textures in `GENERAL`,
  eliminating cross-role layout traps and per-plane depth/stencil layout splits).

---

## 5. Remaining pre-lock-down items (GPU / Wine probe session)

Two small experimental items remain (one closed) before everything in pre-lock-down
scope is closed:

1. ~~**Capture U re-verification**~~ **Done 2026-12-11 (capture X):** 216
   cases across 3 cascades, 202 match bit for bit, 0 differ, 14 check nothing.
2. **Capture T G-buffer 2 missing pixels:** re-run a clean G-buffer capture
   with `LARP_RECORD_HEAP=auto,7423` (watching for stalls) to confirm 0 missing
   pixels end to end without hand edits.
3. **S5 A5 & PCIe read amplification:** measure in-process Design A-W
   placement collision handling (S5 A5) and actual GPU PCIe read
   amplification on the 32-bit heap and `bufobj` once a counting build runs.

---

## 6. Interface-fit checklist for lock-down (when the C++ rewrite lands)

Execute these checks first on release day (`docs/plan.md` §7):

1. **Licence & build system:** confirm the rewrite's licence (GPL-3.0-compatible
   vs clean-room specs-only), C++ standard (C++20), and build system (CMake vs
   other).
2. **Shader front end:**
   - Does it still emit DXIL / LLVM-like IR? → Adopt `libs/emit`'s `Builder`
     directly (option A) or via `emit.h` C API.
   - Does it have its own IR lowering directly to SPIR-V? → Adopt
     `libs/spirv-emit` (`spirv::Module`) + `Builder::relocate` /
     `patch_dual_source_blend` patterns and the S6/S8 rules.
3. **`libs/vktranslate` fit review (adopt / shim / re-cut):**
   - `format.hpp`, `sampler.hpp`, `view.hpp` (`image_for`, `srv_view`,
     `uav_view`, `rtv_view`, `dsv_view`), `buffer.hpp`, `vertex_input.hpp`,
     `pipeline_state.hpp`, `barrier.hpp` — all stateless, zero host object
     model, taking raw D3D12 / GFX10 values directly.
4. **Host object model questions (deferred by design until now):**
   - Command-list recording & dynamic-rendering pass batching (`S2` §8: end pass
     on target change or barrier).
   - Queue architecture: single GCTS queue vs separate compute queue + timeline
     semaphores (`S2` §9).
   - Memory allocator: Design A-W (`VK_EXT_external_memory_host`) + VMA VRAM
     pools for alias pool, streamed chunks, and GPU-written WC buffers (`S5`
     §3.5a).
   - Indirect execution: `vkCmdDraw*IndirectCount` vs
     `VK_EXT_device_generated_commands` for command signatures with root-arg
     changes (`S7` §6).
   - Pipeline compilation: `VkPipelineCache` + `VK_EXT_graphics_pipeline_library`
     (note NVIDIA 620.85 multi-thread `vkCreateShadersEXT` heap corruption bug
     in `docs/status.md` — prefer pipelines/GPL over shader objects unless fixed
     upstream).
   - Swapchain, HDR, frame pacing (`VK_NV_low_latency2`), upscalers (NGX /
     Streamline / FidelityFX Vulkan), and `VK_EXT_device_fault`.
