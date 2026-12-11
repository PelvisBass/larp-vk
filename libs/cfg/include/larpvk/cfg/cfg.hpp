// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A function's control-flow graph as a shader emitter hands it to the
// structurizer: blocks, the phis at their heads, and one terminator each.
// Operations inside blocks are the emitter's business and do not appear:
// nothing here moves or rewrites them.

#include <cstdint>
#include <functional>
#include <vector>

namespace larpvk::cfg {

using Value = uint32_t;

struct Incoming {
    Value value;
    uint32_t block; ///< the predecessor the value comes from
};

struct Phi {
    Value id;
    uint32_t type;
    std::vector<Incoming> incoming;
};

/// The emitter's terminators: return, branch, conditional branch (the
/// fork's `Term` has no others).
struct Term {
    enum Kind : uint8_t { Return, Branch, CondBranch } kind = Return;
    Value cond = 0;   ///< CondBranch only
    uint32_t t = 0;   ///< Branch target, or CondBranch's target when true
    uint32_t f = 0;   ///< CondBranch's target when false
};

struct Block {
    std::vector<Phi> phis;
    Term term;
};

/// Block 0 is the entry.
struct Function {
    std::vector<Block> blocks;
};

/// The two loop shapes `single_latches` removes.
struct LatchShapes {
    /// A block whose two targets are both loop headers that dominate it
    /// ("continue the outer loop" from inside the inner one).
    bool shared_latch = false;
    /// A loop header with two or more back edges ("continue" from two places).
    bool multi_back_edge_header = false;
};

LatchShapes latch_shapes(const Function& fn);

/// Gives every loop one latch and changes nothing else: no value is
/// rerouted or left undefined. New blocks are appended; each holds only
/// phis and a branch. `new_value` gives the id of each phi it adds.
/// Returns whether the function changed.
bool single_latches(Function& fn, const std::function<Value()>& new_value);

} // namespace larpvk::cfg
