# M1: what the fork's DXIL emitter uses, and its SPIR-V equivalent

Source: the Rust fork at commit `9135afc`, `crates/larp-shader/src/emit/`.
The fork's emitter is about 31k lines; `lower.rs` alone is about 16.5k.
Gathered by script from every `.op(...)` call and every
`("name", opcode)` table entry. The script is in this file's history
section; rerun it when porting.

This is the coverage list for `spirv-emit` (W4, option A: the Rust
lowering drives a C++ SPIR-V builder). Each row is one emitter feature
that needs an equivalent.

## 1. The finding that matters most: control flow is not structured

The fork's builder (`emit/bitcode.rs`) keeps blocks that end in
`Term::Br`, `Term::CondBr` or `Term::Ret`, which form an arbitrary
**reducible** CFG. `structure.rs` removes EXEC masks, but by its own
description "the control-flow graph keeps its shape and must be reducible
(DXIL's only requirement)".

**SPIR-V for Vulkan requires structured control flow**: every selection
and loop header names its merge block (and loops their continue target),
and the regions must nest. So option A needs a **CFG structurizer**
between the fork's blocks and `spirv-emit`. Today vkd3d-proton's
dxil-spirv does this job. The fork already reshapes its CFG to suit it:
`Module::single_latches` splits shared latches because "dxil-spirv's
structurizer never finished" otherwise.

Choices, cheapest first:

| # | Approach | Notes |
|---|---|---|
| a | Take dxil-spirv's structurizer (`cfg_structurizer.cpp`, C++) | Same input shape as today: the fork's output is already tuned for it. **MIT** (checked 2026-12-08: `cfg_structurizer.cpp` header and `LICENSE.MIT`, Copyright Hans-Kristian Arntzen for Valve), which is GPL-3.0-compatible; keep its notice. C++, so it ports into the rewrite unchanged. |
| b | Write a structurizer in `spirv-emit` (for example the Ramsey "beyond relooper" scheme for reducible graphs) | Clean and ours, but loop exits with several targets and the console's `s_cbranch` patterns are where structurizers usually fail |
| c | Have `structure.rs` emit structured regions directly | Rust, and not portable to the rewrite: rejected by the portability rule (plan §1) |

**Recommendation: (a), now tested** (`docs/reports/structurizer-eval.md`):
built standalone at a pinned commit, it structurized 1,109 distinct
graphs (1,418 runs: hand-written shapes, the fork's shared-latch graph,
random reducible graphs, with and without SSA phis), all valid, all matching a CPU walk of the unstructured graph on
the RTX 5070. It comes with dxil-spirv's `SPIRVModule` (about 17,000
lines in all, MIT and BSD-3), so the emitter should produce dxil-spirv IR
(`CFGNode` / `Operation`) and let `SPIRVModule` write the module. A
55-line patch lets `SPIRVModule` emit the S1 descriptor-heap constructs
(verified on the GPU). Still
to do: the fork's own graphs (dumped after `single_latches`) through the
same harness. Switches are not needed (`Term` has none).

## 2. Builder constructs → SPIR-V

