// SPDX-License-Identifier: GPL-3.0-or-later
//
// D3D12 fixed-function state to Vulkan (pipeline_state.hpp). The
// integer-target blend rule is derived from larp
// crates/larp-gpu/src/pipeline/host.rs @ 9135afc (`host_blend`).

#include "larpvk/translate/pipeline_state.hpp"

#include "larpvk/translate/format.hpp"

namespace larpvk::translate {

namespace {

VkBlendFactor factor(uint32_t b, bool& constant) {
    switch (b) {
    case 1: return VK_BLEND_FACTOR_ZERO;
    case 2: return VK_BLEND_FACTOR_ONE;
    case 3: return VK_BLEND_FACTOR_SRC_COLOR;
    case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return VK_BLEND_FACTOR_DST_ALPHA;
    case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return VK_BLEND_FACTOR_DST_COLOR;
    case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 14: constant = true; return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 15: constant = true; return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 16: return VK_BLEND_FACTOR_SRC1_COLOR;
    case 17: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case 18: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case 19: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case 20: constant = true; return VK_BLEND_FACTOR_CONSTANT_ALPHA;           // ALPHA_FACTOR
    case 21: constant = true; return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA; // INV_ALPHA_FACTOR
    default: return VK_BLEND_FACTOR_ONE;
    }
}

VkBlendOp blend_op(uint32_t o) {
    switch (o) {
    case 2: return VK_BLEND_OP_SUBTRACT;
    case 3: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case 4: return VK_BLEND_OP_MIN;
    case 5: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}

VkLogicOp logic_op(uint32_t o) {
    static constexpr VkLogicOp table[16] = {
        VK_LOGIC_OP_CLEAR,         VK_LOGIC_OP_SET,          VK_LOGIC_OP_COPY,        VK_LOGIC_OP_COPY_INVERTED,
        VK_LOGIC_OP_NO_OP,         VK_LOGIC_OP_INVERT,       VK_LOGIC_OP_AND,         VK_LOGIC_OP_NAND,
        VK_LOGIC_OP_OR,            VK_LOGIC_OP_NOR,          VK_LOGIC_OP_XOR,         VK_LOGIC_OP_EQUIVALENT,
        VK_LOGIC_OP_AND_REVERSE,   VK_LOGIC_OP_AND_INVERTED, VK_LOGIC_OP_OR_REVERSE,  VK_LOGIC_OP_OR_INVERTED};
    return o < 16 ? table[o] : VK_LOGIC_OP_NO_OP;
}

// D3D12_COMPARISON_FUNC (1 NEVER .. 8 ALWAYS) is Vulkan's plus one; 0
// (NONE, newer headers) compares as nothing passes.
VkCompareOp compare(uint32_t f) { return f >= 1 && f <= 8 ? VkCompareOp(f - 1) : VK_COMPARE_OP_NEVER; }
// D3D12_STENCIL_OP (1 KEEP .. 8 DECR) likewise.
VkStencilOp stencil(uint32_t o) { return o >= 1 && o <= 8 ? VkStencilOp(o - 1) : VK_STENCIL_OP_KEEP; }

} // namespace

BlendState blend_state(const D3D12Blend& d, std::span<const uint32_t> formats) {
    BlendState s;
    s.count = uint32_t(formats.size() < 8 ? formats.size() : 8);
    s.alpha_to_coverage = d.alpha_to_coverage ? VK_TRUE : VK_FALSE;
    for (uint32_t i = 0; i < s.count; ++i) {
        const D3D12RenderTargetBlend& t = d.targets[d.independent_blend ? i : 0];
        const Channels ch = format(formats[i]).channels;
        const bool integer = ch == Channels::Uint || ch == Channels::Sint;
        VkPipelineColorBlendAttachmentState& a = s.attachments[i];
        a.blendEnable = t.blend_enable && !integer ? VK_TRUE : VK_FALSE;
        a.srcColorBlendFactor = factor(t.src_blend, s.uses_constant);
        a.dstColorBlendFactor = factor(t.dest_blend, s.uses_constant);
        a.colorBlendOp = blend_op(t.blend_op);
        a.srcAlphaBlendFactor = factor(t.src_blend_alpha, s.uses_constant);
        a.dstAlphaBlendFactor = factor(t.dest_blend_alpha, s.uses_constant);
        a.alphaBlendOp = blend_op(t.blend_op_alpha);
        a.colorWriteMask = t.write_mask & 0xfu; // R G B A bits as Vulkan's
        if (!a.blendEnable) {
            a.srcColorBlendFactor = a.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            a.dstColorBlendFactor = a.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        }
    }
    // A logic op is one for the whole pipeline in Vulkan; D3D12 requires
    // the targets to agree, so the first one's stands.
    if (s.count && d.targets[0].logic_op_enable) {
        s.logic_op_enable = VK_TRUE;
        s.logic_op = logic_op(d.targets[0].logic_op);
    }
    // Only enabled blends read the constant.
    bool constant = false;
    for (uint32_t i = 0; i < s.count; ++i) {
        const auto& a = s.attachments[i];
        if (!a.blendEnable) continue;
        for (VkBlendFactor f : {a.srcColorBlendFactor, a.dstColorBlendFactor, a.srcAlphaBlendFactor, a.dstAlphaBlendFactor})
            constant = constant || (f >= VK_BLEND_FACTOR_CONSTANT_COLOR && f <= VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA);
    }
    s.uses_constant = constant;
    // Features. Vulkan without independentBlend requires every
    // attachment's state to be identical.
    auto same = [](const VkPipelineColorBlendAttachmentState& x, const VkPipelineColorBlendAttachmentState& y) {
        return x.blendEnable == y.blendEnable && x.srcColorBlendFactor == y.srcColorBlendFactor &&
               x.dstColorBlendFactor == y.dstColorBlendFactor && x.colorBlendOp == y.colorBlendOp &&
               x.srcAlphaBlendFactor == y.srcAlphaBlendFactor && x.dstAlphaBlendFactor == y.dstAlphaBlendFactor &&
               x.alphaBlendOp == y.alphaBlendOp && x.colorWriteMask == y.colorWriteMask;
    };
    for (uint32_t i = 1; i < s.count; ++i)
        s.needs_independent_blend = s.needs_independent_blend || !same(s.attachments[0], s.attachments[i]);
    for (uint32_t i = 0; i < s.count; ++i) {
        const auto& a = s.attachments[i];
        if (!a.blendEnable) continue;
        for (VkBlendFactor f : {a.srcColorBlendFactor, a.dstColorBlendFactor, a.srcAlphaBlendFactor, a.dstAlphaBlendFactor})
            s.needs_dual_source = s.needs_dual_source || (f >= VK_BLEND_FACTOR_SRC1_COLOR && f <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA);
    }
    s.needs_logic_op = s.logic_op_enable == VK_TRUE;
    return s;
}

RasterState rasterizer_state(const D3D12Rasterizer& d) {
    RasterState s;
    VkPipelineRasterizationStateCreateInfo& r = s.info;
    r.polygonMode = d.fill_mode == 2 ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    r.cullMode = d.cull_mode == 2 ? VK_CULL_MODE_FRONT_BIT : d.cull_mode == 3 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    r.frontFace = d.front_counter_clockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    // D3D always applies the bias it is given; Vulkan only with the enable.
    r.depthBiasEnable = d.depth_bias != 0 || d.slope_scaled_depth_bias != 0.0f ? VK_TRUE : VK_FALSE;
    r.depthBiasConstantFactor = float(d.depth_bias);
    r.depthBiasClamp = d.depth_bias_clamp;
    r.depthBiasSlopeFactor = d.slope_scaled_depth_bias;
    r.lineWidth = 1.0f;
    s.depth_clip = d.depth_clip_enable != 0;
    r.depthClampEnable = s.depth_clip ? VK_FALSE : VK_TRUE;
    s.conservative = d.conservative_raster != 0;
    s.needs_depth_clamp = r.depthClampEnable == VK_TRUE;
    s.needs_depth_bias_clamp = r.depthBiasEnable == VK_TRUE && r.depthBiasClamp != 0.0f;
    s.needs_fill_mode_non_solid = r.polygonMode != VK_POLYGON_MODE_FILL;
    if (d.forced_sample_count > 1) s.dropped += "forced sample count; ";
    if (d.antialiased_line_enable && !d.multisample_enable) s.dropped += "antialiased lines; ";
    return s;
}

VkPipelineDepthStencilStateCreateInfo depth_stencil_state(const D3D12DepthStencil& d, bool depth_bounds) {
    VkPipelineDepthStencilStateCreateInfo s{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    s.depthTestEnable = d.depth_enable ? VK_TRUE : VK_FALSE;
    // Without the test, D3D writes no depth either.
    s.depthWriteEnable = d.depth_enable && d.depth_write_mask ? VK_TRUE : VK_FALSE;
    s.depthCompareOp = d.depth_enable ? compare(d.depth_func) : VK_COMPARE_OP_ALWAYS;
    s.depthBoundsTestEnable = depth_bounds ? VK_TRUE : VK_FALSE;
    s.stencilTestEnable = d.stencil_enable ? VK_TRUE : VK_FALSE;
    auto side = [&](const D3D12StencilOps& o) {
        VkStencilOpState v{};
        v.failOp = stencil(o.fail);
        v.depthFailOp = stencil(o.depth_fail);
        v.passOp = stencil(o.pass);
        v.compareOp = compare(o.func);
        v.compareMask = d.stencil_read_mask;
        v.writeMask = d.stencil_write_mask;
        return v;
    };
    s.front = side(d.front);
    s.back = side(d.back);
    s.maxDepthBounds = 1.0f;
    return s;
}

VkPrimitiveTopology topology(uint32_t d3d) {
    switch (d3d) {
    case 1: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case 2: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case 3: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case 4: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case 5: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case 10: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case 11: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case 12: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case 13: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    default: return d3d >= 33 && d3d <= 64 ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    }
}

VkPipelineRasterizationDepthClipStateCreateInfoEXT d3d_depth_clip(const RasterState& s) noexcept {
    VkPipelineRasterizationDepthClipStateCreateInfoEXT c{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT};
    c.depthClipEnable = s.depth_clip ? VK_TRUE : VK_FALSE;
    return c;
}

} // namespace larpvk::translate
