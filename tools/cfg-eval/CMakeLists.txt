# Structurizer evaluation harness (docs/reports/structurizer-eval.md).
add_executable(larpvk_cfg_eval cfg_eval.cpp)
target_link_libraries(larpvk_cfg_eval PRIVATE larpvk::structurizer larpvk::cfg larpvk::spirv_emit larpvk::emit)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(larpvk_cfg_eval PRIVATE -fno-exceptions -fno-rtti)
endif()

find_program(LARPVK_SPIRV_VAL spirv-val)
if(LARPVK_BUILD_TESTS AND LARPVK_BUILD_RIG AND LARPVK_SPIRV_VAL)
    # The 9 hand shapes, 100 random graphs with phis, and the heap shader
    # built through SPIRVModule: valid, and correct on the GPU.
    add_test(NAME cfg.structurizer
        COMMAND ${CMAKE_COMMAND} -DEVAL=$<TARGET_FILE:larpvk_cfg_eval> -DRIG=$<TARGET_FILE:larpvk_rig>
                -DSPIRV_VAL=${LARPVK_SPIRV_VAL} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/cfg-test
                -P ${CMAKE_CURRENT_SOURCE_DIR}/check.cmake)
endif()
