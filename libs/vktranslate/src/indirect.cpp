// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/indirect.hpp"

namespace larpvk::translate {

namespace {

IndirectAction action_of(uint32_t type) noexcept {
    switch (static_cast<IndirectArg>(type)) {
    case IndirectArg::Draw:
        return IndirectAction::Draw;
    case IndirectArg::DrawIndexed:
        return IndirectAction::DrawIndexed;
    case IndirectArg::Dispatch:
        return IndirectAction::Dispatch;
    case IndirectArg::DispatchMesh:
        return IndirectAction::DispatchMesh;
    case IndirectArg::DispatchRays:
        return IndirectAction::DispatchRays;
    default:
        return IndirectAction::None;
    }
}

} // namespace

uint32_t indirect_arg_size(const IndirectArgDesc& arg) noexcept {
    switch (static_cast<IndirectArg>(arg[0])) {
    case IndirectArg::Draw:
        return 16; // D3D12_DRAW_ARGUMENTS
    case IndirectArg::DrawIndexed:
        return 20; // D3D12_DRAW_INDEXED_ARGUMENTS
    case IndirectArg::Dispatch:
        return 12; // D3D12_DISPATCH_ARGUMENTS
    case IndirectArg::VertexBufferView:
        return 16; // D3D12_VERTEX_BUFFER_VIEW
    case IndirectArg::IndexBufferView:
        return 16; // D3D12_INDEX_BUFFER_VIEW
    case IndirectArg::Constant:
        return 4 * arg[3]; // Num32BitValuesToSet
    case IndirectArg::ConstantBufferView:
    case IndirectArg::ShaderResourceView:
    case IndirectArg::UnorderedAccessView:
        return 8; // D3D12_GPU_VIRTUAL_ADDRESS
    case IndirectArg::DispatchRays:
        return 104; // D3D12_DISPATCH_RAYS_DESC
    case IndirectArg::DispatchMesh:
        return 12; // D3D12_DISPATCH_MESH_ARGUMENTS
    default:
        return 0;
    }
}

IndirectPlan plan_indirect(uint32_t stride, std::span<const IndirectArgDesc> args) noexcept {
    IndirectPlan p;
    p.stride = stride;
    if (args.empty()) return p;

    uint32_t offset = 0;
    for (size_t i = 0; i < args.size(); ++i) {
        const IndirectArgDesc& a = args[i];
        const IndirectAction act = action_of(a[0]);
        const bool last = i + 1 == args.size();
        if (act != IndirectAction::None) {
            if (!last) return p; // D3D12: the action ends the signature
            p.action = act;
            p.action_offset = offset;
            p.action_size = indirect_arg_size(a);
        } else {
            const uint32_t size = indirect_arg_size(a);
            if (size == 0 && static_cast<IndirectArg>(a[0]) != IndirectArg::IncrementingConstant) return p;
            ++p.state_args;
            offset += size;
        }
    }
    if (p.action == IndirectAction::None) return p;
    if (uint64_t(p.action_offset) + p.action_size > stride) return p;

    p.ok = true;
    p.native = p.state_args == 0 && p.action != IndirectAction::DispatchRays;
    return p;
}

bool vulkan_indirect_stride_ok(const IndirectPlan& plan, uint32_t draw_count) noexcept {
    if (draw_count <= 1) return true;
    return plan.stride % 4 == 0 && plan.stride >= plan.action_size;
}

} // namespace larpvk::translate
