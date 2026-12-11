// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/copy.hpp"

#include <gtest/gtest.h>

#include "larpvk/translate/format.hpp"

using namespace larpvk::translate;

namespace {
constexpr uint32_t kRgba8 = 28; // DXGI_FORMAT_R8G8B8A8_UNORM
constexpr uint32_t kBc1 = 71;   // DXGI_FORMAT_BC1_UNORM
constexpr uint32_t kRgb32f = 6; // DXGI_FORMAT_R32G32B32_FLOAT
} // namespace

TEST(Copy, FormatsUsedHereAreKnown) {
    EXPECT_EQ(format(kRgba8).bytes, 4);
    EXPECT_EQ(format(kBc1).bytes, 8);
    EXPECT_EQ(format(kBc1).block, 4);
    EXPECT_EQ(format(kRgb32f).bytes, 12);
}

TEST(Copy, SplitSubresource) {
    const TextureShape t{256, 256, 6, 9, false};
    const Subresource s = split_subresource(t, 9 * 2 + 3);
    EXPECT_EQ(s.mip, 3u);
    EXPECT_EQ(s.layer, 2u);
    EXPECT_EQ(s.plane, 0u);
    EXPECT_EQ(split_subresource(t, 9 * 6).plane, 1u); // second plane (depth/stencil)
    const TextureShape v{64, 64, 32, 4, true};
    EXPECT_EQ(split_subresource(v, 2).layer, 0u); // 3D: no layers
    EXPECT_EQ(mip_extent(v, 2).depth, 8u);
    EXPECT_EQ(mip_extent(t, 20).width, 1u);
}

TEST(Copy, WholeFootprintToMip) {
    const PlacedFootprint fp{512, kRgba8, 64, 32, 1, 256};
    const TextureShape t{128, 64, 1, 2, false};
    const BufferImageCopyPlan p = buffer_to_image(fp, nullptr, t, 1, 0, 0, 0);
    ASSERT_TRUE(p.ok);
    EXPECT_EQ(p.region.bufferOffset, 512u);
    EXPECT_EQ(p.region.bufferRowLength, 64u);
    EXPECT_EQ(p.region.bufferImageHeight, 32u);
    EXPECT_EQ(p.region.imageSubresource.mipLevel, 1u);
    EXPECT_EQ(p.region.imageExtent.width, 64u);
    EXPECT_EQ(p.region.imageExtent.height, 32u);
    EXPECT_EQ(p.bytes, 31u * 256u + 64u * 4u);
}

TEST(Copy, SourceBoxMovesBufferOffset) {
    // Box (8, 4, 0)-(24, 12, 1) of a 64x32 RGBA8 footprint, pitch 512.
    const PlacedFootprint fp{1024, kRgba8, 64, 32, 1, 512};
    const CopyBox box{8, 4, 0, 24, 12, 1};
    const TextureShape t{256, 256, 1, 1, false};
    const BufferImageCopyPlan p = buffer_to_image(fp, &box, t, 0, 100, 50, 0);
    ASSERT_TRUE(p.ok);
    EXPECT_EQ(p.region.bufferOffset, 1024u + 4u * 512u + 8u * 4u);
    EXPECT_EQ(p.region.bufferRowLength, 128u); // pitch in texels, not the box width
    EXPECT_EQ(p.region.imageOffset.x, 100);
    EXPECT_EQ(p.region.imageExtent.width, 16u);
    EXPECT_EQ(p.region.imageExtent.height, 8u);
    EXPECT_EQ(p.bytes, 7u * 512u + 16u * 4u);
}

TEST(Copy, ClampsToDestinationMip) {
    const PlacedFootprint fp{0, kRgba8, 64, 64, 1, 256};
    const TextureShape t{40, 40, 1, 1, false};
    const BufferImageCopyPlan p = buffer_to_image(fp, nullptr, t, 0, 8, 8, 0);
    ASSERT_TRUE(p.ok);
    EXPECT_EQ(p.region.imageExtent.width, 32u);
    EXPECT_EQ(p.region.imageExtent.height, 32u);
    EXPECT_FALSE(buffer_to_image(fp, nullptr, t, 0, 40, 0, 0).ok); // starts outside
}

