// Feeds dxil-spirv's CFG structurizer graphs in the shapes the larp fork's
// emitter produces (unstructured, reducible), emits SPIR-V, and writes one
// .spv per graph plus a .expect file: the (hash of the block path, step
// count) each thread must end with, from a CPU walk of the unstructured
// graph. `larpvk_rig cfg <file.spv>` runs the module and compares.
// Branch decisions are a hash of (thread, steps, block), the same on CPU
// and GPU. `cfg_eval <dir> <count> <seed>` draws random reducible graphs;
// CFG_PHI=1 carries values between blocks as SSA phis. CFG_LATCHES=1 runs
// larpvk::cfg::single_latches on every graph first; the expected results
// still come from the original graph. CFG_OPS=1 mixes the emitter's LLVM op
// table (larpvk::spirv::llvm, written through DxilWriter into each block's
// operations) into every block's value: a binary operator, a compare
// feeding a select, and an i1 round trip, with LLVM's semantics on the CPU.
#include "larpvk/cfg/cfg.hpp"
#include "larpvk/emit/builder.hpp"
#include "larpvk/spirv/llvm_ops.hpp"
#include "cfg_structurizer.hpp"
#include "node.hpp"
#include "node_pool.hpp"
#include "spirv_module.hpp"
#include "SpvBuilder.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <functional>
#include <string>
#include <vector>
#include <array>
#include <algorithm>
#include <utility>

using namespace dxil_spv;
namespace llvm_ops = larpvk::spirv::llvm;

// Writes the op table's instructions into one block of dxil-spirv IR.
class DxilWriter final : public llvm_ops::Writer {
public:
    DxilWriter(SPIRVModule& m, Vector<Operation*>& ops) : m_(m), ops_(ops) {}
    spv::Id op(llvm_ops::Opcode o, spv::Id type, std::initializer_list<spv::Id> args) override {
        const spv::Id id = m_.allocate_id();
        auto* x = m_.allocate_op(spv::Op(o), id, type);
        for (auto a : args) x->add_id(a);
        ops_.push_back(x);
        return id;
    }
    spv::Id type_int(uint32_t width, bool is_signed) override {
        return m_.get_builder().makeIntegerType(int(width), is_signed);
    }
    spv::Id constant(spv::Id type, std::initializer_list<uint32_t> words) override {
        auto& b = m_.get_builder();
        const uint32_t lo = *words.begin(), hi = words.size() > 1 ? words.begin()[1] : 0u;
        // 32- and 64-bit scalars only (16-bit needs Float16/Int16 constants).
        const int width = b.getScalarTypeWidth(type);
        if (width != 32 && width != 64) {
            std::fprintf(stderr, "DxilWriter: %d-bit constants are not supported\n", width);
            std::abort();
        }
        if (b.isFloatType(type)) {
            if (b.getScalarTypeWidth(type) == 64) {
                double d;
                const uint64_t bits = uint64_t(lo) | uint64_t(hi) << 32;
                std::memcpy(&d, &bits, 8);
                return b.makeDoubleConstant(d);
            }
            float f;
            std::memcpy(&f, &lo, 4);
            return b.makeFloatConstant(f);
        }
        if (b.getScalarTypeWidth(type) == 64)
            return b.isIntType(type) ? b.makeInt64Constant((long long)(uint64_t(lo) | uint64_t(hi) << 32))
                                     : b.makeUint64Constant(uint64_t(lo) | uint64_t(hi) << 32);
        return b.isIntType(type) ? b.makeIntConstant(int(lo)) : b.makeUintConstant(lo);
    }
    spv::Id constant_null(spv::Id type) override { return m_.get_builder().makeNullConstant(type); }
    spv::Id constant_bool(bool v) override { return m_.get_builder().makeBoolConstant(v); }

private:
    SPIRVModule& m_;
    Vector<Operation*>& ops_;
};

// CFG_OPS: block i's mix of its incoming value, the same on CPU and GPU.
static bool g_ops = false;
static uint32_t ops_constant(int i) {
    uint32_t c = (uint32_t(i) * 0x9E3779B9u) | 1u;
    return c == 0xffffffffu ? 3u : c; // no INT_MIN / -1
}
static uint32_t ops_mix(uint32_t h, int i) {
    const uint32_t c = ops_constant(i), code = uint32_t(i) % 13u, sh = c & 31u;
    const int32_t sh_ = int32_t(h), sc = int32_t(c);
    uint32_t y = 0;
    switch (code) {
    case 0: y = h + c; break;
    case 1: y = h - c; break;
    case 2: y = h * c; break;
    case 3: y = h / c; break;
    case 4: y = (sh_ == INT32_MIN && sc == -1) ? h : uint32_t(sh_ / sc); break;
    case 5: y = h % c; break;
    case 6: y = (sh_ == INT32_MIN && sc == -1) ? 0u : uint32_t(sh_ % sc); break;
    case 7: y = h << sh; break;
    case 8: y = h >> sh; break;
    case 9: y = uint32_t(sh_ >> sh); break;
    case 10: y = h & c; break;
    case 11: y = h | c; break;
    default: y = h ^ c; break;
    }
    const int32_t sy = int32_t(y);
    bool p = false;
    switch (uint32_t(i) % 10u) {
    case 0: p = y == c; break;
    case 1: p = y != c; break;
    case 2: p = y > c; break;
    case 3: p = y >= c; break;
    case 4: p = y < c; break;
    case 5: p = y <= c; break;
    case 6: p = sy > sc; break;
    case 7: p = sy >= sc; break;
    case 8: p = sy < sc; break;
    default: p = sy <= sc; break;
    }
    const uint32_t s = p ? y ^ 0x5bd1e995u : y + 0x27d4eb2fu;
    const uint32_t bit = s & 1u;
    return s + (i % 2 ? (bit ? ~0u : 0u) : bit); // + sext or zext of (trunc s to i1)
}
template <class K>
static spv::Id emit_ops_mix(llvm_ops::Writer& w, spv::Id u32, spv::Id boolean, spv::Id h, int i, const K& k) {
    const uint32_t c = ops_constant(i), code = uint32_t(i) % 13u;
    const llvm_ops::Type tu{u32, llvm_ops::Kind::Int, 32}, tb{boolean, llvm_ops::Kind::Bool, 1};
    // CFG_RAW_SREM=1 (negative control): a bare OpSRem, which the NVIDIA
    // driver gets wrong (docs/reports/m1-emitter-worklist.md §2.1).
    const bool raw = code == 6 && std::getenv("CFG_RAW_SREM");
    const spv::Id y = raw ? w.op(spv::OpSRem, u32, {h, k(c)})
                          : llvm_ops::emit_binary(w, tu, code, h, k(code >= 7 && code <= 9 ? (c & 31u) : c));
    const spv::Id p = llvm_ops::emit_compare(w, boolean, 32u + uint32_t(i) % 10u, llvm_ops::Kind::Int, y, k(c));
    const spv::Id s = w.op(spv::OpSelect, u32, {p, w.op(spv::OpBitwiseXor, u32, {y, k(0x5bd1e995u)}),
                                                w.op(spv::OpIAdd, u32, {y, k(0x27d4eb2fu)})});
    if (!y || !p || !s) std::abort();
    const spv::Id t = llvm_ops::emit_cast(w, 0, tu, tb, s);
    const spv::Id e = llvm_ops::emit_cast(w, i % 2 ? 2u : 1u, tb, tu, t);
    return w.op(spv::OpIAdd, u32, {s, e});
}

