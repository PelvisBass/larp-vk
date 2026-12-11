# ctest driver for cfg.structurizer: EVAL, RIG, SPIRV_VAL, OUT.
file(REMOVE_RECURSE ${OUT})
file(MAKE_DIRECTORY ${OUT}/hand ${OUT}/phi ${OUT}/heap ${OUT}/latch ${OUT}/latch-hand ${OUT}/ops ${OUT}/ops-hand
     ${OUT}/builder-hand ${OUT}/builder)
execute_process(COMMAND ${EVAL} ${OUT}/hand COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
set(ENV{CFG_PHI} 1)
execute_process(COMMAND ${EVAL} ${OUT}/phi 100 1 COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
execute_process(COMMAND ${EVAL} ${OUT}/heap heap COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
# The same, reshaped by larpvk::cfg::single_latches first (cfg_eval fails
# if a shape is left); results must still match the original graphs.
set(ENV{CFG_LATCHES} 1)
execute_process(COMMAND ${EVAL} ${OUT}/latch-hand COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
execute_process(COMMAND ${EVAL} ${OUT}/latch 100 1 COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
# The emitter's op table in every block (CFG_OPS), through single_latches
# and the structurizer, against LLVM semantics on the CPU.
set(ENV{CFG_OPS} 1)
execute_process(COMMAND ${EVAL} ${OUT}/ops-hand COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
execute_process(COMMAND ${EVAL} ${OUT}/ops 100 3 COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
# The same graphs built through larpvk::emit::Builder (phi form, LLVM
# codes, results stored by device address).
unset(ENV{CFG_OPS})
unset(ENV{CFG_LATCHES})
set(ENV{CFG_BUILDER} 1)
execute_process(COMMAND ${EVAL} ${OUT}/builder-hand COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
execute_process(COMMAND ${EVAL} ${OUT}/builder 100 1 COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
file(GLOB modules ${OUT}/hand/*.spv ${OUT}/phi/*.spv ${OUT}/latch-hand/*.spv ${OUT}/latch/*.spv ${OUT}/ops-hand/*.spv
     ${OUT}/ops/*.spv ${OUT}/builder-hand/*.spv ${OUT}/builder/*.spv)
list(LENGTH modules n)
foreach(m IN LISTS modules)
    execute_process(COMMAND ${SPIRV_VAL} --target-env vulkan1.3 ${m} RESULT_VARIABLE r)
    if(r)
        message(FATAL_ERROR "spirv-val: ${m}")
    endif()
    execute_process(COMMAND ${RIG} --validate cfg ${m} RESULT_VARIABLE r OUTPUT_VARIABLE o)
    if(r)
        message(FATAL_ERROR "GPU mismatch: ${m}\n${o}")
    endif()
endforeach()
execute_process(COMMAND ${RIG} --validate heap ${OUT}/heap/heap.spv RESULT_VARIABLE r OUTPUT_VARIABLE o)
if(r)
    message(FATAL_ERROR "heap shader via SPIRVModule:\n${o}")
endif()
# The same heap shader built through larpvk::emit::Builder in the fork's
# DXIL shape (createHandleFromHeap, annotateHandle, rawBufferLoad/Store).
execute_process(COMMAND ${EVAL} ${OUT}/heap heap-builder COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
execute_process(COMMAND ${SPIRV_VAL} --target-env vulkan1.4 ${OUT}/heap/heap-builder.spv RESULT_VARIABLE r)
if(r)
    message(FATAL_ERROR "spirv-val: ${OUT}/heap/heap-builder.spv")
endif()
execute_process(COMMAND ${RIG} --validate heap ${OUT}/heap/heap-builder.spv RESULT_VARIABLE r OUTPUT_VARIABLE o)
if(r)
    message(FATAL_ERROR "heap shader via the builder:\n${o}")
endif()
message(STATUS "${n} structurized modules valid and correct; heap shaders correct")
