# S5. Memory model: how the GPU sees the title's memory

Status: **draft** (2026-12-08). Identity mapping (console address = GPU
address) is demonstrated on one machine (RTX 5070):
- natively, with placed mapping (design A);
- under Wine and Proton, with aliased views of shared memory (design
  A-W, §3.1a).

AMD and native Windows are **open**.

Evidence key:
- [E] rig experiment, `docs/hardware/2026-12-08-rtx5070-memory-experiments.md`;
- [P] vkprobe report;
- [F] where the Rust fork handles this (cited as evidence, not copied);
- [S] Vulkan spec.

## 1. The console's model

- **Memory is unified.** The CPU and the GPU see one physical memory, and a
  GPU virtual address equals the CPU virtual address. Titles pass plain
  pointers as GPU addresses: root CBV/SRV addresses, vertex/index buffers,
  descriptor base fields, raw addresses computed in shaders. [F]
  `larp-gpu/src/lib.rs`: "The title's GPU addresses are CPU addresses
  (console memory is unified)."
- **Addresses fit in 40 bits.** Image descriptors store the base address
  as a 40-bit value, 256-byte aligned. Shaders that walk structures by raw
  address use 40-bit addresses. [F] `memory.rs`
- **Every reservation is classified.** `XMemVirtualAlloc` flags say:
  - which processors reach the memory (CPU, GPU or both);
  - the GPU's access (none, read-only, read-write);
  - whether the CPU maps it write-combined;
  - coherence.

  [F] `regions.rs` keeps these bits, because the host has no equivalent.
- **Reserve and commit are separate.** Titles reserve large ranges and
  commit pages inside them. The title's streaming pager maps and unmaps
  pool pages in windows. [F] `pager.rs`
- **The title synchronises memory itself.** It uses fences and cache
  flushes. CPU writes reach the GPU once the title says so; GPU writes
  reach the CPU after a fence.

## 2. What the Rust fork does today, and what it costs

Host D3D12 cannot read the title's memory in place, so the fork keeps
copies [F]:

- `shadow.rs` (5.2k lines): a host buffer per title buffer, brought up to
  date before each submission from the 64 KiB pages the title wrote. Pages
  are found by write watching or read-only guards (`watch.rs`, 2.5k).
  GPU-written ranges are copied back and merged byte by byte afterwards.
- `heapfeed.rs` (2.2k): the title's graphics *memory* heap (transient
  pool, frame heaps) as one card buffer, fed by hooks at the points where
  the title announces writes. This is not the descriptor heap (see S1).
- `memory.rs`: a per-64 KiB-page directory for shaders that dereference raw
  addresses. "A page that is not there when a shader touches it is a lost
  access" (the fork's own wording).
- The supporting code: `copyback/`, `rootsize.rs`, `pager.rs`, `safecopy.rs`,
  `staging.rs`, `cardmem.rs`.

Together, about 15k lines: shadow 5.2k, watch 2.5k, heapfeed 2.2k,
copyback 1.7k, pager 1.4k, memory 0.8k, and the rest about 1.3k. This is
the largest and most error-prone part of the GPU crate. It exists
only because the host API cannot share the title's addresses.

## 3. Design A (proposed): identity mapping, so that CPU address = GPU address

Vulkan can place a host mapping of device memory at a CPU address the
application chooses (`VK_EXT_map_memory_placed`). The application can also
read the GPU address of that memory (buffer device address). If the CPU
mapping is placed at exactly the GPU address, then **one number is a valid
pointer for both processors**, as on the console.

```
XMemVirtualAlloc (GPU-visible)
  → allocate VkDeviceMemory of the right kind, bind one VkBuffer, read its device address A
  → reserve CPU range [A, A+size) (fails safely if something is already there)
  → vkMapMemory2(PLACED, pPlacedAddress = A)
  → return A to the title
```

### 3.1 Demonstrated (RTX 5070, NVIDIA 620.85, Linux) [E]

| Check | Result |
|---|---|
| Device addresses fit in 40 bits | ✔ 27–28 bits (0x4f60000…0x9070000) |
| Reserve CPU range at the device address (`MAP_FIXED_NOREPLACE`) | ✔ |
| Placed map at the device address, every host-visible kind | ✔ (`minPlacedMemoryMapAlignment` 4096) |
| CPU writes, GPU reads and writes through the same numeric address, CPU reads the result | ✔ 1,048,576 of 1,048,576 correct; validation clean |
| Unmap while keeping the reservation (`memoryUnmapReserve`) | ✔ |

