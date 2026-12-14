// SPDX-License-Identifier: GPL-3.0-or-later
//
// Fixed-function pipeline state: the title's D3D12 blend, rasterizer and
// depth-stencil descriptions (pipeline subobjects 8, 10, 11 and 21, as the
// fork reads them in larp crates/larp-gpu/src/pipeline/host.rs @ 9135afc)
// as Vulkan pipeline state. The structures below have the D3D12 layouts,
// so a subobject's bytes can be copied into them as they are.
//
// One assumption from outside: the backend sets viewports with a negative
// height (Vulkan 1.1), so clip-space y points up as in D3D and a
// triangle's winding is D3D's. Front faces are mapped on that basis.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vulkan/vulkan_core.h>

namespace larpvk::translate {

// D3D12_RENDER_TARGET_BLEND_DESC.
struct D3D12RenderTargetBlend {
    int32_t blend_enable = 0;
    int32_t logic_op_enable = 0;
    uint32_t src_blend = 2, dest_blend = 1, blend_op = 1;                  // ONE, ZERO, ADD
    uint32_t src_blend_alpha = 2, dest_blend_alpha = 1, blend_op_alpha = 1; // ONE, ZERO, ADD
    uint32_t logic_op = 4;                                                 // NOOP
    uint8_t write_mask = 0xf;
};
// D3D12_BLEND_DESC.
struct D3D12Blend {
    int32_t alpha_to_coverage = 0;
    int32_t independent_blend = 0;
    std::array<D3D12RenderTargetBlend, 8> targets{};
};
// D3D12_RASTERIZER_DESC.
struct D3D12Rasterizer {
    uint32_t fill_mode = 3; // SOLID
    uint32_t cull_mode = 3; // BACK
    int32_t front_counter_clockwise = 0;
    int32_t depth_bias = 0;
    float depth_bias_clamp = 0, slope_scaled_depth_bias = 0;
    int32_t depth_clip_enable = 1;
    int32_t multisample_enable = 0, antialiased_line_enable = 0;
    uint32_t forced_sample_count = 0;
    uint32_t conservative_raster = 0;
};
// D3D12_DEPTH_STENCILOP_DESC.
struct D3D12StencilOps {
    uint32_t fail = 1, depth_fail = 1, pass = 1; // KEEP
    uint32_t func = 8;                           // ALWAYS
};
// D3D12_DEPTH_STENCIL_DESC.
struct D3D12DepthStencil {
    int32_t depth_enable = 1;
    uint32_t depth_write_mask = 1; // ALL
    uint32_t depth_func = 2;       // LESS
    int32_t stencil_enable = 0;
    uint8_t stencil_read_mask = 0xff, stencil_write_mask = 0xff;
    D3D12StencilOps front{}, back{};
};
static_assert(sizeof(D3D12RenderTargetBlend) == 40 && sizeof(D3D12Blend) == 328);
static_assert(sizeof(D3D12Rasterizer) == 44);
static_assert(sizeof(D3D12DepthStencil) == 52 && offsetof(D3D12DepthStencil, front) == 20);

struct BlendState {
    std::array<VkPipelineColorBlendAttachmentState, 8> attachments{};
    uint32_t count = 0;
    VkBool32 logic_op_enable = VK_FALSE;
    VkLogicOp logic_op = VK_LOGIC_OP_NO_OP;
    VkBool32 alpha_to_coverage = VK_FALSE;
    /// Factors that read the constant (BLEND_FACTOR and the like): the
    /// title sets it per draw (OMSetBlendFactor), so it is dynamic.
    bool uses_constant = false;
    /// Device features this state needs (VkPhysicalDeviceFeatures):
    /// attachments that differ (`independentBlend`; also when D3D12's
    /// IndependentBlendEnable is off but an integer target had its
    /// blending turned off), SRC1 factors in an enabled blend
    /// (`dualSrcBlend`), a logic op (`logicOp`).
    bool needs_independent_blend = false, needs_dual_source = false, needs_logic_op = false;
};

/// The blend state for `formats` (the render targets' DXGI formats, in
/// order; their count is the attachment count). As the fork does
/// (`host_blend`): blending is off on integer targets, where the console
/// ignores it and Vulkan does not allow it.
BlendState blend_state(const D3D12Blend& d, std::span<const uint32_t> formats);

struct RasterState {
    /// pNext empty; depthClampEnable is set when depth clipping is off
    /// (also needs depthClipEnable false through VK_EXT_depth_clip_enable
    /// where the device has it, which `depth_clip` says).
    VkPipelineRasterizationStateCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    bool depth_clip = true;
    bool conservative = false; ///< VK_EXT_conservative_rasterization, overestimate
    /// What Vulkan has no counterpart for here (forced sample count,
    /// antialiased lines), empty if nothing.
    std::string dropped;
    /// Device features this state needs: depth clip off (`depthClamp`),
    /// a non-zero bias clamp (`depthBiasClamp`; without it Vulkan
    /// requires 0), wireframe (`fillModeNonSolid`).
    bool needs_depth_clamp = false, needs_depth_bias_clamp = false, needs_fill_mode_non_solid = false;
};

/// D3D clamps every fragment's depth, SV_Depth included, to the viewport's
/// MinDepth..MaxDepth; Vulkan clamps only with depthClampEnable, which on
/// its own also turns near/far clipping off. Titles rely on the clamp
/// (a full-screen pass under a 0..0 viewport resets depth whatever the
/// shader writes). Where the device has VK_EXT_depth_clip_enable
/// (`depthClipEnable`, plus the `depthClamp` feature): set
/// `info.depthClampEnable` and chain this, which keeps D3D's
/// DepthClipEnable as the clip switch. As vkd3d-proton does.
VkPipelineRasterizationDepthClipStateCreateInfoEXT d3d_depth_clip(const RasterState& s) noexcept;
RasterState rasterizer_state(const D3D12Rasterizer& d);

/// `depth_bounds`: subobject 21's DepthBoundsTestEnable (bounds dynamic).
/// The stencil reference is the title's per draw (dynamic).
VkPipelineDepthStencilStateCreateInfo depth_stencil_state(const D3D12DepthStencil& d, bool depth_bounds = false);

/// D3D_PRIMITIVE_TOPOLOGY (IASetPrimitiveTopology) as Vulkan has it;
/// VK_PRIMITIVE_TOPOLOGY_MAX_ENUM for values it has none for.
VkPrimitiveTopology topology(uint32_t d3d);

} // namespace larpvk::translate
