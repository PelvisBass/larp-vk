# texlayout: GFX10 texture layouts and element addressing (S5 §3.5), ported
# from the fork's larp-formats texture.rs. No Vulkan.
add_library(larpvk_texlayout STATIC src/texlayout.cpp)
add_library(larpvk::texlayout ALIAS larpvk_texlayout)
target_include_directories(larpvk_texlayout PUBLIC include)
larpvk_warnings(larpvk_texlayout)

if(LARPVK_BUILD_TESTS)
    add_executable(texlayout_tests tests/texlayout_test.cpp)
    target_link_libraries(texlayout_tests PRIVATE larpvk::texlayout GTest::gtest_main)
    target_compile_definitions(texlayout_tests PRIVATE
        LARPVK_TEXLAYOUT_GOLDEN="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/golden.txt"
        LARPVK_TEXLAYOUT_TEXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/textures.txt")
    larpvk_warnings(texlayout_tests)
    gtest_discover_tests(texlayout_tests)
endif()
