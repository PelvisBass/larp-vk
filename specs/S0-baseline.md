# S0. Target hardware and Vulkan baseline

Status: **draft** (2026-12-08). Evidence key: [P] vkprobe report in
`docs/hardware/`; [M] Mesa `docs/features.txt` (main, fetched 2026-12-08);
[R] Mesa source; [N] NVIDIA Vulkan driver page
(https://developer.nvidia.com/vulkan-driver); [S] Vulkan spec/proposal.

## 1. Hardware

**Tested:** only an RTX 5070 on Linux, natively and under Wine/Proton
(plan §1.2). Every other row is *assumed* from documentation and driver
source.

| Vendor | Minimum | Notes |
|---|---|---|
| NVIDIA | **RTX 3000 (Ampere)**, driver **610+** | Turing (RTX 2000) likely works but is not a target. |
| AMD | **RDNA2 (RX 6000, GFX10.3)** on RADV (Mesa **26.2+**) | RDNA1 (GFX10.1, e.g. BC-250) is out: no ray query, mesh shaders or barycentrics in RADV (all are `radv/gfx10.3+` [M]). RDNA3+ (GFX11) gets extras (`VK_KHR_unified_image_layouts` is `radv/gfx11+` [M]). |
| Intel | Arc (Xe-HPG, GFX12.5) on ANV | Ray query/pipelines are `anv/gfx12.5+` [M]. Lower priority; nobody has tested it yet. |
| Software | lavapipe (Mesa 26.x) | CI only. It lacks `VK_EXT_map_memory_placed` and `VK_KHR_fragment_shader_barycentric` [P], and its subgroup size is 8. |

**The real host is a Windows process**, native or under Wine/Proton
(docs/plan.md §1). Every row below must hold **through winevulkan**, not
only on the native driver. Checked under Wine 11.23, GE-Proton11-17 and
Proton Experimental on the RTX 5070
(`docs/hardware/2026-12-08-rtx5070-wine-identity-mapping.md`):
- every required extension in §3 is exposed **except**
  `VK_EXT_map_memory_placed`;
- that extension is in winevulkan's `UNEXPOSED_EXTENSIONS` (Wine
  `dlls/winevulkan/make_vulkan`), and Wine uses it internally for WoW64
  only (`dlls/win32u/vulkan.c`).

**Resizable BAR is strongly recommended.** S5's fast path for GPU-heavy
title memory puts it in device-local, host-visible memory. Without ReBAR
that heap is 256 MiB.

## 2. Required: Vulkan 1.4 core

Vulkan 1.4 is available on every target: NVIDIA "fully conformant Vulkan
1.4" since driver 550.40.81 [N]; Mesa "Vulkan 1.4 — all DONE: anv, …, lvp,
nvk, …, radv/gfx8+" [M].

Core features the design depends on (all are core in 1.2/1.3/1.4):

- buffer device address;
- timeline semaphores;
- synchronization2;
- dynamic rendering;
- maintenance4/5/6;
- subgroup size control;
- shader float controls;
- 8/16-bit storage;
- `shaderInt64`;
- Vulkan memory model;
- push descriptors;
- `scalarBlockLayout`;
- `shaderDemoteToHelperInvocation`;
- `shaderTerminateInvocation`;
- `shaderDrawParameters` (`SV_VertexID` / `SV_InstanceID` less their
  base, S8), `shaderClipDistance` (`SV_ClipDistance`, read or written by
  3,602 programs), `shaderCullDistance` (4), `shaderResourceMinLod` (LOD clamps on sampling):
  all three on the RTX 5070;
- fixed-function graphics features proven by 17-frame open-world census
  (150,857 draws): `independentBlend`, `dualSrcBlend` (2,446 draws with
  `SRC1_COLOR`/`SRC1_ALPHA`), `depthClamp`, `depthBiasClamp`, and
  `depthBounds` (126 `OMSetDepthBounds` calls/frame);
