// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/spirv/module.hpp"

#include <gtest/gtest.h>

#if LARPVK_HAVE_SPIRV_TOOLS
#include <spirv-tools/libspirv.hpp>
#endif

#include <string>

using larpvk::spirv::Id;
using larpvk::spirv::Module;

namespace {

// Validate for the Vulkan 1.3 environment (SPIR-V 1.6). Returns "" when valid
// (or when SPIRV-Tools is not available), else the validator's messages.
std::string validate(const std::vector<uint32_t>& words) {
#if LARPVK_HAVE_SPIRV_TOOLS
    spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_3);
    std::string messages;
    tools.SetMessageConsumer([&](spv_message_level_t, const char*, const spv_position_t& pos, const char* msg) {
        messages += "word " + std::to_string(pos.index) + ": " + msg + "\n";
    });
    spvtools::ValidatorOptions options;
    options.SetScalarBlockLayout(true);
    if (!tools.Validate(words.data(), words.size(), options) && messages.empty()) messages = "invalid";
    return messages;
#else
    (void)words;
    return "";
#endif
}

std::string disassemble(const std::vector<uint32_t>& words) {
#if LARPVK_HAVE_SPIRV_TOOLS
    spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_3);
    std::string text;
    tools.Disassemble(words, &text, SPV_BINARY_TO_TEXT_OPTION_FRIENDLY_NAMES);
    return text;
#else
    (void)words;
    return "(SPIRV-Tools not available)";
#endif
}

} // namespace

TEST(Module, StringPacking) {
    std::vector<uint32_t> out;
    larpvk::spirv::append_string(out, "main");
    ASSERT_EQ(out.size(), 2u); // "main" + nul word
    EXPECT_EQ(out[0], 0x6e69616du);
    EXPECT_EQ(out[1], 0u);
    out.clear();
    larpvk::spirv::append_string(out, "GLSL.std.450");
    EXPECT_EQ(out.size(), 4u);
}

TEST(Module, TypesAndConstantsAreDeduplicated) {
    Module m;
    EXPECT_EQ(m.type_uint(32), m.type_uint(32));
    EXPECT_NE(m.type_uint(32), m.type_sint(32));
    EXPECT_EQ(m.constant_u32(7), m.constant_u32(7));
    EXPECT_NE(m.constant_u32(7), m.constant_u32(8));
    EXPECT_EQ(m.type_vector(m.type_float(), 4), m.type_vector(m.type_float(), 4));
}

