// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/emit/builder.hpp"
#include "larpvk/emit/emit.h"
#include "larpvk/emit/emit.h"

#include <gtest/gtest.h>

#if LARPVK_HAVE_SPIRV_TOOLS
#include <spirv-tools/libspirv.hpp>
#endif

#include <cstring>
#include <string>

using larpvk::emit::Builder;
using larpvk::emit::Value;

namespace {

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

// LLVM codes, as bitcode.rs has them.
constexpr uint32_t kAdd = 0, kMul = 2, kAnd = 10, kZExt = 1, kUiToFp = 5, kSlt = 40, kUlt = 36, kRmwAdd = 1;

} // namespace

// A loop with phis (the fork's shape), a value from a shader-model
// operation, a struct result read with extract, and a select.
TEST(Builder, LoopWithPhis) {
    Builder b;
    const auto i32 = b.int_type(32), f32 = b.float_type(), i1 = b.int_type(1);
    const auto resret = b.struct_type({f32, f32, f32, f32, i32});
    const uint32_t entry = b.block(), head = b.block(), body = b.block(), exit = b.block();
    const Value n = b.opaque(entry, i32);
    const Value s = b.opaque(entry, resret);
    const Value x = b.extract(entry, s, 4);
    b.br(entry, head);
    const Value i = b.phi(head, i32), acc = b.phi(head, i32);
    const Value more = b.cmp(head, kSlt, i, n);
    b.cond_br(head, more, body, exit);
    const Value i2 = b.bin(body, kAdd, i, b.const_int(i32, 1));
    const Value acc2 = b.bin(body, kMul, b.bin(body, kAdd, acc, i), x);
    b.br(body, head);
    b.add_incoming(i, b.const_int(i32, 0), entry);
    b.add_incoming(i, i2, body);
    b.add_incoming(acc, b.const_int(i32, 1), entry);
    b.add_incoming(acc, acc2, body);
    const Value small = b.cmp(exit, kUlt, acc, b.const_int(i32, 100));
    const Value pick = b.select(exit, small, acc, b.const_int(i32, 7));
    const Value as_float = b.cast(exit, kUiToFp, f32, pick);
    const Value flag = b.cast(exit, kZExt, i32, b.cmp(exit, kUlt, pick, x));
    b.opaque(exit, b.void_type(), {as_float, flag});
    b.ret(exit);
    (void)i1;
    const auto r = b.finish();
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(validate(r.spirv), "");
}

// Workgroup memory: an array global, getelementptr, load, store,
// atomicrmw and cmpxchg; and an unreachable block, which must be dropped.
TEST(Builder, WorkgroupMemoryAndUnreachableBlock) {
    Builder b;
    const auto i32 = b.int_type(32), i1 = b.int_type(1);
    const auto arr = b.array_type(64, i32);
    const auto parr = b.pointer_type(arr, 3), pi32 = b.pointer_type(i32, 3);
    (void)parr;
    const Value lds = b.global(arr, 3);
    const uint32_t entry = b.block(), dead = b.block(), done = b.block();
    const Value tid = b.opaque(entry, i32);
    const Value slot = b.bin(entry, kAnd, tid, b.const_int(i32, 63));
    const Value p = b.gep(entry, pi32, lds, {b.const_int(i32, 0), slot});
    b.store(entry, p, tid);
    const Value old = b.atomic_rmw(entry, kRmwAdd, p, b.const_int(i32, 1));
    const Value pair = b.cmpxchg(entry, b.struct_type({i32, i1}), p, old, b.const_int(i32, 5));
    const Value won = b.extract(entry, pair, 1);
    b.cond_br(entry, won, done, done);
    // Unreachable, and it branches into a live block.
    b.store(dead, p, b.const_int(i32, 9));
    b.br(dead, done);
    const Value v = b.load(done, i32, p);
    b.opaque(done, b.void_type(), {v});
    b.ret(done);
    const auto r = b.finish();
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(r.blocks_dropped, 1u);
    EXPECT_EQ(validate(r.spirv), "");
}

