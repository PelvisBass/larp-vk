# S2: Resource states and barriers → Vulkan synchronization

Status: **draft** (2026-12-10). Conventions as in [README](README.md).
The enum values below come from the D3D12 bindings the fork builds
against (`windows` 0.62.2, `Win32::Graphics::Direct3D12`). The game's
usage numbers come from the fork's own per-frame statistics
(`larp_gpu::barriers::stats`, `larp_gpu::passes`) in a healthy probe run
of 2026-12-09 (log `game26`, about 37 reports). Mappings marked `assumed` have not been tested on the GPU yet; the core
pairs of §3–§5 (`ALL_SHADING` UAV/SRV, `EXECUTE_INDIRECT`, `RENDER_TARGET`,
`DEPTH_STENCIL`, layout 19 under `GENERAL`) are now GPU-verified by
`rig dxsync` with synchronization validation on the RTX 5070 and lavapipe.

## 1. What the title records

- **Enhanced barriers only, for its own orderings.** The title records
  them as `BarrierX` calls of PC `D3D12_BARRIER_GROUP`s (buffer and
  texture groups), with PC sync, access and layout values (fork
  `barriers.rs`, module comment). Legacy transitions of the title's are
  rare; the fork records each as the texture barrier it stands for
  (`title_transition`).
- **Per frame (measured):**
  - 876 barrier calls;
  - 1,794 buffer entries and 2,300 texture entries;
  - 56 distinct (sync, access) pairs;
  - 0 entries with a value outside the fork's mappings;
  - 0 groups of an unknown type.
- **The most frequent pairs** (before > after, entries per frame):

  | Sync | Access | Per frame |
  |---|---|---|
  | ALL_SHADING > ALL_SHADING | UNORDERED_ACCESS > SHADER_RESOURCE | 938 |
  | ALL_SHADING > ALL_SHADING | UNORDERED_ACCESS > UNORDERED_ACCESS | 876 |
  | ALL_SHADING > ALL_SHADING | SHADER_RESOURCE > UNORDERED_ACCESS | 570 |
  | NONE > ALL_SHADING | NO_ACCESS > UNORDERED_ACCESS | 430 |
  | ALL_SHADING > NONE | SHADER_RESOURCE > NO_ACCESS | 385 |
  | EXECUTE_INDIRECT > ALL_SHADING | INDIRECT_ARGUMENT > UNORDERED_ACCESS | 121 |
  | ALL_SHADING > EXECUTE_INDIRECT | UNORDERED_ACCESS > INDIRECT_ARGUMENT | 119 |
  | RENDER_TARGET > ALL_SHADING | RENDER_TARGET > SHADER_RESOURCE | 96 |
  | NONE > RENDER_TARGET | NO_ACCESS > RENDER_TARGET | 75 |
  | DEPTH_STENCIL > ALL_SHADING | DEPTH_STENCIL_WRITE > SHADER_RESOURCE | 68 |

- **Buffer entries name objects, not one host resource.** 56 a frame
  name the most-named object (32 KiB); the rest name 492 others.
- **Status:** verified (measured, one scene).

## 2. Values (D3D12, from the bindings)

| Kind | Values |
|---|---|
| Sync | NONE 0, ALL 0x1, DRAW 0x2, INDEX_INPUT 0x4, VERTEX_SHADING 0x8, PIXEL_SHADING 0x10, DEPTH_STENCIL 0x20, RENDER_TARGET 0x40, COMPUTE_SHADING 0x80, RAYTRACING 0x100, COPY 0x200, RESOLVE 0x400, EXECUTE_INDIRECT = PREDICATION 0x800, ALL_SHADING 0x1000, NON_PIXEL_SHADING 0x2000, EMIT_RT_POSTBUILD_INFO 0x4000, CLEAR_UNORDERED_ACCESS_VIEW 0x8000, video 0x100000–0x400000, BUILD_RT_AS 0x800000, COPY_RT_AS 0x1000000, SPLIT 0x80000000 |
| Access | COMMON 0, VERTEX_BUFFER 0x1, CONSTANT_BUFFER 0x2, INDEX_BUFFER 0x4, RENDER_TARGET 0x8, UNORDERED_ACCESS 0x10, DEPTH_STENCIL_WRITE 0x20, DEPTH_STENCIL_READ 0x40, SHADER_RESOURCE 0x80, STREAM_OUTPUT 0x100, INDIRECT_ARGUMENT = PREDICATION 0x200, COPY_DEST 0x400, COPY_SOURCE 0x800, RESOLVE_DEST 0x1000, RESOLVE_SOURCE 0x2000, RTAS_READ 0x4000, RTAS_WRITE 0x8000, SHADING_RATE_SOURCE 0x10000, video 0x20000–0x400000, NO_ACCESS 0x80000000 |
| Layout | UNDEFINED −1, COMMON = PRESENT 0, GENERIC_READ 1, RENDER_TARGET 2, UNORDERED_ACCESS 3, DEPTH_STENCIL_WRITE 4, DEPTH_STENCIL_READ 5, SHADER_RESOURCE 6, COPY_SOURCE 7, COPY_DEST 8, RESOLVE_SOURCE 9, RESOLVE_DEST 10, SHADING_RATE_SOURCE 11, video 12–17, DIRECT_QUEUE_{COMMON, GENERIC_READ, UNORDERED_ACCESS, SHADER_RESOURCE, COPY_SOURCE, COPY_DEST} 18–23, COMPUTE_QUEUE_{same} 24–29, VIDEO_QUEUE_COMMON 30 |
| Console only | Layout **31**: the back buffer handed to the display (with state 22). Legacy state bits from **bit 25 up**: compression hints, which a PC device rejects; the fork masks them (`host.rs` `pc_state`). Legacy states the console allows on textures but D3D12 keeps for buffers (vertex/constant 0x1, index 0x2, stream out 0x100, indirect 0x200), which the fork drops on textures (`texture_state`). |

