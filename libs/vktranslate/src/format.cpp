// SPDX-License-Identifier: GPL-3.0-or-later
//
// DXGI_FORMAT values 0-132 and 191 from the Windows SDK's dxgiformat.h
// (mingw-w64 and Windows SDK 10.0.26100 copies). The console's meanings
// of 116-120 and 189-191 from the fork's notes (larp-gpu/src/resource.rs,
// `element`): on PC, 189 and 190 are opaque sampler-feedback formats and
// 191 is A4B4G4R4, so the console reuses those numbers.
// Vulkan formats chosen by bit layout: DXGI names channels from the least
// significant bit up, Vulkan's packed formats from the most significant
// bit down, so DXGI B5G6R5 is Vulkan R5G6B5.
#include "larpvk/translate/format.hpp"

#include <array>

namespace larpvk::translate {
namespace {

using enum Channels;
constexpr Format none{VK_FORMAT_UNDEFINED, 0, 0, None};

constexpr Format f(VkFormat vk, uint8_t bytes, Channels c) { return {vk, bytes, 1, c}; }
constexpr Format bc(VkFormat vk, uint8_t bytes, Channels c) { return {vk, bytes, 4, c}; }

constexpr std::array<Format, 192> make_table() {
    std::array<Format, 192> t{};
    t.fill(none);
    // 128-bit
    t[1] = f(VK_FORMAT_R32G32B32A32_UINT, 16, Typeless);
    t[2] = f(VK_FORMAT_R32G32B32A32_SFLOAT, 16, Float);
    t[3] = f(VK_FORMAT_R32G32B32A32_UINT, 16, Uint);
    t[4] = f(VK_FORMAT_R32G32B32A32_SINT, 16, Sint);
    // 96-bit
    t[5] = f(VK_FORMAT_R32G32B32_UINT, 12, Typeless);
    t[6] = f(VK_FORMAT_R32G32B32_SFLOAT, 12, Float);
    t[7] = f(VK_FORMAT_R32G32B32_UINT, 12, Uint);
    t[8] = f(VK_FORMAT_R32G32B32_SINT, 12, Sint);
    // 64-bit
    t[9] = f(VK_FORMAT_R16G16B16A16_UINT, 8, Typeless);
    t[10] = f(VK_FORMAT_R16G16B16A16_SFLOAT, 8, Float);
    t[11] = f(VK_FORMAT_R16G16B16A16_UNORM, 8, Unorm);
    t[12] = f(VK_FORMAT_R16G16B16A16_UINT, 8, Uint);
    t[13] = f(VK_FORMAT_R16G16B16A16_SNORM, 8, Snorm);
    t[14] = f(VK_FORMAT_R16G16B16A16_SINT, 8, Sint);
    t[15] = f(VK_FORMAT_R32G32_UINT, 8, Typeless);
    t[16] = f(VK_FORMAT_R32G32_SFLOAT, 8, Float);
    t[17] = f(VK_FORMAT_R32G32_UINT, 8, Uint);
    t[18] = f(VK_FORMAT_R32G32_SINT, 8, Sint);
    t[19] = f(VK_FORMAT_D32_SFLOAT_S8_UINT, 8, Typeless); // R32G8X24_TYPELESS
    t[20] = f(VK_FORMAT_D32_SFLOAT_S8_UINT, 8, Depth);
    t[21] = f(VK_FORMAT_D32_SFLOAT_S8_UINT, 8, Float); // R32_FLOAT_X8X24: the depth aspect
    t[22] = f(VK_FORMAT_D32_SFLOAT_S8_UINT, 8, Uint);  // X32_TYPELESS_G8X24_UINT: the stencil aspect
    // 32-bit
    t[23] = f(VK_FORMAT_A2B10G10R10_UINT_PACK32, 4, Typeless);
    t[24] = f(VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, Unorm);
    t[25] = f(VK_FORMAT_A2B10G10R10_UINT_PACK32, 4, Uint);
    t[26] = f(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, Float);
    t[27] = f(VK_FORMAT_R8G8B8A8_UNORM, 4, Typeless);
    t[28] = f(VK_FORMAT_R8G8B8A8_UNORM, 4, Unorm);
    t[29] = f(VK_FORMAT_R8G8B8A8_SRGB, 4, Srgb);
    t[30] = f(VK_FORMAT_R8G8B8A8_UINT, 4, Uint);
    t[31] = f(VK_FORMAT_R8G8B8A8_SNORM, 4, Snorm);
    t[32] = f(VK_FORMAT_R8G8B8A8_SINT, 4, Sint);
    t[33] = f(VK_FORMAT_R16G16_UINT, 4, Typeless);
    t[34] = f(VK_FORMAT_R16G16_SFLOAT, 4, Float);
    t[35] = f(VK_FORMAT_R16G16_UNORM, 4, Unorm);
    t[36] = f(VK_FORMAT_R16G16_UINT, 4, Uint);
    t[37] = f(VK_FORMAT_R16G16_SNORM, 4, Snorm);
    t[38] = f(VK_FORMAT_R16G16_SINT, 4, Sint);
    t[39] = f(VK_FORMAT_R32_UINT, 4, Typeless);
    t[40] = f(VK_FORMAT_D32_SFLOAT, 4, Depth);
    t[41] = f(VK_FORMAT_R32_SFLOAT, 4, Float);
    t[42] = f(VK_FORMAT_R32_UINT, 4, Uint);
    t[43] = f(VK_FORMAT_R32_SINT, 4, Sint);
    t[44] = f(VK_FORMAT_D24_UNORM_S8_UINT, 4, Typeless); // R24G8_TYPELESS
    t[45] = f(VK_FORMAT_D24_UNORM_S8_UINT, 4, Depth);
    t[46] = f(VK_FORMAT_D24_UNORM_S8_UINT, 4, Unorm); // R24_UNORM_X8: the depth aspect
    t[47] = f(VK_FORMAT_D24_UNORM_S8_UINT, 4, Uint);  // X24_TYPELESS_G8_UINT: the stencil aspect
    // 16-bit
    t[48] = f(VK_FORMAT_R8G8_UNORM, 2, Typeless);
    t[49] = f(VK_FORMAT_R8G8_UNORM, 2, Unorm);
    t[50] = f(VK_FORMAT_R8G8_UINT, 2, Uint);
    t[51] = f(VK_FORMAT_R8G8_SNORM, 2, Snorm);
    t[52] = f(VK_FORMAT_R8G8_SINT, 2, Sint);
    t[53] = f(VK_FORMAT_R16_UINT, 2, Typeless);
    t[54] = f(VK_FORMAT_R16_SFLOAT, 2, Float);
    t[55] = f(VK_FORMAT_D16_UNORM, 2, Depth);
    t[56] = f(VK_FORMAT_R16_UNORM, 2, Unorm);
    t[57] = f(VK_FORMAT_R16_UINT, 2, Uint);
    t[58] = f(VK_FORMAT_R16_SNORM, 2, Snorm);
    t[59] = f(VK_FORMAT_R16_SINT, 2, Sint);
    // 8-bit
    t[60] = f(VK_FORMAT_R8_UNORM, 1, Typeless);
    t[61] = f(VK_FORMAT_R8_UNORM, 1, Unorm);
    t[62] = f(VK_FORMAT_R8_UINT, 1, Uint);
    t[63] = f(VK_FORMAT_R8_SNORM, 1, Snorm);
    t[64] = f(VK_FORMAT_R8_SINT, 1, Sint);
    t[65] = f(VK_FORMAT_A8_UNORM, 1, Unorm); // Vulkan 1.4 core
    // 66 R1_UNORM: none.
    t[67] = f(VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 4, Float);
    // 68, 69 R8G8_B8G8 and G8R8_G8B8 (2 bytes per texel, in pairs):
    // Vulkan's 4:2:2 formats have the chroma channels the other way round,
    // and the RTX 5070 reports no features for them. Not mapped.
    t[68] = {VK_FORMAT_UNDEFINED, 2, 1, None};
    t[69] = {VK_FORMAT_UNDEFINED, 2, 1, None};
    // Block-compressed (bytes per 4x4 block)
    t[70] = bc(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8, Typeless);
    t[71] = bc(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8, Unorm);
    t[72] = bc(VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 8, Srgb);
    t[73] = bc(VK_FORMAT_BC2_UNORM_BLOCK, 16, Typeless);
    t[74] = bc(VK_FORMAT_BC2_UNORM_BLOCK, 16, Unorm);
    t[75] = bc(VK_FORMAT_BC2_SRGB_BLOCK, 16, Srgb);
    t[76] = bc(VK_FORMAT_BC3_UNORM_BLOCK, 16, Typeless);
    t[77] = bc(VK_FORMAT_BC3_UNORM_BLOCK, 16, Unorm);
    t[78] = bc(VK_FORMAT_BC3_SRGB_BLOCK, 16, Srgb);
    t[79] = bc(VK_FORMAT_BC4_UNORM_BLOCK, 8, Typeless);
    t[80] = bc(VK_FORMAT_BC4_UNORM_BLOCK, 8, Unorm);
    t[81] = bc(VK_FORMAT_BC4_SNORM_BLOCK, 8, Snorm);
    t[82] = bc(VK_FORMAT_BC5_UNORM_BLOCK, 16, Typeless);
    t[83] = bc(VK_FORMAT_BC5_UNORM_BLOCK, 16, Unorm);
    t[84] = bc(VK_FORMAT_BC5_SNORM_BLOCK, 16, Snorm);
    // Packed 16-bit and BGRA
    t[85] = f(VK_FORMAT_R5G6B5_UNORM_PACK16, 2, Unorm);   // B5G6R5
    t[86] = f(VK_FORMAT_A1R5G5B5_UNORM_PACK16, 2, Unorm); // B5G5R5A1
    t[87] = f(VK_FORMAT_B8G8R8A8_UNORM, 4, Unorm);
    t[88] = {VK_FORMAT_B8G8R8A8_UNORM, 4, 1, Unorm, Swizzle::AlphaOne}; // B8G8R8X8
    // 89 R10G10B10_XR_BIAS_A2: none.
    t[90] = f(VK_FORMAT_B8G8R8A8_UNORM, 4, Typeless);
    t[91] = f(VK_FORMAT_B8G8R8A8_SRGB, 4, Srgb);
    t[92] = f(VK_FORMAT_B8G8R8A8_UNORM, 4, Typeless);
    t[93] = {VK_FORMAT_B8G8R8A8_SRGB, 4, 1, Srgb, Swizzle::AlphaOne}; // B8G8R8X8_UNORM_SRGB
    t[94] = bc(VK_FORMAT_BC6H_UFLOAT_BLOCK, 16, Typeless);
    t[95] = bc(VK_FORMAT_BC6H_UFLOAT_BLOCK, 16, Float);
    t[96] = bc(VK_FORMAT_BC6H_SFLOAT_BLOCK, 16, Float);
    t[97] = bc(VK_FORMAT_BC7_UNORM_BLOCK, 16, Typeless);
    t[98] = bc(VK_FORMAT_BC7_UNORM_BLOCK, 16, Unorm);
    t[99] = bc(VK_FORMAT_BC7_SRGB_BLOCK, 16, Srgb);
    // 100-114: video and palette formats; not handled.
    t[115] = f(VK_FORMAT_A4R4G4B4_UNORM_PACK16, 2, Unorm); // B4G4R4A4
    // Console-only. 116/117 (7e3 and 6e4 10-bit float colour) and
    // 189 (R10G10B10_SNORM_A2_UNORM) have no Vulkan format.
    t[116] = {VK_FORMAT_UNDEFINED, 4, 1, None};
    t[117] = {VK_FORMAT_UNDEFINED, 4, 1, None};
    // 118-120: 16-bit depth with 8-bit stencil, and its views.
    t[118] = f(VK_FORMAT_D16_UNORM_S8_UINT, 3, Depth);
    t[119] = f(VK_FORMAT_D16_UNORM_S8_UINT, 3, Unorm); // R16_UNORM_X8: the depth aspect
    t[120] = f(VK_FORMAT_D16_UNORM_S8_UINT, 3, Uint);  // X16_TYPELESS_G8_UINT: the stencil aspect
    // 189: signed 10-bit colour. 190: two 4-bit channels, bit order not
    // known (Vulkan's R4G4_UNORM_PACK8 if R is the high nibble, else with
    // R and G swapped). 191: "24/8 colour" in the fork's notes, 4 bytes,
    // where PC's 191 is 16-bit A4B4G4R4. All open (specs/S3-formats.md).
    t[189] = {VK_FORMAT_UNDEFINED, 4, 1, None};
    t[190] = {VK_FORMAT_UNDEFINED, 1, 1, None};
    t[191] = {VK_FORMAT_UNDEFINED, 4, 1, None};
    return t;
}

constexpr auto table = make_table();

Format raw_format(uint32_t dxgi) noexcept { return dxgi < table.size() ? table[dxgi] : none; }

std::array<VkFormat, 16> g_refused{};
size_t g_refused_n = 0;

bool refused(VkFormat vk) noexcept {
    if (vk == VK_FORMAT_UNDEFINED) return false;
    for (size_t i = 0; i < g_refused_n; ++i)
        if (g_refused[i] == vk) return true;
    return false;
}

VkFormat raw_stand_in(uint32_t dxgi) noexcept;

} // namespace

void set_refused_formats(std::span<const VkFormat> list) noexcept {
    g_refused_n = 0;
    for (const VkFormat f : list)
        if (g_refused_n < g_refused.size()) g_refused[g_refused_n++] = f;
}

VkFormat host_format(uint32_t dxgi, VkFormat vk) noexcept {
    return refused(vk) ? raw_stand_in(dxgi) : vk;
}

Format format(uint32_t dxgi) noexcept {
    Format r = raw_format(dxgi);
    r.vk = host_format(dxgi, r.vk);
    return r;
}

// Derived from larp crates/larp-gpu/src/descriptor/host.rs (`view_kind`)
// and crates/larp-shader/src/emit/shader.rs (`VIEW_INTEGER`,
// `VIEW_SIGNED`) @ 9135afc.
uint32_t view_kind_bits(uint32_t dxgi) noexcept {
    switch (format(dxgi).channels) {
    case Uint:
        return 1u << 31;
    case Sint:
        return (1u << 31) | (1u << 30);
    default:
        return 0;
    }
}

// Derived from larp crates/larp-gpu/src/resource.rs (`pc_format`,
// `target_format`) @ 9135afc: the same stand-ins and their reasons.
VkFormat target_stand_in(uint32_t dxgi) noexcept { return raw_stand_in(dxgi); }

namespace {
VkFormat raw_stand_in(uint32_t dxgi) noexcept {
    switch (dxgi) {
    case 115: // B4G4R4A4: every 4-bit level is exact in 8 bits.
        return VK_FORMAT_R8G8B8A8_UNORM;
    case 86: // B5G5R5A1: each 5-bit level within 1/510 in 8 bits.
        return VK_FORMAT_R8G8B8A8_UNORM;
    case 67: // R9G9B9E5: every value is a 16-bit float exactly.
        return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 118:
    case 119:
    case 120: // 16-bit depth with stencil: 24-bit depth holds it.
        return VK_FORMAT_D24_UNORM_S8_UINT;
    default:
        return raw_format(dxgi).vk;
    }
}
} // namespace

} // namespace larpvk::translate
