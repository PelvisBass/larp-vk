// larpvk::emit::Builder: the fork's LLVM-style program builder
// (larp crates/larp-shader/src/emit/bitcode.rs: types, constants, globals,
// blocks of instructions, phis, Br/CondBr/Ret) with SPIR-V as its output
// instead of DXIL bitcode (plan W4 option A, docs/reports/m1-emitter-worklist.md).
//
// A lowering builds a program as it builds one for bitcode.rs. finish()
// then:
//   1. drops blocks unreachable from the entry (dxil-spirv's front end does
//      the same; their edges would be fake predecessors);
//   2. emits each block's instructions in reverse postorder through the
//      verified LLVM op table (larpvk::spirv::llvm) into dxil-spirv IR;
//   3. gives every loop one latch (larpvk::cfg::single_latches, the fork's
//      own pass, ported);
//   4. structurizes with dxil-spirv's CFGStructurizer and writes the module
//      with its SPIRVModule.
//
// Shader-model operations (`dx.op` in the fork): the math ones have their
// SPIR-V forms (`dx_op`), and memory by device address has its own
// operations. For the rest `opaque()` stands in, giving a value of its result type, so
// that real programs' control flow, phis and arithmetic can be replayed
// through steps 1-4 (tools/skeleton-replay). Their SPIR-V forms are listed
// in docs/reports/m1-emitter-worklist.md §3.
//
// Derived from larp crates/larp-shader/src/emit/bitcode.rs @ 9135afc (the
// builder's shape and its LLVM codes). Written for larp-vk.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace larpvk::emit {

/// A type, by index in the builder's table.
struct Type {
    uint32_t index = 0;
    bool operator==(const Type&) const = default;
};

/// A value: a constant, an instruction result, or a global variable.
struct Value {
    enum Kind : uint8_t { Const, Inst, Global } kind = Const;
    uint32_t index = 0;
    bool operator==(const Value&) const = default;
};

enum class Stage { Compute, Pixel, Vertex, Mesh };

/// The fork's terminators.
struct Term {
    enum Kind : uint8_t { None, Return, Branch, CondBranch } kind = None;
    Value cond{};
    uint32_t t = 0, f = 0;
};

class Builder {
public:
    // Types (bitcode.rs TypeDef). Pointers in address space 3 are
    // workgroup memory; other pointers only travel through opaque
    // operations (resource handles) and are carried as 64-bit integers.
    Type void_type();
    Type int_type(uint32_t bits); ///< 1 (bool), 8, 16, 32, 64
    Type float_type();
    Type double_type();
    Type pointer_type(Type pointee, uint32_t space);
    Type struct_type(const std::vector<Type>& members);
    Type array_type(uint32_t count, Type element);

    // Constants (bitcode.rs Const).
    Value const_int(Type t, int64_t v);
    Value const_float_bits(Type t, uint64_t bits); ///< f32: low 32 bits; f64: all
    Value undef(Type t);
    Value const_aggregate(Type t, const std::vector<Value>& members);

    /// A global variable: `space` 3 is workgroup memory; any other space with
    /// an initializer is a constant table (Private, initialized).
    Value global(Type t, uint32_t space, std::optional<Value> init = std::nullopt);

    /// A new block; block 0 is the entry.
    uint32_t block();