## 3. Sync → `VkPipelineStageFlags2` (assumed)

The game draws with **mesh** pipelines (S8), so the "vertex" stages
must include task and mesh shading.

| D3D12 sync | Vulkan stages |
|---|---|
| NONE | NONE (an entry with SyncBefore or SyncAfter NONE orders nothing; the fork drops such buffer entries, 110 + 110 a frame) |
| ALL | ALL_COMMANDS |
| DRAW | ALL_GRAPHICS |
| INDEX_INPUT | INDEX_INPUT |
| VERTEX_SHADING | VERTEX_SHADER, TASK_SHADER_EXT, MESH_SHADER_EXT |
| PIXEL_SHADING | FRAGMENT_SHADER |
| DEPTH_STENCIL | EARLY_FRAGMENT_TESTS, LATE_FRAGMENT_TESTS |
| RENDER_TARGET | COLOR_ATTACHMENT_OUTPUT |
| COMPUTE_SHADING | COMPUTE_SHADER |
| RAYTRACING | RAY_TRACING_SHADER_KHR |
| COPY | COPY |
| RESOLVE | RESOLVE, plus COLOR_ATTACHMENT_OUTPUT if resolves are done in a render pass |
| EXECUTE_INDIRECT / PREDICATION | DRAW_INDIRECT, plus COMPUTE_SHADER if indirect arguments are rewritten by a compute pass (§7) |
| ALL_SHADING | every shader stage: VERTEX, TASK, MESH, FRAGMENT, COMPUTE, RAY_TRACING |
| NON_PIXEL_SHADING | the same, without FRAGMENT |
| CLEAR_UNORDERED_ACCESS_VIEW | CLEAR, plus COMPUTE_SHADER if a clear is done by a shader |
| BUILD_RT_AS / COPY_RT_AS / EMIT_RT_POSTBUILD_INFO | ACCELERATION_STRUCTURE_BUILD_KHR / ACCELERATION_STRUCTURE_COPY_KHR / ACCELERATION_STRUCTURE_BUILD_KHR |
| SPLIT | open: a split barrier's two halves. Either a `VkEvent` pair, or the whole barrier at the second half. How often the title uses it has not been measured. |

## 4. Access → `VkAccessFlags2` (assumed)

Our binding model changes two rows from the obvious choice. Constant
buffers are read through `PhysicalStorageBuffer` pointers or heap
uniform buffers (S1). Raw and structured views are storage buffers. So
"shader resource" and "constant buffer" access must cover storage reads,
not only sampled or uniform reads.

| D3D12 access | Vulkan access |
|---|---|
| COMMON | MEMORY_READ, MEMORY_WRITE (any access the layout allows) |
| NO_ACCESS | NONE |
| VERTEX_BUFFER | VERTEX_ATTRIBUTE_READ |
| CONSTANT_BUFFER | UNIFORM_READ, SHADER_STORAGE_READ |
| INDEX_BUFFER | INDEX_READ |
| RENDER_TARGET | COLOR_ATTACHMENT_READ, COLOR_ATTACHMENT_WRITE |
| UNORDERED_ACCESS | SHADER_STORAGE_READ, SHADER_STORAGE_WRITE (images and buffers) |
| DEPTH_STENCIL_WRITE | DEPTH_STENCIL_ATTACHMENT_READ, DEPTH_STENCIL_ATTACHMENT_WRITE |
| DEPTH_STENCIL_READ | DEPTH_STENCIL_ATTACHMENT_READ |
| SHADER_RESOURCE | SHADER_SAMPLED_READ, SHADER_STORAGE_READ (raw views are storage buffers), UNIFORM_READ (texel buffers) |
| STREAM_OUTPUT | TRANSFORM_FEEDBACK_WRITE_EXT (not seen; the title uses mesh shaders) |
| INDIRECT_ARGUMENT / PREDICATION | INDIRECT_COMMAND_READ (plus SHADER_STORAGE_READ if a compute pass reads the records, §7) |
| COPY_DEST / COPY_SOURCE | TRANSFER_WRITE / TRANSFER_READ |
| RESOLVE_DEST / RESOLVE_SOURCE | TRANSFER_WRITE / TRANSFER_READ (render-pass resolves: COLOR_ATTACHMENT_WRITE / READ) |
| RTAS_READ | ACCELERATION_STRUCTURE_READ_KHR, plus SHADER_READ for ray queries |
| RTAS_WRITE | ACCELERATION_STRUCTURE_WRITE_KHR |
| SHADING_RATE_SOURCE | FRAGMENT_SHADING_RATE_ATTACHMENT_READ_KHR |