struct Graph {
    const char* name;
    int blocks;
    // Edges: for each block, {kind, a, b}: kind 0 = return, 1 = branch a, 2 = cond a/b.
    std::vector<std::array<int, 3>> term;
};

// The decision every conditional block makes: a coin from the thread, the
// steps taken so far and the block. The CPU walk below and the shader use
// the same formula.
static uint32_t coin(uint32_t gid, uint32_t steps, uint32_t block) {
    uint32_t x = (gid * 2654435761u) ^ (steps * 40503u) ^ (block * 97u + 13u);
    x ^= x >> 15;
    x *= 2246822519u;
    x ^= x >> 13;
    return (x >> 7) & 1u;
}

// Walks the unstructured graph for one thread: what (hash, steps) it ends with.
static std::pair<uint32_t, uint32_t> walk(const Graph& g, uint32_t gid, uint32_t cap = 0) {
    uint32_t h = 0, steps = 0;
    int i = 0;
    for (;;) {
        if (cap && steps >= cap) return {0, 0}; // too long: the caller skips the graph
        h = (g_ops ? ops_mix(h, i) : h) * 31u + uint32_t(i + 1);
        steps += 1;
        const auto& t = g.term[size_t(i)];
        if (t[0] == 0) return {h, steps};
        if (t[0] == 1) { i = t[1]; continue; }
        i = coin(gid, steps, uint32_t(i)) == 0 ? t[1] : t[2];
    }
}

