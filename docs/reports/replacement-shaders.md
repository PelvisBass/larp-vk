# The fork's replacement shaders under Vulkan (2026-12-08)

The fork gets much of its performance from **hand-written HLSL that
replaces the translator's output for specific programs**:
- `larp/shaders/replace/<hash>.<stage>.hlsl`, 86 programs at `9135afc`;
- per-program lowering rules keyed by hash
  (`larp-shader/src/emit/by_hash/`).

This works because the title is one fixed retail build that never
changes: a program's hash, and so every rule about it, holds for good.
The Vulkan backend keeps this model unchanged. This note checks that the
replacements carry over.

## Result: 70 of 86 compile to valid SPIR-V with descriptor heaps

Compiler: DXC 1.10.2611 (Arch `dxc`), with these flags:
- `-spirv -fspv-target-env=vulkan1.3 -fspv-use-descriptor-heap`, which
  emits the same `SPV_EXT_descriptor_heap` + `ResourceHeapEXT` form that
  the rig `heap` experiment verified on the RTX 5070;
- an explicit `-fspv-extension=` list (see the script below).

| Step | Compiles | `spirv-val` (Vulkan 1.4) |
|---|---|---|
| Sources as they are | 7 / 86 | 7 / 7 |
| After rewriting heap helper functions into macros (`tools/replace/rewrite_heap_helpers.py`, 357 helpers) | 70 / 86 | 70 / 70 |
| Then also rewriting functions that take a heap resource to take its slot (`tools/replace/rewrite_heap_params.py`, 23 functions, 9 aliases; the helper script also takes the `{ return ResourceDescriptorHeap[…]; }` form, 359 helpers) | 75 / 86 | 75 / 75 |
| Then also rewriting acceleration structures into addresses (`tools/replace/rewrite_structures.py`: 113 root scenes, 6 heap structures, 2 function parameters, 386 traces) | **80 / 86** | **80 / 80** |

**The rewrite.** The fork's shaders wrap heap access in one-line
functions like this:

```hlsl
ByteAddressBuffer heap_srv_raw(uint i) { ByteAddressBuffer r = ResourceDescriptorHeap[i]; return r; }
```

DXC's heap mode does not allow a heap resource to be returned from a
function. The script turns each such helper into a macro with the same
name and the same expression:

```hlsl
#define heap_srv_raw(i) ((ByteAddressBuffer)ResourceDescriptorHeap[(i)])
```

It is mechanical and keeps the meaning, so it can run as a build step.
The fork's sources are left alone.

**The second rewrite** (2026-12-09). DXC's heap mode also rejects a heap
resource passed to a user function. `rewrite_heap_params.py` changes
each such parameter to the resource's slot, and the function re-creates
the resource from the heap:

```hlsl
uint shifted_load(uint v__slot, uint shift, uint off) { ByteAddressBuffer v = ResourceDescriptorHeap[NonUniformResourceIndex(v__slot)]; ...
uint vols__slot = min(ve, NULL_SLOT); ByteAddressBuffer vols = ResourceDescriptorHeap[vols__slot];
... shifted_load(vols__slot, vs, o) ...
```

Callers pass the slot of their alias, or `helper__slot(args)` when they
pass a helper's result directly; the helper script now emits that
companion macro. The re-created resource is always indexed with
`NonUniformResourceIndex`, because a caller's slot may vary across the
wave. This is correct either way, and costs at most a little on uniform
slots.

Effect on the 70 that already compiled: 64 give identical binaries, 4
hold the same instructions once result ids are ignored (compared as
sorted, id-stripped disassembly), and 2 gain a `NonUniform` decoration
and one more heap access per call. That gain comes from the
`NonUniformResourceIndex(p__slot)` the rewrite puts in the callee
(`light` in 136986812880cead; `cell_word`, `slice_lit`,
`any_slice_lit` in 1aa247ed3653b616). All 75 compile and pass `spirv-val`. All 73 compute pipelines and the 2
graphics pipelines are made with validation clean (RTX 5070). Like the
70, these are checked to compile and get pipelines, not run on data.

**The third rewrite: acceleration structures as addresses**
(2026-12-09). The host builds the acceleration structures, as the fork
does ("host top level", `larp_gpu::rt::show`). A Vulkan acceleration
structure has a device address, and that is all a ray query needs. DXC's heap mode rejects a
heap acceleration structure. It also emits invalid SPIR-V
(`VUID-StandaloneSpirv-OpTypeImage-06924`, a store of the structure)
when one is held in a variable or passed to a function. So
`rewrite_structures.py` makes every structure a 64-bit address and
converts it only at the trace, with `OpConvertUToAccelerationStructureKHR`
through DXC's inline SPIR-V:

| Before | After |
|---|---|
| `RaytracingAccelerationStructure scene0 : register(t248, space1);` (root scene) | `cbuffer scene0__push : register(b248, space1) { uint64_t scene0; };` The contract maps `b248`–`b250` in space1 to the **same 8 bytes of push data** that `t248`–`t250` take their push address from, read as data. The host's push layout does not change. |
| `RaytracingAccelerationStructure s = ResourceDescriptorHeap[slot];` | `uint64_t s = structure_address(slot);`, from a new root raw buffer `t247` space1: 64-bit structure addresses per view heap slot, 0 where a slot shows none. The host fills it alongside `SHIFT_STRUCTURE` in `t253`. |
| `f(RaytracingAccelerationStructure scene, …)` | `f(uint64_t scene, …)` |
| `q.TraceRayInline(scene, …)` | `q.TraceRayInline(structure_at(scene), …)` |

Verified on the GPU by `larpvk_rig structures` (ctest `rig.structures`).
It builds two top-level structures over one triangle, the second moved
32 units along x, and traces 64 rays through each:
- through the `t247` table, picked by slot;
- through a root scene in push data (`b248`).

Every ray hits or misses as expected, with the right instance, on the
RTX 5070 (validation clean), on lavapipe and under Wine and Proton
Experimental (the validation layers run natively only).

With all four rewrites, **86 of 86 compile** (2026-12-09), all pass
`spirv-val`. All 84 compute and 2 graphics pipelines are made: natively
with validation clean, and under Wine 11.23 and Proton Experimental (no
validation layers there). The ray-tracing programs are among them.

**The fourth rewrite: a swizzled scalar as an out argument**
(`tools/replace/rewrite_scalar_swizzle.py`). The last 6 crashed DXC
(1.10), all at the same instruction (`libdxcompiler.so` + `0x1d416a7`).
A pinned line reduction of the smallest one, then hand tests, found the
construct. SPIRV-Cross's 1D `spvTextureSize` helper declares `uint ret;`
and calls `Tex.GetDimensions(Level, ret.x, Param)`, a `.x` swizzle of a
scalar passed as an out argument. DXC's SPIR-V backend mishandles it:

| `GetDimensions` with a swizzled scalar out | DXC SPIR-V result |
|---|---|
| on a descriptor-heap `Texture1D` | segfault |
| on a bound `Texture1D`, heap mode or not | error: generated SPIR-V is invalid ("OpStore Pointer … is not a logical pointer") |
| `InterlockedAdd(…, w.x)` on a scalar `w` | the same invalid-SPIR-V error |
| plain scalar `ret`, or `.x` of a `uint2` | compiles |

With `-fcgl` (no legalization), the crashing file fails with the same
invalid-SPIR-V error instead of crashing. With `-Vd` (no validation) it
still crashes. So the bad code is generated before legalization, and the
crash comes after it.

The rewrite turns `ret.x` into `ret` where `ret` is declared as a scalar
in the same function. It touches exactly the 6 (one helper each); the 7
other programs with `ret.x` declare a vector `ret` and are left alone.
This could be reported to DXC with the 6-line test above, which carries
no fork code.

A side note, found on the way: DXC 1.10's **DXIL** path also fails on
these files, and on 59 others, with an internal compiler error
("cast<X>() argument of incompatible type"). It fails on any C-style cast
of `ResourceDescriptorHeap[i]`, such as `(Buffer<float4>)ResourceDescriptorHeap[i]`.
That is a different bug, which the SPIR-V path does not have. The fork
compiles to DXIL with the Windows SDK's DXC, so it is unaffected. The
earlier claim here that "DXIL builds fine" was wrong: it came from a
mis-read exit code.

### The 6 that did not compile

| Cause | Programs | Way forward |
|---|---|---|

| Cause | Programs | Way forward |
|---|---|---|
| ~~A heap resource **passed to a user function**~~ | `07fb4c723c4241ed`, `6d7fe7745ab9c6d8`, `d3c330847c597f3c`, `d72397c79be4bd1a`, `ecbdc68c0c21db6f` (5) | **Done** by `rewrite_heap_params.py` (above) |
| ~~An **acceleration structure from the heap**~~ | `002e93a6cc2aa355`, `07c93bfb77fecebb`, `0e64f14fae060d04`, `96ccb14ef981fd85`, `dbdbf36298727135` (5) | **Done** by `rewrite_structures.py` (above) |
| ~~**DXC crashes** in its SPIR-V backend~~ | `3592426e3e9142d8`, `36f04a4ed0ad1d9b`, `3d121c93c7f9a057`, `a74a0746279f960d`, `aeb93e0888250bd3`, `b58eb3ca6ee46427` (6) | **Done** by `rewrite_scalar_swizzle.py` (above) |