### 3.1a Design A-W: identity mapping that works through Wine (demonstrated)

Wine does not expose `VK_EXT_map_memory_placed` to applications (S0). It
does expose `VK_EXT_external_memory_host`. That is enough for an identity
mapping of **system memory**:

```
CreateFileMapping (a section) of N bytes            [memfd on Linux]
view 1 = MapViewOfFile(section)                     the GPU imports this view
import view 1 (VK_EXT_external_memory_host) → VkBuffer → device address A
view 2 = MapViewOfFileEx(section, at = A)           same pages, CPU address A
return A to the title: CPU and GPU both reach the pages as A
```

Demonstrated on the RTX 5070 with no Wine changes. In each environment,
1,048,576 of 1,048,576 words passed the round trip through address A:
- native Linux (memfd), validation clean;
- the Windows build under Wine 11.23;
- the Windows build under GE-Proton11-17 (wine-11.0 Staging);
- the Windows build under Proton Experimental (wine-11.0).

Results: `docs/hardware/2026-12-08-rtx5070-wine-identity-mapping.md`.

**At title scale** (`alias-scale`, 8 GiB in 256 MiB blocks,
`docs/hardware/2026-12-08-rtx5070-alias-scale.md`), two rules are needed:
1. **Keep the first views out of the GPU's address window.** NVIDIA
   hands out GPU addresses upward from about 2^27. If the OS places the
   first views there (it does under Proton), they take the addresses
   later blocks need: only 1 of 32 (Proton Experimental) and 6 of 32
   (GE-Proton) landed. Placing first views from 2^44 up fixes this.
2. **Keep a block whose second view does not land aside, and allocate
   again.** Fixed system mappings sit in the window, for example
   KUSER_SHARED_DATA at 0x7ffe0000, which every Windows process has.
   With both rules, 32 of 32 blocks land natively, under Wine 11.23,
   GE-Proton and Proton Experimental, with at most 2 kept aside.

The GPU reads imported memory at **55.3 GB/s** (PCIe 5.0), the same as
Vulkan-allocated system memory.

This is still a test process, not the title's: the real process has the
title image, its heaps and the fork's low-4 GiB cushion in the same
window. Kept-aside blocks need not be wasted; they can serve
layer-internal memory, which needs no identity mapping.

Limits of A-W, compared with A:

- **System memory only.** Imported host memory reaches the GPU at PCIe
  speed (55 GB/s on PCIe 5.0, about 25 on PCIe 4.0), not VRAM speed.
  That is fine for the console's cached memory class (§3.2), and too slow
  for GPU-heavy write-combined memory, the vertex/index/constant
  streams. Ways out (open):
  - **(i)** a VRAM cache of hot read-mostly ranges, the GPU-side
    equivalent of what the fork does now. It needs dirty tracking, but
    only for ranges in the cache, not for every buffer;
  - **(ii)** a small Wine patch that lets applications use
    `VK_EXT_map_memory_placed`. Wine already has the machinery in
    `win32u_vkMapMemory2KHR`, which allocates the address with
    `NtAllocateVirtualMemory` and then maps placed. This is upstreamable,
    and Proton could carry it in the meantime;
  - **(iii)** native Windows drivers may expose the extension directly
    (open, A4).
- The second view must land at A: the same address-space question as A5.

**Resulting plan:**
- under Wine/Proton, use A-W for all GPU-visible title memory, with VRAM
  caching (i) as the deferred performance work;
- where `VK_EXT_map_memory_placed` is available (native drivers, or a
  patched Wine), use A for write-combined memory so that it lives in
  ReBAR.

Shaders and descriptors see the same thing in both cases: console address
= device address.

### 3.1b Usage flags of title memory buffers

Each `VkBuffer` over title memory is created with every usage a view of
it can need: storage, uniform, uniform texel, storage texel, transfer,
device address and descriptor heap. Typed buffer views into a buffer
without the texel usages are invalid (S1, "Buffer views"). The rig's
buffers carry all of them.

### 3.2 Which memory kind backs which title memory

