# larp-vk

Portable Vulkan 1.4 groundwork for **larp**, an Xbox Series compatibility
layer.

> **Work in progress.** This repository holds portable libraries,
> specifications, and test tooling — not a standalone emulator or end-user
> build. It is shared publicly in case the specs, translators, or SPIR-V
> emitter are useful to others working on Vulkan 1.4 or console-to-Vulkan
> translation.

The current larp (a Rust fork) translates the console's D3D12.X and GFX10
shaders onto host D3D12, and on Linux runs through vkd3d-proton. This
repository builds the pieces of a **native Vulkan host path** designed to
stay independent of any single layer's internals and survive the C++ rewrite.

> **The rule for everything in this repository:** would it still be worth
> having if the Rust fork disappeared tomorrow and the C++ rewrite turned out
> to be built differently from what we guessed? If not, it waits.

**Where to start:**
- [`docs/status.md`](docs/status.md) — current state, empirical findings, and next steps
- [`docs/README.md`](docs/README.md) — full index of documentation, reports, and guides
- [`specs/README.md`](specs/README.md) — console-to-Vulkan specifications (`S0`–`S8`)
- [`AGENTS.md`](AGENTS.md) — contributor and AI-assistant guide (rules, pitfalls, repo map)

## What is here

| Path | What | Lifetime |
|---|---|---|
| [`specs/`](specs/) | How console behavior maps onto Vulkan (`S0`–`S8`): baseline, binding model, sync, formats, samplers, memory, shader semantics, feature matrix, stage interfaces | Durable: written in console and Vulkan terms only |
| [`libs/vktranslate`](libs/vktranslate) | Stateless translators: formats, samplers, views, buffers, vertex input, pipeline state, barriers, indirect signatures, texture copies → Vulkan structures | Durable |
| [`libs/spirv-emit`](libs/spirv-emit) | A SPIR-V module builder that any shader lowering can drive | Durable |
| [`libs/emit`](libs/emit) | Lowered-program → SPIR-V emitter (`VK_EXT_descriptor_heap`, `SPV_KHR_maximal_reconvergence`, C API `emit.h` / `larpvk_emit.dll`) | Durable |
| [`libs/texlayout`](libs/texlayout) | GFX10 texture tiling and addressing | Durable |
| [`libs/cfg`](libs/cfg), [`libs/structurizer`](libs/structurizer) | Single-latch pass and vendored `dxil-spirv` control-flow structurizer | Durable |
| [`rig/`](rig) | Vulkan test rig: GPU conformance tests and replays of locally recorded draws/dispatches | Disposable |
| [`tools/vkprobe`](tools/vkprobe) | Prints the Vulkan device facts the specs depend on | Tool |
| [`tools/game-probe`](tools/game-probe), [`tools/game-case`](tools/game-case) | Local measurement patch and capture-to-case extractors | Tool |
| [`tools/replace`](tools/replace), [`tools/cfg-eval`](tools/cfg-eval), [`tools/skeleton-replay`](tools/skeleton-replay) | Replacement-shader rewrites, structurizer harness, corpus replay | Tool |
| [`docs/`](docs/README.md) | Status, plan, reports, guides, and [`docs/hardware/`](docs/hardware) `vkprobe` reports | Docs & evidence |

## Target hardware

Modern GPUs only. The baseline is **NVIDIA RTX 3000 (Ampere) and newer**, and
the AMD (RDNA2+) and Intel (Arc) parts with the same feature set, on **Vulkan
1.4**. Newer features are used where they help: descriptor heaps, buffer
device address, mesh shaders, ray query, shader objects, device-generated
commands. See [`specs/S0-baseline.md`](specs/S0-baseline.md).

## Building

Requirements: CMake 3.25+, a C++20 compiler (GCC 13+ or Clang 17+), Ninja
(recommended), network access on first configure (dependencies are fetched at
pinned tags; see [`cmake/deps.cmake`](cmake/deps.cmake)). A Vulkan loader is
needed only at run time. SPIRV-Tools (optional) lets the tests validate every
module they build.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
./build/tools/vkprobe/vkprobe
```

To run tests on the software rasterizer (lavapipe) instead of a GPU, point the
loader at its ICD, e.g. `VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json`.

## Projects and credits

- **larp** is by **cnf**, the original author. The official C++ rewrite
  of larp will also come from cnf; that rewrite is what this work aims to
  plug into.
- **larpcity/larp** (https://github.com/larpcity/larp) is a fork of cnf's
  larp. It is the Rust code these specs and tests were measured against,
  at commit `9135afc`, and what "the fork" means throughout this repository.
- **larpcity-neo** is a fork of that fork (an experimental C++ port). It
  is not the official rewrite.

larp-vk is independent of all three and is not endorsed by their authors.

## Rules

- **No game content.** No shaders, dumps, executables, assets or titles from
  any game, ever. Conformance cases from real programs stay on the
  contributor's machine; the repository holds only manifests and synthetic
  cases. See [`CONTRIBUTING.md`](CONTRIBUTING.md).
- **Provenance.** Specs describe console behavior and cite the Vulkan spec.
  Code derived from the GPL Rust fork is marked as such (see CONTRIBUTING).

## Licence

GPL-3.0-or-later, the same as larp. See [`LICENSE`](LICENSE).