static bool run(const Graph& g, const std::string& dir, uint32_t threads) {
    CFGNodePool pool;
    SPIRVModule module;
    module.emit_entry_point(spv::ExecutionModelGLCompute, "main", true, spv::MemoryModelGLSL450);
    auto& b = module.get_builder();
    b.addCapability(spv::CapabilityInt64);
    b.addExecutionMode(module.get_entry_function(), spv::ExecutionModeLocalSize, 64, 1, 1);

    const spv::Id u32 = b.makeUintType(32), u64 = b.makeUintType(64), boolean = b.makeBoolType();
    const spv::Id uvec3 = b.makeVectorType(u32, 3);
    const spv::Id gid_var = module.create_variable(spv::StorageClassInput, uvec3, "gid");
    b.addDecoration(gid_var, spv::DecorationBuiltIn, spv::BuiltInGlobalInvocationId);
    module.register_builtin_shader_input(gid_var, spv::BuiltInGlobalInvocationId);
    const spv::Id push_t = b.makeStructType({u64}, "Push");
    b.addMemberDecoration(push_t, 0, spv::DecorationOffset, 0);
    b.addDecoration(push_t, spv::DecorationBlock);
    const spv::Id push = module.create_variable(spv::StorageClassPushConstant, push_t, "push");
    const spv::Id u64_pc = b.makePointer(spv::StorageClassPushConstant, u64);
    const spv::Id u32_psb = b.makePointer(spv::StorageClassPhysicalStorageBuffer, u32);
    const spv::Id h_var = module.create_variable(spv::StorageClassPrivate, u32, "h");
    const spv::Id steps_var = module.create_variable(spv::StorageClassPrivate, u32, "steps");
    auto k = [&](uint32_t v) { return b.makeUintConstant(v); };

    // Phi mode (CFG_PHI=1): h and steps flow between blocks as SSA phis, the
    // form the fork's emitter produces, instead of Private variables.
    const bool phi_mode = std::getenv("CFG_PHI") != nullptr;
    std::vector<spv::Id> h_out(size_t(g.blocks)), s_out(size_t(g.blocks));
    std::vector<std::vector<int>> preds(size_t(g.blocks));
    for (int i = 0; i < g.blocks; ++i) {
        h_out[size_t(i)] = module.allocate_id();
        s_out[size_t(i)] = module.allocate_id();
        const auto& t = g.term[size_t(i)];
        for (int kk = 1; kk <= t[0]; ++kk) preds[size_t(t[size_t(kk)])].push_back(i);
    }
    // The graph as the emitter would hand it over: terminators, and in phi
    // mode the two phis at each block's head (h, then steps).
    larpvk::cfg::Function fn;
    for (int i = 0; i < g.blocks; ++i) {
        const auto& t = g.term[size_t(i)];
        larpvk::cfg::Block blk;
        blk.term = {t[0] == 0 ? larpvk::cfg::Term::Return
                    : t[0] == 1 ? larpvk::cfg::Term::Branch
                                : larpvk::cfg::Term::CondBranch,
                    0, uint32_t(t[1]), uint32_t(t[2])};
        if (phi_mode && i != 0) {
            larpvk::cfg::Phi ph{module.allocate_id(), u32, {}}, ps{module.allocate_id(), u32, {}};
            for (int p : preds[size_t(i)]) {
                ph.incoming.push_back({h_out[size_t(p)], uint32_t(p)});
                ps.incoming.push_back({s_out[size_t(p)], uint32_t(p)});
            }
            blk.phis = {std::move(ph), std::move(ps)};
        }
        fn.blocks.push_back(std::move(blk));
    }
    if (std::getenv("CFG_LATCHES")) {
        larpvk::cfg::single_latches(fn, [&] { return module.allocate_id(); });
        const auto left = larpvk::cfg::latch_shapes(fn);
        if (left.shared_latch || left.multi_back_edge_header) {
            std::printf("%-28s single_latches left a shape behind\n", g.name);
            return false;
        }
    }
    const int total = int(fn.blocks.size());
    std::vector<CFGNode*> n(static_cast<size_t>(total));
    for (int i = 0; i < total; ++i) {
        n[size_t(i)] = pool.create_node();
        n[size_t(i)]->name = "b" + std::to_string(i);
    }
    auto to_phi = [&](const larpvk::cfg::Phi& p) {
        PHI x;
        x.id = p.id;
        x.type_id = p.type;
        for (const auto& in : p.incoming) x.incoming.push_back({n[in.block], in.value});
        return x;
    };
    auto branch = [&](CFGNode* node, const larpvk::cfg::Term& t, spv::Id cond) {
        if (t.kind == larpvk::cfg::Term::Branch) {
            node->ir.terminator.type = Terminator::Type::Branch;
            node->ir.terminator.direct_block = n[t.t];
            node->add_branch(n[t.t]);
        } else {
            node->ir.terminator.type = Terminator::Type::Condition;
            node->ir.terminator.conditional_id = cond;
            node->ir.terminator.true_block = n[t.t];
            node->ir.terminator.false_block = n[t.f];
            node->add_branch(n[t.t]);
            node->add_branch(n[t.f]);
        }
    };
    // Blocks single_latches added: phis and a branch, nothing else.
    for (int i = g.blocks; i < total; ++i) {
        for (const auto& p : fn.blocks[size_t(i)].phis) n[size_t(i)]->ir.phi.push_back(to_phi(p));
        branch(n[size_t(i)], fn.blocks[size_t(i)].term, 0);
    }
    for (int i = 0; i < g.blocks; ++i) {
        CFGNode* node = n[size_t(i)];
        auto& ops = node->ir.operations;
        auto op = [&](spv::Op o, spv::Id type, std::initializer_list<spv::Id> args) {
            const spv::Id id = module.allocate_id();
            auto* x = module.allocate_op(o, id, type);
            for (auto a : args) x->add_id(a);
            ops.push_back(x);
            return id;
        };
        auto store = [&](spv::Id ptr, spv::Id v) {
            auto* x = module.allocate_op(spv::OpStore);
            x->add_id(ptr);
            x->add_id(v);
            ops.push_back(x);
        };
        spv::Id h, steps;
        if (phi_mode) {
            spv::Id h_in = k(0), s_in = k(0);
            if (i != 0) {
                const auto& phis = fn.blocks[size_t(i)].phis;
                h_in = phis[0].id;
                s_in = phis[1].id;
                node->ir.phi.push_back(to_phi(phis[0]));
                node->ir.phi.push_back(to_phi(phis[1]));
            }
            if (g_ops) {
                DxilWriter w(module, ops);
                h_in = emit_ops_mix(w, u32, boolean, h_in, i, k);
            }
            const spv::Id mul = op(spv::OpIMul, u32, {h_in, k(31)});
            auto* a = module.allocate_op(spv::OpIAdd, h_out[size_t(i)], u32);
            a->add_id(mul);
            a->add_id(k(uint32_t(i + 1)));
            ops.push_back(a);
            auto* c = module.allocate_op(spv::OpIAdd, s_out[size_t(i)], u32);
            c->add_id(s_in);
            c->add_id(k(1));
            ops.push_back(c);
            h = h_out[size_t(i)];
            steps = s_out[size_t(i)];
        } else {
            // The entry block starts h and steps at 0.
            if (i == 0) { store(h_var, k(0)); store(steps_var, k(0)); }
            spv::Id h_in = op(spv::OpLoad, u32, {h_var});
            if (g_ops) {
                DxilWriter w(module, ops);
                h_in = emit_ops_mix(w, u32, boolean, h_in, i, k);
            }
            h = op(spv::OpIAdd, u32, {op(spv::OpIMul, u32, {h_in, k(31)}), k(uint32_t(i + 1))});
            store(h_var, h);
            steps = op(spv::OpIAdd, u32, {op(spv::OpLoad, u32, {steps_var}), k(1)});
            store(steps_var, steps);
        }
        const spv::Id gid = op(spv::OpCompositeExtract, u32, {op(spv::OpLoad, uvec3, {gid_var})});
        ops.back()->add_literal(0);
        const auto& t = g.term[size_t(i)];
        if (t[0] == 0) {
            // out[gid * 2] = h, out[gid * 2 + 1] = steps
            const spv::Id base = op(spv::OpLoad, u64, {op(spv::OpAccessChain, u64_pc, {push, k(0)})});
            const spv::Id off = op(spv::OpIMul, u64, {op(spv::OpUConvert, u64, {gid}), b.makeUint64Constant(8)});
            const spv::Id a0 = op(spv::OpIAdd, u64, {base, off});
            const spv::Id a1 = op(spv::OpIAdd, u64, {a0, b.makeUint64Constant(4)});
            for (auto [addr, v] : {std::pair{a0, h}, std::pair{a1, steps}}) {
                const spv::Id ptr = op(spv::OpConvertUToPtr, u32_psb, {addr});
                auto* x = module.allocate_op(spv::OpStore);
                x->add_id(ptr);
                x->add_id(v);
                x->add_literal(spv::MemoryAccessAlignedMask);
                x->add_literal(4);
                ops.push_back(x);
            }
            node->ir.terminator.type = Terminator::Type::Return;
        } else if (t[0] == 1) {
            branch(node, fn.blocks[size_t(i)].term, 0);
        } else {
            // coin(gid, steps, i) == 0
            spv::Id x = op(spv::OpBitwiseXor, u32, {op(spv::OpIMul, u32, {gid, k(2654435761u)}), op(spv::OpIMul, u32, {steps, k(40503u)})});
            x = op(spv::OpBitwiseXor, u32, {x, k(uint32_t(i) * 97u + 13u)});
            x = op(spv::OpBitwiseXor, u32, {x, op(spv::OpShiftRightLogical, u32, {x, k(15)})});
            x = op(spv::OpIMul, u32, {x, k(2246822519u)});
            x = op(spv::OpBitwiseXor, u32, {x, op(spv::OpShiftRightLogical, u32, {x, k(13)})});
            const spv::Id bit = op(spv::OpBitwiseAnd, u32, {op(spv::OpShiftRightLogical, u32, {x, k(7)}), k(1)});
            const spv::Id cond = op(spv::OpIEqual, boolean, {bit, k(0)});
            branch(node, fn.blocks[size_t(i)].term, cond);
        }
    }

    CFGStructurizer s(n[0], pool, module);
    module.set_entry_build_point(module.get_entry_function());
    if (!s.run_structurizer()) {
        std::printf("%-28s structurizer FAILED\n", g.name);
        return false;
    }
    module.emit_entry_point_function_body(s);
    Vector<uint32_t> spirv;
    if (!module.finalize_spirv(spirv)) {
        std::printf("%-28s finalize FAILED\n", g.name);
        return false;
    }
    const std::string base = dir + "/" + g.name;
    std::FILE* f = std::fopen((base + ".spv").c_str(), "wb");
    std::fwrite(spirv.data(), 4, spirv.size(), f);
    std::fclose(f);
    std::vector<uint32_t> expect;
    uint32_t longest = 0;
    for (uint32_t t = 0; t < threads; ++t) {
        auto [h, st] = walk(g, t);
        expect.push_back(h);
        expect.push_back(st);
        longest = std::max(longest, st);
    }
    f = std::fopen((base + ".expect").c_str(), "wb");
    std::fwrite(expect.data(), 4, expect.size(), f);
    std::fclose(f);
    std::printf("%-28s structurized, %zu words; CPU walk: longest path %u blocks", g.name, spirv.size(), longest);
    if (fn.blocks.size() > size_t(g.blocks))
        std::printf("; single_latches added %zu", fn.blocks.size() - size_t(g.blocks));
    std::printf("\n");
    return true;
}