## What "unchanged" costs: the fork's host tables

The contract is not only registers. The shaders read structures that the
fork's D3D12 host builds (`shaders/replace/README.md`, "Bindings" /
"Descriptors"):

| Register / constant | What it is | Why the fork needs it | Under S1/S5 |
|---|---|---|---|
| `t252` table lists | A descriptor table is read through a list of host heap slots: user data holds the list's byte offset × 8 | Host slots are not the title's table layout | The backend keeps the slot order of the title's heap (S1). The lists become identity tables, but must still exist for these shaders |
| `t253` slot shifts | Bytes (0–12) a raw view begins before the console's view | D3D12 raw views start on 16 bytes | **Still needed**: Vulkan storage buffers on NVIDIA also start on 16 bytes (`minStorageBufferOffsetAlignment`). `vktranslate::srv_buffer` computes the same shift (S1, "Buffer views"; corrected 2026-12-09) |
| `t255` slot strides | Bytes per element of the buffer view at each slot | Typed/structured reads through raw views | Still needed; the V# decode provides it |
| `t247` (new, larp-vk) | 64-bit acceleration-structure address per view heap slot, 0 if none | — | Added by `rewrite_structures.py`: DXC cannot take a structure from the heap |
| `b248`–`b250` (new, larp-vk) | A root scene's address, as data | — | Same push bytes as `t248`–`t250` (`rewrite_structures.py`) |
| `t254`, `u253` | Page directory of title memory, fault notes | Host copies of title memory | Identity under S5: a trivial directory, or the shaders read addresses directly after porting |
| `HEAP_VIEW_SLOT`, `TITLE_LIMIT`, `NULL_SLOT` (`view_heap_layout.hlsli`) | Where the graphics-heap view, the end of the title's slots and the null slot sit | The fork's heap carries 2^17 + 2^18 extra slots | Spec constants or a rebuilt include with the Vulkan heap's numbers |

### How small the layer is

The table read is `slot = min(t252.Load(((ud + b) >> 5) << 2), null)`
(README, "Descriptors"): one list dword per 32 bytes of the console's
table. S1 keeps the title's slot order: title slot *k* is heap slot *k*.
**If** heap slot *k* always holds the translation of what the title last
wrote at its slot *k*, then **one static list serves every table**:
- `list[k] = k` for every slot the Vulkan heap has (up to 1,045,552 on
  NVIDIA);
- `list[k] = null slot` for title slots past that (up to the measured
  1,245,184). **The clamp comes free**: the title's slots that don't fit
  read null, as they do today.
- For a table at title slot *t*, the host writes `ud = 32 × t` into the
  `Table` user-data dword, where the fork writes its list's offset × 8
  today. No per-bind list is built.

| Table | Contents | Written | Size at 1,245,184 slots |
|---|---|---|---:|
| `t252` | Identity list, null past the heap | Once | 4.98 MB |
| `t253` | The raw-view shift (0, 4, 8 or 12), or `SHIFT_STRUCTURE` (0x80) on slots showing a ray-tracing structure | With each buffer descriptor write, and when a structure slot changes | 4.98 MB |
| `t247` | Structure address on slots showing a ray-tracing structure, else 0 | When such a slot changes | 9.96 MB |
| `t255` | Stride and integer-format bits of the buffer view at each slot | With each buffer descriptor write (decoded from the V#) | 4.98 MB |

**One reason found (2026-12-09), not the whole answer.** A descriptor
slot holds the layer's record (`vVIE`, entry, generation), and titles
copy records into each draw's table with plain CPU copies that raise no
event. So the host learns a table's contents only by reading it. A
second documented reason is that a record's host view can change while
earlier lists still need the old one (S1, "Tables at draw time"). There
may be others. The identity list stays possible if each draw copies
the cached Vulkan descriptors of its tables' records into place (S1,
"Tables at draw time"). That costs about what building a list does, and
is safe only if the title doesn't rewrite a slot while an earlier draw
still needs it. Until that's checked, keep the lists.

