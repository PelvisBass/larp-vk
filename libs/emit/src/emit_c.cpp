// SPDX-License-Identifier: MIT
//
// The C interface (emit.h) over skeleton.hpp. Nothing may throw across it.

#include "larpvk/emit/emit.h"

#include "larpvk/emit/skeleton.hpp"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

namespace {

char* copy_string(const std::string& s) {
    char* p = static_cast<char*>(std::malloc(s.size() + 1));
    if (p) std::memcpy(p, s.c_str(), s.size() + 1);
    return p;
}

template <typename T> T* copy_array(const T* data, size_t n) {
    if (!n) return nullptr;
    T* p = static_cast<T*>(std::malloc(n * sizeof(T)));
    if (p) std::memcpy(p, data, n * sizeof(T));
    return p;
}

int fail(larpvk_spirv* out, const std::string& why) {
    out->error = copy_string(why);
    return 1;
}

} // namespace

extern "C" int larpvk_emit_skeleton(const char* skeleton, size_t skeleton_len, const char* signature, size_t signature_len,
                                    larpvk_spirv* out) {
    if (!out) return 1;
    *out = larpvk_spirv{};
    if (!skeleton) return fail(out, "no skeleton");
    try {
        using namespace larpvk::emit;
        SkeletonProgram p;
        std::string error;
        if (signature && !parse_signature(std::string(signature, signature_len), p, error)) return fail(out, error);
        if (!parse_skeleton(std::string(skeleton, skeleton_len), p, error)) return fail(out, "skeleton: " + error);
        SkeletonStats stats;
        const Builder::Result r = lower_skeleton(p, &stats);
        if (!r.ok) return fail(out, r.error);
        out->words = copy_array(r.spirv.data(), r.spirv.size());
        out->word_count = r.spirv.size();
        out->user_data_bytes = r.user_data_bytes;
        std::vector<larpvk_root_view> views;
        for (const auto& v : r.root_views) views.push_back({v.reg, v.uav ? 1u : 0u, v.push_offset});
        out->root_views = copy_array(views.data(), views.size());
        out->root_view_count = views.size();
        out->static_samplers = copy_array(r.static_samplers.data(), r.static_samplers.size());
        out->static_sampler_count = r.static_samplers.size();
        if (!r.varyings.empty()) {
            out->varyings = static_cast<larpvk_varying*>(std::calloc(r.varyings.size(), sizeof(larpvk_varying)));
            if (out->varyings) {
                out->varying_count = r.varyings.size();
                for (size_t i = 0; i < r.varyings.size(); ++i) {
                    const auto& v = r.varyings[i];
                    out->varyings[i] = {copy_string(v.name), v.index, v.input ? 1u : 0u, v.var, v.location, v.component};
                }
            }
        }
        out->opaque_calls = stats.opaque;
        return 0;
    } catch (const std::exception& e) {
        larpvk_spirv_free(out);
        return fail(out, std::string("malformed program: ") + e.what());
    } catch (...) {
        larpvk_spirv_free(out);
        return fail(out, "malformed program");
    }
}

extern "C" void larpvk_spirv_free(larpvk_spirv* out) {
    if (!out) return;
    std::free(out->words);
    std::free(out->error);
    std::free(out->root_views);
    std::free(out->static_samplers);
    for (size_t i = 0; i < out->varying_count; ++i) std::free(const_cast<char*>(out->varyings[i].name));
    std::free(out->varyings);
    *out = larpvk_spirv{};
}

extern "C" int larpvk_relocate(uint32_t* words, size_t word_count, uint32_t var, uint32_t location, uint32_t component) {
    if (!words) return 0;
    std::vector<uint32_t> v(words, words + word_count);
    const bool found = larpvk::emit::Builder::relocate(v, var, location, component);
    std::memcpy(words, v.data(), word_count * sizeof(uint32_t));
    return found ? 1 : 0;
}

extern "C" int larpvk_patch_dual_source_blend(larpvk_spirv* module) {
    if (!module || !module->words || module->word_count < 5) return 0;
    try {
        std::vector<uint32_t> v(module->words, module->words + module->word_count);
        if (!larpvk::emit::Builder::patch_dual_source_blend(v)) return 0;
        uint32_t* next = copy_array(v.data(), v.size());
        if (!next) return 0;
        std::free(module->words);
        module->words = next;
        module->word_count = v.size();
        return 1;
    } catch (...) {
        return 0;
    }
}

extern "C" uint64_t larpvk_skeleton_hash(const char* skeleton, size_t skeleton_len) {
    return skeleton ? larpvk::emit::skeleton_hash(std::string_view(skeleton, skeleton_len)) : 0;
}
