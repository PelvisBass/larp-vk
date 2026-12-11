// SPDX-License-Identifier: GPL-3.0-or-later
//
// A SPIR-V module builder.
//
// Design goals, in order:
//  1. Any front end can drive it. The builder knows SPIR-V, not GFX10 and
//     not DXIL: lowering code (the Rust fork's `emit/lower.rs` today, the C++
//     rewrite's lowering later) decides what to emit.
//  2. Everything is reachable. Besides the typed helpers, `op()` emits any
//     instruction from its opcode and operand words, so a missing helper
//     never blocks a lowering.
//  3. Output is deterministic. The same calls in the same order give the same
//     words, so translations can be cached and compared byte for byte.
//
// Layout follows the SPIR-V "logical layout of a module" (spec 2.4): the
// builder keeps one word stream per section and concatenates them on
// `finish()`, so callers may declare types, decorations and functions in
// any order.
#pragma once

#include <spirv/unified1/spirv.hpp11>

#include <cstdint>
#include <initializer_list>
#include <map>
#include <span>
#include <string_view>
#include <vector>

namespace larpvk::spirv {

using Id = uint32_t;

/// SPIR-V version words for `Module`'s constructor.
inline constexpr uint32_t kSpirv13 = 0x00010300;
inline constexpr uint32_t kSpirv15 = 0x00010500;
inline constexpr uint32_t kSpirv16 = 0x00010600;

/// Generator magic number placed in the header (spec 2.3, word 2). 0 means
/// "unregistered"; registering a number with Khronos is a later step.
inline constexpr uint32_t kGeneratorMagic = 0;

/// Append the words of a literal string (nul-terminated, padded to a word).
void append_string(std::vector<uint32_t>& out, std::string_view s);

class Module {
public:
    explicit Module(uint32_t spirv_version = kSpirv16);

    /// A fresh result id.
    Id id() { return next_id_++; }
    /// One past the largest id handed out (the header's bound).
    uint32_t bound() const { return next_id_; }

    // ---- Module-level declarations (each deduplicated) ------------------
    void capability(spv::Capability cap);
    void extension(std::string_view name);
    Id ext_inst_import(std::string_view name);
    /// The GLSL.std.450 extended instruction set, imported on first use.
    Id glsl450();
    void memory_model(spv::AddressingModel addressing, spv::MemoryModel memory);
    void entry_point(spv::ExecutionModel model, Id function, std::string_view name, std::span<const Id> interface);
    void execution_mode(Id function, spv::ExecutionMode mode, std::initializer_list<uint32_t> literals = {});
    void execution_mode_id(Id function, spv::ExecutionMode mode, std::initializer_list<Id> ids);

    // ---- Debug and annotations ------------------------------------------
    void name(Id target, std::string_view name);
    void member_name(Id type, uint32_t member, std::string_view name);
    void decorate(Id target, spv::Decoration decoration, std::initializer_list<uint32_t> literals = {});
    void decorate_id(Id target, spv::Decoration decoration, std::initializer_list<Id> ids);
    void member_decorate(Id type, uint32_t member, spv::Decoration decoration,
                         std::initializer_list<uint32_t> literals = {});

    // ---- Types (deduplicated by their operands) -------------------------
    Id type_void();
    Id type_bool();
    Id type_int(uint32_t width, bool is_signed);
    Id type_uint(uint32_t width = 32) { return type_int(width, false); }
    Id type_sint(uint32_t width = 32) { return type_int(width, true); }
    Id type_float(uint32_t width = 32);
    Id type_vector(Id component, uint32_t count);
    Id type_array(Id element, Id length_constant);
    Id type_runtime_array(Id element);
    /// Structs are never deduplicated: two structs with the same members may
    /// carry different decorations.
    Id type_struct(std::span<const Id> members);
    Id type_struct(std::initializer_list<Id> members) { return type_struct(std::span(members.begin(), members.size())); }
    Id type_pointer(spv::StorageClass storage, Id pointee);
    /// A pointer type declared before its pointee (needed for recursive
    /// PhysicalStorageBuffer structs); emits OpTypeForwardPointer.
    Id type_forward_pointer(spv::StorageClass storage);
    void complete_forward_pointer(Id pointer, Id pointee);
    Id type_function(Id return_type, std::span<const Id> params);
    Id type_function(Id return_type, std::initializer_list<Id> params = {}) {
        return type_function(return_type, std::span(params.begin(), params.size()));
    }

    // ---- Constants (deduplicated) ---------------------------------------
    Id constant_bool(bool value);
    Id constant_u32(uint32_t value);
    Id constant_i32(int32_t value);
    Id constant_f32(float value);
    /// A scalar constant of `type` from raw words (1 word for <=32 bits, 2 for 64).
    Id constant(Id type, std::initializer_list<uint32_t> words);
    Id constant_composite(Id type, std::span<const Id> parts);
    Id constant_null(Id type);
    Id spec_constant_u32(uint32_t default_value);

