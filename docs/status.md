# Status

Last updated: 2026-12-13.

A short summary of where larp-vk stands. The detailed working log
(measurements, dead ends, exact commands) up to this date is
[`history/2026-12-11-status-log.md`](history/2026-12-11-status-log.md);
the Milestone M6 summary is
[`reports/pre-lockdown-report.md`](reports/pre-lockdown-report.md).

## Summary

| Area | State |
|---|---|
| Shader translation (`libs/emit`) | **Complete for the target game.** All 16,208 distinct programs (26,242 instances, 18.5 million `dx.op` calls) lower to SPIR-V with no unhandled operation, pass `spirv-val`, and compile on an RTX 5070 with the validation layer clean |
| Real recorded game work (`rig gamecase`) | Replays **bit for bit**: 20 compute programs, the final frame pass, pixel programs, and shadow-map indirect mesh draws (all three cascades). G-buffer: every covered pixel matches; 2 pixels missing (an unrecorded input) |
| Stateless translators (`libs/vktranslate`) | Formats, samplers, views (SRV/UAV/RTV/DSV), buffers, vertex input, pipeline state (with required features), barriers, ExecuteIndirect signatures, texture copies. 65 table tests |
| GFX10 texture layout (`libs/texlayout`) | Tiling and addressing, checked against goldens |
| Specs (`specs/`) | S0–S8 all drafted; S7 is the feature matrix |
| Barriers (S2) | Every barrier from 17 recorded frames (23,086 calls, 107,196 entries) replayed under Sync Validation with 0 errors |
| CI | gcc and clang builds, tests on lavapipe, MinGW cross-build for Wine |

## A live backend built on this

An experimental Vulkan 1.4 backend (not public) links `emit`, `vktranslate`, `texlayout`, volk
and VMA from this repository. On the RTX 5070 under GE-Proton it runs
the game's startup, setup and loading screens at 4K and enters the 3D
world's first submits; it does not yet reach a stable in-world frame
(it now runs a few seconds further, to frame ~370, with no driver crash).
Pieces that turned out to be general were moved back here
(`Builder::set_root_view_base_bytes`, `Builder::set_resource_heap_slots`,
`vktranslate` `indirect` and `copy`).

Findings from that bring-up that apply to any Vulkan layer for this
console, on NVIDIA under Wine:
1. **Null image slots need a real null descriptor** (S1). A dummy
   storage-buffer descriptor in a slot read as an image faults the
   texture unit (`Xid 31` / `Xid 109`).
2. **Committed memory grows in place** (S5). The title commits
   streaming arenas in 64 KiB steps; imported host memory must notice
   grown neighbours and re-coalesce, keeping old mappings alive while
   any descriptor can still point at them.
3. **Very long command buffers trip the preemption watchdog.** Lists
   of 6,400+ dispatches (some shaders over 300K words) must be split,
   about 500 dispatches per command buffer, one buffer per submit.
4. **Descriptor heap writes must not tear or race.** Write whole slots
   from a zeroed staging copy, and never overwrite a slot an in-flight
   submit may read; remap through an indirection table instead.
5. **VRAM exhaustion also starves the driver's pipeline compiler.**
   Keep about 1 GiB of headroom and spill textures to NVIDIA's
   non-host-visible system memory type, which supports optimal tiling.
6. **Listen for title remaps, but they are releases here.** The loader
   tells GPU layers when title memory is unmapped or remapped
   (`title_memory_remapped`). Measured on entering the 3D world: every
   such event over a live Vulkan region was a release (thousands at one
   frame reset), none a new mapping, so they did not cause the faults
   there. Retiring the GPU backing on release made things worse.
7. **An out-of-range heap index must not reach the heap.** Some
   programs read a descriptor index from memory and use it directly.
   `Builder::set_resource_heap_slots` (off by default) clamps every
   resource-heap index to the null descriptor in the last slot. This is
   hardening; it did not stop the faults.
8. **A driver divide-by-zero is fallout from a GPU fault.** On driver
   620.85.02 a thread hits an integer divide by zero inside
   `libnvidia-glcore` (offset `0xfb2b01`) a few seconds *after* the GPU
   faults (the kernel log's Xid always comes first). Fix the GPU fault,
   not this.
9. **Root-view offsets need a bound.** Root views become raw buffer
   addresses with no size. A translator that clamps wrapped offsets to
   just under 2 GiB (so a bounded buffer drops the access) turns them
   into real writes 2 GiB past the view: measured as a write fault at
   exactly view + `0x7fffffc0`. `emit` now treats root-view offsets at or
   past `0x7fff0000` as out of range (loads read 0, stores and atomics
   are dropped), like heap raw views.
10. **Shaders read past what the title has committed or imported.**
   `VK_EXT_device_fault` (supported here; read it after device loss)
   showed reads at the first bytes after a host import, into title
   memory that was either a separate import with its own GPU address or
   committed later and never imported. Merging adjacent imports helps;
   committing a few MiB of the reservation ahead of each read-write
   import and importing it too removed the read faults in the runs
   measured. A sparse buffer over the reservation is not possible here:
   sparse buffers take only memory type `0x2`, host imports only `0xc`.
11. **What is left at world entry:** one context-switch timeout
   (`Xid 109`) per run, on a mesh-shader indirect draw (loop-free mesh
   stage; the pixel stage is the suspect) or on a very large 1x1x1
   compute program reading an address outside any known memory.

## Next

1. The G-buffer's 2 missing pixels: a capture that records the meshlet
   list the program reads from memory (see the guide first; that
   setting is the suspect in an earlier driver wedge).
2. Measure GPU reads per frame from CPU-visible memory (plan §10, D1).
3. More draw programs through `tools/game-case/extract_draw.py`.
4. Replay whole recorded command lists with their barriers using
   `vktranslate` `barrier`.
5. Keep moving general pieces of the live backend into this repository
   with tests.

## Known upstream issues (not filed)

Details in the status log, "Noted for you, not filed":
- DXC: a swizzled scalar passed as an `out` argument gives invalid
  SPIR-V (and a crash with a heap texture).
- NVIDIA 620.85.02: `OpSRem` computes an unsigned remainder.
- NVIDIA 620.85.02: storage buffers reached through
  `VK_EXT_descriptor_heap` are not bounds-checked by
  `robustBufferAccess2` (worked around in the emitter).
- NVIDIA 620.85.02: compiling shader objects on several threads at once
  can corrupt the process heap; pipelines are fine.
