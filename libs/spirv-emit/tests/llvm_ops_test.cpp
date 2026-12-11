// SPDX-License-Identifier: GPL-3.0-or-later
// The table itself; the GPU check is `larpvk_rig llvmops` (ctest rig.llvmops).
#include "larpvk/spirv/llvm_ops.hpp"

#include <spirv/unified1/spirv.hpp11>

#include <gtest/gtest.h>

using namespace larpvk::spirv::llvm;
using spv::Op;

TEST(LlvmOps, BinarySharesCodesByKind) {
    EXPECT_EQ(binary(0, Kind::Int), Opcode(Op::OpIAdd));
    EXPECT_EQ(binary(0, Kind::Float), Opcode(Op::OpFAdd));
    EXPECT_EQ(binary(4, Kind::Float), Opcode(Op::OpFDiv));
    EXPECT_EQ(binary(6, Kind::Float), Opcode(Op::OpFRem));
    EXPECT_FALSE(binary(3, Kind::Float)); // no float udiv
    EXPECT_EQ(binary(12, Kind::Bool), Opcode(Op::OpLogicalNotEqual));
    EXPECT_FALSE(binary(0, Kind::Bool));
}

TEST(LlvmOps, ComparesAndCasts) {
    EXPECT_EQ(compare(7)->form, Compare::Form::Ordered);
    EXPECT_EQ(compare(8)->form, Compare::Form::Unordered);
    EXPECT_EQ(compare(14)->op, Opcode(Op::OpFUnordNotEqual));
    EXPECT_EQ(compare(41)->op, Opcode(Op::OpSLessThanEqual));
    EXPECT_FALSE(compare(16));
    EXPECT_EQ(cast(2), Opcode(Op::OpSConvert));
    EXPECT_EQ(cast(11), Opcode(Op::OpBitcast));
    EXPECT_FALSE(cast(12)); // addrspacecast
}

TEST(LlvmOps, Atomics) {
    EXPECT_EQ(atomic_rmw(7), Opcode(Op::OpAtomicSMax));
    EXPECT_EQ(atomic_rmw(10), Opcode(Op::OpAtomicUMin));
    EXPECT_FALSE(atomic_rmw(4)); // nand
}