// Two "continue"s into one loop header: single_latches adds a latch.
TEST(Builder, TwoBackEdgesGetOneLatch) {
    Builder b;
    const auto i32 = b.int_type(32);
    const uint32_t entry = b.block(), head = b.block(), a = b.block(), c = b.block(), exit = b.block();
    const Value n = b.opaque(entry, i32);
    b.br(entry, head);
    const Value i = b.phi(head, i32);
    const Value i2 = b.bin(head, kAdd, i, b.const_int(i32, 1));
    b.cond_br(head, b.cmp(head, kSlt, i2, n), a, exit);
    b.cond_br(a, b.cmp(a, kUlt, i2, b.const_int(i32, 5)), head, c); // continue 1
    b.br(c, head);                                                   // continue 2
    b.add_incoming(i, b.const_int(i32, 0), entry);
    b.add_incoming(i, i2, a);
    b.add_incoming(i, b.bin(c, kMul, i2, b.const_int(i32, 2)), c);
    b.opaque(exit, b.void_type(), {i2});
    b.ret(exit);
    const auto r = b.finish();
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_GE(r.latch_blocks_added, 1u);
    EXPECT_EQ(validate(r.spirv), "");
}

// dx_op refuses types it has no exact form for, instead of lowering them
// wrong; the scalar 32-bit forms validate.
TEST(Builder, DxOpTypes) {
    {
        Builder b;
        const auto i32 = b.int_type(32), f32 = b.float_type();
        const uint32_t e = b.block();
        const Value x = b.opaque(e, i32), y = b.opaque(e, f32);
        b.opaque(e, b.void_type(), {b.dx_op(e, 33, i32, {x}), b.dx_op(e, 7, f32, {y}), b.dx_op(e, 46, f32, {y, y, y})});
        b.ret(e);
        const auto r = b.finish();
        ASSERT_TRUE(r.ok) << r.error;
        EXPECT_EQ(validate(r.spirv), "");
    }
    {
        Builder b; // FirstbitHi on i64
        const auto i64 = b.int_type(64), i32 = b.int_type(32);
        const uint32_t e = b.block();
        b.opaque(e, b.void_type(), {b.dx_op(e, 33, i32, {b.opaque(e, i64)})});
        b.ret(e);
        const auto r = b.finish();
        EXPECT_FALSE(r.ok);
        EXPECT_NE(r.error.find("scalar 32-bit"), std::string::npos) << r.error;
    }
    {
        Builder b; // Saturate on a double
        const auto f64 = b.double_type();
        const uint32_t e = b.block();
        b.opaque(e, b.void_type(), {b.dx_op(e, 7, f64, {b.opaque(e, f64)})});
        b.ret(e);
        EXPECT_FALSE(b.finish().ok);
    }
}

// The validator really runs: a corrupted module must be refused.
TEST(Builder, ValidatorRejectsBadModules) {
#if LARPVK_HAVE_SPIRV_TOOLS
    Builder b;
    const auto i32 = b.int_type(32);
    const uint32_t entry = b.block(), a = b.block();
    // Both targets the same: lowered as a plain branch, the condition unused.
    const Value n = b.opaque(entry, i32);
    b.cond_br(entry, n, a, a);
    b.ret(a);
    const auto r = b.finish();
    ASSERT_TRUE(r.ok) << r.error;
    std::vector<uint32_t> words = r.spirv;
    EXPECT_EQ(validate(words), ""); // same targets: lowered as a plain branch
    // Corrupt the module: the bound becomes 0.
    words[3] = 0;
    EXPECT_NE(validate(words), "");
#else
    GTEST_SKIP() << "SPIRV-Tools not available";
#endif
}

// The C interface (emit.h, plan W5) on hand-written skeleton lines.
namespace {

std::vector<uint32_t> words_of(const larpvk_spirv& s) { return {s.words, s.words + s.word_count}; }

int emit(const std::string& skel, const char* sig, larpvk_spirv& out) {
    return larpvk_emit_skeleton(skel.data(), skel.size(), sig, sig ? std::strlen(sig) : 0, &out);
}

} // namespace

TEST(EmitC, ComputeWithoutSignature) {
    larpvk_spirv out{};
    ASSERT_EQ(emit("5 T1 v G0 C0 N1 main B1 { r }", nullptr, out), 0) << (out.error ? out.error : "");
    ASSERT_GT(out.word_count, 5u);
    EXPECT_EQ(out.words[0], 0x07230203u);
    EXPECT_EQ(validate(words_of(out)), "");
    EXPECT_EQ(out.opaque_calls, 0u);
    larpvk_spirv_free(&out);
    EXPECT_EQ(out.words, nullptr);
}

