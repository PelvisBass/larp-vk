// SPDX-License-Identifier: GPL-3.0-or-later
//
// Vertex input (S8 §4): the title creates its graphics pipelines with
// D3D12 input layouts (D3D12_INPUT_ELEMENT_DESC; the fork reads them in
// larp crates/larp-gpu/src/pipeline/host.rs @ 9135afc and converts their
// console formats), and vertex programs read the elements with loadInput.
// This turns a layout and the inputs a vertex program declares into
// Vulkan's vertex input state.

#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <vulkan/vulkan_core.h>

namespace larpvk::translate {

/// One D3D12_INPUT_ELEMENT_DESC (its format as the title gives it: a
/// DXGI_FORMAT value, console-only values included).
struct InputElement {
    std::string semantic;
    uint32_t semantic_index = 0;
    uint32_t format = 0;
    uint32_t slot = 0;
    uint32_t offset = 0; ///< kAppendAligned: right after the slot's previous element
    bool per_instance = false;
    uint32_t step_rate = 0; ///< per-instance elements: instances per element (0: one for all)
};
inline constexpr uint32_t kAppendAligned = 0xffffffffu; // D3D12_APPEND_ALIGNED_ELEMENT

/// An input the vertex program reads (the builder's Result::varyings with
/// `input` set): its semantic and the Location it was given.
struct ProgramInput {
    std::string semantic;
    uint32_t semantic_index = 0;
    uint32_t location = 0;
};

struct VertexInput {
    /// One binding per D3D input slot the program reads, binding = slot.
    /// Strides are 0: the title gives them when it binds its buffers, so
    /// the pipeline takes them dynamically
    /// (VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE).
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attributes;
    /// Per-instance bindings whose step rate is not 1 (divisor 0 needs
    /// vertexAttributeInstanceRateZeroDivisor).
    std::vector<VkVertexInputBindingDivisorDescription> divisors;
    /// Set when the layout cannot feed the program (D3D12 would refuse the
    /// pipeline too); then the rest is empty.
    std::string error;
    bool ok() const { return error.empty(); }
};

/// Elements the program does not read are left out, as D3D12 does. System
/// values (SV_*) among `inputs` are skipped: they are not in layouts.
/// Semantics match without regard to case, as in D3D.
VertexInput vertex_input(const std::vector<InputElement>& layout, const std::vector<ProgramInput>& inputs);

} // namespace larpvk::translate
