/* SPDX-License-Identifier: MIT
 *
 * The emitter's C interface (plan W5): a program in the fork's skeleton
 * text and its signature line in, SPIR-V and what the host needs to bind
 * it out. See larpvk/emit/skeleton.hpp for the two formats. Plain C, so
 * the Rust fork (or any host) can call it.
 */
#ifndef LARPVK_EMIT_H
#define LARPVK_EMIT_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(LARPVK_EMIT_BUILDING_DLL)
#define LARPVK_EMIT_API __declspec(dllexport)
#else
#define LARPVK_EMIT_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* A root view the program reads: its register, UAV or SRV, and where its
 * 64-bit address goes in push data. */
typedef struct larpvk_root_view {
    uint32_t reg;
    uint32_t uav;
    uint32_t push_offset;
} larpvk_root_view;

/* A varying (S8): Location = location, Component = component; `var` is
 * the SPIR-V variable, for larpvk_relocate. */
typedef struct larpvk_varying {
    const char* name;
    uint32_t index;
    uint32_t input;
    uint32_t var;
    uint32_t location;
    uint32_t component;
} larpvk_varying;

typedef struct larpvk_spirv {
    uint32_t* words; /* the module, entry point "main" */
    size_t word_count;
    char* error; /* NULL on success */
    uint32_t user_data_bytes; /* push data bytes of the title's user data, 0 if unread */
    larpvk_root_view* root_views;
    size_t root_view_count;
    uint32_t* static_samplers; /* immediate sampler registers (set 0, binding = register) */
    size_t static_sampler_count;
    larpvk_varying* varyings;
    size_t varying_count;
    size_t opaque_calls; /* dx.op calls with no form yet; the module is valid but they are wrong */
} larpvk_spirv;

/* Lowers one program. `signature` may be NULL (a 64-thread compute
 * program). Returns 0 on success; else nonzero with out->error set.
 * Either way, free `out` with larpvk_spirv_free. */
LARPVK_EMIT_API int larpvk_emit_skeleton(const char* skeleton, size_t skeleton_len, const char* signature, size_t signature_len,
                         larpvk_spirv* out);

LARPVK_EMIT_API void larpvk_spirv_free(larpvk_spirv* out);

/* Moves variable `var`'s Location and Component in a finished module
 * (S8: linking a pixel program to its producer). Returns 0 if `var` has
 * no Location. */
LARPVK_EMIT_API int larpvk_relocate(uint32_t* words, size_t word_count, uint32_t var, uint32_t location, uint32_t component);

/* Rewrites a finished pixel module for dual-source blending (moves
 * SV_Target1 from Location 1 to Location 0, Index 1 and adds Index 0 to
 * SV_Target0; S8). May reallocate `module->words` and grow `word_count`.
 * Returns 1 if patched (or already patched), 0 if both outputs were not found
 * or allocation failed. */
LARPVK_EMIT_API int larpvk_patch_dual_source_blend(larpvk_spirv* module);

/* FNV-1a of a skeleton line (the probe's tag for signature lines). */
LARPVK_EMIT_API uint64_t larpvk_skeleton_hash(const char* skeleton, size_t skeleton_len);

#ifdef __cplusplus
}
#endif

#endif