TEST(EmitC, PixelInputRelocated) {
    // Types v i32 i8 f; constants i32 0, i8 0, i8 1, f32 1.0; reads
    // TEXCOORD0 (row 1) and writes (it, 1.0) to SV_Target0.
    const std::string skel = "0 T4 v i32 i8 f G0 C4 1:I0 2:I0 2:I1 3:F3f800000 N1 main B1 { "
                             "0=3:D4.0:c0,c0,c1,c0 1=0:D5.0:c0,c0,c1,i0 2=0:D5.0:c0,c0,c2,c3 r }";
    const char* sig = "0 | TEXCOORD:0:0:9:2:1:0:1 | SV_Target:0:16:9:0:0:0:2 | | t- m-";
    larpvk_spirv out{};
    ASSERT_EQ(emit(skel, sig, out), 0) << (out.error ? out.error : "");
    EXPECT_EQ(validate(words_of(out)), "");
    ASSERT_EQ(out.varying_count, 1u);
    EXPECT_STREQ(out.varyings[0].name, "TEXCOORD");
    EXPECT_EQ(out.varyings[0].input, 1u);
    EXPECT_EQ(out.varyings[0].location, 1u);
    EXPECT_EQ(larpvk_relocate(out.words, out.word_count, out.varyings[0].var, 5, 2), 1);
    EXPECT_EQ(validate(words_of(out)), "");
    EXPECT_EQ(larpvk_relocate(out.words, out.word_count, 0xffffff, 5, 2), 0);
    larpvk_spirv_free(&out);
}

TEST(EmitC, MalformedIsAnError) {
    larpvk_spirv out{};
    EXPECT_NE(emit("5 T1 v G0 C0 N1 main B1 { 0=0:D5.0:c9 r }", nullptr, out), 0);
    ASSERT_NE(out.error, nullptr);
    EXPECT_EQ(out.words, nullptr);
    larpvk_spirv_free(&out);
    EXPECT_NE(emit("garbage", nullptr, out), 0);
    larpvk_spirv_free(&out);
    EXPECT_NE(emit("0 T1 v G0 C0 N1 main B1 { r }", "13 | | | | t128,1,1 m-", out), 0); // a mesh program without limits
    larpvk_spirv_free(&out);
}

TEST(EmitC, ThreadsFromSignature) {
    larpvk_spirv out{};
    ASSERT_EQ(emit("5 T1 v G0 C0 N1 main B1 { r }", "5 | | | | t8,8,1 m-", out), 0) << (out.error ? out.error : "");
    // OpExecutionMode %main LocalSize 8 8 1
    bool found = false;
    for (size_t i = 5; i + 5 < out.word_count;) {
        const uint32_t n = out.words[i] >> 16;
        if ((out.words[i] & 0xffff) == 16 && out.words[i + 2] == 17)
            found = out.words[i + 3] == 8 && out.words[i + 4] == 8 && out.words[i + 5] == 1;
        if (!n) break;
        i += n;
    }
    EXPECT_TRUE(found);
    larpvk_spirv_free(&out);
}

namespace {

// Whether `words` has OpExecutionMode <mode>.
bool has_mode(const std::vector<uint32_t>& words, uint32_t mode) {
    for (size_t i = 5; i < words.size();) {
        const uint32_t n = words[i] >> 16;
        if (!n) break;
        if ((words[i] & 0xffff) == 16 && words[i + 2] == mode) return true;
        i += n;
    }
    return false;
}

// A pixel program writing 1.0 to SV_Target0.x; with `ordered`, after a raw
// store through a rasterizer-ordered heap view (props0 bit 13), in a branch
// with an early return, so the interlock's single exit is needed.
larpvk::emit::Builder::Result pixel_program(uint64_t flags, bool ordered) {
    namespace e = larpvk::emit;
    using S = e::Builder::SigElement;
    e::Builder b;
    b.set_shader_flags(flags);
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), f32 = b.float_type();
    b.set_signature(e::Stage::Pixel, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}}, {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
    const uint32_t entry = b.block(), store = b.block(), done = b.block();
    auto k = [&](int64_t v) { return b.const_int(i32, v); };
    const e::Value one = b.const_float_bits(f32, 0x3f800000);
    const e::Value fx = b.dx_op(entry, 4, f32, {k(0), k(0), b.const_int(i8, 0), k(0)});
    b.dx_op(entry, 5, b.void_type(), {k(0), k(0), b.const_int(i8, 0), one});
    if (!ordered) {
        b.ret(entry);
        return b.finish(e::Stage::Pixel);
    }
    b.cond_br(entry, b.cmp(entry, 4, fx, one), store, done);
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto props_t = b.struct_type({i32, i32});
    const e::Value h = b.dx_op(store, 218, handle_t, {k(0), b.const_int(i1, 0), b.const_int(i1, 0)});
    const e::Value v = b.dx_op(store, 216, handle_t, {h, b.const_aggregate(props_t, {k(11 | 0x1000 | 0x2000), k(0)})});
    const e::Value iu = b.undef(i32);
    b.dx_op(store, 140, b.void_type(), {v, k(0), iu, k(7), iu, iu, iu, b.const_int(i8, 1), k(4)});
    b.ret(store);
    b.ret(done);
    return b.finish(e::Stage::Pixel);
}

} // namespace

