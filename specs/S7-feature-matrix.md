# S7. Feature matrix

Status: **draft** (2026-12-10). Consolidates and supersedes the initial
table in `docs/plan.md` Appendix A with every measurement, translator,
and GPU verification recorded through 2026-12-10.

Conventions follow `specs/README.md`:
- `verified` — tested on the RTX 5070 (native and/or Wine/Proton),
  validated with `spirv-val` / Khronos validation, or directly confirmed
  in the Vulkan/SPIR-V spec and `vkprobe` reports.
- `assumed` — believed from documentation or driver source, not yet
  exercised on hardware.
- `open` — undecided, unmeasured, or blocked on a remaining experiment.

Scope note: hardware verification covers the owner's machine only
(RTX 5070, NVIDIA 620.85.02, Linux, Wine 11.23 / GE-Proton11-17 / Proton
Experimental; see `S0` and `docs/hardware/`). AMD RADV and native
Windows rows remain *assumed* unless noted.

---

## 1. Core execution, queues, and synchronization

| Console / D3D12.X feature | Vulkan equivalent | Where specified / built | Evidence | Status | Lock-down readiness |
|---|---|---|---|---|---|
| Device, graphics/compute/copy queues | `VkDevice`, queue families (5070: 16 GCTS, 8 CTS, 2 TS) | `S0` §2; `rig/vk.cpp` | `vkprobe` (`docs/hardware/2026-12-08-rtx5070-lavapipe.md`) | `verified` (device/queues in rig) | Host object model deferred |
| Fences, cross-queue waits | Timeline semaphores (Vulkan 1.2 core) | `S0` §2 | Vulkan 1.4 core | `assumed` (not yet multi-queue tested) | Host object model deferred |
| Global, buffer, and enhanced texture barriers | `synchronization2` (`VkMemoryBarrier2` / `VkImageMemoryBarrier2`) | `S2`; `libs/vktranslate/src/barrier.cpp` | Unit tests + `rig dxsync` (4-pass CS→indirect CS→GFX→CS chain on RTX 5070 & lavapipe with Sync Validation, negative control fails 64/64) + `rig framebarrier` (**23,086 calls / 107,196 real gameplay entries across 17 frames**, 0 unknown, 0 validation errors) | `verified` | Translator ready; host command-list wiring deferred |
| Title textures used in cross-role layouts (e.g. `DIRECT_QUEUE_GENERIC_READ` as UAV) | `VK_KHR_unified_image_layouts` — keep title textures in `VK_IMAGE_LAYOUT_GENERAL` | `S2` §4–5, §10; `rig/vk.cpp` | `vkprobe` (5070 + lavapipe); `rig dxsync` passes Sync Validation in both unified `GENERAL` and explicit modes; 12.5-min open-world log (~760 barriers/frame) | `verified` | Ready (explicit-layout fallback also tested) |
| Split barriers (`BEGIN_ONLY` / `END_ONLY`) | `vkCmdSetEvent2` / `vkCmdWaitEvents2` | `S2` §9–10 | `game4.txt` (12.5-min open-world drive, 409 reports) and `game26.log`: **0** split barriers observed | `verified` (unused in this title; mapping still defined) | Ready (no split-event tracking needed for this title unless seen later) |
| `WriteBufferImmediate` (6 fork hits) | `VK_AMD_buffer_marker` (`vkCmdWriteBufferMarkerAMD`) or `vkCmdUpdateBuffer` | `S0` §4 (`vkprobe`: 5070 exposes `VK_AMD_buffer_marker`) | `vkprobe` (5070 yes, lavapipe no) | `assumed` | Deferred |
| Query heaps (timestamps, occlusion, pipeline stats) | `VkQueryPool` (5070: 64-bit timestamps on GCTS/CTS/TS queues) | `S0` §2 | `vkprobe` | `assumed` | Deferred |

---

## 2. Descriptors, binding, and GPU addresses

