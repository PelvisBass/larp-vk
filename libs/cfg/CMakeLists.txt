# cfg: the emitter's control-flow graph, and the reshaping done before the
# structurizer (single_latches). No SPIR-V, no structurizer dependency.
add_library(larpvk_cfg STATIC src/latches.cpp)
add_library(larpvk::cfg ALIAS larpvk_cfg)
target_include_directories(larpvk_cfg PUBLIC include)
target_compile_features(larpvk_cfg PUBLIC cxx_std_20)
larpvk_warnings(larpvk_cfg)

if(LARPVK_BUILD_TESTS)
    add_executable(cfg_tests tests/latches_test.cpp)
    target_link_libraries(cfg_tests PRIVATE larpvk::cfg GTest::gtest_main)
    larpvk_warnings(cfg_tests)
    gtest_discover_tests(cfg_tests)
endif()