TEST(Copy, BlockCompressedRowsAndAlignment) {
    // 64x64 BC1: 16 blocks of 8 bytes = 128 bytes per row of blocks.
    const PlacedFootprint fp{0, kBc1, 64, 64, 1, 256};
    const TextureShape t{64, 64, 1, 1, false};
    const CopyBox box{16, 8, 0, 32, 24, 1};
    const BufferImageCopyPlan p = buffer_to_image(fp, &box, t, 0, 0, 0, 0);
    ASSERT_TRUE(p.ok);
    EXPECT_EQ(p.region.bufferOffset, 2u * 256u + 4u * 8u); // block row 2, block column 4
    EXPECT_EQ(p.region.bufferRowLength, 128u);             // 32 blocks * 4 texels
    EXPECT_EQ(p.region.bufferImageHeight, 64u);
    EXPECT_EQ(p.bytes, 3u * 256u + 4u * 8u);
    EXPECT_FALSE(buffer_to_image(fp, &box, t, 0, 2, 0, 0).ok); // not on a block boundary
}

TEST(Copy, RowPitchNotWholeElementsIsRefused) {
    // 12-byte texels at D3D12's 256-byte pitch: no bufferRowLength fits.
    const PlacedFootprint fp{0, kRgb32f, 16, 4, 1, 256};
    const TextureShape t{16, 4, 1, 1, false};
    EXPECT_FALSE(buffer_to_image(fp, nullptr, t, 0, 0, 0, 0).ok);
    const PlacedFootprint fp2{0, kRgb32f, 16, 4, 1, 384}; // 32 texels
    EXPECT_TRUE(buffer_to_image(fp2, nullptr, t, 0, 0, 0, 0).ok);
}

TEST(Copy, VolumeSlicesUseSlicePitch) {
    const PlacedFootprint fp{0, kRgba8, 16, 16, 8, 256};
    const TextureShape t{16, 16, 8, 1, true};
    const CopyBox box{0, 0, 2, 16, 16, 5};
    const BufferImageCopyPlan p = buffer_to_image(fp, &box, t, 0, 0, 0, 0);
    ASSERT_TRUE(p.ok);
    EXPECT_EQ(p.region.bufferOffset, 2u * 16u * 256u);
    EXPECT_EQ(p.region.imageExtent.depth, 3u);
    EXPECT_EQ(p.bytes, 2u * 16u * 256u + 15u * 256u + 64u);
}

TEST(Copy, ImageToBufferPlacesInsideFootprint) {
    const TextureShape t{128, 128, 4, 1, false};
    const PlacedFootprint fp{4096, kRgba8, 64, 64, 1, 256};
    const CopyBox box{32, 32, 0, 128, 128, 1};
    const BufferImageCopyPlan p = image_to_buffer(t, 3, &box, fp, 16, 8, 0);
    ASSERT_TRUE(p.ok);
    EXPECT_EQ(p.sub.layer, 3u);
    EXPECT_EQ(p.region.imageOffset.x, 32);
    EXPECT_EQ(p.region.bufferOffset, 4096u + 8u * 256u + 16u * 4u);
    EXPECT_EQ(p.region.imageExtent.width, 48u);  // clamped to footprint: 64 - 16
    EXPECT_EQ(p.region.imageExtent.height, 56u); // 64 - 8
}

TEST(Copy, EmptyBoxIsRefused) {
    const PlacedFootprint fp{0, kRgba8, 16, 16, 1, 256};
    const TextureShape t{16, 16, 1, 1, false};
    const CopyBox box{4, 4, 0, 4, 8, 1};
    EXPECT_FALSE(buffer_to_image(fp, &box, t, 0, 0, 0, 0).ok);
}
