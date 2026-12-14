// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/format.hpp"

#include <gtest/gtest.h>

#include <utility>
#include <vector>

using namespace larpvk::translate;

// Derived from larp crates/larp-gpu/src/resource.rs (`element`) and
// descriptor/host.rs (`view_kind`) @ 9135afc.
//
// Texel (or block) sizes as the fork computes them for its own layouts
// (larp-gpu/src/resource.rs, element): the values are facts about the
// formats, listed here as evidence that the two tables agree.
TEST(Format, SizesAgreeWithTheFork) {
    auto expect = [](uint32_t lo, uint32_t hi, uint8_t bytes, uint8_t block) {
        for (uint32_t d = lo; d <= hi; ++d) {
            if (d == 66 || d == 89) // R1 and XR_BIAS: no Vulkan format
                continue;
            EXPECT_EQ(format(d).bytes, bytes) << "DXGI " << d;
            EXPECT_EQ(format(d).block, block) << "DXGI " << d;
        }
    };
    expect(1, 4, 16, 1);
    expect(5, 8, 12, 1);
    expect(9, 22, 8, 1);
    expect(23, 47, 4, 1);
    expect(67, 67, 4, 1);
    expect(87, 93, 4, 1);
    expect(116, 117, 4, 1);
    expect(189, 189, 4, 1);
    expect(191, 191, 4, 1);
    expect(118, 120, 3, 1);
    expect(48, 59, 2, 1);
    expect(68, 69, 2, 1);
    expect(85, 86, 2, 1);
    expect(115, 115, 2, 1);
    expect(60, 65, 1, 1);
    expect(190, 190, 1, 1);
    expect(70, 72, 8, 4);
    expect(79, 81, 8, 4);
    expect(73, 78, 16, 4);
    expect(82, 84, 16, 4);
    expect(94, 99, 16, 4);
}

// The integer formats the fork flags in its stride table
// (larp-gpu/src/descriptor/host.rs, view_kind).
TEST(Format, ViewKindBits) {
    for (uint32_t d : {3u, 7u, 12u, 17u, 25u, 30u, 36u, 42u, 50u, 57u, 62u})
        EXPECT_EQ(view_kind_bits(d), 1u << 31) << "DXGI " << d;
    for (uint32_t d : {4u, 8u, 14u, 18u, 32u, 38u, 43u, 52u, 59u, 64u})
        EXPECT_EQ(view_kind_bits(d), 3u << 30) << "DXGI " << d;
    unsigned flagged = 0;
    for (uint32_t d = 0; d < 256; ++d)
        flagged += view_kind_bits(d) != 0;
    // Plus the stencil views 22, 47 and 120, which the fork never sees as
    // typed buffer views.
    EXPECT_EQ(flagged, 21u + 3u);
}

TEST(Format, PackedBitOrder) {
    // DXGI names channels from bit 0 up; Vulkan's packed formats from the top.
    EXPECT_EQ(format(85).vk, VK_FORMAT_R5G6B5_UNORM_PACK16);
    EXPECT_EQ(format(86).vk, VK_FORMAT_A1R5G5B5_UNORM_PACK16);
    EXPECT_EQ(format(115).vk, VK_FORMAT_A4R4G4B4_UNORM_PACK16);
    EXPECT_EQ(format(24).vk, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
    EXPECT_EQ(format(26).vk, VK_FORMAT_B10G11R11_UFLOAT_PACK32);
    EXPECT_EQ(format(67).vk, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32);
    EXPECT_EQ(format(88).swizzle, Swizzle::AlphaOne);
}

TEST(Format, Unknown) {
    for (uint32_t d : {0u, 66u, 68u, 69u, 89u, 100u, 114u, 116u, 117u, 189u, 190u, 191u, 192u, 0xffffffffu})
        EXPECT_EQ(format(d).vk, VK_FORMAT_UNDEFINED) << d;
}

TEST(Format, StandIns) {
    EXPECT_EQ(target_stand_in(115), VK_FORMAT_R8G8B8A8_UNORM);
    EXPECT_EQ(target_stand_in(67), VK_FORMAT_R16G16B16A16_SFLOAT);
    EXPECT_EQ(target_stand_in(118), VK_FORMAT_D24_UNORM_S8_UINT);
    EXPECT_EQ(target_stand_in(28), VK_FORMAT_R8G8B8A8_UNORM);
}

TEST(Format, RefusedFormatsUseStandIns) {
    const VkFormat refused[] = {VK_FORMAT_D16_UNORM_S8_UINT};
    set_refused_formats(refused);
    for (uint32_t d : {118u, 119u, 120u}) EXPECT_EQ(format(d).vk, VK_FORMAT_D24_UNORM_S8_UINT) << d;
    EXPECT_EQ(format(118).bytes, 3); // the title's layout is unchanged
    EXPECT_EQ(format(28).vk, VK_FORMAT_R8G8B8A8_UNORM);
    EXPECT_EQ(host_format(118, VK_FORMAT_D16_UNORM_S8_UINT), VK_FORMAT_D24_UNORM_S8_UINT);
    set_refused_formats({});
    EXPECT_EQ(format(118).vk, VK_FORMAT_D16_UNORM_S8_UINT);
}
