# emit: the fork's LLVM-style program builder with SPIR-V as its output
# (plan W4 option A): records a program, then lowers it through the LLVM op
# table (spirv-emit), single_latches (cfg) and dxil-spirv's structurizer.
add_library(larpvk_emit STATIC src/builder.cpp src/skeleton.cpp src/emit_c.cpp)
add_library(larpvk::emit ALIAS larpvk_emit)
target_include_directories(larpvk_emit PUBLIC include)
target_link_libraries(larpvk_emit PRIVATE larpvk::structurizer larpvk::cfg larpvk::spirv_emit)
larpvk_warnings(larpvk_emit)

# The C interface (emit.h) as larpvk_emit.dll, for the Rust fork to load at
# run time (plan W5): no build changes to the fork, and C only across the
# boundary. Self-contained: the C++ runtime is linked in.
if(WIN32)
    add_library(larpvk_emit_dll SHARED src/emit_c.cpp)
    target_compile_definitions(larpvk_emit_dll PRIVATE LARPVK_EMIT_BUILDING_DLL=1)
    target_include_directories(larpvk_emit_dll PRIVATE include)
    target_link_libraries(larpvk_emit_dll PRIVATE larpvk_emit)
    set_target_properties(larpvk_emit_dll PROPERTIES OUTPUT_NAME larpvk_emit ARCHIVE_OUTPUT_NAME larpvk_emit_dll PREFIX "")
    if(MINGW)
        target_link_options(larpvk_emit_dll PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
    larpvk_warnings(larpvk_emit_dll)
endif()

if(LARPVK_BUILD_TESTS)
    add_executable(emit_tests tests/builder_test.cpp)
    target_link_libraries(emit_tests PRIVATE larpvk::emit GTest::gtest_main)
    find_package(SPIRV-Tools QUIET)
    if(TARGET SPIRV-Tools-shared)
        target_link_libraries(emit_tests PRIVATE SPIRV-Tools-shared)
        target_compile_definitions(emit_tests PRIVATE LARPVK_HAVE_SPIRV_TOOLS=1)
    elseif(TARGET SPIRV-Tools)
        target_link_libraries(emit_tests PRIVATE SPIRV-Tools)
        target_compile_definitions(emit_tests PRIVATE LARPVK_HAVE_SPIRV_TOOLS=1)
    else()
        target_compile_definitions(emit_tests PRIVATE LARPVK_HAVE_SPIRV_TOOLS=0)
    endif()
    larpvk_warnings(emit_tests)
    gtest_discover_tests(emit_tests)
endif()
