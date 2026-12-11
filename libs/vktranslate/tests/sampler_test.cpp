// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/sampler.hpp"

#include <gtest/gtest.h>

#include <bit>

using namespace larpvk::translate;

namespace {

// Packs SQ_IMG_SAMP_WORD0-3 from fields (positions: Mesa gfx10-rsrc.json).
struct Words {
    uint32_t clamp_x = 0, clamp_y = 0, clamp_z = 0, aniso = 0, compare = 0, unnorm = 0, filter_mode = 0;
    uint32_t min_lod = 0, max_lod = 0;
    int32_t bias = 0;
    uint32_t mag = 0, min = 0, z = 0, mip = 0;
    uint32_t border_ptr = 0, border_type = 0;
    std::array<uint32_t, 4> pack() const {
        return {clamp_x | clamp_y << 3 | clamp_z << 6 | aniso << 9 | compare << 12 | unnorm << 15 | filter_mode << 29,
                min_lod | max_lod << 12,
                (static_cast<uint32_t>(bias) & 0x3fffu) | mag << 20 | min << 22 | z << 24 | mip << 26,
                border_ptr | border_type << 30};
    }
};

// The RTX 5070's limits.
constexpr SamplerLimits nv{15.0f, 16.0f};

} // namespace

TEST(SamplerWords, TrilinearWrap) {
    Words w;
    w.mag = w.min = 1;
    w.mip = 2;
    w.max_lod = 15 * 256 + 128; // 15.5
    w.bias = -3 * 256 - 64;     // -3.25
    w.min_lod = 1 * 256;        // 1.0
    const Sampler s = sampler_from_words(w.pack(), nv);
    EXPECT_EQ(s.info.magFilter, VK_FILTER_LINEAR);
    EXPECT_EQ(s.info.minFilter, VK_FILTER_LINEAR);
    EXPECT_EQ(s.info.mipmapMode, VK_SAMPLER_MIPMAP_MODE_LINEAR);
    EXPECT_EQ(s.info.addressModeU, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    EXPECT_FLOAT_EQ(s.info.minLod, 1.0f);
    EXPECT_FLOAT_EQ(s.info.maxLod, 15.5f);
    EXPECT_FLOAT_EQ(s.info.mipLodBias, -3.25f);
    EXPECT_FALSE(s.info.compareEnable);
    EXPECT_TRUE(s.exact);
}

TEST(SamplerWords, AddressModes) {
    Words w;
    w.clamp_x = 2;
    w.clamp_y = 3;
    w.clamp_z = 6;
    Sampler s = sampler_from_words(w.pack(), nv);
    EXPECT_EQ(s.info.addressModeU, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    EXPECT_EQ(s.info.addressModeV, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE);
    EXPECT_EQ(s.info.addressModeW, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
    EXPECT_TRUE(s.exact);
    w.clamp_x = 4; // half border
    s = sampler_from_words(w.pack(), nv);
    EXPECT_FALSE(s.exact);
}

TEST(SamplerWords, NoMipsSamplesBaseLevel) {
    Words w;
    w.min = 1;
    w.max_lod = 10 * 256;
    const Sampler s = sampler_from_words(w.pack(), nv);
    EXPECT_FLOAT_EQ(s.info.minLod, 0.0f);
    EXPECT_FLOAT_EQ(s.info.maxLod, 0.25f);
    EXPECT_EQ(s.info.mipmapMode, VK_SAMPLER_MIPMAP_MODE_NEAREST);
}

TEST(SamplerWords, AnisoCompareReductionBorder) {
    Words w;
    w.mag = w.min = 3;
    w.aniso = 4;
    w.compare = 3; // LESSEQUAL
    w.filter_mode = 2;
    w.border_type = 3;
    w.border_ptr = 77;
    const Sampler s = sampler_from_words(w.pack(), nv);
    EXPECT_TRUE(s.info.anisotropyEnable);
    EXPECT_FLOAT_EQ(s.info.maxAnisotropy, 16.0f);
    EXPECT_EQ(s.compare, VK_COMPARE_OP_LESS_OR_EQUAL);
    EXPECT_FALSE(s.info.compareEnable); // the instruction compares
    EXPECT_EQ(s.reduction, VK_SAMPLER_REDUCTION_MODE_MAX);
    EXPECT_TRUE(s.custom_border);
    EXPECT_EQ(s.border_index, 77u);
}

TEST(SamplerWords, UnnormalizedMeetsVulkanLimits) {
    Words w;
    w.unnorm = 1;
    w.mag = 1;
    w.mip = 2;
    w.max_lod = 4 * 256;
    w.clamp_x = 2;
    w.clamp_y = 2;
    const Sampler s = sampler_from_words(w.pack(), nv);
    EXPECT_TRUE(s.info.unnormalizedCoordinates);
    EXPECT_EQ(s.info.minFilter, s.info.magFilter);
    EXPECT_FLOAT_EQ(s.info.maxLod, 0.0f);
    EXPECT_EQ(s.info.mipmapMode, VK_SAMPLER_MIPMAP_MODE_NEAREST);
    EXPECT_FALSE(s.exact); // min was point, mag linear
}

TEST(SamplerD3D12, ComparisonLinear) {
    D3D12SamplerDesc d{};
    d.filter = 0x95; // COMPARISON_MIN_MAG_MIP_LINEAR
    d.address_u = d.address_v = d.address_w = 3;
    d.comparison_func = 4; // LESS_EQUAL
    d.max_lod = 3.4e38f;
    const Sampler s = sampler_from_d3d12(d, nv);
    EXPECT_EQ(s.info.minFilter, VK_FILTER_LINEAR);
    EXPECT_EQ(s.info.mipmapMode, VK_SAMPLER_MIPMAP_MODE_LINEAR);
    EXPECT_TRUE(s.info.compareEnable);
    EXPECT_EQ(s.info.compareOp, VK_COMPARE_OP_LESS_OR_EQUAL);
    EXPECT_EQ(s.info.addressModeU, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    EXPECT_EQ(s.reduction, VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE);
}

TEST(SamplerD3D12, AnisoMinimumBorder) {
    D3D12SamplerDesc d{};
    d.filter = 0x155; // MINIMUM_ANISOTROPIC
    d.max_anisotropy = 32;
    d.address_u = 4;
    d.address_v = 5;
    d.address_w = 1;
    d.border_color[0] = 0.5f;
    d.border_color[3] = 1.0f;
    const Sampler s = sampler_from_d3d12(d, nv);
    EXPECT_TRUE(s.info.anisotropyEnable);
    EXPECT_FLOAT_EQ(s.info.maxAnisotropy, 16.0f);
    EXPECT_EQ(s.reduction, VK_SAMPLER_REDUCTION_MODE_MIN);
    EXPECT_FALSE(s.info.compareEnable);
    EXPECT_EQ(s.info.addressModeU, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
    EXPECT_EQ(s.info.addressModeV, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE);
    EXPECT_TRUE(s.custom_border);
    EXPECT_FLOAT_EQ(s.border.float32[0], 0.5f);
}

TEST(SamplerD3D12, StandardBorders) {
    D3D12SamplerDesc d{};
    d.border_color[3] = 1.0f;
    EXPECT_EQ(sampler_from_d3d12(d, nv).info.borderColor, VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK);
    d.border_color[0] = d.border_color[1] = d.border_color[2] = 1.0f;
    EXPECT_EQ(sampler_from_d3d12(d, nv).info.borderColor, VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE);
}

TEST(SamplerWords, BiasPastTheDeviceLimitIsClamped) {
    Words w;
    w.bias = 31 * 256; // the field's range reaches 32
    const Sampler s = sampler_from_words(w.pack(), nv);
    EXPECT_FLOAT_EQ(s.info.mipLodBias, 15.0f);
    EXPECT_FALSE(s.exact);
}

TEST(SamplerConsole, Fields) {
    std::array<uint32_t, 27> w{};
    w[1] = 1;  // bilinear
    w[2] = 3;  // anisotropic bilinear
    w[3] = 2;  // linear mips
    w[5] = 1;  // minimum
    w[6] = 3;  // clamp
    w[7] = 4;  // border
    w[8] = 1;  // wrap
    w[9] = std::bit_cast<uint32_t>(0.5f);
    w[10] = std::bit_cast<uint32_t>(12.0f);
    w[11] = std::bit_cast<uint32_t>(-1.5f);
    w[13] = 8;
    w[16] = 4; // LESS_EQUAL
    w[20] = std::bit_cast<uint32_t>(1.0f); // opaque black
    const Sampler s = sampler_from_console(w, nv);
    EXPECT_EQ(s.info.magFilter, VK_FILTER_LINEAR);
    EXPECT_EQ(s.info.minFilter, VK_FILTER_LINEAR);
    EXPECT_TRUE(s.info.anisotropyEnable);
    EXPECT_FLOAT_EQ(s.info.maxAnisotropy, 8.0f);
    EXPECT_EQ(s.info.mipmapMode, VK_SAMPLER_MIPMAP_MODE_LINEAR);
    EXPECT_EQ(s.reduction, VK_SAMPLER_REDUCTION_MODE_MIN);
    EXPECT_EQ(s.info.addressModeU, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    EXPECT_EQ(s.info.addressModeV, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
    EXPECT_FLOAT_EQ(s.info.minLod, 0.5f);
    EXPECT_FLOAT_EQ(s.info.maxLod, 12.0f);
    EXPECT_FLOAT_EQ(s.info.mipLodBias, -1.5f);
    EXPECT_EQ(s.compare, VK_COMPARE_OP_LESS_OR_EQUAL);
    EXPECT_FALSE(s.info.compareEnable);
    EXPECT_EQ(s.info.borderColor, VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK);
    EXPECT_TRUE(s.exact);
}
