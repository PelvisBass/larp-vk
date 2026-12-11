# Contributing to larp-vk

## 1. The portability test

Before starting any work, ask: *would this still be worth having if the Rust
fork disappeared tomorrow and the C++ rewrite were built differently from what
we guessed?*

- **Yes:** specs in console/Vulkan terms, stateless translators, the SPIR-V
  builder, conformance cases, tools that measure hardware.
- **No (wait for the rewrite):** host object models (command list managers,
  residency, caches), performance tuning, vendor SDK integration (DLSS, FSR,
  Streamline, Reflex), settings and UI, anything that refactors the Rust fork.

The full list is in [`docs/plan.md`](docs/plan.md) §4.

## 2. Content rules (hard)

- Never commit game files, shader binaries or disassembly from a game, dumps,
  executables, DLLs, proprietary SDKs, or trademarked titles and logos.
- Conformance cases built from real programs stay local. Commit only their
  manifest entries (hash, stage, wave size, notes) and synthetic cases.
- Hardware reports (`docs/hardware/`) contain only what `vkprobe` prints.

## 3. Provenance

The C++ rewrite's licence is not known yet. To keep options open:

- **Specs (`specs/`)** are written from the console's observable behavior and
  the Vulkan/SPIR-V specifications. They may *cite* the Rust fork as evidence
  ("the fork does X in `file.rs`"), but never copy its code.
- **Code** derived from the Rust fork's code carries a comment
  `// Derived from larp <path> @ <commit>` at the top of the function or file.
  Everything else is original to this repository.

## 4. Code style

- C++20. `clang-format` (`.clang-format`) for layout.
- `vktranslate` is stateless: pure functions over plain structs, no Vulkan
  calls (it builds with `VK_NO_PROTOTYPES`), no globals, no allocation of
  Vulkan objects.
- `spirv-emit` knows SPIR-V, not GFX10 and not DXIL.
- Every translation table has a table test. Every SPIR-V test validates its
  module with SPIRV-Tools when available.
- Warnings are errors in CI (`-DLARPVK_WERROR=ON`).

## 5. Specs

Each spec under `specs/` states, for every mapping: the console behavior, the
Vulkan mapping, the evidence (spec section, test, or vkprobe report), and a
status (`verified`, `assumed`, `open`). Keep "open" items visible; don't paper
over them.

## 6. Commits

One topic per commit. Say what changed and why. Note any spec status changes.
