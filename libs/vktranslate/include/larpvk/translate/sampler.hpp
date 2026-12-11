// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>
#include <vulkan/vulkan_core.h>

namespace larpvk::translate {

/// A console sampler as Vulkan has it.
struct Sampler {
    /// `pNext` is null. Chain `VkSamplerReductionModeCreateInfo` when
    /// `reduction` is not the weighted average, and
    /// `VkSamplerCustomBorderColorCreateInfoEXT` when `custom_border`.
    VkSamplerCreateInfo info;
    VkSamplerReductionMode reduction;
    /// Hardware words compare in the sampling instruction, not the sampler:
    /// `info.compareEnable` is false and `compare` is the op to set for
    /// depth-comparison uses. For a D3D12 description both agree.
    VkCompareOp compare;
    bool custom_border;
    VkClearColorValue border;    ///< when `custom_border` and the colour is in the description
    uint32_t border_index;       ///< hardware words: the border-colour table entry (`custom_border`)
    /// False where Vulkan has no exact form and the nearest was taken
    /// (half-border and mirror-once-border addressing, a Z filter unlike
    /// the XY one, unnormalized coordinates with incompatible state).
    bool exact;
};

/// The device limits a translation must respect
/// (`VkPhysicalDeviceLimits`). A value past one is clamped and the result
/// marked inexact.
struct SamplerLimits {
    float max_lod_bias;   ///< maxSamplerLodBias (15 on the RTX 5070; the hardware field reaches 32)
    float max_anisotropy; ///< maxSamplerAnisotropy
};

/// `D3D12_SAMPLER_DESC`, 13 dwords as the title passes them.
struct D3D12SamplerDesc {
    uint32_t filter;
    uint32_t address_u, address_v, address_w;
    float mip_lod_bias;
    uint32_t max_anisotropy;
    uint32_t comparison_func;
    float border_color[4];
    float min_lod, max_lod;
};
static_assert(sizeof(D3D12SamplerDesc) == 13 * 4);

Sampler sampler_from_d3d12(const D3D12SamplerDesc& desc, const SamplerLimits& limits) noexcept;

/// The GPU's four sampler words (`SQ_IMG_SAMP_WORD0-3`, GFX10.3): what
/// immediate samplers in shader code hold.
Sampler sampler_from_words(const std::array<uint32_t, 4>& words, const SamplerLimits& limits) noexcept;

/// The console's own sampler description (27 dwords, `CreateSamplerX`):
/// 0 flags; 1-4 magnification, minification, mip and Z filters (the
/// hardware's encodings); 5 filter mode; 6-8 D3D12 address modes; 9-11
/// minimum LOD, maximum LOD, LOD bias (floats); 12 secondary bias;
/// 13 anisotropy (1-16); 14-15 its bias and threshold; 16 D3D12
/// comparison function; 17-20 border colour (floats); 21-26 tuning.
/// Layout from the fork (see the source).
Sampler sampler_from_console(const std::array<uint32_t, 27>& words, const SamplerLimits& limits) noexcept;

} // namespace larpvk::translate
