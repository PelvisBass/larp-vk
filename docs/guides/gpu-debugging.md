# Debugging a live backend: techniques that worked

Written 2026-12-14 from the bring-up of an experimental Vulkan backend
(not public) that links this repository's libraries. Everything here is
measured on an RTX 5070 (driver 620.85.02) under Wine/Proton. The
switches named are that backend's; the techniques carry over to any
backend built on `emit` and `vktranslate`.

Read [`running-the-game.md`](running-the-game.md) first: one run at a
time, a separate test prefix, and the driver-wedge rules still apply.

## 1. Measure the bug per run before chasing it

Most world-entry problems were **random per run**: a setting that
"fixed" one run did nothing in the next. Before trusting any change:

- Pick a number you can compute from a dump, e.g. *the fraction of depth
  pixels equal to one suspicious value* (a few lines of Python over a
  raw D32 dump).
- Run every experiment **4–6 times** and report counts ("3/6 crashed"),
  never a single run. Count hangs separately: a run that stops producing
  frames is not a success.
- Keep a control: the same number of plain runs on the same build.

## 2. Find which pipeline wrote a pixel: stencil tagging

When the depth buffer holds wrong values and many pipelines write it:

1. Give every pipeline that writes depth (on a D32S8 target) a small tag
   (1..255), and make it write the tag into stencil: static reference =
   tag, `passOp`/`depthFailOp` = `REPLACE`, `compareOp` = `ALWAYS`.
   Turn the stencil test off for pipelines that don't write depth.
2. Log `tag N = pipeline id, program names, SPIR-V hash`.
3. Dump depth and stencil after the pass; map bad depth pixels to tags.

**Trap:** do not call `vkCmdSetStencilReference` for these pipelines.
The title sets a stencil reference per draw (dynamic in `vktranslate`'s
pipeline state). If a tagged pipeline drops the dynamic state but the
command is still recorded, NVIDIA applies it anyway, and every tagged
draw writes the title's reference instead of its tag. 80 runs of results
were invalid before this was noticed.

## 3. Ask the shader itself: debugPrintf on one SPIR-V module

1. Add a hook that writes every module as `<hash>.orig.spv` into a folder
   and loads `<hash>.spv` from it instead, when present (hash = FNV-1a
   over the SPIR-V words). Cover compute pipelines as well as graphics.
2. Instrument by editing the text of `spirv-dis`, then reassemble with
   `spirv-as --target-env vulkan1.4` and check with `spirv-val`.
   `spirv-cross` cannot decompile descriptor-heap SPIR-V, so it is no help.
3. Run with the Khronos validation layer:
   `VK_KHRONOS_VALIDATION_PRINTF_ENABLE=1`,
   `VK_KHRONOS_VALIDATION_PRINTF_ONLY_PRESET=1`,
   `VK_KHRONOS_VALIDATION_PRINTF_TO_STDOUT=1`.

**Rules (one run used up a 32 GB machine's memory):**
- instrument **one** module, not all of them;
- guard every print with a condition that rarely holds (e.g. `z/w > 0.99`,
  or one invocation in 64);
- leave `PRINTF_BUFFER_SIZE` at its default;
- watch `free -g` while it runs.

### Validation layer under Wine

Wine's built-in `vulkan-1.dll` exposes no instance layers. What works:
- build the Khronos Windows loader and `VkLayer_khronos_validation.dll`
  (a version that knows `VK_EXT_descriptor_heap`) with a Windows
  cross toolchain (release configuration; debug try-compiles need
  `msvcrtd.lib`);
- put the loader next to the backend's executable
  (`WINEDLLOVERRIDES=vulkan-1=n`); it uses `winevulkan.dll` as its driver;
- register the layer's JSON under
  `HKLM\Software\Khronos\Vulkan\ExplicitLayers` **in a test prefix**.
  `VK_ADD_LAYER_PATH` is ignored because Wine runs elevated.

The layer's "host allocation not importable" warning is harmless here:
native Vulkan reports the import as supported; the warning comes from
winevulkan's reporting. The layer also adds memory pressure (in one run
it caused hundreds of "failed to allocate shader memory" pipeline
failures), and it changes timing, so a bug can move or hide under it.

## 4. Crashes in title code: describe the registers

A first-chance access violation on a title thread tells you little by
itself. What helped:

- For every register, say whether it points into GPU-imported memory
  (which import, at what offset), and print the first qwords there.
- Follow one pointer: if a value read from there points into an import
  too, print that object.
- Keep a small ring of recent GPU writers per import (root UAVs, copy
  destinations, `Write32`/`Write64` markers) and report which ones cover
  the address.

**Trap:** a root view has no size in D3D12, so a writer ring can only
record "from the view to the end of the import". Any UAV based below an
object then appears to cover it. Before blaming a shader, **skip it** and
see whether the crash goes away. In our case it did not, and the blame
moved to the next shader below.

Symbolize the backend's own frames with
`llvm-symbolizer --obj=<exe> --relative-address 0x...`.

## 5. Bisect by hash

Skip one pipeline's creation by its SPIR-V hash (e.g. a
`SKIP_COMPILE=<hash,...>` switch) or by program name. This lets you test
"is this shader the cause?" directly, but remember that skipping a
compute pass also skips the data later passes and the CPU expect from it.

## 6. After a device loss

Read `VK_EXT_device_fault` (supported on this driver) before anything
else. It names the faulting address, which can then be matched against
imports and the title's own memory map.
