# S8: Stage interfaces (draft, 2026-12-09)

How the fork's vertex, mesh and pixel programs pass values to each other
and to fixed-function stages, and how they will under Vulkan. Compute
programs have no stage interface.

The figures come from the whole game: all 26,242 programs the fork
translates (`larp translate`), with their signatures recorded by the
probe's `LARPVK_SIG_DUMP` (`tools/game-probe`). The dump is game-derived
and stays outside the repository.

## 1. What the game has

| Stage | Programs | Most varying elements in one program | Highest row + 1 |
|---|---|---|---|
| Pixel | 12,067 | 23 inputs | 22 inputs, 6 outputs |
| Mesh | 8,765 | 21 outputs | 21 |
| Vertex | 2,192 | 11 inputs, 23 outputs | 13 in, 22 out |
| Compute | 3,218 | none | none |

- **37 semantics link stages** (`TEXCOORD0`–`24`, `COLOR0`–`3`,
  `NORMAL0`–`2`, `TANGENT0`–`1`, `POSITION0`–`1`, `INSTANCEID0`).
  Every pixel input semantic is written by some vertex or mesh program.
- **A semantic has no fixed place.** 33 of the 37 sit on more than one
  row across programs, and 32 have more than one shape (start column,
  width, type). D3D12 links stages by semantic name, not by position, and
  the fork relies on that.
- Pixel interpolation: linear (78,859 elements) or constant (6,725).
- System values:

| System value | Where | Count | Vulkan |
|---|---|---|---|
| `SV_Target`n | pixel out | 29,232 | output `Location` n |
| `SV_Position` | pixel in / mesh, vertex out | 11,288 / 10,957 | `FragCoord` / `Position` |
| `SV_Barycentrics` | pixel in | 3,790 | `BaryCoordKHR` (`VK_KHR_fragment_shader_barycentric`, present on the RTX 5070) |
| `SV_InstanceID`, `SV_VertexID` | vertex in | 2,128, 1,926 | `InstanceIndex − BaseInstance`, `VertexIndex − BaseVertex` (D3D12's ids start at 0) |
| `SV_IsFrontFace` | pixel in | 1,973 | `FrontFacing` |
| `SV_ClipDistance`, `SV_CullDistance` | mesh/vertex out, pixel in | 1,800 / 31 | `ClipDistance` / `CullDistance` arrays (8 combined on the 5070) |
| `SV_Depth`, `SV_DepthLessEqual`, `SV_DepthGreaterEqual` | pixel out | 1,155, 12, 3 | `FragDepth` with `DepthReplacing` and `DepthLess` / `DepthGreater` |

## 2. Linking: decided

Vulkan links stages by `Location` (and `Component`), not by name. The
RTX 5070 allows 128 components, which is 32 locations, at each boundary.

- **Not one location per semantic.** 37 semantics would need 37
  locations, more than 32.
- **Decided: `Location` = the element's row, `Component` = its start
  column.** Rows are at most 22, so this fits. A semantic sits on
  different rows in different programs, but the programs that are drawn
  together agree: all 782 distinct pixel input layouts in the game have
  a vertex or mesh program whose outputs put every one of those
  semantics at the same row and column, and none matches a producer
  only by semantic. (This checks that a matching producer exists, not
  the pairs the game actually draws; the host can check the pair at
  pipeline creation.)
- **Fallback: patch the consumer.** If a pair disagrees, the host
  rewrites the pixel program's input `Location` and `Component`
  decorations to the producer's element with the same semantic
  (`Builder::relocate`, from the builder's `Result::varyings`). It needs
  no new compile; the patched copy is cached per pair. A pixel input no
  producer writes reads undefined values, as in D3D12.

- Interpolation: `Flat` for constant inputs (and every integer input,
  which Vulkan requires), nothing for linear. The
  centroid and sample modes do not occur.

## 3. What the builder provides

Done (2026-12-09), for vertex and pixel programs:

- `loadInput` (4) and `storeOutput` (5) on Input and Output variables,
  one per element, and the system values in §1 except barycentrics and
  clip/cull distances.
- `Result::varyings` (each varying's semantic, index, variable,
  location and component) and `Builder::relocate` (the §2 fallback),
  which rewrites a variable's `Location` and `Component` in the
  finished module. Every
  varying gets a `Component` decoration, even column 0, so relocation
  can move it anywhere.
- Pixel: `discard` (82) as `OpDemoteToHelperInvocation` (conditional
  through dxil-spirv's helper function), so derivatives in the quad
  stay defined; `IsHelperLane` (221) as `OpIsHelperInvocationEXT`;
  implicit-LOD `sample` (60) and `sampleBias` (61); `calculateLOD` (81)
  as `OpImageQueryLod`. A variable LOD clamp on 60, 61 and 63 becomes
  `MinLod`.
- Integer built-in inputs in pixel programs (the wave lane index) are
  `Flat`, as Vulkan requires.

Checked: `rig dxio` draws with a vertex and a pixel program that place
the same semantics differently: 0 of 256 pixels wrong once relocated,
on the RTX 5070 and lavapipe, and all 256 wrong without. A second
draw discards the left half and writes `IsHelperLane`: 0 wrong, and
128 wrong without the discard.

Mesh programs (done the same day): all 8,765 have 128 threads, at
most 128 vertices and 128 triangles, and no per-primitive outputs (the
probe's dump records this). `setMeshOutputCounts` (168) is
`OpSetMeshOutputsEXT`, `emitIndices` (169) a store to
`PrimitiveTriangleIndicesEXT`, `storeVertexOutput` (171) a store into
per-vertex output arrays (`Builder::set_mesh` gives the limits).
`SV_ClipDistance` (mesh and vertex outputs, pixel inputs) is one
`ClipDistance` array for all the elements, in index order. `rig
dxmesh`: a 128-thread mesh program draws a clipped full-screen triangle
with a relocated varying: 0 of 256 pixels wrong on the RTX 5070 and
lavapipe; without the clip distance, the 64 clipped pixels are wrong.

Barycentrics (done the same day): `SV_Barycentrics` is `BaryCoordKHR`
(or `BaryCoordNoPerspKHR` for noperspective); a varying read with
`attributeAtVertex` (137) is declared `PerVertexKHR`, an array of the
triangle's three vertices' values, which Vulkan does not interpolate
(the builder refuses a program that reads one input both ways). The
third draw of `rig dxio` reads a per-vertex value and the barycentrics:
0 of 256 pixels wrong on the RTX 5070 (lavapipe has no barycentrics).

Cull distances: `rig dxcull` culls a triangle whose vertices all have
SV_CullDistance -1 (0 of 256 pixels wrong on the RTX 5070 and lavapipe;
with +1 the triangle is drawn and 64 are wrong). Quad operations in a
pixel program (7,905 game lines use them): `rig dxquad` reads across x,
across y, the diagonal and lane 3 of each quad, right on both drivers.
Depth: `rig dxdepth` draws three times over one D32 target. A program
made with the early-depth flag, behind an occluder, never runs (its
counter stays 0; without the flag it runs 64 times), and a program
writing `SV_DepthLessEqual` 0.25 from z 0.9 passes the test and leaves
0.25 (without the write, every pixel is wrong). Right on the RTX 5070
and lavapipe. Every stage-interface path the game uses now has a GPU
test except barycentrics on lavapipe (it has none).
Nothing in the game's stage interfaces is left unlowered.

**Implicit LOD on the GPU.** `rig dxlod` draws 8x8 pixels from a 32x32
texture whose six mips hold their own index, at 4 and 128 texels a
pixel: `sample` (60), `sampleBias` (61), `calculateLOD` (81, clamped
and not) and a variable clamp (MinLod) are right on all 64 pixels on
the RTX 5070 and lavapipe; without the clamp, 32 are wrong. MinLod
needs the core feature `shaderResourceMinLod` (the game-wide compile
below found the rig had not enabled it).

**Pixel flags.** The fork's ShaderFlags reach the builder on the
signature line (`f<hex>`, `Builder::set_shader_flags`):
- bit 3, ForceEarlyDepthStencil (the console's `DB_SHADER_CONTROL`
  DEPTH_BEFORE_SHADER, `lower.rs` `early_depth`): `EarlyFragmentTests`;
- rasterizer-ordered views come in the handles already (annotateHandle
  props0 bit 13, set by the fork for the programs its `ordered_views`
  rule lists): the program gets `PixelInterlockOrderedEXT`, with
  `OpBeginInvocationInterlockEXT` at the entry and
  `OpEndInvocationInterlockEXT` in one exit block every return goes
  through. That orders the whole program rather than only its view
  accesses (dxil-spirv's finer placement), which costs overlap but is
  always right. Unit tests check one begin, one end, a valid module.

## 4. Open

1. (Closed 2026-12-09.) Vertex attributes: the title creates its
   graphics pipelines with ordinary D3D12 input layouts
   (`D3D12_INPUT_ELEMENT_DESC`, read by the fork in
   `larp-gpu/src/pipeline/host.rs`, console formats converted), and its
   vertex programs read them with `loadInput` (POSITION in 787 of the
   game's distinct vertex signatures, COLOR 576, TEXCOORD 359, NORMAL
   37). `vktranslate::vertex_input` turns a layout and the program's
   inputs into Vulkan bindings (binding = input slot), attributes
   (Location from the builder; `D3D12_APPEND_ALIGNED_ELEMENT` resolved per
   slot, unread elements counted) and divisors; strides are dynamic
   (`VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE`), since the title gives
   them when it binds its buffers. Unit tests; `rig dxvertex` draws
   through such a layout with an unread element between the read ones,
   right on the RTX 5070 and lavapipe (without that element in the
   layout, every pixel is wrong).
2. `INSTANCEID0` as a plain varying (written by vertex and mesh
   programs): it is linked like any other semantic.
3. (Closed: the GPU check of the patching is `rig dxio`.)
4. (Closed 2026-12-10.) Dual-source blending: the title draws with D3D12
   `SRC1_COLOR` / `SRC1_ALPHA` (2,446 draws across 17 frames, e.g.
   `b3756505…`). In DXIL the pixel shader writes `SV_Target0` (`Location 0`)
   and `SV_Target1` (`Location 1`) without declaring dual-source at shader
   compile time; Vulkan requires `Location 0, Index 0` and `Location 0,
   Index 1`. `Builder::patch_dual_source_blend` rewrites a finished pixel
   module in place when `vktranslate::blend_state` sets
   `needs_dual_source` (`Builder.DualSourceBlendPatch` unit test; GPU-verified
   in `rig dxdualblend` on RTX 5070 and lavapipe, negative control fails 64/64).