    // Instructions (bitcode.rs Op). Codes are LLVM's, as in bitcode.rs.
    Value bin(uint32_t block, uint32_t code, Value a, Value b);
    Value cast(uint32_t block, uint32_t code, Type to, Value a);
    Value cmp(uint32_t block, uint32_t predicate, Value a, Value b);
    Value select(uint32_t block, Value cond, Value a, Value b);
    Value extract(uint32_t block, Value aggregate, uint32_t index);
    /// A phi at the head of `block`; incoming values may be added later.
    Value phi(uint32_t block, Type t);
    void add_incoming(Value phi, Value v, uint32_t from_block);
    /// `getelementptr` over `pointee` from `ptr`; the first index must be 0.
    Value gep(uint32_t block, Type result_pointer, Value ptr, const std::vector<Value>& indices);
    Value load(uint32_t block, Type t, Value ptr);
    void store(uint32_t block, Value ptr, Value v);
    Value atomic_rmw(uint32_t block, uint32_t code, Value ptr, Value v);
    /// `{old, success}`.
    Value cmpxchg(uint32_t block, Type result, Value ptr, Value expected, Value desired);
    // Design A's memory operations (S5: title addresses are device
    // addresses, so a title load is a load from a 64-bit address, with no
    // resource handle) and the inputs a compute program needs.
    /// GlobalInvocationId.x, as an i32.
    Value invocation_id(uint32_t block);
    /// The 64-bit word at byte `offset` (a multiple of 8) of the push data.
    Value push_u64(uint32_t block, uint32_t offset);
    /// A load of `t` from the 64-bit address `address`, aligned to `align` bytes.
    Value load_address(uint32_t block, Type t, Value address, uint32_t align);
    void store_address(uint32_t block, Value address, Value v, uint32_t align);

    /// A DXIL math operation, by its opcode, as dxil-spirv lowers it
    /// (opcodes/dxil/dxil_arithmetic.cpp, opcodes_dxil_builtins.cpp at the
    /// pinned commit): unary 6-7, 12-13, 21-30; unaryBits 31-34; binary 35,
    /// 36, 39, 40; tertiary 46 (fused, as dxil-spirv does); 101 makeDouble,
    /// 102 splitDouble, 131 legacyF16ToF32. Scalar 32-bit forms (doubles for
    /// 101/102). `args` without the opcode. Others: see `supports_dx_op`.
    Value dx_op(uint32_t block, uint32_t opcode, Type result, const std::vector<Value>& args);
    /// Also: 93 threadId, 94 groupId, 95 threadIdInGroup (constant
    /// component), 96 flattenedThreadIdInGroup; 59 cbufferLoadLegacy with the
    /// handle as the buffer's 64-bit device address (S1: constant buffers by
    /// address), four 32-bit members.
    static bool supports_dx_op(uint32_t opcode);
    /// Whether `dx_op` has an exact form for these types (finish() fails
    /// otherwise).
    bool dx_op_accepts(uint32_t opcode, Type result, const std::vector<Value>& args) const;
    /// The heap slot behind a raw buffer handle (annotateHandle of
    /// createHandleFromHeap, kind 11), if it is one. rawBufferLoad/Store
    /// (139/140) on such a handle read and write the storage buffer at that
    /// slot of the resource heap (S1, B-heap).
    std::optional<Value> heap_raw_slot(Value handle) const;
    /// A view from the resource heap: annotateHandle(createHandleFromHeap)
    /// with its DXIL resource properties.
    struct HeapView {
        Value slot;
        uint32_t kind = 0;   ///< DXIL resource kind (10 typed buffer, 11 raw, ...)
        bool uav = false;
        uint32_t props1 = 0; ///< typed: component type in bits 0-7, count in 8-15
        bool nonuniform = false;
        bool sampler = false; ///< from the sampler heap
    };
    std::optional<HeapView> heap_view_of(Value handle) const;
    /// Whether `handle` is the title's user data (createHandleFromBinding of
    /// b0 in space 0, as the fork binds it). cbufferLoadLegacy (59) on it
    /// reads push data (S1 §3.3): the first kUserDataDwords dwords.
    bool is_user_data_handle(Value handle) const;
    /// A root view: an SRV or UAV register in space 1 (the fork's root
    /// views and layer tables). rawBufferLoad/Store on it read and write at
    /// its 64-bit address in push data (`Result::root_views`).
    struct RootView {
        bool uav = false;
        uint32_t reg = 0;
        uint32_t push_offset = 0; ///< in Result::root_views: its address's byte in push data
    };
    std::optional<RootView> root_view_of(Value handle) const;
    /// An immediate sampler: register n of the sampler class in space 0,
    /// annotated as a sampler (the fork's `sampler_handle`). Declared as a
    /// sampler at descriptor set 0, binding n, for the pipeline to map to
    /// an embedded sampler (`Result::static_samplers`).
    std::optional<uint32_t> static_sampler_of(Value handle) const;
    /// Push data dwords for user data: the most the game reads is 36 (S1 B3).
    static constexpr uint32_t kUserDataDwords = 36;
    /// Push data there is: maxPushDataSize on every target (S1 §3.3).
    static constexpr uint32_t kPushBytes = 256;
    /// Reserve a minimum byte offset (8-byte aligned) for root view 64-bit addresses in push data,
    /// allowing multi-stage pipelines (e.g. VS/MS + PS) to place stage root views in disjoint slots.
    void set_root_view_base_bytes(uint32_t byte_offset) noexcept { root_view_base_qword_ = byte_offset / 8; }
    /// Resource-heap size in slots. When set, every resource-heap index a
    /// shader computes is clamped to slots - 1 (the host keeps a null
    /// descriptor there), so an index read from bad memory cannot reach past
    /// the heap. 0 (the default): no clamp.
    void set_resource_heap_slots(uint32_t slots) noexcept { resource_heap_slots_ = slots; }
    /// Root views carry their size. When on, each root view's 64-bit push
    /// word is `address | (bytes / 8) << kRootViewAddressBits`: the low
    /// kRootViewAddressBits bits are the buffer address, the rest how many
    /// bytes from there may be read or written, in 8-byte units. Accesses at
    /// or past that read 0 and are dropped (as past 0x7fff0000 always are).
    /// A word with every size bit set is bounded by 0x7fff0000 only. Off (the
    /// default): the word is the address.
    void set_root_view_bounds(bool on) noexcept { root_view_bounds_ = on; }
    static constexpr uint32_t kRootViewAddressBits = 36;