Measured on the RTX 5070 (PCIe 5.0 x16) [E]:

| Kind (Vulkan memory type) | GPU read | CPU write | CPU read | Console analogue |
|---|---:|---:|---:|---|
| VRAM, device-local only | 669 GB/s | — | — | GPU-only memory (render targets, the layer's own) |
| **ReBAR**: device-local + host-visible | 668 GB/s | 22 GB/s | **0.015 GB/s** | **Write-combined, GPU-visible**: CPU writes, GPU reads |
| **System, cached**: host-visible + cached | 55 GB/s | 21 GB/s | 20 GB/s | **Cached, coherent**: CPU reads and writes, GPU reads occasionally |
| System, uncached | 55 GB/s | 23 GB/s | 0.10 GB/s | (no reason to use it) |

So:

- **Console write-combined memory → ReBAR.** Full GPU speed. CPU writes
  are fast. CPU reads are very slow, but they are slow on the console too
  (write-combined memory is uncached there). That this title avoids them
  is an **assumption**, unverified. (Measured 2026-12-09: 3 of the
  title's 15 reservations ask for write-combining, `0x400` in their
  protection: 3.75 GiB, 2.2 GiB and 64 KiB. The fork drops the bit and
  logs no title CPU reads, so play logs cannot settle this.) At 15 MB/s a single stray CPU read
  loop over such memory would ruin a frame, so the first implementation
  must count CPU reads of write-combined reservations (guard pages in a
  diagnostics build) before trusting this.
- **Console cached memory → system cached.** CPU at full speed; the GPU
  reads over PCIe at 55 GB/s, or about 25 GB/s on PCIe 4.0 (RTX 3000).
  That is fine for constants and readbacks, and too slow for hot
  geometry. A later, deferred optimisation can promote hot ranges to
  VRAM. The design does not depend on it.
- **CPU-only memory → ordinary process memory,** not Vulkan.

This is why **ReBAR is required** (S0): without it the device-local
host-visible heap is 256 MiB.

### 3.3 Reserve and commit

- `maxMemoryAllocationCount` is 2^32 − 1 on NVIDIA [P], so one allocation
  per commit is possible. Arenas are still preferred.
- NVIDIA supports sparse residency buffers with
  `residencyNonResidentStrict` [P]: reads of unbound pages return 0 and
  writes are dropped.

That gives a faithful mapping of reserve and commit:

| Console | Vulkan |
|---|---|
| Reserve N bytes of GPU-visible address space | A sparse `VkBuffer` of N bytes (`sparseAddressSpaceSize` 1 TiB) → GPU address range A; reserve the CPU range [A, A+N) `PROT_NONE` |
| Commit pages | `vkQueueBindSparse` memory into the buffer at the offset, and map that memory placed at A + offset |
| Decommit | Unbind; `vkUnmapMemory2(RESERVE)` keeps the CPU range reserved |
| Access to uncommitted memory | GPU: reads 0, writes dropped (strict residency). CPU: fault, as on the console |

**The title's real pattern** (measured 2026-12-09, `tools/game-probe`,
startup and menu, 15 `XMemVirtualAlloc` calls, all at startup, none
later; **gameplay, measured the same day:** no `XMemVirtualAlloc` or
`XMemMapPhysicalPages` call after the first 10 seconds of startup,
through loading a save and 12½ minutes of play, so play adds no
reservations and no commits): every call takes a fresh range (`base` 0), 104.5 GiB in all.
Bits as the fork reads them (`xmem.rs`: `MEM_COMMIT` 0x1000,
`MEM_RESERVE` 0x2000, `PAGES_2M` 0x20000000, `PAGES_64K` = `PAGES_2M` |
0x400000):
- **committed whole at once: 9 calls, 6.10 GiB** (2 MiB pages: 6.07 GiB
  in 6 calls; 64 KiB pages: 33 MiB in 3 calls, one of 64 KiB without the
  reserve bit);
- **64 KiB-page placeholders for physical pages, 50.2 GiB in 3 calls**:
  two of 24 GiB, never mapped in this run, and the 2.2 GiB alias pool
  (GPU-only, aliased; A8);
- the **185 MiB 32-bit reservation** (`kind` 0x42000, `ADDRESS_32BIT`),
  mapped whole once at startup from physical pages, not aliased (A1);
