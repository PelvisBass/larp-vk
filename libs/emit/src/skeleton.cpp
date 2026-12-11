// SPDX-License-Identifier: MIT
//
// The skeleton text (skeleton.hpp) back into a Builder. Derived from the
// skeleton writer in the game probe's patch of larp
// crates/larp-shader/src/emit/bitcode.rs @ 9135afc (tools/game-probe).

#include "larpvk/emit/skeleton.hpp"

#include <cstdio>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>

namespace larpvk::emit {

std::vector<std::string> skeleton_split(const std::string& s, char c) {
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        const size_t p = s.find(c, start);
        out.push_back(s.substr(start, p - start));
        if (p == std::string::npos) return out;
        start = p + 1;
    }
}


bool parse_skeleton(const std::string& line, SkeletonProgram& p, std::string& error) {
    std::istringstream is(line);
    std::string tok;
    is >> tok; // stage kind
    auto count = [&](char c) -> long {
        if (!(is >> tok) || tok.empty() || tok[0] != c) return -1;
        return std::atol(tok.c_str() + 1);
    };
    long n = count('T');
    if (n < 0) { error = "no types"; return false; }
    p.types.resize(size_t(n));
    for (auto& t : p.types) is >> t;
    if ((n = count('G')) < 0) { error = "no globals"; return false; }
    p.globals.resize(size_t(n));
    for (auto& g : p.globals) is >> g;
    if ((n = count('C')) < 0) { error = "no constants"; return false; }
    p.consts.resize(size_t(n));
    for (auto& c : p.consts) is >> c;
    if ((n = count('N')) < 0) { error = "no functions"; return false; }
    for (long i = 0; i < n; ++i) is >> tok;
    if ((n = count('B')) < 0) { error = "no blocks"; return false; }
    p.blocks.resize(size_t(n));
    for (auto& b : p.blocks) {
        is >> tok;
        if (tok != "{") { error = "bad block"; return false; }
        for (;;) {
            is >> tok;
            if (tok == "}") break;
            const size_t eq = tok.find('=');
            if (eq == std::string::npos) { b.term = tok; continue; }
            SkeletonProgram::Inst in;
            in.id = uint32_t(std::stoul(tok.substr(0, eq)));
            const size_t c1 = tok.find(':', eq);
            in.ty = uint32_t(std::stoul(tok.substr(eq + 1, c1 - eq - 1)));
            const size_t c2 = tok.find(':', c1 + 1);
            in.op = tok[c1 + 1];
            in.code = tok.substr(c1 + 2, c2 - c1 - 2);
            in.args = c2 == std::string::npos ? "" : tok.substr(c2 + 1);
            b.insts.push_back(std::move(in));
        }
    }
    return true;
}


uint64_t skeleton_hash(std::string_view line) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const char c : line) h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
    return h;
}

namespace {

std::vector<Builder::SigElement> sig_elements(const std::string& field) {
    std::vector<Builder::SigElement> v;
    std::istringstream is(field);
    std::string tok;
    while (is >> tok) {
        std::vector<std::string> f;
        size_t end = tok.size();
        for (int k = 0; k < 7; ++k) {
            const size_t c = tok.rfind(':', end - 1);
            if (c == std::string::npos) throw std::runtime_error("a signature element with too few fields");
            f.insert(f.begin(), tok.substr(c + 1, end - c - 1));
            end = c;
        }
        Builder::SigElement e;
        e.name = tok.substr(0, end);
        e.index = uint32_t(std::stoul(f[0]));
        e.kind = uint32_t(std::stoul(f[1]));
        e.comp = uint32_t(std::stoul(f[2]));
        e.interp = uint32_t(std::stoul(f[3]));
        e.row = int32_t(std::stol(f[4]));
        e.col = uint32_t(std::stoul(f[5]));
        e.cols = uint32_t(std::stoul(f[6]));
        v.push_back(std::move(e));
    }
    return v;
}

struct Replay {
    const SkeletonProgram& p;
    const SkeletonHooks& hooks;
    SkeletonStats& stats;
    Builder b;
    std::vector<Type> types;
    std::vector<int8_t> type_done;
    std::vector<Value> consts;
    std::vector<int8_t> const_done;
    std::vector<Value> globals;
    std::map<uint32_t, Value> insts;