- `maintenance5` `VkBufferUsageFlags2`.

## 3. Required extensions

Each row's status: **verified** means seen on a real device or in driver
source. **Assumed** means it comes from driver-level release notes, not
from the target generation itself. In particular, Ampere support is
inferred from NVIDIA's driver-level notes; it has only been seen on an
RTX 5070 (Blackwell).

| Extension | Why | NVIDIA | RADV | ANV | Under Wine | Status |
|---|---|---|---|---|---|---|
| `VK_EXT_descriptor_heap` | S1: the console's shader-visible heaps map onto it | ✔ 620 [P]; 610+ [N] | ✔ default-on from Mesa 26.2 [M][R] | ✔ 26.2 [M] | ✔ | verified (5070, RADV source); Ampere assumed |
| `VK_KHR_shader_untyped_pointers` | SPIR-V heap access (`SPV_EXT_descriptor_heap` needs it) | ✔ [N][P] | ✔ [M] | ✔ [M] | ✔ | verified (5070); others assumed |
| `VK_KHR_device_address_commands` | Bind vertex/index buffers, copy, fill and barrier by address: the console's model | ✔ 620 [P] | ✔ [M] | ✔ [M] | ✔ | verified (5070); others assumed |
| `VK_EXT_external_memory_host` | S5 design A-W: identity mapping that works through Wine | ✔ [P] | ✔ [M] | ✔ [M] | ✔ | verified (5070 native + Wine + Proton) |
| `VK_EXT_mesh_shader` | The title draws with mesh shaders | ✔ [N][P] | ✔ gfx10.3+ [M] | ✔ gfx12.5+ [M] | ✔ | verified (5070); others assumed |
| `VK_KHR_ray_query`, `VK_KHR_acceleration_structure` | Inline ray tracing in the title's shaders | ✔ [N][P] | ✔ gfx10.3+ [M] | ✔ gfx12.5+ [M] | ✔ | verified (5070); others assumed |
| `VK_KHR_fragment_shader_barycentric` | Console pixel shaders read barycentrics | ✔ [N][P] | ✔ gfx10.3+ [M] | gfx20+ only [M] | ✔ | verified (5070); lavapipe lacks it [P] |
| `VK_KHR_robustness2` / `VK_EXT_robustness2` | Null descriptors | ✔ [P] | ✔ [M] | ✔ [M] | ✔ | verified (5070); others assumed |
| `VK_EXT_shader_image_atomic_int64`, `VK_KHR_shader_atomic_int64` | 64-bit atomics (SM 6.6 parity): the title has 837 on R64 storage textures in 595 programs (`rig dxatomic64`) | ✔ [P] | ✔ [M] | ✔ [M] | ✔ | verified (5070); others assumed |
| `VK_KHR_shader_maximal_reconvergence` | Predictable wave behaviour when emulating wave64 | ✔ [P] | ✔ [M] | ✔ [M] | ✔ | verified (5070); others assumed |
| `VK_KHR_shader_subgroup_rotate`, `VK_KHR_shader_quad_control` | Lane operations (DPP and permute lowering) | ✔ [P] | ✔ [M] | ✔ [M] | ✔ | verified (5070); others assumed |
| `VK_KHR_compute_shader_derivatives` | Console compute shaders using derivatives/implicit LOD | ✔ [P] | ✔ [M] | ✔ [M] | ✔ | verified (5070); others assumed |
| `VK_KHR_shader_float_controls2` | Per-instruction float behaviour (S6) | ✔ [N][P] | ✔ [M] | ✔ [M] | ✔ | verified (5070); others assumed |

## 4. Optional (used when present)

