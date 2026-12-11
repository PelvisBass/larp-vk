// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/indirect.hpp"

#include <gtest/gtest.h>
#include <vector>

using namespace larpvk::translate;

namespace {
constexpr uint32_t t(IndirectArg a) {
    return static_cast<uint32_t>(a);
}
} // namespace

TEST(Indirect, MeshOnlyIsNative) {
    const std::vector<IndirectArgDesc> a{{t(IndirectArg::DispatchMesh), 0, 0, 0}};
    const IndirectPlan p = plan_indirect(12, a);
    EXPECT_TRUE(p.ok);
    EXPECT_TRUE(p.native);
    EXPECT_EQ(p.action, IndirectAction::DispatchMesh);
    EXPECT_EQ(p.action_offset, 0u);
    EXPECT_EQ(p.action_size, 12u);
    EXPECT_EQ(p.state_args, 0u);
}

TEST(Indirect, PaddedStrideStaysNative) {
    // Records padded past the action (e.g. per-record data the title reads
    // elsewhere) are still read in place with the larger stride.
    const std::vector<IndirectArgDesc> a{{t(IndirectArg::DrawIndexed), 0, 0, 0}};
    const IndirectPlan p = plan_indirect(32, a);
    EXPECT_TRUE(p.ok);
    EXPECT_TRUE(p.native);
    EXPECT_EQ(p.action_size, 20u);
    EXPECT_TRUE(vulkan_indirect_stride_ok(p, 100));
}

TEST(Indirect, ActionSizesMatchVulkanStructs) {
    EXPECT_EQ(indirect_arg_size({t(IndirectArg::Draw), 0, 0, 0}), 16u);
    EXPECT_EQ(indirect_arg_size({t(IndirectArg::DrawIndexed), 0, 0, 0}), 20u);
    EXPECT_EQ(indirect_arg_size({t(IndirectArg::Dispatch), 0, 0, 0}), 12u);
    EXPECT_EQ(indirect_arg_size({t(IndirectArg::DispatchMesh), 0, 0, 0}), 12u);
}

TEST(Indirect, RootConstantPrefixNeedsExpansion) {
    // 2 root constants (8 bytes) then a draw: action at +8, not native.
    const std::vector<IndirectArgDesc> a{{t(IndirectArg::Constant), 1, 0, 2}, {t(IndirectArg::Draw), 0, 0, 0}};
    const IndirectPlan p = plan_indirect(24, a);
    EXPECT_TRUE(p.ok);
    EXPECT_FALSE(p.native);
    EXPECT_EQ(p.state_args, 1u);
    EXPECT_EQ(p.action_offset, 8u);
    EXPECT_EQ(p.action, IndirectAction::Draw);
}

TEST(Indirect, ViewsAndBuffersPackTightly) {
    // VBV (16) + IBV (16) + root SRV (8) + indexed draw (20) = 60.
    const std::vector<IndirectArgDesc> a{{t(IndirectArg::VertexBufferView), 0, 0, 0},
                                         {t(IndirectArg::IndexBufferView), 0, 0, 0},
                                         {t(IndirectArg::ShaderResourceView), 3, 0, 0},
                                         {t(IndirectArg::DrawIndexed), 0, 0, 0}};
    const IndirectPlan p = plan_indirect(60, a);
    EXPECT_TRUE(p.ok);
    EXPECT_EQ(p.action_offset, 40u);
    EXPECT_EQ(p.state_args, 3u);
}

TEST(Indirect, ActionPastStrideIsRejected) {
    const std::vector<IndirectArgDesc> a{{t(IndirectArg::Constant), 0, 0, 4}, {t(IndirectArg::Dispatch), 0, 0, 0}};
    EXPECT_FALSE(plan_indirect(20, a).ok); // 16 + 12 > 20
    EXPECT_TRUE(plan_indirect(28, a).ok);
}

TEST(Indirect, ActionMustBeLast) {
    const std::vector<IndirectArgDesc> a{{t(IndirectArg::Draw), 0, 0, 0}, {t(IndirectArg::Constant), 0, 0, 1}};
    EXPECT_FALSE(plan_indirect(20, a).ok);
}

TEST(Indirect, NoActionOrUnknownTypeIsRejected) {
    const std::vector<IndirectArgDesc> none{{t(IndirectArg::Constant), 0, 0, 1}};
    EXPECT_FALSE(plan_indirect(4, none).ok);
    const std::vector<IndirectArgDesc> unknown{{99, 0, 0, 0}, {t(IndirectArg::Draw), 0, 0, 0}};
    EXPECT_FALSE(plan_indirect(32, unknown).ok);
    EXPECT_FALSE(plan_indirect(16, std::span<const IndirectArgDesc>{}).ok);
}

TEST(Indirect, DispatchRaysIsNeverNative) {
    const std::vector<IndirectArgDesc> a{{t(IndirectArg::DispatchRays), 0, 0, 0}};
    const IndirectPlan p = plan_indirect(104, a);
    EXPECT_TRUE(p.ok);
    EXPECT_FALSE(p.native);
}

TEST(Indirect, VulkanStrideRule) {
    IndirectPlan p;
    p.action_size = 16;
    p.stride = 18;
    EXPECT_TRUE(vulkan_indirect_stride_ok(p, 1));  // single draw: any stride
    EXPECT_FALSE(vulkan_indirect_stride_ok(p, 2)); // not a multiple of 4
    p.stride = 12;
    EXPECT_FALSE(vulkan_indirect_stride_ok(p, 2)); // smaller than the struct
    p.stride = 16;
    EXPECT_TRUE(vulkan_indirect_stride_ok(p, 2));
}