// CFG_BUILDER=1: the same program as run() (phi form), built through
// larpvk::emit::Builder with LLVM codes only, as the fork's lowering would
// build it: the builder's own unreachable-block pass, reverse-postorder
// emission, single_latches, structurizer, and its address loads/stores.
static bool run_builder(const Graph& g, const std::string& dir, uint32_t threads) {
    namespace e = larpvk::emit;
    e::Builder b;
    const auto i32 = b.int_type(32), i64 = b.int_type(64);
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    constexpr uint32_t ADD = 0, MUL = 2, LSHR = 8, AND = 10, XOR = 12, ZEXT = 1, EQ = 32;
    const size_t n = size_t(g.blocks);
    for (size_t i = 0; i < n; ++i) b.block();
    std::vector<e::Value> h_in(n), s_in(n), h_out(n), s_out(n);
    for (size_t i = 1; i < n; ++i) {
        h_in[i] = b.phi(uint32_t(i), i32);
        s_in[i] = b.phi(uint32_t(i), i32);
    }
    for (size_t i = 0; i < n; ++i) {
        const uint32_t blk = uint32_t(i);
        const e::Value hi = i == 0 ? k(0) : h_in[i], si = i == 0 ? k(0) : s_in[i];
        h_out[i] = b.bin(blk, ADD, b.bin(blk, MUL, hi, k(31)), k(uint32_t(i + 1)));
        s_out[i] = b.bin(blk, ADD, si, k(1));
        const e::Value gid = b.invocation_id(blk);
        const auto& t = g.term[i];
        if (t[0] == 0) {
            const e::Value base = b.push_u64(blk, 0);
            const e::Value off = b.bin(blk, MUL, b.cast(blk, ZEXT, i64, gid), b.const_int(i64, 8));
            const e::Value a0 = b.bin(blk, ADD, base, off);
            b.store_address(blk, a0, h_out[i], 4);
            b.store_address(blk, b.bin(blk, ADD, a0, b.const_int(i64, 4)), s_out[i], 4);
            b.ret(blk);
        } else if (t[0] == 1) {
            b.br(blk, uint32_t(t[1]));
        } else {
            // coin(gid, steps, i) == 0, as run() and walk() compute it.
            e::Value x = b.bin(blk, XOR, b.bin(blk, MUL, gid, k(2654435761u)), b.bin(blk, MUL, s_out[i], k(40503u)));
            x = b.bin(blk, XOR, x, k(uint32_t(i) * 97u + 13u));
            x = b.bin(blk, XOR, x, b.bin(blk, LSHR, x, k(15)));
            x = b.bin(blk, MUL, x, k(2246822519u));
            x = b.bin(blk, XOR, x, b.bin(blk, LSHR, x, k(13)));
            const e::Value bit = b.bin(blk, AND, b.bin(blk, LSHR, x, k(7)), k(1));
            b.cond_br(blk, b.cmp(blk, EQ, bit, k(0)), uint32_t(t[1]), uint32_t(t[2]));
        }
    }
    for (size_t i = 0; i < n; ++i) {
        const auto& t = g.term[i];
        for (int kk = 1; kk <= t[0]; ++kk) {
            const size_t to = size_t(t[size_t(kk)]);
            if (to == 0) continue;
            b.add_incoming(h_in[to], h_out[i], uint32_t(i));
            b.add_incoming(s_in[to], s_out[i], uint32_t(i));
        }
    }
    const auto r = b.finish();
    if (!r.ok) {
        std::printf("%-28s builder FAILED: %s\n", g.name, r.error.c_str());
        return false;
    }
    const std::string base = dir + "/" + g.name;
    std::FILE* f = std::fopen((base + ".spv").c_str(), "wb");
    std::fwrite(r.spirv.data(), 4, r.spirv.size(), f);
    std::fclose(f);
    std::vector<uint32_t> expect;
    for (uint32_t t = 0; t < threads; ++t) {
        auto [h, st] = walk(g, t);
        expect.push_back(h);
        expect.push_back(st);
    }
    f = std::fopen((base + ".expect").c_str(), "wb");
    std::fwrite(expect.data(), 4, expect.size(), f);
    std::fclose(f);
    std::printf("%-28s built, %zu words; dropped %u unreachable, single_latches added %u\n", g.name, r.spirv.size(),
                r.blocks_dropped, r.latch_blocks_added);
    return true;
}

