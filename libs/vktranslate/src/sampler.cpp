// SPDX-License-Identifier: GPL-3.0-or-later
//
// D3D12_SAMPLER_DESC and its D3D12_FILTER encoding from the Windows SDK's
// d3d12.h (D3D12_ENCODE_BASIC_FILTER and its masks and shifts). The GPU's
// sampler words: field positions and SQ_TEX_* values from Mesa's register
// database (src/amd/registers, gfx10-rsrc.json, gfx9.json; MIT); the 4.8
// and 5.8 fixed-point LOD scales from Mesa's ac_descriptors.c
// (util_unsigned_fixed / util_signed_fixed(.., 8)). The log2 anisotropy
// ratio and "the instruction compares, not the sampler" are cited from
// larp crates/larp-shader/src/emit/sampler.rs @ 9135afc (module notes).
#include "larpvk/translate/sampler.hpp"

#include <algorithm>
#include <bit>

namespace larpvk::translate {
namespace {

Sampler base() noexcept {
    Sampler s{};
    s.info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    s.info.magFilter = s.info.minFilter = VK_FILTER_NEAREST;
    s.info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    s.info.addressModeU = s.info.addressModeV = s.info.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    s.info.maxAnisotropy = 1.0f;
    s.info.compareOp = VK_COMPARE_OP_NEVER;
    s.info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    s.reduction = VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE;
    s.compare = VK_COMPARE_OP_NEVER;
    s.exact = true;
    return s;
}

// D3D12_COMPARISON_FUNC (1 NEVER .. 8 ALWAYS; 0 NONE) and the hardware's
// SQ_TEX_DEPTH_COMPARE (0 NEVER .. 7 ALWAYS) are in the same order as
// VkCompareOp (0 NEVER .. 7 ALWAYS).
VkCompareOp compare_op(uint32_t zero_based) noexcept {
    return zero_based <= 7 ? static_cast<VkCompareOp>(zero_based) : VK_COMPARE_OP_NEVER;
}

VkSamplerAddressMode d3d12_address(uint32_t mode) noexcept {
    switch (mode) {
    case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 3: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case 4: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case 5: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default: return VK_SAMPLER_ADDRESS_MODE_REPEAT; // 1 WRAP
    }
}

// SQ_TEX_CLAMP. The half-border modes clamp half a texel past the edge:
// point sampling there reads the edge texel, linear filtering blends in
// half the border colour. Clamp-to-edge is the nearest Vulkan mode (the
// fork makes the same choice). Mirror-once with a border has no Vulkan
// mode either.
VkSamplerAddressMode hw_address(uint32_t mode, bool& exact) noexcept {
    switch (mode) {
    case 0: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case 1: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 2: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case 3: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    case 4: exact = false; return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;         // CLAMP_HALF_BORDER
    case 5: exact = false; return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;  // MIRROR_ONCE_HALF_BORDER
    case 6: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    default: exact = false; return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE; // MIRROR_ONCE_BORDER
    }
}

VkSamplerReductionMode reduction_mode(uint32_t minmax) noexcept {
    return minmax == 1 ? VK_SAMPLER_REDUCTION_MODE_MIN
         : minmax == 2 ? VK_SAMPLER_REDUCTION_MODE_MAX
                       : VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE;
}

void apply(Sampler& s, const SamplerLimits& l) noexcept {
    const float bias = std::clamp(s.info.mipLodBias, -l.max_lod_bias, l.max_lod_bias);
    const float aniso = std::min(s.info.maxAnisotropy, std::max(l.max_anisotropy, 1.0f));
    if (bias != s.info.mipLodBias || aniso != s.info.maxAnisotropy)
        s.exact = false;
    s.info.mipLodBias = bias;
    s.info.maxAnisotropy = aniso;
}

uint32_t bits(uint32_t word, uint32_t at, uint32_t n) noexcept { return (word >> at) & ((1u << n) - 1u); }

} // namespace

Sampler sampler_from_d3d12(const D3D12SamplerDesc& d, const SamplerLimits& limits) noexcept {
    Sampler s = base();
    const uint32_t mip = d.filter & 3u, mag = (d.filter >> 2) & 3u, min = (d.filter >> 4) & 3u;
    const uint32_t reduction = (d.filter >> 7) & 3u;
    s.info.minFilter = min ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    s.info.magFilter = mag ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    s.info.mipmapMode = mip ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    if (d.filter & 0x40u) { // D3D12_ANISOTROPIC_FILTERING_BIT
        s.info.anisotropyEnable = VK_TRUE;
        s.info.maxAnisotropy = static_cast<float>(std::clamp(d.max_anisotropy, 1u, 16u));
    }
    s.info.addressModeU = d3d12_address(d.address_u);
    s.info.addressModeV = d3d12_address(d.address_v);
    s.info.addressModeW = d3d12_address(d.address_w);
    s.info.mipLodBias = d.mip_lod_bias;
    s.info.minLod = d.min_lod;
    s.info.maxLod = std::max(d.max_lod, d.min_lod);
    if (reduction == 1) { // COMPARISON
        s.compare = compare_op(d.comparison_func ? d.comparison_func - 1 : 0);
        s.info.compareEnable = VK_TRUE;
        s.info.compareOp = s.compare;
    } else {
        s.reduction = reduction_mode(reduction - (reduction ? 1u : 0u));
    }
    const float* c = d.border_color;
    auto is = [&](float r, float g, float b, float a) { return c[0] == r && c[1] == g && c[2] == b && c[3] == a; };
    if (is(0, 0, 0, 0)) {
        s.info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    } else if (is(0, 0, 0, 1)) {
        s.info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    } else if (is(1, 1, 1, 1)) {
        s.info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    } else {
        s.info.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
        s.custom_border = true;
        std::copy(c, c + 4, s.border.float32);
    }
    apply(s, limits);
    return s;
}

Sampler sampler_from_words(const std::array<uint32_t, 4>& w, const SamplerLimits& limits) noexcept {
    Sampler s = base();
    bool exact = true;
    // Word 0
    s.info.addressModeU = hw_address(bits(w[0], 0, 3), exact);
    s.info.addressModeV = hw_address(bits(w[0], 3, 3), exact);
    s.info.addressModeW = hw_address(bits(w[0], 6, 3), exact);
    const uint32_t aniso_ratio = bits(w[0], 9, 3); // log2: 1x .. 16x
    s.compare = compare_op(bits(w[0], 12, 3));
    const bool unnormalized = bits(w[0], 15, 1) != 0;
    s.reduction = reduction_mode(bits(w[0], 29, 2));
    // Word 1: unsigned 4.8 fixed point.
    s.info.minLod = static_cast<float>(bits(w[1], 0, 12)) / 256.0f;
    s.info.maxLod = static_cast<float>(bits(w[1], 12, 12)) / 256.0f;
    // Word 2: signed 5.8 fixed point, then the filters.
    const int32_t bias = static_cast<int32_t>(bits(w[2], 0, 14) << 18) >> 18;
    s.info.mipLodBias = static_cast<float>(bias) / 256.0f;
    const uint32_t mag = bits(w[2], 20, 2), min = bits(w[2], 22, 2);
    const uint32_t z = bits(w[2], 24, 2), mip = bits(w[2], 26, 2);
    // SQ_TEX_XY_FILTER: 0 point, 1 bilinear, 2 aniso point, 3 aniso bilinear.
    s.info.magFilter = (mag & 1u) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    s.info.minFilter = (min & 1u) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    if ((mag >= 2 || min >= 2) && aniso_ratio > 0) {
        s.info.anisotropyEnable = VK_TRUE;
        s.info.maxAnisotropy = static_cast<float>(1u << std::min(aniso_ratio, 4u));
    }
    // SQ_TEX_Z_FILTER: 0 none (the XY filters apply), 1 point, 2 linear.
    // Vulkan filters every axis alike.
    if (z != 0 && (z == 2) != (s.info.minFilter == VK_FILTER_LINEAR))
        exact = false;
    // SQ_TEX_MIP_FILTER: 0 none, 1 point, 2 linear, 3 point (aniso adjust).
    s.info.mipmapMode = mip == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    if (mip == 0) {
        // The base level only, keeping the min/mag choice: the Vulkan
        // spec's suggested form (minLod 0, maxLod 0.25, nearest mips).
        s.info.minLod = 0.0f;
        s.info.maxLod = 0.25f;
    }
    s.info.maxLod = std::max(s.info.maxLod, s.info.minLod);
    // Word 3: SQ_TEX_BORDER_COLOR.
    switch (bits(w[3], 30, 2)) {
    case 0: s.info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK; break;
    case 1: s.info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK; break;
    case 2: s.info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE; break;
    default:
        s.info.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
        s.custom_border = true;
        s.border_index = bits(w[3], 0, 12);
        break;
    }
    if (unnormalized) {
        // Vulkan's limits on unnormalized coordinates.
        const VkSamplerCreateInfo before = s.info;
        s.info.unnormalizedCoordinates = VK_TRUE;
        s.info.minFilter = s.info.magFilter;
        s.info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        s.info.minLod = s.info.maxLod = 0.0f;
        s.info.anisotropyEnable = VK_FALSE;
        s.info.maxAnisotropy = 1.0f;
        for (VkSamplerAddressMode* m : {&s.info.addressModeU, &s.info.addressModeV}) {
            if (*m != VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER)
                *m = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        }
        if (before.minFilter != before.magFilter || before.anisotropyEnable ||
            before.addressModeU != s.info.addressModeU || before.addressModeV != s.info.addressModeV)
            exact = false;
    }
    // Not carried: performance hints (ANISO_THRESHOLD, ANISO_BIAS,
    // PERF_MIP, PERF_Z, LOD_BIAS_SEC, MIP_POINT_PRECLAMP), TRUNC_COORD and
    // MC_COORD_TRUNC (point-sampling rounding), degamma control, and
    // DISABLE_CUBE_WRAP (VK_EXT_non_seamless_cube_map if a title needs it).
    s.exact = exact;
    apply(s, limits);
    return s;
}

// Derived from larp crates/larp-gpu/src/sampler.rs (`console`, `Fields`)
// @ 9135afc: the word layout and the encodings of each word.
Sampler sampler_from_console(const std::array<uint32_t, 27>& w, const SamplerLimits& limits) noexcept {
    Sampler s = base();
    bool exact = true;
    const uint32_t mag = w[1], min = w[2], mip = w[3], z = w[4];
    s.info.magFilter = (mag == 1 || mag == 3) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    s.info.minFilter = (min == 1 || min == 3) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    if (mag >= 2 || min >= 2) {
        s.info.anisotropyEnable = VK_TRUE;
        s.info.maxAnisotropy = static_cast<float>(std::clamp(w[13], 1u, 16u));
    }
    if (z != 0 && (z == 2) != (s.info.minFilter == VK_FILTER_LINEAR))
        exact = false;
    s.reduction = reduction_mode(w[5]);
    s.info.addressModeU = d3d12_address(w[6]);
    s.info.addressModeV = d3d12_address(w[7]);
    s.info.addressModeW = d3d12_address(w[8]);
    const auto f = [&](size_t i) { return std::bit_cast<float>(w[i]); };
    s.info.mipmapMode = mip == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    s.info.minLod = f(9);
    s.info.maxLod = std::max(f(10), f(9));
    if (mip == 0) {
        s.info.minLod = 0.0f;
        s.info.maxLod = 0.25f;
    }
    s.info.mipLodBias = f(11);
    s.compare = compare_op(w[16] ? w[16] - 1 : 0);
    const float c[4] = {f(17), f(18), f(19), f(20)};
    auto is = [&](float r, float g, float b, float a) { return c[0] == r && c[1] == g && c[2] == b && c[3] == a; };
    if (is(0, 0, 0, 0)) {
        s.info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    } else if (is(0, 0, 0, 1)) {
        s.info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    } else if (is(1, 1, 1, 1)) {
        s.info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    } else {
        s.info.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
        s.custom_border = true;
        std::copy(c, c + 4, s.border.float32);
    }
    s.exact = exact;
    apply(s, limits);
    return s;
}

} // namespace larpvk::translate
