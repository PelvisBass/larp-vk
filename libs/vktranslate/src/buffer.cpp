// SPDX-License-Identifier: GPL-3.0-or-later
//
// Description layouts from the Windows SDK's d3d12.h (D3D12_BUFFER_SRV,
// D3D12_BUFFER_UAV, D3D12_BUFFER_SRV_FLAG_RAW / _UAV_FLAG_RAW = 1).
//
// Derived from larp crates/larp-shader/src/emit/shader.rs (SLOT_SHIFTS,
// SLOT_STRIDES) and crates/larp-gpu/src/descriptor/host.rs (`view_stride`)
// @ 9135afc: what the t253 and t255 dwords hold.
#include "larpvk/translate/buffer.hpp"

#include "larpvk/translate/format.hpp"

namespace larpvk::translate {
namespace {

uint64_t u64(uint32_t lo, uint32_t hi) noexcept { return uint64_t(lo) | uint64_t(hi) << 32; }

BufferView make(VkDeviceAddress base, uint64_t first, uint32_t count, uint32_t stride, uint32_t flags,
                uint32_t dxgi, bool storage, uint32_t alignment) noexcept {
    BufferView v{};
    const bool raw = flags & 1u;
    if (raw || stride) {
        const uint32_t elem = raw ? 4u : stride; // raw views count dwords
        const VkDeviceAddress start = base + first * elem;
        const VkDeviceAddress aligned = alignment ? start / alignment * alignment : start;
        v.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        v.shift = static_cast<uint32_t>(start - aligned);
        v.range = {aligned, v.shift + uint64_t(count) * elem};
        v.stride_word = raw ? 1u : stride;
        v.ok = elem % 4 == 0;
        return v;
    }
    const Format f = format(dxgi);
    v.type = storage ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    v.format = f.vk;
    // Typed views need only single-texel alignment (Vulkan 1.3
    // texelBufferAlignment): no shift.
    v.range = {base + first * f.bytes, uint64_t(count) * f.bytes};
    v.stride_word = f.bytes | view_kind_bits(dxgi);
    v.ok = f.vk != VK_FORMAT_UNDEFINED && f.block == 1 && f.bytes > 0;
    return v;
}

} // namespace

BufferView srv_buffer(VkDeviceAddress base, const std::array<uint32_t, 10>& d, uint32_t alignment) noexcept {
    if (d[1] != 1) // D3D12_SRV_DIMENSION_BUFFER
        return {};
    return make(base, u64(d[4], d[5]), d[6], d[7], d[8], d[0], false, alignment);
}

BufferView uav_buffer(VkDeviceAddress base, VkDeviceAddress counter_base, const std::array<uint32_t, 10>& d,
                      uint32_t alignment) noexcept {
    if (d[1] != 1) // D3D12_UAV_DIMENSION_BUFFER
        return {};
    BufferView v = make(base, u64(d[2], d[3]), d[4], d[5], d[8], d[0], true, alignment);
    if (counter_base)
        v.counter = counter_base + u64(d[6], d[7]);
    return v;
}

BufferView cbv(VkDeviceAddress address, uint32_t size) noexcept {
    BufferView v{};
    v.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    v.range = {address, size};
    v.ok = size > 0 && size <= 65536;
    return v;
}

} // namespace larpvk::translate