## 5. Layouts → `VkImageLayout` (assumed)

**Design: with `VK_KHR_unified_image_layouts`** (RTX 5070 and lavapipe
have it; S0 §4), every title texture lives in `GENERAL`. The only
transitions are:

- `UNDEFINED` → `GENERAL` at a texture's first use, and for an entry
  whose layout before is UNDEFINED (contents discarded);
- `GENERAL` ↔ `PRESENT_SRC_KHR` for swapchain images.

Each D3D12 texture barrier then becomes an image memory barrier with
the same old and new layout: only its stages and access matter, plus
its subresource range for the discard case.

Why not follow the title's layouts:

- **The title breaks D3D12's layout rules.** About 81 uses a frame read
  or write a texture whose last barrier left it in a layout that does
  not allow the use: layout 19 (DIRECT_QUEUE_GENERIC_READ) for state
  0x10 (unordered access). The fork's own statistics flag this as "must
  be none". On the console it is harmless. Under `GENERAL` it is valid.
- **The fork bends layouts too.** It turns SHADER_RESOURCE into
  GENERIC_READ, so that its own copies may read the texture with no
  barrier of its own. It turns UNORDERED_ACCESS on depth textures into
  COMMON, around a colour twin (`barriers.rs`, module comment). Neither
  is needed under `GENERAL`.
- **Fewer passes ended.** Under `GENERAL`, no transition ends a render
  pass on its own.

Without the extension (fallback): DS_WRITE → DEPTH_STENCIL_ATTACHMENT
_OPTIMAL, DS_READ → DEPTH_STENCIL_READ_ONLY_OPTIMAL, RENDER_TARGET →
COLOR_ATTACHMENT_OPTIMAL, SHADER_RESOURCE → SHADER_READ_ONLY_OPTIMAL,
COPY_* and RESOLVE_* → TRANSFER_*_OPTIMAL. Everything else (COMMON,
GENERIC_READ, UNORDERED_ACCESS, every queue-specific layout, 31) →
`GENERAL`. The rule-breaking uses above would still work, because
layout 19 maps to `GENERAL`.

**Status:** verified for the core pairs in `rig dxsync` (RTX 5070 and
lavapipe, Khronos validation + synchronization validation clean, both
unified `GENERAL` and explicit layouts; negative control
`LARPVK_SYNC_NO_BARRIERS=1` fails 64/64 texels on the RTX 5070 and triggers
sync-validation hazards). Full frame-list replay of the title's barriers is
still open.

## 6. Buffers: global barriers