The earlier reasoning, kept for the record: the fork already keeps a title-order mirror,
with slot *i* "made from what the title wrote at slot *i*, when it
writes it: view creation and descriptor copies" (`descriptor/host.rs`).
Yet it reads tables through per-draw lists of **staged** views
(`descriptor/stage.rs`), and its sources don't say why. `stage.rs` lists
the events that make a staged view stale:
- the title releases a resource;
- the host copy behind a buffer address changes;
- a placed texture's view changes.

Under S5 the second event disappears: an address is the buffer. The
other two still need handling. Mirroring is cheap under
`VK_EXT_descriptor_heap`, since a descriptor copy is a 32-byte `memcpy`
of an already-translated descriptor. Whether every write the title makes
is observed, and whether texture views stay current, must be checked
against the fork's draw code before relying on the identity list. If it
doesn't hold, the lists stay as the fork has them: same tables, built
per draw.

That is about 25 MB in all (with `t247`), bound by `PUSH_ADDRESS` mappings (verified
for `t252` and `t253` in `larpvk_rig contract`). **The identity list's
mechanism is verified** in `larpvk_rig views` (RTX 5070 natively and under Proton Experimental, and lavapipe): an image read
as descriptor 2 of a table through `t252`, and a table past the heap's
end that lands on the null slot. The only per-write cost
is one dword in `t255` (and rarely `t253`) next to each descriptor write.

So the shaders run unchanged only if the Vulkan backend provides these
tables as a **compatibility layer**. That is cheap (they are host-side
arrays written when descriptors are), and keeps the 86 working on day
one. Porting them to S1's simpler contract (direct slot indices,
addresses for buffers) is a later, per-shader option, not a requirement.

All 70 were compiled against the **1,000,000-view** variant of
`view_heap_layout.hlsli` (no `LARP_VIEW_HEAP_SIZE` define):
`TITLE_LIMIT` = 606,782 and `HEAP_VIEW_SLOT` = 606,783. A Vulkan build
defines `LARP_VIEW_HEAP_SIZE` for its own heap.

## The binding contract maps onto Vulkan without changing the shaders

In heap mode, DXC still emits the shaders' `register(...)` declarations
as SPIR-V `DescriptorSet` (= space) / `Binding` (= register). Across all
86 sources there are 313 `t` space1, 168 `s` space0, 86 `b` space0 and
21 `u` space1.

A descriptor-heap pipeline maps each set and binding at creation time
(`VkShaderDescriptorSetAndBindingMappingInfoEXT`). The mapping sources
cover each part of the fork's contract (`shaders/replace/README.md`):

| Fork binding | Vulkan mapping source |
|---|---|
| User data `b0 space0` (root constants, 64 dwords) | `VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_DATA_EXT` |
| Root CBV/SRV/UAV (`t`/`u`/`b` in space1 with a root address) | `VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_ADDRESS_EXT`: the console address from user data, which is a device address under S5 |
| Root ray-tracing scene (`t248`–`t250` space1), rewritten to `b248`–`b250` | `VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_DATA_EXT` at the scene's push-address offset: the shader reads the address and converts it at the trace (third rewrite; `rig structures`) |
| Heap ray-tracing structure | Not through the heap (DXC cannot): the per-slot address table `t247` space1 |
| Descriptor tables | `VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT` (table offset in user data) |
| Samplers `s space0` | Sampler heap, `HEAP_WITH_CONSTANT_OFFSET` or `HEAP_WITH_PUSH_INDEX` |
| Layer tables (`view_shifts` t253, `table_lists` t252, ray-tracing scenes t248–250) | `HEAP_WITH_CONSTANT_OFFSET` or `PUSH_ADDRESS` |

Two more mapping facts, learned from validation:
- Immediate samplers (D3D12 static samplers made from the console's four
  sampler words) become **embedded samplers**
  (`VkDescriptorMappingSourceConstantOffsetEXT::pEmbeddedSampler`), one
  mapping per sampler.
- Every push-data, push-address or embedded-sampler mapping covers
  exactly one binding (`bindingCount = 1`, VUID-…-source-11245 / 11389).
- **Push data is laid out per program**: the user data block first, at
  its declared size (32, 48, 64 or 80 bytes across the 70: reflected from
  the SPIR-V), then one 8-byte address per space1 binding. The most any
  program needs is 152 of NVIDIA's 256 bytes. An earlier version of the
  rig put the addresses at a fixed offset 32, on top of user data in 56
  of the 70 (the pipelines were made, but wrongly mapped). Fixed, and
  the contract test now runs with 80 bytes of user data.
  So each root view gets its own push-address slot, which is what the
  fork's interface lists anyway.