// The rig's heap shader (out[x] = in[x] * 2 + 1, both buffers from the
// resource heap at slots in push data) built through the builder in the
// fork's DXIL shape: createHandleFromHeap, annotateHandle as a raw buffer,
// rawBufferLoad and rawBufferStore (`larpvk_rig heap <file>` checks it).
static bool heap_builder_module(const std::string& path) {
    namespace e = larpvk::emit;
    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), i64 = b.int_type(64), f32 = b.float_type();
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto props_t = b.struct_type({i32, i32});
    const auto resret_t = b.struct_type({f32, f32, f32, f32, i32});
    constexpr uint32_t ADD = 0, MUL = 2, LSHR = 8, TRUNC = 0, BITCAST = 11;
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    const e::Value push = b.push_u64(blk, 0);
    const e::Value slot_in = b.cast(blk, TRUNC, i32, push);
    const e::Value slot_out = b.cast(blk, TRUNC, i32, b.bin(blk, LSHR, push, b.const_int(i64, 32)));
    auto raw_handle = [&](e::Value slot, bool uav) {
        const e::Value h = b.dx_op(blk, 218, handle_t, {slot, b.const_int(i1, 0), b.const_int(i1, 0)});
        return b.dx_op(blk, 216, handle_t,
                       {h, b.const_aggregate(props_t, {k(uav ? (11u | 0x1000u) : 11u), k(0)})});
    };
    const e::Value byte = b.bin(blk, MUL, b.invocation_id(blk), k(4));
    const e::Value r = b.dx_op(blk, 139, resret_t,
                               {raw_handle(slot_in, false), byte, b.undef(i32), b.const_int(i8, 1), k(4)});
    const e::Value v = b.cast(blk, BITCAST, i32, b.extract(blk, r, 0));
    const e::Value res = b.bin(blk, ADD, b.bin(blk, MUL, v, k(2)), k(1));
    const e::Value uf = b.undef(f32);
    b.dx_op(blk, 140, b.void_type(),
            {raw_handle(slot_out, true), byte, b.undef(i32), b.cast(blk, BITCAST, f32, res), uf, uf, uf,
             b.const_int(i8, 1), k(4)});
    b.ret(blk);
    const auto out = b.finish();
    if (!out.ok) {
        std::printf("heap builder module: %s\n", out.error.c_str());
        return false;
    }
    std::FILE* f = std::fopen(path.c_str(), "wb");
    std::fwrite(out.spirv.data(), 4, out.spirv.size(), f);
    std::fclose(f);
    std::printf("heap builder module: %zu words -> %s\n", out.spirv.size(), path.c_str());
    return true;
}

#include <deque>
#include <random>
#include <set>
#include <sstream>
#if defined(__linux__)
#include <sys/wait.h>
#include <unistd.h>
#endif

// Reducible iff repeated T1 (drop self loops) / T2 (fold a node with one
// predecessor into it) collapses the graph to the entry.
static bool reducible(const Graph& g) {
    const int n = g.blocks;
    std::vector<std::set<int>> succ, pred; succ.resize(size_t(n)); pred.resize(size_t(n));
    for (int i = 0; i < n; ++i) {
        const auto& t = g.term[size_t(i)];
        if (t[0] >= 1) { succ[size_t(i)].insert(t[1]); pred[size_t(t[1])].insert(i); }
        if (t[0] == 2) { succ[size_t(i)].insert(t[2]); pred[size_t(t[2])].insert(i); }
    }
    std::vector<bool> alive(size_t(n), true);
    int left = n;
    for (bool changed = true; changed;) {
        changed = false;
        for (int v = 0; v < n; ++v) {
            if (!alive[size_t(v)]) continue;
            if (succ[size_t(v)].erase(v)) { pred[size_t(v)].erase(v); changed = true; }
            if (v == 0 || pred[size_t(v)].size() != 1) continue;
            const int u = *pred[size_t(v)].begin();
            succ[size_t(u)].erase(v);
            for (int w : succ[size_t(v)]) { pred[size_t(w)].erase(v); pred[size_t(w)].insert(u); succ[size_t(u)].insert(w); }
            alive[size_t(v)] = false; --left; changed = true;
        }
    }
    return left == 1;
}

// All blocks reachable from the entry and every block can reach a return.
static bool well_formed(const Graph& g) {
    const int n = g.blocks;
    std::vector<int> seen(size_t(n), 0), stack{0};
    seen[0] = 1;
    while (!stack.empty()) {
        const int v = stack.back(); stack.pop_back();
        const auto& t = g.term[size_t(v)];
        for (int k = 1; k <= t[0]; ++k) if (!seen[size_t(t[size_t(k)])]) { seen[size_t(t[size_t(k)])] = 1; stack.push_back(t[size_t(k)]); }
    }
    for (int x : seen) if (!x) return false;
    std::vector<int> exits(size_t(n), 0);
    for (bool changed = true; changed;) {
        changed = false;
        for (int v = 0; v < n; ++v) {
            if (exits[size_t(v)]) continue;
            const auto& t = g.term[size_t(v)];
            bool e = t[0] == 0;
            for (int k = 1; k <= t[0]; ++k) e = e || exits[size_t(t[size_t(k)])];
            if (e) { exits[size_t(v)] = 1; changed = true; }
        }
    }
    for (int x : exits) if (!x) return false;
    return true;
}

static std::deque<std::string> g_names;

static std::vector<Graph> random_graphs(int count, uint32_t seed, int* tried) {
    std::mt19937 rng(seed);
    std::vector<Graph> out;
    *tried = 0;
    while (int(out.size()) < count) {
        ++*tried;
        static const int max_n = std::getenv("CFG_MAX") ? std::atoi(std::getenv("CFG_MAX")) : 20;
        const int n = 4 + int(rng() % uint32_t(max_n - 3));
        Graph g{nullptr, n, {}};
        for (int i = 0; i < n; ++i) {
            const uint32_t r = rng() % 100;
            // CFG_FWD=1: mostly forward edges (to the next few blocks), a
            // fifth backward, the shape of compiled code.
            auto pick = [&]() {
                if (!std::getenv("CFG_FWD")) return 1 + int(rng() % uint32_t(n - 1));
                if (i + 1 < n && rng() % 5 != 0) return std::min(n - 1, i + 1 + int(rng() % 4));
                return 1 + int(rng() % uint32_t(std::max(1, i)));
            };
            const int a = pick(), b = pick();
            if (r < 12) g.term.push_back({0, 0, 0});
            else if (r < 40) g.term.push_back({1, a, 0});
            else g.term.push_back({2, a, b == a ? 1 + (a % (n - 1)) : b});
        }
        if (!well_formed(g) || !reducible(g)) continue;
        bool short_enough = true;
        for (uint32_t t = 0; t < 4096 && short_enough; ++t) {
            uint32_t h = 0, steps = 0; int i = 0;
            for (;;) {
                h = h * 31u + uint32_t(i + 1);
                if (++steps > 5000) { short_enough = false; break; }
                const auto& tt = g.term[size_t(i)];
                if (tt[0] == 0) break;
                if (tt[0] == 1) { i = tt[1]; continue; }
                i = coin(t, steps, uint32_t(i)) == 0 ? tt[1] : tt[2];
            }
        }
        if (!short_enough) continue;
        g_names.push_back("rand_" + std::to_string(seed) + "_" + std::to_string(out.size()));
        g.name = g_names.back().c_str();
        out.push_back(g);
    }
    return out;
}

