# The compute test rig (W3, disposable): the minimum Vulkan needed to run
# experiments and replay conformance cases. Not a backend.
add_executable(larpvk_rig main.cpp gamecase.cpp vk.cpp shaders.cpp)
target_link_libraries(larpvk_rig PRIVATE larpvk::vktranslate larpvk::texlayout larpvk::volk larpvk::spirv_emit GPUOpen::VulkanMemoryAllocator)
if(TARGET larpvk::emit)
    target_link_libraries(larpvk_rig PRIVATE larpvk::emit)
    target_compile_definitions(larpvk_rig PRIVATE LARPVK_HAVE_EMIT=1)
endif()
larpvk_warnings(larpvk_rig)

# HLSL test programs in the fork's replacement-shader binding contract,
# compiled with DXC's descriptor-heap mode when DXC is installed.
find_program(LARPVK_DXC dxc)
if(LARPVK_DXC)
    set(contract_spv ${CMAKE_CURRENT_BINARY_DIR}/contract.spv)
    # The contract's register shifts in space1 (t: n, u: 1000 + n, b: 2000 + n),
    # so registers of one number get distinct bindings (rig/main.cpp
    # module_bindings).
    set(LARPVK_DXC_SHIFTS -fvk-u-shift 1000 1 -fvk-b-shift 2000 1)
    add_custom_command(
        OUTPUT ${contract_spv}
        COMMAND ${LARPVK_DXC} -spirv -fspv-target-env=vulkan1.3 -fspv-use-descriptor-heap ${LARPVK_DXC_SHIFTS} -T cs_6_6 -E main
                -Fo ${contract_spv} ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/contract.hlsl
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/contract.hlsl
        COMMENT "dxc (descriptor heap) hlsl/contract.hlsl")
    set(views_spv ${CMAKE_CURRENT_BINARY_DIR}/views.spv)
    add_custom_command(
        OUTPUT ${views_spv}
        COMMAND ${LARPVK_DXC} -spirv -fspv-target-env=vulkan1.3 -fspv-use-descriptor-heap ${LARPVK_DXC_SHIFTS} -T cs_6_6 -E main
                -Fo ${views_spv} ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/views.hlsl
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/views.hlsl
        COMMENT "dxc (descriptor heap) hlsl/views.hlsl")
    set(depthstencil_spv ${CMAKE_CURRENT_BINARY_DIR}/depthstencil.spv)
    add_custom_command(
        OUTPUT ${depthstencil_spv}
        COMMAND ${LARPVK_DXC} -spirv -fspv-target-env=vulkan1.3 -fspv-use-descriptor-heap ${LARPVK_DXC_SHIFTS} -T cs_6_6 -E main
                -Fo ${depthstencil_spv} ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/depthstencil.hlsl
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/depthstencil.hlsl
        COMMENT "dxc (descriptor heap) hlsl/depthstencil.hlsl")
    set(buffers_spv ${CMAKE_CURRENT_BINARY_DIR}/buffers.spv)
    add_custom_command(
        OUTPUT ${buffers_spv}
        COMMAND ${LARPVK_DXC} -spirv -fspv-target-env=vulkan1.3 -fspv-use-descriptor-heap ${LARPVK_DXC_SHIFTS} -T cs_6_6 -E main
                -Fo ${buffers_spv} ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/buffers.hlsl
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/buffers.hlsl
        COMMENT "dxc (descriptor heap) hlsl/buffers.hlsl")
    set(srem_spv ${CMAKE_CURRENT_BINARY_DIR}/srem.spv)
    add_custom_command(
        OUTPUT ${srem_spv}
        COMMAND ${LARPVK_DXC} -spirv -fspv-target-env=vulkan1.3 -T cs_6_6 -E main
                -Fo ${srem_spv} ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/srem.hlsl
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/srem.hlsl
        COMMENT "dxc hlsl/srem.hlsl")
    set(structure_spv ${CMAKE_CURRENT_BINARY_DIR}/structure_address.spv)
    add_custom_command(
        OUTPUT ${structure_spv}
        COMMAND ${LARPVK_DXC} -spirv -fspv-target-env=vulkan1.3 -fspv-use-descriptor-heap ${LARPVK_DXC_SHIFTS} -T cs_6_6 -E main
                -Fo ${structure_spv} ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/structure_address.hlsl
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/structure_address.hlsl
        COMMENT "dxc (descriptor heap) hlsl/structure_address.hlsl")
    set(detile_spv ${CMAKE_CURRENT_BINARY_DIR}/detile.spv)
    add_custom_command(
        OUTPUT ${detile_spv}
        COMMAND ${LARPVK_DXC} -spirv -fspv-target-env=vulkan1.3 -T cs_6_6 -E main
                -Fo ${detile_spv} ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/detile.hlsl
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/hlsl/detile.hlsl
        COMMENT "dxc hlsl/detile.hlsl")
    add_custom_target(larpvk_rig_hlsl DEPENDS ${contract_spv} ${views_spv} ${depthstencil_spv} ${buffers_spv} ${srem_spv} ${structure_spv} ${detile_spv})
    add_dependencies(larpvk_rig larpvk_rig_hlsl)
    target_compile_definitions(larpvk_rig PRIVATE LARPVK_CONTRACT_SPV="${contract_spv}" LARPVK_VIEWS_SPV="${views_spv}"
        LARPVK_DEPTHSTENCIL_SPV="${depthstencil_spv}" LARPVK_BUFFERS_SPV="${buffers_spv}" LARPVK_SREM_SPV="${srem_spv}" LARPVK_STRUCTURE_SPV="${structure_spv}" LARPVK_DETILE_SPV="${detile_spv}")
