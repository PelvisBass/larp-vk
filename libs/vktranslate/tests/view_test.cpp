// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/view.hpp"

#include <gtest/gtest.h>

#include <bit>

using namespace larpvk::translate;

namespace {

Resource tex2d(uint32_t fmt, uint32_t flags, uint32_t layers = 1, uint32_t mips = 1) {
    return {3, 256, 128, layers, mips, fmt, 1, flags};
}

std::array<uint32_t, 10> srv(uint32_t fmt, uint32_t dim, std::initializer_list<uint32_t> u,
                             uint32_t mapping = 0x1688) {
    std::array<uint32_t, 10> d{fmt, dim, mapping, 0};
    size_t i = 4;
    for (uint32_t x : u) d[i++] = x;
    return d;
}

} // namespace

TEST(Image, DepthFamilyBecomesDepthFormat) {
    EXPECT_EQ(image_for(tex2d(39, kAllowDepthStencil)).info.format, VK_FORMAT_D32_SFLOAT);  // R32_TYPELESS
    EXPECT_EQ(image_for(tex2d(53, kAllowDepthStencil)).info.format, VK_FORMAT_D16_UNORM);   // R16_TYPELESS
    EXPECT_EQ(image_for(tex2d(44, kAllowDepthStencil)).info.format, VK_FORMAT_D24_UNORM_S8_UINT);
    EXPECT_EQ(image_for(tex2d(19, kAllowDepthStencil)).info.format, VK_FORMAT_D32_SFLOAT_S8_UINT);
    // Without the depth flag a typeless family stays colour, and mutable.
    const Image c = image_for(tex2d(39, 0));
    EXPECT_EQ(c.info.format, VK_FORMAT_R32_UINT);
    EXPECT_TRUE(c.info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    EXPECT_FALSE(image_for(tex2d(28, 0)).info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    const Image d = image_for(tex2d(39, kAllowDepthStencil));
    EXPECT_TRUE(d.info.usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    EXPECT_FALSE(d.info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
}

TEST(Image, ShapeAndUsage) {
    Resource r{3, 1000, 600, 12, 0, 10, 1, kAllowRenderTarget | kAllowUnorderedAccess};
    const Image im = image_for(r);
    EXPECT_EQ(im.info.mipLevels, 10u); // 1000 -> full chain
    EXPECT_EQ(im.info.arrayLayers, 12u);
    EXPECT_TRUE(im.info.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT);
    EXPECT_TRUE(im.info.usage & VK_IMAGE_USAGE_STORAGE_BIT);
    EXPECT_TRUE(im.info.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    Resource v{4, 64, 64, 32, 1, 28, 1, 0};
    const Image vol = image_for(v);
    EXPECT_EQ(vol.info.imageType, VK_IMAGE_TYPE_3D);
    EXPECT_EQ(vol.info.extent.depth, 32u);
    EXPECT_EQ(vol.info.arrayLayers, 1u);
}

TEST(SrvView, DepthAndStencilAspects) {
    const Resource ds = tex2d(44, kAllowDepthStencil);
    const auto dv = srv(46, 4, {0, 1, 0, 0});
    const auto depth = srv_view(ds, &dv);
    EXPECT_EQ(depth.info.format, VK_FORMAT_D24_UNORM_S8_UINT);
    EXPECT_EQ(depth.info.subresourceRange.aspectMask, VK_IMAGE_ASPECT_DEPTH_BIT);
    const auto st = srv(47, 4, {0, 1, 1, 0});
    const auto stencil = srv_view(ds, &st);
    EXPECT_EQ(stencil.info.subresourceRange.aspectMask, VK_IMAGE_ASPECT_STENCIL_BIT);
    // D3D reads stencil in G.
    EXPECT_EQ(stencil.info.components.g, VK_COMPONENT_SWIZZLE_R);
    const auto r32 = srv(41, 4, {0, 1, 0, 0});
    const auto d32 = srv_view(tex2d(39, kAllowDepthStencil), &r32);
    EXPECT_EQ(d32.info.format, VK_FORMAT_D32_SFLOAT);
    EXPECT_EQ(d32.info.subresourceRange.aspectMask, VK_IMAGE_ASPECT_DEPTH_BIT);
}

TEST(SrvView, RangesAndMapping) {
    const Resource r = tex2d(27, 0, 24, 8);
    const auto cube_array = srv(28, 10, {2, 0xffffffffu, 6, 3, std::bit_cast<uint32_t>(1.5f)});
    const auto v = srv_view(r, &cube_array);
    EXPECT_EQ(v.info.viewType, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY);
    EXPECT_EQ(v.info.format, VK_FORMAT_R8G8B8A8_UNORM);
    EXPECT_EQ(v.info.subresourceRange.baseMipLevel, 2u);
    EXPECT_EQ(v.info.subresourceRange.levelCount, VK_REMAINING_MIP_LEVELS);
    EXPECT_EQ(v.info.subresourceRange.baseArrayLayer, 6u);
    EXPECT_EQ(v.info.subresourceRange.layerCount, 18u);
    EXPECT_FLOAT_EQ(v.min_lod, 1.5f);
    EXPECT_EQ(v.usage, VkImageUsageFlags(VK_IMAGE_USAGE_SAMPLED_BIT));
    // BGRA mapping (2,1,0,3) and forced values (4 = 0, 5 = 1).
    const uint32_t m = 2 | 1 << 3 | 0 << 6 | 5 << 9 | 1 << 12;
    const auto mapped = srv(28, 4, {0, 1, 0, 0}, m);
    const auto w = srv_view(r, &mapped);
    EXPECT_EQ(w.info.components.r, VK_COMPONENT_SWIZZLE_B);
    EXPECT_EQ(w.info.components.b, VK_COMPONENT_SWIZZLE_R);
    EXPECT_EQ(w.info.components.a, VK_COMPONENT_SWIZZLE_ONE);
}

TEST(SrvView, XChannelReadsOne) {
    const auto v = srv_view(tex2d(88, 0), nullptr);
    EXPECT_EQ(v.info.format, VK_FORMAT_B8G8R8A8_UNORM);
    EXPECT_EQ(v.info.components.a, VK_COMPONENT_SWIZZLE_ONE);
}

TEST(UavView, SlicedVolume) {
    const Resource vol{4, 64, 64, 32, 3, 10, 1, kAllowUnorderedAccess};
    std::array<uint32_t, 10> d{10, 8, 1, 4, 8};
    const auto v = uav_view(vol, &d);
    EXPECT_EQ(v.info.viewType, VK_IMAGE_VIEW_TYPE_3D);
    EXPECT_EQ(v.info.subresourceRange.baseMipLevel, 1u);
    EXPECT_EQ(v.info.subresourceRange.levelCount, 1u);
    EXPECT_TRUE(v.sliced);
    EXPECT_EQ(v.first_w_slice, 4u);
    EXPECT_EQ(v.w_slices, 8u);
    d = {10, 8, 1, 0, 0xffffffffu};
    EXPECT_FALSE(uav_view(vol, &d).sliced); // mip 1 has 16 slices: all of them
}

TEST(RtvView, TypelessSrgbAnd3dSlices) {
    // Capture T's G-buffer target 0: R8G8B8A8_TYPELESS rendered through R8G8B8A8_UNORM_SRGB.
    const Resource rt = tex2d(27, kAllowRenderTarget);
    const std::array<uint32_t, 6> srgb{29, 4, 0, 0, 0, 0};
    const auto v = rtv_view(rt, &srgb);
    EXPECT_TRUE(v.ok);
    EXPECT_EQ(v.info.format, VK_FORMAT_R8G8B8A8_SRGB);
    EXPECT_EQ(v.info.viewType, VK_IMAGE_VIEW_TYPE_2D);
    EXPECT_EQ(v.info.subresourceRange.aspectMask, VK_IMAGE_ASPECT_COLOR_BIT);
    EXPECT_EQ(v.info.subresourceRange.levelCount, 1u);
    EXPECT_EQ(v.info.subresourceRange.layerCount, 1u);
    EXPECT_EQ(v.usage, VkImageUsageFlags(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));

    // 3D render target: image_for adds 2D_ARRAY_COMPATIBLE, rtv_view maps W slices to array layers.
    const Resource vol{4, 64, 64, 32, 3, 10, 1, kAllowRenderTarget};
    EXPECT_TRUE(image_for(vol).info.flags & VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT);
    const std::array<uint32_t, 6> slice{10, 8, 1, 4, 6, 0};
    const auto w = rtv_view(vol, &slice);
    EXPECT_TRUE(w.ok);
    EXPECT_EQ(w.info.viewType, VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    EXPECT_EQ(w.info.subresourceRange.baseMipLevel, 1u);
    EXPECT_EQ(w.info.subresourceRange.baseArrayLayer, 4u);
    EXPECT_EQ(w.info.subresourceRange.layerCount, 6u);
}

TEST(DsvView, TypelessDepthAndReadOnlyFlags) {
    // All four real game depth resource formats (19, 39, 44, 53) resolve cleanly.
    const auto d32 = dsv_view(tex2d(39, kAllowDepthStencil), nullptr);
    EXPECT_TRUE(d32.ok);
    EXPECT_EQ(d32.info.format, VK_FORMAT_D32_SFLOAT);
    EXPECT_EQ(d32.info.subresourceRange.aspectMask, VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT));
    EXPECT_EQ(d32.usage, VkImageUsageFlags(VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT));

    const auto d16 = dsv_view(tex2d(53, kAllowDepthStencil), nullptr);
    EXPECT_TRUE(d16.ok);
    EXPECT_EQ(d16.info.format, VK_FORMAT_D16_UNORM);
    EXPECT_EQ(d16.info.subresourceRange.aspectMask, VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT));

    // D32_SFLOAT_S8_UINT with READ_ONLY_DEPTH (bit 0) and array slice.
    const Resource ds = tex2d(19, kAllowDepthStencil, 6, 1);
    const std::array<uint32_t, 6> ro{20, 4, 0x1, 0, 2, 1};
    const auto v = dsv_view(ds, &ro);
    EXPECT_TRUE(v.ok);
    EXPECT_EQ(v.info.format, VK_FORMAT_D32_SFLOAT_S8_UINT);
    EXPECT_EQ(v.info.viewType, VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    EXPECT_EQ(v.info.subresourceRange.aspectMask,
              VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT));
    EXPECT_EQ(v.info.subresourceRange.baseArrayLayer, 2u);
    EXPECT_EQ(v.info.subresourceRange.layerCount, 1u);
    EXPECT_TRUE(v.read_only_depth);
    EXPECT_FALSE(v.read_only_stencil);
}

TEST(Image, IntegerUavImagesMayBeViewedAsPackedFormats) {
    // R32_UINT written through a UAV, read back as R9G9B9E5.
    EXPECT_TRUE(image_for(tex2d(42, kAllowUnorderedAccess)).info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    EXPECT_FALSE(image_for(tex2d(42, 0)).info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    EXPECT_FALSE(image_for(tex2d(28, kAllowUnorderedAccess)).info.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
}
