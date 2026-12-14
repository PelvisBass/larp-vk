// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <span>
#include <vulkan/vulkan_core.h>

namespace larpvk::translate {

/// How a format's channels read in a shader.
enum class Channels : uint8_t {
    None,     ///< unknown or no Vulkan format
    Typeless, ///< a family: views pick the type
    Unorm,
    Snorm,
    Srgb,
    Float,
    Uint,
    Sint,
    Depth,    ///< depth, or depth with stencil
};

/// What a view of the Vulkan format must swizzle to read as the console
/// format does.
enum class Swizzle : uint8_t {
    Identity,
    AlphaOne, ///< an X channel: alpha reads 1 (B8G8R8X8)
};

/// One console format (a `DXGI_FORMAT` value, including the console-only
/// values 116-120 and 189-191) as Vulkan has it.
struct Format {
    /// The Vulkan format with the same bits, in the same places. For a
    /// typeless family, a member to create the image with (with
    /// `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`); for a depth family, the depth
    /// format. `VK_FORMAT_UNDEFINED` when Vulkan has none.
    VkFormat vk;
    /// Bytes per texel, or per 4x4 block when `block` is 4. 0 if unknown.
    uint8_t bytes;
    /// 1 for plain formats, 4 for block-compressed ones.
    uint8_t block;
    Channels channels;
    Swizzle swizzle = Swizzle::Identity;
};

/// The format for `dxgi`; `{VK_FORMAT_UNDEFINED, 0, 0, None}` if the value
/// is not a format this table knows.
Format format(uint32_t dxgi) noexcept;

/// The bits the replacement shaders' stride table (`t255`) ORs into a
/// typed buffer view's stride: bit 31 for a UINT or SINT format, bit 30
/// as well for SINT. 0 for every other format.
uint32_t view_kind_bits(uint32_t dxgi) noexcept;

/// A format the host may have to put in place of `dxgi` for render targets
/// or storage writes, where the device refuses the format itself. Same
/// channels in the same order; every value of the original is held
/// exactly except B5G5R5A1's (each 5-bit level within 1/510).
/// Returns `vk` of `format(dxgi)` when there is no stand-in. Whether the
/// device refuses the original is the caller's to ask
/// (`vkGetPhysicalDeviceFormatProperties2`).
VkFormat target_stand_in(uint32_t dxgi) noexcept;

/// Formats the device refuses outright (no features with optimal tiling,
/// e.g. `VK_FORMAT_D16_UNORM_S8_UINT` on some vendors). From then on,
/// `format()` and the image/view/pipeline translations use
/// `target_stand_in` for every format whose Vulkan format is in the set,
/// so images, views and pipelines stay in agreement. Call once, before
/// translating anything (not thread-safe against concurrent translation).
/// At most 16 formats are kept.
void set_refused_formats(std::span<const VkFormat> refused) noexcept;

/// `vk`, or the stand-in for `dxgi` when `vk` is a refused format.
VkFormat host_format(uint32_t dxgi, VkFormat vk) noexcept;

} // namespace larpvk::translate