// heap_transform() of the rig, built through SPIRVModule (needs the
// descriptor-heap patch): out[x] = in[x] * 2 + 1, both buffers from the
// resource heap at slots given in push data.
static bool heap_module(const std::string& path) {
    CFGNodePool pool;
    SPIRVModule module;
    module.set_override_spirv_version(0x10600);
    module.emit_entry_point(spv::ExecutionModelGLCompute, "main", false, spv::MemoryModelGLSL450);
    auto& b = module.get_builder();
    b.addCapability(spv::CapabilityUntypedPointersKHR);
    b.addCapability(spv::CapabilityDescriptorHeapEXT);
    b.addExtension("SPV_KHR_untyped_pointers");
    b.addExtension("SPV_EXT_descriptor_heap");
    b.addExecutionMode(module.get_entry_function(), spv::ExecutionModeLocalSize, 64, 1, 1);

    const spv::Id u32 = b.makeUintType(32), uvec3 = b.makeVectorType(u32, 3);
    const spv::Id gid_var = module.create_variable(spv::StorageClassInput, uvec3, "gid");
    b.addDecoration(gid_var, spv::DecorationBuiltIn, spv::BuiltInGlobalInvocationId);
    module.register_builtin_shader_input(gid_var, spv::BuiltInGlobalInvocationId);

    const spv::Id heap = module.create_untyped_variable(spv::StorageClassUniformConstant, 0, "heap");
    b.addDecoration(heap, spv::DecorationBuiltIn, spv::BuiltInResourceHeapEXT);
    const spv::Id image_t = b.makeImageType(b.makeFloatType(32), spv::Dim2D, false, false, false, 1, spv::ImageFormatUnknown);
    const spv::Id buffer_t = b.makeBufferTypeEXT(spv::StorageClassStorageBuffer);
    const spv::Id stride = b.makeConstantSizeOfEXT(u32, image_t); // before the array it decorates
    const spv::Id slots = b.makeRuntimeArray(buffer_t);
    b.addDecorationId(slots, spv::DecorationArrayStrideIdEXT, {stride});
    const spv::Id uc_ptr = b.makeUntypedPointer(spv::StorageClassUniformConstant);
    const spv::Id sb_ptr = b.makeUntypedPointer(spv::StorageClassStorageBuffer);

    const spv::Id words = b.makeRuntimeArray(u32);
    b.addDecoration(words, spv::DecorationArrayStride, 4);
    const spv::Id data_t = b.makeStructType({words}, "Data");
    b.addDecoration(data_t, spv::DecorationBlock);
    b.addMemberDecoration(data_t, 0, spv::DecorationOffset, 0);

    const spv::Id push_t = b.makeStructType({u32, u32}, "Push");
    b.addDecoration(push_t, spv::DecorationBlock);
    b.addMemberDecoration(push_t, 0, spv::DecorationOffset, 0);
    b.addMemberDecoration(push_t, 1, spv::DecorationOffset, 4);
    const spv::Id push = module.create_variable(spv::StorageClassPushConstant, push_t, "push");
    const spv::Id u32_pc = b.makePointer(spv::StorageClassPushConstant, u32);
    auto k = [&](uint32_t v) { return b.makeUintConstant(v); };

    CFGNode* node = pool.create_node();
    node->name = "entry";
    auto& ops = node->ir.operations;
    auto op = [&](spv::Op o, spv::Id type, std::initializer_list<spv::Id> args) {
        const spv::Id id = module.allocate_id();
        auto* x = module.allocate_op(o, id, type);
        for (auto a : args) x->add_id(a);
        ops.push_back(x);
        return id;
    };
    const spv::Id gid = op(spv::OpCompositeExtract, u32, {op(spv::OpLoad, uvec3, {gid_var})});
    ops.back()->add_literal(0);
    auto data_of = [&](uint32_t member) {
        const spv::Id slot = op(spv::OpLoad, u32, {op(spv::OpAccessChain, u32_pc, {push, k(member)})});
        const spv::Id descriptor = op(spv::OpUntypedAccessChainKHR, uc_ptr, {slots, heap, slot});
        return op(spv::OpBufferPointerEXT, sb_ptr, {descriptor});
    };
    const spv::Id in = data_of(0), out = data_of(1);
    const spv::Id v = op(spv::OpLoad, u32, {op(spv::OpUntypedAccessChainKHR, sb_ptr, {data_t, in, k(0), gid})});
    const spv::Id r = op(spv::OpIAdd, u32, {op(spv::OpIMul, u32, {v, k(2)}), k(1)});
    auto* st = module.allocate_op(spv::OpStore);
    st->add_id(op(spv::OpUntypedAccessChainKHR, sb_ptr, {data_t, out, k(0), gid}));
    st->add_id(r);
    ops.push_back(st);
    node->ir.terminator.type = Terminator::Type::Return;

    CFGStructurizer s(node, pool, module);
    module.set_entry_build_point(module.get_entry_function());
    if (!s.run_structurizer()) return false;
    module.emit_entry_point_function_body(s);
    Vector<uint32_t> spirv;
    if (!module.finalize_spirv(spirv)) return false;
    std::FILE* f = std::fopen(path.c_str(), "wb");
    std::fwrite(spirv.data(), 4, spirv.size(), f);
    std::fclose(f);
    std::printf("heap module: %zu words -> %s\n", spirv.size(), path.c_str());
    return true;
}

