// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/pipeline_state.hpp"

#include <gtest/gtest.h>

#include <cstring>

using namespace larpvk::translate;

namespace {
constexpr uint32_t kRgba8 = 28, kR8u = 62, kRgba16f = 10;
} // namespace

TEST(PipelineState, PremultipliedAlphaAndIntegerTargets) {
    D3D12Blend d;
    d.targets[0].blend_enable = 1;
    d.targets[0].src_blend = 2;  // ONE
    d.targets[0].dest_blend = 6; // INV_SRC_ALPHA
    d.targets[0].src_blend_alpha = 2;
    d.targets[0].dest_blend_alpha = 6;
    d.targets[0].write_mask = 0x7;
    const uint32_t formats[] = {kRgba8, kR8u, kRgba16f};
    const BlendState s = blend_state(d, formats);
    ASSERT_EQ(s.count, 3u);
    EXPECT_TRUE(s.attachments[0].blendEnable);
    EXPECT_EQ(s.attachments[0].dstColorBlendFactor, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
    EXPECT_EQ(s.attachments[0].colorWriteMask, 0x7u);
    EXPECT_FALSE(s.attachments[1].blendEnable); // R8_UINT: off, as the fork has it
    EXPECT_EQ(s.attachments[1].colorWriteMask, 0x7u); // the shared description's mask still applies
    EXPECT_TRUE(s.attachments[2].blendEnable);  // not independent: target 0's for all
    EXPECT_FALSE(s.uses_constant);
}

TEST(PipelineState, IndependentBlendLogicOpAndConstant) {
    D3D12Blend d;
    d.independent_blend = 1;
    d.targets[1].blend_enable = 1;
    d.targets[1].src_blend = 14; // BLEND_FACTOR
    d.targets[1].blend_op = 5;   // MAX
    d.targets[0].logic_op_enable = 1;
    d.targets[0].logic_op = 10; // XOR
    const uint32_t formats[] = {kRgba8, kRgba8};
    const BlendState s = blend_state(d, formats);
    EXPECT_FALSE(s.attachments[0].blendEnable);
    EXPECT_TRUE(s.attachments[1].blendEnable);
    EXPECT_EQ(s.attachments[1].srcColorBlendFactor, VK_BLEND_FACTOR_CONSTANT_COLOR);
    EXPECT_EQ(s.attachments[1].colorBlendOp, VK_BLEND_OP_MAX);
    EXPECT_TRUE(s.uses_constant);
    EXPECT_TRUE(s.logic_op_enable);
    EXPECT_EQ(s.logic_op, VK_LOGIC_OP_XOR);
}

TEST(PipelineState, Rasterizer) {
    D3D12Rasterizer d;
    d.cull_mode = 2;
    d.front_counter_clockwise = 1;
    d.depth_bias = 100;
    d.slope_scaled_depth_bias = 1.5f;
    d.depth_clip_enable = 0;
    d.forced_sample_count = 4;
    const RasterState s = rasterizer_state(d);
    EXPECT_EQ(s.info.cullMode, VK_CULL_MODE_FRONT_BIT);
    EXPECT_EQ(s.info.frontFace, VK_FRONT_FACE_COUNTER_CLOCKWISE);
    EXPECT_TRUE(s.info.depthBiasEnable);
    EXPECT_EQ(s.info.depthBiasConstantFactor, 100.0f);
    EXPECT_TRUE(s.info.depthClampEnable);
    EXPECT_FALSE(s.depth_clip);
    EXPECT_FALSE(s.dropped.empty());
    const RasterState plain = rasterizer_state(D3D12Rasterizer{});
    EXPECT_EQ(plain.info.cullMode, VK_CULL_MODE_BACK_BIT);
    EXPECT_FALSE(plain.info.depthBiasEnable);
    EXPECT_TRUE(plain.dropped.empty());
}

TEST(PipelineState, DepthStencil) {
    D3D12DepthStencil d;
    d.depth_func = 7; // GREATER_EQUAL (reverse Z)
    d.stencil_enable = 1;
    d.stencil_read_mask = 0x0f;
    d.front.pass = 3; // REPLACE
    d.front.func = 3; // EQUAL
    const auto s = depth_stencil_state(d);
    EXPECT_EQ(s.depthCompareOp, VK_COMPARE_OP_GREATER_OR_EQUAL);
    EXPECT_TRUE(s.depthWriteEnable);
    EXPECT_EQ(s.front.passOp, VK_STENCIL_OP_REPLACE);
    EXPECT_EQ(s.front.compareOp, VK_COMPARE_OP_EQUAL);
    EXPECT_EQ(s.front.compareMask, 0x0fu);
    EXPECT_EQ(s.back.compareOp, VK_COMPARE_OP_ALWAYS);
    d.depth_enable = 0;
    EXPECT_FALSE(depth_stencil_state(d).depthWriteEnable); // no test, no write
}

TEST(PipelineState, LayoutsMatchD3D12Bytes) {
    // A D3D12_DEPTH_STENCIL_DESC as bytes: DepthEnable 1, mask ALL, LESS_EQUAL,
    // stencil on, read 0xf0, write 0x0f, front {KEEP, INCR, REPLACE, EQUAL}.
    const uint32_t words[13] = {1, 1, 4, 1, 0x0ff0, 1, 7, 3, 3, 1, 1, 1, 8};
    D3D12DepthStencil d;
    std::memcpy(&d, words, sizeof d);
    const auto s = depth_stencil_state(d);
    EXPECT_EQ(s.depthCompareOp, VK_COMPARE_OP_LESS_OR_EQUAL);
    EXPECT_EQ(s.front.compareMask, 0xf0u);
    EXPECT_EQ(s.front.writeMask, 0x0fu);
    EXPECT_EQ(s.front.depthFailOp, VK_STENCIL_OP_INCREMENT_AND_WRAP);
    EXPECT_EQ(s.front.compareOp, VK_COMPARE_OP_EQUAL);
    EXPECT_EQ(topology(5), VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP);
    EXPECT_EQ(topology(36), VK_PRIMITIVE_TOPOLOGY_PATCH_LIST);
    EXPECT_EQ(topology(0), VK_PRIMITIVE_TOPOLOGY_MAX_ENUM);
}

// The features a state needs, as the validation layer reported them for
// the game's shadow and G-buffer draws (2026-12-09).
TEST(PipelineState, FeaturesBlend) {
    const uint32_t three[] = {kRgba8, kRgba8, kRgba8};
    D3D12Blend d; // defaults: no blending, ONE/ZERO, every channel written
    BlendState s = blend_state(d, three);
    EXPECT_FALSE(s.needs_independent_blend);
    EXPECT_FALSE(s.needs_dual_source);
    EXPECT_FALSE(s.needs_logic_op);

    // Independent, but every target alike: no feature needed.
    d.independent_blend = 1;
    EXPECT_FALSE(blend_state(d, three).needs_independent_blend);

    // The G-buffer's shape: one target's write mask differs.
    d.targets[2].write_mask = 0x3;
    EXPECT_TRUE(blend_state(d, three).needs_independent_blend);

    // Not independent in D3D12, yet an integer target loses its blending:
    // the attachments differ all the same.
    D3D12Blend shared;
    shared.targets[0].blend_enable = 1;
    shared.targets[0].src_blend = 5; // SRC_ALPHA
    shared.targets[0].dest_blend = 6;
    shared.targets[0].write_mask = 0xf;
    const uint32_t mixed[] = {kRgba8, kR8u};
    EXPECT_TRUE(blend_state(shared, mixed).needs_independent_blend);
    const uint32_t alike[] = {kRgba8, kRgba16f};
    EXPECT_FALSE(blend_state(shared, alike).needs_independent_blend);

    // SRC1 factors only count where blending is on.
    D3D12Blend dual;
    dual.targets[0].src_blend = 16; // SRC1_COLOR
    dual.targets[0].write_mask = 0xf;
    const uint32_t one[] = {kRgba8};
    EXPECT_FALSE(blend_state(dual, one).needs_dual_source);
    dual.targets[0].blend_enable = 1;
    EXPECT_TRUE(blend_state(dual, one).needs_dual_source);
    EXPECT_FALSE(blend_state(dual, one).needs_independent_blend);

    D3D12Blend logic;
    logic.targets[0].logic_op_enable = 1;
    logic.targets[0].logic_op = 2; // COPY
    EXPECT_TRUE(blend_state(logic, one).needs_logic_op);
}

TEST(PipelineState, FeaturesRasterizer) {
    const RasterState plain = rasterizer_state(D3D12Rasterizer{});
    EXPECT_FALSE(plain.needs_depth_clamp);
    EXPECT_FALSE(plain.needs_depth_bias_clamp);
    EXPECT_FALSE(plain.needs_fill_mode_non_solid);

    // A shadow cascade's: clip off, slope-scaled bias with a clamp.
    D3D12Rasterizer shadow;
    shadow.slope_scaled_depth_bias = 1.8125f;
    shadow.depth_bias_clamp = 0.003f;
    shadow.depth_clip_enable = 0;
    const RasterState s = rasterizer_state(shadow);
    EXPECT_TRUE(s.needs_depth_clamp);
    EXPECT_TRUE(s.needs_depth_bias_clamp);
    EXPECT_EQ(s.info.depthBiasClamp, 0.003f);

    // A clamp without any bias is not applied, so it needs nothing.
    D3D12Rasterizer idle;
    idle.depth_bias_clamp = 0.5f;
    EXPECT_FALSE(rasterizer_state(idle).needs_depth_bias_clamp);

    D3D12Rasterizer wire;
    wire.fill_mode = 2; // WIREFRAME
    EXPECT_TRUE(rasterizer_state(wire).needs_fill_mode_non_solid);
}