| Console / D3D12.X feature | Vulkan equivalent | Where specified / built | Evidence | Status | Lock-down readiness |
|---|---|---|---|---|---|
| Shader-visible resource & sampler heaps (SM 6.6 direct indexing) | `VK_EXT_descriptor_heap` + `VK_KHR_shader_untyped_pointers` | `S1`; `libs/emit`; `rig/gamecase.cpp` | `vkprobe` (5070 + Wine + lavapipe); 16,208/16,208 real shaders compiled; 695+ real compute/draw executions matched bit-for-bit | `verified` | Ready (`VK_EXT_descriptor_buffer` kept only as non-heap fallback) |
| Large title descriptor table positions (> 2^20) | Per-draw descriptor index lists (`t252`) mapping title positions into the 1,045,552 usable 32 B slots on RTX 5070 | `S0` §5–6; `S1`; `docs/plan.md` D3 | `vkprobe` (32 MiB max resource heap minus 96,768 B reserved); measured positions up to 1.23M in gameplay; proven across all W2 compute & draw replays | `verified` | Ready (removing lists waits on a lifetime measurement) |
| Root constants / user data (`user_data_dwords`) | `vkCmdPushDataEXT` (256 B `maxPushDataSize` on 5070 & RADV) | `S1`; `libs/emit`; `rig/gamecase.cpp` | `vkprobe` + all W2 replays | `verified` | Ready |
| Root CBV / SRV / UAV (GPU virtual addresses) | Buffer device address (Vulkan 1.2 core) + `VK_KHR_device_address_commands` | `S0` §2–3; `S1` | `vkprobe` (5070 + Wine); BDA root views used in `rig gamecase` (compute + mesh + vertex/pixel draws) | `verified` (shader access); `assumed` (address-based copy/bind commands) | Shader path ready; host address-table / command wiring deferred |
| Static / immediate samplers | `VK_EXT_descriptor_heap` embedded samplers (5070: 2,032 max) or sampler heap entries | `S4`; `libs/vktranslate/src/sampler.cpp`; `rig/gamecase.cpp` | Table tests + W2 draw replays (final pass, pixel shaders) | `verified` | Ready |
| Null descriptors (OOB / empty slots) | `VK_KHR_robustness2` / `VK_EXT_robustness2` (`nullDescriptor`) | `S0` §3; `S1` | `vkprobe` (5070 + Wine + lavapipe) | `verified` (present & enabled in rig) | Ready |

---

## 3. Memory, unified addressing, and residency

| Console / D3D12.X feature | Vulkan equivalent | Where specified / built | Evidence | Status | Lock-down readiness |
|---|---|---|---|---|---|
| Unified CPU/GPU title memory under Wine/Proton (Design A-W) | Shared memory imported via `VK_EXT_external_memory_host`, placed at identical GPU virtual address (`VK_KHR_buffer_device_address` capture/replay) | `S5` §3.1a; `docs/plan.md` D1 | Demonstrated up to 8 GiB under Wine 11.23, GE-Proton11-17, Proton Experimental on RTX 5070 (`docs/hardware/2026-12-08-rtx5070-wine-identity-mapping.md`) | `verified` (standalone probe); `open` (in-process placement S5 A5 & PCIe read amplification) | Host allocator deferred; mixed VRAM split narrowed in `S5` §3.5a |
| Unified CPU/GPU title memory natively (Design A) | `VK_EXT_map_memory_placed` (maps VRAM / ReBAR directly at title address) | `S0` §4; `S5` §3 | `vkprobe` (5070 native yes, 4096 B align, 11.94 GiB ReBAR heap; **not exposed by winevulkan**) | `verified` (native capability); blocked under stock Wine | Native-only fast path; Wine uses Design A-W |
| Placed resources & aliasing pools | VMA with memory aliasing (GPU-only VRAM pool, streamed geometry chunks, GPU-written WC buffers) | `S5` §3.5a; `docs/plan.md` D1 | 12.5-min open-world log (`game4.txt`): streamed chunks 1.12 GiB live / 1.72 MB/frame churn; WC buffers 298 MB live / 0 CPU reads / 7.99 MB/frame upload | `verified` (traffic profiled); VMA backend deferred | Policy decided; allocator deferred |
| Reserved / tiled resources (`UpdateTileMappings`: 5 fork hits) | Vulkan sparse binding & `sparseResidencyBuffer` (`residencyNonResidentStrict = 1` on 5070) | `S0` §5; `S5` | `vkprobe` (5070 supports strict non-resident; lavapipe non-strict) | `assumed` | Notes only; deferred |
| DirectStorage | Emulated in `larp-hle` with CPU decoding | `docs/plan.md` Appendix A | Fork architecture (no host GPU dependency) | `verified` (n/a on Vulkan) | No Vulkan work needed |