// The two shapes the fork reshapes before dxil-spirv (bitcode.rs
// single_latches): a block whose two targets are both loop headers above it
// (shared latch), and a header with two or more back edges.
static std::pair<bool, bool> latch_shapes(const Graph& g) {
    const int n = g.blocks;
    // Dominator sets by iteration (graphs are small).
    std::vector<std::vector<bool>> dom(size_t(n), std::vector<bool>(size_t(n), true));
    dom[0].assign(size_t(n), false);
    dom[0][0] = true;
    std::vector<std::vector<int>> pred;
    pred.resize(size_t(n));
    for (int i = 0; i < n; ++i) {
        const auto& t = g.term[size_t(i)];
        for (int k = 1; k <= t[0]; ++k) pred[size_t(t[size_t(k)])].push_back(i);
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (int v = 1; v < n; ++v) {
            std::vector<bool> d(size_t(n), true);
            for (int p : pred[size_t(v)])
                for (int x = 0; x < n; ++x) d[size_t(x)] = d[size_t(x)] && dom[size_t(p)][size_t(x)];
            d[size_t(v)] = true;
            if (d != dom[size_t(v)]) { dom[size_t(v)] = d; changed = true; }
        }
    }
    bool shared = false, multi = false;
    std::vector<int> back(size_t(n), 0);
    for (int u = 0; u < n; ++u) {
        const auto& t = g.term[size_t(u)];
        int to_headers = 0;
        for (int k = 1; k <= t[0]; ++k) {
            const int h = t[size_t(k)];
            if (dom[size_t(u)][size_t(h)]) { ++back[size_t(h)]; ++to_headers; }
        }
        if (t[0] == 2 && to_headers == 2) shared = true;
    }
    for (int c : back) if (c >= 2) multi = true;
    return {shared, multi};
}