    Replay(const SkeletonProgram& prog, const SkeletonHooks& h, SkeletonStats& s) : p(prog), hooks(h), stats(s) {}

    Type type(uint32_t i) {
        if (type_done.at(i)) return types[i];
        const std::string& d = p.types[i];
        Type t{};
        switch (d[0]) {
        case 'v': t = b.void_type(); break;
        case 'i': t = b.int_type(uint32_t(std::stoul(d.substr(1)))); break;
        case 'f': t = b.float_type(); break;
        case 'd': t = b.double_type(); break;
        case 'p': {
            const auto parts = skeleton_split(d.substr(1), '.');
            t = b.pointer_type(type(uint32_t(std::stoul(parts[0]))), uint32_t(std::stoul(parts[1])));
            break;
        }
        case 's': {
            std::vector<Type> m;
            if (d.size() > 1)
                for (const auto& x : skeleton_split(d.substr(1), '.')) m.push_back(type(uint32_t(std::stoul(x))));
            t = b.struct_type(m);
            break;
        }
        case 'a': {
            const auto parts = skeleton_split(d.substr(1), '.');
            t = b.array_type(uint32_t(std::stoul(parts[0])), type(uint32_t(std::stoul(parts[1]))));
            break;
        }
        default: t = b.void_type(); break; // function types
        }
        types[i] = t;
        type_done[i] = 1;
        return t;
    }
    Value constant(uint32_t i) {
        if (const_done.at(i)) return consts[i];
        const std::string& c = p.consts[i];
        const size_t colon = c.find(':');
        const Type t = type(uint32_t(std::stoul(c.substr(0, colon))));
        const char k = c[colon + 1];
        const std::string rest = c.substr(colon + 2);
        Value v{};
        if (k == 'I') v = b.const_int(t, std::stoll(rest));
        else if (k == 'F') v = b.const_float_bits(t, std::stoull(rest, nullptr, 16));
        else if (k == 'U') v = b.undef(t);
        else {
            std::vector<Value> m;
            if (!rest.empty())
                for (const auto& x : skeleton_split(rest, '.')) m.push_back(constant(uint32_t(std::stoul(x))));
            v = b.const_aggregate(t, m);
        }
        consts[i] = v;
        const_done[i] = 1;
        return v;
    }
    Value value(const std::string& s) {
        const uint32_t n = uint32_t(std::stoul(s.substr(1)));
        switch (s[0]) {
        case 'c': return constant(n);
        case 'g': return globals.at(n);
        case 'i': {
            auto it = insts.find(n);
            if (it == insts.end()) throw std::runtime_error("operand i" + std::to_string(n) + " not yet defined");
            return it->second;
        }
        default: throw std::runtime_error("a function used as a value");
        }
    }