---

## 4. Formats, samplers, and pipeline state

| Console / D3D12.X feature | Vulkan equivalent | Where specified / built | Evidence | Status | Lock-down readiness |
|---|---|---|---|---|---|
| DXGI / hardware surface formats | `VkFormat` + component swizzle / aspect mapping | `S3`; `libs/vktranslate/src/format.cpp` | Unit tests; RTX 5070 format support measured; all **37 real gameplay formats** across 17 frames (incl. BC1–BC7, `R9G9B9E5`, integer RTs, sRGB view format 29) present in `format.cpp`; all **704,626 CBVs** ≤ 32,304 B | `verified` | Ready |
| Hardware & D3D12 sampler state | `VkSamplerCreateInfo` (border colors, reduction modes, comparison, aniso, LOD clamps) | `S4`; `libs/vktranslate/src/sampler.cpp` | Unit tests + `rig gamesamplers` (**29,313 immediate samplers across 26,242 programs**, 27 unique, 0 inexact, 0 custom border, RTX 5070 & lavapipe validation clean) + W2 draw replays | `verified` | Ready |
| Rasterizer, depth/stencil, blend, topology, dynamic state | `libs/vktranslate/src/pipeline_state.cpp` + `rtv_view`/`dsv_view` + `patch_dual_source_blend` + dynamic rendering (Vulkan 1.3) + `dualSrcBlend`, `independentBlend`, `depthBounds`, `depthClamp`, `depthBiasClamp` | `S0` §2, §4; `libs/vktranslate`; `libs/emit` | Unit tests + `rig framepasses` (**150,857 real draws across 17 frames**, 17 RT + 4 DS formats, **202 unique pipeline states** incl. 5 dual-source & 27 independent blend compiled & executed under Sync Validation, 0 errors) + `rig dxdualblend`, `rig dxdepthbounds`, `rig dxstencil` (all 0/64 wrong on RTX 5070 & lavapipe) + W2 graphics replays | `verified` | Ready |
| PSO blob cache / pipeline-state explosion | `VkPipelineCache`, `VK_EXT_graphics_pipeline_library`, or `VK_EXT_shader_object` | `S0` §4 (`vkprobe`: 5070 exposes both GPL and shader object) | `vkprobe`; 16,208 pipelines compiled via `rig gamecompile` | `assumed` | Deferred |
| Stage interfaces & cross-stage semantic linking | `Location = signature row` (patching fallback where needed); `shaderDrawParameters`, `shaderClipDistance` (3,602 progs), `shaderCullDistance` (4) | `S8`; `libs/emit` | Measured across all 26,242 program instances; verified in W2 vertex/pixel and mesh/pixel draws | `verified` | Ready |

---

## 5. Shader stages, emitter, and shader semantics