| Extension | Use | Fallback |
|---|---|---|
| `VK_EXT_map_memory_placed` | S5 design A: identity-map device memory (VRAM/ReBAR included) directly. Native drivers only: **not exposed by Wine** | Design A-W (aliased views of shared memory, system memory only) |
| `VK_EXT_shader_object` | Avoid pipeline-state explosion for console pipelines | Pipelines + `VK_EXT_graphics_pipeline_library` |
| `VK_EXT_device_generated_commands` | ExecuteIndirect with root-argument changes | CPU expansion or compute pre-pass |
| `VK_KHR_ray_tracing_pipeline` | Title DXR pipelines (if any) | n/a: needed only if the title uses them |
| `VK_KHR_unified_image_layouts` | Drop most layout transitions | Explicit layouts (S2) |
| `VK_EXT_memory_budget`, `VK_EXT_memory_priority` | Budgeting (deferred) | — |
| `VK_KHR_device_fault` / `VK_EXT_device_fault` | Device-loss reports (deferred) | — |
| `VK_NV_low_latency2`, `VK_KHR_present_wait2`, `VK_EXT_present_timing` | Pacing (deferred) | — |
| `VK_EXT_descriptor_buffer` | **Fallback** binding path for drivers without heaps | Required only if a target lacks heaps |

## 5. Facts the design must respect

| Fact | NVIDIA (RTX 5070, 620.85) | RADV RDNA2 | RADV RDNA3+ | Evidence |
|---|---|---|---|---|
| Subgroup sizes | **32 only** (min = max = 32) | 32 or 64, `requiredSubgroupSize` for CS, FS, task, mesh | same | [P][R] |
| Heap image descriptor size | 32 B | **64 B** (FMASK descriptor appended) | 32 B | [P][R] `radv_get_sampled_image_desc_size` |
| Heap buffer descriptor size | 16 B | 16 B | 16 B | [P][R] |
| Heap sampler descriptor size | 32 B | 16 B | 16 B | [P][R] |
| `maxResourceHeapSize` | 32 MiB | unlimited (~0) | unlimited | [P][R] |
| `maxSamplerHeapSize` | 128 KiB | unlimited | unlimited | [P][R] |
| Reserved resource / sampler range | 96,768 B / 512 B | 0 / 0 | 0 / 0 | [P][R] |
| `maxPushDataSize` | 256 B | 256 B | 256 B | [P][R] |
| fp32 denormals | neither preserve nor flush guaranteed (`shaderDenormPreserveFloat32 = 0`, `FlushToZero = 0`) | both supported (ACO) | both | [P][R] |
| `minImportedHostPointerAlignment` | 4096 | 4096 | 4096 | [P][R] |
| `maxBufferSize` | 1 TiB | — | — | [P] |
| `maxMemoryAllocationCount` | 2^32 − 1 | — | — | [P] |
| Sparse residency buffers, strict non-resident | ✔ / ✔ | — | — | [P] |
| Placed map (`memoryMapPlaced`, `memoryMapRangePlaced`, `memoryUnmapReserve`, alignment) | 1, 0, 1, 4096 (native only) | — | — | [P] |
| Device-local + host-visible heap | 11.94 GiB (ReBAR on) | ReBAR-dependent | ReBAR-dependent | [P] |

## 6. Consequences

1. **Wave64 has to be emulated on NVIDIA and is native on AMD.** The
   translator needs both paths: wave32 lowering with lane-pair emulation
   for NVIDIA (as the Rust fork does), and `requiredSubgroupSize = 64` for
   RDNA. See S6.
2. **The heap stride is a property of the device** (32 or 64 bytes).
   Shaders take it from `OpConstantSizeOfEXT` / spec constants, never as a
   literal. See S1.
3. **fp32 denormal behaviour cannot be forced on NVIDIA.** Bit-exact
   comparison of float results must allow for denormal differences, or
   test inputs must avoid denormals. See S6 and W2.
4. **NVIDIA's 32 MiB resource heap holds 1,048,576 descriptors** at 32 B,
   less 3,024 reserved, which leaves 1,045,552 usable slots. A console
   heap larger than that cannot map 1:1 on NVIDIA. See S1, open
   question B1.
