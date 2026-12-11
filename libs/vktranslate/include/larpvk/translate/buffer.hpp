// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>
#include <vulkan/vulkan_core.h>

namespace larpvk::translate {

/// A buffer view as the descriptor heap takes it, plus the two per-slot
/// dwords the replacement shaders read (`t253` shifts, `t255` strides).
struct BufferView {
    /// STORAGE_BUFFER (raw, structured), UNIFORM_TEXEL_BUFFER or
    /// STORAGE_TEXEL_BUFFER (typed), UNIFORM_BUFFER (constant).
    VkDescriptorType type;
    VkDeviceAddressRangeEXT range;
    VkFormat format; ///< typed views
    /// Raw and structured: the bytes by which `range` begins before the
    /// console's view (it starts at the alignment boundary at or below);
    /// the shader adds them to every offset. The `t253` dword.
    uint32_t shift;
    /// Bytes per element (structured: the stride; raw: 1; typed: the
    /// format's), ORed with `view_kind_bits`. The `t255` dword.
    uint32_t stride_word;
    /// Unordered access with a counter: the counter's address (0 if none).
    VkDeviceAddress counter;
    bool ok;
};

/// D3D12_SHADER_RESOURCE_VIEW_DESC of a buffer (10 dwords; the union at
/// dword 4: FirstElement (64-bit), NumElements, StructureByteStride, Flags).
/// `base`: the buffer's device address (S5: the console address).
/// `alignment`: minStorageBufferOffsetAlignment.
BufferView srv_buffer(VkDeviceAddress base, const std::array<uint32_t, 10>& desc, uint32_t alignment) noexcept;

/// D3D12_UNORDERED_ACCESS_VIEW_DESC of a buffer (the union at dword 2:
/// FirstElement, NumElements, StructureByteStride, CounterOffsetInBytes
/// (64-bit, dword 6), Flags (dword 8)). `counter_base`: the counter
/// resource's address, 0 if none.
BufferView uav_buffer(VkDeviceAddress base, VkDeviceAddress counter_base, const std::array<uint32_t, 10>& desc,
                      uint32_t alignment) noexcept;

/// D3D12_CONSTANT_BUFFER_VIEW_DESC: address and size.
BufferView cbv(VkDeviceAddress address, uint32_t size) noexcept;

} // namespace larpvk::translate
