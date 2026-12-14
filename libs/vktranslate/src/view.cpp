// SPDX-License-Identifier: GPL-3.0-or-later
//
// D3D12_RESOURCE_DESC, D3D12_SHADER_RESOURCE_VIEW_DESC,
// D3D12_UNORDERED_ACCESS_VIEW_DESC, their unions and the component-mapping
// encoding from the Windows SDK's d3d12.h. Stencil in the G channel of
// X24_TYPELESS_G8_UINT and X32_TYPELESS_G8X24_UINT views: their names.
#include "larpvk/translate/view.hpp"

#include "larpvk/translate/format.hpp"

#include <algorithm>
#include <bit>

namespace larpvk::translate {
namespace {

bool is_depth(VkFormat f) noexcept {
    switch (f) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
    case VK_FORMAT_D16_UNORM_S8_UINT:
        return true;
    default:
        return false;
    }
}

// The depth format a depth-capable resource of `dxgi` is created in.
VkFormat depth_format(uint32_t dxgi) noexcept {
    switch (dxgi) {
    case 39: case 40: case 41: return VK_FORMAT_D32_SFLOAT;          // R32_TYPELESS, D32_FLOAT, R32_FLOAT
    case 53: case 55: case 56: return VK_FORMAT_D16_UNORM;           // R16_TYPELESS, D16_UNORM, R16_UNORM
    case 44: case 45: case 46: case 47: return VK_FORMAT_D24_UNORM_S8_UINT;
    case 19: case 20: case 21: case 22: return VK_FORMAT_D32_SFLOAT_S8_UINT;
    case 118: case 119: case 120: return host_format(dxgi, VK_FORMAT_D16_UNORM_S8_UINT);
    default: return VK_FORMAT_UNDEFINED;
    }
}

VkFormat resource_format(const Resource& r) noexcept {
    const VkFormat d = depth_format(r.format);
    if (d != VK_FORMAT_UNDEFINED && ((r.flags & kAllowDepthStencil) || is_depth(format(r.format).vk)))
        return d;
    return format(r.format).vk;
}

bool stencil_view(uint32_t dxgi) noexcept { return dxgi == 22 || dxgi == 47 || dxgi == 120; }

uint32_t full_chain(const Resource& r) noexcept {
    uint64_t m = std::max<uint64_t>({r.width, r.height, r.dimension == 4 ? r.depth_or_array_size : 1u});
    return static_cast<uint32_t>(std::bit_width(std::max<uint64_t>(m, 1)));
}

// What a D3D view reads in each of its channels, as Vulkan component
// swizzles on the view's format. `mapping` is Shader4ComponentMapping.
VkComponentMapping components(uint32_t mapping, uint32_t view_dxgi, bool stencil) noexcept {
    // Per source channel of the D3D format: what Vulkan's view gives.
    VkComponentSwizzle src[4] = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B,
                                 VK_COMPONENT_SWIZZLE_A};
    if (stencil) {
        // D3D reads stencil in G; Vulkan's stencil-aspect view gives it in R.
        src[0] = VK_COMPONENT_SWIZZLE_ZERO;
        src[1] = VK_COMPONENT_SWIZZLE_R;
        src[2] = VK_COMPONENT_SWIZZLE_ZERO;
        src[3] = VK_COMPONENT_SWIZZLE_ONE;
    } else if (format(view_dxgi).swizzle == Swizzle::AlphaOne) {
        src[3] = VK_COMPONENT_SWIZZLE_ONE;
    }
    VkComponentSwizzle out[4];
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t m = (mapping >> (3 * i)) & 7u;
        out[i] = m < 4 ? src[m] : m == 4 ? VK_COMPONENT_SWIZZLE_ZERO : VK_COMPONENT_SWIZZLE_ONE;
    }
    return {out[0], out[1], out[2], out[3]};
}

constexpr uint32_t kDefaultMapping = 0x1688; // D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING

ImageView base_view(const Resource& r, uint32_t view_dxgi) noexcept {
    ImageView v{};
    v.info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    const VkFormat res = resource_format(r);
    if (view_dxgi == 0)
        view_dxgi = r.format;
    const bool stencil = stencil_view(view_dxgi);
    if (is_depth(res)) {
        v.info.format = res;
        v.info.subresourceRange.aspectMask = stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    } else {
        v.info.format = format(view_dxgi).vk;
        v.info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    }
    v.info.components = components(kDefaultMapping, view_dxgi, stencil && is_depth(res));
    v.info.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
    v.info.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
    v.info.viewType = r.dimension == 2 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY
                    : r.dimension == 4 ? VK_IMAGE_VIEW_TYPE_3D
                                       : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    v.ok = v.info.format != VK_FORMAT_UNDEFINED && r.dimension >= 2 && r.dimension <= 4;
    return v;
}

