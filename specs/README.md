# Specs

How the console's behavior maps onto Vulkan. Written in console and Vulkan
terms only, so they stay valid whatever the C++ rewrite looks like inside.

| Spec | Subject | Status |
|---|---|---|
| [S0](S0-baseline.md) | Target hardware and the Vulkan baseline | draft |
| [S1](S1-binding-model.md) | Binding model: user data, descriptors, heaps, root addresses | draft (heap access verified for buffers) |
| [S2](S2-sync.md) | Resource states and barriers → Vulkan synchronization | draft (core mappings + unified `GENERAL` layouts GPU-verified in `rig dxsync`; 107,196 real gameplay entries across 17 frames validated in `rig framebarrier`) |
| [S3](S3-formats.md) | Formats → `VkFormat` | draft (table tested; NVIDIA support measured) |
| [S4](S4-samplers.md) | Samplers → `VkSamplerCreateInfo` | draft (hardware words and D3D12 descriptions; validity verified) |
| [S5](S5-memory-model.md) | Memory: how the GPU sees the title's unified memory | draft |
| [S6](S6-shader-semantics.md) | Shader semantics in SPIR-V: wave size, reconvergence, LDS, float rules, helper lanes | draft (wave/quad/contraction/NaN/reconvergence/atomic64 GPU-verified; fp32 denormals hardware-flushed on 5070) |
| [S7](S7-feature-matrix.md) | Feature matrix (console/D3D12.X → Vulkan readiness) | draft (consolidated from plan Appendix A + all W1–W5 measurements) |
| [S8](S8-stage-interfaces.md) | Stage interfaces: vertex, mesh and pixel inputs and outputs, linking by semantic | draft (measured over all 26,242 programs; linking decided: Location = row, patching as the fallback) |

## Conventions

Every mapping states:

- **Console:** what the console does (from the D3D12.X API surface or GFX10
  hardware behavior).
- **Vulkan:** how we express it.
- **Evidence:** a Vulkan/SPIR-V spec section, a vkprobe report in
  `docs/hardware/`, a test, or a citation of where the Rust fork handles it
  (as evidence only; never copied code).
- **Status:** `verified` (tested or confirmed in a spec text), `assumed`
  (believed, not yet checked), `open` (undecided or unknown).
