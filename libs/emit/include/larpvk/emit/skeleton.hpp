// SPDX-License-Identifier: MIT
//
// Programs in the fork's skeleton text, the form its emitter's module is
// written in by the game probe (tools/game-probe, LARPVK_SKELETON_DUMP):
// types, constants, globals, blocks, phis, operations and their operands.
// lower_skeleton rebuilds the program in a Builder and lowers it. This is
// the W5 adapter's path from the fork into the builder (docs/plan.md W5):
// the fork writes the line it already can, the builder reads it. The
// replay (tools/skeleton-replay) runs every program of the game through
// the same code.
//
// The signature line (LARPVK_SIG_DUMP) gives the stage, the input and
// output signatures, the thread group and a mesh program's limits:
//   [<hash> ]<kind> | <inputs> | <outputs> | <prims> | t<x>,<y>,<z> m<v>,<p>,<topology> f<flags>
// with elements name:index:kind:comp:interp:row:col:cols (S8). Without
// one a program is compute with 64 threads.

#pragma once

#include "larpvk/emit/builder.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace larpvk::emit {

struct SkeletonProgram {
    // From the signature line (S8); compute without one.
    Stage stage = Stage::Compute;
    uint32_t threads[3] = {64, 1, 1};
    uint32_t max_vertices = 0, max_primitives = 0;
    uint64_t shader_flags = 0; // the fork's ShaderFlags

    std::vector<Builder::SigElement> sig_in, sig_out;
    // From the skeleton line.
    std::vector<std::string> types;
    std::vector<std::string> globals;
    std::vector<std::string> consts;
    struct Inst {
        uint32_t id, ty;
        char op;
        std::string code; // after the op letter, before ':'
        std::string args; // after ':'
    };
    struct Block {
        std::vector<Inst> insts;
        std::string term;
    };
    std::vector<Block> blocks;
};

/// Parses a skeleton line into `p` (its types, constants, globals, blocks).
bool parse_skeleton(const std::string& line, SkeletonProgram& p, std::string& error);
/// Parses a signature line into `p` (stage, signatures, threads, mesh limits).
/// The leading hash, if any, is skipped. A compute or unknown kind leaves
/// the stage compute.
bool parse_signature(const std::string& line, SkeletonProgram& p, std::string& error);
/// FNV-1a of a skeleton line, as the probe tags signature lines with it.
uint64_t skeleton_hash(std::string_view line);

/// What lower_skeleton did.
struct SkeletonStats {
    size_t ops = 0;         ///< dx.op calls lowered to SPIR-V
    size_t handle_ops = 0;  ///< handle creations (lower to nothing)
    size_t opaque = 0;      ///< dx.op calls with no form yet (opaque)
};
struct SkeletonHooks {
    /// A dx.op call the builder has no form for, before it becomes opaque.
    std::function<void(uint32_t opcode, const Builder& b, Type result, const std::vector<Value>& args)> refused;
};

/// Rebuilds `p` in a Builder and lowers it. Throws std::exception on a
/// malformed program; a program the builder cannot lower comes back with
/// `ok` false and `error` set.
Builder::Result lower_skeleton(const SkeletonProgram& p, SkeletonStats* stats = nullptr, const SkeletonHooks& hooks = {});

/// Helpers the skeleton format uses.
std::vector<std::string> skeleton_split(const std::string& s, char c);

} // namespace larpvk::emit