uint32_t mips(uint32_t n) noexcept { return n == 0xffffffffu ? VK_REMAINING_MIP_LEVELS : n; }

} // namespace

Image image_for(const Resource& r) noexcept {
    Image im{};
    VkImageCreateInfo& i = im.info;
    i.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    i.format = resource_format(r);
    const bool depth = is_depth(i.format);
    i.imageType = r.dimension == 2 ? VK_IMAGE_TYPE_1D : r.dimension == 4 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    i.extent = {static_cast<uint32_t>(r.width), r.dimension == 2 ? 1u : r.height,
                r.dimension == 4 ? r.depth_or_array_size : 1u};
    i.arrayLayers = r.dimension == 4 ? 1u : std::max(r.depth_or_array_size, 1u);
    i.mipLevels = r.mip_levels ? r.mip_levels : full_chain(r);
    i.samples = static_cast<VkSampleCountFlagBits>(std::max(r.sample_count, 1u));
    i.tiling = VK_IMAGE_TILING_OPTIMAL;
    i.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!(r.flags & kDenyShaderResource))
        i.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (r.flags & kAllowRenderTarget)
        i.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (depth && (r.flags & kAllowDepthStencil))
        i.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (r.flags & kAllowUnorderedAccess)
        i.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    // Views of a typeless family name its members. D3D12 allows no other
    // casts without castable-format lists, and MUTABLE_FORMAT can cost
    // compression, so other formats go without it, with one exception:
    // 32-bit integer images with unordered access. Console titles write
    // packed formats through them (R32_UINT written, read back as
    // R9G9B9E5), and storage images are rarely compressed anyway.
    const Format fm = format(r.format);
    const bool packed_uav = (r.flags & kAllowUnorderedAccess) && fm.block == 1 && fm.bytes == 4 &&
                            (fm.channels == Channels::Uint || fm.channels == Channels::Sint);
    if (!depth && (fm.channels == Channels::Typeless || packed_uav))
        i.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    // Any 2D texture with six or more layers may be viewed as a cube.
    if (r.dimension == 3 && i.arrayLayers >= 6 && i.samples == VK_SAMPLE_COUNT_1_BIT)
        i.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    // 3D render targets are attached as 2D-array views over their W slices.
    if (r.dimension == 4 && (r.flags & kAllowRenderTarget))
        i.flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    i.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    i.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    im.ok = i.format != VK_FORMAT_UNDEFINED && r.dimension >= 2 && r.dimension <= 4 && r.width > 0;
    return im;
}

ImageView srv_view(const Resource& r, const std::array<uint32_t, 10>* desc) noexcept {
    if (!desc) {
        ImageView v = base_view(r, 0);
        v.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        return v;
    }
    const auto& d = *desc;
    ImageView v = base_view(r, d[0]);
    v.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    const bool stencil = stencil_view(d[0] ? d[0] : r.format) && is_depth(resource_format(r));
    v.info.components = components(d[2], d[0] ? d[0] : r.format, stencil);
    auto& range = v.info.subresourceRange;
    const auto* u = &d[4]; // the union
    const auto lod = [](uint32_t w) { return std::max(std::bit_cast<float>(w), 0.0f); };
    switch (d[1]) {
    case 2: // TEXTURE1D
        v.info.viewType = VK_IMAGE_VIEW_TYPE_1D;
        range.baseMipLevel = u[0], range.levelCount = mips(u[1]), v.min_lod = lod(u[2]);
        range.layerCount = 1;
        break;
    case 3: // TEXTURE1DARRAY
        v.info.viewType = VK_IMAGE_VIEW_TYPE_1D_ARRAY;
        range.baseMipLevel = u[0], range.levelCount = mips(u[1]);
        range.baseArrayLayer = u[2], range.layerCount = u[3], v.min_lod = lod(u[4]);
        break;
    case 4: // TEXTURE2D (u[2] PlaneSlice: the format gives the aspect)
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        range.baseMipLevel = u[0], range.levelCount = mips(u[1]), v.min_lod = lod(u[3]);
        range.layerCount = 1;
        break;
    case 5: // TEXTURE2DARRAY
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        range.baseMipLevel = u[0], range.levelCount = mips(u[1]);
        range.baseArrayLayer = u[2], range.layerCount = u[3], v.min_lod = lod(u[5]);
        break;
    case 6: // TEXTURE2DMS
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        range.levelCount = 1, range.layerCount = 1;
        break;
    case 7: // TEXTURE2DMSARRAY
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        range.levelCount = 1, range.baseArrayLayer = u[0], range.layerCount = u[1];
        break;
    case 8: // TEXTURE3D
        v.info.viewType = VK_IMAGE_VIEW_TYPE_3D;
        range.baseMipLevel = u[0], range.levelCount = mips(u[1]), v.min_lod = lod(u[2]);
        range.layerCount = 1;
        break;
    case 9: // TEXTURECUBE
        v.info.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
        range.baseMipLevel = u[0], range.levelCount = mips(u[1]), v.min_lod = lod(u[2]);
        range.layerCount = 6;
        break;
    case 10: // TEXTURECUBEARRAY
        v.info.viewType = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        range.baseMipLevel = u[0], range.levelCount = mips(u[1]);
        range.baseArrayLayer = u[2], range.layerCount = u[3] * 6, v.min_lod = lod(u[4]);
        break;
    default: // buffers and acceleration structures are not image views
        v.ok = false;
        break;
    }
    return v;
}

