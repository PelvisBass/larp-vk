// SPDX-License-Identifier: GPL-3.0-or-later
//
// The rig's own compute shaders, built with spirv-emit (so every rig run also
// exercises the builder on a real driver).
#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace rig::shaders {

/// Push constants: { uint64 in; uint64 out; }
/// out[i] = in[i] * 2 + 1 for every invocation i (64 per group).
std::vector<uint32_t> transform();
/// transform() through descriptor-heap slots given in push data (S1).
std::vector<uint32_t> heap_transform();

/// One varying a vertex shader must write for a pixel shader to link.
struct Varying {
    uint32_t location;
    uint32_t components; // 1..4
    bool integer;        // 32-bit uint (else 32-bit float)
};
/// A vertex shader that writes Position and the given varyings (constants):
/// enough to build a graphics pipeline around a pixel shader.
std::vector<uint32_t> passthrough_vs(std::span<const Varying> varyings);

/// Push constants: { uint64 in; uint64 out; uint32 count; uint32 pad; }
/// Thread t sums the uvec4 elements t, t+T, t+2T, ... below `count`
/// (T = total threads), writing the component sum to out[t]. A bandwidth
/// probe: every byte of `in` is read once.
std::vector<uint32_t> read_sum();

/// LLVM operations through larpvk::spirv::llvm (the emitter's op table).
/// Push constants: { uint64 in; uint64 out; uint64 atomics; }. Thread t
/// reads 6 words at in[6t] (a, b: integers; c, d: floats; e: float for
/// fptosi; f: float for fptoui) and writes kLlvmOpsSlots words at
/// out[kLlvmOpsSlots t]; atomics[12t + j] start at a, take operation j
/// with b. Layout in main.cpp `llvmops`.
inline constexpr uint32_t kLlvmOpsSlots = 84;
std::vector<uint32_t> llvm_ops();

} // namespace rig::shaders
