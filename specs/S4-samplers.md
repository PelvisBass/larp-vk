# S4. Samplers → `VkSamplerCreateInfo`

**Console:** samplers come in two forms:
1. **Heap samplers**, created into sampler heap slots in one of two
   forms:
   - `D3D12_SAMPLER_DESC` (13 dwords, `CreateSampler`);
   - the console's own 27-dword description (`CreateSamplerX`, device
     method 0x1e8). This is the hardware's fields spelled out: XY, mip
     and Z filters and filter mode in the hardware's encodings, D3D12
     address modes and comparison function, and LODs, bias and border
     colour as floats. The layout is known only from the fork
     (`larp-gpu/src/sampler.rs`, `console`), and the translator carries
     its provenance note.
2. **Immediate samplers**: the GPU's four sampler words
   (`SQ_IMG_SAMP_WORD0-3`) as constants in shader code. Heap slots hold
   the layer's records (S1 §1), but these words are real hardware words.

**Vulkan:** `larpvk::translate::sampler_from_d3d12`,
`sampler_from_console` and `sampler_from_words` (`libs/vktranslate`) give a `VkSamplerCreateInfo`,
the reduction mode, the comparison op, and the custom border colour.
That `VkSamplerCreateInfo` is what `vkWriteSamplerDescriptorsEXT` takes,
so heap samplers and embedded samplers use the same result.

**Evidence:**
- **Sources.**
  - Field positions and `SQ_TEX_*` values: Mesa's register database
    (`src/amd/registers/gfx10-rsrc.json`, `gfx9.json`; MIT).
  - The 4.8 and 5.8 fixed-point LOD scales: Mesa's `ac_descriptors.c`.
  - D3D12 encodings: the Windows SDK's `d3d12.h`.
  - The fork's decoder (`larp-shader/src/emit/sampler.rs`) was read. Its
    notes are the source for the log2 anisotropy ratio and for "the
    instruction compares, not the sampler". Its code was not copied.
- **Unit tests:** `vktranslate_tests` `Sampler*`.
- **`larpvk_rig samplers`:** 20,000 random sets each of hardware words,
  D3D12 descriptions and console descriptions, written through `vkWriteSamplerDescriptorsEXT` with
  validation on. Clean on the RTX 5070 and lavapipe, and in ctest.

**Status:** `verified` that every result is valid Vulkan. Sampling
results compared with the console: `open`, since no console is
available.

## Mapping of the hardware words

| Field | Vulkan | Exact? |
|---|---|---|
| CLAMP_X/Y/Z: wrap, mirror, clamp to last texel, mirror once | `REPEAT`, `MIRRORED_REPEAT`, `CLAMP_TO_EDGE`, `MIRROR_CLAMP_TO_EDGE` | yes |
| CLAMP_BORDER | `CLAMP_TO_BORDER` | yes |
| CLAMP_HALF_BORDER, MIRROR_ONCE_HALF_BORDER, MIRROR_ONCE_BORDER | `CLAMP_TO_EDGE`, `MIRROR_CLAMP_TO_EDGE`, `MIRROR_CLAMP_TO_EDGE` | **no** |
| XY_MAG/MIN_FILTER: point, bilinear, aniso point, aniso bilinear | `NEAREST`/`LINEAR`, plus anisotropy at 2^MAX_ANISO_RATIO when ratio > 0 | yes |
| Z_FILTER | Vulkan filters every axis alike; inexact when it differs from the XY minification filter | partly |
| MIP_FILTER none | base level only: `minLod` 0, `maxLod` 0.25, nearest mips (the Vulkan spec's suggested form) | yes |
| MIP_FILTER point, linear, point-aniso-adjust | `NEAREST`, `LINEAR`, `NEAREST` | yes |
| MIN_LOD, MAX_LOD (unsigned 4.8), LOD_BIAS (signed 5.8) | `minLod`, `maxLod`, `mipLodBias` | the bias is clamped to `maxSamplerLodBias` (15 on the RTX 5070; the field reaches 32) |
| DEPTH_COMPARE_FUNC | `compare`: the instruction decides whether to compare, so `compareEnable` is set per use | yes |
| FILTER_MODE: blend, min, max | `VkSamplerReductionModeCreateInfo` | yes |
| BORDER_COLOR_TYPE: transparent black, opaque black, opaque white | the standard border colours | yes |
| BORDER_COLOR_TYPE register | `VK_EXT_custom_border_color`; `border_index` (BORDER_COLOR_PTR) names the title's table entry | open: where the table lives |
| FORCE_UNNORMALIZED | `unnormalizedCoordinates`, with Vulkan's limits forced (one filter, no mips, no anisotropy, clamp addressing); inexact when that changes state | partly |
| Performance hints, coordinate truncation, degamma, DISABLE_CUBE_WRAP | not carried | open |

## Where this differs from the fork's decoder

The fork's `from_words` (converted to a D3D12 static sampler) is the
only decode that has run against the game.

| | Fork | Here |
|---|---|---|
| Half-border addressing | clamp to edge | the same (inexact) |
| Mirror-once with a border | mirror once | the same (inexact) |
| An aniso XY filter | full anisotropic filtering (linear min, mag and mip), whatever the ratio | anisotropy only when the ratio is above 1x; min, mag and mip filters kept as encoded |
| No mip filter | `maxLod` 0 | `maxLod` 0.25: the base level, but min/mag still chosen by LOD |
| Custom border colour | transparent black | flagged, with the table index |
| LOD bias past the device limit | not clamped (D3D12 range) | clamped to `maxSamplerLodBias`, inexact |

The anisotropy and no-mip rows can change filtering results. If a frame
differs from the fork's, these are the first suspects.

## Consequences

- **One immediate sampler can become two host samplers**, with and
  without comparison, because a GFX10 sampler always carries a compare
  function and the instruction chooses. The emitter takes the one its
  instruction needs.
- **Embedded samplers.** An immediate sampler becomes an embedded
  sampler in the descriptor-heap mapping (S1, as the replacement shaders
  already do). The table is stateless, so these can be built when the
  pipeline is made.

## Open

- The console description's word 0 (flags) and 21-26 (tuning) are not
  read.
- Border colour tables (BORDER_COLOR_PTR).
- How often titles use the inexact modes. A run of the fork can log
  `exact == false`.
