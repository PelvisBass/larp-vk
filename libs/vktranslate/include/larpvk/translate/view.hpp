// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>
#include <vulkan/vulkan_core.h>

namespace larpvk::translate {

/// A texture as the title describes it (the fields of D3D12_RESOURCE_DESC
/// that decide the Vulkan image; not its memory layout).
struct Resource {
    uint32_t dimension;            ///< D3D12_RESOURCE_DIMENSION: 2 1D, 3 2D, 4 3D
    uint64_t width;
    uint32_t height;
    uint32_t depth_or_array_size;
    uint32_t mip_levels;           ///< 0: the full chain
    uint32_t format;               ///< DXGI_FORMAT
    uint32_t sample_count;
    uint32_t flags;                ///< D3D12_RESOURCE_FLAGS
};

constexpr uint32_t kAllowRenderTarget = 0x1, kAllowDepthStencil = 0x2, kAllowUnorderedAccess = 0x4,
                   kDenyShaderResource = 0x8;

struct Image {
    /// `pNext` null; `sharingMode` exclusive; `initialLayout` undefined.
    VkImageCreateInfo info;
    bool ok; ///< false if the description has no Vulkan image
};

/// The Vulkan image for a texture. A depth-capable resource of a typeless
/// or float/UNORM family (R32_TYPELESS, R24G8_TYPELESS, R16_TYPELESS,
/// R32G8X24_TYPELESS) is created in the depth format, and its shader views
/// become depth- or stencil-aspect views of it.
Image image_for(const Resource& resource) noexcept;

struct ImageView {
    /// `image` null; `pNext` null.
    VkImageViewCreateInfo info;
    /// The usage this view has (sampled, or storage). Chain it as
    /// VkImageViewUsageCreateInfo: a view otherwise inherits every usage of
    /// the image, and a typeless family with unordered access has members
    /// (sRGB) that support sampling but not storage.
    VkImageUsageFlags usage;
    /// ResourceMinLODClamp: chain VkImageViewMinLodCreateInfoEXT when > 0.
    float min_lod;
    /// 3D storage views of part of the depth: VK_EXT_image_sliced_view_of_3d.
    uint32_t first_w_slice, w_slices;
    bool sliced;
    /// DSV read-only flags (D3D12_DSV_FLAGS bits 0 and 1).
    bool read_only_depth, read_only_stencil;
    bool ok;
};

/// D3D12_SHADER_RESOURCE_VIEW_DESC as the title passes it (10 dwords on
/// x64): format, dimension, component mapping, padding, then the union.
/// `desc` null: the resource's own format and all of it.
ImageView srv_view(const Resource& resource, const std::array<uint32_t, 10>* desc) noexcept;

/// D3D12_UNORDERED_ACCESS_VIEW_DESC (10 dwords): format, dimension, then
/// the union.
ImageView uav_view(const Resource& resource, const std::array<uint32_t, 10>* desc) noexcept;

/// D3D12_RENDER_TARGET_VIEW_DESC (6 dwords): format, dimension, then the
/// union (mip slice, array/W slice range, plane slice). `desc` null: mip 0
/// of the resource's own format. 3D targets produce a 2D-array view over
/// their W slices (image_for sets VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT).
ImageView rtv_view(const Resource& resource, const std::array<uint32_t, 6>* desc) noexcept;

/// D3D12_DEPTH_STENCIL_VIEW_DESC (6 dwords): format, dimension, flags,
/// then the union. `desc` null: mip 0 of the resource's depth format.
ImageView dsv_view(const Resource& resource, const std::array<uint32_t, 6>* desc) noexcept;

} // namespace larpvk::translate
