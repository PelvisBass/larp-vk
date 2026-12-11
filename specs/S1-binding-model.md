# S1. Binding model: console descriptors and root arguments → Vulkan

Status: **draft** (2026-12-08). Built on facts from vkprobe [P] and the
fork's source [F].

**Verified for storage buffers** by the rig `heap` experiment [H]
(`docs/hardware/2026-12-08-descriptor-heap.md`):
- console-style slot indices from push data reach descriptors through
  `ResourceHeapEXT`, with stride = image descriptor size taken from
  `OpConstantSizeOfEXT`;
- this works in a heap of the full **1,045,552 slots** on the RTX 5070,
  natively and under Wine 11.23, GE-Proton and Proton Experimental, and
  on lavapipe (64-byte stride);
- every run is validation-clean.

Images and samplers through the heap are not yet tested.

## 1. The console's model [F]

- **Descriptors are memory.** View descriptor slots are 32 bytes and
  sampler slots 16, in heaps that are ordinary memory. The title creates
  views through D3D12.X calls and also **copies slots itself with the
  CPU**.
- **Correction (2026-12-09): under the fork, the heap slots do not hold
  RDNA2 hardware words.** (Shader code does: immediate samplers are
  hardware S# words, `SQ_IMG_SAMP_WORD0-3`, decoded in
  `larp-shader/src/emit/sampler.rs`, and shaders build buffer
  descriptors around addresses, `larp-shader/src/resource.rs`
  `Source::Built`. Those are S4's and the emitter's input.) The layer writes **its own record** at view
  creation: the tag `vVIE`, the view's entry index and a generation. In
  a 32-byte view slot the other five dwords are unused
  (`larp-gpu/src/descriptor.rs`, `write_record`). The views themselves
  are D3D12.X descriptions (DXGI format, view dimension, ranges), plus
  the console's own 27-dword sampler description and "placed" views of
  raw memory (`descriptor.rs`, `enum View`). Because a title's CPU copy
  of a record is no API event, the fork reads the records in a draw's
  tables at draw time (`draw.rs`, `State::table_lists`). Everything in this
  spec that says "translate T#/V#/S#" means translate the D3D12.X view
  description that the record names.
- **Shaders index heaps directly** (SM 6.6 style `ResourceDescriptorHeap[i]`
  is how the fork models it: `heap_handle(index, sampler, nonuniform)`).
  Indices come from root constants, constant buffers or arithmetic.
- **Root arguments**: up to 64 dwords of user data, holding constants,
  root CBV/SRV/UAV **addresses**, and table offsets.
- **The title's heap size**: "a little over 1,000,000 views" in the retail
  game (`descriptor/host.rs`), in a 185 MiB `ADDRESS_32BIT` allocation
  (`xmem.rs`). Samplers: at most 2,048, which the fork clamps to.
- **Out-of-range indices happen.** Index 0xffff80 was read from a heap of
  1,507,328 on AMD and removed the device; NVIDIA hung. The fork clamps
  every view index to a null slot (`binary UMin` before
  `createHandleFromHeap`).

## 2. What the fork does on D3D12 [F]