- **48 GiB plain reservations** (2 calls), not committed through
  `XMemVirtualAlloc` in this run.

No `XMemVirtualAlloc` commits inside an earlier reservation. So
for CPU-visible memory, "commit each reservation whole" matches what the
title does. Not yet seen: gameplay, and commits through the plain
`VirtualAlloc` the probe does not log.

Status: **tested 2026-12-09 (`larpvk_rig sparse`): not possible on the
RTX 5070 for CPU-visible memory.** A sparse buffer there accepts only
memory type 1 (`memoryTypeBits` = 0x2) with every combination tried:
sparse binding alone, with residency, and with aliasing, each with and
without device-address usage. Type 1 is plain VRAM,
`DEVICE_LOCAL` and not host-visible. Neither the host-visible system
memory types (2, 3) nor the ReBAR type (4, `DEVICE_LOCAL | HOST_VISIBLE`)
can back it. Imported host memory (design A-W) cannot either. So a commit
cannot be both bound into the sparse range and mapped on the CPU at the
same address. The parts that do work:
- reserving the CPU range at the sparse buffer's address (`PROT_NONE`,
  64 MiB at a 40-bit address);
- `residencyNonResidentStrict` is reported, so the GPU reads unbound
  pages as 0 and drops writes.

(lavapipe cannot test this: its device addresses are its own CPU
mappings, so the CPU reservation always collides.)

What this means for the design:
- **GPU-only title memory** (render targets, and other memory the CPU
  never touches) can use sparse buffers in VRAM, with the faithful
  reserve/commit table above minus the CPU column.
- **CPU-visible title memory** cannot have a contiguous GPU range that
  is committed piecemeal. Options:
  1. commit the whole reservation up front, so a reservation is one
     block of design A or A-W; this costs memory if the title reserves
     much more than it commits;
  2. make each commit its own block, as design A/A-W does now; then the
     address of a commit is the driver's choice, not reservation base +
     offset, which breaks titles that compute addresses from the base;
  3. buffer-device-address capture/replay to ask for chosen addresses.
     This is outside the spec's intent (replay addresses must come from
     an earlier capture) and is not tested.

  Which is needed depends on how the title reserves and commits:
  reservation sizes against commit sizes, and whether it commits inside
  a reservation piece by piece. A trace of its calls (the fork's
  allocator log) answers it. Until then, option 1 is the default.

### 3.4 Synchronisation

- Coherent memory types need no flush or invalidate calls. The title's
  CPU cache flushes become no-ops. GPU caches are handled by Vulkan memory
  barriers that S2 derives from the title's fences and barriers.
- GPU writes reach the CPU after a fence wait plus a `HOST` read barrier,
  which is the same contract the console gives.

### 3.5 What design A removes

Shadow buffers, write watching, guards, copy-back and merge, the heap
feed, the per-page directory, root view sizing, and lost accesses. Root
CBV/SRV addresses, vertex and index addresses
(`VK_KHR_device_address_commands`, S0), raw shader pointers and descriptor
base addresses all use the title's numbers unchanged.

**Textures are the exception.** The title's textures use the console's
tiling (GFX10 swizzle modes), and the host GPU samples only its own tiled
`VkImage`s. Texture data still needs a detile copy when the title writes
or streams it (deferred; the fork's `mips.rs`/`texheap.rs` approach
stays). Buffers, which are most of the copying work, need nothing.

**The layout and addressing are ported** (`libs/texlayout`, 2026-12-09)
from the fork's `larp-formats` `texture.rs`, which follows AMD's addrlib
(MIT; the notice is carried). It covers every GFX10 swizzle mode's
layout (block sizes, mip placement, mip tails), element offsets for
linear and the non-XOR modes, `bytes_from`, and element-by-element
tile/detile. It matches the fork's own code on 10,097 digested cases
(`tools/texture-golden`: layouts, every mip's fields and tail, and up to
48³ sampled offsets per mip, including 16384² 16-byte textures, odd
sizes, BC sizes, thick 3D, mode 24 with small elements, MSAA, XOR modes
and invalid modes). One corrupted digest fails the test. Not ported: the
fork's coalesced CPU copy plans (`walk`).

