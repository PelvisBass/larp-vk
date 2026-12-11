// SPDX-License-Identifier: GPL-3.0-or-later
//
// D3D12 enhanced barriers → synchronization2 (barrier.hpp, specs/S2-sync.md).
// Dropping entries with a NONE sync follows larp
// crates/larp-gpu/src/barriers.rs @ 9135afc.

#include "larpvk/translate/barrier.hpp"

namespace larpvk::translate {

namespace {

constexpr VkPipelineStageFlags2 kVertexStages(const SyncStages& h) {
    VkPipelineStageFlags2 s = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    if (h.tessellation)
        s |= VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT | VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT;
    if (h.geometry) s |= VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT;
    if (h.task) s |= VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT;
    if (h.mesh) s |= VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT;
    return s;
}

constexpr VkPipelineStageFlags2 kRayStages(const SyncStages& h) {
    return h.ray_tracing ? VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR : 0;
}

// Vulkan Synchronization2 forbids any access bit whose supporting pipeline
// stage is absent from the companion stage mask (VUID 03900-03929). The
// title emits e.g. Sync=ALL_SHADING with Access=DEPTH_STENCIL_READ|SHADER_RESOURCE
// (196 times across 17 open-world frames). Widen the stage mask to include
// the minimal stage required by any requested access bit whenever stages != NONE.
constexpr VkPipelineStageFlags2 widen_stages_for_access(VkPipelineStageFlags2 stages, VkAccessFlags2 access,
                                                        const SyncStages& h) {
    if (stages == VK_PIPELINE_STAGE_2_NONE || access == VK_ACCESS_2_NONE) return stages;
    if (stages & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) return stages;
    const bool all_gfx = (stages & VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT) != 0;
    if (!all_gfx) {
        if ((access & VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT) &&
            !(stages & (VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT)))
            stages |= VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT;
        if ((access & VK_ACCESS_2_INDEX_READ_BIT) &&
            !(stages & (VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT)))
            stages |= VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
        if ((access & (VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT)) &&
            !(stages & VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT))
            stages |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        if ((access & (VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT)) &&
            !(stages & (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT)))
            stages |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        if ((access & VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT) && !(stages & VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT))
            stages |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
        if ((access & VK_ACCESS_2_FRAGMENT_SHADING_RATE_ATTACHMENT_READ_BIT_KHR) &&
            !(stages & VK_PIPELINE_STAGE_2_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR))
            stages |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
    }
    const VkPipelineStageFlags2 any_shader =
        kVertexStages(h) | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | kRayStages(h);
    if ((access & (VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT |
                   VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
                   VK_ACCESS_2_SHADER_READ_BIT)) &&
        !all_gfx && !(stages & any_shader))
        stages |= any_shader;
    if ((access & (VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT)) &&
        !(stages & (VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT |
                    VK_PIPELINE_STAGE_2_RESOLVE_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT)))
        stages |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    if (h.acceleration_structures) {
        if ((access & VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR) &&
            !(stages & VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR))
            stages |= VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        if ((access & VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR) &&
            !(stages & (VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR | any_shader)))
            stages |= VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
    }
    return stages;
}

} // namespace

VkPipelineStageFlags2 sync_stages(uint32_t sync, const SyncStages& h, uint32_t* unknown) {
    if (sync == 0) {
        if (unknown) *unknown = 0;
        return VK_PIPELINE_STAGE_2_NONE;
    }
    const VkPipelineStageFlags2 vertex = kVertexStages(h), ray = kRayStages(h);
    const VkPipelineStageFlags2 as_build = h.acceleration_structures ? VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR : 0;
    const VkPipelineStageFlags2 as_copy = h.acceleration_structures ? VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR : 0;
    struct Row {
        uint32_t bit;
        VkPipelineStageFlags2 stages;
    };
    const Row rows[] = {
        {0x1, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT},                    // ALL
        {0x2, VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT},                    // DRAW
        {0x4, VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT},                     // INDEX_INPUT
        {0x8, vertex},                                                  // VERTEX_SHADING
        {0x10, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT},                // PIXEL_SHADING
        {0x20, VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT}, // DEPTH_STENCIL
        {0x40, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT},        // RENDER_TARGET
        {0x80, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT},                 // COMPUTE_SHADING
        {0x100, ray},                                                   // RAYTRACING
        {0x200, VK_PIPELINE_STAGE_2_COPY_BIT},                          // COPY
        {0x400, VK_PIPELINE_STAGE_2_RESOLVE_BIT},                       // RESOLVE
        {0x800, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT},                 // EXECUTE_INDIRECT, PREDICATION
        {0x1000, vertex | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | ray}, // ALL_SHADING
        {0x2000, vertex | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | ray}, // NON_PIXEL_SHADING
        {0x4000, as_build},                                             // EMIT_RT_POSTBUILD_INFO
        {0x8000, VK_PIPELINE_STAGE_2_CLEAR_BIT},                        // CLEAR_UNORDERED_ACCESS_VIEW
        {0x800000, as_build},                                           // BUILD_RT_AS
        {0x1000000, as_copy},                                           // COPY_RT_AS
        {0x80000000u, 0},                                               // SPLIT: the caller's (S2 §3)
    };
    VkPipelineStageFlags2 s = 0;
    uint32_t left = sync;
    for (const Row& r : rows)
        if (sync & r.bit) {
            s |= r.stages;
            left &= ~r.bit;
        }
    if (unknown) *unknown = left;
    // A stage the device lacks, or a value this does not know: everything.
    return s == 0 || left ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : s;
}

VkAccessFlags2 access_flags(uint32_t access, const SyncStages& h, uint32_t* unknown) {
    if (unknown) *unknown = 0;
    if (access == 0) return VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT; // COMMON
    if (access & 0x80000000u) {                                                           // NO_ACCESS
        if (unknown) *unknown = access & 0x7fffffffu;
        return VK_ACCESS_2_NONE;
    }
    const VkAccessFlags2 as_read = h.acceleration_structures ? VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR : 0;
    const VkAccessFlags2 as_write = h.acceleration_structures ? VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR : 0;
    struct Row {
        uint32_t bit;
        VkAccessFlags2 flags;
    };
    // Shader reads include storage reads: raw views are storage buffers
    // and constant buffers are read by address (S1, S2 §4).
    const Row rows[] = {
        {0x1, VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT},                                                   // VERTEX_BUFFER
        {0x2, VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT},                      // CONSTANT_BUFFER
        {0x4, VK_ACCESS_2_INDEX_READ_BIT},                                                              // INDEX_BUFFER
        {0x8, VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT},          // RENDER_TARGET
        {0x10, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT},             // UNORDERED_ACCESS
        {0x20, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT}, // DS_WRITE
        {0x40, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT},                                          // DS_READ
        {0x80, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT}, // SHADER_RESOURCE
        {0x100, VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT},                                         // STREAM_OUTPUT
        {0x200, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT},                                                // INDIRECT_ARGUMENT, PREDICATION
        {0x400, VK_ACCESS_2_TRANSFER_WRITE_BIT},                                                       // COPY_DEST
        {0x800, VK_ACCESS_2_TRANSFER_READ_BIT},                                                        // COPY_SOURCE
        {0x1000, VK_ACCESS_2_TRANSFER_WRITE_BIT},                                                      // RESOLVE_DEST
        {0x2000, VK_ACCESS_2_TRANSFER_READ_BIT},                                                       // RESOLVE_SOURCE
        {0x4000, as_read | VK_ACCESS_2_SHADER_READ_BIT},                                               // RTAS_READ (ray queries read it too)
        {0x8000, as_write},                                                                            // RTAS_WRITE
        {0x10000, VK_ACCESS_2_FRAGMENT_SHADING_RATE_ATTACHMENT_READ_BIT_KHR},                          // SHADING_RATE_SOURCE
    };
    VkAccessFlags2 a = 0;
    uint32_t left = access;
    for (const Row& r : rows)
        if (access & r.bit) {
            a |= r.flags;
            left &= ~r.bit;
        }
    if (unknown) *unknown = left;
    if (left) a |= VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    return a;
}

VkImageLayout image_layout(int32_t layout, bool unified, bool* known) {
    if (known) *known = true;
    if (layout == -1) return VK_IMAGE_LAYOUT_UNDEFINED;
    if (layout < -1 || layout > 31) {
        if (known) *known = false;
        return VK_IMAGE_LAYOUT_GENERAL;
    }
    if (unified) return VK_IMAGE_LAYOUT_GENERAL;
    switch (layout) {
    case 2: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;           // RENDER_TARGET
    case 4: return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;   // DEPTH_STENCIL_WRITE
    case 5: return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;    // DEPTH_STENCIL_READ
    case 6: case 21: case 27: return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; // SHADER_RESOURCE (any queue)
    case 7: case 9: case 22: case 28: return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; // COPY_SOURCE, RESOLVE_SOURCE
    case 8: case 10: case 23: case 29: return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; // COPY_DEST, RESOLVE_DEST
    case 11: return VK_IMAGE_LAYOUT_FRAGMENT_SHADING_RATE_ATTACHMENT_OPTIMAL_KHR;
    // COMMON/PRESENT, GENERIC_READ, UNORDERED_ACCESS, the queue commons
    // and generic reads, video, and the console's 31 (the layer reads the
    // displayed frame from it with any access, as the fork has it).
    default: return VK_IMAGE_LAYOUT_GENERAL;
    }
}

bool global_barrier(uint32_t sync_before, uint32_t sync_after, uint32_t access_before, uint32_t access_after,
                    VkMemoryBarrier2& out, const SyncStages& have) {
    out = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    if (sync_before == 0 || sync_after == 0) return false;
    out.srcAccessMask = access_flags(access_before, have);
    out.dstAccessMask = access_flags(access_after, have);
    out.srcStageMask = widen_stages_for_access(sync_stages(sync_before, have), out.srcAccessMask, have);
    out.dstStageMask = widen_stages_for_access(sync_stages(sync_after, have), out.dstAccessMask, have);
    return true;
}

VkImageMemoryBarrier2 texture_barrier(uint32_t sync_before, uint32_t sync_after, uint32_t access_before,
                                      uint32_t access_after, int32_t layout_before, int32_t layout_after, bool discard,
                                      bool unified, const SyncStages& have) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcAccessMask = sync_before ? access_flags(access_before, have) : VK_ACCESS_2_NONE;
    b.dstAccessMask = sync_after ? access_flags(access_after, have) : VK_ACCESS_2_NONE;
    b.srcStageMask = widen_stages_for_access(sync_stages(sync_before, have), b.srcAccessMask, have);
    b.dstStageMask = widen_stages_for_access(sync_stages(sync_after, have), b.dstAccessMask, have);
    b.oldLayout = discard ? VK_IMAGE_LAYOUT_UNDEFINED : image_layout(layout_before, unified);
    b.newLayout = image_layout(layout_after, unified);
    // A texture's first barrier may leave UNDEFINED for itself (no
    // transition is possible into UNDEFINED).
    if (b.newLayout == VK_IMAGE_LAYOUT_UNDEFINED) b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    return b;
}

} // namespace larpvk::translate
