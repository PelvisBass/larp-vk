# dxil-spirv's CFG structurizer and SPIR-V writer (SPIRVModule), as one unit
# (docs/reports/structurizer-eval.md). Fetched at a pinned commit, never copied into
# this repository; patched with the SPV_EXT_descriptor_heap constructs
# (tools/cfg-eval/dxil-spirv-descriptor-heap.patch). Only the files the
# structurizer needs are built: no DXIL parser, no LLVM bitcode reader.
#
# Licences: dxil-spirv MIT (Hans-Kristian Arntzen for Valve), glslang's
# SpvBuilder BSD-3 (LunarG, Google). Both GPL-3.0-compatible; the notices
# stay in the fetched sources.
include(FetchContent)

set(LARPVK_DXIL_SPIRV_COMMIT 7ce4a2d2aae92fd4a078c10a59178bafa0668af0) # 2026-12-02
set(patch ${PROJECT_SOURCE_DIR}/tools/cfg-eval/dxil-spirv-descriptor-heap.patch)
FetchContent_Declare(dxil_spirv
    GIT_REPOSITORY https://github.com/HansKristian-Work/dxil-spirv.git
    GIT_TAG        ${LARPVK_DXIL_SPIRV_COMMIT}
    GIT_SUBMODULES third_party/spirv-headers
    # Idempotent: skip if already applied.
    PATCH_COMMAND  sh -c "git apply --reverse --check '${patch}' 2>/dev/null || git apply '${patch}'"
    SOURCE_SUBDIR  do-not-add-subdirectory)
FetchContent_MakeAvailable(dxil_spirv)
set(D ${dxil_spirv_SOURCE_DIR})

add_library(larpvk_structurizer STATIC
    ${D}/cfg_structurizer.cpp
    ${D}/cfg_structurizer_debug.cpp
    ${D}/cfg_structurizer_operations.cpp
    ${D}/cfg_structurizer_passes.cpp
    ${D}/cfg_structurizer_traversal.cpp
    ${D}/node.cpp
    ${D}/node_pool.cpp
    ${D}/spirv_module.cpp
    ${D}/spirv_module_instrumentation.cpp
    ${D}/descriptor_qa.cpp
    ${D}/debug/logging.cpp
    ${D}/util/thread_local_allocator.cpp
    ${D}/third_party/glslang-spirv/SpvBuilder.cpp)
# Its own pinned SPIR-V headers, not ours: dxil-spirv is built against them.
target_include_directories(larpvk_structurizer SYSTEM PUBLIC
    ${D} ${D}/debug ${D}/util ${D}/third_party/glslang-spirv
    ${D}/third_party/spirv-headers/include/spirv/unified1)
target_compile_definitions(larpvk_structurizer PUBLIC AMD_EXTENSIONS)
target_compile_features(larpvk_structurizer PUBLIC cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(larpvk_structurizer PRIVATE -w -fno-exceptions -fno-rtti)
endif()
add_library(larpvk::structurizer ALIAS larpvk_structurizer)
