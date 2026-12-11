# vktranslate: stateless translators from console (D3D12.X / GFX10) words to
# Vulkan structures. No device, no allocation of Vulkan objects, no state.
add_library(larpvk_vktranslate STATIC
    src/version.cpp
    src/format.cpp
    src/sampler.cpp
    src/view.cpp
    src/buffer.cpp
    src/vertex_input.cpp
    src/pipeline_state.cpp
    src/barrier.cpp
    src/indirect.cpp
    src/copy.cpp)
add_library(larpvk::vktranslate ALIAS larpvk_vktranslate)
target_include_directories(larpvk_vktranslate PUBLIC include)
target_link_libraries(larpvk_vktranslate PUBLIC Vulkan::Headers)
# Only types and enums are used; never call Vulkan from this library.
target_compile_definitions(larpvk_vktranslate PUBLIC VK_NO_PROTOTYPES)
larpvk_warnings(larpvk_vktranslate)

if(LARPVK_BUILD_TESTS)
    add_executable(vktranslate_tests
        tests/version_test.cpp
        tests/format_test.cpp
        tests/sampler_test.cpp
        tests/view_test.cpp
        tests/buffer_test.cpp
        tests/vertex_input_test.cpp
        tests/pipeline_state_test.cpp
        tests/barrier_test.cpp
        tests/indirect_test.cpp
        tests/copy_test.cpp)
    target_link_libraries(vktranslate_tests PRIVATE larpvk::vktranslate GTest::gtest_main)
    larpvk_warnings(vktranslate_tests)
    gtest_discover_tests(vktranslate_tests)
endif()
