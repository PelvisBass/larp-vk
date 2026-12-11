// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/vertex_input.hpp"

#include <gtest/gtest.h>

using namespace larpvk::translate;

namespace {
// DXGI values.
constexpr uint32_t kRgb32f = 6, kRgba32f = 2, kRgba8 = 28, kRg16f = 34, kR32u = 42, kBc1 = 71;
} // namespace

TEST(VertexInput, AppendAlignedAndUnreadElements) {
    // POSITION 12 B, NORMAL (unread) 12 B, TEXCOORD0 4 B, COLOR 4 B: all appended.
    const std::vector<InputElement> layout = {{"POSITION", 0, kRgb32f, 0, kAppendAligned},
                                              {"NORMAL", 0, kRgb32f, 0, kAppendAligned},
                                              {"TEXCOORD", 0, kRg16f, 0, kAppendAligned},
                                              {"COLOR", 0, kRgba8, 0, kAppendAligned}};
    const auto v = vertex_input(layout, {{"SV_VertexID", 0, 9}, {"color", 0, 2}, {"Position", 0, 0}, {"TEXCOORD", 0, 1}});
    ASSERT_TRUE(v.ok()) << v.error;
    ASSERT_EQ(v.attributes.size(), 3u);
    EXPECT_EQ(v.attributes[0].location, 0u);
    EXPECT_EQ(v.attributes[0].offset, 0u);
    EXPECT_EQ(v.attributes[0].format, VK_FORMAT_R32G32B32_SFLOAT);
    EXPECT_EQ(v.attributes[1].offset, 24u); // after the unread NORMAL
    EXPECT_EQ(v.attributes[1].format, VK_FORMAT_R16G16_SFLOAT);
    EXPECT_EQ(v.attributes[2].offset, 28u);
    EXPECT_EQ(v.attributes[2].format, VK_FORMAT_R8G8B8A8_UNORM);
    ASSERT_EQ(v.bindings.size(), 1u);
    EXPECT_EQ(v.bindings[0].binding, 0u);
    EXPECT_EQ(v.bindings[0].inputRate, VK_VERTEX_INPUT_RATE_VERTEX);
    EXPECT_TRUE(v.divisors.empty());
}

TEST(VertexInput, InstanceSlotsAndDivisors) {
    const std::vector<InputElement> layout = {{"POSITION", 0, kRgba32f, 0, 0},
                                              {"INSTANCE", 0, kRgba32f, 1, 0, true, 1},
                                              {"INSTANCE", 1, kRgba32f, 1, 16, true, 1},
                                              {"TINT", 0, kR32u, 2, 0, true, 0}};
    const auto v = vertex_input(layout, {{"POSITION", 0, 0}, {"INSTANCE", 1, 1}, {"INSTANCE", 0, 2}, {"TINT", 0, 3}});
    ASSERT_TRUE(v.ok()) << v.error;
    ASSERT_EQ(v.bindings.size(), 3u);
    EXPECT_EQ(v.bindings[1].inputRate, VK_VERTEX_INPUT_RATE_INSTANCE);
    EXPECT_EQ(v.attributes[1].offset, 16u);
    EXPECT_EQ(v.attributes[1].binding, 1u);
    ASSERT_EQ(v.divisors.size(), 1u); // step rate 0: every instance the same
    EXPECT_EQ(v.divisors[0].binding, 2u);
    EXPECT_EQ(v.divisors[0].divisor, 0u);
}

TEST(VertexInput, Errors) {
    const std::vector<InputElement> layout = {{"POSITION", 0, kRgba32f, 0, 0}, {"COLOR", 0, kRgba8, 0, 16, true, 1}};
    EXPECT_FALSE(vertex_input(layout, {{"TEXCOORD", 0, 0}}).ok()); // not in the layout
    EXPECT_FALSE(vertex_input(layout, {{"POSITION", 0, 0}, {"COLOR", 0, 1}}).ok()); // slot 0 mixed
    EXPECT_FALSE(vertex_input({{"POSITION", 0, kBc1, 0, 0}}, {{"POSITION", 0, 0}}).ok()); // a block format
    EXPECT_TRUE(vertex_input(layout, {{"POSITION", 0, 0}}).ok()); // the per-instance COLOR unread
}