endif()

if(LARPVK_BUILD_TESTS)
    # Runs on whatever device the loader offers first (lavapipe in CI).
    add_test(NAME rig.smoke COMMAND larpvk_rig --validate smoke)
    add_test(NAME rig.heap COMMAND larpvk_rig --validate heap)
    add_test(NAME rig.samplers COMMAND larpvk_rig --validate samplers)
    add_test(NAME rig.llvmops COMMAND larpvk_rig --validate llvmops)
    if(LARPVK_DXC)
        add_test(NAME rig.contract COMMAND larpvk_rig --validate contract)
        add_test(NAME rig.views COMMAND larpvk_rig --validate views)
        add_test(NAME rig.imageviews COMMAND larpvk_rig --validate imageviews)
        add_test(NAME rig.bufferviews COMMAND larpvk_rig --validate bufferviews)
        add_test(NAME rig.structures COMMAND larpvk_rig --validate structures)
        add_test(NAME rig.detile COMMAND larpvk_rig --validate detile)
        add_test(NAME rig.teximage COMMAND larpvk_rig --validate teximage)
        if(TARGET larpvk::emit)
            add_test(NAME rig.dxmath COMMAND larpvk_rig --validate dxmath)
            add_test(NAME rig.dxinputs COMMAND larpvk_rig --validate dxinputs)
            add_test(NAME rig.dxviews COMMAND larpvk_rig --validate dxviews)
            add_test(NAME rig.heaprobust COMMAND larpvk_rig --validate heaprobust)
            set_tests_properties(rig.heaprobust PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxtyped COMMAND larpvk_rig --validate dxtyped)
            set_tests_properties(rig.dxtyped PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxtexture COMMAND larpvk_rig --validate dxtexture)
            set_tests_properties(rig.dxtexture PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxwave COMMAND larpvk_rig --validate dxwave)
            add_test(NAME rig.dxreconverge COMMAND larpvk_rig --validate dxreconverge)
            set_tests_properties(rig.dxreconverge PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxsync COMMAND larpvk_rig --validate dxsync)
            set_tests_properties(rig.dxsync PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxsample COMMAND larpvk_rig --validate dxsample)
            set_tests_properties(rig.dxsample PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxatomic COMMAND larpvk_rig --validate dxatomic)
            set_tests_properties(rig.dxatomic PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxcbv COMMAND larpvk_rig --validate dxcbv)
            set_tests_properties(rig.dxcbv PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxbarrier COMMAND larpvk_rig --validate dxbarrier)
            add_test(NAME rig.dxatomic64 COMMAND larpvk_rig --validate dxatomic64)
            add_test(NAME rig.dxio COMMAND larpvk_rig --validate dxio)
            set_tests_properties(rig.dxio PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxlod COMMAND larpvk_rig --validate dxlod)
            set_tests_properties(rig.dxlod PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxcull COMMAND larpvk_rig --validate dxcull)
            set_tests_properties(rig.dxcull PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxquad COMMAND larpvk_rig --validate dxquad)
            set_tests_properties(rig.dxquad PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxvertex COMMAND larpvk_rig --validate dxvertex)
            set_tests_properties(rig.dxvertex PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxdepth COMMAND larpvk_rig --validate dxdepth)
            set_tests_properties(rig.dxdepth PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxblend COMMAND larpvk_rig --validate dxblend)
            set_tests_properties(rig.dxblend PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxdualblend COMMAND larpvk_rig --validate dxdualblend)
            set_tests_properties(rig.dxdualblend PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxdepthbounds COMMAND larpvk_rig --validate dxdepthbounds)
            set_tests_properties(rig.dxdepthbounds PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxstencil COMMAND larpvk_rig --validate dxstencil)
            set_tests_properties(rig.dxstencil PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxmesh COMMAND larpvk_rig --validate dxmesh)
            set_tests_properties(rig.dxmesh PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME rig.dxrayquery COMMAND larpvk_rig --validate dxrayquery)
            set_tests_properties(rig.dxrayquery PROPERTIES SKIP_RETURN_CODE 77)
            set_tests_properties(rig.dxatomic64 PROPERTIES SKIP_RETURN_CODE 77)
        endif()
        set_tests_properties(rig.teximage PROPERTIES SKIP_RETURN_CODE 77)
        set_tests_properties(rig.structures PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
