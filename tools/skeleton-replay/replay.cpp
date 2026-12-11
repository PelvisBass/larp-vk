// Replays real programs through larpvk::emit::Builder: the larp-vk probe of
// the fork's translator (tools/game-probe, LARPVK_SKELETON_DUMP) writes each
// emitted program's structure on one line (types, constants, globals,
// blocks, phis, operations and their operands; shader-model calls only as
// their opcode and result type). This tool rebuilds every distinct program
// with the builder (shader-model calls through `dx_op` where it has a form,
// otherwise `opaque`), lowers it, and writes
// the SPIR-V for spirv-val. It shows that real control flow, phis,
// arithmetic, workgroup memory and atomics go through the builder, the op
// table and the structurizer as valid SPIR-V; it does not show what the
// shader-model operations do (their SPIR-V forms are the next step).
//
// The dump is game shader structure: it stays outside the repository, and
// only counts from this tool are recorded.
//
//   larpvk_skeleton_replay <skeleton dump> <out dir> [max programs] [first]
//
// REPLAY_OPAQUE=<file>: also write the dx.op calls left opaque, by opcode
// and types (calls, programs). REPLAY_PROVENANCE=<file>: parse only, and
// write where each resource access's handle comes from (S1 §3.2).
//
// Written for larp-vk.
#include "larpvk/emit/builder.hpp"
#include "larpvk/emit/skeleton.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <string>
#include <unordered_set>
#include <vector>

using larpvk::emit::Builder;
using larpvk::emit::Stage;
using larpvk::emit::Type;
using larpvk::emit::Value;
using larpvk::emit::SkeletonProgram;
using larpvk::emit::skeleton_split;

