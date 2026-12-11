cmake_minimum_required(VERSION 3.25)

project(larp-vk
    VERSION 0.0.1
    DESCRIPTION "Portable Vulkan groundwork for the larp Xbox Series compatibility layer"
    LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(LARPVK_BUILD_TESTS "Build unit tests" ON)
option(LARPVK_BUILD_TOOLS "Build tools (vkprobe)" ON)
option(LARPVK_BUILD_RIG "Build the Vulkan compute test rig" ON)
option(LARPVK_WERROR "Treat warnings as errors" OFF)
option(LARPVK_STRUCTURIZER "Fetch dxil-spirv's CFG structurizer and build tools/cfg-eval" ON)

include(cmake/warnings.cmake)
include(cmake/deps.cmake)

if(LARPVK_BUILD_TESTS)
    enable_testing()
endif()

add_subdirectory(libs/vktranslate)
add_subdirectory(libs/spirv-emit)
add_subdirectory(libs/cfg)
add_subdirectory(libs/texlayout)
if(LARPVK_STRUCTURIZER)
    add_subdirectory(libs/structurizer)
    add_subdirectory(libs/emit)
endif()

if(LARPVK_BUILD_TOOLS)
    add_subdirectory(tools/vkprobe)
endif()

if(LARPVK_BUILD_RIG)
    add_subdirectory(rig)
endif()

if(LARPVK_STRUCTURIZER AND LARPVK_BUILD_TOOLS)
    add_subdirectory(tools/cfg-eval)
    add_subdirectory(tools/skeleton-replay)
endif()
