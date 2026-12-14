// Derived from larp crates/larp-shader/src/emit/bitcode.rs @ 9135afc (the
// builder's shape and its LLVM codes). Written for larp-vk.
#include "larpvk/emit/builder.hpp"

#include "larpvk/cfg/cfg.hpp"
#include "larpvk/spirv/llvm_ops.hpp"

#include "cfg_structurizer.hpp"
#include "node.hpp"
#include "node_pool.hpp"
#include "spirv_module.hpp"
#include "SpvBuilder.h"
#include "GLSL.std.450.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>

namespace larpvk::emit {

using namespace dxil_spv;
namespace ops = larpvk::spirv::llvm;

// ---------------------------------------------------------------- recording

Type Builder::intern(TypeDef d) {
    for (uint32_t i = 0; i < types_.size(); ++i)
        if (types_[i] == d) return Type{i};
    types_.push_back(std::move(d));
    return Type{uint32_t(types_.size() - 1)};
}
Type Builder::void_type() { return intern({TypeKind::Void}); }
Type Builder::int_type(uint32_t bits) { return intern({TypeKind::Int, bits}); }
Type Builder::float_type() { return intern({TypeKind::Float}); }
Type Builder::double_type() { return intern({TypeKind::Double}); }
Type Builder::pointer_type(Type pointee, uint32_t space) { return intern({TypeKind::Pointer, 0, space, 0, {pointee}}); }
Type Builder::struct_type(const std::vector<Type>& members) { return intern({TypeKind::Struct, 0, 0, 0, members}); }
Type Builder::array_type(uint32_t count, Type element) { return intern({TypeKind::Array, 0, 0, count, {element}}); }

Value Builder::const_int(Type t, int64_t v) {
    consts_.push_back({t, Constant::Int, v, {}});
    return {Value::Const, uint32_t(consts_.size() - 1)};
}
Value Builder::const_float_bits(Type t, uint64_t bits) {
    consts_.push_back({t, Constant::FloatBits, int64_t(bits), {}});
    return {Value::Const, uint32_t(consts_.size() - 1)};
}
Value Builder::undef(Type t) {
    consts_.push_back({t, Constant::Undef, 0, {}});
    return {Value::Const, uint32_t(consts_.size() - 1)};
}
Value Builder::const_aggregate(Type t, const std::vector<Value>& members) {
    consts_.push_back({t, Constant::Aggregate, 0, members});
    return {Value::Const, uint32_t(consts_.size() - 1)};
}
Value Builder::global(Type t, uint32_t space, std::optional<Value> init) {
    globals_.push_back({t, space, init});
    return {Value::Global, uint32_t(globals_.size() - 1)};
}
uint32_t Builder::block() {
    blocks_.emplace_back();
    return uint32_t(blocks_.size() - 1);
}
Value Builder::push(uint32_t block, Inst i) {
    const bool is_phi = i.op == Op::Phi;
    insts_.push_back(std::move(i));
    const uint32_t id = uint32_t(insts_.size() - 1);
    (is_phi ? blocks_.at(block).phis : blocks_.at(block).body).push_back(id);
    return {Value::Inst, id};
}
Type Builder::type_of(Value v) const {
    switch (v.kind) {
    case Value::Const: return consts_.at(v.index).type;
    case Value::Inst: return insts_.at(v.index).type;
    case Value::Global: {
        // A global is a pointer to its type; find the pointer type if recorded.
        const GlobalVar& g = globals_.at(v.index);
        for (uint32_t i = 0; i < types_.size(); ++i)
            if (types_[i].kind == TypeKind::Pointer && types_[i].members[0] == g.type && types_[i].space == g.space)
                return Type{i};
        return g.type;
    }
    }
    return {};
}
Value Builder::bin(uint32_t b, uint32_t code, Value x, Value y) { return push(b, {type_of(x), Op::Bin, code, {x, y}, {}}); }
Value Builder::cast(uint32_t b, uint32_t code, Type to, Value a) { return push(b, {to, Op::Cast, code, {a}, {}}); }
Value Builder::cmp(uint32_t b, uint32_t p, Value x, Value y) { return push(b, {int_type(1), Op::Cmp, p, {x, y}, {}}); }
Value Builder::select(uint32_t b, Value c, Value x, Value y) { return push(b, {type_of(x), Op::Select, 0, {c, x, y}, {}}); }
Value Builder::extract(uint32_t b, Value a, uint32_t index) {
    const TypeDef& t = types_.at(type_of(a).index);
    const Type member = t.kind == TypeKind::Array ? t.members.at(0) : t.members.at(index);
    return push(b, {member, Op::Extract, index, {a}, {}});
}
Value Builder::phi(uint32_t b, Type t) { return push(b, {t, Op::Phi, 0, {}, {}}); }
void Builder::add_incoming(Value p, Value v, uint32_t from) {
    Inst& i = insts_.at(p.index);
    i.operands.push_back(v);
    i.incoming_blocks.push_back(from);
}
Value Builder::gep(uint32_t b, Type rp, Value ptr, const std::vector<Value>& idx) {
    std::vector<Value> o{ptr};
    o.insert(o.end(), idx.begin(), idx.end());
    return push(b, {rp, Op::Gep, 0, std::move(o), {}});
}
Value Builder::load(uint32_t b, Type t, Value ptr) { return push(b, {t, Op::Load, 0, {ptr}, {}}); }
void Builder::store(uint32_t b, Value ptr, Value v) { push(b, {void_type(), Op::Store, 0, {ptr, v}, {}}); }
Value Builder::atomic_rmw(uint32_t b, uint32_t code, Value ptr, Value v) {
    return push(b, {type_of(v), Op::AtomicRmw, code, {ptr, v}, {}});
}
Value Builder::cmpxchg(uint32_t b, Type r, Value ptr, Value e, Value d) { return push(b, {r, Op::CmpXchg, 0, {ptr, e, d}, {}}); }
Value Builder::invocation_id(uint32_t b) { return push(b, {int_type(32), Op::InvocationId, 0, {}, {}}); }
Value Builder::push_u64(uint32_t b, uint32_t offset) { return push(b, {int_type(64), Op::PushU64, offset, {}, {}}); }
Value Builder::load_address(uint32_t b, Type t, Value address, uint32_t align) {
    return push(b, {t, Op::LoadAddress, align, {address}, {}});
}
void Builder::store_address(uint32_t b, Value address, Value v, uint32_t align) {
    push(b, {void_type(), Op::StoreAddress, align, {address, v}, {}});
}
bool Builder::supports_dx_op(uint32_t o) {
    return o == 6 || o == 7 || o == 12 || o == 13 || (o >= 21 && o <= 36) || o == 39 || o == 40 || o == 46 ||
           o == 59 || (o >= 93 && o <= 96) || o == 101 || o == 102 || o == 131 || o == 139 || o == 140 ||
           o == 216 || o == 217 || o == 218 || o == 68 || o == 69 || o == 66 || o == 67 || (o >= 110 && o <= 123) ||
           o == 62 || o == 63 || o == 65 || o == 72 || o == 73 || o == 78 || o == 79 || o == 80 || o == 4 || o == 5 ||
           o == 60 || o == 61 || o == 81 || o == 82 || o == 221 || o == 168 || o == 169 || o == 171 || o == 137 ||
           (o >= 178 && o <= 215 && !(o >= 186 && o <= 189) && o != 213);
}

namespace {
// A texture kind's image: dimension, coordinates, arrayed. DXIL kinds: 1
// Texture1D, 2 Texture2D, 4 Texture3D, 6 Texture1DArray, 7 Texture2DArray
// (the multisampled and cube kinds have no textureLoad form here).
struct TexShape {
    spv::Dim dim;
    uint32_t coords; ///< with the array index
    bool arrayed;
    uint32_t offsets; ///< texel offset components (none for cubes)
};
std::optional<TexShape> tex_shape(uint32_t kind) {
    switch (kind) {
    case 1: return TexShape{spv::Dim1D, 1, false, 1};
    case 2: return TexShape{spv::Dim2D, 2, false, 2};
    case 4: return TexShape{spv::Dim3D, 3, false, 3};
    case 5: return TexShape{spv::DimCube, 3, false, 0};
    case 6: return TexShape{spv::Dim1D, 2, true, 1};
    case 7: return TexShape{spv::Dim2D, 3, true, 2};
    case 9: return TexShape{spv::DimCube, 4, true, 0};
    default: return std::nullopt;
    }
}
// The component types with a 32-bit SPIR-V sampled type: I32 4, U32 5,
// F32 9, SNormF32 13, UNormF32 14.
bool sampled_component(uint32_t ct) { return ct == 4 || ct == 5 || ct == 9 || ct == 13 || ct == 14; }
} // namespace

// The root view behind `h`: createHandleFromBinding (through annotateHandle
// or not) of one SRV or UAV register in space 1, as the fork binds its
// root views and its layer tables (t252 lists, t253 shifts, t255 strides,
// title root SRVs/UAVs).
std::optional<Builder::RootView> Builder::root_view_of(Value h) const {
    if (h.kind != Value::Inst) return std::nullopt;
    const Inst* in = &insts_.at(h.index);
    if (in->op == Op::DxOp && in->code == 216 && !in->operands.empty()) {
        if (in->operands[0].kind != Value::Inst) return std::nullopt;
        in = &insts_.at(in->operands[0].index);
    }
    if (in->op != Op::DxOp || in->code != 217 || in->operands.empty()) return std::nullopt;
    const Value bind = in->operands[0];
    if (bind.kind != Value::Const || consts_.at(bind.index).kind != Constant::Aggregate) return std::nullopt;
    const auto& m = consts_.at(bind.index).members;
    if (m.size() != 4) return std::nullopt;
    auto val = [&](Value v) -> int64_t {
        return v.kind == Value::Const && consts_.at(v.index).kind == Constant::Int ? consts_.at(v.index).value : -1;
    };
    // {lower bound, upper bound, space, class}: class 0 SRV, 1 UAV.
    if (val(m[0]) < 0 || val(m[0]) != val(m[1]) || val(m[2]) != 1 || (val(m[3]) != 0 && val(m[3]) != 1))
        return std::nullopt;
    RootView v;
    v.uav = val(m[3]) == 1;
    v.reg = uint32_t(val(m[0]));
    return v;
}

void Builder::set_signature(Stage stage, std::vector<SigElement> inputs, std::vector<SigElement> outputs) {
    sig_stage_ = stage;
    sig_in_ = std::move(inputs);
    sig_out_ = std::move(outputs);
}

void Builder::set_threads(uint32_t x, uint32_t y, uint32_t z) {
    threads_[0] = x;
    threads_[1] = y;
    threads_[2] = z;
}

void Builder::set_mesh(uint32_t max_vertices, uint32_t max_primitives) {
    mesh_vertices_ = max_vertices;
    mesh_primitives_ = max_primitives;
}

std::pair<uint32_t, uint32_t> Builder::clip_place(const std::vector<SigElement>& sig, const SigElement& e) const {
    uint32_t at = 0, total = 0;
    for (const SigElement& o : sig)
        if (o.kind == e.kind) {
            if (o.index < e.index) at += o.cols;
            total += o.cols;
        }
    return {at, total};
}

bool Builder::io_supported(const SigElement& e, bool input) const {
    if (e.cols < 1 || e.col + e.cols > 4) return false;
    if (e.comp != 4 && e.comp != 5 && e.comp != 9) return false;
    const bool pixel = sig_stage_ == Stage::Pixel, vertex = sig_stage_ == Stage::Vertex, mesh = sig_stage_ == Stage::Mesh;
    switch (e.kind) {
    case 0: return (pixel || vertex || (mesh && !input)) && e.row >= 0; // a varying (vertex inputs: attributes)
    case 6:                                                             // clip and cull distances,
    case 7: {                                                           // 8 together at most
        if (!((pixel && input) || ((vertex || mesh) && !input)) || e.comp != 9) return false;
        const auto& sig = input ? sig_in_ : sig_out_;
        SigElement other = e;
        other.kind = e.kind == 6 ? 7 : 6;
        return clip_place(sig, e).second + clip_place(sig, other).second <= 8;
    }
    case 1:
    case 2: return vertex && input;                 // vertex, instance id
    case 3: return (pixel && input) || ((vertex || mesh) && !input);
    case 13: return pixel && input;                 // front face
    case 28: return pixel && input && e.comp == 9 && (e.interp == 2 || e.interp == 4); // barycentrics
    case 16: return pixel && !input && e.row >= 0;  // target n (its row)
    case 17:                                        // depth, and conservative
    case 18:                                        // depth (less-equal,
    case 19: return pixel && !input;                // greater-equal)
    default: return false;
    }
}

bool Builder::relocate(std::vector<uint32_t>& spirv, uint32_t var, uint32_t location, uint32_t component) {
    bool found = false;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t n = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (n == 0) return false;
        if (op == spv::OpDecorate && n == 4 && spirv[i + 1] == var) {
            if (spirv[i + 2] == spv::DecorationLocation) { spirv[i + 3] = location; found = true; }
            if (spirv[i + 2] == spv::DecorationComponent) spirv[i + 3] = component;
        }
        i += n;
    }
    return found;
}

bool Builder::patch_dual_source_blend(std::vector<uint32_t>& spirv) {
    // 1. Collect Output-storage-class OpVariable IDs.
    std::unordered_set<uint32_t> outputs;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t n = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (n == 0) return false;
        if (op == spv::OpVariable && n >= 4 && spirv[i + 3] == spv::StorageClassOutput)
            outputs.insert(spirv[i + 2]);
        i += n;
    }
    // 2. Locate Location 0 and Location 1 decorations on Output variables,
    //    and check if Index decorations are already present (idempotency).
    uint32_t var0 = 0, var1 = 0;
    size_t loc1_pos = 0;
    bool has_idx0 = false, has_idx1 = false;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t n = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (n == 0) return false;
        if (op == spv::OpDecorate && n == 4 && outputs.count(spirv[i + 1])) {
            const uint32_t id = spirv[i + 1], dec = spirv[i + 2], val = spirv[i + 3];
            if (dec == spv::DecorationLocation && val == 0 && !var0) var0 = id;
            else if (dec == spv::DecorationLocation && val == 1 && !var1) { var1 = id; loc1_pos = i; }
            else if (dec == spv::DecorationIndex && val == 0) has_idx0 = true;
            else if (dec == spv::DecorationIndex && val == 1) has_idx1 = true;
        }
        i += n;
    }
    if (has_idx0 && has_idx1) return true; // already patched
    if (!var0 || !var1 || loc1_pos == 0) return false;
    // 3. Move target1 from Location 1 -> Location 0 and append Index 0 / Index 1
    //    inside the Annotations section right after target1's Location decoration.
    spirv[loc1_pos + 3] = 0;
    std::vector<uint32_t> extra;
    const uint32_t dec_op = (4u << 16) | uint32_t(spv::OpDecorate);
    if (!has_idx0) { extra.push_back(dec_op); extra.push_back(var0); extra.push_back(spv::DecorationIndex); extra.push_back(0); }
    if (!has_idx1) { extra.push_back(dec_op); extra.push_back(var1); extra.push_back(spv::DecorationIndex); extra.push_back(1); }
    spirv.insert(spirv.begin() + std::ptrdiff_t(loc1_pos + 4), extra.begin(), extra.end());
    return true;
}

std::optional<uint32_t> Builder::static_sampler_of(Value h) const {
    if (h.kind != Value::Inst) return std::nullopt;
    const Inst& ann = insts_.at(h.index);
    if (ann.op != Op::DxOp || ann.code != 216 || ann.operands.size() != 2 || ann.operands[0].kind != Value::Inst)
        return std::nullopt;
    auto val = [&](Value v) -> int64_t {
        return v.kind == Value::Const && consts_.at(v.index).kind == Constant::Int ? consts_.at(v.index).value : -1;
    };
    const Value props = ann.operands[1];
    if (props.kind != Value::Const || consts_.at(props.index).kind != Constant::Aggregate) return std::nullopt;
    const auto& pm = consts_.at(props.index).members;
    if (pm.size() != 2 || (val(pm[0]) & 0xff) != 14) return std::nullopt;
    const Inst& in = insts_.at(ann.operands[0].index);
    if (in.op != Op::DxOp || in.code != 217 || in.operands.size() < 2) return std::nullopt;
    const Value bind = in.operands[0];
    if (bind.kind != Value::Const || consts_.at(bind.index).kind != Constant::Aggregate) return std::nullopt;
    const auto& m = consts_.at(bind.index).members;
    // {lower bound, upper bound, space, class 3 sampler}, index = the register.
    if (m.size() != 4 || val(m[0]) < 0 || val(m[0]) != val(m[1]) || val(m[2]) != 0 || val(m[3]) != 3 ||
        val(in.operands[1]) != val(m[0]))
        return std::nullopt;
    return uint32_t(val(m[0]));
}

// Whether `h` is the user-data handle: createHandleFromBinding of the
// constant buffer b0 in space 0 (through annotateHandle or not), as the
// fork's `user_data_handle` makes it.
bool Builder::is_user_data_handle(Value h) const {
    if (h.kind != Value::Inst) return false;
    const Inst* in = &insts_.at(h.index);
    if (in->op == Op::DxOp && in->code == 216 && !in->operands.empty()) {
        if (in->operands[0].kind != Value::Inst) return false;
        in = &insts_.at(in->operands[0].index);
    }
    if (in->op != Op::DxOp || in->code != 217 || in->operands.empty()) return false;
    const Value bind = in->operands[0];
    if (bind.kind != Value::Const || consts_.at(bind.index).kind != Constant::Aggregate) return false;
    const auto& m = consts_.at(bind.index).members;
    if (m.size() != 4) return false;
    auto val = [&](Value v) -> int64_t {
        return v.kind == Value::Const && consts_.at(v.index).kind == Constant::Int ? consts_.at(v.index).value : -1;
    };
    // {lower bound, upper bound, space, class}: class 2 is a CBV.
    return val(m[0]) == 0 && val(m[1]) == 0 && val(m[2]) == 0 && val(m[3]) == 2;
}