| Console / D3D12.X feature | Vulkan / SPIR-V equivalent | Where specified / built | Evidence | Status | Lock-down readiness |
|---|---|---|---|---|---|
| Compute, vertex, pixel, geometry, hull/domain, mesh, task lowering | `libs/emit` (dxil-spirv IR + structurizer + descriptor-heap patch) | `docs/reports/m1-emitter-worklist.md`; `docs/reports/structurizer-eval.md`; `docs/plan.md` D2 | 16,208/16,208 distinct programs (18.5M `dx.op` calls, 0 unhandled) pass `spirv-val` and compile on RTX 5070; W5 DLL (`emit_out4`) matches pre-latch replay 16,208/16,208 | `verified` | Ready |
| Mesh shaders (`VK_EXT_mesh_shader`) | `OpExecutionMode` `OutputVertices`/`OutputPrimitivesEXT`, `SetMeshOutputsEXT`, `EmitMeshTasksEXT` | `S0` §3; `S8`; `libs/emit` | `vkprobe` (5070: 128 inv, 256 verts/prims, 28 KiB LDS); capture R: **150/150** indirect shadow-map mesh draws match bit-for-bit | `verified` | Ready |
| Pixel barycentrics (`SV_Barycentrics`) | `VK_KHR_fragment_shader_barycentric` | `S0` §3; `S8` | `vkprobe` (5070 + Wine yes; lavapipe no) | `verified` (extension + corpus compile) | Ready |
| Wave64 / wave32 subgroup operations | Fixed subgroup size 32 on RTX 5070 (fork lowers wave64 under `LARP_HOST_MAX_WAVE=32`); `VK_KHR_shader_subgroup_rotate`, `VK_KHR_shader_quad_control` | `S0` §5–6; `S6` §1, §3 | `rig dxwave` and `rig dxquad` pass on RTX 5070 & lavapipe | `verified` (NVIDIA wave32); `assumed` (AMD native wave64) | Ready for NVIDIA |
| Maximal reconvergence & helper-lane wave participation | `VK_KHR_shader_maximal_reconvergence` + `MaximallyReconvergesKHR` on wave/quad modules; `shaderDemoteToHelperInvocation` | `S0` §3; `S6` §2, §5; `libs/emit/src/builder.cpp` | `rig dxreconverge` on RTX 5070: compute divergent branch/loop (0/1536) + pixel discard helper lanes in non-quad wave ops (0/64); mutation fails both; all **16,208/16,208** real modules (`2,834` compute, `4,813` mesh, `7,342` pixel, `1,219` vertex) pass `spirv-val` and compile on RTX 5070 with `--validate` (0 failed, 0 messages) | `verified` (RTX 5070; lavapipe CPU rasterizer excludes helpers in non-quad ops) | Ready |
| Float contraction (`NoContraction`) | `OpDecorate NoContraction` on add/sub/mul/div; explicit `Fma` | `S6` §6.1; `libs/emit` | GPU-verified on RTX 5070 (`rig dxfloat`) | `verified` | Ready |
| NaN / Inf / signed-zero preservation | `SignedZeroInfNanPreserve 32` (`VK_KHR_shader_float_controls2` / Vulkan 1.2) | `S6` §6.2; `libs/emit` | Declared on all 16,208 modules (`spirv-val` + RTX 5070 compile 0 failed); `rig dxmath` verifies `-0.0`, `±Inf`, `NaN` across 29,696 cases (0 wrong, validation on) | `verified` | Ready |
| fp32 denormal behavior | Hardware-dependent: RTX 5070 reports `shaderDenormPreserveFloat32 = 0` and flushes fp32 denormals in arithmetic | `S0` §5–6; `S6` §6.3 | Measured on RTX 5070: `Fma` flushes 21/21 denormals; cannot be overridden via execution mode | `verified` (hardware limitation documented) | Known constraint; test tolerances account for denormals |
| 64-bit integer atomics on buffers and R64 images | `VK_KHR_shader_atomic_int64` + `VK_EXT_shader_image_atomic_int64` | `S0` §3; `libs/emit` | 837 R64 image atomics across 595 real programs; GPU-verified in `rig dxatomic64` | `verified` | Ready |
| Compute-stage derivatives / implicit LOD | `VK_KHR_compute_shader_derivatives` | `S0` §3 | `vkprobe` (5070 + Wine + lavapipe); corpus compiles clean | `verified` (extension + compile) | Ready |
| Inline ray query (`TraceRayInline`) | `VK_KHR_ray_query` + `VK_KHR_acceleration_structure` | `S0` §3; `libs/emit` | `vkprobe` (5070 + Wine + lavapipe); corpus ray-query shaders pass `spirv-val` and compile on RTX 5070; BVH / trace execution deferred | `verified` (shader compile); `assumed` (runtime trace) | Shader emitter ready; BVH host code deferred |
| Replacement shaders (86 fork HLSL passes) | DXC `-spirv` in descriptor-heap mode after 4 mechanical rewrites | `docs/reports/replacement-shaders.md`; `docs/plan.md` D4 | 86/86 compile and build pipelines on RTX 5070 with no hand edits | `verified` | Ready |

