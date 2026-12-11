// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/cfg/cfg.hpp"

#include <gtest/gtest.h>

using namespace larpvk::cfg;

namespace {

Term ret() { return {Term::Return, 0, 0, 0}; }
Term br(uint32_t t) { return {Term::Branch, 0, t, 0}; }
Term cond(uint32_t t, uint32_t f) { return {Term::CondBranch, 99, t, f}; }

Function graph(std::initializer_list<Term> terms) {
    Function fn;
    for (const Term& t : terms)
        fn.blocks.push_back({{}, t});
    return fn;
}

struct Ids {
    Value next = 1000;
    Value operator()() { return next++; }
};

} // namespace

// The fork's shape (bitcode.rs tests): entry -> outer; outer -> (inner |
// exit); inner -> latch; latch -> (inner | outer).
TEST(SingleLatches, SharedLatchIsSplit) {
    Function fn = graph({br(1), cond(2, 4), br(3), cond(2, 1), ret()});
    // A value carried around the outer loop: from the entry, and from the latch.
    fn.blocks[1].phis.push_back({7, 1, {{70, 0}, {73, 3}}});
    ASSERT_TRUE(latch_shapes(fn).shared_latch);
    Ids ids;
    EXPECT_TRUE(single_latches(fn, ids));
    EXPECT_FALSE(latch_shapes(fn).shared_latch);
    EXPECT_FALSE(latch_shapes(fn).multi_back_edge_header);
    ASSERT_EQ(fn.blocks.size(), 6u);
    // Block 3 now goes to the inner header or the new block 5, which goes on to the outer.
    EXPECT_EQ(fn.blocks[3].term.t, 2u);
    EXPECT_EQ(fn.blocks[3].term.f, 5u);
    EXPECT_EQ(fn.blocks[5].term.kind, Term::Branch);
    EXPECT_EQ(fn.blocks[5].term.t, 1u);
    // The outer header's phi now names the new block as the predecessor.
    EXPECT_EQ(fn.blocks[1].phis[0].incoming[1].block, 5u);
    EXPECT_EQ(fn.blocks[1].phis[0].incoming[1].value, 73u);
    EXPECT_EQ(ids.next, 1000u); // no new values
}

// 1 header -> 2; 2 -> (3 | 4); 3 -> (1 | 5); 4 -> (1 | 5); 5 returns.
TEST(SingleLatches, BackEdgesAreUnified) {
    Function fn = graph({br(1), br(2), cond(3, 4), cond(1, 5), cond(1, 5), ret()});
    fn.blocks[1].phis.push_back({7, 1, {{70, 0}, {73, 3}, {74, 4}}}); // differs per back edge
    fn.blocks[1].phis.push_back({8, 1, {{80, 0}, {88, 3}, {88, 4}}}); // the same on both
    ASSERT_TRUE(latch_shapes(fn).multi_back_edge_header);
    Ids ids;
    EXPECT_TRUE(single_latches(fn, ids));
    EXPECT_FALSE(latch_shapes(fn).multi_back_edge_header);
    ASSERT_EQ(fn.blocks.size(), 7u);
    const Block& latch = fn.blocks[6];
    EXPECT_EQ(latch.term.t, 1u);
    EXPECT_EQ(fn.blocks[3].term.t, 6u);
    EXPECT_EQ(fn.blocks[4].term.t, 6u);
    EXPECT_EQ(fn.blocks[3].term.f, 5u);
    // The differing value gets a phi in the latch; the shared one passes straight through.
    ASSERT_EQ(latch.phis.size(), 1u);
    EXPECT_EQ(latch.phis[0].id, 1000u);
    EXPECT_EQ(latch.phis[0].incoming.size(), 2u);
    const auto& p7 = fn.blocks[1].phis[0].incoming;
    ASSERT_EQ(p7.size(), 2u);
    EXPECT_EQ(p7[1].value, 1000u);
    EXPECT_EQ(p7[1].block, 6u);
    const auto& p8 = fn.blocks[1].phis[1].incoming;
    ASSERT_EQ(p8.size(), 2u);
    EXPECT_EQ(p8[1].value, 88u);
    EXPECT_EQ(p8[1].block, 6u);
}

TEST(SingleLatches, LeavesOrdinaryLoopsAlone) {
    Function fn = graph({br(1), cond(2, 3), br(1), ret()});
    Ids ids;
    EXPECT_FALSE(single_latches(fn, ids));
    EXPECT_EQ(fn.blocks.size(), 4u);
}

TEST(SingleLatches, IsIdempotent) {
    Function fn = graph({br(1), cond(2, 4), br(3), cond(2, 1), ret()});
    Ids ids;
    EXPECT_TRUE(single_latches(fn, ids));
    EXPECT_FALSE(single_latches(fn, ids));
}

// Both shapes at once: an inner block continues the outer loop, and the
// outer header has another back edge as well.
TEST(SingleLatches, BothShapes) {
    // 0 -> 1 outer; 1 -> 2 inner; 2 -> (3 | 5); 3 -> (2 | 1); 5 -> (1 | 6); 6 ret.
    Function fn = graph({br(1), br(2), cond(3, 5), cond(2, 1), ret(), cond(1, 6), ret()});
    const LatchShapes before = latch_shapes(fn);
    EXPECT_TRUE(before.shared_latch);
    EXPECT_TRUE(before.multi_back_edge_header);
    Ids ids;
    EXPECT_TRUE(single_latches(fn, ids));
    const LatchShapes after = latch_shapes(fn);
    EXPECT_FALSE(after.shared_latch);
    EXPECT_FALSE(after.multi_back_edge_header);
}