// The heap view behind `h`: annotateHandle(createHandleFromHeap(slot, 0,
// nonUniform), {props0, props1}) with constant properties.
std::optional<Builder::HeapView> Builder::heap_view_of(Value h) const {
    if (h.kind != Value::Inst) return std::nullopt;
    const Inst& ann = insts_.at(h.index);
    if (ann.op != Op::DxOp || ann.code != 216 || ann.operands.size() != 2) return std::nullopt;
    const Value props = ann.operands[1];
    if (props.kind != Value::Const || consts_.at(props.index).kind != Constant::Aggregate) return std::nullopt;
    const auto& pm = consts_.at(props.index).members;
    auto val = [&](Value v) -> std::optional<int64_t> {
        if (v.kind != Value::Const || consts_.at(v.index).kind != Constant::Int) return std::nullopt;
        return consts_.at(v.index).value;
    };
    if (pm.size() != 2 || !val(pm[0]) || !val(pm[1])) return std::nullopt;
    const Value inner = ann.operands[0];
    if (inner.kind != Value::Inst) return std::nullopt;
    const Inst& mk = insts_.at(inner.index);
    if (mk.op != Op::DxOp || mk.code != 218 || mk.operands.empty()) return std::nullopt;
    const TypeDef& st = types_.at(type_of(mk.operands[0]).index);
    if (st.kind != TypeKind::Int || st.bits != 32) return std::nullopt;
    // createHandleFromHeap(index, samplerHeap, nonUniformIndex).
    if (mk.operands.size() < 2 || !val(mk.operands[1])) return std::nullopt;
    HeapView v;
    v.sampler = *val(mk.operands[1]) != 0;
    if (v.sampler != ((*val(pm[0]) & 0xff) == 14)) return std::nullopt; // samplers, and only they, from the sampler heap
    v.slot = mk.operands[0];
    v.kind = uint32_t(*val(pm[0]) & 0xff);
    v.uav = (*val(pm[0]) >> 12) & 1;
    v.props1 = uint32_t(*val(pm[1]));
    v.nonuniform = mk.operands.size() > 2 && val(mk.operands[2]).value_or(1) != 0;
    return v;
}

// The heap slot of a raw buffer handle: `h` is annotateHandle(
// createHandleFromHeap(slot, …), props) with props' resource kind 11 (raw
// buffer), as the fork makes them (`heap_handle`). Otherwise nothing: the
// handle is not one the builder can resolve.
std::optional<Value> Builder::heap_raw_slot(Value h) const {
    if (h.kind != Value::Inst) return std::nullopt;
    const Inst& ann = insts_.at(h.index);
    if (ann.op != Op::DxOp || ann.code != 216 || ann.operands.size() != 2) return std::nullopt;
    const Value props = ann.operands[1];
    if (props.kind != Value::Const || consts_.at(props.index).kind != Constant::Aggregate) return std::nullopt;
    const auto& pm = consts_.at(props.index).members;
    if (pm.empty() || pm[0].kind != Value::Const || consts_.at(pm[0].index).kind != Constant::Int ||
        (consts_.at(pm[0].index).value & 0xff) != 11)
        return std::nullopt;
    const Value inner = ann.operands[0];
    if (inner.kind != Value::Inst) return std::nullopt;
    const Inst& mk = insts_.at(inner.index);
    if (mk.op != Op::DxOp || mk.code != 218 || mk.operands.empty()) return std::nullopt;
    const TypeDef& st = types_.at(type_of(mk.operands[0]).index);
    if (st.kind != TypeKind::Int || st.bits != 32) return std::nullopt;
    // createHandleFromHeap(index, samplerHeap, nonUniformIndex): a sampler
    // heap handle is not a buffer.
    if (mk.operands.size() > 1) {
        const Value s = mk.operands[1];
        if (s.kind != Value::Const || consts_.at(s.index).kind != Constant::Int || consts_.at(s.index).value != 0)
            return std::nullopt;
    }
    return mk.operands[0];
}

// The forms in finish() are for these types only; anything else would
// lower silently wrong (31 - msb on i64, f32 constants against f64).
bool Builder::dx_op_accepts(uint32_t opc, Type result, const std::vector<Value>& a) const {
    if (!supports_dx_op(opc)) return false;
    auto is = [&](Type t, TypeKind k, uint32_t bits = 0) {
        const TypeDef& d = types_.at(t.index);
        return d.kind == k && (k != TypeKind::Int || d.bits == bits);
    };
    auto const_int = [&](Value v) {
        return v.kind == Value::Const && consts_.at(v.index).kind == Constant::Int;
    };
    if (opc == 216 || opc == 217 || opc == 218) {
        // Handles: lowered to nothing; the operations that use them resolve
        // them (heap_raw_slot).
        const TypeDef& r = types_.at(result.index);
        return r.kind == TypeKind::Struct && r.members.size() == 1 && !a.empty();
    }
    if (opc == 139 || opc == 140) {
        // rawBufferLoad(h, byte, undef, mask, align) -> {4 x 32-bit, i32};
        // rawBufferStore(h, byte, undef, v0..v3, mask, align): on a raw
        // buffer from the heap, dwords at a 4-aligned byte.
        const size_t n = opc == 139 ? 5 : 9;
        if (a.size() != n || (!heap_raw_slot(a[0]) && !root_view_of(a[0])) || !is(type_of(a[1]), TypeKind::Int, 32))
            return false;
        if (!const_int(a[n - 2]) || !const_int(a[n - 1]) || consts_.at(a[n - 1].index).value % 4 != 0) return false;
        if (opc == 139) {
            const TypeDef& r = types_.at(result.index);
            if (r.kind != TypeKind::Struct || r.members.size() != 5 || !is(r.members[4], TypeKind::Int, 32)) return false;
            for (size_t k = 0; k < 4; ++k)
                if (!is(r.members[k], TypeKind::Float) && !is(r.members[k], TypeKind::Int, 32)) return false;
            return true;
        }
        for (size_t k = 3; k < 7; ++k)
            if (!is(type_of(a[k]), TypeKind::Float) && !is(type_of(a[k]), TypeKind::Int, 32)) return false;
        return is(result, TypeKind::Void);
    }
    if (opc == 68 || opc == 69) {
        // bufferLoad(h, index, undef) -> {4 x 32-bit, i32}; bufferStore(h,
        // index, undef, v0..v3, mask 0xF): a typed view (kind 10) from the
        // heap whose component type is 32-bit float, signed or unsigned.
        const size_t n = opc == 68 ? 3 : 8;
        if (a.size() != n || !is(type_of(a[1]), TypeKind::Int, 32)) return false;
        const auto v = heap_view_of(a[0]);
        if (!v || v->sampler || v->kind != 10) return false;
        if (!sampled_component(v->props1 & 0xff)) return false;
        if (opc == 68) {
            const TypeDef& r = types_.at(result.index);
            if (r.kind != TypeKind::Struct || r.members.size() != 5) return false;
            for (Type m : r.members)
                if (!is(m, TypeKind::Float) && !is(m, TypeKind::Int, 32)) return false;
            return true;
        }
        if (!v->uav || !const_int(a[7]) || consts_.at(a[7].index).value != 0xF) return false;
        for (size_t k = 3; k < 7; ++k)
            if (!is(type_of(a[k]), TypeKind::Float) && !is(type_of(a[k]), TypeKind::Int, 32)) return false;
        return is(result, TypeKind::Void);
    }
    // Pixel-only: implicit derivatives and helper lanes.
    if ((opc == 60 || opc == 61 || opc == 81 || opc == 82 || opc == 221) && sig_stage_ != Stage::Pixel) return false;
    if (opc == 82) return a.size() == 1 && is(type_of(a[0]), TypeKind::Int, 1) && is(result, TypeKind::Void);
    if (opc == 221) return a.empty() && is(result, TypeKind::Int, 1);
    if (opc == 81) {
        // calculateLOD(t, s, c0-c2, clamped): a texture and sampler from the heaps.
        if (a.size() != 6 || !const_int(a[5]) || !is(result, TypeKind::Float, 32)) return false;
        const auto t = heap_view_of(a[0]), s = heap_view_of(a[1]);
        if (!t || t->sampler || t->uav || (!(s && s->sampler) && !static_sampler_of(a[1]))) return false;
        const auto shape = tex_shape(t->kind);
        if (!shape || !sampled_component(t->props1 & 0xff)) return false;
        const uint32_t g = shape->coords - (shape->arrayed ? 1 : 0);
        for (size_t k = 2; k < 2 + g; ++k)
            if (!is(type_of(a[k]), TypeKind::Float)) return false;
        return true;
    }
    if (opc == 60 || opc == 61 || opc == 62 || opc == 63 || opc == 65 || opc == 73) {
        // sampleLevel(t, s, c0-c3, o0-o2, lod), sampleGrad(t, s, c0-c3,
        // o0-o2, ddx0-2, ddy0-2, clamp), sampleCmpLevelZero(t, s, c0-c3,
        // o0-o2, ref), textureGather(t, s, c0-c3, o0, o1, channel): an SRV
        // texture and a sampler, both from the heaps; constant offsets.
        const size_t n = opc == 60 || opc == 62 || opc == 65 ? 10 : opc == 61 ? 11 : opc == 63 ? 16 : 9;
        if (a.size() != n) return false;
        const auto t = heap_view_of(a[0]), s = heap_view_of(a[1]);
        if (!t || t->sampler || t->uav || (!(s && s->sampler) && !static_sampler_of(a[1]))) return false;
        const auto shape = tex_shape(t->kind);
        if (!shape || !sampled_component(t->props1 & 0xff)) return false;
        if (opc == 73 && shape->dim != spv::Dim2D && shape->dim != spv::DimCube) return false;
        if (opc == 65 && shape->dim == spv::Dim3D) return false;
        for (size_t k = 2; k < 2 + shape->coords; ++k)
            if (!is(type_of(a[k]), TypeKind::Float)) return false;
        const size_t noff = opc == 73 ? 2 : 3;
        for (size_t k = 6; k < 6 + std::min<size_t>(shape->offsets, noff); ++k) {
            const bool undef = a[k].kind == Value::Const && consts_.at(a[k].index).kind == Constant::Undef;
            if (!undef && !const_int(a[k])) return false;
        }
        if (opc == 60 || opc == 61 || opc == 63) {
            // A clamp (undef or 0: none; else the MinLod operand).
            if (!is(type_of(a[n - 1]), TypeKind::Float)) {
                const Value clamp = a[n - 1];
                if (!(clamp.kind == Value::Const && consts_.at(clamp.index).kind == Constant::Undef)) return false;
            }
        }
        if (opc == 61 || opc == 62 || opc == 65) {
            if (!is(type_of(a[9]), TypeKind::Float)) return false;
        } else if (opc == 63) {
            const uint32_t g = shape->coords - (shape->arrayed ? 1 : 0);
            for (size_t k = 0; k < g; ++k)
                if (!is(type_of(a[9 + k]), TypeKind::Float) || !is(type_of(a[12 + k]), TypeKind::Float)) return false;
        } else if (opc == 73) {
            if (!const_int(a[8]) || consts_.at(a[8].index).value < 0 || consts_.at(a[8].index).value > 3) return false;
        }
        const TypeDef& r = types_.at(result.index);
        if (r.kind != TypeKind::Struct || r.members.size() != 5) return false;
        for (Type m : r.members)
            if (!is(m, TypeKind::Float) && !is(m, TypeKind::Int, 32)) return false;
        return true;
    }
    if (opc == 72) {
        // getDimensions(h, mip) -> {4 x i32}: a texture or typed buffer from
        // the heap, or a raw one (its size in bytes).
        if (a.size() != 2) return false;
        const auto v = heap_view_of(a[0]);
        if (v && v->kind == 11 && heap_raw_slot(a[0])) {
            const TypeDef& r = types_.at(result.index);
            return r.kind == TypeKind::Struct && r.members.size() == 4 && is(r.members[0], TypeKind::Int, 32);
        }
        if (!v || v->sampler || !(v->kind == 10 || tex_shape(v->kind)) || !sampled_component(v->props1 & 0xff)) return false;
        if (!v->uav && v->kind != 10 && !is(type_of(a[1]), TypeKind::Int, 32)) return false;
        const TypeDef& r = types_.at(result.index);
        if (r.kind != TypeKind::Struct || r.members.size() != 4) return false;
        for (Type m : r.members)
            if (!is(m, TypeKind::Int, 32)) return false;
        return true;
    }
    if (opc == 168 || opc == 169) {
        // setMeshOutputCounts(vertices, primitives); emitIndices(primitive, v0, v1, v2).
        if (sig_stage_ != Stage::Mesh || !mesh_vertices_ || a.size() != (opc == 168 ? 2u : 4u)) return false;
        for (const Value& x : a)
            if (!is(type_of(x), TypeKind::Int, 32)) return false;
        return is(result, TypeKind::Void);
    }
    if (opc >= 178 && opc <= 215) {
        // Inline ray tracing (S8 §5): the query is the result of an
        // allocateRayQuery (178) used directly; the acceleration structure
        // an SRV in the heap.
        if (opc == 178) return a.size() == 1 && const_int(a[0]) && is(result, TypeKind::Int, 32);
        if (a.empty() || a[0].kind != Value::Inst) return false;
        const Inst& q = insts_.at(a[0].index);
        if (q.op != Op::DxOp || q.code != 178) return false;
        if (opc == 179) {
            if (a.size() != 12) return false;
            // The acceleration structure: a root SRV (an address in push
            // data, as the game passes it) or an SRV in the heap.
            const auto root = root_view_of(a[1]);
            const auto as = heap_view_of(a[1]);
            if (root ? root->uav : (!as || as->kind != 16 || as->uav || as->sampler)) return false;
            if (!is(type_of(a[2]), TypeKind::Int, 32) || !is(type_of(a[3]), TypeKind::Int, 32)) return false;
            for (size_t k = 4; k < 12; ++k)
                if (!is(type_of(a[k]), TypeKind::Float, 32)) return false;
            return is(result, TypeKind::Void);
        }
        // Getters with a component: barycentrics (193/194), ray origin and
        // direction (196/197, 205/206, 211/212).
        const bool vec = opc == 193 || opc == 194 || opc == 196 || opc == 197 || opc == 205 || opc == 206 || opc == 211 || opc == 212;
        if (a.size() != (vec || opc == 183 ? 2u : 1u)) return false;
        if (vec && !const_int(a[1])) return false;
        return true;
    }
    if (opc == 137) {
        // attributeAtVertex(id, row, col, vertex): a pixel varying as the
        // triangle's vertex 0, 1 or 2 wrote it.
        if (sig_stage_ != Stage::Pixel || a.size() != 4 || !const_int(a[0]) || !const_int(a[1]) ||
            consts_.at(a[1].index).value != 0 || !const_int(a[2]) || !const_int(a[3]))
            return false;
        const int64_t id = consts_.at(a[0].index).value, col = consts_.at(a[2].index).value, v = consts_.at(a[3].index).value;
        if (id < 0 || size_t(id) >= sig_in_.size() || sig_in_[size_t(id)].kind != 0 || !io_supported(sig_in_[size_t(id)], true))
            return false;
        if (col < 0 || uint32_t(col) >= sig_in_[size_t(id)].cols || v < 0 || v > 2) return false;
        return is(result, TypeKind::Float) || is(result, TypeKind::Int, 32);
    }
    if (opc == 171) {
        // storeVertexOutput(id, row, col, value, vertex).
        if (sig_stage_ != Stage::Mesh || !mesh_vertices_ || a.size() != 5 || !is(type_of(a[4]), TypeKind::Int, 32)) return false;
        if (!const_int(a[0]) || !const_int(a[1]) || consts_.at(a[1].index).value != 0 || !const_int(a[2])) return false;
        const int64_t id = consts_.at(a[0].index).value, col = consts_.at(a[2].index).value;
        if (id < 0 || size_t(id) >= sig_out_.size() || !io_supported(sig_out_[size_t(id)], false)) return false;
        if (col < 0 || uint32_t(col) >= sig_out_[size_t(id)].cols) return false;
        const Type v = type_of(a[3]);
        return (is(v, TypeKind::Float) || is(v, TypeKind::Int, 32)) && is(result, TypeKind::Void);
    }
    if (opc == 4 || opc == 5) {
        // loadInput(id, row, col, vertex) -> i32/f32; storeOutput(id, row,
        // col, value): element `id` of the signature, its only row, a
        // constant column inside it.
        if (a.size() != 4 || !const_int(a[0]) || !const_int(a[1]) || consts_.at(a[1].index).value != 0 || !const_int(a[2]))
            return false;
        const auto& sig = opc == 4 ? sig_in_ : sig_out_;
        const int64_t id = consts_.at(a[0].index).value, col = consts_.at(a[2].index).value;
        if (id < 0 || size_t(id) >= sig.size() || !io_supported(sig[size_t(id)], opc == 4)) return false;
        if (col < 0 || uint32_t(col) >= sig[size_t(id)].cols) return false;
        const Type v = opc == 4 ? result : type_of(a[3]);
        if (!is(v, TypeKind::Float) && !is(v, TypeKind::Int, 32)) return false;
        return opc == 4 || is(result, TypeKind::Void);
    }
    if (opc == 80) {
        // barrier(flags): 1 group sync, 2 UAV fence (device), 4 UAV fence
        // (group), 8 group-shared memory fence.
        return a.size() == 1 && const_int(a[0]) && (consts_.at(a[0].index).value & ~int64_t(15)) == 0 &&
               is(result, TypeKind::Void);
    }
    if (opc == 78 || opc == 79) {
        // atomicBinOp(h, op, c0, c1, c2, v), atomicCompareExchange(h, c0,
        // c1, c2, cmp, new) -> the old value: 32-bit, on a heap raw view (c0
        // the byte), a root view, or a 32-bit integer storage texture.
        // 64-bit only on a 64-bit integer storage texture (component 6, 7).
        const bool wide = is(result, TypeKind::Int, 64);
        if (a.size() != 6 || (!is(result, TypeKind::Int, 32) && !wide)) return false;
        if (opc == 78 && (!const_int(a[1]) || consts_.at(a[1].index).value < 0 || consts_.at(a[1].index).value > 8))
            return false;
        const size_t c0 = opc == 78 ? 2 : 1;
        for (size_t k = c0 + 3; k < 6; ++k)
            if (type_of(a[k]) != result) return false;
        auto undef = [&](Value v) { return v.kind == Value::Const && consts_.at(v.index).kind == Constant::Undef; };
        uint32_t coords = 1;
        if (heap_raw_slot(a[0]) || root_view_of(a[0])) {
            if (wide || (root_view_of(a[0]) && !root_view_of(a[0])->uav)) return false;
        } else {
            const auto v = heap_view_of(a[0]);
            if (!v || v->sampler || !v->uav || !tex_shape(v->kind) || v->kind == 5 || v->kind == 9) return false;
            const uint32_t ct = v->props1 & 0xff;
            if (wide ? (ct != 6 && ct != 7) : (ct != 4 && ct != 5)) return false;
            coords = tex_shape(v->kind)->coords;
        }
        for (size_t k = c0; k < c0 + 3; ++k)
            if (k < c0 + coords ? !is(type_of(a[k]), TypeKind::Int, 32) : !undef(a[k])) return false;
        return true;
    }
    if (opc == 66 || opc == 67) {
        // textureLoad(h, mip, c0, c1, c2, o0, o1, o2) -> {4 x 32-bit, i32};
        // textureStore(h, c0, c1, c2, v0..v3, mask 0xF): a texture from
        // the heap, without offsets (the fork gives none).
        const size_t n = opc == 66 ? 8 : 9;
        if (a.size() != n) return false;
        const auto v = heap_view_of(a[0]);
        if (!v || v->sampler || !tex_shape(v->kind) || v->kind == 5 || v->kind == 9 || !sampled_component(v->props1 & 0xff))
            return false;
        const size_t first = opc == 66 ? 2 : 1;
        for (size_t k = first; k < first + tex_shape(v->kind)->coords; ++k)
            if (!is(type_of(a[k]), TypeKind::Int, 32)) return false;
        if (opc == 66) {
            for (size_t k = 5; k < 8; ++k)
                if (a[k].kind != Value::Const || consts_.at(a[k].index).kind != Constant::Undef) return false;
            if (!v->uav && !is(type_of(a[1]), TypeKind::Int, 32)) return false;
            const TypeDef& r = types_.at(result.index);
            if (r.kind != TypeKind::Struct || r.members.size() != 5) return false;
            for (Type m : r.members)
                if (!is(m, TypeKind::Float) && !is(m, TypeKind::Int, 32)) return false;
            return true;
        }
        if (!v->uav || !const_int(a[8]) || consts_.at(a[8].index).value != 0xF) return false;
        for (size_t k = 4; k < 8; ++k)
            if (!is(type_of(a[k]), TypeKind::Float) && !is(type_of(a[k]), TypeKind::Int, 32)) return false;
        return is(result, TypeKind::Void);
    }
    if (opc >= 110 && opc <= 123) {
        // Wave and quad operations, as subgroup operations (dxil-spirv's
        // forms): values are i32, f32 or f64 scalars; op/sign are constants.
        auto value = [&](Type t) { return is(t, TypeKind::Int, 32) || is(t, TypeKind::Float) || is(t, TypeKind::Double); };
        auto k8 = [&](size_t i, int64_t lo, int64_t hi) {
            if (a.size() <= i || !const_int(a[i])) return false;
            const int64_t v = consts_.at(a[i].index).value;
            return v >= lo && v <= hi;
        };
        switch (opc) {
        case 110: return a.empty() && is(result, TypeKind::Int, 1);
        case 111:
        case 112: return a.empty() && is(result, TypeKind::Int, 32);
        case 113:
        case 114: return a.size() == 1 && is(type_of(a[0]), TypeKind::Int, 1) && is(result, TypeKind::Int, 1);
        case 115: return a.size() == 1 && value(type_of(a[0])) && is(result, TypeKind::Int, 1);
        case 116: {
            if (a.size() != 1 || !is(type_of(a[0]), TypeKind::Int, 1)) return false;
            const TypeDef& r = types_.at(result.index);
            if (r.kind != TypeKind::Struct || r.members.size() != 4) return false;
            for (Type m : r.members)
                if (!is(m, TypeKind::Int, 32)) return false;
            return true;
        }
        case 117:
        case 122: return a.size() == 2 && value(result) && type_of(a[0]) == result && is(type_of(a[1]), TypeKind::Int, 32);
        case 118: return a.size() == 1 && value(result) && type_of(a[0]) == result;
        case 119:
        case 121: // op 0 sum, 1 product, 2 min, 3 max (prefix: sum, product); sign 0 signed, 1 unsigned
            return a.size() == 3 && value(result) && type_of(a[0]) == result && k8(1, 0, opc == 119 ? 3 : 1) && k8(2, 0, 1);
        case 120: return a.size() == 2 && is(result, TypeKind::Int, 32) && type_of(a[0]) == result && k8(1, 0, 2);
        case 123: return a.size() == 2 && value(result) && type_of(a[0]) == result && k8(1, 0, 2);
        default: return false; // 110-123 all handled above
        }
    }
    if (opc >= 93 && opc <= 96) {
        // The component is a constant 0-2; flattenedThreadIdInGroup has none.
        if (!is(result, TypeKind::Int, 32)) return false;
        if (opc == 96) return a.empty();
        return a.size() == 1 && a[0].kind == Value::Const && consts_.at(a[0].index).kind == Constant::Int &&
               consts_.at(a[0].index).value >= 0 && consts_.at(a[0].index).value <= 2;
    }
    if (opc == 59) {
        // cbufferLoadLegacy(handle, row): the user-data handle (push data,
        // S1 §3.3), or a constant buffer's 64-bit device address as an i64;
        // the result four 32-bit members.
        if (a.size() != 2 || !is(type_of(a[1]), TypeKind::Int, 32)) return false;
        const auto v = heap_view_of(a[0]);
        const bool heap_cbv = v && !v->sampler && v->kind == 13;
        const bool handle = is(type_of(a[0]), TypeKind::Int, 64) || is_user_data_handle(a[0]) || heap_cbv;
        const TypeDef& r = types_.at(result.index);
        if (!handle || r.kind != TypeKind::Struct || r.members.size() != 4) return false;
        for (Type m : r.members)
            if (!is(m, TypeKind::Float) && !is(m, TypeKind::Int, 32)) return false;
        return true;
    }
    const bool float_op = opc == 6 || opc == 7 || opc == 12 || opc == 13 || (opc >= 21 && opc <= 29) || opc == 35 ||
                          opc == 36 || opc == 46;
    const size_t want_args = (opc == 35 || opc == 36 || opc == 39 || opc == 40 || opc == 101) ? 2 : opc == 46 ? 3 : 1;
    bool good = a.size() == want_args;
    for (const Value& v : a) {
        const Type t = type_of(v);
        if (float_op) good = good && is(t, TypeKind::Float);
        else if (opc == 102) good = good && is(t, TypeKind::Double);
        else good = good && is(t, TypeKind::Int, 32);
    }
    if (float_op || opc == 131) return good && is(result, TypeKind::Float);
    if (opc == 101) return good && is(result, TypeKind::Double);
    if (opc == 102) {
        const TypeDef& d = types_.at(result.index);
        return good && d.kind == TypeKind::Struct && d.members.size() == 2 && is(d.members[0], TypeKind::Int, 32) &&
               is(d.members[1], TypeKind::Int, 32);
    }
    return good && is(result, TypeKind::Int, 32);
}
Value Builder::dx_op(uint32_t b, uint32_t opcode, Type result, const std::vector<Value>& args) {
    return push(b, {result, Op::DxOp, opcode, args, {}});
}
Value Builder::opaque(uint32_t b, Type t, const std::vector<Value>& operands) {
    return push(b, {t, Op::Opaque, 0, operands, {}});
}
void Builder::ret(uint32_t b) { blocks_.at(b).term = {Term::Return}; }
void Builder::br(uint32_t b, uint32_t to) { blocks_.at(b).term = {Term::Branch, {}, to, 0}; }
void Builder::cond_br(uint32_t b, Value c, uint32_t t, uint32_t f) { blocks_.at(b).term = {Term::CondBranch, c, t, f}; }