TEST(Builder, EarlyDepthFlag) {
    const auto plain = pixel_program(0, false), early = pixel_program(1u << 3, false);
    ASSERT_TRUE(plain.ok && early.ok) << plain.error << early.error;
    EXPECT_FALSE(has_mode(plain.spirv, 9)); // EarlyFragmentTests
    EXPECT_TRUE(has_mode(early.spirv, 9));
    EXPECT_EQ(validate(early.spirv), "");
}

TEST(Builder, OrderedViewsInterlock) {
    const auto r = pixel_program(0, true);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(has_mode(r.spirv, 5366)); // PixelInterlockOrderedEXT
    size_t begins = 0, ends = 0;
    for (size_t i = 5; i < r.spirv.size();) {
        const uint32_t n = r.spirv[i] >> 16;
        if (!n) break;
        begins += (r.spirv[i] & 0xffff) == 5364;
        ends += (r.spirv[i] & 0xffff) == 5365;
        i += n;
    }
    EXPECT_EQ(begins, 1u);
    EXPECT_EQ(ends, 1u);
    EXPECT_EQ(validate(r.spirv), "");
}

// Every module keeps 32-bit NaN, infinity and signed zero (S6 §6.2):
// SignedZeroInfNanPreserve (4461) with width 32.
TEST(Builder, KeepsNaNInfinityAndSignedZero) {
    const auto r = pixel_program(0, false);
    ASSERT_TRUE(r.ok) << r.error;
    bool found = false;
    for (size_t i = 5; i < r.spirv.size();) {
        const uint32_t n = r.spirv[i] >> 16;
        if (!n) break;
        if ((r.spirv[i] & 0xffff) == 16 && r.spirv[i + 2] == 4461) found = n == 4 && r.spirv[i + 3] == 32;
        i += n;
    }
    EXPECT_TRUE(found);
    EXPECT_EQ(validate(r.spirv), "");
}

// Modules with wave/quad operations declare MaximallyReconvergesKHR (6023, S6 §2).
TEST(Builder, WaveOpsDeclareMaximalReconvergence) {
    const auto no_wave = pixel_program(0, false);
    ASSERT_TRUE(no_wave.ok) << no_wave.error;
    EXPECT_FALSE(has_mode(no_wave.spirv, 6023));

    namespace e = larpvk::emit;
    e::Builder b;
    const auto i8 = b.int_type(8), i32 = b.int_type(32);
    const uint32_t blk = b.block();
    const e::Value lane = b.dx_op(blk, 111, i32, {});
    const e::Value sum = b.dx_op(blk, 119, i32, {lane, b.const_int(i8, 0), b.const_int(i8, 0)});
    b.store_address(blk, b.push_u64(blk, 0), sum, 4);
    b.ret(blk);
    const auto with_wave = b.finish();
    ASSERT_TRUE(with_wave.ok) << with_wave.error;
    EXPECT_TRUE(has_mode(with_wave.spirv, 6023));
    EXPECT_EQ(validate(with_wave.spirv), "");
}