**GPU detile, verified** (`rig/hlsl/detile.hlsl`, `larpvk_rig detile`):
a compute shader computes `offset()` from the swizzle table's axes and
reads the tiled texture straight from memory by device address, as
title memory would be under design A. It covered 169 layouts (linear,
256 B/4 KiB/64 KiB S and D, and mode 24; 1- to 16-byte elements; BC,
arrays, 3D thick and thin, 1D; full mip chains with tails), 1,147 mip
levels and 30,239,090 elements. All matched the CPU detile on the
RTX 5070 (validation clean), lavapipe, Wine and Proton Experimental.
The output is linear words, a test layout.

**Into host images, from imported title memory, verified**
(`larpvk_rig teximage`, 2026-12-09). The texture's bytes sit in plain
host memory that the GPU imports (`VK_EXT_external_memory_host`), as title
memory does under design A-W. For every DXGI format whose Vulkan format
(`libs/vktranslate`) has the same texel size, and each of its planes
(`Texture::create`, ported from the fork's `Texture::new`, matching it on
12,600 cases), the detile shader writes packed rows. 1- and 2-byte
elements are packed into words, BC blocks are whole elements, and the
right aspect is used per plane (depth, then stencil). These rows go
through `vkCmdCopyBufferToImage` into a `VkImage`, which is read back
and compared with the CPU detile. Covered: 92 formats, 2,061 textures
(2D arrays, 3D, 1D, full mip chains, 7 swizzle modes), 2,253 planes,
19,930 subresources and 131 million elements. **All correct** on the
RTX 5070 (validation clean), lavapipe, Wine 11 and GE-Proton11-17.
Left out: 3 formats whose Vulkan texel differs in size (16-bit depth
with stencil, which `vktranslate` holds in D24 and so needs a
conversion), and pairs the device refuses (e.g. 3D depth). D24's depth
aspect is compared on its 24 defined bits only. That the console stores
D24 the same way is an assumption, as in the fork.

A real path would detile straight into a device-local staging buffer
or a storage image, not host-visible buffers. Batching all
subresources in one submit is an optimisation; correctness does not
depend on it. The XOR modes still have no addressing, as in the fork;
they need the Series X/S pipe configuration.

### 3.5a Open-world buffer traffic by memory class (measured 2026-12-10)

Aggregated from the 12½-minute open-world driving session (`game4.txt`, 148
open-world diagnostics intervals, driving across districts, interior, map and
menus; `larp_gpu::regions`, `heapfeed`, `wcheap`, `bufobj`, `streamed`):

| Class | Live size | CPU → GPU writes / frame (median / p95 / max) | GPU-side exposure per frame | Implication under A-W (55 GB/s PCIe) |
|---|---|---|---|---|
| **Alias pool** (GPU-only, `0x1bf0200000`) | 396.6 MiB physical / 2.27 GiB VA | 0 MB | ~2,415 binds (~19.8 GB bound, ~17.6 GB UAV writes) | Already pure sparse VRAM (A8) |
| **Streamed geometry chunks** (`final`, `0x15f0200000`) | 1,117.5 MB (11,083 chunks) | **1.72 MB** (p95 7.76, max 12.40 MB) | **~11,508 binds (13–36 GB bound)** | **Keep in VRAM** (copy-once on stream-in: ~1.7 MB/frame, immutable once placed) |
| **Write-combined GPU-written buffers** (`wcheap`, `0xf00200000`) | 297.8 MB (3,369 buffers) | **7.99 MB** (p95 8.23, max 8.26 MB); **0 CPU read locks ever** | **~9,535 binds (~10 GB bound, ~8.5 GB UAV writes)** | **Keep in VRAM** (copy on write-lock close: ~8 MB/frame, or ReBAR under Design A) |
| **32-bit fed graphics heap** (`heapfeed`, `0x6a560000`) | 174–185 MiB | **29.81 MB** (p95 32.72, max 35.88 MB) | Per-draw constants, transient tables (`heapfeed` spends **7.8–11.7 ms/frame** in its lock) | Under A-W removes `heapfeed` + 8–12 ms lock; ~30 MB/frame written (actual GPU read amplification still to measure) |
| **Buffer objects** (`bufobj`, WC + coherent) | 76.0 MB (2,718 objects) | **21.39 MB** (p95 23.33, max 23.76 MB) | ~73 write-lock closes + ~4 open-lock submits/frame | Small enough to promote to VRAM at ~21 MB/frame if A-W reads prove hot |
| **Coherent heap** (`0x180200000`) | 1.17 GiB | ~6.4 MB CPU reads | ~1.8–2.3 MB GPU-owned | Naturally stays in A-W cached system memory |
| **Legacy `shadow.rs` buffer refreshes** | 0 MB | **0.00 MB** (0 refreshes) | — | Already eliminated by the classes above |