// ----------------------------------------------------------------- lowering

namespace {

struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// An integer constant of `type` (8 to 64 bits, signed or not) through
// SpvBuilder's public makers.
spv::Id int_constant(spv::Builder& b, spv::Id type, uint64_t v) {
    const int width = b.getScalarTypeWidth(type);
    const bool is_signed = b.isIntType(type) && !b.isUintType(type);
    switch (width) {
    case 8: return is_signed ? b.makeInt8Constant(static_cast<signed char>(v)) : b.makeUint8Constant(static_cast<unsigned char>(v));
    case 16: return is_signed ? b.makeInt16Constant(static_cast<short>(v)) : b.makeUint16Constant(static_cast<unsigned short>(v));
    case 64: return is_signed ? b.makeInt64Constant(static_cast<long long>(v)) : b.makeUint64Constant(v);
    default: return is_signed ? b.makeIntConstant(static_cast<int>(static_cast<uint32_t>(v))) : b.makeUintConstant(static_cast<uint32_t>(v));
    }
}

// Writes the op table's instructions into one block of dxil-spirv IR.
class DxilWriter final : public ops::Writer {
public:
    DxilWriter(SPIRVModule& m, Vector<Operation*>& o) : m_(m), ops_(o) {}
    spv::Id op(ops::Opcode o, spv::Id type, std::initializer_list<spv::Id> args) override {
        const spv::Id id = type ? m_.allocate_id() : 0;
        auto* x = type ? m_.allocate_op(spv::Op(o), id, type) : m_.allocate_op(spv::Op(o));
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
        const int width = b.getScalarTypeWidth(type);
        if (b.isFloatType(type)) {
            if (width == 64) {
                double d;
                const uint64_t bits = uint64_t(lo) | uint64_t(hi) << 32;
                std::memcpy(&d, &bits, 8);
                return b.makeDoubleConstant(d);
            }
            float f;
            std::memcpy(&f, &lo, 4);
            return b.makeFloatConstant(f);
        }
        return int_constant(b, type, width == 64 ? (uint64_t(lo) | uint64_t(hi) << 32) : lo);
    }
    spv::Id constant_null(spv::Id type) override { return m_.get_builder().makeNullConstant(type); }
    spv::Id constant_bool(bool v) override { return m_.get_builder().makeBoolConstant(v); }
    void no_contraction(spv::Id id) override { m_.get_builder().addDecoration(id, spv::DecorationNoContraction); }

private:
    SPIRVModule& m_;
    Vector<Operation*>& ops_;
};

} // namespace

namespace {
// Root-view byte offsets at or past this are out of range (guard_heap_stores).
constexpr uint32_t kRootViewLimit = 0x7fff'0000u;
} // namespace

// Out-of-range raw view accesses must read 0 and drop stores (D3D12, which
// the fork relies on). robustBufferAccess2 does not give that for storage
// buffers through the descriptor heap on the RTX 5070 (620.85: reads return
// in-range data, stores land in range; `rig heaprobust`), so the builder
// checks bounds itself: loads select 0, stores are split into guarded
// blocks here, before lowering.
//
// Root views are raw addresses with no size; their offsets are only bounded by
// the translator's clamp (a wrapped offset becomes ~2 GiB, which on a host that
// bounds buffers is dropped). Through a raw address it would be a real access
// 2 GiB past the view, so offsets at or past kRootViewLimit count as out of
// range the same way: loads read 0, stores and atomics are dropped.
void Builder::guard_heap_stores() {
    std::set<uint32_t> guarded;
    const Type i1 = int_type(1), i8 = int_type(8);
    // Splitting appends blocks at the end, so each original block's chain of
    // continuations is walked from it (`b`) while `ob` moves on to the next
    // original block; appended blocks are scanned too (their stores are
    // already in `guarded`).
    for (uint32_t ob = 0; ob < blocks_.size(); ++ob) {
        uint32_t b = ob;
        for (;;) {
            size_t p = 0;
            const auto& body = blocks_[b].body;
            while (p < body.size()) {
                const Inst& in = insts_[body[p]];
                if (in.op == Op::DxOp && (in.code == 140 || in.code == 78 || in.code == 79) && !guarded.count(body[p]) &&
                    (heap_raw_slot(in.operands.at(0)) || root_view_of(in.operands.at(0))))
                    break;
                ++p;
            }
            if (p == body.size()) break;
            const uint32_t store = blocks_[b].body[p];
            std::vector<uint32_t> rest(blocks_[b].body.begin() + long(p) + 1, blocks_[b].body.end());
            blocks_[b].body.resize(p);
            const Term old = blocks_[b].term;
            const Inst s = insts_[store];
            uint32_t cur = b;
            if (s.code == 78 || s.code == 79) {
                // An atomic: in range, done in its own block; the old value
                // or 0 (D3D12: an atomic outside the view does nothing).
                const Value byte = s.operands[s.code == 78 ? 2 : 1];
                const Value in_range = push(cur, {i1, Op::HeapRawInRange, 0, {s.operands[0], byte}, {}});
                const uint32_t t = block(), cont = block();
                blocks_[t].body.push_back(store);
                guarded.insert(store);
                blocks_[t].term = {Term::Branch, {}, cont, 0};
                blocks_[cur].term = {Term::CondBranch, in_range, t, cont};
                const Value old_value = phi(cont, s.type);
                const Value atom{Value::Inst, store};
                // Every use of the atomic now takes the phi.
                for (auto& other : insts_)
                    for (auto& o : other.operands)
                        if (o.kind == Value::Inst && o.index == store) o = old_value;
                for (auto& blk2 : blocks_)
                    if (blk2.term.cond.kind == Value::Inst && blk2.term.cond.index == store) blk2.term.cond = old_value;
                add_incoming(old_value, atom, t);
                add_incoming(old_value, const_int(s.type, 0), cur);
                cur = cont;
            } else {
            const uint32_t mask = uint32_t(consts_.at(s.operands[7].index).value);
            for (uint32_t k = 0; k < 4; ++k) {
                if (!(mask & (1u << k))) continue;
                const Value in_range = push(cur, {i1, Op::HeapRawInRange, k, {s.operands[0], s.operands[1]}, {}});
                const uint32_t t = block(), cont = block();
                Inst one = s;
                one.operands[7] = const_int(i8, int64_t(1u) << k);
                const Value v = push(t, one);
                guarded.insert(v.index);
                blocks_[t].term = {Term::Branch, {}, cont, 0};
                blocks_[cur].term = {Term::CondBranch, in_range, t, cont};
                cur = cont;
            }
            }
            blocks_[cur].body = rest;
            blocks_[cur].term = old;
            // Successors' phis now come from the last continuation block.
            if (cur != b) {
                std::vector<uint32_t> succ;
                if (old.kind == Term::Branch) succ = {old.t};
                if (old.kind == Term::CondBranch) succ = {old.t, old.f};
                for (uint32_t sblk : succ)
                    for (uint32_t ph : blocks_[sblk].phis)
                        for (auto& from : insts_[ph].incoming_blocks)
                            if (from == b) from = cur;
            }
            b = cur; // more stores may follow in the continuation
        }
    }
}

Builder::Result Builder::finish(Stage stage, uint32_t local_size_x) const {
    for (const Inst& in : insts_)
        if (in.op == Op::DxOp && (in.code == 140 || in.code == 78 || in.code == 79) &&
            (heap_raw_slot(in.operands.at(0)) || root_view_of(in.operands.at(0)))) {
            Builder guarded = *this;
            guarded.guard_heap_stores();
            return guarded.lower(stage, local_size_x);
        }
    return lower(stage, local_size_x);
}

