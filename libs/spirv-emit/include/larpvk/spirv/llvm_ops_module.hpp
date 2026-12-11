// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The op table (llvm_ops.hpp) writing to our Module.

#include "larpvk/spirv/llvm_ops.hpp"
#include "larpvk/spirv/module.hpp"

namespace larpvk::spirv::llvm {

/// A Writer over our Module.
class ModuleWriter final : public Writer {
public:
    explicit ModuleWriter(Module& m) : m_(m) {}
    Id op(Opcode opcode, Id result_type, std::initializer_list<Id> operands) override {
        return m_.op(spv::Op(opcode), result_type, operands);
    }
    Id type_int(uint32_t width, bool is_signed) override { return m_.type_int(width, is_signed); }
    Id constant(Id type, std::initializer_list<uint32_t> words) override { return m_.constant(type, words); }
    Id constant_null(Id type) override { return m_.constant_null(type); }
    Id constant_bool(bool value) override { return m_.constant_bool(value); }
    void no_contraction(Id id) override { m_.decorate(id, spv::Decoration::NoContraction); }

private:
    Module& m_;
};

// The same, writing to a Module.
inline Id emit_compare(Module& m, Id bool_type, uint32_t predicate, Kind kind, Id a, Id b) {
    ModuleWriter w(m);
    return emit_compare(w, bool_type, predicate, kind, a, b);
}
inline Id emit_binary(Module& m, Type type, uint32_t code, Id a, Id b) {
    ModuleWriter w(m);
    return emit_binary(w, type, code, a, b);
}
inline Id emit_cast(Module& m, uint32_t code, Type from, Type to, Id value) {
    ModuleWriter w(m);
    return emit_cast(w, code, from, to, value);
}
inline CmpXchg emit_cmpxchg(Module& m, Id type, Id bool_type, Id pointer, Id scope, Id equal_semantics,
                            Id unequal_semantics, Id expected, Id desired) {
    ModuleWriter w(m);
    return emit_cmpxchg(w, type, bool_type, pointer, scope, equal_semantics, unequal_semantics, expected, desired);
}


} // namespace larpvk::spirv::llvm