    // ---- Global variables -----------------------------------------------
    /// An OpVariable outside any function. Storage class is taken from the
    /// pointer type's declaration.
    Id global_variable(Id pointer_type, spv::StorageClass storage, Id initializer = 0);

    // ---- Untyped pointers and descriptor heaps (SPV_KHR_untyped_pointers,
    // SPV_EXT_descriptor_heap). The caller declares the capabilities and
    // extensions.
    /// OpTypeImage (deduplicated).
    Id type_image(Id sampled_type, spv::Dim dim, uint32_t depth, bool arrayed, bool multisampled, uint32_t sampled,
                  spv::ImageFormat format);
    /// OpTypeUntypedPointerKHR (deduplicated per storage class).
    Id type_untyped_pointer(spv::StorageClass storage);
    /// OpTypeBufferEXT: a buffer descriptor whose data lives in `storage`
    /// (Uniform or StorageBuffer). Deduplicated.
    Id type_buffer(spv::StorageClass storage);
    /// OpUntypedVariableKHR at module scope; `data_type` optional.
    Id untyped_variable(Id untyped_pointer_type, spv::StorageClass storage, Id data_type = 0);
    /// The heap variable for `builtin` (ResourceHeapEXT or SamplerHeapEXT):
    /// an untyped UniformConstant variable decorated with the built-in.
    Id heap_variable(spv::BuiltIn builtin);
    /// OpConstantSizeOfEXT: the device's size of descriptor type `type`.
    Id constant_size_of(Id result_type, Id type);

    // ---- Functions --------------------------------------------------------
    /// Begin a function; returns its id. Parameters are added with
    /// `function_parameter` before the first `label`.
    Id begin_function(Id return_type, Id function_type,
                      spv::FunctionControlMask control = spv::FunctionControlMask::MaskNone);
    Id function_parameter(Id type);
    /// A function-scope OpVariable; placed at the start of the entry block
    /// whatever the order of calls (the spec requires that).
    Id local_variable(Id pointer_type, Id initializer = 0);
    void end_function();

    /// Start a block. Returns `label` (allocated if 0).
    Id label(Id label = 0);

    // ---- Instructions inside a function ----------------------------------
    /// Emit an instruction with a result: `%r = op %type operands...`.
    Id op(spv::Op opcode, Id result_type, std::initializer_list<uint32_t> operands);
    Id op(spv::Op opcode, Id result_type, std::span<const uint32_t> operands);
    /// Emit an instruction without result or type.
    void op_void(spv::Op opcode, std::initializer_list<uint32_t> operands);
    void op_void(spv::Op opcode, std::span<const uint32_t> operands);

    // Common helpers (all expressible through `op`):
    Id load(Id type, Id pointer, spv::MemoryAccessMask access = spv::MemoryAccessMask::MaskNone,
            uint32_t alignment = 0);
    void store(Id pointer, Id value, spv::MemoryAccessMask access = spv::MemoryAccessMask::MaskNone,
               uint32_t alignment = 0);
    Id access_chain(Id pointer_type, Id base, std::initializer_list<Id> indices);
    Id ext_inst(Id result_type, Id set, uint32_t instruction, std::initializer_list<Id> operands);

    // Structured control flow.
    void selection_merge(Id merge_block, spv::SelectionControlMask control = spv::SelectionControlMask::MaskNone);
    void loop_merge(Id merge_block, Id continue_block, spv::LoopControlMask control = spv::LoopControlMask::MaskNone);
    void branch(Id target);
    void branch_conditional(Id condition, Id true_label, Id false_label);
    void return_void();
    void return_value(Id value);

    /// The finished module: header plus every section in layout order.
    std::vector<uint32_t> finish() const;

private:
    using Stream = std::vector<uint32_t>;
    static void put(Stream& s, spv::Op opcode, std::span<const uint32_t> words);
    /// Emit `opcode` once per distinct operand list. `typed`: operands[0] is a
    /// result type, written before the result id.
    Id dedup(Stream& section, spv::Op opcode, std::span<const uint32_t> operands_without_result, bool typed = false);

    uint32_t version_;
    Id next_id_ = 1;

    Stream capabilities_, extensions_, imports_, memory_model_, entry_points_, execution_modes_;
    Stream debug_names_, annotations_, globals_;
    Stream functions_;

    // Current function: header and parameters go straight to functions_; its
    // local variables and body are buffered so variables can be hoisted.
    bool in_function_ = false;
    bool entry_block_started_ = false;
    Stream locals_, body_;
    size_t entry_label_end_ = 0; // end of the entry OpLabel inside body_

    std::map<std::vector<uint32_t>, Id> dedup_;
    std::map<uint32_t, bool> capabilities_seen_;
    std::map<std::vector<uint32_t>, bool> extensions_seen_;
    Id glsl450_ = 0;
};

} // namespace larpvk::spirv