TEST(Module, EmptyComputeShaderValidates) {
    Module m;
    m.capability(spv::Capability::Shader);
    m.memory_model(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
    const Id void_t = m.type_void();
    const Id fn = m.begin_function(void_t, m.type_function(void_t));
    m.label();
    m.return_void();
    m.end_function();
    m.entry_point(spv::ExecutionModel::GLCompute, fn, "main", {});
    m.execution_mode(fn, spv::ExecutionMode::LocalSize, {64, 1, 1});
    const auto words = m.finish();
    EXPECT_EQ(words[0], spv::MagicNumber);
    EXPECT_EQ(words[3], m.bound());
    EXPECT_EQ(validate(words), "") << disassemble(words);
}

// The shape every rig test shader has: buffer addresses arrive in push
// constants, memory is reached through PhysicalStorageBuffer pointers (the
// Vulkan form of console GPU virtual addresses), and each invocation writes
// one dword: out[gid] = in[gid] * 2 + 1. Locals are declared after body code
// to check that they are hoisted into the entry block.
TEST(Module, BufferDeviceAddressComputeShaderValidates) {
    Module m;
    m.capability(spv::Capability::Shader);
    m.capability(spv::Capability::PhysicalStorageBufferAddresses);
    m.capability(spv::Capability::Int64);
    m.memory_model(spv::AddressingModel::PhysicalStorageBuffer64, spv::MemoryModel::Vulkan);
    m.capability(spv::Capability::VulkanMemoryModel);

    const Id void_t = m.type_void();
    const Id u32 = m.type_uint(32);
    const Id u64 = m.type_uint(64);
    const Id uvec3 = m.type_vector(u32, 3);

    // struct Words { uint data[]; } in PhysicalStorageBuffer memory.
    const Id rt_array = m.type_runtime_array(u32);
    m.decorate(rt_array, spv::Decoration::ArrayStride, {4});
    const Id words_t = m.type_struct({rt_array});
    m.decorate(words_t, spv::Decoration::Block);
    m.member_decorate(words_t, 0, spv::Decoration::Offset, {0});
    const Id words_ptr = m.type_pointer(spv::StorageClass::PhysicalStorageBuffer, words_t);
    const Id u32_psb_ptr = m.type_pointer(spv::StorageClass::PhysicalStorageBuffer, u32);

    // Push constants: { uint64 in; uint64 out; }
    const Id push_t = m.type_struct({u64, u64});
    m.decorate(push_t, spv::Decoration::Block);
    m.member_decorate(push_t, 0, spv::Decoration::Offset, {0});
    m.member_decorate(push_t, 1, spv::Decoration::Offset, {8});
    const Id push_ptr = m.type_pointer(spv::StorageClass::PushConstant, push_t);
    const Id push = m.global_variable(push_ptr, spv::StorageClass::PushConstant);
    const Id u64_push_ptr = m.type_pointer(spv::StorageClass::PushConstant, u64);

    const Id gid_ptr_t = m.type_pointer(spv::StorageClass::Input, uvec3);
    const Id gid = m.global_variable(gid_ptr_t, spv::StorageClass::Input);
    m.decorate(gid, spv::Decoration::BuiltIn, {static_cast<uint32_t>(spv::BuiltIn::GlobalInvocationId)});

    const Id fn = m.begin_function(void_t, m.type_function(void_t));
    m.name(fn, "main");
    m.label();
    const Id gid_v = m.load(uvec3, gid);
    const Id x = m.op(spv::Op::OpCompositeExtract, u32, {gid_v, 0});
    const Id u32_fn_ptr = m.type_pointer(spv::StorageClass::Function, u32);
    const Id tmp = m.local_variable(u32_fn_ptr); // hoisted to the entry block

    const Id in_addr = m.load(u64, m.access_chain(u64_push_ptr, push, {m.constant_u32(0)}));
    const Id out_addr = m.load(u64, m.access_chain(u64_push_ptr, push, {m.constant_u32(1)}));
    const Id in_buf = m.op(spv::Op::OpConvertUToPtr, words_ptr, {in_addr});
    const Id out_buf = m.op(spv::Op::OpConvertUToPtr, words_ptr, {out_addr});

    const Id in_elem = m.access_chain(u32_psb_ptr, in_buf, {m.constant_u32(0), x});
    const Id v = m.load(u32, in_elem, spv::MemoryAccessMask::Aligned, 4);
    const Id doubled = m.op(spv::Op::OpIMul, u32, {v, m.constant_u32(2)});
    const Id result = m.op(spv::Op::OpIAdd, u32, {doubled, m.constant_u32(1)});
    m.store(tmp, result);
    const Id out_elem = m.access_chain(u32_psb_ptr, out_buf, {m.constant_u32(0), x});
    m.store(out_elem, m.load(u32, tmp), spv::MemoryAccessMask::Aligned, 4);
    m.return_void();
    m.end_function();

    const Id interface[] = {gid, push};
    m.entry_point(spv::ExecutionModel::GLCompute, fn, "main", interface);
    m.execution_mode(fn, spv::ExecutionMode::LocalSize, {64, 1, 1});

    const auto words = m.finish();
    EXPECT_EQ(validate(words), "") << disassemble(words);
}

TEST(Module, StructuredLoopValidates) {
    // for (i = 0; i < 4; ++i) {} with an explicit header / body / continue / merge.
    Module m;
    m.capability(spv::Capability::Shader);
    m.memory_model(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
    const Id void_t = m.type_void();
    const Id u32 = m.type_uint(32);
    const Id bool_t = m.type_bool();
    const Id fn = m.begin_function(void_t, m.type_function(void_t));
    const Id entry = m.label();
    const Id header = m.id(), body = m.id(), cont = m.id(), merge = m.id();
    m.branch(header);

    m.label(header);
    const Id i = m.id();
    const Id next = m.id();
    // OpPhi written through the generic op() with pre-allocated ids.
    m.op_void(spv::Op::OpPhi, {u32, i, m.constant_u32(0), entry, next, cont});
    m.loop_merge(merge, cont);
    m.branch(body);

    m.label(body);
    m.branch(cont);

    m.label(cont);
    // OpIAdd with a pre-allocated result id, again through op_void.
    m.op_void(spv::Op::OpIAdd, {u32, next, i, m.constant_u32(1)});
    const Id more = m.op(spv::Op::OpULessThan, bool_t, {next, m.constant_u32(4)});
    m.branch_conditional(more, header, merge);

    m.label(merge);
    m.return_void();
    m.end_function();
    m.entry_point(spv::ExecutionModel::GLCompute, fn, "main", {});
    m.execution_mode(fn, spv::ExecutionMode::LocalSize, {1, 1, 1});
    const auto words = m.finish();
    EXPECT_EQ(validate(words), "") << disassemble(words);
}
