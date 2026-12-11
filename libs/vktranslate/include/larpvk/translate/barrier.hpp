// SPDX-License-Identifier: GPL-3.0-or-later
//
// D3D12 enhanced barriers (the title's BarrierX groups) as
// synchronization2 barriers, as specs/S2-sync.md lays them out. The values
// are D3D12's (D3D12_BARRIER_SYNC, _ACCESS, _LAYOUT); the console's layout
// 31 (the back buffer handed to the display) is taken too.

#pragma once

#include <cstdint>
#include <vulkan/vulkan_core.h>

namespace larpvk::translate {

/// The pipeline stages the device has enabled. Vulkan refuses stage bits
/// whose feature is off (geometry, tessellation, task, mesh, ray tracing),
/// so they are left out; a sync that leaves nothing becomes ALL_COMMANDS.
struct SyncStages {
    bool geometry = false, tessellation = false, task = true, mesh = true, ray_tracing = false;
    bool acceleration_structures = true; ///< build and copy stages and their access
};

/// D3D12_BARRIER_SYNC (a mask) as pipeline stages. NONE gives NONE.
/// `unknown`, if given, receives the bits this does not know.
VkPipelineStageFlags2 sync_stages(uint32_t sync, const SyncStages& have = {}, uint32_t* unknown = nullptr);

/// D3D12_BARRIER_ACCESS (a mask) as access flags. COMMON (0) gives any
/// read and write; NO_ACCESS (bit 31) gives NONE.
VkAccessFlags2 access_flags(uint32_t access, const SyncStages& have = {}, uint32_t* unknown = nullptr);

/// D3D12_BARRIER_LAYOUT as an image layout. With unified layouts
/// (VK_KHR_unified_image_layouts) every layout but UNDEFINED is GENERAL;
/// without, the optimal layout where one fits and GENERAL otherwise.
/// `known`, if given, is set false for a value this does not know
/// (which gives GENERAL).
VkImageLayout image_layout(int32_t layout, bool unified, bool* known = nullptr);

/// One global or buffer barrier entry (the fork passes buffer entries as
/// global barriers). Returns false when it orders nothing (SyncBefore or
/// SyncAfter NONE) and should be dropped.
bool global_barrier(uint32_t sync_before, uint32_t sync_after, uint32_t access_before, uint32_t access_after,
                    VkMemoryBarrier2& out, const SyncStages& have = {});

/// One texture barrier entry, without the image and subresource range
/// (the caller's). `discard` (D3D12_TEXTURE_BARRIER_FLAG_DISCARD) makes
/// the old layout UNDEFINED.
VkImageMemoryBarrier2 texture_barrier(uint32_t sync_before, uint32_t sync_after, uint32_t access_before,
                                      uint32_t access_after, int32_t layout_before, int32_t layout_after, bool discard,
                                      bool unified, const SyncStages& have = {});

} // namespace larpvk::translate