TEST(Builder, DualSourceBlendPatch) {
    Builder pb;
    const auto i32 = pb.int_type(32), i8 = pb.int_type(8), f32 = pb.float_type();
    pb.set_signature(larpvk::emit::Stage::Pixel, {}, {
        Builder::SigElement{"SV_Target", 0, 16, 9, 0, 0, 0, 4},
        Builder::SigElement{"SV_Target", 1, 16, 9, 0, 1, 0, 4},
    });
    const uint32_t blk = pb.block();
    const Value zero = pb.const_float_bits(f32, 0), one = pb.const_float_bits(f32, 0x3f800000u);
    for (uint32_t c = 0; c < 4; ++c) {
        pb.dx_op(blk, 5, pb.void_type(), {pb.const_int(i32, 0), pb.const_int(i32, 0), pb.const_int(i8, c), one});
        pb.dx_op(blk, 5, pb.void_type(), {pb.const_int(i32, 1), pb.const_int(i32, 0), pb.const_int(i8, c), zero});
    }
    pb.ret(blk);
    auto r = pb.finish(larpvk::emit::Stage::Pixel);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(validate(r.spirv), "");
    ASSERT_TRUE(Builder::patch_dual_source_blend(r.spirv));
    EXPECT_EQ(validate(r.spirv), "");
    // Idempotent when applied a second time.
    const auto patched = r.spirv;
    EXPECT_TRUE(Builder::patch_dual_source_blend(r.spirv));
    EXPECT_EQ(r.spirv, patched);
}

TEST(EmitC, DualSourceBlendPatch) {
    // Types v i32 i8 f; constants i32 0, i32 1, i8 0, f32 1.0, f32 0.5;
    // writes SV_Target0 (id 0) and SV_Target1 (id 1).
    const std::string skel = "0 T4 v i32 i8 f G0 C5 1:I0 1:I1 2:I0 3:F3f800000 3:F3f000000 N1 main B1 { "
                             "0=0:D5.0:c0,c0,c2,c3 1=0:D5.0:c1,c0,c2,c4 r }";
    const char* sig = "0 | | SV_Target:0:16:9:0:0:0:1 SV_Target:1:16:9:0:1:0:1 | | t- m-";
    larpvk_spirv out{};
    ASSERT_EQ(emit(skel, sig, out), 0) << (out.error ? out.error : "");
    EXPECT_EQ(validate(words_of(out)), "");
    const size_t before_words = out.word_count;
    ASSERT_EQ(larpvk_patch_dual_source_blend(&out), 1);
    EXPECT_EQ(out.word_count, before_words + 8u);
    EXPECT_EQ(validate(words_of(out)), "");
    // Idempotent via C API too.
    ASSERT_EQ(larpvk_patch_dual_source_blend(&out), 1);
    EXPECT_EQ(out.word_count, before_words + 8u);
    larpvk_spirv_free(&out);
}

// Root views are raw addresses: a load, a store and an atomic through one are
// bounded (offsets at or past 0x7fff0000 read 0 and are dropped), so a wrapped
// offset the translator clamped to ~2 GiB does not reach memory 2 GiB away.
TEST(Builder, RootViewAccessesAreBounded) {
    namespace e = larpvk::emit;
    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32);
    const uint32_t entry = b.block();
    auto k = [&](int64_t v) { return b.const_int(i32, v); };
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto bind_t = b.struct_type({i32, i32, i32, i8});
    // createHandleFromBinding {u0, space 1, UAV}
    const e::Value bind = b.const_aggregate(bind_t, {k(0), k(0), k(1), b.const_int(i8, 1)});
    const e::Value h = b.dx_op(entry, 217, handle_t, {bind, k(0), b.const_int(i1, 0)});
    const e::Value off = b.opaque(entry, i32);
    const e::Value iu = b.undef(i32);
    const auto resret = b.struct_type({i32, i32, i32, i32, i32});
    const e::Value ld = b.dx_op(entry, 139, resret, {h, off, iu, b.const_int(i8, 3), k(4)});
    const e::Value x = b.extract(entry, ld, 1);
    b.dx_op(entry, 140, b.void_type(), {h, off, iu, x, x, iu, iu, b.const_int(i8, 3), k(4)});
    const e::Value old = b.dx_op(entry, 78, i32, {h, k(0), off, iu, iu, k(1)});
    b.opaque(entry, b.void_type(), {old});
    b.ret(entry);
    const auto r = b.finish();
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(validate(r.spirv), "");
    size_t limits = 0, ult = 0;
    for (size_t i = 5; i < r.spirv.size();) {
        const uint32_t n = r.spirv[i] >> 16;
        if (!n) break;
        if ((r.spirv[i] & 0xffff) == 43 && n == 4 && r.spirv[i + 3] == 0x7fff0000u) ++limits; // OpConstant
        if ((r.spirv[i] & 0xffff) == 176) ++ult;                                                // OpULessThan
        i += n;
    }
    EXPECT_EQ(limits, 1u);
    EXPECT_GE(ult, 5u); // 2 load words, 2 store words, 1 atomic
}

