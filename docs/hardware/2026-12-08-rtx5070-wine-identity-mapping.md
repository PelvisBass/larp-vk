# Identity mapping under Wine and Proton (2026-12-08)

RTX 5070, NVIDIA 620.85.02. Windows build of the rig (mingw-w64, static) run with:
native Linux build, wine 11.23 (Arch), GE-Proton11-17 (wine-11.0 Staging), Proton Experimental (wine-11.0).

## Native Linux: `larpvk_rig --validate alias`
```
device: NVIDIA GeForce RTX 5070

view 1 (CPU) at 0x7fdd22e00000
host pointer properties: 0, memoryTypeBits 0xc
import view 1: 0 (memory type 2)
GPU address of view 1: 0x4f60000
view 2 (CPU) at 0x4f60000 == GPU address: ok
shared-address round trip through view 2: 0/1048576 wrong
```

## wine-11.23: `larpvk_rig.exe alias`
```
wine: created the configuration directory '/tmp/claude-1000/s/008009206745/scratchpad/pfx-ac2ff1'
device: NVIDIA GeForce RTX 5070

view 1 (CPU) at 000000f0bce40000
host pointer properties: 0, memoryTypeBits 0xc
import view 1: 0 (memory type 2)
GPU address of view 1: 0x4f60000
view 2 (CPU) at 0000000004f60000 == GPU address: ok
shared-address round trip through view 2: 0/1048576 wrong
```

## wine-11.0 (Staging): `larpvk_rig.exe alias`
```
wine: created the configuration directory '/tmp/claude-1000/s/008009206745/scratchpad/pfx-270dca'
ntsync: up and running.
device: NVIDIA GeForce RTX 5070

view 1 (CPU) at 0000000001450000
host pointer properties: 0, memoryTypeBits 0xc
import view 1: 0 (memory type 2)
GPU address of view 1: 0x4f60000
view 2 (CPU) at 0000000004f60000 == GPU address: ok
shared-address round trip through view 2: 0/1048576 wrong
```

## wine-11.0: `larpvk_rig.exe alias`
```
wine: created the configuration directory '/tmp/claude-1000/s/008009206745/scratchpad/pfx-d9dc98'
ntsync: up and running.
device: NVIDIA GeForce RTX 5070

view 1 (CPU) at 0000000001450000
host pointer properties: 0, memoryTypeBits 0xc
import view 1: 0 (memory type 2)
GPU address of view 1: 0x4f60000
view 2 (CPU) at 0000000004f60000 == GPU address: ok
shared-address round trip through view 2: 0/1048576 wrong
```

## Extension exposure under Wine (vkprobe.exe, NVIDIA device)
```
- [x] VK_EXT_descriptor_heap
- [x] VK_EXT_descriptor_buffer
- [x] VK_KHR_shader_untyped_pointers
- [x] VK_EXT_mutable_descriptor_type
- [x] VK_KHR_robustness2
- [x] VK_EXT_robustness2
- [ ] VK_EXT_map_memory_placed
- [x] VK_KHR_map_memory2
- [x] VK_KHR_device_address_commands
- [x] VK_EXT_external_memory_host
- [x] VK_EXT_memory_budget
- [x] VK_EXT_memory_priority
- [x] VK_EXT_pageable_device_local_memory
- [x] VK_EXT_zero_initialize_device_memory
- [x] VK_EXT_host_image_copy
- [x] VK_EXT_mesh_shader
- [x] VK_KHR_fragment_shader_barycentric
- [x] VK_KHR_shader_float_controls2
- [x] VK_KHR_shader_maximal_reconvergence
- [x] VK_KHR_shader_subgroup_rotate
- [x] VK_KHR_shader_subgroup_uniform_control_flow
- [x] VK_KHR_shader_quad_control
- [x] VK_KHR_shader_expect_assume
- [x] VK_KHR_shader_relaxed_extended_instruction
- [x] VK_EXT_shader_image_atomic_int64
- [x] VK_KHR_shader_atomic_int64
- [x] VK_EXT_shader_atomic_float
- [ ] VK_EXT_shader_atomic_float2
- [x] VK_KHR_ray_query
- [x] VK_KHR_ray_tracing_pipeline
- [x] VK_KHR_acceleration_structure
- [x] VK_KHR_ray_tracing_position_fetch
- [x] VK_KHR_compute_shader_derivatives
- [x] VK_NV_compute_shader_derivatives
- [x] VK_EXT_shader_object
- [x] VK_EXT_graphics_pipeline_library
- [x] VK_EXT_device_generated_commands
- [x] VK_EXT_extended_dynamic_state3
- [x] VK_EXT_vertex_input_dynamic_state
- [x] VK_KHR_unified_image_layouts
- [x] VK_KHR_dynamic_rendering_local_read
- [x] VK_KHR_copy_memory_indirect
- [x] VK_AMD_buffer_marker
- [x] VK_KHR_device_fault
- [x] VK_EXT_device_fault
- [x] VK_EXT_device_address_binding_report
- [x] VK_KHR_present_wait2
- [x] VK_KHR_present_id2
- [x] VK_EXT_present_timing
- [x] VK_NV_low_latency2
- [x] VK_EXT_swapchain_maintenance1
- [x] VK_KHR_swapchain_maintenance1
```
