# S6: Shader semantics in SPIR-V

Status: **draft** (2026-12-10). Conventions as in [README](README.md):
each row says what the console does, what we do in Vulkan, the evidence,
and a status (`verified`, `assumed`, `open`).

## 0. Two layers

The fork lifts each program's GFX10 machine code to its own IR, lowers
it, and emits DXIL. Our emitter starts from what the fork emits (the
probe's skeleton, `libs/emit`), not from GFX10 code. So this spec has
two layers:

- **What the fork's lowering resolves before DXIL.** We inherit it as
  it is. Each row cites where the fork does it, as evidence only. The
  rows matter because they fix what the DXIL may assume about the host
  (wave size, NaN rules).
- **What the DXIL still means, and our SPIR-V must keep.** This is our
  part.

The whole corpus (26,242 programs, 16,208 distinct; worklist §3.1) was
translated with `LARP_HOST_MAX_WAVE=32` and `LARP_HOST_NVIDIA=1`, and
with `LARP_HOST_FLOAT` unset. Everything below assumes those settings.
Another host (an AMD card with wave64) would need the programs
translated again, and some rows would change.

## 1. Wave size

| | |
|---|---|
| Console | Programs run as wave64 or wave32 (GFX10). |
| Fork | `host_uses_wave32()` (`emit/lower.rs`, set by `LARP_HOST_MAX_WAVE=32`). A wave64 compute program whose cross-lane code stays inside 32-lane halves runs as host waves of 32, with threads relabelled so each host wave is one console half. DPP rows, `ds_swizzle`, `v_permlane16/x16` and `ds_bpermute` stay inside halves. One that crosses halves (`v_mbcnt`, `v_readlane`, `v_writelane`, `ds_permute`, masks used as numbers), or that shares LDS within the wave without barriers, runs as two host waves. They exchange through LDS with group barriers, and `emit/alike.rs` proves which values every lane holds alike, so those need no exchange. `emit/own_bits.rs` covers the scalarised light loops (a wave OR that only steers a loop over each lane's own bits). |
| Vulkan | The programs assume a subgroup of 32 lanes. The RTX 5070 has only 32 (subgroup size control: min 32, max 32; `docs/hardware`). Elsewhere the pipeline must ask for 32 (`requiredSubgroupSize`, Vulkan 1.3), on every stage that uses wave operations (sample of 600 modules: compute, mesh, vertex and pixel all do). |
| Evidence | `rig dxwave`: 20 results per thread against a host model, right at subgroup size 32 (RTX 5070) and 8 (lavapipe). Game cases: 40 compute programs and the mesh and pixel draws in `tools/game-case`. |
| Status | **verified** on the RTX 5070. **open** elsewhere: lavapipe's 8 passes `dxwave` only because that test models the size; the game's programs are lowered for exactly 32. |

## 2. EXEC masks, whole-wave code, reconvergence

| | |
|---|---|
| Console | Each lane runs under the EXEC mask. The compiler writes wave reductions and prefix sums as whole-wave sections: save EXEC, run in every lane including inactive ones, then restore. |
| Fork | Structurisation turns EXEC into structured control flow. Whole-wave sections are simulated on the console's lanes and lowered to DXIL wave reductions and prefixes over the **active** lanes (`emit/wave.rs`, decision 0003). No instruction sequence is matched. |
| Vulkan | DXIL wave operations become `OpGroupNonUniform*` at subgroup scope (worklist §3.2). They are right only if the lanes the fork expects are active at each one. Without `MaximallyReconvergesKHR`, the spec does not say which invocations are active after divergent control flow, and in pixel programs helper invocations "may be considered inactive" for group operations other than quad and derivative ones ("Helper Invocations"). Since 2026-12-10 the builder declares `SPV_KHR_maximal_reconvergence` + `MaximallyReconvergesKHR` on every module with wave or quad operations (dx.op 110–123). |
| Evidence | `Builder.WaveOpsDeclareMaximalReconvergence` (unit test + `spirv-val`); `rig dxreconverge`: divergent branch and divergent loop reconvergence (0/1,536 wrong on RTX 5070 and lavapipe) and pixel `discard` helper lanes in non-quad `waveActiveOp` (0/64 wrong on RTX 5070, validation clean; mutation checks fail on both; lavapipe CPU rasterizer drops demoted helpers despite the mode). 500 sampled real game modules (366 declaring the mode): 0 `spirv-val` failures; full 16,208-module driver compile pending. |
| Status | **verified** on the RTX 5070 (and compute on lavapipe); full corpus driver re-compile pending. |

## 3. Scalar registers and uniform values

| | |
|---|---|
| Console | SGPRs exist once per wave, and branches on SCC go one way for the whole wave. |
| Fork | Structurisation gives every lane its own copy of the scalar registers. `alike.rs` keeps wave64-as-two-waves exact. |
| Vulkan | Nothing to do for values. A resource index that may differ between lanes must be decorated `NonUniform`. The builder takes that from `createHandleFromHeap`'s flag. |
| Evidence | A swap of that flag with the sampler flag was found and fixed (status, "Bounds on those views"); `ShaderNonUniform` appears in 84 of 600 sampled modules. |
| Status | **verified** (handle flags); the uniformity itself is the fork's. |

## 4. LDS, barriers, atomics

| | |
|---|---|
| Console | LDS shared by the group; within one wave it needs no barriers. |
| Fork | LDS becomes DXIL group-shared memory. When a console wave is split into two host waves, a group barrier goes before every LDS access that every thread reaches (§1). LDS float min and max are compare-exchange loops that write what RDNA2 writes, NaN and −0 cases included (`lds_float_min_max`). Denormals there compare as kept; the console's MODE register is not modelled. |
| Vulkan | `Workgroup` storage. `barrier` (80) → `OpControlBarrier` or `OpMemoryBarrier`, as dxil-spirv does. Atomics: device scope, relaxed (worklist §3.2). |
| Evidence | `rig dxbarrier`, `rig dxatomic`, `rig llvmops` (atomics and cmpxchg, 4,096 threads); compute game cases. |
| Status | **verified** |

## 5. Cross-lane permutes

| | |
|---|---|
| Console | DPP, `ds_swizzle`, `v_permlane*`, `ds_(b)permute`, `v_readlane`, `v_readfirstlane`. |
| Fork | These become `waveReadLaneAt` (117, 2,710 programs), `waveReadLaneFirst` (118, 11,168), and quad reads in pixel programs. |
| Vulkan | `OpGroupNonUniformShuffle`, `BroadcastFirst`, `QuadBroadcast`, `QuadSwap`. |
| Evidence | `rig dxwave` and `rig dxquad`, each with mutations that fail. |
| Status | **verified** |

## 6. Floating point

### 6.1 Contraction

| | |
|---|---|
| Console / fork | The fork writes float add, sub, mul, div and rem without fast-math flags, so they must not fuse. `FMad` (46, 15,047 programs) is a separate operation. |
| Vulkan | Every such operation is decorated `NoContraction` (`llvm_ops` `emit_binary`). Without the decoration Vulkan assumes `AllowContract` ("Precision and Operation of SPIR-V Instructions"). `FMad` → GLSL `Fma`, as dxil-spirv does. |
| Evidence | Game program `052a2316…` (a colour lookup table, 717 FMads) differed by 1 ulp in up to 19 texels per execution before the decoration. With it, 30 of 30 match bit for bit. 571 of 600 sampled modules carry the decoration. |
| Status | **verified** on the RTX 5070. `FMad` as `Fma` matches there; a GPU that does not fuse `Fma` would differ. |

### 6.2 NaN, infinity, signed zero

| | |
|---|---|
| Console / fork | The fork reproduces the console's results in plain arithmetic: `v_med3_f32`'s NaN rule (the minimum of the three), `v_mul_legacy_f32` (0 × anything = +0), a `frc` that never reaches 1.0, f32→f16 conversion done on the bits, and LDS min and max (§4). `LARP_HOST_FLOAT` would swap some of these for NVIDIA shortcuts; it is off for the corpus. DXIL `FMax`/`FMin` return the number when one input is NaN. |
| Vulkan | `FMax`/`FMin` → `NMax`/`NMin`, `Saturate` → `NClamp` (worklist §3.2). **But:** without the `SignedZeroInfNanPreserve` execution mode for 32-bit floats, the spec lets the driver assume `NotNaN`, `NotInf` and `NSZ` for every float operation ("Precision and Operation of SPIR-V Instructions"). Then a NaN test or `NMax`'s NaN handling may be optimised out. Our modules declare no float-control mode (none of 600 sampled). The RTX 5070 supports the mode for fp32 (`shaderSignedZeroInfNanPreserveFloat32 1`). |
| Evidence | `rig dxmath`: 29,696 cases against the D3D rules, with signed zeros, infinities and NaN among the inputs, pass on the RTX 5070 today. That shows the driver's current behaviour, not a guarantee. |
| Status | **open, fix written.** Since 2026-12-10 the builder declares `SignedZeroInfNanPreserve 32` on every module (with `SPV_KHR_float_controls`). Checked so far: a unit test, and 239 replayed game programs that pass `spirv-val`. Still to do: rerun `dxmath` and the game cases on the GPU (the driver was wedged that night). 16 and 64 bits are not declared yet (f64 is in 3 programs; device support not recorded). |

### 6.3 Denormals

| | |
|---|---|
| Console | The MODE register chooses whether f32 denormals flush. |
| Fork | MODE is not modelled; the code assumes denormals are kept where it says anything (`lower.rs`, the LDS min/max and f16 notes). |
| Vulkan | With neither `DenormPreserve` nor `DenormFlushToZero`, denormal inputs and intermediates "may be flushed to zero" (spec, same section). The RTX 5070 supports **neither** mode for fp32 (`shaderDenormPreserveFloat32 0`, `shaderDenormFlushToZeroFloat32 0`), so the module cannot choose; the hardware's fixed behaviour applies. |
| Evidence | `rig dxmath` on the RTX 5070 (2026-12-10) counts, where keeping and flushing give different results, which one the device produced. **Arithmetic flushes:** `Fma` 21 of 21 flushed, `Saturate` (`NClamp`) 1 of 1 flushed. Operations that only move bits keep: `FAbs` 2 of 2, `Round_ni` and `Round_pi` 1 each. `Frc` 1 kept, 1 flushed. The samples are small (two denormal inputs, ±1e-40), but every arithmetic case flushed. |
| Status | **measured, not matched.** The RTX 5070 flushes fp32 denormals in arithmetic and cannot be told otherwise. The console keeps them unless MODE says flush, and the fork does not model MODE. So a game result that depends on a denormal can differ. None of the matching game cases has shown it. If one does, the fix would be emulation in the fork's lowering, not a Vulkan mode. |

### 6.4 Rounding and 16-bit values

| | |
|---|---|
| Fork | f32→f16 conversions are done on the bits, with the rounding the console uses (`f16_bits`). Typed accesses that move 16-bit halves go through unsigned views, and the host is told which descriptors to show as their unsigned twins (`emit/halves.rs`, `HostShader::half_views`). `legacyF16ToF32` (131) widens halves and the packed small floats exactly. |
| Vulkan | Round to nearest even is the default. `legacyF16ToF32` → `UnpackHalf2x16`. The unsigned-twin views are view creation (S1, S3), not shader code. |
| Evidence | `rig dxmath` (conversions). |
| Status | **verified** for the conversions; **assumed** for the half views (not yet in a game case). |

## 7. Derivatives, helper lanes, discard

| | |
|---|---|
| Console | Pixel quads; derivatives come from the quad. |
| Fork | No DXIL derivative operations reach us (none in the census): explicit derivatives are quad reads, and implicit ones come through `sample` (60), `sampleBias` (61) and `calculateLOD` (81). `discard` keeps killed lanes running for their quad (`structure.rs`, `live_quad_sources`). |
| Vulkan | `discard` → `OpDemoteToHelperInvocation`, `isHelperLane` → `OpIsHelperInvocationEXT`. Helper invocations are launched to fill quads for quad and derivative operations ("Helper Invocations"). Implicit derivatives use the primitive's derivative group unless `QuadDerivativesKHR` is declared ("Derivative Operations"). Compute derivatives (`DerivativeGroupQuadsKHR`) are not needed: no compute module in the 600 sampled uses implicit sampling or quad operations. |
| Evidence | `rig dxio` (discard of half the pixels: 0 wrong, 128 wrong without it); `rig dxquad`; `rig dxlod`; pixel game cases. |
| Status | **verified** for the tested shapes. A wave (not quad) operation that must see helper lanes is covered by §2's open item. |

## 8. Loops the fork bounds

The fork stops a loop whose end depends on data after `LOOP_LIMIT`
(2^20) passes (`emit/lower.rs`). Loops that count to a constant are
exempt (`emit/counted.rs`). This deliberately differs from the console,
and we inherit it as part of the program. Nothing to do in SPIR-V.
**Status:** recorded only.

## 9. Ray query and mesh output

| Item | Vulkan | Evidence | Status |
|---|---|---|---|
| Inline ray queries (`emit/rayquery.rs`; 7 programs at most) | `SPV_KHR_ray_query`; the structure address converted with `OpConvertUToAccelerationStructureKHR` | `rig dxrayquery`: 62 hits, every field right on the RTX 5070 and lavapipe; 62 wrong without the commit | **verified** |
| Mesh outputs (4,813 programs) | `SPV_EXT_mesh_shader`: `OpSetMeshOutputsEXT`, `PrimitiveTriangleIndicesEXT`, per-vertex and per-primitive outputs | `rig dxmesh`; the game's shadow-map draw, 150 of 150 bit for bit (`tools/game-case`) | **verified** |

## 10. Open items, in order

1. `SignedZeroInfNanPreserve 32` (§6.2): written; `dxmath` passes with
   it (29,696 cases, 0 wrong, validation on); all 16,208 game modules
   compile with it on the RTX 5070; the game cases replay as before
   (status, 2026-12-10). **Verified.**
2. `MaximallyReconvergesKHR` on modules with wave operations (§2): written, GPU-tested (`rig dxreconverge`, RTX 5070 validation clean + compute on lavapipe), and corpus-verified: all **16,208 / 16,208** real game modules (`2,834` compute, `4,813` mesh, `7,342` pixel, `1,219` vertex) lowered, passed `spirv-val`, and compiled as pipelines on the RTX 5070 (`rig --validate gamecompile`, 12 threads, 0 failed, 0 validation messages, 2026-12-11). **Verified.**
3. ~~Measure fp32 denormals on the RTX 5070~~ done: arithmetic flushes (§6.3).
4. For hosts other than the RTX 5070: `requiredSubgroupSize = 32` (§1),
   and whether `Fma` fuses (§6.1).