    /// Stand-in for a shader-model operation: a value of type `t` (nothing
    /// for void). `operands` are kept as uses, not emitted.
    Value opaque(uint32_t block, Type t, const std::vector<Value>& operands = {});

    void ret(uint32_t block);
    void br(uint32_t block, uint32_t to);
    void cond_br(uint32_t block, Value cond, uint32_t t, uint32_t f);

    Type type_of(Value v) const;

    struct Result {
        bool ok = false;
        std::string error;
        std::vector<uint32_t> spirv;
        uint32_t blocks_dropped = 0;    ///< unreachable
        uint32_t latch_blocks_added = 0; ///< by single_latches
        /// Push data the host fills: user data in bytes [0, user_data_bytes)
        /// (0: none read), then each root view's 64-bit address.
        uint32_t user_data_bytes = 0;
        std::vector<RootView> root_views;
        /// Immediate sampler registers the program reads (set 0, binding = register).
        std::vector<uint32_t> static_samplers;
        /// Varying inputs and outputs (S8): each one's variable, declared at
        /// Location = its row, Component = its column. The host relinks a
        /// pixel program's inputs to its producer's with `relocate`.
        struct Varying {
            bool input = false;
            std::string name;
            uint32_t index = 0;
            uint32_t var = 0;
            uint32_t location = 0, component = 0;
        };
        std::vector<Varying> varyings;
    };
    /// Rewrites the Location and Component decorations of variable `var`
    /// in a finished module (S8 linking). False if it has none.
    static bool relocate(std::vector<uint32_t>& spirv, uint32_t var, uint32_t location, uint32_t component);
    /// Rewrites a finished pixel module for dual-source blending: finds the
    /// Output variables at Location 0 and Location 1, moves Location 1 to
    /// Location 0 with Index 1, and adds Index 0 to Location 0. Idempotent;
    /// returns true when both dual-source outputs are present.
    static bool patch_dual_source_blend(std::vector<uint32_t>& spirv);
    /// A signature element (S8), as the fork's: DXIL semantic kind (0 a
    /// varying, 1 vertex id, 2 instance id, 3 position, 13 front face, 16
    /// target, 17 depth...), component type (4 i32, 5 u32, 9 f32), DXIL
    /// interpolation mode, start row (-1 none), column and width.
    struct SigElement {
        std::string name;
        uint32_t index = 0, kind = 0, comp = 9, interp = 0;
        int32_t row = -1;
        uint32_t col = 0, cols = 1;
    };
    /// The program's stage and signatures, before loadInput / storeOutput
    /// (dx.op 4 / 5) are added.
    void set_signature(Stage stage, std::vector<SigElement> inputs, std::vector<SigElement> outputs);
    /// The thread group (compute and mesh); overrides finish's `local_size_x`.
    void set_threads(uint32_t x, uint32_t y, uint32_t z);
    /// A mesh program's limits (its topology is triangles; the game's all are).
    void set_mesh(uint32_t max_vertices, uint32_t max_primitives);
    /// The fork's ShaderFlags (`shader.rs` `flags`). Read: bit 3,
    /// ForceEarlyDepthStencil (pixel: EarlyFragmentTests).
    void set_shader_flags(uint64_t flags) { shader_flags_ = flags; }
    /// Lowers the program as one entry point "main" of `stage`: compute,
    /// pixel, vertex or mesh (`local_size_x`: compute and mesh threads).
    Result finish(Stage stage = Stage::Compute, uint32_t local_size_x = 64) const;

