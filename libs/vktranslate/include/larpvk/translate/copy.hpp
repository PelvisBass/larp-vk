// SPDX-License-Identifier: GPL-3.0-or-later
//
// D3D12 CopyTextureRegion between a placed footprint (a buffer laid out as
// D3D12_PLACED_SUBRESOURCE_FOOTPRINT) and a texture subresource, as one
// VkBufferImageCopy. Stateless: the caller supplies the texture's shape
// and adds its own buffer base offset and image aspect.
//
// What it gets right that a direct field copy does not:
// - the source box and destination X/Y/Z inside the *footprint* move the
//   buffer offset (by slice pitch, row pitch and element size);
// - D3D12's row pitch is in bytes, Vulkan's bufferRowLength in texels; a
//   pitch that is not a whole number of elements (e.g. 12-byte formats
//   at a 256-byte pitch) cannot be one region, so the plan says so;
// - the extent is clamped to the mip level and to the footprint, and the
//   bytes the copy reads or writes are reported so the caller can bound it
//   against the buffer's real size.
//
// First used by an experimental Vulkan backend.

#pragma once

#include <cstdint>
#include <vulkan/vulkan_core.h>

namespace larpvk::translate {

/// D3D12_PLACED_SUBRESOURCE_FOOTPRINT (Offset, then D3D12_SUBRESOURCE_FOOTPRINT).
struct PlacedFootprint {
    uint64_t offset;
    uint32_t format; ///< DXGI_FORMAT
    uint32_t width, height, depth;
    uint32_t row_pitch; ///< bytes
};

/// D3D12_BOX (right/bottom/back exclusive).
struct CopyBox {
    uint32_t left, top, front, right, bottom, back;
};

/// The texture side: its level-0 size and subresource counts.
struct TextureShape {
    uint32_t width, height;
    uint32_t depth_or_array_size; ///< depth for 3D, array size otherwise
    uint32_t mip_levels;
    bool tex3d;
};

/// D3D12 subresource index split as D3D12CalcSubresource does it.
struct Subresource {
    uint32_t mip, layer, plane;
};
Subresource split_subresource(const TextureShape& t, uint32_t index) noexcept;

/// Size of a mip level (each at least 1); depth is 1 for non-3D textures.
VkExtent3D mip_extent(const TextureShape& t, uint32_t mip) noexcept;

struct BufferImageCopyPlan {
    /// bufferOffset is relative to the placed resource (add the Vulkan
    /// buffer's own offset); imageSubresource.aspectMask is left 0 for the
    /// caller (color, depth or stencil by plane and format).
    VkBufferImageCopy region{};
    Subresource sub{};
    /// Bytes from region.bufferOffset the copy touches.
    uint64_t bytes = 0;
    /// False when nothing is copied (empty after clamping, unknown format,
    /// unaligned block offsets, or a row pitch that is not whole elements).
    bool ok = false;
};

/// Buffer (placed footprint) to texture. `src_box`: the region of the
/// footprint to read, or null for all of it. dst_x/y/z: where it lands in
/// the destination subresource.
BufferImageCopyPlan buffer_to_image(const PlacedFootprint& src, const CopyBox* src_box, const TextureShape& dst,
                                    uint32_t dst_subresource, uint32_t dst_x, uint32_t dst_y, uint32_t dst_z) noexcept;

/// Texture to buffer (placed footprint). `src_box`: the region of the
/// source subresource, or null for the whole level. dst_x/y/z: where it
/// lands inside the footprint.
BufferImageCopyPlan image_to_buffer(const TextureShape& src, uint32_t src_subresource, const CopyBox* src_box,
                                    const PlacedFootprint& dst, uint32_t dst_x, uint32_t dst_y,
                                    uint32_t dst_z) noexcept;

} // namespace larpvk::translate
