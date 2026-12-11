// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/barrier.hpp"

#include <gtest/gtest.h>

using namespace larpvk::translate;

namespace {
// D3D12 values (specs/S2-sync.md §2).
constexpr uint32_t kSyncNone = 0, kSyncAll = 0x1, kSyncVertex = 0x8, kSyncRenderTarget = 0x40, kSyncCompute = 0x80,
                   kSyncRaytracing = 0x100, kSyncIndirect = 0x800, kSyncAllShading = 0x1000, kSyncNonPixel = 0x2000;
constexpr uint32_t kAccCommon = 0, kAccRenderTarget = 0x8, kAccUav = 0x10, kAccSrv = 0x80, kAccIndirect = 0x200,
                   kAccNoAccess = 0x80000000u;
constexpr int32_t kLayoutUndefined = -1, kLayoutRenderTarget = 2, kLayoutUav = 3, kLayoutDsWrite = 4, kLayoutSrv = 6,
                  kLayoutDirectGenericRead = 19;
} // namespace

// The game's most frequent entry: compute or draws write, then read.
TEST(Barrier, GameTopPairs) {
    VkMemoryBarrier2 g;
    ASSERT_TRUE(global_barrier(kSyncAllShading, kSyncAllShading, kAccUav, kAccSrv, g));
    const VkPipelineStageFlags2 shading = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT |
                                          VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                          VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    EXPECT_EQ(g.srcStageMask, shading);
    EXPECT_EQ(g.dstStageMask, shading);
    EXPECT_EQ(g.srcAccessMask, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    // A shader-resource read covers raw views (storage buffers) too.
    EXPECT_TRUE(g.dstAccessMask & VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    EXPECT_TRUE(g.dstAccessMask & VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    // Written by shaders, then read as indirect arguments.
    ASSERT_TRUE(global_barrier(kSyncAllShading, kSyncIndirect, kAccUav, kAccIndirect, g));
    EXPECT_EQ(g.dstStageMask, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT);
    EXPECT_EQ(g.dstAccessMask, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);

    // NONE on either side orders nothing: dropped, as the fork drops it.
    EXPECT_FALSE(global_barrier(kSyncNone, kSyncAllShading, kAccNoAccess, kAccUav, g));
    EXPECT_FALSE(global_barrier(kSyncAllShading, kSyncNone, kAccSrv, kAccNoAccess, g));
}

TEST(Barrier, StagesTheDeviceLacks) {
    // Mesh pipelines: vertex shading includes task and mesh stages.
    EXPECT_TRUE(sync_stages(kSyncVertex) & VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT);
    // Geometry and tessellation only where enabled.
    EXPECT_FALSE(sync_stages(kSyncVertex) & VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT);
    SyncStages all;
    all.geometry = all.tessellation = all.ray_tracing = true;
    EXPECT_TRUE(sync_stages(kSyncVertex, all) & VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT);
    EXPECT_TRUE(sync_stages(kSyncNonPixel, all) & VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR);
    EXPECT_FALSE(sync_stages(kSyncNonPixel, all) & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT);
    // Ray tracing shading on a device without ray tracing pipelines: no
    // stage stands for it, so everything is waited for.
    EXPECT_EQ(sync_stages(kSyncRaytracing), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    EXPECT_EQ(sync_stages(kSyncAll), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    EXPECT_EQ(sync_stages(kSyncNone), VK_PIPELINE_STAGE_2_NONE);
}

TEST(Barrier, UnknownBitsAreReportedAndCovered) {
    uint32_t unknown = 0;
    EXPECT_EQ(sync_stages(kSyncCompute | 0x20000000u, {}, &unknown), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    EXPECT_EQ(unknown, 0x20000000u);
    const VkAccessFlags2 a = access_flags(kAccSrv | 0x40000000u, {}, &unknown);
    EXPECT_EQ(unknown, 0x40000000u);
    EXPECT_TRUE(a & VK_ACCESS_2_MEMORY_WRITE_BIT);
    EXPECT_EQ(access_flags(kAccCommon), VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    EXPECT_EQ(access_flags(kAccNoAccess), VK_ACCESS_2_NONE);
    bool known = true;
    EXPECT_EQ(image_layout(77, false, &known), VK_IMAGE_LAYOUT_GENERAL);
    EXPECT_FALSE(known);
}

TEST(Barrier, LayoutsUnifiedAndExplicit) {
    // Unified: everything GENERAL but UNDEFINED.
    for (int32_t l : {kLayoutRenderTarget, kLayoutUav, kLayoutDsWrite, kLayoutSrv, kLayoutDirectGenericRead, 31})
        EXPECT_EQ(image_layout(l, true), VK_IMAGE_LAYOUT_GENERAL) << l;
    EXPECT_EQ(image_layout(kLayoutUndefined, true), VK_IMAGE_LAYOUT_UNDEFINED);
    // Explicit: optimal layouts where one fits.
    EXPECT_EQ(image_layout(kLayoutRenderTarget, false), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    EXPECT_EQ(image_layout(kLayoutDsWrite, false), VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    EXPECT_EQ(image_layout(kLayoutSrv, false), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    EXPECT_EQ(image_layout(27, false), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); // compute queue's
    // The title's unordered access while in DIRECT_QUEUE_GENERIC_READ
    // (about 81 uses a frame) is valid because both are GENERAL.
    EXPECT_EQ(image_layout(kLayoutDirectGenericRead, false), VK_IMAGE_LAYOUT_GENERAL);
    EXPECT_EQ(image_layout(kLayoutUav, false), VK_IMAGE_LAYOUT_GENERAL);
}

TEST(Barrier, TextureEntries) {
    // A render target read by shaders afterwards, unified.
    VkImageMemoryBarrier2 b = texture_barrier(kSyncRenderTarget, kSyncAllShading, kAccRenderTarget, kAccSrv,
                                              kLayoutRenderTarget, kLayoutSrv, false, true);
    EXPECT_EQ(b.srcStageMask, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
    EXPECT_EQ(b.oldLayout, VK_IMAGE_LAYOUT_GENERAL);
    EXPECT_EQ(b.newLayout, VK_IMAGE_LAYOUT_GENERAL);
    EXPECT_EQ(b.srcQueueFamilyIndex, VK_QUEUE_FAMILY_IGNORED);
    // Explicit layouts transition.
    b = texture_barrier(kSyncRenderTarget, kSyncAllShading, kAccRenderTarget, kAccSrv, kLayoutRenderTarget, kLayoutSrv,
                        false, false);
    EXPECT_EQ(b.oldLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    EXPECT_EQ(b.newLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    // First use: nothing before, the contents undefined.
    b = texture_barrier(kSyncNone, kSyncRenderTarget, kAccNoAccess, kAccRenderTarget, kLayoutUndefined,
                        kLayoutRenderTarget, false, true);
    EXPECT_EQ(b.srcStageMask, VK_PIPELINE_STAGE_2_NONE);
    EXPECT_EQ(b.srcAccessMask, VK_ACCESS_2_NONE);
    EXPECT_EQ(b.oldLayout, VK_IMAGE_LAYOUT_UNDEFINED);
    EXPECT_EQ(b.newLayout, VK_IMAGE_LAYOUT_GENERAL);
    // Discard: the old contents are not kept whatever the layout said.
    b = texture_barrier(kSyncAllShading, kSyncAllShading, kAccSrv, kAccUav, kLayoutSrv, kLayoutUav, true, true);
    EXPECT_EQ(b.oldLayout, VK_IMAGE_LAYOUT_UNDEFINED);
    // UNDEFINED is never a new layout.
    b = texture_barrier(kSyncAllShading, kSyncNone, kAccSrv, kAccNoAccess, kLayoutSrv, kLayoutUndefined, false, true);
    EXPECT_EQ(b.newLayout, VK_IMAGE_LAYOUT_GENERAL);
}

// Real gameplay barriers occasionally pair an access bit whose supporting
// Vulkan stage is absent from the D3D12 sync mask (e.g. ALL_SHADING with
// DEPTH_STENCIL_READ|SHADER_RESOURCE, seen 196 times across 17 frames).
// Vulkan Synchronization2 VUIDs 03900-03929 require a matching stage bit.
TEST(Barrier, StageWidenedForAccessLegality) {
    constexpr uint32_t kAccVertexBuf = 0x1, kAccDsRead = 0x40;
    // Title emits DEPTH_STENCIL>ALL_SHADING with DEPTH_STENCIL_WRITE>DEPTH_STENCIL_READ|SHADER_RESOURCE.
    VkImageMemoryBarrier2 b = texture_barrier(0x20, kSyncAllShading, 0x20, kAccDsRead | kAccSrv,
                                              kLayoutDsWrite, kLayoutDirectGenericRead, false, true);
    EXPECT_TRUE(b.dstAccessMask & VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
    EXPECT_TRUE(b.dstStageMask & VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT);
    EXPECT_TRUE(b.dstStageMask & VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT);
    EXPECT_TRUE(b.dstStageMask & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT);

    // Same on src side: ALL_SHADING with DEPTH_STENCIL_READ|SHADER_RESOURCE -> NONE / NO_ACCESS.
    b = texture_barrier(kSyncAllShading, kSyncNone, kAccDsRead | kAccSrv, kAccNoAccess,
                        kLayoutDirectGenericRead, kLayoutUndefined, false, true);
    EXPECT_TRUE(b.srcStageMask & VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT);
    EXPECT_EQ(b.dstStageMask, VK_PIPELINE_STAGE_2_NONE);
    EXPECT_EQ(b.dstAccessMask, VK_ACCESS_2_NONE);

    // VERTEX_SHADING with VERTEX_BUFFER widens to include VERTEX_ATTRIBUTE_INPUT_BIT.
    VkMemoryBarrier2 g;
    ASSERT_TRUE(global_barrier(kSyncVertex, kSyncAllShading, kAccVertexBuf, kAccUav, g));
    EXPECT_TRUE(g.srcStageMask & VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT);
}