**Conclusion for D1:** pure A-W (putting all CPU-visible reservations in
imported system memory) would expose the **streamed geometry pools** (1.12 GiB,
11.5k binds/frame) and **GPU-written write-combined buffers** (298 MB, 9.5k
binds/frame, ~8.5 GB UAV writes) to 55 GB/s PCIe—yet both are trivial to keep
in VRAM (~1.7 MB/frame + ~8 MB/frame of uploads, zero CPU reads). The open
measurement for A-W is narrowed to the **32-bit graphics heap** (~30 MB/frame
written) and **`bufobj`** (~21 MB/frame written): actual GPU read bytes after
L2 cache will decide whether they run fine in A-W system memory or need a
small VRAM cache / Wine `VK_EXT_map_memory_placed` patch.

### 3.6 Open questions

| # | Question | Why it matters | How to settle |
|---|---|---|---|
| A1 | **Measured:** the title's graphics heap (its `ADDRESS_32BIT` reservation) sits at `0x123a0000`, size `0xae00000` (174 MiB), per a play log (heapfeed line, 2026-12-06). Under design A/A-W it needs a GPU address below 4 GiB: NVIDIA hands out its first addresses from about `0x4f60000` [E], so reserving this block **first** should place it there. To be checked in the rig. **Address constraints from the title.** [F] `larp-hle/src/modules/xmem.rs` answers part of this. (a) `ADDRESS_32BIT` graphics memory must lie **below 4 GiB**: a 185 MiB descriptor heap, which the fork protects with a low-4 GiB "cushion". (b) Other memory must lie below 2^40 (or 2^(47−field)), and the fork keeps it above 4 GiB. (c) A non-null base occurs only to commit inside the title's own placeholder reservations. | The driver chooses the GPU address. NVIDIA's first addresses are below 4 GiB [E], so (a) can be met by allocating 32-bit memory first, but nothing guarantees it. | **Answered for the rig (2026-12-09, `larpvk_rig low4g`)** [E]: NVIDIA hands out GPU addresses upward in allocation order from `0x6f40000`, and reuses freed ranges. A 174 MiB block allocated first lands at `0x6f40000`. After 1 GiB of other title memory it lands at `0x46f40000`, still below 4 GiB. After 4 GiB it lands at `0x13b400000`, above. The result is the same for ReBAR, system cached and system uncached memory, natively, under Wine 11.23 and under Proton Experimental. Imported host memory (design A-W) takes addresses from the same range: `rig alias-scale` blocks start at `0x6f40000` and go up by 256 MiB. VRAM-only memory shares the same address space: after 4 GiB of VRAM-only buffers, a system-memory block also lands at `0x13b400000`. **So: allocate the 32-bit graphics heap first, before any large Vulkan allocation of the layer's own (render targets included), not only before other title memory.** This is enough on the rig, but not guaranteed by the driver. Still open: the real process, where the layer's own allocations come first; and the CPU view at that address under A-W (§3.1a). A low-4 GiB block is where Wine's own mappings sit. |
| A8 | **Answered 2026-12-09: aliasing is live, all of it in one GPU-only pool.** Measured with `tools/game-probe` (startup and menu, 16,384 frames) and the fork's own counters. One reservation of 2,275 MiB of addresses (36,399 64 KiB pages) holds the title's transient render targets and buffers over 397 MiB of physical memory (6,345 pages); one physical page appears at up to 10 addresses. The only other range mapped from physical pages is the 185 MiB `ADDRESS_32BIT` reservation below 4 GiB (A1; `kind 0x42000`, at `0x69a60000` in that run). It is mapped whole at startup in 5 calls over 2,960 distinct pages: none appears twice, and none is shared with the pool. It is CPU-visible, so the sparse answer does not apply to it, but it needs none: under A-W it is one ordinary imported block, allocated first (A1). Neither the title's CPU code nor the layer reads or writes the pool's bytes (the fork keeps them on the card). **So it maps onto a sparse buffer with aliasing in plain VRAM**, which the RTX 5070 accepts (§3.3), with each 64 KiB page bound to its physical page's offset in one 397 MiB memory object. No CPU-side aliasing (memfd) is needed. Original question: | — | — |
| A8 (original) | **Physical-page mapping** (`XMemMapPhysicalPages`, 64 KiB-page placeholders): the console can map the same physical pages at more than one address | A Vulkan memory object has one CPU mapping at a time; aliasing needs OS shared memory (memfd) mapped twice on the CPU and imported for the GPU | List the title's uses (the fork's `pager.rs` replaces the streaming pager's mappings with ordinary memory); if aliasing is never live, sparse binding (§3.3) covers it |
| A2 | Are **RADV** device addresses below 2^40 and free in the CPU address space? | AMD's GPU VA layout differs from NVIDIA's | Run `larpvk_rig addresses` and `placed` on an RDNA2/3 card |
| A3 | ~~Does winevulkan expose `VK_EXT_map_memory_placed`?~~ **Answered: no** (`UNEXPOSED_EXTENSIONS`). Design A-W (§3.1a) works around it for system memory, demonstrated under Wine 11.23, GE-Proton11-17 and Proton Experimental. | — | Remaining: VRAM-speed path under Wine (§3.1a (i)/(ii)) |
| A4 | Do **Windows** NVIDIA/AMD drivers expose `VK_EXT_map_memory_placed`, and are device addresses free in the process's address space there? | Native Windows | Run vkprobe and the rig on Windows |
| A5 | Collision handling: a device address that overlaps an existing CPU mapping (PE image, heaps) | The second view fails | **Partly answered**: keep-aside-and-retry works for 8 GiB in a test process under Wine/Proton (§3.1a). **Measured in the real process 2026-12-09** (host address map during play, the fork on vkd3d-proton): below 4 GiB, 3.96 GiB is mapped, 3.77 GiB of it not the title's (Wine, the driver, the fork's 512 MiB low cushion); NVIDIA's first device address, `0x6f40000`, falls inside a 96 MiB host mapping. So collisions there are certain, and anything that must sit below 4 GiB has to be placed before the rest of the process fills it (A1). Between 4 and 64 GiB only 0.57 GiB is not the title's, and above 64 GiB 17.4 GiB. Our process will differ (no vkd3d), but the low 4 GiB will not be emptier |
| A9 | **Allocation semantics under A-W**: title memory becomes views of sections, which behave differently from `VirtualAlloc` memory: no write watch, no placeholders, different `VirtualQuery` results, commit granularity | The HLE's `XMemVirtualAlloc`, `XMemMapPhysicalPages` and the fork's write watching all assume `VirtualAlloc` | Design pass over `xmem.rs` with A-W in mind |
| A6 | ReBAR capacity: a Series X title can use up to ~13.5 GB, most of it GPU-visible | 8–12 GB cards | Per-reservation kind choice allows spill to system memory; the policy is deferred |
| A7 | ~~Sparse + placed (§3.3)~~ **Answered: not possible for CPU-visible memory on the RTX 5070.** Sparse buffers take only plain VRAM (§3.3). | Reserve/commit fidelity | Remaining: how the title reserves and commits (its allocator log) |

### 3.7 Fallbacks

- **Design B: import plus translation.** The title's memory stays ordinary
  process memory; the GPU imports it with `VK_EXT_external_memory_host`
  (4 KiB alignment [P]). The GPU address then differs from the CPU
  address, so every shader access, descriptor base address and root
  address needs translating: a delta per reservation, or a page directory
  like the fork's. GPU reads are always over PCIe. This works without
  placed mapping, but it is slower and more complex than A.
- **Design C: shadow copies.** Today's approach. A last resort.

## 4. Decision

**Decided 2026-12-09** (plan §10, D1): **design A-W under Proton, design A
natively.** The maintainer delegated the call. A1 is answered (allocate
the 32-bit heap first); A2 and A4 wait on hardware out of scope.
Originally: adopt **design A** as the target memory model, subject to A1–A4. Shader
translation (S6) then treats console addresses as host device addresses,
with no translation step. Keep design B in reserve, and design the shader
memory access helpers so that a translation hook can be added at one
place if B is ever needed.
