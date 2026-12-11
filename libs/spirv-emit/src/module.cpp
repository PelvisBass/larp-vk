// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/spirv/module.hpp"

#include <bit>
#include <cassert>
#include <cstring>
#include <stdexcept>

namespace larpvk::spirv {

namespace {

uint32_t u(spv::Op op) { return static_cast<uint32_t>(op); }
template <typename E> uint32_t w(E e) { return static_cast<uint32_t>(e); }

} // namespace

void append_string(std::vector<uint32_t>& out, std::string_view s) {
    // Characters packed little-endian, nul-terminated, padded with zeros.
    const size_t words = s.size() / 4 + 1;
    const size_t base = out.size();
    out.resize(base + words, 0);
    for (size_t i = 0; i < s.size(); ++i)
        out[base + i / 4] |= uint32_t(static_cast<unsigned char>(s[i])) << (8 * (i % 4));
}

Module::Module(uint32_t spirv_version) : version_(spirv_version) {}

void Module::put(Stream& s, spv::Op opcode, std::span<const uint32_t> words) {
    const size_t count = words.size() + 1;
    if (count > 0xffff) throw std::length_error("SPIR-V instruction exceeds 65535 words");
    s.push_back(uint32_t(count) << spv::WordCountShift | u(opcode));
    s.insert(s.end(), words.begin(), words.end());
}

Id Module::dedup(Stream& section, spv::Op opcode, std::span<const uint32_t> operands, bool typed) {
    std::vector<uint32_t> key;
    key.reserve(operands.size() + 1);
    key.push_back(u(opcode));
    key.insert(key.end(), operands.begin(), operands.end());
    if (auto it = dedup_.find(key); it != dedup_.end()) return it->second;
    const Id r = id();
    // Typed instructions (constants) put the result type before the result id.
    std::vector<uint32_t> words;
    words.reserve(operands.size() + 1);
    auto rest = operands.begin();
    if (typed) words.push_back(*rest++);
    words.push_back(r);
    words.insert(words.end(), rest, operands.end());
    put(section, opcode, words);
    dedup_.emplace(std::move(key), r);
    return r;
}

// ---- Module-level ----------------------------------------------------------

void Module::capability(spv::Capability cap) {
    if (capabilities_seen_.emplace(w(cap), true).second) {
        const uint32_t words[] = {w(cap)};
        put(capabilities_, spv::Op::OpCapability, words);
    }
}

void Module::extension(std::string_view name) {
    std::vector<uint32_t> words;
    append_string(words, name);
    if (extensions_seen_.emplace(words, true).second) put(extensions_, spv::Op::OpExtension, words);
}

Id Module::ext_inst_import(std::string_view name) {
    std::vector<uint32_t> words;
    append_string(words, name);
    return dedup(imports_, spv::Op::OpExtInstImport, words);
}

Id Module::glsl450() {
    if (!glsl450_) glsl450_ = ext_inst_import("GLSL.std.450");
    return glsl450_;
}

void Module::memory_model(spv::AddressingModel addressing, spv::MemoryModel memory) {
    memory_model_.clear();
    const uint32_t words[] = {w(addressing), w(memory)};
    put(memory_model_, spv::Op::OpMemoryModel, words);
}

void Module::entry_point(spv::ExecutionModel model, Id function, std::string_view name,
                         std::span<const Id> interface) {
    std::vector<uint32_t> words = {w(model), function};
    append_string(words, name);
    words.insert(words.end(), interface.begin(), interface.end());
    put(entry_points_, spv::Op::OpEntryPoint, words);
}

void Module::execution_mode(Id function, spv::ExecutionMode mode, std::initializer_list<uint32_t> literals) {
    std::vector<uint32_t> words = {function, w(mode)};
    words.insert(words.end(), literals.begin(), literals.end());
    put(execution_modes_, spv::Op::OpExecutionMode, words);
}

void Module::execution_mode_id(Id function, spv::ExecutionMode mode, std::initializer_list<Id> ids) {
    std::vector<uint32_t> words = {function, w(mode)};
    words.insert(words.end(), ids.begin(), ids.end());
    put(execution_modes_, spv::Op::OpExecutionModeId, words);
}

// ---- Debug and annotations ---------------------------------------------------

void Module::name(Id target, std::string_view name) {
    std::vector<uint32_t> words = {target};
    append_string(words, name);
    put(debug_names_, spv::Op::OpName, words);
}

void Module::member_name(Id type, uint32_t member, std::string_view name) {
    std::vector<uint32_t> words = {type, member};
    append_string(words, name);
    put(debug_names_, spv::Op::OpMemberName, words);
}

void Module::decorate(Id target, spv::Decoration decoration, std::initializer_list<uint32_t> literals) {
    std::vector<uint32_t> words = {target, w(decoration)};
    words.insert(words.end(), literals.begin(), literals.end());
    put(annotations_, spv::Op::OpDecorate, words);
}

void Module::decorate_id(Id target, spv::Decoration decoration, std::initializer_list<Id> ids) {
    std::vector<uint32_t> words = {target, w(decoration)};
    words.insert(words.end(), ids.begin(), ids.end());
    put(annotations_, spv::Op::OpDecorateId, words);
}

void Module::member_decorate(Id type, uint32_t member, spv::Decoration decoration,
                             std::initializer_list<uint32_t> literals) {
    std::vector<uint32_t> words = {type, member, w(decoration)};
    words.insert(words.end(), literals.begin(), literals.end());
    put(annotations_, spv::Op::OpMemberDecorate, words);
}

// ---- Types -----------------------------------------------------------------------

Id Module::type_void() { return dedup(globals_, spv::Op::OpTypeVoid, {}); }
Id Module::type_bool() { return dedup(globals_, spv::Op::OpTypeBool, {}); }

Id Module::type_int(uint32_t width, bool is_signed) {
    const uint32_t ops[] = {width, is_signed ? 1u : 0u};
    return dedup(globals_, spv::Op::OpTypeInt, ops);
}

Id Module::type_float(uint32_t width) {
    const uint32_t ops[] = {width};
    return dedup(globals_, spv::Op::OpTypeFloat, ops);
}

Id Module::type_vector(Id component, uint32_t count) {
    const uint32_t ops[] = {component, count};
    return dedup(globals_, spv::Op::OpTypeVector, ops);
}

Id Module::type_array(Id element, Id length_constant) {
    const uint32_t ops[] = {element, length_constant};
    return dedup(globals_, spv::Op::OpTypeArray, ops);
}

Id Module::type_runtime_array(Id element) {
    // Not deduplicated: runtime arrays are decorated with ArrayStride, and two
    // arrays of one element type may need different strides.
    const Id r = id();
    const uint32_t words[] = {r, element};
    put(globals_, spv::Op::OpTypeRuntimeArray, words);
    return r;
}

Id Module::type_struct(std::span<const Id> members) {
    const Id r = id();
    std::vector<uint32_t> words = {r};
    words.insert(words.end(), members.begin(), members.end());
    put(globals_, spv::Op::OpTypeStruct, words);
    return r;
}

Id Module::type_pointer(spv::StorageClass storage, Id pointee) {
    const uint32_t ops[] = {w(storage), pointee};
    return dedup(globals_, spv::Op::OpTypePointer, ops);
}

Id Module::type_forward_pointer(spv::StorageClass storage) {
    const Id r = id();
    const uint32_t words[] = {r, w(storage)};
    put(globals_, spv::Op::OpTypeForwardPointer, words);
    // Remember the storage class: the completing OpTypePointer must match.
    dedup_.emplace(std::vector<uint32_t>{0xffffffffu, r}, w(storage));
    return r;
}

void Module::complete_forward_pointer(Id pointer, Id pointee) {
    auto it = dedup_.find(std::vector<uint32_t>{0xffffffffu, pointer});
    if (it == dedup_.end()) throw std::logic_error("complete_forward_pointer: not a forward pointer");
    const uint32_t words[] = {pointer, it->second, pointee};
    put(globals_, spv::Op::OpTypePointer, words);
}

Id Module::type_function(Id return_type, std::span<const Id> params) {
    std::vector<uint32_t> ops = {return_type};
    ops.insert(ops.end(), params.begin(), params.end());
    return dedup(globals_, spv::Op::OpTypeFunction, ops);
}

// ---- Constants ---------------------------------------------------------------------

Id Module::constant_bool(bool value) {
    return dedup(globals_, value ? spv::Op::OpConstantTrue : spv::Op::OpConstantFalse,
                 std::span<const uint32_t>(std::initializer_list<uint32_t>{type_bool()}), true);
}

Id Module::constant(Id type, std::initializer_list<uint32_t> words) {
    std::vector<uint32_t> ops = {type};
    ops.insert(ops.end(), words.begin(), words.end());
    return dedup(globals_, spv::Op::OpConstant, ops, true);
}

Id Module::constant_u32(uint32_t value) { return constant(type_uint(32), {value}); }
Id Module::constant_i32(int32_t value) { return constant(type_sint(32), {std::bit_cast<uint32_t>(value)}); }
Id Module::constant_f32(float value) { return constant(type_float(32), {std::bit_cast<uint32_t>(value)}); }

Id Module::constant_composite(Id type, std::span<const Id> parts) {
    std::vector<uint32_t> ops = {type};
    ops.insert(ops.end(), parts.begin(), parts.end());
    return dedup(globals_, spv::Op::OpConstantComposite, ops, true);
}

Id Module::constant_null(Id type) {
    const uint32_t ops[] = {type};
    return dedup(globals_, spv::Op::OpConstantNull, ops, true);
}

Id Module::spec_constant_u32(uint32_t default_value) {
    const Id r = id();
    const uint32_t words[] = {type_uint(32), r, default_value};
    put(globals_, spv::Op::OpSpecConstant, words);
    return r;
}

// ---- Globals --------------------------------------------------------------------

Id Module::global_variable(Id pointer_type, spv::StorageClass storage, Id initializer) {
    const Id r = id();
    std::vector<uint32_t> words = {pointer_type, r, w(storage)};
    if (initializer) words.push_back(initializer);
    put(globals_, spv::Op::OpVariable, words);
    return r;
}

Id Module::type_image(Id sampled_type, spv::Dim dim, uint32_t depth, bool arrayed, bool multisampled, uint32_t sampled,
                      spv::ImageFormat format) {
    const uint32_t ops[] = {sampled_type, w(dim), depth, arrayed ? 1u : 0u, multisampled ? 1u : 0u, sampled, w(format)};
    return dedup(globals_, spv::Op::OpTypeImage, ops);
}

Id Module::type_untyped_pointer(spv::StorageClass storage) {
    const uint32_t ops[] = {w(storage)};
    return dedup(globals_, spv::Op::OpTypeUntypedPointerKHR, ops);
}

Id Module::type_buffer(spv::StorageClass storage) {
    const uint32_t ops[] = {w(storage)};
    return dedup(globals_, spv::Op::OpTypeBufferEXT, ops);
}

Id Module::untyped_variable(Id untyped_pointer_type, spv::StorageClass storage, Id data_type) {
    const Id r = id();
    std::vector<uint32_t> words = {untyped_pointer_type, r, w(storage)};
    if (data_type) words.push_back(data_type);
    put(globals_, spv::Op::OpUntypedVariableKHR, words);
    return r;
}

Id Module::heap_variable(spv::BuiltIn builtin) {
    const Id v = untyped_variable(type_untyped_pointer(spv::StorageClass::UniformConstant),
                                  spv::StorageClass::UniformConstant);
    decorate(v, spv::Decoration::BuiltIn, {w(builtin)});
    return v;
}

Id Module::constant_size_of(Id result_type, Id type) {
    const uint32_t ops[] = {result_type, type};
    return dedup(globals_, spv::Op::OpConstantSizeOfEXT, ops, true);
}

// ---- Functions ----------------------------------------------------------------

Id Module::begin_function(Id return_type, Id function_type, spv::FunctionControlMask control) {
    if (in_function_) throw std::logic_error("begin_function inside a function");
    in_function_ = true;
    entry_block_started_ = false;
    locals_.clear();
    body_.clear();
    const Id r = id();
    const uint32_t words[] = {return_type, r, w(control), function_type};
    put(functions_, spv::Op::OpFunction, words);
    return r;
}

Id Module::function_parameter(Id type) {
    if (!in_function_ || entry_block_started_) throw std::logic_error("function_parameter outside a function header");
    const Id r = id();
    const uint32_t words[] = {type, r};
    put(functions_, spv::Op::OpFunctionParameter, words);
    return r;
}

Id Module::local_variable(Id pointer_type, Id initializer) {
    if (!in_function_) throw std::logic_error("local_variable outside a function");
    const Id r = id();
    std::vector<uint32_t> words = {pointer_type, r, w(spv::StorageClass::Function)};
    if (initializer) words.push_back(initializer);
    put(locals_, spv::Op::OpVariable, words);
    return r;
}

Id Module::label(Id label) {
    if (!in_function_) throw std::logic_error("label outside a function");
    if (!label) label = id();
    const uint32_t words[] = {label};
    put(body_, spv::Op::OpLabel, words);
    if (!entry_block_started_) {
        entry_block_started_ = true;
        entry_label_end_ = body_.size();
    }
    return label;
}

void Module::end_function() {
    if (!in_function_) throw std::logic_error("end_function outside a function");
    if (entry_block_started_) {
        functions_.insert(functions_.end(), body_.begin(), body_.begin() + std::ptrdiff_t(entry_label_end_));
        functions_.insert(functions_.end(), locals_.begin(), locals_.end());
        functions_.insert(functions_.end(), body_.begin() + std::ptrdiff_t(entry_label_end_), body_.end());
    }
    put(functions_, spv::Op::OpFunctionEnd, {});
    in_function_ = false;
}

Id Module::op(spv::Op opcode, Id result_type, std::span<const uint32_t> operands) {
    if (!in_function_) throw std::logic_error("op outside a function");
    const Id r = id();
    std::vector<uint32_t> words;
    words.reserve(operands.size() + 2);
    words.push_back(result_type);
    words.push_back(r);
    words.insert(words.end(), operands.begin(), operands.end());
    put(body_, opcode, words);
    return r;
}

Id Module::op(spv::Op opcode, Id result_type, std::initializer_list<uint32_t> operands) {
    return op(opcode, result_type, std::span(operands.begin(), operands.size()));
}

void Module::op_void(spv::Op opcode, std::span<const uint32_t> operands) {
    if (!in_function_) throw std::logic_error("op_void outside a function");
    put(body_, opcode, operands);
}

void Module::op_void(spv::Op opcode, std::initializer_list<uint32_t> operands) {
    op_void(opcode, std::span(operands.begin(), operands.size()));
}

Id Module::load(Id type, Id pointer, spv::MemoryAccessMask access, uint32_t alignment) {
    if (access == spv::MemoryAccessMask::MaskNone) return op(spv::Op::OpLoad, type, {pointer});
    if ((access & spv::MemoryAccessMask::Aligned) != spv::MemoryAccessMask::MaskNone)
        return op(spv::Op::OpLoad, type, {pointer, w(access), alignment});
    return op(spv::Op::OpLoad, type, {pointer, w(access)});
}

void Module::store(Id pointer, Id value, spv::MemoryAccessMask access, uint32_t alignment) {
    if (access == spv::MemoryAccessMask::MaskNone) return op_void(spv::Op::OpStore, {pointer, value});
    if ((access & spv::MemoryAccessMask::Aligned) != spv::MemoryAccessMask::MaskNone)
        return op_void(spv::Op::OpStore, {pointer, value, w(access), alignment});
    op_void(spv::Op::OpStore, {pointer, value, w(access)});
}

Id Module::access_chain(Id pointer_type, Id base, std::initializer_list<Id> indices) {
    std::vector<uint32_t> ops = {base};
    ops.insert(ops.end(), indices.begin(), indices.end());
    return op(spv::Op::OpAccessChain, pointer_type, ops);
}

Id Module::ext_inst(Id result_type, Id set, uint32_t instruction, std::initializer_list<Id> operands) {
    std::vector<uint32_t> ops = {set, instruction};
    ops.insert(ops.end(), operands.begin(), operands.end());
    return op(spv::Op::OpExtInst, result_type, ops);
}

void Module::selection_merge(Id merge_block, spv::SelectionControlMask control) {
    op_void(spv::Op::OpSelectionMerge, {merge_block, w(control)});
}

void Module::loop_merge(Id merge_block, Id continue_block, spv::LoopControlMask control) {
    op_void(spv::Op::OpLoopMerge, {merge_block, continue_block, w(control)});
}

void Module::branch(Id target) { op_void(spv::Op::OpBranch, {target}); }

void Module::branch_conditional(Id condition, Id true_label, Id false_label) {
    op_void(spv::Op::OpBranchConditional, {condition, true_label, false_label});
}

void Module::return_void() { op_void(spv::Op::OpReturn, {}); }
void Module::return_value(Id value) { op_void(spv::Op::OpReturnValue, {value}); }

// ---- Output ---------------------------------------------------------------------

std::vector<uint32_t> Module::finish() const {
    if (in_function_) throw std::logic_error("finish() inside an unfinished function");
    std::vector<uint32_t> out = {spv::MagicNumber, version_, kGeneratorMagic, next_id_, 0};
    for (const Stream* s : {&capabilities_, &extensions_, &imports_, &memory_model_, &entry_points_,
                            &execution_modes_, &debug_names_, &annotations_, &globals_, &functions_})
        out.insert(out.end(), s->begin(), s->end());
    return out;
}

} // namespace larpvk::spirv