| | |
|---|---|
| Console | A buffer barrier names a buffer object. |
| Fork | No single host resource stands for a title buffer (its bytes may be in a host copy, the graphics heap's buffer, or a piece). Each buffer entry becomes a **global** barrier with its four values unchanged, and entries with SyncBefore or SyncAfter NONE are dropped (`barriers.rs`). 1,708 a frame are kept. |
| Vulkan | The same, as `VkMemoryBarrier2`. Under S5 design A the title's memory is one identity-mapped address range, so there is no `VkBuffer` per title buffer to name anyway. Adjacent global barriers in one call merge into one (OR of the stages and access) with no loss. |
| Status | assumed (the fork's choice; correct by construction, possibly coarser than needed) |

## 7. Indirect arguments and missing UAV barriers (measured)

- **Indirect executions:**
  - 3,214 a frame read a record that a UAV bound earlier in the same
    host list may write;
  - 3,211 of them have a title barrier ordering execute-indirect after
    that bind, and 3 have none;
  - 3,264 read records written in another list (or not by a shader);
  - 11 are clamped by the fork (`indirect.rs`).
- **Commands with no barrier between them:** 1,441 indirect executions
  and 944 draws or dispatches a frame bind a UAV that an earlier command
  in the same list may store to, with no barrier call in between. (This
  counts only views the fork can see; heap-indexed views are not
  counted.)
  - D3D12 does not order those either, so the title relies on the
    accesses not overlapping, or on console ordering.
  - For us: emit nothing extra. Adding barriers would only hide such a
    case, and the game cases show nothing wrong. **Status: open,
    watched.**
- **The fork's own clamps:** if the backend rewrites indirect records
  (the fork clamps group counts), that pass needs its own barrier
  between the compute write and DRAW_INDIRECT.

## 8. Render passes

- **The host's passes (measured with vkd3d-proton's rules):** 5,872
  draws in 176 passes a frame, 33 draws a pass on average. 99 passes
  have a single draw; 22 have 64 draws or more.
- **What ends them:** of the host barrier calls, 45 a frame fall between
  two draws of the same target set. That is an upper bound on the
  passes barriers end.
- **For us:** dynamic rendering. A barrier inside a pass is only
  allowed for attachment feedback, so a title barrier between draws ends
  the pass and the next draw begins a new one, as vkd3d-proton does.
  With unified layouts (§5) a barrier is needed only for its memory
  ordering, never for a layout.
- **Status:** assumed.

## 9. Queues

- **The fork's setup:** two host queues, graphics and compute
  (`host.rs`). The title's compute queues share the second, and each
  queue's fence orders the work between them.
- **The title's queue-specific layouts** (18–29) say which queue type
  may use the texture next.
- **For us:**
  - `VK_SHARING_MODE_CONCURRENT` for title images and memory across the
    two queue families. That needs no ownership transfers, and D3D12
    has none to translate.
  - Cross-queue ordering comes from timeline semaphores, from the
    title's fence waits.
- **Status:** assumed. Whether the RTX 5070's compute family is worth
  using separately is not measured.

## Implementation

`libs/vktranslate` `barrier.hpp`: `sync_stages`, `access_flags`,
`image_layout` (unified or explicit), `global_barrier` and
`texture_barrier`, which take the D3D12 values as the title records
them. It takes the stages the device has enabled, because Vulkan refuses
stage bits whose feature is off; a sync left with no stage becomes
ALL_COMMANDS. Unknown bits are reported and covered by everything. When
the title pairs an access bit whose supporting Vulkan stage is absent
from the sync mask — notably `Sync = ALL_SHADING` with
`Access = DEPTH_STENCIL_READ | SHADER_RESOURCE` (observed 196 times
across 17 real open-world frames, e.g. depth plane 0 transitioning into
layout 19 while stencil plane 1 stays in layout 4) — `global_barrier`
and `texture_barrier` widen the stage mask minimally so Vulkan
Synchronization2 VUIDs 03900–03929 hold without narrowing ordering.
Covered by unit tests (`barrier_test.cpp`) built on the game's most
frequent pairs and its rule-breaking layout, GPU-verified by `rig dxsync`
(4-pass CS → indirect CS → graphics → CS chain in one command buffer,
both unified `GENERAL` and explicit layouts, Khronos validation +
synchronization validation clean on the RTX 5070 and lavapipe), and
corpus-verified by `rig framebarrier` over all **17 recorded frame dumps
(23,086 barrier calls; 46,965 buffer + 60,231 texture entries; 5,656
`NONE` dropped; 0 unknown; 0 validation or sync-validation messages)** on
lavapipe and on `capL` on the RTX 5070.

## 10. Open items

1. ~~`SPLIT` barriers: count them in a run~~ **Measured (2026-12-10): 0**
   across 409 diagnostics reports in the 12½-minute open-world driving run
   (`game4.txt`) and 37 reports in `game26.log` (`barriers::stats` prints
   `"SPLIT"` in pair names when bit 31 is set). No `VkEvent` machinery
   needed for this title.
2. ~~A GPU test of §3–§5~~ Core mappings verified (`rig dxsync`) and all
   107,196 real gameplay barrier entries across 17 frame dumps validated
   clean (`rig framebarrier`). Next: a host-list replay executing real
   draws/dispatches with their barriers between them.
3. The ~81 rule-breaking uses a frame (§5): layout 19 (`DIRECT_QUEUE_GENERIC_READ`)
   used for UAV is verified valid and hazard-free under `GENERAL` in `rig dxsync`;
   note also that depth plane 0 enters layout 19 while stencil plane 1
   stays in layout 4 (`DEPTH_STENCIL_WRITE`), which unified `GENERAL`
   layouts handle without needing `separateDepthStencilLayouts`. Confirm
   on real game textures in a host-list replay.
4. ~~The fork's per-frame statistics come from one scene; repeat in
   another.~~ **Measured across 148 open-world intervals (`game4.txt`,
   driving across districts, interior, map and pause menus):** median 760
   calls (p95 860, max 899.5), 1,639 buffer entries (max 1,789), 1,879
   texture entries (max 2,293) per frame — consistent with `game26.log`.