---

## 6. Ray tracing pipelines, indirect execution, and presentation

| Console / D3D12.X feature | Vulkan equivalent | Where specified / built | Evidence | Status | Lock-down readiness |
|---|---|---|---|---|---|
| Ray tracing pipelines (DXR shader tables) | `VK_KHR_ray_tracing_pipeline` + `VK_KHR_ray_tracing_position_fetch` | `S0` §4 | `vkprobe` (5070: 32 B handle, max recursion 31) | `assumed` | Deferred (needed only if title uses DXR pipelines beyond ray query) |
| `ExecuteIndirect` (10) & command signatures (6) | `vkCmdDraw*IndirectCount` / `vkCmdDrawMeshTasksIndirectCountEXT`; `VK_EXT_device_generated_commands` for root-arg / state changes | `S0` §4 | `vkprobe` (5070: DGC supported on VS/FS/CS/TS/MS, 16,384 pipelines, 32 tokens) | `assumed` | Deferred |
| Swap chain, HDR, output mode | `VK_KHR_swapchain`, `VK_EXT_swapchain_colorspace`, `VK_EXT_hdr_metadata`, `VK_KHR_swapchain_maintenance1` | `S0` §4; `docs/plan.md` §4 | `vkprobe` (swapchain maintenance1 present) | `assumed` | Deferred |
| Frame pacing & latency | `VK_KHR_present_wait2`, `VK_KHR_present_id2`, `VK_EXT_present_timing`, `VK_NV_low_latency2` (Reflex) | `S0` §4 | `vkprobe` (all 4 exposed on RTX 5070) | `assumed` | Deferred |
| Upscaling & frame generation (DLSS / Streamline, FSR / FidelityFX) | NGX Vulkan, Streamline Vulkan, FidelityFX SDK Vulkan | `docs/plan.md` §4 | Not yet probed | `open` | Deferred |
| NvAPI (`nv-profile`, driver hints) | Mostly unnecessary on Vulkan | `docs/plan.md` Appendix A | n/a | `assumed` (drop unless specific hint needed) | Deferred |
| Device-loss & GPU diagnostics (DRED, Aftermath, PIX) | `VK_KHR_device_fault` / `VK_EXT_device_fault`, `VK_EXT_device_address_binding_report`, Aftermath for Vulkan, RenderDoc | `S0` §4 | `vkprobe` (all 3 fault/address extensions exposed on RTX 5070) | `assumed` | Deferred |
| Sampler feedback | Not used by this title (struct field only in fork) | `docs/plan.md` Appendix A | Fork inspection | `verified` (unused) | No Vulkan work needed |

---

## 7. Remaining pre-lock-down gaps

Only three small items remain open inside the pre-lock-down scope (everything else in §6 is intentionally deferred until the C++ rewrite lands):

1. **G-buffer 2 missing pixels (capture T)** — needs a clean capture re-run and root-cause check (whether cull/clip/depth or input freshness, now that `passrec.rs`'s 2 MiB caching bug is fixed).
2. **Capture U re-verification** — re-capture shadow-map multi-cascade draws with the `passrec.rs` `ROOT_SEEN >= 16 MiB` fix to confirm the 13 cascade diffs drop to 0.
3. **S5 A5 & PCIe read amplification** — verify in-process Design A-W placement under Wine/Proton and measure actual GPU read traffic on the 32-bit graphics heap and `bufobj` once a counting build runs.
