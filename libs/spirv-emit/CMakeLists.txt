# spirv-emit: a SPIR-V module builder (W4 option A). Lowering code from any
# front end (the Rust fork's today, the C++ rewrite's later) drives it.
add_library(larpvk_spirv_emit STATIC
    src/module.cpp
    src/llvm_ops.cpp)
add_library(larpvk::spirv_emit ALIAS larpvk_spirv_emit)
target_include_directories(larpvk_spirv_emit PUBLIC include)
target_link_libraries(larpvk_spirv_emit PUBLIC SPIRV-Headers::SPIRV-Headers)
larpvk_warnings(larpvk_spirv_emit)

if(LARPVK_BUILD_TESTS)
    add_executable(spirv_emit_tests
        tests/module_test.cpp
        tests/llvm_ops_test.cpp)
    target_link_libraries(spirv_emit_tests PRIVATE larpvk::spirv_emit GTest::gtest_main)
    # SPIRV-Tools validates every module the tests build. Optional so the
    # library itself never depends on it.
    find_package(SPIRV-Tools QUIET)
    if(TARGET SPIRV-Tools-shared)
        target_link_libraries(spirv_emit_tests PRIVATE SPIRV-Tools-shared)
        target_compile_definitions(spirv_emit_tests PRIVATE LARPVK_HAVE_SPIRV_TOOLS=1)
    elseif(TARGET SPIRV-Tools)
        target_link_libraries(spirv_emit_tests PRIVATE SPIRV-Tools)
        target_compile_definitions(spirv_emit_tests PRIVATE LARPVK_HAVE_SPIRV_TOOLS=1)
    else()
        message(WARNING "SPIRV-Tools not found: spirv-emit tests will not validate modules")
        target_compile_definitions(spirv_emit_tests PRIVATE LARPVK_HAVE_SPIRV_TOOLS=0)
    endif()
    larpvk_warnings(spirv_emit_tests)
    gtest_discover_tests(spirv_emit_tests)
endif()
