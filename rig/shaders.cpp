// SPDX-License-Identifier: GPL-3.0-or-later
#include "shaders.hpp"

#include "larpvk/spirv/llvm_ops_module.hpp"
#include "larpvk/spirv/module.hpp"

namespace rig::shaders {

using larpvk::spirv::Id;
using larpvk::spirv::Module;

namespace {

uint32_t u(spv::BuiltIn b) { return static_cast<uint32_t>(b); }

struct Common {
    Id void_t, u32, u64, uvec3, gid;
};

Common setup(Module& m) {
    m.capability(spv::Capability::Shader);
    m.capability(spv::Capability::PhysicalStorageBufferAddresses);
    m.capability(spv::Capability::Int64);
    m.capability(spv::Capability::VulkanMemoryModel);
    m.memory_model(spv::AddressingModel::PhysicalStorageBuffer64, spv::MemoryModel::Vulkan);
    Common c;
    c.void_t = m.type_void();
    c.u32 = m.type_uint(32);
    c.u64 = m.type_uint(64);
    c.uvec3 = m.type_vector(c.u32, 3);
    c.gid = m.global_variable(m.type_pointer(spv::StorageClass::Input, c.uvec3), spv::StorageClass::Input);
    m.decorate(c.gid, spv::Decoration::BuiltIn, {u(spv::BuiltIn::GlobalInvocationId)});
    return c;
}

// struct { T data[]; } in PhysicalStorageBuffer memory, stride `stride`.
Id psb_array(Module& m, Id element, uint32_t stride) {
    const Id arr = m.type_runtime_array(element);
    m.decorate(arr, spv::Decoration::ArrayStride, {stride});
    const Id s = m.type_struct({arr});
    m.decorate(s, spv::Decoration::Block);
    m.member_decorate(s, 0, spv::Decoration::Offset, {0});
    return m.type_pointer(spv::StorageClass::PhysicalStorageBuffer, s);
}

} // namespace

std::vector<uint32_t> transform() {
    Module m;
    const Common c = setup(m);
    const Id words_ptr = psb_array(m, c.u32, 4);
    const Id u32_psb = m.type_pointer(spv::StorageClass::PhysicalStorageBuffer, c.u32);

    const Id push_t = m.type_struct({c.u64, c.u64});
    m.decorate(push_t, spv::Decoration::Block);
    m.member_decorate(push_t, 0, spv::Decoration::Offset, {0});
    m.member_decorate(push_t, 1, spv::Decoration::Offset, {8});
    const Id push = m.global_variable(m.type_pointer(spv::StorageClass::PushConstant, push_t),
                                      spv::StorageClass::PushConstant);
    const Id u64_pc = m.type_pointer(spv::StorageClass::PushConstant, c.u64);

    const Id fn = m.begin_function(c.void_t, m.type_function(c.void_t));
    m.label();
    const Id x = m.op(spv::Op::OpCompositeExtract, c.u32, {m.load(c.uvec3, c.gid), 0});
    const Id in = m.op(spv::Op::OpConvertUToPtr, words_ptr,
                       {m.load(c.u64, m.access_chain(u64_pc, push, {m.constant_u32(0)}))});
    const Id out = m.op(spv::Op::OpConvertUToPtr, words_ptr,
                        {m.load(c.u64, m.access_chain(u64_pc, push, {m.constant_u32(1)}))});
    const Id v = m.load(c.u32, m.access_chain(u32_psb, in, {m.constant_u32(0), x}), spv::MemoryAccessMask::Aligned, 4);
    const Id r = m.op(spv::Op::OpIAdd, c.u32, {m.op(spv::Op::OpIMul, c.u32, {v, m.constant_u32(2)}), m.constant_u32(1)});
    m.store(m.access_chain(u32_psb, out, {m.constant_u32(0), x}), r, spv::MemoryAccessMask::Aligned, 4);
    m.return_void();
    m.end_function();

    const Id iface[] = {c.gid, push};
    m.entry_point(spv::ExecutionModel::GLCompute, fn, "main", iface);
    m.execution_mode(fn, spv::ExecutionMode::LocalSize, {64, 1, 1});
    return m.finish();
}

std::vector<uint32_t> heap_transform() {
    Module m;
    const Common c = setup(m);
    m.capability(spv::Capability::UntypedPointersKHR);
    m.capability(spv::Capability::DescriptorHeapEXT);
    m.extension("SPV_KHR_untyped_pointers");
    m.extension("SPV_EXT_descriptor_heap");

    // The resource heap as an array of slots whose stride is the device's
    // image descriptor size (S1: one stride for every slot, the largest
    // descriptor kind; buffer descriptors are never larger).
    const Id heap = m.heap_variable(spv::BuiltIn::ResourceHeapEXT);
    const Id image_t = m.type_image(m.type_float(32), spv::Dim::Dim2D, 0, false, false, 1, spv::ImageFormat::Unknown);
    const Id buffer_t = m.type_buffer(spv::StorageClass::StorageBuffer);
    // The stride constant must be defined before the array it decorates.
    const Id stride = m.constant_size_of(c.u32, image_t);
    const Id slots = m.type_runtime_array(buffer_t);
    m.decorate_id(slots, spv::Decoration::ArrayStrideIdEXT, {stride});
    const Id uc_ptr = m.type_untyped_pointer(spv::StorageClass::UniformConstant);
    const Id sb_ptr = m.type_untyped_pointer(spv::StorageClass::StorageBuffer);

    // Buffer data: struct { uint words[]; }.
    const Id words = m.type_runtime_array(c.u32);
    m.decorate(words, spv::Decoration::ArrayStride, {4});
    const Id data_t = m.type_struct({words});
    m.decorate(data_t, spv::Decoration::Block);
    m.member_decorate(data_t, 0, spv::Decoration::Offset, {0});

    // Push data: the two slot indices (the console's root constants).
    const Id push_t = m.type_struct({c.u32, c.u32});
    m.decorate(push_t, spv::Decoration::Block);
    m.member_decorate(push_t, 0, spv::Decoration::Offset, {0});
    m.member_decorate(push_t, 1, spv::Decoration::Offset, {4});
    const Id push = m.global_variable(m.type_pointer(spv::StorageClass::PushConstant, push_t),
                                      spv::StorageClass::PushConstant);
    const Id u32_pc = m.type_pointer(spv::StorageClass::PushConstant, c.u32);

    const Id fn = m.begin_function(c.void_t, m.type_function(c.void_t));
    m.label();
    const Id x = m.op(spv::Op::OpCompositeExtract, c.u32, {m.load(c.uvec3, c.gid), 0});
    auto data_of = [&](uint32_t member) {
        const Id slot = m.load(c.u32, m.access_chain(u32_pc, push, {m.constant_u32(member)}));
        const Id descriptor = m.op(spv::Op::OpUntypedAccessChainKHR, uc_ptr, {slots, heap, slot});
        return m.op(spv::Op::OpBufferPointerEXT, sb_ptr, {descriptor});
    };
    const Id in = data_of(0);
    const Id out = data_of(1);
    const Id zero = m.constant_u32(0);
    const Id v = m.load(c.u32, m.op(spv::Op::OpUntypedAccessChainKHR, sb_ptr, {data_t, in, zero, x}));
    const Id r = m.op(spv::Op::OpIAdd, c.u32, {m.op(spv::Op::OpIMul, c.u32, {v, m.constant_u32(2)}), m.constant_u32(1)});
    m.store(m.op(spv::Op::OpUntypedAccessChainKHR, sb_ptr, {data_t, out, zero, x}), r);
    m.return_void();
    m.end_function();

    const Id iface[] = {c.gid, push, heap};
    m.entry_point(spv::ExecutionModel::GLCompute, fn, "main", iface);
    m.execution_mode(fn, spv::ExecutionMode::LocalSize, {64, 1, 1});
    return m.finish();
}

std::vector<uint32_t> read_sum() {
    Module m;
    const Common c = setup(m);
    const Id uvec4 = m.type_vector(c.u32, 4);
    const Id bool_t = m.type_bool();
    const Id vec_ptr = psb_array(m, uvec4, 16);
    const Id words_ptr = psb_array(m, c.u32, 4);
    const Id uvec4_psb = m.type_pointer(spv::StorageClass::PhysicalStorageBuffer, uvec4);
    const Id u32_psb = m.type_pointer(spv::StorageClass::PhysicalStorageBuffer, c.u32);

    const Id push_t = m.type_struct({c.u64, c.u64, c.u32, c.u32});
    m.decorate(push_t, spv::Decoration::Block);
    m.member_decorate(push_t, 0, spv::Decoration::Offset, {0});
    m.member_decorate(push_t, 1, spv::Decoration::Offset, {8});
    m.member_decorate(push_t, 2, spv::Decoration::Offset, {16});
    m.member_decorate(push_t, 3, spv::Decoration::Offset, {20});
    const Id push = m.global_variable(m.type_pointer(spv::StorageClass::PushConstant, push_t),
                                      spv::StorageClass::PushConstant);
    const Id u64_pc = m.type_pointer(spv::StorageClass::PushConstant, c.u64);
    const Id u32_pc = m.type_pointer(spv::StorageClass::PushConstant, c.u32);

    const Id num_wg = m.global_variable(m.type_pointer(spv::StorageClass::Input, c.uvec3), spv::StorageClass::Input);
    m.decorate(num_wg, spv::Decoration::BuiltIn, {u(spv::BuiltIn::NumWorkgroups)});

    const Id fn = m.begin_function(c.void_t, m.type_function(c.void_t));
    const Id entry = m.label();
    const Id t = m.op(spv::Op::OpCompositeExtract, c.u32, {m.load(c.uvec3, c.gid), 0});
    const Id groups = m.op(spv::Op::OpCompositeExtract, c.u32, {m.load(c.uvec3, num_wg), 0});
    const Id total = m.op(spv::Op::OpIMul, c.u32, {groups, m.constant_u32(64)});
    const Id in = m.op(spv::Op::OpConvertUToPtr, vec_ptr,
                       {m.load(c.u64, m.access_chain(u64_pc, push, {m.constant_u32(0)}))});
    const Id out = m.op(spv::Op::OpConvertUToPtr, words_ptr,
                        {m.load(c.u64, m.access_chain(u64_pc, push, {m.constant_u32(1)}))});
    const Id count = m.load(c.u32, m.access_chain(u32_pc, push, {m.constant_u32(2)}));

    // while (i < count) { sum += in[i]; i += total; }
    const Id header = m.id(), body = m.id(), cont = m.id(), merge = m.id();
    const Id i = m.id(), sum = m.id(), i_next = m.id(), sum_next = m.id();
    m.branch(header);

    m.label(header);
    m.op_void(spv::Op::OpPhi, {c.u32, i, t, entry, i_next, cont});
    m.op_void(spv::Op::OpPhi, {uvec4, sum, m.constant_null(uvec4), entry, sum_next, cont});
    // OpLoopMerge must directly precede the header's branch, so the test
    // goes in a block of its own.
    const Id check = m.id();
    m.loop_merge(merge, cont);
    m.branch(check);

    m.label(check);
    const Id more = m.op(spv::Op::OpULessThan, bool_t, {i, count});
    m.branch_conditional(more, body, merge);

    m.label(body);
    const Id v = m.load(uvec4, m.access_chain(uvec4_psb, in, {m.constant_u32(0), i}),
                        spv::MemoryAccessMask::Aligned, 16);
    m.op_void(spv::Op::OpIAdd, {uvec4, sum_next, sum, v});
    m.branch(cont);

    m.label(cont);
    m.op_void(spv::Op::OpIAdd, {c.u32, i_next, i, total});
    m.branch(header);

    m.label(merge);
    const Id s0 = m.op(spv::Op::OpCompositeExtract, c.u32, {sum, 0});
    const Id s1 = m.op(spv::Op::OpCompositeExtract, c.u32, {sum, 1});
    const Id s2 = m.op(spv::Op::OpCompositeExtract, c.u32, {sum, 2});
    const Id s3 = m.op(spv::Op::OpCompositeExtract, c.u32, {sum, 3});
    const Id s = m.op(spv::Op::OpIAdd, c.u32,
                      {m.op(spv::Op::OpIAdd, c.u32, {s0, s1}), m.op(spv::Op::OpIAdd, c.u32, {s2, s3})});
    m.store(m.access_chain(u32_psb, out, {m.constant_u32(0), t}), s, spv::MemoryAccessMask::Aligned, 4);
    m.return_void();
    m.end_function();

    const Id iface[] = {c.gid, num_wg, push};
    m.entry_point(spv::ExecutionModel::GLCompute, fn, "main", iface);
    m.execution_mode(fn, spv::ExecutionMode::LocalSize, {64, 1, 1});
    return m.finish();
}

std::vector<uint32_t> passthrough_vs(std::span<const Varying> varyings) {
    Module m;
    m.capability(spv::Capability::Shader);
    m.memory_model(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
    const Id void_t = m.type_void(), f32 = m.type_float(32), u32 = m.type_uint(32);
    const Id vec4 = m.type_vector(f32, 4);
    const Id pos = m.global_variable(m.type_pointer(spv::StorageClass::Output, vec4), spv::StorageClass::Output);
    m.decorate(pos, spv::Decoration::BuiltIn, {u(spv::BuiltIn::Position)});
    std::vector<Id> iface{pos};
    std::vector<std::pair<Id, Id>> writes; // variable, value
    const Id zero_f = m.constant_f32(0.0f), one_f = m.constant_f32(1.0f);
    const Id pos_parts[] = {zero_f, zero_f, zero_f, one_f};
    writes.push_back({pos, m.constant_composite(vec4, pos_parts)});
    for (const auto& v : varyings) {
        const Id scalar = v.integer ? u32 : f32;
        const Id t = v.components == 1 ? scalar : m.type_vector(scalar, v.components);
        const Id var = m.global_variable(m.type_pointer(spv::StorageClass::Output, t), spv::StorageClass::Output);
        m.decorate(var, spv::Decoration::Location, {v.location});
        iface.push_back(var);
        const Id s0 = v.integer ? m.constant_u32(1) : m.constant_f32(0.5f);
        Id value = s0;
        if (v.components > 1) {
            std::vector<Id> parts(v.components, s0);
            value = m.constant_composite(t, parts);
        }
        writes.push_back({var, value});
    }
    const Id fn = m.begin_function(void_t, m.type_function(void_t));
    m.label();
    for (auto [var, value] : writes) m.store(var, value);
    m.return_void();
    m.end_function();
    m.entry_point(spv::ExecutionModel::Vertex, fn, "main", iface);
    return m.finish();
}

std::vector<uint32_t> llvm_ops() {
    namespace l = larpvk::spirv::llvm;
    using spv::Op;
    Module m;
    const Common c = setup(m);
    m.capability(spv::Capability::Float64);
    const Id f32 = m.type_float(32), f64 = m.type_float(64), b1 = m.type_bool(), uvec2 = m.type_vector(c.u32, 2);
    const Id words_ptr = psb_array(m, c.u32, 4);
    const Id u32_psb = m.type_pointer(spv::StorageClass::PhysicalStorageBuffer, c.u32);
    const Id push_t = m.type_struct({c.u64, c.u64, c.u64});
    m.decorate(push_t, spv::Decoration::Block);
    for (uint32_t k = 0; k < 3; ++k) m.member_decorate(push_t, k, spv::Decoration::Offset, {8 * k});
    const Id push = m.global_variable(m.type_pointer(spv::StorageClass::PushConstant, push_t),
                                      spv::StorageClass::PushConstant);
    const Id u64_pc = m.type_pointer(spv::StorageClass::PushConstant, c.u64);

    const Id fn = m.begin_function(c.void_t, m.type_function(c.void_t));
    m.label();
    const Id t = m.op(Op::OpCompositeExtract, c.u32, {m.load(c.uvec3, c.gid), 0});
    auto addr = [&](uint32_t k) {
        return m.op(Op::OpConvertUToPtr, words_ptr, {m.load(c.u64, m.access_chain(u64_pc, push, {m.constant_u32(k)}))});
    };
    const Id in = addr(0), out = addr(1), atom = addr(2);
    auto at = [&](Id base, uint32_t per, uint32_t k) {
        const Id i = m.op(Op::OpIAdd, c.u32, {m.op(Op::OpIMul, c.u32, {t, m.constant_u32(per)}), m.constant_u32(k)});
        return m.access_chain(u32_psb, base, {m.constant_u32(0), i});
    };
    auto input = [&](uint32_t k) { return m.load(c.u32, at(in, 6, k), spv::MemoryAccessMask::Aligned, 4); };
    uint32_t slot = 0;
    auto put = [&](Id v) { m.store(at(out, kLlvmOpsSlots, slot++), v, spv::MemoryAccessMask::Aligned, 4); };
    auto put_bool = [&](Id v) { put(m.op(Op::OpSelect, c.u32, {v, m.constant_u32(1), m.constant_u32(0)})); };
    auto put_wide = [&](Id v) { // a 64-bit value, low word first
        const Id w = m.op(Op::OpBitcast, uvec2, {v});
        put(m.op(Op::OpCompositeExtract, c.u32, {w, 0}));
        put(m.op(Op::OpCompositeExtract, c.u32, {w, 1}));
    };
    const Id a = input(0), b = input(1);
    const Id fc = m.op(Op::OpBitcast, f32, {input(2)}), fd = m.op(Op::OpBitcast, f32, {input(3)});
    const Id fe = m.op(Op::OpBitcast, f32, {input(4)}), ff = m.op(Op::OpBitcast, f32, {input(5)});
    const Id sh = m.op(Op::OpBitwiseAnd, c.u32, {b, m.constant_u32(31)});

    const l::Type tu32{c.u32, l::Kind::Int, 32}, tu64{c.u64, l::Kind::Int, 64}, tb{b1, l::Kind::Bool, 1};
    const l::Type tf32{f32, l::Kind::Float, 32}, tf64{f64, l::Kind::Float, 64};
    // 0-12: integer binary operators (shifts by b & 31).
    for (uint32_t code = 0; code <= 12; ++code) put(l::emit_binary(m, tu32, code, a, code >= 7 && code <= 9 ? sh : b));
    // 13-17: float add, sub, mul, div (SDIV code), rem (SREM code).
    for (uint32_t code : {0u, 1u, 2u, 4u, 6u}) put(m.op(Op::OpBitcast, c.u32, {l::emit_binary(m, tf32, code, fc, fd)}));
    // 18-27: integer compares; 28-43: float compares.
    for (uint32_t p = 32; p <= 41; ++p) put_bool(l::emit_compare(m, b1, p, l::Kind::Int, a, b));
    for (uint32_t p = 0; p <= 15; ++p) put_bool(l::emit_compare(m, b1, p, l::Kind::Float, fc, fd));
    // 44-46: i1 and, or, xor of the low bits.
    const Id la = l::emit_cast(m, 0, tu32, tb, a), lb = l::emit_cast(m, 0, tu32, tb, b);
    for (uint32_t code : {10u, 11u, 12u}) put_bool(l::emit_binary(m, tb, code, la, lb));
    // 47-48 zext a to i64; 49-50 sext; 51 trunc (b << 32 | a) to i32.
    put_wide(l::emit_cast(m, 1, tu32, tu64, a));
    put_wide(l::emit_cast(m, 2, tu32, tu64, a));
    const Id ba = m.op(Op::OpBitcast, c.u64, {m.op(Op::OpCompositeConstruct, uvec2, {a, b})});
    put(l::emit_cast(m, 0, tu64, tu32, ba));
    // 52 uitofp a, 53 sitofp a, 54 fptosi e, 55 fptoui f.
    put(m.op(Op::OpBitcast, c.u32, {l::emit_cast(m, 5, tu32, tf32, a)}));
    put(m.op(Op::OpBitcast, c.u32, {l::emit_cast(m, 6, tu32, tf32, a)}));
    put(l::emit_cast(m, 4, tf32, tu32, fe));
    put(l::emit_cast(m, 3, tf32, tu32, ff));
    // 56-57 fpext c; 58 fptrunc(fpext c); 59 bitcast c.
    const Id wide = l::emit_cast(m, 8, tf32, tf64, fc);
    put_wide(wide);
    put(m.op(Op::OpBitcast, c.u32, {l::emit_cast(m, 7, tf64, tf32, wide)}));
    put(l::emit_cast(m, 11, tf32, tu32, fc));
    // 60 zext, 61 sext, 62 uitofp, 63 sitofp of (trunc a to i1).
    put(l::emit_cast(m, 1, tb, tu32, la));
    put(l::emit_cast(m, 2, tb, tu32, la));
    put(m.op(Op::OpBitcast, c.u32, {l::emit_cast(m, 5, tb, tf32, la)}));
    put(m.op(Op::OpBitcast, c.u32, {l::emit_cast(m, 6, tb, tf32, la)}));
    // 64-73: atomicrmw xchg, add, sub, and, or, xor, max, min, umax, umin
    // on atomics[10t + j] with b; the old value.
    const Id scope = m.constant_u32(uint32_t(spv::Scope::QueueFamily)), sem = m.constant_u32(0);
    uint32_t j = 0;
    for (uint32_t code : {0u, 1u, 2u, 3u, 5u, 6u, 7u, 8u, 9u, 10u})
        put(m.op(spv::Op(*l::atomic_rmw(code)), c.u32, {at(atom, 12, j++), scope, sem, b}));
    // 74-77: i1 compares eq, ne, ult, slt of the low bits of a and b.
    for (uint32_t p : {32u, 33u, 36u, 40u}) put_bool(l::emit_compare(m, b1, p, l::Kind::Bool, la, lb));
    // 78-81: cmpxchg of atomics[12t + 10] expecting a (succeeds) and of
    // atomics[12t + 11] expecting a ^ 1 (fails), both to b: old, success.
    for (uint32_t k = 0; k < 2; ++k) {
        const Id expected = k ? m.op(Op::OpBitwiseXor, c.u32, {a, m.constant_u32(1)}) : a;
        const auto x = l::emit_cmpxchg(m, c.u32, b1, at(atom, 12, 10 + k), scope, sem, sem, expected, b);
        put(x.old);
        put_bool(x.success);
    }
    m.return_void();
    m.end_function();

    const Id iface[] = {c.gid, push};
    m.entry_point(spv::ExecutionModel::GLCompute, fn, "main", iface);
    m.execution_mode(fn, spv::ExecutionMode::LocalSize, {64, 1, 1});
    return m.finish();
}

} // namespace rig::shaders
