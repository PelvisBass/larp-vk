// SPDX-License-Identifier: GPL-3.0-or-later
//
// Derived from larp crates/larp-shader/src/emit/bitcode.rs
// (`Module::single_latches`, `split_shared_latches`, `unify_latches`,
// `analyze`) @ 9135afc.
//
// The fork reshapes these two loop shapes before handing a program to
// dxil-spirv's structurizer, which never finished on them in the
// vkd3d-proton builds the fork used (v3.1-83 and later). At the dxil-spirv
// commit this repository pins, neither hangs (docs/reports/structurizer-eval.md);
// the pass is kept because it costs little and changes no values.
#include "larpvk/cfg/cfg.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace larpvk::cfg {
namespace {

constexpr uint32_t none = std::numeric_limits<uint32_t>::max();

std::vector<uint32_t> successors(const Term& t) {
    switch (t.kind) {
    case Term::Branch:
        return {t.t};
    case Term::CondBranch:
        return {t.t, t.f};
    default:
        return {};
    }
}

struct Analysis {
    std::vector<uint32_t> rpo;                ///< reverse postorder from the entry
    std::vector<std::vector<uint32_t>> preds; ///< one entry per edge
    std::vector<uint32_t> idom;               ///< `none` for unreachable blocks

    bool dominates(uint32_t a, uint32_t b) const {
        for (;;) {
            if (a == b)
                return true;
            if (b == 0 || idom[b] == none)
                return false;
            b = idom[b];
        }
    }
};

// Reverse postorder, predecessors, and immediate dominators (Cooper,
// Harvey and Kennedy, "A Simple, Fast Dominance Algorithm").
Analysis analyze(const Function& fn) {
    const auto n = static_cast<uint32_t>(fn.blocks.size());
    Analysis a;
    a.preds.resize(n);
    for (uint32_t b = 0; b < n; ++b)
        for (uint32_t s : successors(fn.blocks[b].term))
            a.preds[s].push_back(b);

    std::vector<bool> seen(n, false);
    std::vector<std::pair<uint32_t, size_t>> stack{{0, 0}};
    seen[0] = true;
    std::vector<uint32_t> post;
    while (!stack.empty()) {
        auto& [b, k] = stack.back();
        const auto succ = successors(fn.blocks[b].term);
        if (k < succ.size()) {
            const uint32_t s = succ[k++];
            if (!seen[s]) {
                seen[s] = true;
                stack.emplace_back(s, 0);
            }
        } else {
            post.push_back(b);
            stack.pop_back();
        }
    }
    a.rpo.assign(post.rbegin(), post.rend());

    std::vector<uint32_t> order(n, none);
    for (uint32_t i = 0; i < a.rpo.size(); ++i)
        order[a.rpo[i]] = i;
    a.idom.assign(n, none);
    a.idom[0] = 0;
    auto intersect = [&](uint32_t x, uint32_t y) {
        while (x != y) {
            while (order[x] > order[y])
                x = a.idom[x];
            while (order[y] > order[x])
                y = a.idom[y];
        }
        return x;
    };
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b : a.rpo) {
            if (b == 0)
                continue;
            uint32_t d = none;
            for (uint32_t p : a.preds[b]) {
                if (a.idom[p] == none)
                    continue;
                d = d == none ? p : intersect(p, d);
            }
            if (d != a.idom[b]) {
                a.idom[b] = d;
                changed = true;
            }
        }
    }
    return a;
}

uint32_t new_block(Function& fn, uint32_t target) {
    Block b;
    b.term = {Term::Branch, 0, target, 0};
    fn.blocks.push_back(std::move(b));
    return static_cast<uint32_t>(fn.blocks.size() - 1);
}

// A block that branches back to two loop headers (the inner loop's and the
// outer's) gets a latch block of its own for the outer loop.
bool split_shared_latches(Function& fn, const Analysis& a) {
    bool changed = false;
    for (uint32_t u : a.rpo) {
        const Term term = fn.blocks[u].term;
        if (term.kind != Term::CondBranch || term.t == term.f || !a.dominates(term.t, u) ||
            !a.dominates(term.f, u))
            continue;
        // Both dominate u, so one dominates the other: that one is the outer header.
        const bool outer_is_t = a.dominates(term.t, term.f);
        const uint32_t outer = outer_is_t ? term.t : term.f;
        const uint32_t latch = new_block(fn, outer);
        for (Phi& p : fn.blocks[outer].phis)
            for (Incoming& x : p.incoming)
                if (x.block == u)
                    x.block = latch;
        (outer_is_t ? fn.blocks[u].term.t : fn.blocks[u].term.f) = latch;
        changed = true;
    }
    return changed;
}

// A loop header reached by two or more back edges gets one latch block
// they all go through, as LLVM's loop-simplify gives DXC's loops.
bool unify_latches(Function& fn, const Analysis& a, const std::function<Value()>& new_value) {
    bool changed = false;
    for (uint32_t h : a.rpo) {
        std::vector<uint32_t> back;
        for (uint32_t u : a.preds[h])
            if (a.dominates(h, u))
                back.push_back(u);
        std::sort(back.begin(), back.end());
        back.erase(std::unique(back.begin(), back.end()), back.end());
        if (back.size() < 2)
            continue;
        const uint32_t latch = new_block(fn, h);
        const auto from_back = [&](const Incoming& x) {
            return std::binary_search(back.begin(), back.end(), x.block);
        };
        // Index, not reference: adding a phi to the latch may move blocks.
        for (size_t i = 0; i < fn.blocks[h].phis.size(); ++i) {
            std::vector<Incoming> round, kept;
            for (const Incoming& x : fn.blocks[h].phis[i].incoming)
                (from_back(x) ? round : kept).push_back(x);
            if (round.empty())
                continue;
            Value v = round.front().value;
            const bool same = std::all_of(round.begin(), round.end(),
                                          [&](const Incoming& x) { return x.value == v; });
            if (!same) {
                Phi q{new_value(), fn.blocks[h].phis[i].type, std::move(round)};
                v = q.id;
                fn.blocks[latch].phis.push_back(std::move(q));
            }
            kept.push_back({v, latch});
            fn.blocks[h].phis[i].incoming = std::move(kept);
        }
        for (uint32_t u : back) {
            Term& t = fn.blocks[u].term;
            if (t.kind != Term::Return && t.t == h)
                t.t = latch;
            if (t.kind == Term::CondBranch && t.f == h)
                t.f = latch;
        }
        changed = true;
    }
    return changed;
}

} // namespace

LatchShapes latch_shapes(const Function& fn) {
    const Analysis a = analyze(fn);
    LatchShapes s;
    std::vector<std::vector<uint32_t>> back(fn.blocks.size());
    for (uint32_t u : a.rpo) {
        const Term& t = fn.blocks[u].term;
        if (t.kind == Term::CondBranch && t.t != t.f && a.dominates(t.t, u) && a.dominates(t.f, u))
            s.shared_latch = true;
        for (uint32_t h : successors(t))
            if (a.dominates(h, u))
                back[h].push_back(u);
    }
    for (auto& b : back) {
        std::sort(b.begin(), b.end());
        if (std::unique(b.begin(), b.end()) - b.begin() >= 2)
            s.multi_back_edge_header = true;
    }
    return s;
}

bool single_latches(Function& fn, const std::function<Value()>& new_value) {
    if (fn.blocks.empty())
        return false;
    const bool split = split_shared_latches(fn, analyze(fn));
    const bool unified = unify_latches(fn, analyze(fn), new_value);
    return split || unified;
}

} // namespace larpvk::cfg