| Fork (`bitcode.rs`) | SPIR-V | spirv-emit status |
|---|---|---|
| Types `Int(1/8/16/32/64)`, `Float`, `Double`, half (f16 via i16 bit patterns) | `OpTypeBool`, `OpTypeInt` (Int8/Int16/Int64 caps), `OpTypeFloat 32/64` (Float64), `Float16` cap | ✔ types, caps by caller |
| `Ptr(ty, space)`: space 0 (function), 3 (groupshared) | `OpTypePointer` Function / Workgroup / PhysicalStorageBuffer | ✔ |
| `Struct`, `Array` | `OpTypeStruct`, `OpTypeArray` | ✔ |
| `Const::Int/Float/Undef/Aggregate` | `OpConstant`, `OpUndef`, `OpConstantComposite` | ✔ (`OpUndef` via `op`) |
| `Global` in space 3 (LDS) | `OpVariable Workgroup` | ✔ |
| `constant_global` (constant tables) | `OpConstantComposite` + `Private` variable with an initialiser | ✔ |
| `Bin` Add…Xor | `OpIAdd`/`OpFAdd`… chosen **by operand type** (LLVM shares codes; SPIR-V does not) | ✔ `llvm::emit_binary` (§2.1) |
| `Cast` Trunc/ZExt/SExt/FpToUi/FpToSi/UiToFp/SiToFp/Bitcast | `OpUConvert`/`OpSConvert`, `OpConvertFToU`… , `OpBitcast`; casts from and to i1 by select and test | ✔ `llvm::emit_cast` |
| `Cmp` float predicates 1–14, integer 32–41 | `OpFOrd*` / `OpFUnord*`, `OpIEqual`, `OpULessThan`…; ORD and UNO from `OpIsNan` (`OpOrdered` needs the Kernel capability) | ✔ `llvm::emit_compare`; `ONE` is avoided by the fork for an AMD D3D12 bug that need not carry over |
| `Select` | `OpSelect` | ✔ |
| `Extract` (from `{i32,i1}` results, `splitDouble`) | `OpCompositeExtract` | ✔ |
| `Phi` with later `set_phi` | `OpPhi`: ids allocated early, operands filled in when the block is finished | ✔ (demonstrated in `StructuredLoop` test) |
| `Gep(ty, ptr, idx)` | `OpAccessChain` / `OpPtrAccessChain` | ✔ |
| `Load` / `Store` | `OpLoad` / `OpStore` (+ `Aligned` for PSB) | ✔ |
| `AtomicRmw` Xchg…UMin | `OpAtomicExchange`, `OpAtomicIAdd`, … `OpAtomicUMin` | ✔ `llvm::atomic_rmw` |
| `CmpXchg` returning `{i32, i1}` | `OpAtomicCompareExchange` + `OpIEqual` for the flag | ✔ `llvm::emit_cmpxchg` |
| `Term::Br/CondBr/Ret` | `OpBranch` / `OpBranchConditional` / `OpReturn`, **after structurization (§1)** | blocked on §1 |
| Metadata (`md_*`, signatures, resource lists, entry flags) | Entry point, interface variables, execution modes, decorations | rewritten per S1/S7, not translated |

### 2.1 The op table (verified, 2026-12-09)