### Verified (RTX 5070, 2026-12-08)

`larpvk_rig contract` (`rig/hlsl/contract.hlsl`, compiled by DXC in heap
mode during the build): a program in exactly this contract runs and
checks out, **4096 of 4096 correct**, natively with validation and under
Proton Experimental:
- user data from push data;
- `t252` / `t253` from push addresses;
- view slots 2001 → 3999 through the resource heap.

`larpvk_rig contract <file.spv>` builds a descriptor-heap pipeline from
any module, with one mapping per binding it declares, following the
contract. Over the 70 replacements that compiled after the first rewrite
(all 86 now: see above):

| | Native, validation on | Proton Experimental |
|---|---|---|
| Compute (68) | **68 pipelines, validation clean** | 68 made |
| Pixel (2) | **2 graphics pipelines, validation clean** (`larpvk_rig graphics <ps.spv>`; also on lavapipe) | 2 made |

The device enables ray query, acceleration structures, compute
derivatives and non-uniform indexing for this. These are the features
the replacements declare: `RayQueryKHR` in 52, `ComputeDerivativeGroupLinearKHR`
in 23, `ShaderNonUniform` in 37.

`larpvk_rig graphics` reflects the pixel shader's input varyings and
color outputs, generates a vertex shader that writes them, and builds a
descriptor-heap graphics pipeline with dynamic rendering. The contract's
mappings go on the pixel stage. `7c649c422f6208e4` has 2 varyings, 1
color target and 6 mappings. `c3f65a5eb6b8cbb3` has 1 flat `uint`
varying, no color target and 4 mappings.

Not yet done: running a real replacement on real data. That needs the
game's buffers (W2 corpus captures).

## Reproduce

The contract compiles with register shifts in space1 (`-fvk-u-shift 1000 1
-fvk-b-shift 2000 1`): `t<n>` is binding n, `u<n>` 1000 + n, `b<n>`
2000 + n. Without them DXC gives `t252` and `u252` (and `b248` and
`u248`) one binding, so one mapping, and the two registers would share an
address. Found 2026-12-09: 6 of the replacements declare both `t252`
and `u252` (`table_lists` and `rt_counts`), and `t248`/`u248` (a scene
and `rt_instances0`), 3 of them `t249`/`u249` too. Before the fix their
pipelines were made with `rt_counts` mapped to `table_lists`'s address
and the instance buffers to the scenes'. The validation layer did not
flag it, because every register class shared the one mapping. The rig now maps each register on its own
(`module_bindings`); the most push data any program needs is unchanged,
at 152 bytes.

```bash
python3 tools/replace/rewrite_heap_helpers.py <copy of larp/shaders/replace>/*.hlsl <copy>/*.hlsli
python3 tools/replace/rewrite_heap_params.py <copy>/*.hlsl <copy>/*.hlsli
python3 tools/replace/rewrite_structures.py <copy>/*.hlsl <copy>/*.hlsli
python3 tools/replace/rewrite_scalar_swizzle.py <copy>/*.hlsl
dxc -spirv -fspv-target-env=vulkan1.3 -fspv-use-descriptor-heap \
    -fvk-u-shift 1000 1 -fvk-b-shift 2000 1 \
    -fspv-extension=SPV_KHR_ray_query -fspv-extension=SPV_EXT_descriptor_heap \
    -fspv-extension=SPV_KHR_untyped_pointers -fspv-extension=SPV_EXT_descriptor_indexing \
    -fspv-extension=SPV_KHR_physical_storage_buffer -fspv-extension=SPV_KHR_vulkan_memory_model \
    -fspv-extension=SPV_EXT_demote_to_helper_invocation -fspv-extension=SPV_EXT_mesh_shader \
    -fspv-extension=SPV_KHR_compute_shader_derivatives -fspv-extension=SPV_KHR_quad_control \
    -fspv-extension=SPV_KHR_maximal_reconvergence -fspv-extension=SPV_KHR_non_semantic_info \
    -fspv-extension=SPV_GOOGLE_user_type -fspv-extension=SPV_GOOGLE_hlsl_functionality1 \
    -T cs_6_6 -E main -I <copy> -Fo out.spv <copy>/<hash>.compute.hlsl
spirv-val --target-env vulkan1.4 --scalar-block-layout out.spv
```

The rewrite script's provenance: written here and applied to a copy, not
to the fork. It carries no fork code.