    Builder::Result run() {
        if (p.stage != Stage::Compute) b.set_signature(p.stage, p.sig_in, p.sig_out);
        if (p.stage == Stage::Mesh) b.set_mesh(p.max_vertices, p.max_primitives);
        b.set_threads(p.threads[0], p.threads[1], p.threads[2]);
        b.set_shader_flags(p.shader_flags);
        types.resize(p.types.size());
        type_done.assign(p.types.size(), 0);
        consts.resize(p.consts.size());
        const_done.assign(p.consts.size(), 0);
        for (const auto& g : p.globals) {
            const auto parts = skeleton_split(g, '.');
            const long init = std::stol(parts[2]);
            std::optional<Value> iv;
            if (init >= 0) iv = constant(uint32_t(init));
            globals.push_back(b.global(type(uint32_t(std::stoul(parts[0]))), uint32_t(std::stoul(parts[1])), iv));
        }
        const size_t nb = p.blocks.size();
        for (size_t i = 0; i < nb; ++i) b.block();
        // Phis first, everywhere: their incoming values may come later.
        for (size_t i = 0; i < nb; ++i)
            for (const auto& in : p.blocks[i].insts)
                if (in.op == 'H') insts[in.id] = b.phi(uint32_t(i), type(in.ty));
        // Bodies in reverse postorder of the fork's graph.
        auto succs = [&](size_t i) {
            const std::string& t = p.blocks[i].term;
            std::vector<uint32_t> s;
            if (t[0] == 'b') s.push_back(uint32_t(std::stoul(t.substr(1))));
            if (t[0] == 'c') {
                const auto parts = skeleton_split(t.substr(1), '.');
                s.push_back(uint32_t(std::stoul(parts[1])));
                s.push_back(uint32_t(std::stoul(parts[2])));
            }
            return s;
        };
        std::vector<uint8_t> seen(nb, 0);
        std::vector<uint32_t> post;
        std::vector<std::pair<uint32_t, size_t>> st{{0, 0}};
        seen[0] = 1;
        while (!st.empty()) {
            auto& [blk, k] = st.back();
            const auto s = succs(blk);
            if (k < s.size()) {
                const uint32_t nx = s[k++];
                if (!seen[nx]) { seen[nx] = 1; st.push_back({nx, 0}); }
            } else {
                post.push_back(blk);
                st.pop_back();
            }
        }
        for (auto it = post.rbegin(); it != post.rend(); ++it) {
            const uint32_t blk = *it;
            for (const auto& in : p.blocks[blk].insts) {
                if (in.op == 'H') continue;
                const auto a = in.args.empty() ? std::vector<std::string>{} : skeleton_split(in.args, ',');
                const Type t = type(in.ty);
                Value r{};
                switch (in.op) {
                case 'B': r = b.bin(blk, uint32_t(std::stoul(in.code)), value(a[0]), value(a[1])); break;
                case 'K': r = b.cast(blk, uint32_t(std::stoul(in.code)), t, value(a[0])); break;
                case 'P': r = b.cmp(blk, uint32_t(std::stoul(in.code)), value(a[0]), value(a[1])); break;
                case 'S': r = b.select(blk, value(a[0]), value(a[1]), value(a[2])); break;
                case 'X': r = b.extract(blk, value(a[0]), uint32_t(std::stoul(in.code))); break;
                case 'E': {
                    std::vector<Value> idx;
                    for (size_t k = 1; k < a.size(); ++k) idx.push_back(value(a[k]));
                    r = b.gep(blk, t, value(a[0]), idx);
                    break;
                }
                case 'R': r = b.load(blk, t, value(a[0])); break;
                case 'W': b.store(blk, value(a[0]), value(a[1])); break;
                case 'A': r = b.atomic_rmw(blk, uint32_t(std::stoul(in.code)), value(a[0]), value(a[1])); break;
                case 'Q': r = b.cmpxchg(blk, t, value(a[0]), value(a[1]), value(a[2])); break;
                case 'D': {
                    // Operations with a SPIR-V form go through dx_op (for
                    // the types it has an exact form for); the rest opaque.
                    const uint32_t opcode = uint32_t(std::stoul(skeleton_split(in.code, '.')[0]));
                    std::vector<Value> args;
                    for (const auto& x : a) {
                        if (x.empty() || x[0] == 'f') continue;
                        args.push_back(value(x));
                    }
                    if (b.dx_op_accepts(opcode, t, args)) {
                        r = b.dx_op(blk, opcode, t, args);
                        // Handle creation lowers to nothing: counted apart.
                        if (opcode >= 216 && opcode <= 218) ++stats.handle_ops;
                        else ++stats.ops;
                    } else {
                        if (hooks.refused) hooks.refused(opcode, b, t, args);
                        r = b.opaque(blk, t, args);
                        ++stats.opaque;
                    }
                    break;
                }
                case 'L': {
                    std::vector<Value> uses;
                    for (const auto& x : a)
                        if (!x.empty() && x[0] != 'f') uses.push_back(value(x));
                    r = b.opaque(blk, t, uses);
                    break;
                }
                default: throw std::runtime_error(std::string("unknown operation ") + in.op);
                }
                insts[in.id] = r;
            }
            const std::string& tm = p.blocks[blk].term;
            if (tm == "r") b.ret(blk);
            else if (tm[0] == 'b') b.br(blk, uint32_t(std::stoul(tm.substr(1))));
            else {
                const auto parts = skeleton_split(tm.substr(1), '.');
                b.cond_br(blk, value(parts[0]), uint32_t(std::stoul(parts[1])), uint32_t(std::stoul(parts[2])));
            }
        }
        // Incoming values of the phis.
        for (size_t i = 0; i < nb; ++i)
            for (const auto& in : p.blocks[i].insts) {
                if (in.op != 'H' || in.args.empty()) continue;
                for (const auto& x : skeleton_split(in.args, ',')) {
                    const size_t at = x.find('@');
                    const uint32_t from = uint32_t(std::stoul(x.substr(at + 1)));
                    if (from < nb && !seen[from]) continue; // from an unreachable block
                    b.add_incoming(insts.at(in.id), value(x.substr(0, at)), from);
                }
            }
        return b.finish(p.stage);
    }
};


} // namespace