ImageView uav_view(const Resource& r, const std::array<uint32_t, 10>* desc) noexcept {
    ImageView v = base_view(r, desc ? (*desc)[0] : 0);
    v.usage = VK_IMAGE_USAGE_STORAGE_BIT;
    v.info.components = {}; // storage views must be identity
    auto& range = v.info.subresourceRange;
    range.levelCount = 1;
    if (!desc) {
        if (r.dimension == 4)
            range.layerCount = 1;
        return v;
    }
    const auto& d = *desc;
    const auto* u = &d[2]; // the union
    switch (d[1]) {
    case 2: v.info.viewType = VK_IMAGE_VIEW_TYPE_1D; range.baseMipLevel = u[0]; range.layerCount = 1; break;
    case 3:
        v.info.viewType = VK_IMAGE_VIEW_TYPE_1D_ARRAY;
        range.baseMipLevel = u[0], range.baseArrayLayer = u[1], range.layerCount = u[2];
        break;
    case 4: v.info.viewType = VK_IMAGE_VIEW_TYPE_2D; range.baseMipLevel = u[0]; range.layerCount = 1; break;
    case 5:
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        range.baseMipLevel = u[0], range.baseArrayLayer = u[1], range.layerCount = u[2];
        break;
    case 6: v.info.viewType = VK_IMAGE_VIEW_TYPE_2D; range.layerCount = 1; break;
    case 7:
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        range.baseArrayLayer = u[0], range.layerCount = u[1];
        break;
    case 8: {
        v.info.viewType = VK_IMAGE_VIEW_TYPE_3D;
        range.baseMipLevel = u[0], range.layerCount = 1;
        const uint32_t depth = std::max(r.depth_or_array_size >> std::min(u[0], 31u), 1u);
        v.first_w_slice = u[1];
        v.w_slices = u[2] == 0xffffffffu ? depth - std::min(u[1], depth) : u[2];
        v.sliced = v.first_w_slice != 0 || v.w_slices != depth;
        break;
    }
    default:
        v.ok = false;
        break;
    }
    return v;
}

namespace {
bool has_stencil_vk(VkFormat f) noexcept {
    return f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_D16_UNORM_S8_UINT;
}
} // namespace

