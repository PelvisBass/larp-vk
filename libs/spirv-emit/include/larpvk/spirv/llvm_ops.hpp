// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// LLVM IR operations, as DXIL bitcode encodes them, in SPIR-V for Vulkan.
// The codes are LLVM's bitcode enumerations (llvm/Bitcode/LLVMBitCodes.h:
// BinaryOpcodes, CastOpcodes, RMWOperations) and compare predicates
// (llvm/IR/InstrTypes.h: CmpInst::Predicate). The fork's emitter
// (larp-shader bitcode.rs `Bin`, `Cast`, `Rmw`, `pred`) uses a subset.

#include <cstdint>
#include <initializer_list>
#include <optional>

// No SPIR-V header here: dxil-spirv includes the unscoped spirv.hpp and
// spirv-emit the scoped spirv.hpp11, both in namespace spv, so a header
// both sides include uses plain opcode numbers. llvm_ops_module.hpp adds
// the Module writer.
namespace larpvk::spirv {
using Id = uint32_t;
}

namespace larpvk::spirv::llvm {

/// A SPIR-V opcode number (spv::Op).
using Opcode = uint32_t;

// Integer types passed to these functions are unsigned (OpTypeInt with
// signedness 0), as LLVM's are signless; the functions add signed types
// where an operation needs one.

/// Where the emit_* functions write instructions. The emitter may target
/// our `Module` (ModuleWriter below) or dxil-spirv's SPIRVModule, whose
/// structurizer takes instructions per block (tools/cfg-eval DxilWriter):
/// the helpers do not depend on either.
class Writer {
public:
    virtual ~Writer() = default;
    /// One instruction with a result; returns its id.
    virtual Id op(Opcode opcode, Id result_type, std::initializer_list<Id> operands) = 0;
    virtual Id type_int(uint32_t width, bool is_signed) = 0;
    /// A scalar constant of `type` from its bit pattern (low word first).
    virtual Id constant(Id type, std::initializer_list<uint32_t> words) = 0;
    virtual Id constant_null(Id type) = 0;
    virtual Id constant_bool(bool value) = 0;
    /// Marks a float result as not to be contracted with others (fused
    /// into an FMA by the driver). Writers without decorations ignore it.
    virtual void no_contraction(Id) {}
};

/// What an operation's operands are. LLVM shares codes between integer
/// and float operations; SPIR-V does not. `Bool` is LLVM's i1.
enum class Kind : uint8_t { Bool, Int, Float };

/// A binary operator (BINOP_*). Float division and remainder use the
/// SDIV and SREM codes; UDIV and UREM have no float form. Bool takes only
/// AND, OR and XOR.
std::optional<Opcode> binary(uint32_t code, Kind kind) noexcept;

/// A cast (CAST_*) between non-bool types. Casts from or to i1 need more
/// than one instruction: use `emit_cast`.
std::optional<Opcode> cast(uint32_t code) noexcept;

/// A compare predicate. Most are one instruction. ORD and UNO are not:
/// SPIR-V's OpOrdered and OpUnordered need the Kernel capability, so they
/// are built from OpIsNan. FALSE and TRUE are constants.
struct Compare {
    enum class Form : uint8_t { Op, Ordered, Unordered, False, True } form;
    Opcode op; ///< for Form::Op
};
std::optional<Compare> compare(uint32_t predicate) noexcept;

/// An atomicrmw operation (RMW_*). NAND and FSUB have no SPIR-V atomic
/// (nullopt; the fork emits neither). FADD needs
/// SPV_EXT_shader_atomic_float_add, FMIN/FMAX SPV_EXT_shader_atomic_float_min_max.
std::optional<Opcode> atomic_rmw(uint32_t code) noexcept;

/// A value type as `emit_binary` and `emit_cast` need it: the SPIR-V type, the kind, and
/// the bit width (ignored for Bool).
struct Type {
    Id id;
    Kind kind;
    uint32_t width;
};

/// Emits a compare: `a` and `b` of the same type, of `kind`, and a
/// `bool_type` result. i1 compares (`Kind::Bool`) use OpLogicalEqual and
/// OpLogicalNotEqual, and the ordering predicates select through 32-bit
/// integers (i1 true is 1 unsigned, -1 signed). Returns 0 for an unknown
/// predicate.
Id emit_compare(Writer& w, Id bool_type, uint32_t predicate, Kind kind, Id a, Id b);

/// Emits a binary operator, bools included. Returns 0 if not defined.
/// Float FADD, FSUB, FMUL, FDIV and FREM are marked `no_contraction`: the
/// fork writes them without fast-math flags, and dxil-spirv (which runs
/// the fork's programs today) decorates such operations NoContraction, so
/// the driver may not fuse a multiply and an add. Without it, the NVIDIA
/// driver fuses some and results differ in the last bit (game case
/// 052a2316a03b9ba1).
/// SDIV on integers goes through a signed type of the same width, as DXC
/// emits it. SREM is emitted as `a - b * sdiv(a, b)`, not OpSRem: the
/// NVIDIA Linux driver 620.85.02 (RTX 5070) computes OpSRem as an unsigned
/// remainder (-7 % 3 gives 0), DXC's SPIR-V included, while OpSDiv is
/// right (`larpvk_rig llvmops`).
Id emit_binary(Writer& w, Type type, uint32_t code, Id a, Id b);

/// Emits a cast, including those from or to i1: trunc to i1 tests the low
/// bit; zext, sext, uitofp and sitofp of i1 select between constants.
/// Returns 0 if not defined.
Id emit_cast(Writer& w, uint32_t code, Type from, Type to, Id value);

/// LLVM `cmpxchg`, which returns `{old, success}`: OpAtomicCompareExchange
/// and OpIEqual of the old value with `expected`. `scope` and `semantics`
/// are constant ids; the unequal semantics drop release (SPIR-V's rule).
struct CmpXchg {
    Id old, success;
};
CmpXchg emit_cmpxchg(Writer& w, Id type, Id bool_type, Id pointer, Id scope, Id equal_semantics,
                     Id unequal_semantics, Id expected, Id desired);

} // namespace larpvk::spirv::llvm