bool parse_signature(const std::string& line, SkeletonProgram& p, std::string& error) {
    try {
        std::vector<std::string> parts = skeleton_split(line, '|');
        if (parts.size() < 3) { error = "a signature line without inputs and outputs"; return false; }
        std::istringstream head(parts[0]);
        std::vector<std::string> words;
        for (std::string w; head >> w;) words.push_back(w);
        if (words.empty()) { error = "a signature line without a kind"; return false; }
        const uint32_t kind = uint32_t(std::stoul(words.back())); // after the hash, if any
        if (parts.size() > 4) {
            // "t<x>,<y>,<z> m<vertices>,<primitives>,<topology>"
            // and "f<ShaderFlags, hex>", each "-" when absent.
            std::istringstream fs(parts[4]);
            for (std::string tok; fs >> tok;) {
                unsigned tx = 0, ty = 0, tz = 0, mv = 0, mp = 0, topo = 0;
                unsigned long long fl = 0;
                if (tok[0] == 't' && std::sscanf(tok.c_str(), "t%u,%u,%u", &tx, &ty, &tz) == 3) {
                    p.threads[0] = tx;
                    p.threads[1] = ty;
                    p.threads[2] = tz;
                } else if (tok[0] == 'm' && std::sscanf(tok.c_str(), "m%u,%u,%u", &mv, &mp, &topo) == 3) {
                    if (topo != 2) { error = "a mesh program that does not output triangles"; return false; }
                    p.max_vertices = mv;
                    p.max_primitives = mp;
                } else if (tok[0] == 'f' && std::sscanf(tok.c_str(), "f%llx", &fl) == 1) {
                    p.shader_flags = fl;
                }
            }
        }
        // Program kinds: 0 pixel, 1 vertex, 13 mesh, 5 compute (the fork's).
        if (kind == 0 || kind == 1 || kind == 13) {
            if (kind == 13 && !p.max_vertices) { error = "a mesh program without its limits"; return false; }
            p.stage = kind == 0 ? Stage::Pixel : kind == 1 ? Stage::Vertex : Stage::Mesh;
            p.sig_in = sig_elements(parts[1]);
            p.sig_out = sig_elements(parts[2]);
        }
        return true;
    } catch (const std::exception& e) {
        error = std::string("signature: ") + e.what();
        return false;
    }
}

Builder::Result lower_skeleton(const SkeletonProgram& p, SkeletonStats* stats, const SkeletonHooks& hooks) {
    SkeletonStats local;
    Replay rp(p, hooks, stats ? *stats : local);
    return rp.run();
}

} // namespace larpvk::emit