Builder::Result Builder::lower(Stage stage, uint32_t local_size_x) const {
    Result result;
    try {
        if (blocks_.empty()) throw Failure("no blocks");
        if (stage == Stage::Mesh && (!mesh_vertices_ || !mesh_primitives_)) throw Failure("a mesh program without set_mesh");

        // 1. Reachable blocks, in reverse postorder (definitions before uses).
        const size_t nb = blocks_.size();
        auto succs = [&](uint32_t b) {
            std::vector<uint32_t> s;
            const Term& t = blocks_[b].term;
            if (t.kind == Term::Branch) s = {t.t};
            if (t.kind == Term::CondBranch) s = t.t == t.f ? std::vector<uint32_t>{t.t} : std::vector<uint32_t>{t.t, t.f};
            return s;
        };
        std::vector<uint8_t> seen(nb, 0);
        std::vector<uint32_t> post;
        std::vector<std::pair<uint32_t, size_t>> stack{{0, 0}};
        seen[0] = 1;
        while (!stack.empty()) {
            auto& [b, i] = stack.back();
            const auto s = succs(b);
            if (i < s.size()) {
                const uint32_t n = s[i++];
                if (n >= nb) throw Failure("branch to a block that does not exist");
                if (!seen[n]) { seen[n] = 1; stack.push_back({n, 0}); }
            } else {
                post.push_back(b);
                stack.pop_back();
            }
        }
        std::vector<uint32_t> rpo(post.rbegin(), post.rend());
        // Kept blocks keep their relative order; block 0 stays first.
        std::vector<int> new_index(nb, -1);
        std::vector<uint32_t> kept;
        for (uint32_t b = 0; b < nb; ++b)
            if (seen[b]) { new_index[b] = int(kept.size()); kept.push_back(b); }
        result.blocks_dropped = uint32_t(nb - kept.size());

        bool uses_heap = false;
        for (const Inst& in : insts_)
            uses_heap = uses_heap || (in.op == Op::DxOp && (((in.code == 139 || in.code == 140) && heap_raw_slot(in.operands.at(0))) ||
                                                                            (in.code >= 60 && in.code <= 73) || in.code == 81 ||
                                                                            (in.code == 179 && !root_view_of(in.operands.at(1))) ||
                                                                            ((in.code == 78 || in.code == 79) && !root_view_of(in.operands.at(0))) ||
                                                                            (in.code == 59 && heap_view_of(in.operands.at(0)))));
        SPIRVModule module;
        if (uses_heap) module.set_override_spirv_version(0x10600);
        if (stage == Stage::Mesh && !uses_heap) module.set_override_spirv_version(0x10400);
        module.emit_entry_point(stage == Stage::Pixel    ? spv::ExecutionModelFragment
                                : stage == Stage::Vertex ? spv::ExecutionModelVertex
                                : stage == Stage::Mesh   ? spv::ExecutionModelMeshEXT
                                                         : spv::ExecutionModelGLCompute,
                                "main", true, spv::MemoryModelGLSL450);
        auto& sb = module.get_builder();
        // 32-bit float NaN, infinity and signed zero kept (S6 §6.2): without
        // this mode Vulkan lets the driver assume NotNaN, NotInf and NSZ
        // on every float operation, and the fork's NaN rules (NMax, med3's
        // NaN case) could be optimised away. The extension makes it valid
        // below SPIR-V 1.4 as well.
        sb.addExtension("SPV_KHR_float_controls");
        sb.addCapability(spv::CapabilitySignedZeroInfNanPreserve);
        sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModeSignedZeroInfNanPreserve, 32);
        // Reconvergence (S6 §2): pin down the active invocation set at wave
        // operations after divergent control flow, and keep demoted helper
        // invocations active in pixel programs.
        bool uses_wave = false;
        for (uint32_t b : kept)
            for (uint32_t id : blocks_[b].body) {
                const Inst& in = insts_[id];
                if (in.op == Op::DxOp && in.code >= 110 && in.code <= 123) uses_wave = true;
            }
        if (uses_wave) {
            sb.addExtension("SPV_KHR_maximal_reconvergence");
            sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModeMaximallyReconvergesKHR);
        }
        if (stage == Stage::Compute || stage == Stage::Mesh)
            sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModeLocalSize,
                                int(threads_[0] ? threads_[0] : local_size_x), int(threads_[0] ? threads_[1] : 1),
                                int(threads_[0] ? threads_[2] : 1));
        if (stage == Stage::Mesh) {
            sb.addExtension("SPV_EXT_mesh_shader");
            sb.addCapability(spv::CapabilityMeshShadingEXT);
            sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModeOutputVertices, int(mesh_vertices_));
            sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModeOutputPrimitivesEXT, int(mesh_primitives_));
            sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModeOutputTrianglesEXT);
        }
        // Rasterizer-ordered views (a UAV annotated with props0 bit 13, as
        // the fork marks a program's views by hash): the whole program in
        // one ordered pixel interlock, begun on entry and ended in one exit
        // block (S8). Coarser than per access, and always right.
        bool ordered = false;
        if (stage == Stage::Pixel)
            for (const Inst& in : insts_) {
                if (in.op != Op::DxOp || in.code != 216 || in.operands.size() != 2) continue;
                const Value props = in.operands[1];
                if (props.kind != Value::Const || consts_.at(props.index).kind != Constant::Aggregate) continue;
                const auto& pm = consts_.at(props.index).members;
                if (pm.empty() || pm[0].kind != Value::Const || consts_.at(pm[0].index).kind != Constant::Int) continue;
                if ((consts_.at(pm[0].index).value & 0x3000) == 0x3000) ordered = true;
            }
        if (ordered) {
            sb.addExtension("SPV_EXT_fragment_shader_interlock");
            sb.addCapability(spv::CapabilityFragmentShaderPixelInterlockEXT);
            sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModePixelInterlockOrderedEXT);
        }
        if (stage == Stage::Pixel && (shader_flags_ & (1u << 3)))
            sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModeEarlyFragmentTests);
        if (stage == Stage::Pixel) {
            sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModeOriginUpperLeft);
            for (const Inst& in : insts_)
                if (in.op == Op::DxOp && in.code == 5) {
                    const uint32_t k = sig_out_.at(size_t(consts_.at(in.operands[0].index).value)).kind;
                    if (k < 17 || k > 19) continue;
                    sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModeDepthReplacing);
                    if (k == 18) sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModeDepthLess);
                    if (k == 19) sb.addExecutionMode(module.get_entry_function(), spv::ExecutionModeDepthGreater);
                    break;
                }
        }
        const spv::Id boolean = sb.makeBoolType();

        // Types.
        std::vector<spv::Id> type_ids(types_.size(), 0);
        std::set<uint32_t> member_types;
        for (const TypeDef& d : types_)
            if (d.kind == TypeKind::Struct)
                for (Type m : d.members) member_types.insert(m.index);
        std::function<spv::Id(Type)> lower_type = [&](Type t) -> spv::Id {
            spv::Id& id = type_ids.at(t.index);
            if (id) return id;
            const TypeDef& d = types_[t.index];
            switch (d.kind) {
            case TypeKind::Void: id = sb.makeVoidType(); break;
            case TypeKind::Int:
                if (d.bits == 1) { id = boolean; break; }
                if (d.bits == 8) sb.addCapability(spv::CapabilityInt8);
                if (d.bits == 16) sb.addCapability(spv::CapabilityInt16);
                if (d.bits == 64) sb.addCapability(spv::CapabilityInt64);
                id = sb.makeUintType(int(d.bits));
                break;
            case TypeKind::Float: id = sb.makeFloatType(32); break;
            case TypeKind::Double:
                sb.addCapability(spv::CapabilityFloat64);
                id = sb.makeFloatType(64);
                break;
            case TypeKind::Pointer:
                if (d.space == 3) {
                    id = sb.makePointer(spv::StorageClassWorkgroup, lower_type(d.members[0]));
                } else if (member_types.count(t.index)) {
                    // A pointer inside a struct is a resource handle's (the
                    // fork's %dx.types.Handle): only opaque operations use it.
                    sb.addCapability(spv::CapabilityInt64);
                    id = sb.makeUintType(64);
                } else {
                    // Constant tables: initialized Private variables.
                    id = sb.makePointer(spv::StorageClassPrivate, lower_type(d.members[0]));
                }
                break;
            case TypeKind::Struct: {
                Vector<spv::Id> m;
                for (Type x : d.members) m.push_back(lower_type(x));
                id = sb.makeStructType(m, ("s" + std::to_string(t.index)).c_str());
                break;
            }
            case TypeKind::Array:
                id = sb.makeArrayType(lower_type(d.members[0]), sb.makeUintConstant(d.count), 0);
                break;
            }
            return id;
        };
        auto kind_of = [&](Type t) {
            const TypeDef& d = types_.at(t.index);
            if (d.kind == TypeKind::Int) return d.bits == 1 ? ops::Kind::Bool : ops::Kind::Int;
            if (d.kind == TypeKind::Float || d.kind == TypeKind::Double) return ops::Kind::Float;
            throw Failure("an arithmetic operand that is not a scalar");
        };
        auto width_of = [&](Type t) {
            const TypeDef& d = types_.at(t.index);
            return d.kind == TypeKind::Int ? d.bits : d.kind == TypeKind::Double ? 64u : 32u;
        };
        auto op_type = [&](Type t) { return ops::Type{lower_type(t), kind_of(t), width_of(t)}; };

        // Constants and globals.
        std::vector<spv::Id> const_ids(consts_.size(), 0), global_ids(globals_.size(), 0);
        std::function<spv::Id(uint32_t)> lower_const = [&](uint32_t i) -> spv::Id {
            spv::Id& id = const_ids.at(i);
            if (id) return id;
            const Constant& c = consts_[i];
            const TypeDef& d = types_.at(c.type.index);
            const spv::Id t = lower_type(c.type);
            switch (c.kind) {
            case Constant::Int:
                if (d.kind == TypeKind::Int && d.bits == 1) id = sb.makeBoolConstant(c.value != 0);
                else id = int_constant(sb, t, uint64_t(c.value));
                break;
            case Constant::FloatBits:
                if (d.kind == TypeKind::Double) {
                    double v;
                    const uint64_t bits = uint64_t(c.value);
                    std::memcpy(&v, &bits, 8);
                    id = sb.makeDoubleConstant(v);
                } else {
                    float v;
                    const uint32_t bits = uint32_t(c.value);
                    std::memcpy(&v, &bits, 4);
                    id = sb.makeFloatConstant(v);
                }
                break;
            case Constant::Undef: id = sb.makeNullConstant(t); break;
            case Constant::Aggregate: {
                Vector<spv::Id> m;
                for (Value v : c.members) {
                    if (v.kind != Value::Const) throw Failure("an aggregate constant with a non-constant member");
                    m.push_back(lower_const(v.index));
                }
                id = sb.makeCompositeConstant(t, m);
                break;
            }
            }
            return id;
        };
        auto lower_global = [&](uint32_t i) -> spv::Id {
            spv::Id& id = global_ids.at(i);
            if (id) return id;
            const GlobalVar& g = globals_[i];
            if (g.space == 3) {
                id = module.create_variable(spv::StorageClassWorkgroup, lower_type(g.type));
            } else if (g.init && g.init->kind == Value::Const) {
                id = module.create_variable_with_initializer(spv::StorageClassPrivate, lower_type(g.type),
                                                             lower_const(g.init->index));
            } else {
                id = module.create_variable(spv::StorageClassPrivate, lower_type(g.type));
            }
            return id;
        };

        // 2. Instructions, block by block in reverse postorder.
        std::vector<spv::Id> inst_ids(insts_.size(), 0);
        for (uint32_t b : kept)
            for (uint32_t p : blocks_[b].phis) inst_ids[p] = module.allocate_id();
        auto id_of = [&](Value v) -> spv::Id {
            switch (v.kind) {
            case Value::Const: return lower_const(v.index);
            case Value::Global: return lower_global(v.index);
            case Value::Inst: {
                const spv::Id id = inst_ids.at(v.index);
                if (!id) throw Failure("a value used before its definition in reverse postorder");
                return id;
            }
            }
            return 0;
        };
        spv::Id glsl = 0; // GLSL.std.450, imported on first use
        // The resource heap (VK_EXT_descriptor_heap, S1), set up on first
        // use as the rig's heap shader has it: storage buffer descriptors
        // at the heap's slot stride.
        struct HeapIds { spv::Id heap = 0, slots = 0, uc_ptr = 0, sb_ptr = 0, data_t = 0, stride = 0; } hp;
        std::map<spv::Id, spv::Id> image_arrays; // image or sampler type -> its heap array type
        spv::Id sampler_heap = 0, sampler_stride = 0;
        spv::Id cbv_block = 0, cbv_slots = 0, cbv_ptr = 0; // heap constant buffers
        std::map<uint32_t, spv::Id> static_sampler_vars; // immediate sampler register -> its variable
        std::map<std::pair<bool, uint32_t>, spv::Id> io_vars; // (input, signature id) -> its variable
        spv::Id clip_var[4] = {0, 0, 0, 0};                   // ClipDistance output, input; CullDistance
        std::set<uint32_t> per_vertex_inputs;                 // pixel inputs read with attributeAtVertex
        for (const Inst& x : insts_)
            if (x.op == Op::DxOp && x.code == 137) per_vertex_inputs.insert(uint32_t(consts_.at(x.operands[0].index).value));
        spv::Id mesh_indices = 0;
        std::map<uint32_t, std::pair<spv::Id, uint32_t>> ray_queries; // allocateRayQuery -> (variable, its constant flags)
        auto heap_ids = [&]() -> const HeapIds& {
            if (!hp.heap) {
                sb.addCapability(spv::CapabilityUntypedPointersKHR);
                sb.addCapability(spv::CapabilityDescriptorHeapEXT);
                sb.addExtension("SPV_KHR_untyped_pointers");
                sb.addExtension("SPV_EXT_descriptor_heap");
                hp.heap = module.create_untyped_variable(spv::StorageClassUniformConstant, 0, "heap");
                sb.addDecoration(hp.heap, spv::DecorationBuiltIn, spv::BuiltInResourceHeapEXT);
                const spv::Id u32 = sb.makeUintType(32);
                const spv::Id image_t = sb.makeImageType(sb.makeFloatType(32), spv::Dim2D, false, false, false, 1,
                                                         spv::ImageFormatUnknown);
                const spv::Id buffer_t = sb.makeBufferTypeEXT(spv::StorageClassStorageBuffer);
                const spv::Id stride = sb.makeConstantSizeOfEXT(u32, image_t);
                hp.stride = stride;
                hp.slots = sb.makeRuntimeArray(buffer_t);
                sb.addDecorationId(hp.slots, spv::DecorationArrayStrideIdEXT, {stride});
                hp.uc_ptr = sb.makeUntypedPointer(spv::StorageClassUniformConstant);
                hp.sb_ptr = sb.makeUntypedPointer(spv::StorageClassStorageBuffer);
                const spv::Id words = sb.makeRuntimeArray(u32);
                sb.addDecoration(words, spv::DecorationArrayStride, 4);
                hp.data_t = sb.makeStructType({words}, "Raw");
                sb.addDecoration(hp.data_t, spv::DecorationBlock);
                sb.addMemberDecoration(hp.data_t, 0, spv::DecorationOffset, 0);
            }
            return hp;
        };
        // id_of is defined below; the helpers that need it take it then.
        std::function<spv::Id(Value)> heap_buffer;
        std::set<spv::Id> nonuniform_ids; // decorated once each
        DxilWriter* cur_writer = nullptr; // the block being written
        Vector<Operation*>* cur_ops = nullptr;
        std::function<spv::Id(spv::Id)> heap_words;
        // Interface, made on first use.
        spv::Id gid_var = 0, push_var = 0, push_struct = 0;
        uint32_t push_qwords = 0;
        for (const Inst& in : insts_)
            if (in.op == Op::PushU64) push_qwords = std::max(push_qwords, in.code / 8 + 1);
        std::map<int, spv::Id> builtin_vars;
        auto builtin = [&](spv::BuiltIn which, spv::Id type, const char* name) {
            spv::Id& v = builtin_vars[int(which)];
            if (!v) {
                v = module.create_variable(spv::StorageClassInput, type, name);
                sb.addDecoration(v, spv::DecorationBuiltIn, which);
                // Integer pixel inputs must be Flat (as glslang declares
                // gl_SubgroupInvocationID there).
                if (stage == Stage::Pixel && (sb.isIntType(sb.getScalarTypeId(type)) || sb.isUintType(sb.getScalarTypeId(type)))) sb.addDecoration(v, spv::DecorationFlat);
                module.register_builtin_shader_input(v, which);
            }
            return v;
        };
        // A resource-heap index kept inside the heap (set_resource_heap_slots).
        auto clamp_heap_slot = [&](DxilWriter& w, spv::Id slot) -> spv::Id {
            if (resource_heap_slots_ == 0) return slot;
            const spv::Id u32t = sb.makeUintType(32);
            const spv::Id last = sb.makeUintConstant(resource_heap_slots_ - 1);
            const spv::Id in = w.op(spv::OpULessThanEqual, sb.makeBoolType(), {slot, last});
            return w.op(spv::OpSelect, u32t, {in, slot, last});
        };
        heap_buffer = [&](Value handle) -> spv::Id {
            // The storage buffer at the handle's heap slot; NonUniform as
            // createHandleFromHeap says.
            const HeapIds& h = heap_ids();
            const Inst& mk = insts_.at(insts_.at(handle.index).operands[0].index);
            const spv::Id slot = clamp_heap_slot(*cur_writer, id_of(*heap_raw_slot(handle)));
            const spv::Id desc = cur_writer->op(spv::OpUntypedAccessChainKHR, h.uc_ptr, {h.slots, h.heap, slot});
            if (mk.operands.size() > 2 &&
                !(mk.operands[2].kind == Value::Const && consts_.at(mk.operands[2].index).value == 0)) {
                sb.addCapability(spv::CapabilityShaderNonUniform);
                if (nonuniform_ids.insert(slot).second) sb.addDecoration(slot, spv::DecorationNonUniform);
                if (nonuniform_ids.insert(desc).second) sb.addDecoration(desc, spv::DecorationNonUniform);
            }
            return cur_writer->op(spv::OpBufferPointerEXT, h.sb_ptr, {desc});
        };
        heap_words = [&](spv::Id buf) -> spv::Id {
            auto* x = module.allocate_op(spv::OpUntypedArrayLengthKHR, module.allocate_id(), sb.makeUintType(32));
            x->add_id(heap_ids().data_t);
            x->add_id(buf);
            x->add_literal(0);
            cur_ops->push_back(x);
            return x->id;
        };
        auto gid_variable = [&] {
            return builtin(spv::BuiltInGlobalInvocationId, sb.makeVectorType(sb.makeUintType(32), 3), "gid");
        };
        (void)gid_var;
        // Push data: the title's user data first (kUserDataDwords dwords, S1
        // B3), when a program reads it; then the 64-bit words of push_u64,
        // which must lie after it.
        bool user_data = false;
        for (const Inst& in : insts_)
            user_data = user_data || (in.op == Op::DxOp && in.code == 59 && is_user_data_handle(in.operands.at(0)));
        const uint32_t auto_first_qword = user_data ? kUserDataDwords * 4 / 8 : 0;
        const uint32_t first_qword = std::max(auto_first_qword, root_view_base_qword_);
        // Then one 64-bit address per root view, in order of first use (the
        // replacement shaders' contract, docs/reports/replacement-shaders.md).
        std::map<std::pair<bool, uint32_t>, uint32_t> view_qword;
        for (const Inst& in : insts_)
            if (in.op == Op::DxOp && (in.code == 139 || in.code == 140 || in.code == 78 || in.code == 79 || in.code == 179))
                if (auto v = root_view_of(in.operands.at(in.code == 179 ? 1 : 0)); v && !view_qword.count({v->uav, v->reg})) {
                    const uint32_t q = first_qword + uint32_t(view_qword.size());
                    view_qword[{v->uav, v->reg}] = q;
                    result.root_views.push_back({v->uav, v->reg, q * 8});
                }
        result.user_data_bytes = user_data ? kUserDataDwords * 4 : 0;
        for (const Inst& in : insts_)
            if (in.op == Op::PushU64 && in.code / 8 < first_qword + view_qword.size())
                throw Failure("push_u64 at byte " + std::to_string(in.code) + ", inside the user data or root views");
        if (!view_qword.empty()) push_qwords = std::max<uint32_t>(push_qwords, first_qword + uint32_t(view_qword.size()));
        auto push_variable = [&] {
            if (!push_var) {
                Vector<spv::Id> members;
                if (user_data) {
                    const spv::Id arr = sb.makeArrayType(sb.makeUintType(32), sb.makeUintConstant(kUserDataDwords), 4);
                    sb.addDecoration(arr, spv::DecorationArrayStride, 4); // a type of its own (stride given)
                    members.push_back(arr);
                }
                for (uint32_t q = first_qword; q < push_qwords; ++q) members.push_back(sb.makeUintType(64));
                if (push_qwords > first_qword) sb.addCapability(spv::CapabilityInt64);
                push_struct = sb.makeStructType(members, "Push");
                uint32_t m = 0;
                if (user_data) sb.addMemberDecoration(push_struct, m++, spv::DecorationOffset, 0);
                for (uint32_t q = first_qword; q < push_qwords; ++q)
                    sb.addMemberDecoration(push_struct, m++, spv::DecorationOffset, int(q * 8));
                sb.addDecoration(push_struct, spv::DecorationBlock);
                push_var = module.create_variable(spv::StorageClassPushConstant, push_struct, "push");
            }
            return push_var;
        };
        auto qword_member = [&](uint32_t q) { return (user_data ? 1 : 0) + (q - first_qword); };
        // A root view's push word; its address, and how many bytes from it are
        // in range (set_root_view_bounds).
        auto view_word = [&](ops::Writer& w, const RootView& view) {
            sb.addCapability(spv::CapabilityInt64);
            const spv::Id u64 = sb.makeUintType(64);
            const spv::Id p = w.op(spv::OpAccessChain, sb.makePointer(spv::StorageClassPushConstant, u64),
                                   {push_variable(), sb.makeUintConstant(qword_member(view_qword.at({view.uav, view.reg})))});
            return w.op(spv::OpLoad, u64, {p});
        };
        auto view_address = [&](ops::Writer& w, spv::Id word) {
            if (!root_view_bounds_) return word;
            const spv::Id u64 = sb.makeUintType(64);
            return w.op(spv::OpBitwiseAnd, u64, {word, sb.makeUint64Constant((uint64_t(1) << kRootViewAddressBits) - 1)});
        };
        auto view_limit = [&](ops::Writer& w, spv::Id word) {
            const spv::Id u32 = sb.makeUintType(32);
            if (!root_view_bounds_) return sb.makeUintConstant(kRootViewLimit);
            const spv::Id u64 = sb.makeUintType(64);
            const spv::Id units = w.op(spv::OpUConvert, u32,
                                       {w.op(spv::OpShiftRightLogical, u64, {word, sb.makeUint64Constant(kRootViewAddressBits)})});
            const spv::Id bytes = w.op(spv::OpShiftLeftLogical, u32, {units, sb.makeUintConstant(3)});
            const spv::Id cap = sb.makeUintConstant(kRootViewLimit);
            return w.op(spv::OpSelect, u32, {w.op(spv::OpULessThan, sb.makeBoolType(), {bytes, cap}), bytes, cap});
        };
        if (push_qwords * 8 > kPushBytes || result.user_data_bytes > kPushBytes)
            throw Failure("push data of " + std::to_string(std::max(push_qwords * 8, result.user_data_bytes)) +
                          " bytes, over the " + std::to_string(kPushBytes) + " there are");
        const spv::Id scope_wg = sb.makeUintConstant(spv::ScopeWorkgroup);
        const spv::Id sem_rmw = sb.makeUintConstant(spv::MemorySemanticsAcquireReleaseMask | spv::MemorySemanticsWorkgroupMemoryMask);
        const spv::Id sem_fail = sb.makeUintConstant(spv::MemorySemanticsAcquireMask | spv::MemorySemanticsWorkgroupMemoryMask);
        std::vector<Vector<Operation*>> block_ops(kept.size());
        std::vector<spv::Id> cond_ids(kept.size(), 0);
        for (uint32_t b : rpo) {
            auto& o = block_ops[size_t(new_index[b])];
            DxilWriter w(module, o);
            cur_writer = &w;
            cur_ops = &o;
            auto raw = [&](spv::Op opc, spv::Id type) {
                auto* x = type ? module.allocate_op(opc, module.allocate_id(), type) : module.allocate_op(opc);
                o.push_back(x);
                return x;
            };
            for (uint32_t ii : blocks_[b].body) {
                const Inst& in = insts_[ii];
                const auto& a = in.operands;
                spv::Id r = 0;
                switch (in.op) {
                case Op::Bin:
                    r = ops::emit_binary(w, op_type(in.type), in.code, id_of(a[0]), id_of(a[1]));
                    if (!r) throw Failure("binary operator " + std::to_string(in.code));
                    break;
                case Op::Cast: {
                    const Type from = type_of(a[0]);
                    if (lower_type(from) == lower_type(in.type)) { r = id_of(a[0]); break; } // a handle or no-op bitcast
                    r = ops::emit_cast(w, in.code, op_type(from), op_type(in.type), id_of(a[0]));
                    if (!r) throw Failure("cast " + std::to_string(in.code));
                    break;
                }
                case Op::Cmp:
                    r = ops::emit_compare(w, boolean, in.code, kind_of(type_of(a[0])), id_of(a[0]), id_of(a[1]));
                    if (!r) throw Failure("compare " + std::to_string(in.code));
                    break;
                case Op::Select: r = w.op(spv::OpSelect, lower_type(in.type), {id_of(a[0]), id_of(a[1]), id_of(a[2])}); break;
                case Op::Extract: {
                    auto* x = raw(spv::OpCompositeExtract, lower_type(in.type));
                    x->add_id(id_of(a[0]));
                    x->add_literal(in.code);
                    r = x->id;
                    break;
                }
                case Op::Gep: {
                    if (a.size() < 2 || a[1].kind != Value::Const || consts_[a[1].index].kind != Constant::Int ||
                        consts_[a[1].index].value != 0)
                        throw Failure("getelementptr whose first index is not 0");
                    auto* x = raw(spv::OpAccessChain, lower_type(in.type));
                    x->add_id(id_of(a[0]));
                    for (size_t k = 2; k < a.size(); ++k) x->add_id(id_of(a[k]));
                    r = x->id;
                    break;
                }
                case Op::Load: r = w.op(spv::OpLoad, lower_type(in.type), {id_of(a[0])}); break;
                case Op::Store: w.op(spv::OpStore, 0, {id_of(a[0]), id_of(a[1])}); break;
                case Op::AtomicRmw: {
                    const auto opc = ops::atomic_rmw(in.code);
                    if (!opc) throw Failure("atomicrmw " + std::to_string(in.code));
                    r = w.op(*opc, lower_type(in.type), {id_of(a[0]), scope_wg, sem_rmw, id_of(a[1])});
                    break;
                }
                case Op::CmpXchg: {
                    const TypeDef& st = types_.at(in.type.index);
                    const auto c = ops::emit_cmpxchg(w, lower_type(st.members.at(0)), boolean, id_of(a[0]), scope_wg, sem_rmw,
                                                     sem_fail, id_of(a[1]), id_of(a[2]));
                    r = w.op(spv::OpCompositeConstruct, lower_type(in.type), {c.old, c.success});
                    break;
                }
                case Op::InvocationId: {
                    const spv::Id uvec3 = sb.makeVectorType(sb.makeUintType(32), 3);
                    const spv::Id all = w.op(spv::OpLoad, uvec3, {gid_variable()});
                    auto* x = raw(spv::OpCompositeExtract, sb.makeUintType(32));
                    x->add_id(all);
                    x->add_literal(0);
                    r = x->id;
                    break;
                }
                case Op::PushU64: {
                    const spv::Id u64 = sb.makeUintType(64);
                    const spv::Id ptr = w.op(spv::OpAccessChain, sb.makePointer(spv::StorageClassPushConstant, u64),
                                             {push_variable(), sb.makeUintConstant(qword_member(in.code / 8))});
                    r = w.op(spv::OpLoad, u64, {ptr});
                    break;
                }
                case Op::LoadAddress:
                case Op::StoreAddress: {
                    const Type vt = in.op == Op::LoadAddress ? in.type : type_of(a[1]);
                    const TypeDef& vd = types_.at(vt.index);
                    if (vd.kind == TypeKind::Int && vd.bits == 1) throw Failure("an i1 load or store by address");
                    const spv::Id pt = sb.makePointer(spv::StorageClassPhysicalStorageBuffer, lower_type(vt));
                    const spv::Id p = w.op(spv::OpConvertUToPtr, pt, {id_of(a[0])});
                    auto* x = in.op == Op::LoadAddress ? raw(spv::OpLoad, lower_type(vt)) : raw(spv::OpStore, 0);
                    x->add_id(p);
                    if (in.op == Op::StoreAddress) x->add_id(id_of(a[1]));
                    x->add_literal(spv::MemoryAccessAlignedMask);
                    x->add_literal(in.code);
                    r = in.op == Op::LoadAddress ? x->id : 0;
                    break;
                }
                case Op::DxOp: {
                    if (!dx_op_accepts(in.code, in.type, a))
                        throw Failure("dx.op " + std::to_string(in.code) + ": only its scalar 32-bit form is supported");
                    if (!glsl) glsl = sb.import("GLSL.std.450");
                    const spv::Id rt = lower_type(in.type);
                    const spv::Id u32 = sb.makeUintType(32);
                    auto ext = [&](spv::Id type, uint32_t inst, std::initializer_list<spv::Id> args) {
                        auto* x = raw(spv::OpExtInst, type);
                        x->add_id(glsl);
                        x->add_literal(inst);
                        for (spv::Id v : args) x->add_id(v);
                        return x->id;
                    };
                    auto arg = [&](size_t k) { return id_of(a.at(k)); };
                    // The descriptor at a heap view's slot, loaded as `type`
                    // (an image or a sampler), NonUniform as the handle says.
                    auto heap_load = [&](const HeapView& v, spv::Id type) {
                        const HeapIds& h = heap_ids();
                        spv::Id heap = h.heap, stride = h.stride;
                        if (v.sampler) {
                            if (!sampler_heap) {
                                sampler_heap = module.create_untyped_variable(spv::StorageClassUniformConstant, 0, "samplers");
                                sb.addDecoration(sampler_heap, spv::DecorationBuiltIn, spv::BuiltInSamplerHeapEXT);
                                sampler_stride = sb.makeConstantSizeOfEXT(u32, sb.makeSamplerType());
                            }
                            heap = sampler_heap;
                            stride = sampler_stride;
                        }
                        spv::Id& arr = image_arrays[type];
                        if (!arr) {
                            arr = sb.makeRuntimeArray(type);
                            sb.addDecorationId(arr, spv::DecorationArrayStrideIdEXT, {stride});
                        }
                        const spv::Id slot = v.sampler ? id_of(v.slot) : clamp_heap_slot(w, id_of(v.slot));
                        const spv::Id desc = w.op(spv::OpUntypedAccessChainKHR, h.uc_ptr, {arr, heap, slot});
                        const spv::Id x = w.op(spv::OpLoad, type, {desc});
                        if (v.nonuniform) {
                            sb.addCapability(spv::CapabilityShaderNonUniform);
                            for (spv::Id id : {slot, desc, x})
                                if (nonuniform_ids.insert(id).second) sb.addDecoration(id, spv::DecorationNonUniform);
                        }
                        return x;
                    };
                    auto component_type = [&](const HeapView& v) {
                        const uint32_t ct = v.props1 & 0xff;
                        return (ct == 9 || ct == 13 || ct == 14) ? sb.makeFloatType(32) : ct == 4 ? sb.makeIntType(32) : u32;
                    };
                    // {4 x 32-bit, i32} from a 4-vector of `comp`, bitcast to the members' types.
                    auto res_ret = [&](spv::Id texel, spv::Id comp) {
                        const TypeDef& rd = types_.at(in.type.index);
                        spv::Id members[5];
                        for (uint32_t k = 0; k < 4; ++k) {
                            auto* x = raw(spv::OpCompositeExtract, comp);
                            x->add_id(texel);
                            x->add_literal(k);
                            const spv::Id mt = lower_type(rd.members[k]);
                            members[k] = mt == comp ? x->id : w.op(spv::OpBitcast, mt, {x->id});
                        }
                        members[4] = sb.makeUintConstant(0);
                        auto* c = raw(spv::OpCompositeConstruct, rt);
                        for (spv::Id m : members) c->add_id(m);
                        return c->id;
                    };
                    // A scalar, or a vector of `n` operands from `first`.
                    auto vec_of = [&](size_t first, uint32_t n, spv::Id scalar) {
                        if (n == 1) return id_of(a[first]);
                        std::vector<spv::Id> cs;
                        for (size_t k = 0; k < n; ++k) cs.push_back(id_of(a[first + k]));
                        auto* cc = raw(spv::OpCompositeConstruct, sb.makeVectorType(scalar, int(n)));
                        for (spv::Id c : cs) cc->add_id(c);
                        return cc->id;
                    };
                    switch (in.code) {
                    case 6: r = ext(rt, GLSLstd450FAbs, {arg(0)}); break;
                    case 7: r = ext(rt, GLSLstd450NClamp, {arg(0), sb.makeFloatConstant(0.0f), sb.makeFloatConstant(1.0f)}); break;
                    case 12: r = ext(rt, GLSLstd450Cos, {arg(0)}); break;
                    case 13: r = ext(rt, GLSLstd450Sin, {arg(0)}); break;
                    case 21: r = ext(rt, GLSLstd450Exp2, {arg(0)}); break;
                    case 22: r = ext(rt, GLSLstd450Fract, {arg(0)}); break;
                    case 23: r = ext(rt, GLSLstd450Log2, {arg(0)}); break;
                    case 24: r = ext(rt, GLSLstd450Sqrt, {arg(0)}); break;
                    case 25: r = ext(rt, GLSLstd450InverseSqrt, {arg(0)}); break;
                    case 26: r = ext(rt, GLSLstd450RoundEven, {arg(0)}); break;
                    case 27: r = ext(rt, GLSLstd450Floor, {arg(0)}); break;
                    case 28: r = ext(rt, GLSLstd450Ceil, {arg(0)}); break;
                    case 29: r = ext(rt, GLSLstd450Trunc, {arg(0)}); break;
                    case 30: r = w.op(spv::OpBitReverse, rt, {arg(0)}); break;
                    case 31: r = w.op(spv::OpBitCount, rt, {arg(0)}); break;
                    case 32: r = ext(rt, GLSLstd450FindILsb, {arg(0)}); break;
                    case 33:
                    case 34: {
                        // Counted from the top, as DXIL has it (dxil-spirv
                        // emit_find_high_bit_instruction): -1 stays -1.
                        const spv::Id msb = ext(u32, in.code == 33 ? GLSLstd450FindUMsb : GLSLstd450FindSMsb, {arg(0)});
                        const spv::Id none = w.op(spv::OpIEqual, boolean, {msb, sb.makeUintConstant(~0u)});
                        const spv::Id from_top = w.op(spv::OpISub, rt, {sb.makeUintConstant(31), msb});
                        r = w.op(spv::OpSelect, rt, {none, sb.makeUintConstant(~0u), from_top});
                        break;
                    }
                    case 35: r = ext(rt, GLSLstd450NMax, {arg(0), arg(1)}); break;
                    case 36: r = ext(rt, GLSLstd450NMin, {arg(0), arg(1)}); break;
                    case 39: r = ext(rt, GLSLstd450UMax, {arg(0), arg(1)}); break;
                    case 40: r = ext(rt, GLSLstd450UMin, {arg(0), arg(1)}); break;
                    case 46: r = ext(rt, GLSLstd450Fma, {arg(0), arg(1), arg(2)}); break;
                    case 101: {
                        const spv::Id v = w.op(spv::OpCompositeConstruct, sb.makeVectorType(u32, 2), {arg(0), arg(1)});
                        r = ext(rt, GLSLstd450PackDouble2x32, {v});
                        break;
                    }
                    case 102: {
                        // The result is DXIL's {i32, i32} struct.
                        const spv::Id v = ext(sb.makeVectorType(u32, 2), GLSLstd450UnpackDouble2x32, {arg(0)});
                        auto* lo = raw(spv::OpCompositeExtract, u32);
                        lo->add_id(v);
                        lo->add_literal(0);
                        auto* hi = raw(spv::OpCompositeExtract, u32);
                        hi->add_id(v);
                        hi->add_literal(1);
                        r = w.op(spv::OpCompositeConstruct, rt, {lo->id, hi->id});
                        break;
                    }
                    case 131: {
                        const spv::Id v = ext(sb.makeVectorType(sb.makeFloatType(32), 2), GLSLstd450UnpackHalf2x16, {arg(0)});
                        auto* x = raw(spv::OpCompositeExtract, rt);
                        x->add_id(v);
                        x->add_literal(0);
                        r = x->id;
                        break;
                    }
                    case 93:
                    case 94:
                    case 95: {
                        const auto which = in.code == 93 ? spv::BuiltInGlobalInvocationId
                                         : in.code == 94 ? spv::BuiltInWorkgroupId
                                                         : spv::BuiltInLocalInvocationId;
                        const spv::Id uvec3 = sb.makeVectorType(u32, 3);
                        const spv::Id all = w.op(spv::OpLoad, uvec3, {builtin(which, uvec3, "id3")});
                        auto* x = raw(spv::OpCompositeExtract, u32);
                        x->add_id(all);
                        x->add_literal(uint32_t(consts_.at(a[0].index).value));
                        r = x->id;
                        break;
                    }
                    case 96: r = w.op(spv::OpLoad, u32, {builtin(spv::BuiltInLocalInvocationIndex, u32, "lindex")}); break;
                    case 110:
                    case 111:
                    case 112:
                    case 113:
                    case 114:
                    case 115:
                    case 116:
                    case 117:
                    case 118:
                    case 119:
                    case 120:
                    case 121:
                    case 122:
                    case 123: {
                        // Subgroup operations at subgroup scope.
                        const spv::Id scope = sb.makeUintConstant(spv::ScopeSubgroup);
                        sb.addCapability(spv::CapabilityGroupNonUniform);
                        auto group = [&](spv::Op opc, spv::Id type, std::initializer_list<spv::Id> xs,
                                         int group_op = -1) {
                            auto* x = raw(opc, type);
                            x->add_id(scope);
                            if (group_op >= 0) x->add_literal(uint32_t(group_op));
                            for (spv::Id v : xs) x->add_id(v);
                            return x->id;
                        };
                        auto kval = [&](size_t i) { return consts_.at(a[i].index).value; };
                        const TypeKind vk = in.code >= 115 ? types_.at(type_of(a[0]).index).kind : TypeKind::Int;
                        const bool fp = vk == TypeKind::Float || vk == TypeKind::Double;
                        switch (in.code) {
                        case 110:
                            sb.addCapability(spv::CapabilityGroupNonUniform);
                            r = group(spv::OpGroupNonUniformElect, boolean, {});
                            break;
                        case 111: r = w.op(spv::OpLoad, u32, {builtin(spv::BuiltInSubgroupLocalInvocationId, u32, "lane")}); break;
                        case 112: r = w.op(spv::OpLoad, u32, {builtin(spv::BuiltInSubgroupSize, u32, "lanes")}); break;
                        case 113:
                        case 114:
                            sb.addCapability(spv::CapabilityGroupNonUniformVote);
                            r = group(in.code == 113 ? spv::OpGroupNonUniformAny : spv::OpGroupNonUniformAll, boolean, {arg(0)});
                            break;
                        case 115:
                            sb.addCapability(spv::CapabilityGroupNonUniformVote);
                            r = group(spv::OpGroupNonUniformAllEqual, boolean, {arg(0)});
                            break;
                        case 116: {
                            sb.addCapability(spv::CapabilityGroupNonUniformBallot);
                            const spv::Id uvec4 = sb.makeVectorType(u32, 4);
                            const spv::Id bits = group(spv::OpGroupNonUniformBallot, uvec4, {arg(0)});
                            spv::Id ms[4];
                            for (uint32_t k = 0; k < 4; ++k) {
                                auto* x = raw(spv::OpCompositeExtract, u32);
                                x->add_id(bits);
                                x->add_literal(k);
                                ms[k] = x->id;
                            }
                            auto* c = raw(spv::OpCompositeConstruct, rt); // after its members
                            for (spv::Id m : ms) c->add_id(m);
                            r = c->id;
                            break;
                        }
                        case 117:
                            sb.addCapability(spv::CapabilityGroupNonUniformShuffle);
                            r = group(spv::OpGroupNonUniformShuffle, rt, {arg(0), arg(1)});
                            break;
                        case 118:
                            sb.addCapability(spv::CapabilityGroupNonUniformBallot);
                            r = group(spv::OpGroupNonUniformBroadcastFirst, rt, {arg(0)});
                            break;
                        case 119:
                        case 121: {
                            sb.addCapability(spv::CapabilityGroupNonUniformArithmetic);
                            const bool uns = kval(2) == 1;
                            static const spv::Op fops[4] = {spv::OpGroupNonUniformFAdd, spv::OpGroupNonUniformFMul,
                                                            spv::OpGroupNonUniformFMin, spv::OpGroupNonUniformFMax};
                            const spv::Op iops[4] = {spv::OpGroupNonUniformIAdd, spv::OpGroupNonUniformIMul,
                                                     uns ? spv::OpGroupNonUniformUMin : spv::OpGroupNonUniformSMin,
                                                     uns ? spv::OpGroupNonUniformUMax : spv::OpGroupNonUniformSMax};
                            const auto k = size_t(kval(1));
                            r = group(fp ? fops[k] : iops[k], rt, {arg(0)},
                                      in.code == 119 ? spv::GroupOperationReduce : spv::GroupOperationExclusiveScan);
                            break;
                        }
                        case 120: {
                            sb.addCapability(spv::CapabilityGroupNonUniformArithmetic);
                            static const spv::Op ops[3] = {spv::OpGroupNonUniformBitwiseAnd, spv::OpGroupNonUniformBitwiseOr,
                                                           spv::OpGroupNonUniformBitwiseXor};
                            r = group(ops[kval(1)], rt, {arg(0)}, spv::GroupOperationReduce);
                            break;
                        }
                        case 122:
                            sb.addCapability(spv::CapabilityGroupNonUniformQuad);
                            r = group(spv::OpGroupNonUniformQuadBroadcast, rt, {arg(0), arg(1)});
                            break;
                        case 123:
                            sb.addCapability(spv::CapabilityGroupNonUniformQuad);
                            r = group(spv::OpGroupNonUniformQuadSwap, rt, {arg(0), sb.makeUintConstant(uint32_t(kval(1)))});
                            break;
                        }
                        break;
                    }
                    case 59: {
                        if (is_user_data_handle(a[0])) {
                            // User data, in push data: dwords row*4 .. row*4+3
                            // (the row clamped to the dwords there are).
                            const TypeDef& rd = types_.at(in.type.index);
                            const spv::Id row = ext(u32, GLSLstd450UMin, {id_of(a[1]), sb.makeUintConstant(kUserDataDwords / 4 - 1)});
                            const spv::Id first = w.op(spv::OpShiftLeftLogical, u32, {row, sb.makeUintConstant(2)});
                            const spv::Id u32_pc = sb.makePointer(spv::StorageClassPushConstant, u32);
                            spv::Id members[4];
                            for (uint32_t k = 0; k < 4; ++k) {
                                const spv::Id idx = k ? w.op(spv::OpIAdd, u32, {first, sb.makeUintConstant(k)}) : first;
                                const spv::Id v = w.op(spv::OpLoad, u32,
                                                       {w.op(spv::OpAccessChain, u32_pc, {push_variable(), sb.makeUintConstant(0), idx})});
                                const spv::Id mt = lower_type(rd.members[k]);
                                members[k] = mt == u32 ? v : w.op(spv::OpBitcast, mt, {v});
                            }
                            auto* c = raw(spv::OpCompositeConstruct, rt);
                            for (spv::Id m : members) c->add_id(m);
                            r = c->id;
                            break;
                        }
                        if (const auto v = heap_view_of(a[0]); v && v->kind == 13) {
                            // A constant buffer from the heap: a uniform
                            // buffer of up to 4096 rows (D3D12's 64 KiB).
                            const HeapIds& h = heap_ids();
                            if (!cbv_block) {
                                const spv::Id uvec4 = sb.makeVectorType(u32, 4);
                                const spv::Id rows = sb.makeArrayType(uvec4, sb.makeUintConstant(4096), 16);
                                sb.addDecoration(rows, spv::DecorationArrayStride, 16);
                                cbv_block = sb.makeStructType({rows}, "Constants");
                                sb.addDecoration(cbv_block, spv::DecorationBlock);
                                sb.addMemberDecoration(cbv_block, 0, spv::DecorationOffset, 0);
                                cbv_slots = sb.makeRuntimeArray(sb.makeBufferTypeEXT(spv::StorageClassUniform));
                                sb.addDecorationId(cbv_slots, spv::DecorationArrayStrideIdEXT, {h.stride});
                                cbv_ptr = sb.makeUntypedPointer(spv::StorageClassUniform);
                            }
                            const spv::Id slot = clamp_heap_slot(w, id_of(v->slot));
                            const spv::Id desc = w.op(spv::OpUntypedAccessChainKHR, h.uc_ptr, {cbv_slots, h.heap, slot});
                            const spv::Id buf = w.op(spv::OpBufferPointerEXT, cbv_ptr, {desc});
                            if (v->nonuniform) {
                                sb.addCapability(spv::CapabilityShaderNonUniform);
                                for (spv::Id id : {slot, desc, buf})
                                    if (nonuniform_ids.insert(id).second) sb.addDecoration(id, spv::DecorationNonUniform);
                            }
                            const spv::Id row = ext(u32, GLSLstd450UMin, {id_of(a[1]), sb.makeUintConstant(4095)});
                            const spv::Id uvec4 = sb.makeVectorType(u32, 4);
                            const spv::Id p = w.op(spv::OpUntypedAccessChainKHR, cbv_ptr, {cbv_block, buf, sb.makeUintConstant(0), row});
                            const spv::Id x = w.op(spv::OpLoad, uvec4, {p});
                            const TypeDef& rd = types_.at(in.type.index);
                            spv::Id members[4];
                            for (uint32_t k = 0; k < 4; ++k) {
                                auto* e = raw(spv::OpCompositeExtract, u32);
                                e->add_id(x);
                                e->add_literal(k);
                                const spv::Id mt = lower_type(rd.members[k]);
                                members[k] = mt == u32 ? e->id : w.op(spv::OpBitcast, mt, {e->id});
                            }
                            auto* c = raw(spv::OpCompositeConstruct, rt);
                            for (spv::Id m : members) c->add_id(m);
                            r = c->id;
                            break;
                        }
                        // Row `a[1]` (16 bytes) of the buffer at the handle's
                        // address, as four aligned 32-bit loads.
                        sb.addCapability(spv::CapabilityInt64);
                        const spv::Id u64 = sb.makeUintType(64);
                        spv::Id base = id_of(a[0]);
                        if (types_.at(type_of(a[0]).index).kind == TypeKind::Struct) {
                            auto* x = raw(spv::OpCompositeExtract, u64);
                            x->add_id(base);
                            x->add_literal(0);
                            base = x->id;
                        }
                        const spv::Id row = w.op(spv::OpUConvert, u64, {id_of(a[1])});
                        base = w.op(spv::OpIAdd, u64, {base, w.op(spv::OpIMul, u64, {row, sb.makeUint64Constant(16)})});
                        const TypeDef& rd = types_.at(in.type.index);
                        spv::Id members[4];
                        for (uint32_t k = 0; k < 4; ++k) {
                            const spv::Id mt = lower_type(rd.members[k]);
                            const spv::Id at = k ? w.op(spv::OpIAdd, u64, {base, sb.makeUint64Constant(4 * k)}) : base;
                            const spv::Id p = w.op(spv::OpConvertUToPtr,
                                                   sb.makePointer(spv::StorageClassPhysicalStorageBuffer, mt), {at});
                            auto* ld = raw(spv::OpLoad, mt);
                            ld->add_id(p);
                            ld->add_literal(spv::MemoryAccessAlignedMask);
                            ld->add_literal(4);
                            members[k] = ld->id;
                        }
                        auto* c = raw(spv::OpCompositeConstruct, rt);
                        for (spv::Id m : members) c->add_id(m);
                        r = c->id;
                        break;
                    }
                    case 216:
                    case 217:
                    case 218: r = w.op(spv::OpUndef, rt, {}); break; // resolved by their users
                    case 82: {
                        // discard: demote, so the quad's derivatives stay
                        // defined (as dxil-spirv); conditional unless constant.
                        const bool always = a[0].kind == Value::Const;
                        if (always && consts_.at(a[0].index).value == 0) break;
                        sb.addExtension("SPV_EXT_demote_to_helper_invocation");
                        sb.addCapability(spv::CapabilityDemoteToHelperInvocation);
                        auto* d = raw(spv::OpDemoteToHelperInvocation, 0);
                        if (!always) d->add_id(id_of(a[0]));
                        break;
                    }
                    case 221:
                        sb.addExtension("SPV_EXT_demote_to_helper_invocation");
                        sb.addCapability(spv::CapabilityDemoteToHelperInvocation);
                        r = w.op(spv::OpIsHelperInvocationEXT, boolean, {});
                        break;
                    case 81: {
                        // calculateLOD: OpImageQueryLod gives (clamped, unclamped).
                        const HeapView tv = *heap_view_of(a[0]);
                        const TexShape shape = *tex_shape(tv.kind);
                        const spv::Id f32 = sb.makeFloatType(32);
                        const spv::Id img_t =
                            sb.makeImageType(component_type(tv), shape.dim, false, shape.arrayed, false, 1, spv::ImageFormatUnknown);
                        if (shape.dim == spv::Dim1D) sb.addCapability(spv::CapabilitySampled1D);
                        if (shape.dim == spv::DimCube && shape.arrayed) sb.addCapability(spv::CapabilitySampledCubeArray);
                        sb.addCapability(spv::CapabilityImageQuery);
                        const spv::Id img = heap_load(tv, img_t);
                        spv::Id smp;
                        if (const auto reg = static_sampler_of(a[1])) {
                            spv::Id& var = static_sampler_vars[*reg];
                            if (!var) {
                                var = module.create_variable(spv::StorageClassUniformConstant, sb.makeSamplerType(),
                                                             ("s" + std::to_string(*reg)).c_str());
                                sb.addDecoration(var, spv::DecorationDescriptorSet, 0);
                                sb.addDecoration(var, spv::DecorationBinding, int(*reg));
                                result.static_samplers.push_back(*reg);
                            }
                            smp = w.op(spv::OpLoad, sb.makeSamplerType(), {var});
                        } else {
                            smp = heap_load(*heap_view_of(a[1]), sb.makeSamplerType());
                        }
                        const spv::Id si = w.op(spv::OpSampledImage, sb.makeSampledImageType(img_t), {img, smp});
                        const uint32_t g = shape.coords - (shape.arrayed ? 1 : 0);
                        const spv::Id lod = w.op(spv::OpImageQueryLod, sb.makeVectorType(f32, 2), {si, vec_of(2, g, f32)});
                        const bool clamped = consts_.at(a[5].index).value != 0;
                        auto* x = raw(spv::OpCompositeExtract, f32);
                        x->add_id(lod);
                        x->add_literal(clamped ? 0u : 1u);
                        r = x->id;
                        break;
                    }
                    case 60:
                    case 61:
                    case 62:
                    case 63:
                    case 65:
                    case 73: {
                        // Sampling: the texture and sampler from the heaps,
                        // explicit level (sampleLevel, sampleCmpLevelZero),
                        // gradients (sampleGrad), or a gather; constant offsets.
                        const HeapView tv = *heap_view_of(a[0]);
                        const TexShape shape = *tex_shape(tv.kind);
                        const spv::Id comp = component_type(tv), f32 = sb.makeFloatType(32);
                        const spv::Id img_t =
                            sb.makeImageType(comp, shape.dim, false, shape.arrayed, false, 1, spv::ImageFormatUnknown);
                        if (shape.dim == spv::Dim1D) sb.addCapability(spv::CapabilitySampled1D);
                        if (shape.dim == spv::DimCube && shape.arrayed) sb.addCapability(spv::CapabilitySampledCubeArray);
                        const spv::Id img = heap_load(tv, img_t);
                        spv::Id smp;
                        if (const auto reg = static_sampler_of(a[1])) {
                            // An immediate sampler: set 0, binding = register.
                            spv::Id& var = static_sampler_vars[*reg];
                            if (!var) {
                                var = module.create_variable(spv::StorageClassUniformConstant, sb.makeSamplerType(),
                                                             ("s" + std::to_string(*reg)).c_str());
                                sb.addDecoration(var, spv::DecorationDescriptorSet, 0);
                                sb.addDecoration(var, spv::DecorationBinding, int(*reg));
                                result.static_samplers.push_back(*reg);
                            }
                            smp = w.op(spv::OpLoad, sb.makeSamplerType(), {var});
                        } else {
                            smp = heap_load(*heap_view_of(a[1]), sb.makeSamplerType());
                        }
                        const spv::Id si = w.op(spv::OpSampledImage, sb.makeSampledImageType(img_t), {img, smp});
                        const spv::Id coord = vec_of(2, shape.coords, f32);
                        // Constant offsets (undef: 0), if any is given.
                        spv::Id offset = 0;
                        const uint32_t noff = std::min<uint32_t>(shape.offsets, in.code == 73 ? 2 : 3);
                        bool any_offset = false;
                        Vector<spv::Id> offs;
                        for (uint32_t k = 0; k < noff; ++k) {
                            const Constant& c = consts_.at(a[6 + k].index);
                            const int64_t off = c.kind == Constant::Int ? c.value : 0;
                            any_offset = any_offset || off != 0;
                            offs.push_back(sb.makeIntConstant(int32_t(off)));
                        }
                        if (any_offset) {
                            const spv::Id i32t = sb.makeIntType(32);
                            offset = noff == 1 ? offs[0] : sb.makeCompositeConstant(sb.makeVectorType(i32t, int(noff)), offs);
                        }
                        const spv::Id vec4 = sb.makeVectorType(comp, 4);
                        Operation* op = nullptr;
                        uint32_t mask = 0;
                        std::vector<spv::Id> operands;
                        if (in.code == 60 || in.code == 61) {
                            op = raw(spv::OpImageSampleImplicitLod, vec4);
                            op->add_id(si);
                            op->add_id(coord);
                            if (in.code == 61) {
                                mask = spv::ImageOperandsBiasMask;
                                operands.push_back(arg(9));
                            }
                        } else if (in.code == 62) {
                            op = raw(spv::OpImageSampleExplicitLod, vec4);
                            op->add_id(si);
                            op->add_id(coord);
                            mask = spv::ImageOperandsLodMask;
                            operands.push_back(arg(9));
                        } else if (in.code == 63) {
                            const uint32_t g = shape.coords - (shape.arrayed ? 1 : 0);
                            const spv::Id ddx = vec_of(9, g, f32), ddy = vec_of(12, g, f32);
                            op = raw(spv::OpImageSampleExplicitLod, vec4);
                            op->add_id(si);
                            op->add_id(coord);
                            mask = spv::ImageOperandsGradMask;
                            operands = {ddx, ddy};
                        } else if (in.code == 65) {
                            op = raw(spv::OpImageSampleDrefExplicitLod, comp);
                            op->add_id(si);
                            op->add_id(coord);
                            op->add_id(arg(9));
                            mask = spv::ImageOperandsLodMask;
                            operands.push_back(sb.makeFloatConstant(0.0f));
                        } else {
                            op = raw(spv::OpImageGather, vec4);
                            op->add_id(si);
                            op->add_id(coord);
                            op->add_id(sb.makeUintConstant(uint32_t(consts_.at(a[8].index).value)));
                        }
                        if (offset) {
                            mask |= spv::ImageOperandsConstOffsetMask;
                            operands.push_back(offset);
                        }
                        if (in.code == 60 || in.code == 61 || in.code == 63) {
                            // A clamp: MinLod (none if undef or constant 0).
                            const Value clamp = a[in.code == 61 ? 10 : in.code == 60 ? 9 : 15];
                            const bool none = clamp.kind == Value::Const &&
                                              (consts_.at(clamp.index).kind == Constant::Undef ||
                                               (consts_.at(clamp.index).kind == Constant::FloatBits && consts_.at(clamp.index).value == 0));
                            if (!none) {
                                sb.addCapability(spv::CapabilityMinLod);
                                mask |= spv::ImageOperandsMinLodMask;
                                operands.push_back(id_of(clamp));
                            }
                        }
                        if (mask) {
                            op->add_literal(mask);
                            for (spv::Id x : operands) op->add_id(x);
                        }
                        spv::Id texel = op->id;
                        if (in.code == 65) texel = w.op(spv::OpCompositeConstruct, vec4, {texel, texel, texel, texel});
                        r = res_ret(texel, comp);
                        break;
                    }
                    case 72: {
                        // getDimensions: sizes, then (textures) the level count.
                        const HeapView v = *heap_view_of(a[0]);
                        if (v.kind == 11) {
                            // A raw buffer: its bytes, a whole number of dwords.
                            const spv::Id bytes = w.op(spv::OpShiftLeftLogical, u32,
                                                       {heap_words(heap_buffer(a[0])), sb.makeUintConstant(2)});
                            const spv::Id zero = sb.makeUintConstant(0);
                            r = w.op(spv::OpCompositeConstruct, rt, {bytes, zero, zero, zero});
                            break;
                        }
                        sb.addCapability(spv::CapabilityImageQuery);
                        const bool buffer = v.kind == 10;
                        const TexShape shape = buffer ? TexShape{spv::DimBuffer, 1, false, 0} : *tex_shape(v.kind);
                        const spv::Id img_t = sb.makeImageType(component_type(v), shape.dim, false, shape.arrayed, false,
                                                               v.uav ? 2 : 1, spv::ImageFormatUnknown);
                        if (buffer) sb.addCapability(v.uav ? spv::CapabilityImageBuffer : spv::CapabilitySampledBuffer);
                        if (shape.dim == spv::Dim1D) sb.addCapability(v.uav ? spv::CapabilityImage1D : spv::CapabilitySampled1D);
                        if (shape.dim == spv::DimCube && shape.arrayed)
                            sb.addCapability(v.uav ? spv::CapabilityImageCubeArray : spv::CapabilitySampledCubeArray);
                        const spv::Id img = heap_load(v, img_t);
                        // Size components: cubes give width and height (and cubes).
                        const uint32_t n = shape.dim == spv::DimCube ? (shape.arrayed ? 3 : 2) : shape.coords;
                        const spv::Id size_t_ = n == 1 ? u32 : sb.makeVectorType(u32, int(n));
                        const bool lod = !v.uav && !buffer;
                        const spv::Id size = lod ? w.op(spv::OpImageQuerySizeLod, size_t_, {img, arg(1)})
                                                 : w.op(spv::OpImageQuerySize, size_t_, {img});
                        spv::Id members[4];
                        for (uint32_t k = 0; k < 3; ++k) {
                            if (k >= n) {
                                members[k] = sb.makeUintConstant(0);
                            } else if (n == 1) {
                                members[k] = size;
                            } else {
                                auto* x = raw(spv::OpCompositeExtract, u32);
                                x->add_id(size);
                                x->add_literal(k);
                                members[k] = x->id;
                            }
                        }
                        members[3] = lod ? w.op(spv::OpImageQueryLevels, u32, {img}) : sb.makeUintConstant(0);
                        auto* c = raw(spv::OpCompositeConstruct, rt);
                        for (spv::Id m : members) c->add_id(m);
                        r = c->id;
                        break;
                    }
                    case 66:
                    case 67:
                    case 68:
                    case 69: {
                        // A texel buffer (68/69) or texture (66/67) from the
                        // heap: sampled (SRV) or storage (UAV), the component
                        // type the handle says.
                        const HeapView v = *heap_view_of(a[0]);
                        const bool buffer = in.code == 68 || in.code == 69, load = in.code == 66 || in.code == 68;
                        const spv::Id comp = component_type(v);
                        const TexShape shape = buffer ? TexShape{spv::DimBuffer, 1, false} : *tex_shape(v.kind);
                        const spv::Id img_t = sb.makeImageType(comp, shape.dim, false, shape.arrayed, false,
                                                               v.uav ? 2 : 1, spv::ImageFormatUnknown);
                        if (buffer) sb.addCapability(v.uav ? spv::CapabilityImageBuffer : spv::CapabilitySampledBuffer);
                        if (shape.dim == spv::Dim1D) sb.addCapability(v.uav ? spv::CapabilityImage1D : spv::CapabilitySampled1D);
                        if (v.uav) {
                            sb.addCapability(load ? spv::CapabilityStorageImageReadWithoutFormat
                                                  : spv::CapabilityStorageImageWriteWithoutFormat);
                        }
                        const spv::Id img = heap_load(v, img_t);
                        const spv::Id vec4 = sb.makeVectorType(comp, 4);
                        // The coordinate: a scalar or a vector of the first `coords` operands.
                        spv::Id coord = 0;
                        if (buffer) {
                            coord = id_of(a[1]);
                        } else {
                            coord = vec_of(in.code == 66 ? 2 : 1, shape.coords, u32);
                        }
                        if (load) {
                            spv::Id texel;
                            if (v.uav) {
                                texel = w.op(spv::OpImageRead, vec4, {img, coord});
                            } else if (buffer) {
                                texel = w.op(spv::OpImageFetch, vec4, {img, coord});
                            } else {
                                auto* f = raw(spv::OpImageFetch, vec4);
                                f->add_id(img);
                                f->add_id(coord);
                                f->add_literal(spv::ImageOperandsLodMask);
                                f->add_id(id_of(a[1]));
                                texel = f->id;
                            }
                            r = res_ret(texel, comp);
                        } else {
                            spv::Id comps[4];
                            const size_t v0 = buffer ? 3 : 4; // bufferStore: h, i, _, v; textureStore: h, c0-c2, v
                            for (uint32_t k = 0; k < 4; ++k) {
                                const spv::Id x = id_of(a[v0 + k]);
                                comps[k] = lower_type(type_of(a[v0 + k])) == comp ? x : w.op(spv::OpBitcast, comp, {x});
                            }
                            const spv::Id texel = w.op(spv::OpCompositeConstruct, vec4, {comps[0], comps[1], comps[2], comps[3]});
                            auto* st = raw(spv::OpImageWrite, 0);
                            st->add_id(img);
                            st->add_id(coord);
                            st->add_id(texel);
                        }
                        break;
                    }
                    case 178: {
                        // A ray query object (as dxil-spirv: a Private variable).
                        sb.addExtension("SPV_KHR_ray_query");
                        sb.addCapability(spv::CapabilityRayQueryKHR);
                        const spv::Id var = module.create_variable(spv::StorageClassPrivate, sb.makeRayQueryType(),
                                                                   ("rq" + std::to_string(ray_queries.size())).c_str());
                        ray_queries[ii] = {var, uint32_t(consts_.at(a[0].index).value)};
                        r = sb.makeUintConstant(0); // the handle itself is never read
                        break;
                    }
                    case 179: case 180: case 181: case 182: case 183: case 184: case 185: case 190: case 191: case 192:
                    case 193: case 194: case 195: case 196: case 197: case 198: case 199: case 200: case 201: case 202:
                    case 203: case 204: case 205: case 206: case 207: case 208: case 209: case 210: case 211: case 212:
                    case 214: case 215: {
                        const auto [rq, const_flags] = ray_queries.at(a[0].index);
                        const spv::Id f32 = sb.makeFloatType(32);
                        auto vec3 = [&](size_t at) {
                            return w.op(spv::OpCompositeConstruct, sb.makeVectorType(f32, 3), {arg(at), arg(at + 1), arg(at + 2)});
                        };
                        if (in.code == 179) {
                            // traceRayInline(q, as, flags, mask, origin, tmin, direction, tmax);
                            // the allocation's constant flags are or'ed in.
                            const spv::Id as_t = sb.makeAccelerationStructureType();
                            spv::Id as;
                            if (auto view = root_view_of(a[1])) {
                                as = w.op(spv::OpConvertUToAccelerationStructureKHR, as_t, {view_address(w, view_word(w, *view))});
                            } else {
                                as = heap_load(*heap_view_of(a[1]), as_t);
                            }
                            spv::Id flags = arg(2);
                            if (const_flags) flags = w.op(spv::OpBitwiseOr, u32, {flags, sb.makeUintConstant(const_flags)});
                            const spv::Id operands[] = {rq, as, flags, arg(3), vec3(4), arg(7), vec3(8), arg(11)};
                            auto* init = raw(spv::OpRayQueryInitializeKHR, 0); // after its operands
                            for (spv::Id x : operands) init->add_id(x);
                            break;
                        }
                        if (in.code == 181 || in.code == 182 || in.code == 183) {
                            auto* op = raw(in.code == 181 ? spv::OpRayQueryTerminateKHR
                                           : in.code == 182 ? spv::OpRayQueryConfirmIntersectionKHR
                                                            : spv::OpRayQueryGenerateIntersectionKHR, 0);
                            op->add_id(rq);
                            if (in.code == 183) op->add_id(arg(1));
                            break;
                        }
                        if (in.code == 180) { r = w.op(spv::OpRayQueryProceedKHR, boolean, {rq}); break; }
                        // Getters: (opcode, candidate 0 / committed 1, or -1 for none, vector size).
                        struct G { spv::Op op; int which; uint32_t n; };
                        static const std::map<uint32_t, G> getters = {
                            {184, {spv::OpRayQueryGetIntersectionTypeKHR, 1, 1}},
                            {185, {spv::OpRayQueryGetIntersectionTypeKHR, 0, 1}},
                            {190, {spv::OpRayQueryGetIntersectionCandidateAABBOpaqueKHR, -1, 1}},
                            {191, {spv::OpRayQueryGetIntersectionFrontFaceKHR, 0, 1}},
                            {192, {spv::OpRayQueryGetIntersectionFrontFaceKHR, 1, 1}},
                            {193, {spv::OpRayQueryGetIntersectionBarycentricsKHR, 0, 2}},
                            {194, {spv::OpRayQueryGetIntersectionBarycentricsKHR, 1, 2}},
                            {195, {spv::OpRayQueryGetRayFlagsKHR, -1, 1}},
                            {196, {spv::OpRayQueryGetWorldRayOriginKHR, -1, 3}},
                            {197, {spv::OpRayQueryGetWorldRayDirectionKHR, -1, 3}},
                            {198, {spv::OpRayQueryGetRayTMinKHR, -1, 1}},
                            {199, {spv::OpRayQueryGetIntersectionTKHR, 0, 1}},
                            {200, {spv::OpRayQueryGetIntersectionTKHR, 1, 1}},
                            {201, {spv::OpRayQueryGetIntersectionInstanceIdKHR, 0, 1}},
                            {202, {spv::OpRayQueryGetIntersectionInstanceCustomIndexKHR, 0, 1}},
                            {203, {spv::OpRayQueryGetIntersectionGeometryIndexKHR, 0, 1}},
                            {204, {spv::OpRayQueryGetIntersectionPrimitiveIndexKHR, 0, 1}},
                            {205, {spv::OpRayQueryGetIntersectionObjectRayOriginKHR, 0, 3}},
                            {206, {spv::OpRayQueryGetIntersectionObjectRayDirectionKHR, 0, 3}},
                            {207, {spv::OpRayQueryGetIntersectionInstanceIdKHR, 1, 1}},
                            {208, {spv::OpRayQueryGetIntersectionInstanceCustomIndexKHR, 1, 1}},
                            {209, {spv::OpRayQueryGetIntersectionGeometryIndexKHR, 1, 1}},
                            {210, {spv::OpRayQueryGetIntersectionPrimitiveIndexKHR, 1, 1}},
                            {211, {spv::OpRayQueryGetIntersectionObjectRayOriginKHR, 1, 3}},
                            {212, {spv::OpRayQueryGetIntersectionObjectRayDirectionKHR, 1, 3}},
                            {214, {spv::OpRayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetKHR, 0, 1}},
                            {215, {spv::OpRayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetKHR, 1, 1}},
                        };
                        const G g = getters.at(in.code);
                        // Scalar results: bool for 190-192, float for T and
                        // tmin, else u32; vectors are float.
                        const bool is_bool = in.code >= 190 && in.code <= 192;
                        const bool is_float = g.n > 1 || in.code == 198 || in.code == 199 || in.code == 200;
                        const spv::Id st = is_bool ? boolean : is_float ? f32 : u32;
                        const spv::Id t = g.n == 1 ? st : sb.makeVectorType(f32, int(g.n));
                        auto* op = raw(g.op, t);
                        op->add_id(rq);
                        if (g.which >= 0) op->add_id(sb.makeUintConstant(uint32_t(g.which)));
                        spv::Id x = op->id;
                        if (g.n > 1) {
                            auto* e = raw(spv::OpCompositeExtract, f32);
                            e->add_id(x);
                            e->add_literal(uint32_t(consts_.at(a[1].index).value));
                            x = e->id;
                        }
                        if (!is_bool && !is_float && lower_type(in.type) != u32) x = w.op(spv::OpBitcast, rt, {x});
                        r = x;
                        break;
                    }
                    case 168: {
                        auto* m = raw(spv::OpSetMeshOutputsEXT, 0);
                        m->add_id(arg(0));
                        m->add_id(arg(1));
                        break;
                    }
                    case 169: {
                        // The primitive's three vertex indices.
                        const spv::Id uv3 = sb.makeVectorType(u32, 3);
                        if (!mesh_indices) {
                            mesh_indices = module.create_variable(spv::StorageClassOutput,
                                                                  sb.makeArrayType(uv3, sb.makeUintConstant(mesh_primitives_), 0),
                                                                  "indices");
                            sb.addDecoration(mesh_indices, spv::DecorationBuiltIn, spv::BuiltInPrimitiveTriangleIndicesEXT);
                            module.register_builtin_shader_output(mesh_indices, spv::BuiltInPrimitiveTriangleIndicesEXT);
                        }
                        auto asu = [&](size_t k) {
                            const spv::Id x = arg(k);
                            return lower_type(type_of(a[k])) == u32 ? x : w.op(spv::OpBitcast, u32, {x});
                        };
                        const spv::Id tri = w.op(spv::OpCompositeConstruct, uv3, {asu(1), asu(2), asu(3)});
                        const spv::Id ptr = w.op(spv::OpAccessChain, sb.makePointer(spv::StorageClassOutput, uv3), {mesh_indices, arg(0)});
                        auto* st = raw(spv::OpStore, 0);
                        st->add_id(ptr);
                        st->add_id(tri);
                        break;
                    }
                    case 4:
                    case 5:
                    case 171:
                    case 137: {
                        // Stage inputs and outputs (S8): one variable per
                        // signature element; varyings at Location = row,
                        // Component = column; system values as built-ins.
                        const bool input = in.code == 4 || in.code == 137;
                        // attributeAtVertex: the input is an array of the
                        // triangle's three vertices' values (PerVertexKHR).
                        const bool at_vertex = in.code == 137;
                        // A mesh program's outputs are arrays, one entry per vertex.
                        const bool per_vertex = in.code == 171;
                        auto arrayed = [&](spv::Id t) {
                            return per_vertex ? sb.makeArrayType(t, sb.makeUintConstant(mesh_vertices_), 0) : t;
                        };
                        const auto id = uint32_t(consts_.at(a[0].index).value);
                        const SigElement& e = (input ? sig_in_ : sig_out_).at(id);
                        const bool per_vertex_in = input && per_vertex_inputs.count(id);
                        if (per_vertex_in && !at_vertex) throw Failure("a pixel input read both per vertex and interpolated");
                        const auto col = uint32_t(consts_.at(a[2].index).value);
                        const spv::Id f32 = sb.makeFloatType(32);
                        const spv::Id ct = e.comp == 9 ? f32 : e.comp == 4 ? sb.makeIntType(32) : u32;
                        const spv::StorageClass sc = input ? spv::StorageClassInput : spv::StorageClassOutput;
                        spv::Id& var = io_vars[{input, id}];
                        auto builtin_var = [&](spv::BuiltIn which, spv::Id type) {
                            const spv::Id v = module.create_variable(sc, arrayed(type), e.name.c_str());
                            sb.addDecoration(v, spv::DecorationBuiltIn, which);
                            // An output position is invariant (as DXVK does by default): a
                            // depth pre-pass and a later pass drawing the same geometry with
                            // EQUAL / GREATER_EQUAL need bit-identical depths, which drivers
                            // only promise between pipelines when the position is invariant.
                            if (!input && which == spv::BuiltInPosition) sb.addDecoration(v, spv::DecorationInvariant);
                            if (input) module.register_builtin_shader_input(v, which);
                            else module.register_builtin_shader_output(v, which);
                            return v;
                        };
                        // The element's value type and the component read or written.
                        spv::Id vt = ct;
                        uint32_t width = e.cols, at = col;
                        bool flip_w = false;
                        switch (e.kind) {
                        case 0:
                            if (!var) {
                                vt = width == 1 ? ct : sb.makeVectorType(ct, int(width));
                                const spv::Id decl = per_vertex_in ? sb.makeArrayType(vt, sb.makeUintConstant(3), 0) : arrayed(vt);
                                var = module.create_variable(sc, decl, (e.name + std::to_string(e.index)).c_str());
                                sb.addDecoration(var, spv::DecorationLocation, e.row);
                                if (per_vertex_in) {
                                    sb.addExtension("SPV_KHR_fragment_shader_barycentric");
                                    sb.addCapability(spv::CapabilityFragmentBarycentricKHR);
                                    sb.addDecoration(var, spv::DecorationPerVertexKHR);
                                }
                                // Always, so relocate can move it to any column.
                                sb.addDecoration(var, spv::DecorationComponent, int(e.col));
                                if (input && stage == Stage::Pixel && !per_vertex_in) {
                                    // DXIL modes: 1 constant, 2 linear, 3 centroid,
                                    // 4 noperspective, 5 + centroid, 6 sample, 7 + sample.
                                    if (e.interp == 1 || e.comp != 9) sb.addDecoration(var, spv::DecorationFlat);
                                    if (e.interp == 4 || e.interp == 5 || e.interp == 7)
                                        sb.addDecoration(var, spv::DecorationNoPerspective);
                                    if (e.interp == 3 || e.interp == 5) sb.addDecoration(var, spv::DecorationCentroid);
                                    if (e.interp == 6 || e.interp == 7) {
                                        sb.addCapability(spv::CapabilitySampleRateShading);
                                        sb.addDecoration(var, spv::DecorationSample);
                                    }
                                }
                                result.varyings.push_back({input, e.name, e.index, var, uint32_t(e.row), e.col});
                            }
                            break;
                        case 1:
                        case 2: {
                            // D3D12's ids start at 0: Vulkan's index less its base.
                            sb.addCapability(spv::CapabilityDrawParameters);
                            const bool vid = e.kind == 1;
                            const spv::Id idx = w.op(spv::OpLoad, u32, {builtin(vid ? spv::BuiltInVertexIndex : spv::BuiltInInstanceIndex, u32,
                                                                                vid ? "vindex" : "iindex")});
                            const spv::Id base = w.op(spv::OpLoad, u32, {builtin(vid ? spv::BuiltInBaseVertex : spv::BuiltInBaseInstance, u32,
                                                                                 vid ? "vbase" : "ibase")});
                            r = w.op(spv::OpISub, u32, {idx, base});
                            if (lower_type(in.type) != u32) r = w.op(spv::OpBitcast, rt, {r});
                            break;
                        }
                        case 3:
                            vt = sb.makeVectorType(f32, 4);
                            width = 4;
                            at = e.col + col;
                            if (!var) var = builtin_var(input ? spv::BuiltInFragCoord : spv::BuiltInPosition, vt);
                            flip_w = input && at == 3; // SV_Position.w is 1/FragCoord.w
                            break;
                        case 6:
                        case 7: {
                            // Clip (cull) distances: one ClipDistance
                            // (CullDistance) array for all the elements, in index order.
                            const bool cull = e.kind == 7;
                            sb.addCapability(cull ? spv::CapabilityCullDistance : spv::CapabilityClipDistance);
                            const auto [start, total] = clip_place(input ? sig_in_ : sig_out_, e);
                            vt = sb.makeArrayType(f32, sb.makeUintConstant(total), 0);
                            width = total;
                            at = start + col;
                            if (!var) {
                                spv::Id& shared = clip_var[(cull ? 2 : 0) + (input ? 1 : 0)];
                                if (!shared) shared = builtin_var(cull ? spv::BuiltInCullDistance : spv::BuiltInClipDistance, vt);
                                var = shared;
                            }
                            break;
                        }
                        case 28: {
                            // Barycentrics: the weights of vertices 0-2.
                            sb.addExtension("SPV_KHR_fragment_shader_barycentric");
                            sb.addCapability(spv::CapabilityFragmentBarycentricKHR);
                            vt = sb.makeVectorType(f32, 3);
                            width = 3;
                            at = e.col + col;
                            if (!var)
                                var = builtin_var(e.interp == 4 ? spv::BuiltInBaryCoordNoPerspKHR : spv::BuiltInBaryCoordKHR, vt);
                            break;
                        }
                        case 13: {
                            const spv::Id ff = w.op(spv::OpLoad, boolean, {builtin(spv::BuiltInFrontFacing, boolean, "front")});
                            r = w.op(spv::OpSelect, u32, {ff, sb.makeUintConstant(~0u), sb.makeUintConstant(0)});
                            if (lower_type(in.type) != u32) r = w.op(spv::OpBitcast, rt, {r});
                            break;
                        }
                        case 16:
                            // Target n: Location n, its components from column 0.
                            width = e.col + e.cols;
                            at = e.col + col;
                            vt = width == 1 ? ct : sb.makeVectorType(ct, int(width));
                            if (!var) {
                                var = module.create_variable(sc, vt, ("target" + std::to_string(e.index)).c_str());
                                sb.addDecoration(var, spv::DecorationLocation, int(e.index));
                            }
                            break;
                        case 17:
                        case 18:
                        case 19:
                            width = 1;
                            at = 0;
                            if (!var) var = builtin_var(spv::BuiltInFragDepth, f32);
                            break;
                        default: break;
                        }
                        if (e.kind == 1 || e.kind == 2 || e.kind == 13) break;
                        const spv::Id comp_t = e.kind == 3 || e.kind == 6 || e.kind == 7 || (e.kind >= 17 && e.kind <= 19) || e.kind == 28 ? f32 : ct;
                        spv::Id ptr = var;
                        if (per_vertex_in) {
                            const spv::Id vtx = sb.makeUintConstant(uint32_t(consts_.at(a[3].index).value));
                            ptr = width == 1 ? w.op(spv::OpAccessChain, sb.makePointer(sc, comp_t), {var, vtx})
                                             : w.op(spv::OpAccessChain, sb.makePointer(sc, comp_t), {var, vtx, sb.makeUintConstant(at)});
                        } else if (per_vertex && width == 1 && e.kind != 6 && e.kind != 7)
                            ptr = w.op(spv::OpAccessChain, sb.makePointer(sc, comp_t), {var, arg(4)});
                        else if (per_vertex)
                            ptr = w.op(spv::OpAccessChain, sb.makePointer(sc, comp_t), {var, arg(4), sb.makeUintConstant(at)});
                        else if (width > 1 || e.kind == 6 || e.kind == 7)
                            ptr = w.op(spv::OpAccessChain, sb.makePointer(sc, comp_t), {var, sb.makeUintConstant(at)});
                        if (input) {
                            spv::Id x = w.op(spv::OpLoad, comp_t, {ptr});
                            if (flip_w) x = w.op(spv::OpFDiv, f32, {sb.makeFloatConstant(1.0f), x});
                            r = lower_type(in.type) == comp_t ? x : w.op(spv::OpBitcast, rt, {x});
                        } else {
                            const spv::Id v = id_of(a[3]);
                            const spv::Id x = lower_type(type_of(a[3])) == comp_t ? v : w.op(spv::OpBitcast, comp_t, {v});
                            auto* st = raw(spv::OpStore, 0);
                            st->add_id(ptr);
                            st->add_id(x);
                        }
                        break;
                    }
                    case 80: {
                        // As dxil-spirv: a control barrier at group scope if
                        // the threads sync, with the memory the flags fence.
                        const auto flags = uint32_t(consts_.at(a[0].index).value);
                        const bool uav = flags & 6, tgsm = flags & 8;
                        const spv::Scope mem_scope = (flags & 2) ? spv::ScopeDevice : spv::ScopeWorkgroup;
                        uint32_t sem = 0;
                        if (uav) sem |= uint32_t(spv::MemorySemanticsUniformMemoryMask | spv::MemorySemanticsImageMemoryMask);
                        if (tgsm) sem |= uint32_t(spv::MemorySemanticsWorkgroupMemoryMask);
                        if (sem) sem |= uint32_t(spv::MemorySemanticsAcquireReleaseMask);
                        if (flags & 1) {
                            auto* x = raw(spv::OpControlBarrier, 0);
                            x->add_id(sb.makeUintConstant(spv::ScopeWorkgroup));
                            x->add_id(sb.makeUintConstant(mem_scope));
                            x->add_id(sb.makeUintConstant(sem));
                        } else if (sem) {
                            auto* x = raw(spv::OpMemoryBarrier, 0);
                            x->add_id(sb.makeUintConstant(mem_scope));
                            x->add_id(sb.makeUintConstant(sem));
                        }
                        break;
                    }
                    case 78:
                    case 79: {
                        // Atomics at device scope, relaxed (D3D12's ordering
                        // comes from its barriers).
                        const size_t c0 = in.code == 78 ? 2 : 1;
                        spv::Id ptr, vt = rt; // the pointee's type (a signed image's is signed)
                        if (auto view = root_view_of(a[0])) {
                            const spv::Id u64 = sb.makeUintType(64);
                            const spv::Id at = w.op(spv::OpIAdd, u64, {view_address(w, view_word(w, *view)), w.op(spv::OpUConvert, u64, {id_of(a[c0])})});
                            ptr = w.op(spv::OpConvertUToPtr, sb.makePointer(spv::StorageClassPhysicalStorageBuffer, u32), {at});
                        } else if (heap_raw_slot(a[0])) {
                            // Guarded by its block (guard_heap_stores).
                            const HeapIds& h = heap_ids();
                            const spv::Id buf = heap_buffer(a[0]);
                            const spv::Id word = w.op(spv::OpShiftRightLogical, u32, {id_of(a[c0]), sb.makeUintConstant(2)});
                            ptr = w.op(spv::OpUntypedAccessChainKHR, h.sb_ptr, {h.data_t, buf, sb.makeUintConstant(0), word});
                        } else {
                            // A storage texture: a texel pointer into the heap descriptor.
                            const HeapView v = *heap_view_of(a[0]);
                            const TexShape shape = *tex_shape(v.kind);
                            const uint32_t ct = v.props1 & 0xff;
                            const bool sgn = ct == 4 || ct == 6, wide = ct == 6 || ct == 7;
                            if (wide) {
                                sb.addCapability(spv::CapabilityInt64);
                                sb.addCapability(spv::CapabilityInt64ImageEXT);
                                sb.addCapability(spv::CapabilityInt64Atomics);
                                sb.addExtension("SPV_EXT_shader_image_int64");
                            }
                            const spv::Id comp = wide ? (sgn ? sb.makeIntType(64) : sb.makeUintType(64)) : sgn ? sb.makeIntType(32) : u32;
                            const spv::Id img_t = sb.makeImageType(comp, shape.dim, false, shape.arrayed, false, 2,
                                                                   wide ? (sgn ? spv::ImageFormatR64i : spv::ImageFormatR64ui)
                                                                        : sgn ? spv::ImageFormatR32i : spv::ImageFormatR32ui);
                            if (shape.dim == spv::Dim1D) sb.addCapability(spv::CapabilityImage1D);
                            const HeapIds& h = heap_ids();
                            spv::Id& arr = image_arrays[img_t];
                            if (!arr) {
                                arr = sb.makeRuntimeArray(img_t);
                                sb.addDecorationId(arr, spv::DecorationArrayStrideIdEXT, {h.stride});
                            }
                            const spv::Id slot = clamp_heap_slot(w, id_of(v.slot));
                            const spv::Id desc = w.op(spv::OpUntypedAccessChainKHR, h.uc_ptr, {arr, h.heap, slot});
                            if (v.nonuniform) {
                                sb.addCapability(spv::CapabilityShaderNonUniform);
                                for (spv::Id id : {slot, desc})
                                    if (nonuniform_ids.insert(id).second) sb.addDecoration(id, spv::DecorationNonUniform);
                            }
                            const spv::Id coord = vec_of(c0, shape.coords, u32);
                            ptr = w.op(spv::OpUntypedImageTexelPointerEXT, sb.makePointer(spv::StorageClassImage, comp),
                                       {img_t, desc, coord, sb.makeUintConstant(0)});
                            vt = comp;
                        }
                        const spv::Id scope = sb.makeUintConstant(spv::ScopeDevice), relaxed = sb.makeUintConstant(0);
                        auto as_vt = [&](size_t k) { return vt == rt ? arg(k) : w.op(spv::OpBitcast, vt, {arg(k)}); };
                        if (in.code == 79) {
                            r = w.op(spv::OpAtomicCompareExchange, vt, {ptr, scope, relaxed, relaxed, as_vt(5), as_vt(4)});
                        } else {
                            static const spv::Op ops[9] = {spv::OpAtomicIAdd, spv::OpAtomicAnd,  spv::OpAtomicOr,
                                                           spv::OpAtomicXor,  spv::OpAtomicSMin, spv::OpAtomicSMax,
                                                           spv::OpAtomicUMin, spv::OpAtomicUMax, spv::OpAtomicExchange};
                            r = w.op(ops[consts_.at(a[1].index).value], vt, {ptr, scope, relaxed, as_vt(5)});
                        }
                        if (vt != rt) r = w.op(spv::OpBitcast, rt, {r});
                        break;
                    }
                    case 139:
                    case 140:
                        if (auto view = root_view_of(a[0])) {
                            // A root view: dwords at its push address + byte.
                            const spv::Id u64 = sb.makeUintType(64);
                            const spv::Id vword = view_word(w, *view);
                            const spv::Id view_at = view_address(w, vword);
                            const spv::Id base = w.op(spv::OpIAdd, u64, {view_at, w.op(spv::OpUConvert, u64, {id_of(a[1])})});
                            const size_t n = in.code == 139 ? 5 : 9;
                            const uint32_t mask = uint32_t(consts_.at(a[n - 2].index).value);
                            const spv::Id u32_psb = sb.makePointer(spv::StorageClassPhysicalStorageBuffer, u32);
                            auto word_ptr = [&](uint32_t k) {
                                const spv::Id at = k ? w.op(spv::OpIAdd, u64, {base, sb.makeUint64Constant(4 * k)}) : base;
                                return w.op(spv::OpConvertUToPtr, u32_psb, {at});
                            };
                            if (in.code == 139) {
                                // Out of range (see guard_heap_stores): read the view's
                                // first word instead, and give 0.
                                const spv::Id limit = view_limit(w, vword);
                                const TypeDef& rd = types_.at(in.type.index);
                                spv::Id members[5];
                                for (uint32_t k = 0; k < 4; ++k) {
                                    const spv::Id mt = lower_type(rd.members[k]);
                                    if (!(mask & (1u << k))) { members[k] = sb.makeNullConstant(mt); continue; }
                                    const spv::Id off = k ? w.op(spv::OpIAdd, u32, {id_of(a[1]), sb.makeUintConstant(4 * k)}) : id_of(a[1]);
                                    const spv::Id ok = w.op(spv::OpULessThan, boolean, {off, limit});
                                    const spv::Id at = k ? w.op(spv::OpIAdd, u64, {base, sb.makeUint64Constant(4 * k)}) : base;
                                    const spv::Id p = w.op(spv::OpConvertUToPtr, u32_psb, {w.op(spv::OpSelect, u64, {ok, at, view_at})});
                                    auto* ld = raw(spv::OpLoad, u32);
                                    ld->add_id(p);
                                    ld->add_literal(spv::MemoryAccessAlignedMask);
                                    ld->add_literal(4);
                                    const spv::Id word = w.op(spv::OpSelect, u32, {ok, ld->id, sb.makeUintConstant(0)});
                                    members[k] = mt == u32 ? word : w.op(spv::OpBitcast, mt, {word});
                                }
                                members[4] = sb.makeUintConstant(0);
                                auto* c = raw(spv::OpCompositeConstruct, rt);
                                for (spv::Id m : members) c->add_id(m);
                                r = c->id;
                            } else {
                                for (uint32_t k = 0; k < 4; ++k) {
                                    if (!(mask & (1u << k))) continue;
                                    const spv::Id v = id_of(a[3 + k]);
                                    const spv::Id bits = lower_type(type_of(a[3 + k])) == u32 ? v : w.op(spv::OpBitcast, u32, {v});
                                    const spv::Id p = word_ptr(k);
                                    auto* st = raw(spv::OpStore, 0);
                                    st->add_id(p);
                                    st->add_id(bits);
                                    st->add_literal(spv::MemoryAccessAlignedMask);
                                    st->add_literal(4);
                                }
                            }
                            break;
                        }
                        {
                        // A raw view from the heap.
                        const HeapIds& h = heap_ids();
                        const spv::Id buf = heap_buffer(a[0]);
                        const size_t n = in.code == 139 ? 5 : 9;
                        const uint32_t mask = uint32_t(consts_.at(a[n - 2].index).value);
                        const spv::Id word0 = w.op(spv::OpShiftRightLogical, u32, {id_of(a[1]), sb.makeUintConstant(2)});
                        auto word_ptr = [&](spv::Id idx) {
                            return w.op(spv::OpUntypedAccessChainKHR, h.sb_ptr, {h.data_t, buf, sb.makeUintConstant(0), idx});
                        };
                        auto word_index = [&](uint32_t k) {
                            return k ? w.op(spv::OpIAdd, u32, {word0, sb.makeUintConstant(k)}) : word0;
                        };
                        if (in.code == 139) {
                            // Out of the view: 0 (the index clamped to 0, then the value selected).
                            const spv::Id words = heap_words(buf);
                            const TypeDef& rd = types_.at(in.type.index);
                            spv::Id members[5];
                            for (uint32_t k = 0; k < 4; ++k) {
                                const spv::Id mt = lower_type(rd.members[k]);
                                if (!(mask & (1u << k))) { members[k] = sb.makeNullConstant(mt); continue; }
                                const spv::Id idx = word_index(k);
                                const spv::Id inside = w.op(spv::OpULessThan, boolean, {idx, words});
                                const spv::Id safe = w.op(spv::OpSelect, u32, {inside, idx, sb.makeUintConstant(0)});
                                const spv::Id loaded = w.op(spv::OpLoad, u32, {word_ptr(safe)});
                                const spv::Id v = w.op(spv::OpSelect, u32, {inside, loaded, sb.makeUintConstant(0)});
                                members[k] = mt == u32 ? v : w.op(spv::OpBitcast, mt, {v});
                            }
                            members[4] = sb.makeUintConstant(0); // status: nothing reads it in the game
                            auto* c = raw(spv::OpCompositeConstruct, rt);
                            for (spv::Id m : members) c->add_id(m);
                            r = c->id;
                        } else {
                            for (uint32_t k = 0; k < 4; ++k) {
                                if (!(mask & (1u << k))) continue;
                                const spv::Id v = id_of(a[3 + k]);
                                const spv::Id bits = lower_type(type_of(a[3 + k])) == u32 ? v : w.op(spv::OpBitcast, u32, {v});
                                // Guarded by its block (guard_heap_stores).
                                const spv::Id ptr = word_ptr(word_index(k)); // before the store that uses it
                                auto* st = raw(spv::OpStore, 0);
                                st->add_id(ptr);
                                st->add_id(bits);
                            }
                        }
                        break;
                    }
                    default: throw Failure("dx.op " + std::to_string(in.code) + " has no SPIR-V form yet");
                    }
                    break;
                }
                case Op::HeapRawInRange: {
                    if (auto view = root_view_of(a[0])) {
                        const spv::Id u32_t = sb.makeUintType(32);
                        const spv::Id at = in.code ? w.op(spv::OpIAdd, u32_t, {id_of(a[1]), sb.makeUintConstant(4 * in.code)})
                                                   : id_of(a[1]);
                        r = w.op(spv::OpULessThan, boolean, {at, view_limit(w, view_word(w, *view))});
                        break;
                    }
                    const spv::Id buf = heap_buffer(a[0]);
                    const spv::Id u32_t = sb.makeUintType(32);
                    const spv::Id word0 = w.op(spv::OpShiftRightLogical, u32_t, {id_of(a[1]), sb.makeUintConstant(2)});
                    const spv::Id idx = in.code ? w.op(spv::OpIAdd, u32_t, {word0, sb.makeUintConstant(in.code)}) : word0;
                    r = w.op(spv::OpULessThan, boolean, {idx, heap_words(buf)});
                    break;
                }
                case Op::Opaque:
                    if (types_.at(in.type.index).kind != TypeKind::Void) r = w.op(spv::OpUndef, lower_type(in.type), {});
                    break;
                case Op::Phi: break;
                }
                inst_ids[ii] = r;
            }
            const Term& t = blocks_[b].term;
            if (t.kind == Term::None) throw Failure("a block without a terminator");
            if (t.kind == Term::CondBranch && t.t != t.f) cond_ids[size_t(new_index[b])] = id_of(t.cond);
        }

        // 3. The graph with its phis, then one latch per loop.
        larpvk::cfg::Function fn;
        for (size_t i = 0; i < kept.size(); ++i) {
            const Block& blk = blocks_[kept[i]];
            larpvk::cfg::Block cb;
            const Term& t = blk.term;
            if (t.kind == Term::Return) cb.term = {larpvk::cfg::Term::Return};
            else if (t.kind == Term::Branch || t.t == t.f) cb.term = {larpvk::cfg::Term::Branch, 0, uint32_t(new_index[t.t]), 0};
            else cb.term = {larpvk::cfg::Term::CondBranch, cond_ids[i], uint32_t(new_index[t.t]), uint32_t(new_index[t.f])};
            for (uint32_t p : blk.phis) {
                const Inst& in = insts_[p];
                larpvk::cfg::Phi ph{inst_ids[p], lower_type(in.type), {}};
                std::vector<int> from_seen;
                for (size_t k = 0; k < in.operands.size(); ++k) {
                    const int from = in.incoming_blocks[k] < nb ? new_index[in.incoming_blocks[k]] : -1;
                    if (from < 0) continue; // from a dropped block
                    if (std::find(from_seen.begin(), from_seen.end(), from) != from_seen.end()) continue;
                    from_seen.push_back(from);
                    ph.incoming.push_back({id_of(in.operands[k]), uint32_t(from)});
                }
                cb.phis.push_back(std::move(ph));
            }
            fn.blocks.push_back(std::move(cb));
        }
        // Ordered views: every return goes through one exit block, which
        // ends the interlock (the entry block begins it).
        size_t exit_block = SIZE_MAX;
        if (ordered) {
            exit_block = fn.blocks.size();
            for (auto& cb : fn.blocks)
                if (cb.term.kind == larpvk::cfg::Term::Return)
                    cb.term = {larpvk::cfg::Term::Branch, 0, uint32_t(exit_block), 0};
            larpvk::cfg::Block e;
            e.term = {larpvk::cfg::Term::Return};
            fn.blocks.push_back(std::move(e));
            block_ops[0].insert(block_ops[0].begin(), module.allocate_op(spv::OpBeginInvocationInterlockEXT));
        }
        larpvk::cfg::single_latches(fn, [&] { return module.allocate_id(); });
        result.latch_blocks_added = uint32_t(fn.blocks.size() - kept.size() - (ordered ? 1 : 0));

        // 4. dxil-spirv IR, structurize, write.
        CFGNodePool pool;
        std::vector<CFGNode*> n(fn.blocks.size());
        for (size_t i = 0; i < n.size(); ++i) {
            n[i] = pool.create_node();
            n[i]->name = "b" + std::to_string(i);
        }
        for (size_t i = 0; i < n.size(); ++i) {
            CFGNode* node = n[i];
            const auto& cb = fn.blocks[i];
            for (const auto& p : cb.phis) {
                PHI x;
                x.id = p.id;
                x.type_id = p.type;
                for (const auto& in : p.incoming) x.incoming.push_back({n[in.block], in.value});
                node->ir.phi.push_back(std::move(x));
            }
            if (i < kept.size()) node->ir.operations = std::move(block_ops[i]);
            if (i == exit_block) node->ir.operations.push_back(module.allocate_op(spv::OpEndInvocationInterlockEXT));
            const auto& t = cb.term;
            if (t.kind == larpvk::cfg::Term::Return) {
                node->ir.terminator.type = Terminator::Type::Return;
            } else if (t.kind == larpvk::cfg::Term::Branch) {
                node->ir.terminator.type = Terminator::Type::Branch;
                node->ir.terminator.direct_block = n[t.t];
                node->add_branch(n[t.t]);
            } else {
                node->ir.terminator.type = Terminator::Type::Condition;
                node->ir.terminator.conditional_id = t.cond;
                node->ir.terminator.true_block = n[t.t];
                node->ir.terminator.false_block = n[t.f];
                node->add_branch(n[t.t]);
                node->add_branch(n[t.f]);
            }
        }
        CFGStructurizer s(n[0], pool, module);
        module.set_entry_build_point(module.get_entry_function());
        if (!s.run_structurizer()) throw Failure("the structurizer failed");
        module.emit_entry_point_function_body(s);
        Vector<uint32_t> words;
        if (!module.finalize_spirv(words)) throw Failure("SPIRVModule could not finalize the module");
        result.spirv.assign(words.begin(), words.end());
        result.ok = true;
    } catch (const std::exception& e) {
        result.ok = false;
        result.error = e.what();
    }
    return result;
}

} // namespace larpvk::emit
