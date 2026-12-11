# Third-party dependencies, pinned to exact tags.
#
# Everything is fetched at configure time so every machine (and CI) builds
# against the same headers, whatever the distribution ships. To build
# offline, point FETCHCONTENT_SOURCE_DIR_<NAME> at a local checkout.
#
# The Vulkan loader is NOT linked: volk loads it at run time, so only the
# headers' version matters at build time.

include(FetchContent)

set(LARPVK_VULKAN_SDK_TAG "vulkan-sdk-1.4.363.0")

FetchContent_Declare(VulkanHeaders
    GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
    GIT_TAG        ${LARPVK_VULKAN_SDK_TAG}
    GIT_SHALLOW    TRUE
    SYSTEM)

FetchContent_Declare(SPIRVHeaders
    GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Headers.git
    GIT_TAG        ${LARPVK_VULKAN_SDK_TAG}
    GIT_SHALLOW    TRUE
    SYSTEM)

FetchContent_Declare(volk
    GIT_REPOSITORY https://github.com/zeux/volk.git
    GIT_TAG        ${LARPVK_VULKAN_SDK_TAG}
    GIT_SHALLOW    TRUE
    # Populate only: we build volk.c ourselves against the pinned headers.
    SOURCE_SUBDIR  do-not-add-subdirectory
    SYSTEM)

FetchContent_Declare(VulkanMemoryAllocator
    GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
    GIT_TAG        v3.5.0
    GIT_SHALLOW    TRUE
    SYSTEM)

set(SPIRV_HEADERS_SKIP_EXAMPLES ON CACHE BOOL "" FORCE)
set(SPIRV_HEADERS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "" FORCE)
set(VMA_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(VulkanHeaders SPIRVHeaders VulkanMemoryAllocator volk)

# volk: built as a static library against our pinned headers.
add_library(larpvk_volk STATIC ${volk_SOURCE_DIR}/volk.c)
target_include_directories(larpvk_volk SYSTEM PUBLIC ${volk_SOURCE_DIR})
target_link_libraries(larpvk_volk PUBLIC Vulkan::Headers)
target_compile_definitions(larpvk_volk PUBLIC VK_NO_PROTOTYPES)
if(UNIX)
    target_link_libraries(larpvk_volk PUBLIC ${CMAKE_DL_LIBS})
endif()
add_library(larpvk::volk ALIAS larpvk_volk)

# GoogleTest: use the system package when present, otherwise fetch it.
if(LARPVK_BUILD_TESTS)
    find_package(GTest 1.14 QUIET)
    if(NOT GTest_FOUND)
        FetchContent_Declare(googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG        v1.18.0
            GIT_SHALLOW    TRUE
            SYSTEM)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(googletest)
    endif()
    include(GoogleTest)
endif()
