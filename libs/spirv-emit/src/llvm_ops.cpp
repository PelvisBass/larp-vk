// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/spirv/llvm_ops.hpp"

#include <spirv/unified1/spirv.hpp11>

#include <bit>

namespace larpvk::spirv::llvm {
namespace {

using spv::Op;
constexpr Opcode O(Op o) { return Opcode(o); }

// The bits of 1 or -1 in a type of `t`'s kind and width.
Id constant_one(Writer& m, const Type& t, bool negative) {
    if (t.kind == Kind::Float) {
        switch (t.width) {
        case 16: return m.constant(t.id, {negative ? 0xbc00u : 0x3c00u});
        case 64: {
            const uint64_t bits = std::bit_cast<uint64_t>(negative ? -1.0 : 1.0);
            return m.constant(t.id, {uint32_t(bits), uint32_t(bits >> 32)});
        }
        default: return m.constant(t.id, {std::bit_cast<uint32_t>(negative ? -1.0f : 1.0f)});
        }
    }
    if (t.width == 64)
        return negative ? m.constant(t.id, {~0u, ~0u}) : m.constant(t.id, {1u, 0u});
    const uint32_t mask = t.width >= 32 ? ~0u : (1u << t.width) - 1u;
    return m.constant(t.id, {negative ? mask : 1u});
}

Id constant_zero(Writer& m, const Type& t) { return m.constant_null(t.id); }

} // namespace

std::optional<Opcode> binary(uint32_t code, Kind kind) noexcept {
    if (kind == Kind::Bool) {
        switch (code) {
        case 10: return O(Op::OpLogicalAnd);
        case 11: return O(Op::OpLogicalOr);
        case 12: return O(Op::OpLogicalNotEqual);
        default: return std::nullopt;
        }
    }
    if (kind == Kind::Float) {
        switch (code) {
        case 0: return O(Op::OpFAdd);
        case 1: return O(Op::OpFSub);
        case 2: return O(Op::OpFMul);
        case 4: return O(Op::OpFDiv);
        case 6: return O(Op::OpFRem); // LLVM frem: the sign of the dividend, as OpFRem (OpFMod takes the divisor's)
        default: return std::nullopt;
        }
    }
    switch (code) {
    case 0: return O(Op::OpIAdd);
    case 1: return O(Op::OpISub);
    case 2: return O(Op::OpIMul);
    case 3: return O(Op::OpUDiv);
    case 4: return O(Op::OpSDiv);
    case 5: return O(Op::OpUMod);
    case 6: return O(Op::OpSRem); // LLVM srem: the sign of the dividend (OpSMod takes the divisor's)
    case 7: return O(Op::OpShiftLeftLogical);
    case 8: return O(Op::OpShiftRightLogical);
    case 9: return O(Op::OpShiftRightArithmetic);
    case 10: return O(Op::OpBitwiseAnd);
    case 11: return O(Op::OpBitwiseOr);
    case 12: return O(Op::OpBitwiseXor);
    default: return std::nullopt;
    }
}

std::optional<Opcode> cast(uint32_t code) noexcept {
    switch (code) {
    case 0: return O(Op::OpUConvert); // trunc
    case 1: return O(Op::OpUConvert); // zext
    case 2: return O(Op::OpSConvert); // sext
    case 3: return O(Op::OpConvertFToU);
    case 4: return O(Op::OpConvertFToS);
    case 5: return O(Op::OpConvertUToF);
    case 6: return O(Op::OpConvertSToF);
    case 7: return O(Op::OpFConvert); // fptrunc
    case 8: return O(Op::OpFConvert); // fpext
    case 9: return O(Op::OpConvertPtrToU);
    case 10: return O(Op::OpConvertUToPtr);
    case 11: return O(Op::OpBitcast);
    default: return std::nullopt;
    }
}

std::optional<Compare> compare(uint32_t p) noexcept {
    using F = Compare::Form;
    switch (p) {
    case 0: return Compare{F::False, O(Op::OpNop)};
    case 1: return Compare{F::Op, O(Op::OpFOrdEqual)};
    case 2: return Compare{F::Op, O(Op::OpFOrdGreaterThan)};
    case 3: return Compare{F::Op, O(Op::OpFOrdGreaterThanEqual)};
    case 4: return Compare{F::Op, O(Op::OpFOrdLessThan)};
    case 5: return Compare{F::Op, O(Op::OpFOrdLessThanEqual)};
    case 6: return Compare{F::Op, O(Op::OpFOrdNotEqual)};
    case 7: return Compare{F::Ordered, O(Op::OpNop)};
    case 8: return Compare{F::Unordered, O(Op::OpNop)};
    case 9: return Compare{F::Op, O(Op::OpFUnordEqual)};
    case 10: return Compare{F::Op, O(Op::OpFUnordGreaterThan)};
    case 11: return Compare{F::Op, O(Op::OpFUnordGreaterThanEqual)};
    case 12: return Compare{F::Op, O(Op::OpFUnordLessThan)};
    case 13: return Compare{F::Op, O(Op::OpFUnordLessThanEqual)};
    case 14: return Compare{F::Op, O(Op::OpFUnordNotEqual)};
    case 15: return Compare{F::True, O(Op::OpNop)};
    case 32: return Compare{F::Op, O(Op::OpIEqual)};
    case 33: return Compare{F::Op, O(Op::OpINotEqual)};
    case 34: return Compare{F::Op, O(Op::OpUGreaterThan)};
    case 35: return Compare{F::Op, O(Op::OpUGreaterThanEqual)};
    case 36: return Compare{F::Op, O(Op::OpULessThan)};
    case 37: return Compare{F::Op, O(Op::OpULessThanEqual)};
    case 38: return Compare{F::Op, O(Op::OpSGreaterThan)};
    case 39: return Compare{F::Op, O(Op::OpSGreaterThanEqual)};
    case 40: return Compare{F::Op, O(Op::OpSLessThan)};
    case 41: return Compare{F::Op, O(Op::OpSLessThanEqual)};
    default: return std::nullopt;
    }
}

std::optional<Opcode> atomic_rmw(uint32_t code) noexcept {
    switch (code) {
    case 0: return O(Op::OpAtomicExchange);
    case 1: return O(Op::OpAtomicIAdd);
    case 2: return O(Op::OpAtomicISub);
    case 3: return O(Op::OpAtomicAnd);
    case 5: return O(Op::OpAtomicOr);
    case 6: return O(Op::OpAtomicXor);
    case 7: return O(Op::OpAtomicSMax);
    case 8: return O(Op::OpAtomicSMin);
    case 9: return O(Op::OpAtomicUMax);
    case 10: return O(Op::OpAtomicUMin);
    case 11: return O(Op::OpAtomicFAddEXT);
    case 13: return O(Op::OpAtomicFMaxEXT);
    case 14: return O(Op::OpAtomicFMinEXT);
    default: return std::nullopt; // NAND, FSUB and the newer ones
    }
}

Id emit_compare(Writer& m, Id bool_type, uint32_t predicate, Kind kind, Id a, Id b) {
    const auto c = compare(predicate);
    if (!c)
        return 0;
    if (kind == Kind::Bool && c->form == Compare::Form::Op) {
        if (predicate == 32)
            return m.op(O(Op::OpLogicalEqual), bool_type, {a, b});
        if (predicate == 33)
            return m.op(O(Op::OpLogicalNotEqual), bool_type, {a, b});
        if (predicate < 32)
            return 0; // a float predicate on i1
        const bool is_signed = predicate >= 38;
        const Id u32 = m.type_int(32, false);
        const Id one = m.constant(u32, {is_signed ? ~0u : 1u}), zero = m.constant(u32, {0u});
        const Id wa = m.op(O(Op::OpSelect), u32, {a, one, zero}), wb = m.op(O(Op::OpSelect), u32, {b, one, zero});
        return m.op(c->op, bool_type, {wa, wb});
    }
    switch (c->form) {
    case Compare::Form::Op:
        return m.op(c->op, bool_type, {a, b});
    case Compare::Form::False:
        return m.constant_bool(false);
    case Compare::Form::True:
        return m.constant_bool(true);
    default: {
        const Id either_nan = m.op(O(Op::OpLogicalOr), bool_type,
                                   {m.op(O(Op::OpIsNan), bool_type, {a}), m.op(O(Op::OpIsNan), bool_type, {b})});
        return c->form == Compare::Form::Unordered ? either_nan : m.op(O(Op::OpLogicalNot), bool_type, {either_nan});
    }
    }
}

Id emit_binary(Writer& m, Type type, uint32_t code, Id a, Id b) {
    const auto op = binary(code, type.kind);
    if (!op)
        return 0;
    if (type.kind == Kind::Int && (code == 4 || code == 6)) {
        const Id s = m.type_int(type.width, true);
        const Id sa = m.op(O(Op::OpBitcast), s, {a}), sb = m.op(O(Op::OpBitcast), s, {b});
        const Id q = m.op(O(Op::OpSDiv), s, {sa, sb});
        const Id r = code == 4 ? q : m.op(O(Op::OpISub), s, {sa, m.op(O(Op::OpIMul), s, {sb, q})});
        return m.op(O(Op::OpBitcast), type.id, {r});
    }
    const Id r = m.op(*op, type.id, {a, b});
    if (type.kind == Kind::Float) m.no_contraction(r);
    return r;
}

Id emit_cast(Writer& m, uint32_t code, Type from, Type to, Id value) {
    if (from.kind == Kind::Bool) {
        // zext, sext, uitofp, sitofp of i1: select between constants.
        const bool negative = code == 2 || code == 6;
        if (code != 1 && code != 2 && code != 5 && code != 6)
            return 0;
        return m.op(O(Op::OpSelect), to.id, {value, constant_one(m, to, negative), constant_zero(m, to)});
    }
    if (to.kind == Kind::Bool) {
        if (code != 0) // only trunc makes an i1
            return 0;
        const Id bit = m.op(O(Op::OpBitwiseAnd), from.id, {value, constant_one(m, from, false)});
        return m.op(O(Op::OpINotEqual), to.id, {bit, constant_zero(m, from)});
    }
    const auto op = cast(code);
    if (!op)
        return 0;
    // Same-width integer "conversions" are not valid SPIR-V; LLVM never
    // emits them either (trunc and ext change width).
    return m.op(*op, to.id, {value});
}

CmpXchg emit_cmpxchg(Writer& m, Id type, Id bool_type, Id pointer, Id scope, Id equal_semantics,
                     Id unequal_semantics, Id expected, Id desired) {
    const Id old = m.op(O(Op::OpAtomicCompareExchange), type,
                        {pointer, scope, equal_semantics, unequal_semantics, desired, expected});
    return {old, m.op(O(Op::OpIEqual), bool_type, {old, expected})};
}

} // namespace larpvk::spirv::llvm