ImageView rtv_view(const Resource& r, const std::array<uint32_t, 6>* desc) noexcept {
    ImageView v = base_view(r, desc ? (*desc)[0] : 0);
    v.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    v.info.components = {}; // attachment views require identity swizzle
    auto& range = v.info.subresourceRange;
    range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    range.levelCount = 1;
    if (is_depth(v.info.format)) v.ok = false;
    if (!desc) {
        if (r.dimension == 4) {
            v.info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            range.layerCount = std::max(r.depth_or_array_size, 1u);
        } else if (r.dimension == 3 && r.depth_or_array_size <= 1) {
            v.info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            range.layerCount = 1;
        } else if (r.dimension == 2 && r.depth_or_array_size <= 1) {
            v.info.viewType = VK_IMAGE_VIEW_TYPE_1D;
            range.layerCount = 1;
        }
        return v;
    }
    const auto& d = *desc;
    const auto* u = &d[2];
    switch (d[1]) {
    case 2: // TEXTURE1D
        v.info.viewType = VK_IMAGE_VIEW_TYPE_1D;
        range.baseMipLevel = u[0], range.layerCount = 1;
        break;
    case 3: // TEXTURE1DARRAY
        v.info.viewType = VK_IMAGE_VIEW_TYPE_1D_ARRAY;
        range.baseMipLevel = u[0], range.baseArrayLayer = u[1];
        range.layerCount = u[2] == 0xffffffffu ? VK_REMAINING_ARRAY_LAYERS : u[2];
        break;
    case 4: // TEXTURE2D
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        range.baseMipLevel = u[0], range.layerCount = 1;
        break;
    case 5: // TEXTURE2DARRAY
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        range.baseMipLevel = u[0], range.baseArrayLayer = u[1];
        range.layerCount = u[2] == 0xffffffffu ? VK_REMAINING_ARRAY_LAYERS : u[2];
        break;
    case 6: // TEXTURE2DMS
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        range.layerCount = 1;
        break;
    case 7: // TEXTURE2DMSARRAY
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        range.baseArrayLayer = u[0];
        range.layerCount = u[1] == 0xffffffffu ? VK_REMAINING_ARRAY_LAYERS : u[1];
        break;
    case 8: { // TEXTURE3D -> 2D_ARRAY view over W slices
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        range.baseMipLevel = u[0];
        range.baseArrayLayer = u[1];
        const uint32_t depth = std::max(r.depth_or_array_size >> std::min(u[0], 31u), 1u);
        range.layerCount = u[2] == 0xffffffffu ? (depth > u[1] ? depth - u[1] : 1u) : u[2];
        break;
    }
    default: // BUFFER (1) or unknown
        v.ok = false;
        break;
    }
    return v;
}

ImageView dsv_view(const Resource& r, const std::array<uint32_t, 6>* desc) noexcept {
    ImageView v{};
    v.info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    v.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    const uint32_t dxgi = desc && (*desc)[0] ? (*desc)[0] : r.format;
    const VkFormat fmt = depth_format(dxgi);
    v.info.format = fmt;
    v.info.components = {}; // attachment views require identity swizzle
    auto& range = v.info.subresourceRange;
    range.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil_vk(fmt) ? VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT) : 0u);
    range.levelCount = 1;
    range.layerCount = VK_REMAINING_ARRAY_LAYERS;
    v.ok = fmt != VK_FORMAT_UNDEFINED && (r.dimension == 2 || r.dimension == 3);
    if (!desc) {
        if (r.dimension == 2) {
            v.info.viewType = r.depth_or_array_size > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
            range.layerCount = r.depth_or_array_size > 1 ? VK_REMAINING_ARRAY_LAYERS : 1u;
        } else {
            v.info.viewType = r.depth_or_array_size > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
            range.layerCount = r.depth_or_array_size > 1 ? VK_REMAINING_ARRAY_LAYERS : 1u;
        }
        return v;
    }
    const auto& d = *desc;
    v.read_only_depth = (d[2] & 0x1u) != 0;
    v.read_only_stencil = (d[2] & 0x2u) != 0;
    const auto* u = &d[3];
    switch (d[1]) {
    case 1: // TEXTURE1D
        v.info.viewType = VK_IMAGE_VIEW_TYPE_1D;
        range.baseMipLevel = u[0], range.layerCount = 1;
        break;
    case 2: // TEXTURE1DARRAY
        v.info.viewType = VK_IMAGE_VIEW_TYPE_1D_ARRAY;
        range.baseMipLevel = u[0], range.baseArrayLayer = u[1];
        range.layerCount = u[2] == 0xffffffffu ? VK_REMAINING_ARRAY_LAYERS : u[2];
        break;
    case 3: // TEXTURE2D
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        range.baseMipLevel = u[0], range.layerCount = 1;
        break;
    case 4: // TEXTURE2DARRAY
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        range.baseMipLevel = u[0], range.baseArrayLayer = u[1];
        range.layerCount = u[2] == 0xffffffffu ? VK_REMAINING_ARRAY_LAYERS : u[2];
        break;
    case 5: // TEXTURE2DMS
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        range.layerCount = 1;
        break;
    case 6: // TEXTURE2DMSARRAY
        v.info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        range.baseArrayLayer = u[0];
        range.layerCount = u[1] == 0xffffffffu ? VK_REMAINING_ARRAY_LAYERS : u[1];
        break;
    default:
        v.ok = false;
        break;
    }
    return v;
}

} // namespace larpvk::translate