`libs/spirv-emit` `larpvk::spirv::llvm` (`llvm_ops.hpp`) maps LLVM's
bitcode codes to SPIR-V. The codes come from LLVM's own headers
(`LLVMBitCodes.h`, `InstrTypes.h`), so it covers the code space up to
LLVM's newer atomics, including what the fork does not emit (srem,
frem, fptrunc, fpext). Atomic nand and fsub have no SPIR-V form and
are left out; the fork emits neither. Integer types are passed as
unsigned (LLVM's are signless), and the table adds signed types where an
operation needs one. `larpvk_rig llvmops` (ctest `rig.llvmops`) builds one module
from the table. It runs 82 operations on each of 4,096 threads, with
NaNs, infinities, signed zeros and edge integers among the inputs, and
checks each result against LLVM's semantics computed on the CPU:
- integer binary operators 0–12;
- float add, sub, mul, div and rem;
- every compare predicate, 0–15 and 32–41, and i1 compares (eq, ne,
  ult, slt);
- i1 logic;
- the casts at 32 and 64 bits (i32, i64, f32, f64) and those from and
  to i1. Not run: 8- and 16-bit widths, and ptrtoint / inttoptr (mapped
  only);
- ten atomicrmw operations and a succeeding and a failing cmpxchg,
  checking both the old and the new value.

All match on the RTX 5070 (natively and under Wine) and on lavapipe,
with validation clean.

The helpers write through a small `Writer` interface (`llvm_ops.hpp`,
which includes no SPIR-V header). So the same code emits into our
`Module` (`llvm_ops_module.hpp`) or into dxil-spirv's per-block
`Operation`s (`tools/cfg-eval` `DxilWriter`), which is how the emitter
will feed the structurizer. That route is checked on the GPU through
809 structurized graphs (`docs/reports/structurizer-eval.md`, "Real values").

It found two things:
- **NVIDIA 620.85.02 computes `OpSRem` as an unsigned remainder**
  (`-7 % 3` gives 0, and every negative dividend with a positive divisor
  is wrong). `OpSDiv` is right. The rig shows the same on DXC's own
  SPIR-V for HLSL `int % int`, so the bug is the driver's, not ours;
  lavapipe is right on the same binaries. Tested: 32-bit, compute,
  operands loaded through buffer addresses. The table emits srem as
  `a - b * sdiv(a, b)`. This does not affect the fork: its `Bin` has no
  SRem code, and none of the 70 compiled replacement shaders contains
  `OpSRem`.
  Replacement shaders written later should not use `%` on signed
  integers on this driver.
- **`OpFRem` is imprecise** on both drivers (observed): results look
  like `x - y * trunc(x / y)`, so they can be one divisor off and lose
  low bits. The fork never emits frem. A translator that
  needs exact frem must build it from `OpFRem` plus a correction.

## 3. `dx.op` operations used → SPIR-V

Opcode = DXIL opcode. "Family" rows take sub-opcodes at run time
(`unary`, `binary`, `tertiary`, wave ops); only the literal ones show
here. The complete list needs a run of the fork's `#[cfg(test)] record()`
hook over the test corpus (W2).

Provenance of the rows:
- Every opcode number comes from the script, **except**
  `sampleCmp` (64) / `sampleCmpLevelZero` (65; `lower.rs` ~13683),
  `wavePrefixOp` (121; ~3509) and `waveAllTrue` (114; ~5839), which were
  checked by hand.
- Sub-opcode names in the family rows (Bfrev, FMad, …) are the **DXIL
  spec's** names for those numbers. **Now measured on the game (§3.1)**:
  the probe's census over every program the fork emits.

### 3.1 Census of the real game (2026-12-09)

The probe (`tools/game-probe`, `LARPVK_SKELETON_DUMP`) recorded every
program the fork's translator emits for the game, with `larp translate`
set as for this machine (`LARP_HOST_MAX_WAVE=32`, `LARP_HOST_NVIDIA=1`;
other hosts can lower differently): 26,242 programs, of
which 16,208 are distinct. These are all the `dx.op` opcodes they call
(an opcode is the sub-opcode for the family rows), with the number of
distinct programs using each. **Nothing else is called**, so this is
the complete list the SPIR-V side must cover for this game:

| Family | Opcodes used (DXIL name: programs) |
|---|---|
| I/O | 4 loadInput: 8,505; 5 storeOutput: 8,355; 137 attributeAtVertex: 86; 171 storeVertexOutput: 4,813; 168 setMeshOutputCounts, 169 emitIndices: 4,813 |
| unary | 6 FAbs: 12,637; 7 Saturate: 12,980; 12 Cos: 9,284; 13 Sin: 9,364; 21 Exp: 7,448; 22 Frc: 8,080; 23 Log: 7,301; 24 Sqrt: 10,872; 25 Rsqrt: 12,362; 26 Round_ne: 10,710; 27 Round_ni: 5,276; 28 Round_pi: 1,184; 29 Round_z: 10,449; 30 Bfrev: 6,723 |
| unaryBits | 31 Countbits: 6,105; 32 FirstbitLo: 4,164; 33 FirstbitHi: 145; 34 FirstbitSHi: 2 |
| binary | 35 FMax: 13,405; 36 FMin: 9,088; 39 UMax: 659; 40 UMin: 16,092 (the memory directory's clamp: 3.9 million calls). **No IMax/IMin** |
| tertiary | 46 FMad: 15,047 (6.3 million calls) |
| resources | 59 cbufferLoadLegacy: 16,094; 60 sample: 6,185; 61 sampleBias: 740; 62 sampleLevel: 9,217; 63 sampleGrad: 3,228; 65 sampleCmpLevelZero: 3,425 (**no sampleCmp, 64**); 66 textureLoad: 7,371; 67 textureStore: 2,254; 68 bufferLoad: 7,669; 69 bufferStore: 1,629; 72 getDimensions: 5,004; 73 textureGather: 3,567; 81 calculateLOD: 545 |
| memory | 139 rawBufferLoad: 16,088 (3.5 million calls); 140 rawBufferStore: 1,130; 78 atomicBinOp: 1,549; 79 atomicCompareExchange: 66 |
| handles | 216 annotateHandle, 217 createHandleFromBinding: 16,095; 218 createHandleFromHeap: 16,069 |
| compute | 80 barrier: 613; 94 groupId: 7,508; 95 threadIdInGroup: 1,400; 96 flattenedThreadIdInGroup: 5,897 |
| pixel | 82 discard: 4,991; 221 isHelperLane: 5,378 |
| wave | 111 waveGetLaneIndex: 3,098; 113 waveAnyTrue: 418; 114 waveAllTrue: 610; 116 waveActiveBallot: 2,859; 117 waveReadLaneAt: 2,710; 118 waveReadLaneFirst: 11,168; 119 waveActiveOp: 1,069; 120 waveActiveBit: 2,014; 121 wavePrefixOp: 62; 122 quadReadLaneAt: 5,666; 123 quadOp: 2,109 |
| other | 101 makeDouble, 102 splitDouble: 19; 131 legacyF16ToF32: 11,003 |
| ray query | 178, 179, 180, 182, 184, 191, 192, 194, 199, 200, 202, 203, 204, 207, 208, 209, 210, 214, 215: 7 programs at most |

The builder-level operations (`bitcode.rs` `Op`) in the same programs:
selects (13.9 M), bitcasts (10.0 M), integer and float arithmetic (all
LLVM binary codes the fork has), compares (all ten integer predicates, and
float OEQ, OGT, OGE, OLT, OLE, UGT, UGE, ULT, ULE, UNE, plus ORD in 7
programs: the op table builds ORD from OpIsNan; no ONE, UNO or UEQ),
3.6 M phis, and in a minority of programs workgroup `getelementptr`,
load and store (about 1,400 programs), `atomicrmw` (Xchg, Add, And, Or,
Max, UMax, UMin; 425 programs at most) and 2 `cmpxchg`.

| DXIL op (opcode) | Used in | SPIR-V | Depends on |
|---|---|---|---|
| loadInput (4), storeOutput (5), storeVertexOutput (171), storePrimitiveOutput (172), attributeAtVertex | shader.rs, lower.rs, rect.rs, host.rs | `OpLoad`/`OpStore` on `Input`/`Output` variables, per-primitive outputs (mesh), `PerVertexKHR` input (barycentric) | S7 interface spec |
| unary family (30 Bfrev, …), unaryBits (31 Countbits, 32 FirstbitLo, …) | lower.rs | `OpBitReverse`, `OpBitCount`, GLSL `FindILsb`/`FindUMsb`/`FindSMsb`, GLSL math | — |
| binary family (39 UMax, 40 UMin, …), tertiary (46 FMad, …) | lower.rs, opt.rs, perm.rs | GLSL `UMax`/`UMin`/`FMax`/`Fma`… ; **precise NaN rules differ between GLSL.std.450 FMax and the console's** | float_controls2 (S6) |
| cbufferLoadLegacy (59) | lower.rs, mod.rs | 16-byte loads through a PhysicalStorageBuffer pointer (root CBV address in push data) | S1, S5 |
| sample (60), sampleBias (61), sampleLevel (62), sampleGrad (63), sampleCmp (64), sampleCmpLevelZero (65) | lower.rs | `OpImageSample{Implicit,Explicit}Lod`, `…Dref…`, with `Bias`/`Lod`/`Grad`/`ConstOffset` | S1 (image + sampler from heaps) |
| textureLoad (66), textureStore (67) | lower.rs | `OpImageFetch` / `OpImageRead` / `OpImageWrite` | S1, S3 formats |
| bufferLoad (68) (typed buffer) | lower.rs | `OpImageFetch` on a texel buffer from the heap, or a raw load + format decode | S1 choice |
| getDimensions (72) | lower.rs | `OpImageQuerySize(Lod)`, `OpImageQueryLevels`; buffers: from the decoded V# | S1 |
| textureGather (73) | lower.rs | `OpImageGather` / `OpImageDrefGather` | S1 |
| atomicBinOp (78), atomicCompareExchange (79) | lower.rs, rayquery.rs | `OpAtomic*` on PSB pointers, or `OpImageTexelPointer` for images | S5 |
| barrier (80) | lower.rs | `OpControlBarrier` / `OpMemoryBarrier` with Vulkan memory model semantics | S6 |
| calculateLOD (81) | lower.rs | `OpImageQueryLod` | — |
| discard (82) | lower.rs, shader.rs | **`OpDemoteToHelperInvocation`**: killed lanes keep running for their quad (`structure.rs`, `live_quad_sources`) | — |
| isHelperLane (221) | lower.rs | `OpIsHelperInvocationEXT` | — |
| flattenedThreadIdInGroup (96) | lower.rs | `LocalInvocationIndex` builtin | — |
| emitStream (97), cutStream (98), primitiveID (108) | rect.rs (rect-list emulation) | `OpEmitVertex`, `OpEndPrimitive`, `PrimitiveId`; **or drop the geometry shader**: Vulkan has no rect lists either, so the same emulation applies; mesh shader is an option | S2 |
| makeDouble (101), splitDouble (102) | lower.rs | `OpBitcast` between `uvec2` and `double` | — |
| waveGetLaneIndex (111) | lower.rs | `SubgroupLocalInvocationId` | wave64 (S6) |
| waveAnyTrue (113), waveAllTrue (114), waveActiveBallot (116) | lower.rs | `OpGroupNonUniformAny/All/Ballot` | wave64 |
| waveReadLaneAt (117), waveReadLaneFirst (118) | lower.rs | `OpGroupNonUniformShuffle` / `BroadcastFirst` | wave64 |
| waveActiveOp (119), waveActiveBit (120), wavePrefixOp (121) | lower.rs | `OpGroupNonUniform{IAdd,…}` Reduce / ExclusiveScan, `BitwiseAnd/Or/Xor` | wave64 |
| quadReadLaneAt (122), quadOp (123) | lower.rs | `OpGroupNonUniformQuadBroadcast` / `QuadSwap` | — |
| legacyF16ToF32 (131) | lower.rs, intersect.rs | GLSL `UnpackHalf2x16` | — |
| rawBufferLoad (139), rawBufferStore (140) | lower.rs, opt.rs, rayquery.rs, intersect.rs, shader.rs | `OpLoad`/`OpStore` through **PhysicalStorageBuffer pointers at the console address** (S5 identity map): no buffer handles | S5 |
| setMeshOutputCounts (168), emitIndices (169) | lower.rs | `OpSetMeshOutputsEXT`, `PrimitiveTriangleIndicesEXT` | mesh |
| allocateRayQuery (178), rayQuery_TraceRayInline (179), _Proceed (180), _CommitNonOpaqueTriangleHit (182), _StateScalar (184, 191, 192, 199, 200, 209), _StateVector | rayquery.rs | `OpRayQueryInitializeKHR`, `OpRayQueryProceedKHR`, `OpRayQueryConfirmIntersectionKHR`, `OpRayQueryGet*KHR` (per state opcode) | ray query, AS from the console BVH (deferred) |
| annotateHandle (216), createHandleFromBinding (217), createHandleFromHeap (218) | shader.rs | **No equivalent needed**: with descriptor heaps a heap index becomes a direct heap access (`ResourceHeapEXT` + untyped pointers) | S1 |

## 3.2 The builder (`libs/emit`, 2026-12-09)

`larpvk::emit::Builder` mirrors `bitcode.rs`: types, constants,
globals, blocks, phis, the `Op` set and the three terminators. Its
`finish()` drops unreachable blocks, emits each block in reverse
postorder through the op table (§2.1), runs `single_latches`, then
structurizes and writes with dxil-spirv. `dx.op` calls are `opaque()`
for now: a value of the result type. `tools/skeleton-replay` rebuilds
every real program from the probe's skeleton dump with it. The result,
and what it does and does not show, is in `docs/status.md`.

Since added (verified on the GPU):
- `invocation_id`, `push_u64`, `load_address`/`store_address`: title
  memory by device address (`OpConvertUToPtr` to a
  `PhysicalStorageBuffer` pointer, aligned access), as S5 design A has it.
  `rawBufferLoad`/`Store` become these once the fork's address arithmetic
  is in front of them.
- `dx_op(opcode, …)` for the math rows of §3.1, each lowered exactly as
  dxil-spirv lowers the DXIL op (`opcodes/dxil/dxil_arithmetic.cpp`,
  `opcodes_dxil_builtins.cpp` at the pinned commit):

| dx.op | SPIR-V |
|---|---|
| FAbs 6, Cos 12, Sin 13, Exp 21, Frc 22, Log 23, Sqrt 24, Rsqrt 25 | GLSL.std.450 FAbs, Cos, Sin, **Exp2**, Fract, **Log2**, Sqrt, InverseSqrt |
| Saturate 7 | NClamp(x, 0, 1) (NaN → 0) |
| Round_ne/ni/pi/z 26-29 | RoundEven, Floor, Ceil, Trunc |
| Bfrev 30, Countbits 31 | `OpBitReverse`, `OpBitCount` |
| FirstbitLo 32 | FindILsb |
| FirstbitHi 33, FirstbitSHi 34 | 31 − FindUMsb / FindSMsb, −1 kept (DXIL counts from the top) |
| FMax 35, FMin 36 | NMax, NMin |
| UMax 39, UMin 40 | UMax, UMin |
| FMad 46 | Fma (dxil-spirv fuses; it says this matches NVIDIA) |
| MakeDouble 101, SplitDouble 102 | PackDouble2x32, UnpackDouble2x32 |
| LegacyF16ToF32 131 | UnpackHalf2x16, component 0 |
| threadId 93, groupId 94, threadIdInGroup 95 | `GlobalInvocationId`, `WorkgroupId`, `LocalInvocationId`, the constant component |
| flattenedThreadIdInGroup 96 | `LocalInvocationIndex` |
| cbufferLoadLegacy 59 on the user-data handle (b0, space 0: how the fork reads user data) | push data dwords row × 4 … + 3, the row clamped to the 36 dwords there are (S1 §3.3, B3) |
| cbufferLoadLegacy 59 on an i64 | row × 16 + the 64-bit device address; four aligned 32-bit loads through `PhysicalStorageBuffer` pointers |
| createHandleFromBinding 217, createHandleFromHeap 218, annotateHandle 216 | nothing: each use resolves its handle (no handle passes through a phi or select in the game) |
| rawBufferLoad 139, rawBufferStore 140 on a root view (217 of one SRV/UAV register in space 1: title root views and the layer's `t252`, `t253`, `t255`) | dwords at the view's 64-bit address in push data + byte, aligned `PhysicalStorageBuffer` access. Push data: user data (144 B) first, then one address per root view in order of first use, reported in `Result::root_views` (the contract's layout, docs/reports/replacement-shaders.md). The host pushes the exact address, so the fork's view bias dword (`USER_VIEW_BIAS`) is 0 |
| bufferLoad 68, bufferStore 69 on a heap typed view (216 kind 10 of 218) | the texel buffer descriptor at that slot (`UNIFORM_TEXEL_BUFFER` for an SRV, `STORAGE_TEXEL_BUFFER` for a UAV), `OpImageFetch` / `OpImageRead` / `OpImageWrite`, sampled type from the handle's component type (the fork's 0x409 float4, 0x105 and 0x405 uint); format `Unknown` (`StorageImage{Read,Write}WithoutFormat` for UAVs). NVIDIA bounds these itself (`rig dxtyped`) |
| textureLoad 66, textureStore 67 on a heap texture (kinds 1, 2, 4, 6, 7: 1D, 2D, 3D, 1D and 2D arrays) | the image descriptor at that slot: `OpImageFetch` with `Lod` for an SRV, `OpImageRead` / `OpImageWrite` for a UAV; sampled type from the component type, format `Unknown`; no offsets (the fork gives none). Reads outside give 0 on NVIDIA and lavapipe (`rig dxtexture`) |
| sampleLevel 62, sampleGrad 63, sampleCmpLevelZero 65, textureGather 73 (1D, 2D, 3D, cube, and their arrays) | the texture from the resource heap and the sampler from the sampler heap (`SamplerHeapEXT`, stride `ConstantSizeOfEXT` of a sampler) **or an immediate sampler**: `s<n>` space 0 (the fork's static samplers) becomes an `OpTypeSampler` variable at set 0, binding n, listed in `Result::static_samplers` for the pipeline to map to an embedded sampler (decided in `replacement-shaders.md`). `OpSampledImage`, explicit-LOD / Dref / gather forms; constant offsets as `ConstOffset`. `rig dxsample` checks point, linear, LOD, gradients, gather, offset and comparison sampling, heap and immediate samplers. Not yet: a non-constant `clamp` on sampleGrad (19 calls) |
| cbufferLoadLegacy 59 on a heap CBV (216 kind 13, the fork's `(13, 0x10000)`) | the `UNIFORM_BUFFER` descriptor at that slot (`vktranslate::cbv`) through `OpBufferPointerEXT`, a 4096-row block (D3D12's 64 KiB), the row clamped to it. NVIDIA bounds heap uniform buffers (rows past the view read 0; `rig dxcbv`), unlike heap storage buffers, so no guard |
| barrier 80 | as dxil-spirv: `OpControlBarrier` at group scope when the threads sync (flag 1), else `OpMemoryBarrier`; memory scope device for a global UAV fence (2), group otherwise; uniform+image memory for UAV fences (2, 4), workgroup memory for 8; acquire-release. `rig dxbarrier`: 0 wrong of 16,384 with barriers, 16,378 wrong without |
| atomicBinOp 78, atomicCompareExchange 79 (32-bit) | device scope, relaxed. Heap raw view: on the word through the untyped access chain, **in its own guarded block** with a phi of the old value and 0 (NVIDIA lets out-of-range atomics land in range, as it does stores: without the guard `rig dxatomic` sees 256 stray adds). Root view: on its push address. Storage texture (int/uint): `OpUntypedImageTexelPointerEXT` into the heap descriptor, image format `R32ui`/`R32i`, or `R64ui`/`R64i` for 64-bit textures (`Int64ImageEXT`, `SPV_EXT_shader_image_int64`; device feature `shaderImageInt64Atomics`, which the RTX 5070 and lavapipe have). A signed image's atomic is on its signed type, with bitcasts. `rig dxatomic64` |
| getDimensions 72 | textures: `OpImageQuerySizeLod` + `OpImageQueryLevels` (UAVs `OpImageQuerySize`); typed buffers: their elements; heap raw buffers: bytes from the array length |
| wave and quad ops 110–123 (i32, f32, f64 values) | subgroup operations at subgroup scope, as dxil-spirv lowers them: `Elect`, `SubgroupLocalInvocationId`, `SubgroupSize`, `Any`/`All`/`AllEqual`, `Ballot` (4 words), `Shuffle`, `BroadcastFirst`, arithmetic reduce and exclusive scan (signed or unsigned min/max as the sign operand says), bitwise reduce, `QuadBroadcast`, `QuadSwap`. `rig dxwave` checks all 20 results against a host model of each subgroup at size 32 (RTX 5070) and 8 (lavapipe). Wave size: the fork already gives programs that need console lanes `WaveSize(32)` on this host (pairing 64-lane waves, `emit/alike.rs`, `own_bits.rs`); the RTX 5070 only runs 32, so nothing more is needed here. On other hardware a pipeline would set `requiredSubgroupSize` |
| rawBufferLoad 139, rawBufferStore 140 on a heap raw view (216 kind 11 of 218) | the storage buffer descriptor at that slot of the resource heap (`ResourceHeapEXT`, `OpBufferPointerEXT`), dwords at byte / 4 per mask bit (S1 B2: B-heap). Bounds by the view's length (`OpUntypedArrayLengthKHR`): loads give 0 past it, each stored dword is in its own guarded block (NVIDIA does not bound these, S1 §3.2). `NonUniform` from 218's third operand |

  `dx_op_accepts` says which types each has an exact form for (scalar
  32-bit; the double pair for 101/102); `finish()` refuses others rather
  than lowering them wrong. Every call of these opcodes in the game's
  programs has one of those types: none fell back to `opaque` in the
  replay. `rig dxmath` checks the math against the D3D rules (29,696
  cases) and `rig dxinputs` the inputs and constant buffer rows (512
  threads), on the GPU.

  Where each resource access gets its handle (`REPLAY_PROVENANCE`) is in
  S1 §3.2. What is left, by programs that use it (`REPLAY_OPAQUE`):
  waveReadLaneFirst (118:
  11,168), sampleLevel (62: 9,217), loadInput/storeOutput (4, 5: about
  8,000), bufferLoad (68), textureLoad (66), sample (60), quadReadLaneAt
  (122), isHelperLane (221), getDimensions (72), discard (82), the mesh
  outputs (168, 169, 171), then the rest of §3.1 (all under 4,000
  programs); and cbufferLoadLegacy on constant buffers from
  the heap (59: 1,598). Every rawBufferLoad/Store in the game now has a
  form.

## 4. What is not in the emitter but must exist

- **Sampler and image handles from raw console descriptors.** Today
  `heap_handle` hands out an index into the host heap. Under S1 the index
  maps to the same slot of the Vulkan heap.
- **Push data** for root arguments (S1).
- **Execution modes**: local size, `DerivativeGroupQuadsKHR` for compute
  derivatives, `RequiredSubgroupSize`, which is pipeline state, not
  SPIR-V, set by S7.

## 5. Next steps

1. ~~Size the extraction of dxil-spirv's structurizer~~ done
   (`docs/reports/structurizer-eval.md`). Next: vendor it with `SPIRVModule`, and
   run the fork's own CFGs through `tools/cfg-eval`.
2. ~~Op translation tables~~ done (§2.1), `CmpXchg` included.
3. Instrument the fork's `record()` over its tests for the run-time
   sub-opcodes of the family rows.

## Appendix: extraction script

```python
import re, glob, collections
c = collections.defaultdict(set)
for f in glob.glob('**/*.rs', recursive=True):   # in crates/larp-shader/src
    if 'test' in f: continue
    s = open(f).read()
    for m in re.finditer(r'\(\s*"([a-zA-Z_]+)(\.[a-z0-9]+)?"\s*,\s*([0-9]+)\s*\)', s):
        c[(m.group(1), int(m.group(3)))].add(f)
    for m in re.finditer(r'\.op\(\s*[^,]+,\s*(?:&?format!\(\s*)?"([a-zA-Z_]+)[^"]*"\s*,\s*[^,]+,\s*[^,]+,\s*([0-9]+)', s, re.S):
        c[(m.group(1), int(m.group(2)))].add(f)
```