It translates each 32-byte console descriptor into a host D3D12 descriptor
at the **same slot index** of a host shader-visible heap. A slot is made
when the title's device calls write it (`HostHeap::mirror_by` /
`make_from` in `descriptor/host.rs`), and made again when the record it
came from changes (`remake`). (`heapfeed.rs` is something else: the feed
of the title's *graphics memory* heap, covered by S5.) Host heap size: 1,000,000 views on
NVIDIA (the D3D12 tier limit), 2^21 on AMD. Root arguments become a root
constant buffer (`user_data_handle`) plus root descriptors.

## 3. Vulkan design

### 3.1 Heaps: `VK_EXT_descriptor_heap`

| Console | Vulkan |
|---|---|
| Resource heap, slot *i* | Resource heap bound by `vkCmdBindResourceHeapEXT`; slot *i* at byte offset *i* × **stride**, where stride = the largest `vkGetPhysicalDeviceDescriptorSizeEXT` over every descriptor type a slot can hold: 32 B on NVIDIA (image 32, texel buffer 24, storage buffer 16, uniform 8, measured), 64 B on lavapipe, **64 B on RDNA2** [P][R]. Write each slot with its own type's size |
| Sampler heap, slot *j* | Sampler heap (`vkCmdBindSamplerHeapEXT`), slot *j* × sampler descriptor size: 32 B NVIDIA, 16 B RADV |
| Title creates a view at slot *i* | Translate its D3D12.X description (S3 tables) once, cache the Vulkan descriptor bytes, and write them into slot *i* of the host heap (host-visible memory, so it is a CPU write, no command) |
| Title copies slots itself (CPU `memcpy`, no API event) | Not observed when it happens. At draw time, read the records of the draw's tables and copy each one's cached Vulkan descriptor (32 bytes) into the host heap, or build lists as the fork does. See "Tables at draw time" below |
| `ResourceDescriptorHeap[i]` in a shader | SPIR-V `ResourceHeapEXT` builtin + untyped pointer access at *i* × stride (`OpConstantSizeOfEXT` for the stride, never a literal) |
| Out-of-range index | Clamp to the last slot, which holds a null descriptor (`robustness2` nullDescriptor), exactly as the fork does |

**Capacity (B1), measured:** a play log of the retail game under Proton
on this RTX 5070 (2026-12-06, larp fork build) says the title's view heap
has **1,245,184** slots (`host view heap: title slots past 606782 read a
null slot count=1245184`).

| Host | Title slots available | Share of the title's heap |
|---|---:|---:|
| Fork on D3D12 / NVIDIA today | 606,782 | 49 % |
| Vulkan heap on NVIDIA (32 MiB) | 1,045,552 | 84 % |

The game runs today with 51 % of its slots reading null, so the clamp is
survivable. Vulkan cuts the loss from 638,402 slots to 199,632. Which
slots the title actually writes (`DEVICE_WRITES`, diagnostics builds)
decides whether the rest matters at all.

**No worse than today, likely better**, with one condition. The 84 %
assumes the Vulkan heap holds only title slots. If tables must still be
read through staged lists (`docs/reports/replacement-shaders.md`, "How small
the layer is"), the fork's 2^17 + 2^18 = 393,216 list and staged slots
come out of the same heap. That leaves 652,336 title slots: still more
than today's 606,782, but only just. The fork on
NVIDIA uses a 1,000,000-view host heap whose title part ends at
`title_end(1,000,000)` = **606,782** slots
(`1,000,000 − 2 − 2^17 − 2^18`). Title slots past that read a null slot
(`count.min(end)`, logged as "title slots past … read a null slot"), and
the game runs. Without the fork's extra slots, a Vulkan heap gives the
title up to 1,045,552.

Earlier evidence, kept for reference: NVIDIA's `maxResourceHeapSize` is 32 MiB, so
1,048,576 slots at 32 B, less 96,768 B reserved, leaves **1,045,552** [P].
The evidence on the title's heap does not settle whether it fits:
- the fork's comment says "a little over 1,000,000 views";
- the AMD crash report cites a heap of 1,507,328 slots, but that is a host
  heap including the fork's own extra slots (`title_end`: 2^17 + 2^18 + 2),
  so not the title's count;
- the 185 MiB `ADDRESS_32BIT` allocation would be about 6 million 32-byte
  slots if it were all one view heap. It probably holds other things too,
  but this is not established.

If the title's heap is larger than 1,045,552, the slots past the end are
clamped to the null slot, as the fork does today on NVIDIA at 1,000,000.
That is known to run, but it loses those slots. On RADV heap sizes are
unlimited.

**Changes from the fork.** The fork needs extra host slots after the
title's (its "singles" and "staged" lists, `title_end`) to hold copies of
title memory. Under S5's identity mapping buffers need no copies, so the
host heap holds the title's slots plus one null slot.

### Tables at draw time

Two reasons for the fork's per-draw lists are documented
(`descriptor/stage.rs`, module notes), and there may be others:
1. The title copies a record into each draw's table ("a draw copies its
   32-byte record into the draw's table"), and copies are invisible
   until something reads the memory.
2. A record's host view can change while earlier lists still use the
   old one. Examples are a buffer view resolved by address whose host
   copy changes, and texture events. Staged slots keep the old view
   until every list that could name it has ended. S5's shared addresses
   (no host copies of buffers) would remove most of this.

A timing point for any design: D3D12 reads table descriptors when the
GPU executes, so a title may still write a table after recording a draw
and before submitting it. Copies belong at submission, not at recording.

Under Vulkan there are two choices with about the same cost per draw:
- **Lists, as the fork has them.** The replacements' `t252` contract is
  unchanged. List and staged slots share the heap with the title's slots
  (B1).
- **Copy into place.** For each table entry the draw reads, copy the
  cached 32-byte Vulkan descriptor of the record found there into the
  same slot of the host heap. `t252` then becomes the static identity
  list, and the shader-side clamp comes free
  (`docs/reports/replacement-shaders.md`). This works only if a slot's host copy
  is never needed by an earlier draw still in flight with different
  contents. Heap ring-buffer reuse by the title would break that.

Which one holds needs the fork's draw code and a run of the game.

**Measured 2026-12-09 (startup and menu, two runs of 6–7 minutes,
about 20,000 frames each, `tools/game-probe` counters in the fork's
`descriptor/host.rs` and `tablefill.rs`):**
- *Per-draw tables* (the title's transient fills): about 12 fills a
  frame over a ring of 3,154 table addresses. Of 208,910 refills of an
  address, **none came within 60 frames** of the previous fill; the
  ring wraps about every 4½ seconds.
- *Slots written by device calls*: only 2 slots change after startup,
  each every 2 frames (double-buffered, with a few 1- and 3-frame gaps
  from where frame counting falls). That the title waits on its own
  fences before reusing them is inferred (D3D12 requires it), not
  measured.
- *Copies seen only at a draw* (a record changed with no device call):
  none, among the slots a draw reads through `State::table_entry`
  (`draw.rs`), the path that reaches the counter. Entries the staged
  lists read (`descriptor/stage.rs`) do not pass it, so this says
  nothing about them; the fill counts above cover those tables.

So copy-into-place holds at the menu, given two rules: copy at
submission, not recording; and never keep more frames in flight than the
title itself waits for (its fences are ours, so that comes free).
**Gameplay, measured 2026-12-09 night** (open world, about 22,000 frames
over two unattended runs, the character standing; `game9`/`game10` logs
of the probe build), and very different from the menu:
- *Per-draw tables:* 884,520 addresses, not 3,154. Of 104.6 million
  refills, **617 came 1 frame** after the previous fill of the address
  and **2.6 million after 2**. Nearly all others came after 4 frames or
  more.
- *Slots written by device calls:* about 8,000 distinct slots
  rewritten within 2 frames. Over 3.9 million changes, the gaps were
  0 frames 340 k, 1 frame 270 k, 2 frames 3.0 M, 3 or more 0.3 M.
- *Copies seen only at a draw:* 1 to 6 slots within 2 frames.

So the menu's conclusion does not carry over to play as is: copy-into-
place with two frames in flight would see refills within its window.
Whether the title waits on its fences before each of those (which would
make them safe) is not measured. Keep the lists in the fork's design
until it is.

### Buffer views (verified, 2026-12-09)

`larpvk::translate::srv_buffer`, `uav_buffer` and `cbv`
(`libs/vktranslate/src/buffer.cpp`) turn D3D12 buffer view descriptions
into heap descriptors. Each also gives the two per-slot dwords the
replacement shaders read:
- **Raw and structured views** become `STORAGE_BUFFER` address ranges.
  Vulkan on NVIDIA needs a 16-byte start
  (`minStorageBufferOffsetAlignment`), as D3D12 does, so the fork's
  scheme carries over unchanged. The range begins at the 16 bytes at or
  below the console's start, and the `t253` dword holds the 0, 4, 8 or
  12 bytes the shader adds.
- **Typed views** become texel buffers with the format from S3. With
  Vulkan 1.3's single-texel alignment (true on NVIDIA), they start on any
  element, so they need no shift.
- **`t255`** holds the stride (raw 1, structured the stride, typed the
  element size), ORed with the integer bits.
- **Title memory buffers need every view usage**: uniform, uniform texel
  and storage texel as well as storage. Otherwise typed views cannot
  point into them (validation, `VUID-VkResourceDescriptorInfoEXT-type-11463`).

`larpvk_rig bufferviews` checks this on the RTX 5070 and lavapipe. A
typed R16G16B16A16_UINT view starts 40 bytes in, which is not 16-aligned,
and a structured view of 12-byte elements starts 36 bytes in, read with
shift 4. Both are correct on all 64 elements, with validation clean.

### 3.2 Buffers: no descriptors where the console uses addresses

With S5 (console address = device address), a buffer view is a base
address, a stride, a count and a format. (B-addr below was written
assuming hardware V# words in memory. The slot actually holds the
layer's record, whose five free dwords could carry exactly these fields
for the shader to read.) Two options:

| Option | How | For | Against |
|---|---|---|---|
| **B-heap** | Translate V# → Vulkan buffer descriptor in the heap, like images | Uniform with images; typed buffer loads with format conversion work through texel buffers | A host descriptor per V#, so V# writes must be watched |
| **B-addr** | The shader reads the **32-byte slot** from title memory through a pointer (with the layer's record format, which the layer chooses: base, size, stride and format in its free dwords) (the title's heap is itself title memory, identity-mapped), decodes base, stride and count, and loads through a PhysicalStorageBuffer pointer | No translation, no watching for buffers; console semantics (bounds, stride) exact by construction | A few ALU ops per access; typed-format buffers need a decode in the shader; the decoder must be bit-exact with the hardware |

**Risk of B-addr:** a garbage V# (the fork has seen garbage indices,
§1) becomes a wild pointer load, which can fault the device. B-addr needs
a guard: for example, check the decoded base against the reservation
table that S5 keeps, or rely on robust buffer access through a heap
descriptor (which then gives up B-addr's advantage).

**Proposed: B-addr for raw and structured buffers (most of them), B-heap
for typed (formatted) buffers, the guard to be designed.** This was
**open (B2)**, to be decided with data from W2 on how often typed buffer
loads occur.

**Decided (2026-12-09): B-heap for the title's buffer views, raw and
typed alike, as the fork does.** Measured from the game (the probe's
pre-latch dump of all 16,208 distinct programs; the replay's
`REPLAY_PROVENANCE` pass traces each resource access to the call that
made its handle). No handle is carried through a phi or a select, so each
access's handle is known where it is used.

| Raw buffer loads (`rawBufferLoad`) whose handle is | Calls | Programs |
|---|---|---|
| a raw view from the heap (the title's buffer views and in-heap constants, slot from the tables) | 2.48 M | 15,715 |
| the same, the slot traced to a load within six arithmetic steps | 0.11 M | 1,455 |
| `t252`, the table lists | 0.51 M | 16,033 |
| `t253`, the per-slot shift dwords | 0.27 M | 14,307 |
| a title root SRV (`t3`; `t2` in 189 more) | 0.13 M | 5,217 |
| `t255`, the per-slot strides | 3,624 | 1,646 |
| `t254`, the memory directory (title memory by address, `memory()`) | 13,310 | 81 |

So nearly all raw access goes through views in the heap, as in the fork.
B-heap keeps the fork's lowering and its tables unchanged and is verified
(`rig bufferviews`, `rig heap`). B-addr would need a guard against wild
addresses (B6) and a decoder for the layer's records, for no measured
gain.

**Bounds (measured, `rig heaprobust`).** The fork relies on D3D12's
raw-view rules: a read past the view gives 0, a store past it is
dropped, and the null slot reads 0. Through the descriptor heap on the
RTX 5070 (620.85), with `robustBufferAccess2` and `nullDescriptor`
enabled on the device and `ROBUST_BUFFER_ACCESS_2` asked per pipeline,
the null slot behaves, but views do not: all 192 reads past a 64-dword
view returned in-range data (its first dword), and stores past it
landed inside it (`robustBufferAccess` v1 behaviour). Lavapipe gets all
three right. So the builder checks bounds itself: the view's length
(`OpUntypedArrayLengthKHR`), loads clamped and selected to 0, and each
dword of a store in its own guarded block. With that, 0 wrong on both.
(Noted, not filed: `docs/status.md`.) The builder lowers `rawBufferLoad`
and `rawBufferStore` on a heap raw view to storage buffer access through
the resource heap (`VK_EXT_descriptor_heap`): `larpvk::emit`,
`cfg_eval heap-builder`, checked by `rig heap`.

This does not narrow design A (S5): every view in the heap is still a
range of title addresses, used in place with no host copy. What the
numbers limit is address arithmetic in shaders: only the 81 programs of
the memory directory compute title addresses themselves. There, design A
replaces the directory, copies and fault pages with one load at the
address. Until that change to the fork's lowering, the builder lowers
`t254` and `u253` like any root view, so it reproduces the fork's
directory scheme for those programs.

### 3.3 Root arguments: push data

| Console | Vulkan |
|---|---|
| 64 dwords of user data (256 B) | `vkCmdPushDataEXT`; `maxPushDataSize` is **256 B on every target** [P][R], so all 64 dwords fit with nothing to spare |
| Root CBV/SRV/UAV | A 64-bit console address in user data, which is already a device address under S5; loaded through PhysicalStorageBuffer pointers |
| Root descriptor table offset | A heap index in user data, added in the shader. **Exception:** the fork's replacement shaders read tables through `t252` lists. The backend supplies those as a compatibility table (`docs/reports/replacement-shaders.md`) |

**Measured (2026-12-09):** with user data first (36 dwords, B3) and one
8-byte address per root view after it, the most any of the game's 16,208
programs needs is **208 bytes (8 root views, counting the atomics on them)** of the 256. The builder
fails a program past 256 bytes (`Builder::kPushBytes`).

Any layer-internal push values (the wave64 emulation mode, debug flags)
were planned for a small per-draw buffer, when push data looked full.
B3 and the measurement above leave at least 64 bytes free in every
program, so they can go in push data after the root views. (B3 is
answered: the title reads at most 36 user-data dwords.)

### 3.4 Ordered views

The fork marks UAVs of "programs of ordered views" as rasterizer-ordered
(`ROVS`). Vulkan equivalent: `VK_EXT_fragment_shader_interlock`. That is
supported on NVIDIA; RADV support is **open (B4)**. Add to S0 once known.

## 4. Fallback without descriptor heaps

`VK_EXT_descriptor_buffer` with one large descriptor buffer and the same
slot arithmetic. Only for a target that lacks heaps (S0 §4).

## 5. Portability

All tables (T#/V#/S# → Vulkan), slot arithmetic and the V# decoder are
stateless C++ in `vktranslate`. The decoder used in shaders is generated
by `spirv-emit`. Neither depends on the Rust fork.

## 6. Open questions

| # | Question | How to settle |
|---|---|---|
| B1 | ~~Exact size~~ **1,245,184** (play log). **Measured 2026-12-09 (startup and menu only, 16,384 frames, `tools/game-probe`):** the highest slot device calls wrote is **331,559**, with none at or past the fork's host end of 606,782. **Gameplay, measured 2026-12-09:** loading a save into the open world raised it to **341,782**; 12½ minutes of play (driving across districts, an interior, map and pause menus) added nothing, and nothing was written at or past 606,782. A lower bound from one session, not a proof: 606,782 host slots have held so far | Log `HeapDesc` count in the fork. If larger, clamp the overflow to the null slot as the fork does today on NVIDIA (known to work), and look for a better answer later |
| B2 | ~~B-addr vs B-heap per buffer kind~~ **Decided (2026-12-09): B-heap**, from the game's handle provenance (§3.2) | — |
| B3 | ~~Does the title use all 64 user-data dwords?~~ **Answered (2026-12-09): no. At most 36.** The fork's translator was run over the game's 26,148 programs with the larp-vk probe (`tools/game-probe`), recording the user-data dwords each translated shader reads. The highest is dword 35 (one compute shader). By stage: pixel 21, vertex 21, mesh 18, compute 36. 99.9 % read 23 or fewer; the most common is 18 (15,089 shaders). So user data needs at most 144 bytes of push data, and usually 92 or less. That leaves room in 256 bytes for the replacement contract's addresses (its largest program needs 152 bytes in all) | — |
| B4 | RADV fragment shader interlock | Mesa features.txt / source |
| B5 | Descriptor writes: the fork mirrors slots on the title's device calls and remakes them on record changes. Does the title ever write descriptors with plain stores (bypassing the device), so that only page watching would see them? | Fork diagnostics (`DEVICE_WRITES`, `LARP_HEAP_CHECK`) |
| B6 | Guard for out-of-range access (§3.2). For B-heap: **needed on NVIDIA** (robustness does not bound heap storage buffers there, `rig heaprobust`); done in the builder by the view's length. Title memory by address (S5) keeps its own question | Design with S5's reservation table |

## 7. Verification

Done (§ status) for storage buffers. Still to do: a sampled image and a
sampler (sampler heap), and an out-of-range index clamped to a null slot.

The original plan for the rig `heap` experiment:
1. Create a resource heap and write a storage-buffer descriptor and a
   sampled-image descriptor at slot *i*.
2. Run a compute shader built with `spirv-emit` that reads slot *i* via
   `ResourceHeapEXT`, with the stride from `OpConstantSizeOfEXT`.
3. Check the result on NVIDIA (native and under Wine) and lavapipe.

`spirv-emit` needs `OpUntypedVariableKHR`, `OpUntypedAccessChainKHR`,
`OpConstantSizeOfEXT` and the heap builtins first.