// Every block is guarded, not only the first one with a guarded access: the
// guard pass appends blocks, and once walked past the original blocks after
// the first split (all later root-view stores went unbounded in the game).
TEST(Builder, RootViewStoresInLaterBlocksAreBounded) {
    namespace e = larpvk::emit;
    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32);
    const uint32_t entry = b.block(), second = b.block(), third = b.block();
    auto k = [&](int64_t v) { return b.const_int(i32, v); };
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto bind_t = b.struct_type({i32, i32, i32, i8});
    const e::Value bind = b.const_aggregate(bind_t, {k(0), k(0), k(1), b.const_int(i8, 1)});
    const e::Value h = b.dx_op(entry, 217, handle_t, {bind, k(0), b.const_int(i1, 0)});
    const e::Value off = b.opaque(entry, i32);
    const e::Value iu = b.undef(i32);
    b.dx_op(entry, 140, b.void_type(), {h, off, iu, k(1), iu, iu, iu, b.const_int(i8, 1), k(4)});
    b.br(entry, second);
    b.dx_op(second, 140, b.void_type(), {h, off, iu, k(2), iu, iu, iu, b.const_int(i8, 1), k(4)});
    b.br(second, third);
    b.dx_op(third, 140, b.void_type(), {h, off, iu, k(3), k(3), iu, iu, b.const_int(i8, 3), k(4)});
    b.ret(third);
    const auto r = b.finish();
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(validate(r.spirv), "");
    size_t ult = 0, cond = 0;
    for (size_t i = 5; i < r.spirv.size();) {
        const uint32_t n = r.spirv[i] >> 16;
        if (!n) break;
        ult += (r.spirv[i] & 0xffff) == 176;  // OpULessThan
        cond += (r.spirv[i] & 0xffff) == 250; // OpBranchConditional
        i += n;
    }
    EXPECT_EQ(ult, 4u);  // one per stored word: 1 + 1 + 2
    EXPECT_GE(cond, 4u);
}

// set_root_view_bounds: the push word carries the view's size; loads, stores
// and atomics compare against it, and the address is masked off the word.
TEST(Builder, RootViewSizeFromPushWord) {
    namespace e = larpvk::emit;
    e::Builder b;
    b.set_root_view_bounds(true);
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32);
    const uint32_t entry = b.block(), second = b.block();
    auto k = [&](int64_t v) { return b.const_int(i32, v); };
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto bind_t = b.struct_type({i32, i32, i32, i8});
    const e::Value bind = b.const_aggregate(bind_t, {k(0), k(0), k(1), b.const_int(i8, 1)});
    const e::Value h = b.dx_op(entry, 217, handle_t, {bind, k(0), b.const_int(i1, 0)});
    const e::Value off = b.opaque(entry, i32);
    const e::Value iu = b.undef(i32);
    const auto resret = b.struct_type({i32, i32, i32, i32, i32});
    const e::Value ld = b.dx_op(entry, 139, resret, {h, off, iu, b.const_int(i8, 1), k(4)});
    b.br(entry, second);
    b.dx_op(second, 140, b.void_type(), {h, off, iu, b.extract(second, ld, 0), iu, iu, iu, b.const_int(i8, 1), k(4)});
    const e::Value old = b.dx_op(second, 78, i32, {h, k(0), off, iu, iu, k(1)});
    b.opaque(second, b.void_type(), {old});
    b.ret(second);
    const auto r = b.finish();
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_EQ(validate(r.spirv), "");
    size_t masks = 0, shifts = 0;
    for (size_t i = 5; i < r.spirv.size();) {
        const uint32_t n = r.spirv[i] >> 16;
        if (!n) break;
        masks += (r.spirv[i] & 0xffff) == 199;  // OpBitwiseAnd (the address)
        shifts += (r.spirv[i] & 0xffff) == 194; // OpShiftRightLogical (the size)
        i += n;
    }
    EXPECT_GE(masks, 3u);  // load, store, atomic
    EXPECT_GE(shifts, 3u);
}