    // The recorded program, for tools and tests.
    enum class TypeKind : uint8_t { Void, Int, Float, Double, Pointer, Struct, Array };
    struct TypeDef {
        TypeKind kind = TypeKind::Void;
        uint32_t bits = 0;   ///< Int
        uint32_t space = 0;  ///< Pointer
        uint32_t count = 0;  ///< Array
        std::vector<Type> members; ///< Struct members; Pointer/Array: [0] the element
        bool operator==(const TypeDef&) const = default;
    };
    enum class Op : uint8_t {
        Bin, Cast, Cmp, Select, Extract, Phi, Gep, Load, Store, AtomicRmw, CmpXchg, Opaque,
        InvocationId, PushU64, LoadAddress, StoreAddress, DxOp,
        HeapRawInRange ///< finish()'s own: whether dword `code` of a heap raw store is inside the view
    };
    struct Inst {
        Type type;
        Op op;
        uint32_t code = 0; ///< Bin/Cast/AtomicRmw code, Cmp predicate, Extract index
        std::vector<Value> operands;
        std::vector<uint32_t> incoming_blocks; ///< Phi: parallel to operands
    };
    struct Constant {
        Type type;
        enum Kind : uint8_t { Int, FloatBits, Undef, Aggregate } kind;
        int64_t value = 0;
        std::vector<Value> members;
    };
    struct GlobalVar {
        Type type;
        uint32_t space;
        std::optional<Value> init;
    };
    struct Block {
        std::vector<uint32_t> phis, body;
        Term term;
    };
    const std::vector<TypeDef>& types() const { return types_; }
    const std::vector<Inst>& insts() const { return insts_; }
    const std::vector<Block>& blocks() const { return blocks_; }
    const std::vector<Constant>& constants() const { return consts_; }

private:
    Result lower(Stage stage, uint32_t local_size_x) const;
    /// Splits every heap raw store into one guarded store per dword (the
    /// bounds check robustBufferAccess2 does not give on NVIDIA, S1 B6).
    void guard_heap_stores();
    Type intern(TypeDef d);
    Value push(uint32_t block, Inst i);
    std::vector<TypeDef> types_;
    std::vector<Constant> consts_;
    std::vector<GlobalVar> globals_;
    Stage sig_stage_ = Stage::Compute;
    std::vector<SigElement> sig_in_, sig_out_;
    uint32_t mesh_vertices_ = 0, mesh_primitives_ = 0;
    uint32_t threads_[3] = {0, 0, 0};
    uint64_t shader_flags_ = 0;
    uint32_t root_view_base_qword_ = 0;
    uint32_t resource_heap_slots_ = 0;
    bool root_view_bounds_ = false;
    /// Where clip distance element `e` starts in the ClipDistance array, and that array's size.
    std::pair<uint32_t, uint32_t> clip_place(const std::vector<SigElement>& sig, const SigElement& e) const;
    /// Whether signature element `e` (an input if `input`) has a form in `sig_stage_`.
    bool io_supported(const SigElement& e, bool input) const;
    std::vector<Inst> insts_;
    std::vector<Block> blocks_;
};

} // namespace larpvk::emit