int main(int argc, char** argv) {
    g_ops = std::getenv("CFG_OPS") != nullptr;
    const std::string dir = argc > 1 ? argv[1] : ".";
    if (argc > 2 && std::string(argv[2]) == "heap") return heap_module(dir + "/heap.spv") ? 0 : 1;
    if (argc > 2 && std::string(argv[2]) == "heap-builder")
        return heap_builder_module(dir + "/heap-builder.spv") ? 0 : 1;
    const std::vector<Graph> graphs = {
        // 0 -> (1 | 2) -> 3 -> ret
        {"if_else", 4, {{2, 1, 2}, {1, 3, 0}, {1, 3, 0}, {0, 0, 0}}},
        // 0 -> 1 (header) -> (2 body | 3 exit); 2 -> 1
        {"while_loop", 4, {{1, 1, 0}, {2, 2, 3}, {1, 1, 0}, {0, 0, 0}}},
        // loop with break from the middle: 1 hdr -> 2; 2 -> (3 | 5 exit); 3 -> (1 | 4); 4 -> 1
        {"loop_break_mid", 6, {{1, 1, 0}, {1, 2, 0}, {2, 3, 5}, {2, 1, 4}, {1, 1, 0}, {0, 0, 0}}},
        // nested loops, inner block continues the OUTER loop (shared latch):
        // 1 outer hdr -> 2 inner hdr -> (3 | 6 outer tail); 3 -> (2 inner latch | 1 continue outer); 6 -> (1 | 7)
        {"inner_continues_outer", 8,
         {{1, 1, 0}, {1, 2, 0}, {2, 3, 6}, {2, 2, 1}, {0, 0, 0}, {0, 0, 0}, {2, 1, 7}, {0, 0, 0}}},
        // loop whose exits go both to a return and to the code after it:
        // 1 hdr -> (2 | 4 after); 2 -> (3 return-path | 1 latch); 3 -> ret; 4 -> 5 -> ret
        {"loop_exit_return_and_after", 6, {{1, 1, 0}, {2, 2, 4}, {2, 3, 1}, {0, 0, 0}, {1, 5, 0}, {0, 0, 0}}},
        // break out of two loops at once: 1 outer -> 2 inner -> (3 | 5 outer latch); 3 -> (6 exit both | 2); 5 -> (1 | 6)
        {"break_two_levels", 7, {{1, 1, 0}, {1, 2, 0}, {2, 3, 5}, {2, 6, 2}, {0, 0, 0}, {2, 1, 6}, {0, 0, 0}}},
        // early continue inside an if: 1 hdr -> (2 | 6 exit); 2 -> (3 continue | 4); 4 -> 5; 3 -> 5; 5 latch -> 1
        {"early_continue", 7, {{1, 1, 0}, {2, 2, 6}, {2, 5, 4}, {1, 5, 0}, {1, 5, 0}, {1, 1, 0}, {0, 0, 0}}},
        // The fork's test (bitcode.rs, single_latches) before reshaping: entry -> outer;
        // outer -> (inner | exit); inner -> latch; latch -> (inner | outer): one latch, two headers.
        {"fork_shared_latch", 5, {{1, 1, 0}, {2, 2, 4}, {1, 3, 0}, {2, 2, 1}, {0, 0, 0}}},
        // A header reached by two back edges ("continue" from two places):
        // 1 hdr -> 2; 2 -> (3 | 4); 3 -> (1 | 5); 4 -> (1 | 5); 5 ret.
        {"two_back_edges", 6, {{1, 1, 0}, {1, 2, 0}, {2, 3, 4}, {2, 1, 5}, {2, 1, 5}, {0, 0, 0}}},
    };
    std::vector<Graph> chosen = graphs;
    // Real graphs: `cfg_eval <dir> file <dump> [max blocks] [limit]`, lines
    // `kind | before | after` from the larp-vk probe of the fork's
    // translator (each graph before and after the fork's own
    // single_latches). Checks the port of single_latches against the
    // fork's result, then structurizes and runs each distinct graph.
    if (argc > 3 && std::string(argv[2]) == "file") {
        const size_t max_blocks = argc > 4 ? size_t(std::atol(argv[4])) : 1000000;
        const size_t limit = argc > 5 ? size_t(std::atol(argv[5])) : 1000000;
        std::FILE* in = std::fopen(argv[3], "r");
        if (!in) return 1;
        auto parse = [](const std::string& s, std::vector<std::array<int, 3>>* term) {
            std::istringstream is(s);
            size_t n = 0;
            is >> n;
            std::string t;
            while (is >> t) {
                if (t == "r") term->push_back({0, 0, 0});
                else if (t[0] == 'b') term->push_back({1, std::atoi(t.c_str() + 2), 0});
                else {
                    const auto comma = t.find(',');
                    term->push_back({2, std::atoi(t.c_str() + 2), std::atoi(t.c_str() + comma + 1)});
                }
            }
            return term->size() == n;
        };
        auto line_of = [](const larpvk::cfg::Function& fn) {
            std::string s = std::to_string(fn.blocks.size());
            for (const auto& b : fn.blocks) {
                if (b.term.kind == larpvk::cfg::Term::Return) s += " r";
                else if (b.term.kind == larpvk::cfg::Term::Branch) s += " b:" + std::to_string(b.term.t);
                else s += " c:" + std::to_string(b.term.t) + "," + std::to_string(b.term.f);
            }
            return s;
        };
        std::set<std::string> seen;
        std::vector<Graph> real;
        size_t lines = 0, distinct = 0, pruned = 0, reshaped = 0, port_same = 0, port_count_same = 0, port_shapes_left = 0;
        char buf[1 << 16];
        std::string line;
        while (std::fgets(buf, sizeof buf, in)) {
            line += buf;
            if (line.empty() || line.back() != '\n') continue;
            line.pop_back();
            ++lines;
            const auto p1 = line.find(" | "), p2 = line.find(" | ", p1 + 3);
            const std::string before = line.substr(p1 + 3, p2 - p1 - 3), after = line.substr(p2 + 3);
            line.clear();
            if (!seen.insert(before).second) continue;
            ++distinct;
            Graph g{};
            if (!parse(before, &g.term)) { std::printf("bad line %zu\n", lines); return 1; }
            g.blocks = int(g.term.size());
            // The port against the fork's own result (edges only).
            larpvk::cfg::Function fn;
            for (const auto& t : g.term)
                fn.blocks.push_back({{}, {t[0] == 0 ? larpvk::cfg::Term::Return : t[0] == 1 ? larpvk::cfg::Term::Branch
                                                                                         : larpvk::cfg::Term::CondBranch,
                                          0, uint32_t(t[1]), uint32_t(t[2])}});
            uint32_t next = 1;
            larpvk::cfg::single_latches(fn, [&] { return next++; });
            const std::string ours = line_of(fn);
            reshaped += before != after;
            port_same += ours == after;
            port_count_same += std::atol(ours.c_str()) == std::atol(after.c_str());
            const auto left = larpvk::cfg::latch_shapes(fn);
            port_shapes_left += left.shared_latch || left.multi_back_edge_header;
            if (ours != after && port_same + 3 > distinct)
                std::printf("port differs from the fork on graph %zu (%zu blocks)\n", distinct, size_t(g.blocks));
            // dxil-spirv builds its graph from the blocks reachable from
            // the entry; the fork's emitter can leave unreachable ones, whose
            // edges would otherwise be fake predecessors of live blocks.
            {
                std::vector<int> id(g.term.size(), -1), order{0};
                id[0] = 0;
                for (size_t k = 0; k < order.size(); ++k) {
                    const auto& t = g.term[size_t(order[k])];
                    for (int s : {t[1], t[2]}) {
                        if (t[0] == 0 || (t[0] == 1 && s == t[2])) continue;
                        if (id[size_t(s)] < 0) { id[size_t(s)] = int(order.size()); order.push_back(s); }
                    }
                }
                std::vector<std::array<int, 3>> kept;
                for (int b : order) {
                    auto t = g.term[size_t(b)];
                    if (t[0] >= 1) t[1] = id[size_t(t[1])];
                    if (t[0] == 2) t[2] = id[size_t(t[2])];
                    kept.push_back(t);
                }
                pruned += kept.size() != g.term.size();
                g.term = std::move(kept);
                g.blocks = int(g.term.size());
            }
            if (size_t(g.blocks) <= max_blocks && real.size() < limit) {
                g_names.push_back("real_" + std::to_string(distinct));
                g.name = g_names.back().c_str();
                real.push_back(std::move(g));
            }
        }
        std::fclose(in);
        std::printf("%zu graphs, %zu distinct; the fork reshaped %zu; our single_latches: %zu identical to the fork's, "
                    "%zu with the same block count, %zu left a shape\n",
                    lines, distinct, reshaped, port_same, port_count_same, port_shapes_left);
        std::printf("%zu graphs had unreachable blocks, dropped as dxil-spirv's front end does\n", pruned);
        if (std::getenv("CFG_PORT_ONLY")) return port_same == distinct ? 0 : 1;
        size_t ok = 0, skipped = 0;
        const char* only = std::getenv("CFG_ONLY"); // one graph by name, e.g. real_1575
        for (const auto& g : real) {
            if (only && std::string(g.name) != only) { ++skipped; continue; }
            bool too_long = false;
            for (uint32_t t = 0; t < 4096 && !too_long; ++t) too_long = walk(g, t, 200000).second == 0;
            if (too_long) { ++skipped; continue; }
            const bool through_builder = std::getenv("CFG_BUILDER") != nullptr;
            auto one = [&] { return through_builder ? run_builder(g, dir, 4096) : run(g, dir, 4096); };
#if defined(__linux__)
            if (std::getenv("CFG_NOFORK")) { ok += one() ? 1 : 0; continue; }
            // Each graph in its own process: a structurizer assertion is a
            // result for that graph, not the end of the run.
            std::fflush(stdout);
            const pid_t child = fork();
            if (child == 0) {
                const bool good = one();
                std::fflush(stdout); // _Exit does not flush
                std::_Exit(good ? 0 : 1);
            }
            int status = 0;
            waitpid(child, &status, 0);
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0) ++ok;
            else if (!WIFEXITED(status)) std::printf("%-28s structurizer ABORTED (signal %d)\n", g.name, WTERMSIG(status));
#else
            ok += one() ? 1 : 0;
#endif
        }
        std::printf("%zu / %zu structurized (%zu skipped: a CPU walk over 200,000 steps)\n", ok, real.size() - skipped,
                    skipped);
        return ok + skipped == real.size() ? 0 : 1;
    }
    if (argc > 3) {
        int tried = 0;
        chosen = random_graphs(std::atoi(argv[2]), uint32_t(std::atoi(argv[3])), &tried);
        std::printf("%zu random reducible graphs (%d drawn)\n", chosen.size(), tried);
    }
    int with_shared = 0, with_multi = 0;
    for (const auto& g : chosen) {
        auto [sh, mu] = latch_shapes(g);
        with_shared += sh;
        with_multi += mu;
    }
    std::printf("graphs with a shared latch: %d; with a header of 2+ back edges: %d\n", with_shared, with_multi);
    int ok = 0;
    const bool through_builder = std::getenv("CFG_BUILDER") != nullptr;
    for (const auto& g : chosen) ok += (through_builder ? run_builder(g, dir, 4096) : run(g, dir, 4096)) ? 1 : 0;
    std::printf("%d / %zu structurized\n", ok, chosen.size());
    return ok == int(chosen.size()) ? 0 : 1;
}
