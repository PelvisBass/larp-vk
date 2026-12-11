// SPDX-License-Identifier: GPL-3.0-or-later
//
// D3D12 command signatures (ExecuteIndirect) as a plan for Vulkan's
// vkCmd*Indirect / vkCmd*IndirectCount. Stateless: takes the signature's
// record stride and its D3D12_INDIRECT_ARGUMENT_DESCs (each a type and up
// to three 32-bit fields, as D3D12 lays them out) and says where the action
// (draw, indexed draw, dispatch, mesh dispatch) sits in each record and
// whether Vulkan can consume the records as they are.
//
// The action arguments match Vulkan's command structs byte for byte:
//   D3D12_DRAW_ARGUMENTS          == VkDrawIndirectCommand            (16)
//   D3D12_DRAW_INDEXED_ARGUMENTS  == VkDrawIndexedIndirectCommand     (20)
//   D3D12_DISPATCH_ARGUMENTS      == VkDispatchIndirectCommand        (12)
//   D3D12_DISPATCH_MESH_ARGUMENTS == VkDrawMeshTasksIndirectCommandEXT (12)
// so a record whose only other arguments come before the action can be
// read in place at `record + action_offset` with the record stride. The
// count buffer means the same in both APIs: min(max_count, *count).
//
// First used by an experimental Vulkan backend.

#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace larpvk::translate {

/// D3D12_INDIRECT_ARGUMENT_TYPE.
enum class IndirectArg : uint32_t {
    Draw = 0,
    DrawIndexed = 1,
    Dispatch = 2,
    VertexBufferView = 3,
    IndexBufferView = 4,
    Constant = 5,
    ConstantBufferView = 6,
    ShaderResourceView = 7,
    UnorderedAccessView = 8,
    DispatchRays = 9,
    DispatchMesh = 10,
    IncrementingConstant = 11,
};

/// The draw or dispatch that ends a signature.
enum class IndirectAction : uint8_t {
    None,
    Draw,         ///< vkCmdDrawIndirect(Count)
    DrawIndexed,  ///< vkCmdDrawIndexedIndirect(Count)
    Dispatch,     ///< vkCmdDispatchIndirect (Vulkan has no count variant)
    DispatchMesh, ///< vkCmdDrawMeshTasksIndirect(Count)EXT
    DispatchRays, ///< no direct Vulkan equivalent (vkCmdTraceRaysIndirect2KHR differs)
};

/// One D3D12_INDIRECT_ARGUMENT_DESC: the type, then the union's fields
/// (Constant: RootParameterIndex, DestOffsetIn32BitValues,
/// Num32BitValuesToSet; VertexBuffer: Slot; views: RootParameterIndex).
using IndirectArgDesc = std::array<uint32_t, 4>;

/// Bytes the argument takes in each record (D3D12 packs arguments in
/// order with no padding). 0 for types this does not know, and for
/// IncrementingConstant (written by the runtime, not read from the buffer).
uint32_t indirect_arg_size(const IndirectArgDesc& arg) noexcept;

struct IndirectPlan {
    IndirectAction action = IndirectAction::None;
    /// Byte offset of the action's arguments within each record: add it
    /// to the argument buffer offset handed to Vulkan.
    uint32_t action_offset = 0;
    /// Size of the action's arguments (the Vulkan command struct).
    uint32_t action_size = 0;
    /// The record stride to hand Vulkan (the signature's).
    uint32_t stride = 0;
    /// Arguments before the action that change state per record (vertex
    /// or index buffer, root constants, root views). Vulkan's plain
    /// indirect commands cannot apply them; with any, `native` is false
    /// and the caller needs device-generated commands or a CPU/GPU
    /// expansion.
    uint32_t state_args = 0;
    /// The records can be handed to vkCmd*Indirect(Count) unchanged.
    bool native = false;
    /// The signature is well formed: exactly one action, last, inside
    /// the stride.
    bool ok = false;
};

/// Plans an ExecuteIndirect with the given signature. `stride` is
/// D3D12_COMMAND_SIGNATURE_DESC::ByteStride.
IndirectPlan plan_indirect(uint32_t stride, std::span<const IndirectArgDesc> args) noexcept;

/// Vulkan's rule for the stride of a multi-draw: a multiple of 4 and at
/// least the command struct. With `draw_count` 1 any stride is valid.
bool vulkan_indirect_stride_ok(const IndirectPlan& plan, uint32_t draw_count) noexcept;

} // namespace larpvk::translate