namespace {

// REPLAY_PROVENANCE=<file>: parse only, and count, for every call that
// takes a resource handle, where its handle comes from (through
// annotateHandle): createHandleFromBinding with its class, register and
// space, or createHandleFromHeap with the resource kind and whether its
// slot index comes from a rawBufferLoad (the fork's memory copies); and
// whether a phi or select carries a handle.
struct Provenance {
    std::map<std::string, std::pair<size_t, size_t>> by_origin; // calls, programs
    std::set<std::string> here;
    void count(const std::string& k) {
        ++by_origin[k].first;
        if (here.insert(k).second) ++by_origin[k].second;
    }
    void program(const SkeletonProgram& p) {
        here.clear();
        std::map<uint32_t, const SkeletonProgram::Inst*> def;
        for (const auto& b : p.blocks)
            for (const auto& in : b.insts) def[in.id] = &in;
        auto args = [](const SkeletonProgram::Inst& in) { return in.args.empty() ? std::vector<std::string>{} : skeleton_split(in.args, ','); };
        auto opcode = [](const SkeletonProgram::Inst& in) -> int {
            return in.op == 'D' ? int(std::stoul(skeleton_split(in.code, '.')[0])) : -1;
        };
        auto inst_of = [&](const std::string& v) -> const SkeletonProgram::Inst* {
            if (v.size() < 2 || v[0] != 'i') return nullptr;
            auto it = def.find(uint32_t(std::stoul(v.substr(1))));
            return it == def.end() ? nullptr : it->second;
        };
        // Constant integer value, or "?" (aggregate members by index).
        std::function<std::string(const std::string&, int)> cval = [&](const std::string& v, int member) -> std::string {
            if (v.size() < 2 || v[0] != 'c') return "?";
            const std::string& c = p.consts.at(std::stoul(v.substr(1)));
            const size_t colon = c.find(':');
            const char k = c[colon + 1];
            const std::string rest = c.substr(colon + 2);
            if (k == 'I') return member < 0 ? rest : "?";
            if (k == 'A' && member >= 0) {
                const auto m = skeleton_split(rest, '.');
                return size_t(member) < m.size() ? cval("c" + m[size_t(member)], -1) : "?";
            }
            return "?";
        };
        // Whether `v` depends (through arithmetic, casts, extracts) on a
        // rawBufferLoad, within a few steps.
        std::function<bool(const std::string&, int)> from_load = [&](const std::string& v, int depth) -> bool {
            const SkeletonProgram::Inst* in = inst_of(v);
            if (!in || depth > 6) return false;
            if (opcode(*in) == 139) return true;
            if (in->op != 'B' && in->op != 'K' && in->op != 'X') return false;
            for (const auto& a : args(*in))
                if (from_load(a, depth + 1)) return true;
            return false;
        };
        std::function<std::string(const std::string&, int)> origin = [&](const std::string& v, int depth) -> std::string {
            const SkeletonProgram::Inst* in = inst_of(v);
            if (!in) return v.empty() ? "none" : (v[0] == 'c' ? "constant" : "other");
            if (depth > 8) return "deep";
            if (in->op == 'H') return "phi";
            if (in->op == 'S') return "select";
            const auto a = args(*in);
            switch (opcode(*in)) {
            case 216: {
                const std::string o = origin(a.at(0), depth + 1);
                // annotateHandle props: dword 0, kind in bits 0-7, UAV bit 12.
                const std::string d0 = a.size() > 1 ? cval(a[1], 0) : "?";
                std::string kind = "?";
                if (d0 != "?") {
                    const long x = std::stol(d0);
                    kind = "kind" + std::to_string(x & 0xff) + ((x >> 12) & 1 ? ".uav" : "");
                }
                return o + " " + kind;
            }
            case 217:
                return "binding class" + cval(a.at(0), 3) + " reg" + cval(a.at(0), 0) + " space" + cval(a.at(0), 2);
            case 218:
                return std::string("heap") + (from_load(a.at(0), 0) ? " slot-from-load" : "");
            default: return "op" + std::to_string(opcode(*in)) + in->op;
            }
        };
        static const std::set<int> users = {59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 72, 73, 78, 79, 81, 139, 140};
        for (const auto& b : p.blocks)
            for (const auto& in : b.insts) {
                const int o = opcode(in);
                if (users.count(o)) count(std::to_string(o) + " <- " + origin(args(in).at(0), 0));
                if ((in.op == 'H' || in.op == 'S') && p.types.at(in.ty).rfind("s", 0) == 0) {
                    for (const auto& a : args(in))
                        if (const SkeletonProgram::Inst* src = inst_of(a); src && (opcode(*src) >= 216 && opcode(*src) <= 218))
                            count(std::string("handle through ") + (in.op == 'H' ? "phi" : "select"));
                }
            }
    }
};

static size_t math_ops = 0, handle_ops = 0;
static std::map<std::string, size_t> refused; // raw accesses dx_op refused, by handle origin
// dx.op calls left opaque, by "opcode result<-args" type signature: calls,
// and programs they appear in.
static std::map<std::string, std::pair<size_t, size_t>> opaque_ops;
static std::set<std::string> opaque_here;

// Why a call was refused and its shape, for the report (REPLAY_OPAQUE).
void refused_call(uint32_t opcode, const Builder& b, Type t, const std::vector<Value>& args) {

        if ((opcode == 62 || opcode == 63 || opcode == 65 || opcode == 72 || opcode == 73 || opcode == 78 ||
             opcode == 79 || opcode == 59 || opcode == 179) && args.size() >= 2) {
            // Why a sample is refused: where the texture and
            // sampler come from, and the offsets.
            auto origin = [&](Value h) -> std::string {
                if (h.kind != Value::Inst) return "const";
                const auto* x = &b.insts().at(h.index);
                if (x->op == Builder::Op::DxOp && x->code == 216 && x->operands[0].kind == Value::Inst) {
                    const auto v = b.heap_view_of(h);
                    if (v) return std::string(v->sampler ? "heap-sampler" : "heap") + " kind" + std::to_string(v->kind) +
                                  " ct" + std::to_string(v->props1 & 0xff) + (v->uav ? " uav" : "");
                    x = &b.insts().at(x->operands[0].index);
                }
                if (x->op == Builder::Op::DxOp) return "dx" + std::to_string(x->code);
                return x->op == Builder::Op::Opaque ? "opaque" : "op" + std::to_string(int(x->op));
            };
            std::string why = "t=" + origin(args[0]);
            if (b.root_view_of(args[0])) why += " root-view";
            if (opcode == 179) {
                why = "as=" + origin(args[1]) + (b.root_view_of(args[1]) ? " root-view" : "");
                if (args[1].kind == Value::Inst) {
                    const auto& h = b.insts().at(args[1].index);
                    if (h.op == Builder::Op::DxOp && h.code == 216 && h.operands.size() > 1 && h.operands[0].kind == Value::Inst) {
                        const auto& c = b.insts().at(h.operands[0].index);
                        why += " from dx" + std::to_string(c.code);
                        if (h.operands[1].kind == Value::Const) {
                            const auto& pc = b.constants().at(h.operands[1].index);
                            if (pc.kind == Builder::Constant::Aggregate)
                                for (const auto& m : pc.members)
                                    why += " p" + std::to_string(b.constants().at(m.index).value);
                        }
                    }
                }
            } else
            if (opcode == 78 || opcode == 79) {
                if (opcode == 78 && args[1].kind == Value::Const)
                    why += " op" + std::to_string(b.constants().at(args[1].index).value);
                why += " " + std::to_string(b.types().at(t.index).bits) + "-bit";
                for (size_t q = opcode == 78 ? 3 : 2; q < (opcode == 78 ? 5u : 4u) && q < args.size(); ++q)
                    if (!(args[q].kind == Value::Const && b.constants().at(args[q].index).kind == Builder::Constant::Undef))
                        why += " coord" + std::to_string(q);
            } else if (opcode == 59) {
            } else if (opcode != 72) {
                why += " s=" + origin(args[1]);
                for (size_t q = 6; q < 9 && q < args.size(); ++q)
                    if (args[q].kind != Value::Const) why += " offset-var";
                if (opcode == 63 && args.size() > 15 && args[15].kind != Value::Const) why += " clamp-var";
            }
            ++refused[std::to_string(opcode) + " " + why];
        }
        if ((opcode == 139 || opcode == 140) && !args.empty()) {
            // Why the raw access is refused: its handle's origin.
            std::string why = "other";
            const Value h = args[0];
            if (h.kind == Value::Inst) {
                const auto* in0 = &b.insts().at(h.index);
                std::string props = "";
                if (in0->op == Builder::Op::DxOp && in0->code == 216 && !in0->operands.empty() &&
                    in0->operands[0].kind == Value::Inst) {
                    props = " annotated";
                    in0 = &b.insts().at(in0->operands[0].index);
                }
                if (in0->op == Builder::Op::DxOp) why = "dx" + std::to_string(in0->code) + props;
                else if (in0->op == Builder::Op::Opaque) why = "opaque" + props;
                else why = "op" + std::to_string(int(in0->op)) + props;
                if (in0->op == Builder::Op::DxOp && in0->code == 218) {
                    // Which of heap_raw_slot's conditions fails.
                    const auto& ann = b.insts().at(h.index);
                    if (ann.operands.size() > 1 && ann.operands[1].kind == Value::Const) {
                        const auto& kc = b.constants().at(ann.operands[1].index);
                        why += " props" + std::to_string(int(kc.kind));
                        if (kc.kind == Builder::Constant::Aggregate && !kc.members.empty())
                            why += " kind" + std::to_string(b.constants().at(kc.members[0].index).value & 0xff);
                    } else why += " props-not-constant";
                    const auto& slot_t = b.types().at(b.type_of(in0->operands.at(0)).index);
                    why += " slot" + std::to_string(int(slot_t.kind)) + "." + std::to_string(slot_t.bits);
                    if (in0->operands.size() > 2 && in0->operands[2].kind != Value::Const) why += " sampler-flag-variable";
                    for (size_t q = 1; q < in0->operands.size(); ++q)
                        if (in0->operands[q].kind == Value::Const) {
                            const auto& qc = b.constants().at(in0->operands[q].index);
                            why += " op" + std::to_string(q) + "=k" + std::to_string(int(qc.kind)) + ":" + std::to_string(qc.value);
                        } else why += " op" + std::to_string(q) + "=var";
                }
                if (b.heap_raw_slot(h)) why += " heap-raw";
                if (b.root_view_of(h)) why += " root-view";
            } else {
                why = h.kind == Value::Const ? "constant" : "global";
            }
            ++refused[std::to_string(opcode) + " " + why];
        }
        auto sig = [&](Type ty) {
            const auto& d = b.types().at(ty.index);
            switch (d.kind) {
            case Builder::TypeKind::Void: return std::string("v");
            case Builder::TypeKind::Int: return "i" + std::to_string(d.bits);
            case Builder::TypeKind::Float: return std::string("f32");
            case Builder::TypeKind::Double: return std::string("f64");
            case Builder::TypeKind::Pointer: return std::string("p");
            case Builder::TypeKind::Struct: return "s" + std::to_string(d.members.size());
            case Builder::TypeKind::Array: return std::string("a");
            }
            return std::string("?");
        };
        std::string key = std::to_string(opcode) + " " + sig(t) + " <-";
        for (const Value& v : args) key += " " + sig(b.type_of(v));
        ++opaque_ops[key].first;
        if (opaque_here.insert(key).second) ++opaque_ops[key].second;
    
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: larpvk_skeleton_replay <skeleton dump> <out dir> [max programs] [first]\n");
        return 2;
    }
    const size_t max = argc > 3 ? size_t(std::atol(argv[3])) : size_t(-1);
    const size_t first = argc > 4 ? size_t(std::atol(argv[4])) : 0;
    std::ifstream in(argv[1]);
    if (!in) return 1;
    std::unordered_set<size_t> seen;
    std::map<std::string, size_t> errors;
    size_t lines = 0, distinct = 0, ok = 0, dropped = 0, latches = 0, words = 0, most_views = 0, most_push = 0;
    const auto t0 = std::chrono::steady_clock::now();
    std::string line;
    if (const char* prov = std::getenv("REPLAY_PROVENANCE")) {
        Provenance pv;
        while (std::getline(in, line)) {
            if (!seen.insert(std::hash<std::string>{}(line)).second) continue;
            SkeletonProgram p;
            std::string error;
            if (larpvk::emit::parse_skeleton(line, p, error)) pv.program(p);
            ++distinct;
        }
        std::FILE* f = std::fopen(prov, "w");
        for (const auto& [k, n] : pv.by_origin) std::fprintf(f, "%s\t%zu\t%zu\n", k.c_str(), n.first, n.second);
        std::fclose(f);
        std::printf("%zu distinct programs, %zu origins\n", distinct, pv.by_origin.size());
        return 0;
    }
    // REPLAY_SIGS=<file>: the probe's signature lines, by skeleton hash.
    std::unordered_map<uint64_t, std::string> sigs;
    if (const char* sp = std::getenv("REPLAY_SIGS")) {
        std::ifstream sf(sp);
        std::string l;
        while (std::getline(sf, l)) {
            const size_t sp1 = l.find(' ');
            if (sp1 != 16) continue; // no hash
            sigs[std::stoull(l.substr(0, 16), nullptr, 16)] = l;
        }
        std::printf("%zu signatures\n", sigs.size());
    }
    size_t no_sig = 0;
    while (std::getline(in, line)) {
        ++lines;
        if (!seen.insert(std::hash<std::string>{}(line)).second) continue;
        const size_t index = distinct++;
        if (index < first) continue;
        if (index - first >= max) break;
        SkeletonProgram p;
        std::string error;
        Builder::Result r;
        bool sig_ok = true;
        if (!sigs.empty()) {
            const auto it = sigs.find(larpvk::emit::skeleton_hash(line));
            if (it == sigs.end()) ++no_sig;
            else if (!larpvk::emit::parse_signature(it->second, p, error)) {
                r.error = "signature: " + error;
                sig_ok = false;
            }
        }
        if (!sig_ok) {
        } else if (!larpvk::emit::parse_skeleton(line, p, error)) {
            r.error = "parse: " + error;
        } else {
            try {
                opaque_here.clear();
                larpvk::emit::SkeletonStats stats;
                larpvk::emit::SkeletonHooks hooks;
                hooks.refused = refused_call;
                r = larpvk::emit::lower_skeleton(p, &stats, hooks);
                math_ops += stats.ops;
                handle_ops += stats.handle_ops;
            } catch (const std::exception& e) {
                r.error = std::string("replay: ") + e.what();
            }
        }
        if (!r.ok) {
            if (errors[r.error]++ < 2) std::printf("program %zu: %s\n", index, r.error.c_str());
            continue;
        }
        ++ok;
        dropped += r.blocks_dropped ? 1 : 0;
        latches += r.latch_blocks_added ? 1 : 0;
        words += r.spirv.size();
        most_views = std::max(most_views, r.root_views.size());
        {
            uint32_t end = r.user_data_bytes;
            for (const auto& v : r.root_views) end = std::max(end, v.push_offset + 8);
            most_push = std::max(most_push, size_t(end));
        }
        const std::string path = std::string(argv[2]) + "/p" + std::to_string(index) + ".spv";
        std::FILE* f = std::fopen(path.c_str(), "wb");
        if (f) {
            std::fwrite(r.spirv.data(), 4, r.spirv.size(), f);
            std::fclose(f);
        }
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const size_t tried = distinct > first ? std::min(distinct - first, max) : 0;
    std::printf("%zu lines, %zu distinct programs; %zu tried, %zu lowered (%zu with unreachable blocks dropped, %zu "
                "given latch blocks), %zu words, %.1f s\n",
                lines, distinct, tried, ok, dropped, latches, words, secs);
    std::printf("dx.op calls lowered through dx_op: %zu operations, plus %zu handle creations (lowered to nothing)\n",
                math_ops, handle_ops);
    if (!sigs.empty()) std::printf("programs without a signature: %zu\n", no_sig);
    std::printf("push data: at most %zu root views, %zu bytes\n", most_views, most_push);
    for (const auto& [k, c] : refused) std::printf("  refused: %s: %zu\n", k.c_str(), c);
    if (const char* hist = std::getenv("REPLAY_OPAQUE")) {
        // dx.op calls still opaque: opcode, types, calls, programs.
        std::FILE* f = std::fopen(hist, "w");
        for (const auto& [k, n] : opaque_ops) std::fprintf(f, "%s\t%zu\t%zu\n", k.c_str(), n.first, n.second);
        std::fclose(f);
    }
    for (const auto& [e, c] : errors) std::printf("  %6zu  %s\n", c, e.c_str());
    return ok == tried ? 0 : 1;
}
