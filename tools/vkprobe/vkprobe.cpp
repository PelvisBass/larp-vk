// vkprobe: print the device facts larp-vk's specs depend on.
//
// For each physical device: identity, the extensions on the baseline list
// (present or missing), and the limits the binding model (S1), memory model
// (S5) and shader semantics (S6) are designed around. The output is plain
// text, stable enough to paste into docs/hardware.md.

#include <volk.h>

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace {

const char* const kExtensions[] = {
    // Binding
    "VK_EXT_descriptor_heap",
    "VK_EXT_descriptor_buffer",
    "VK_KHR_shader_untyped_pointers",
    "VK_EXT_mutable_descriptor_type",
    "VK_KHR_robustness2",
    "VK_EXT_robustness2",
    // Memory
    "VK_EXT_map_memory_placed",
    "VK_KHR_map_memory2",
    "VK_KHR_device_address_commands",
    "VK_EXT_external_memory_host",
    "VK_EXT_memory_budget",
    "VK_EXT_memory_priority",
    "VK_EXT_pageable_device_local_memory",
    "VK_EXT_zero_initialize_device_memory",
    "VK_EXT_host_image_copy",
    // Shaders
    "VK_EXT_mesh_shader",
    "VK_KHR_fragment_shader_barycentric",
    "VK_KHR_shader_float_controls2",
    "VK_KHR_shader_maximal_reconvergence",
    "VK_KHR_shader_subgroup_rotate",
    "VK_KHR_shader_subgroup_uniform_control_flow",
    "VK_KHR_shader_quad_control",
    "VK_KHR_shader_expect_assume",
    "VK_KHR_shader_relaxed_extended_instruction",
    "VK_EXT_shader_image_atomic_int64",
    "VK_KHR_shader_atomic_int64",
    "VK_EXT_shader_atomic_float",
    "VK_EXT_shader_atomic_float2",
    "VK_KHR_ray_query",
    "VK_KHR_ray_tracing_pipeline",
    "VK_KHR_acceleration_structure",
    "VK_KHR_ray_tracing_position_fetch",
    "VK_KHR_compute_shader_derivatives",
    "VK_NV_compute_shader_derivatives",
    // Pipelines and commands
    "VK_EXT_shader_object",
    "VK_EXT_graphics_pipeline_library",
    "VK_EXT_device_generated_commands",
    "VK_EXT_extended_dynamic_state3",
    "VK_EXT_vertex_input_dynamic_state",
    "VK_KHR_unified_image_layouts",
    "VK_KHR_dynamic_rendering_local_read",
    "VK_KHR_copy_memory_indirect",
    "VK_AMD_buffer_marker",
    // Diagnostics and present
    "VK_KHR_device_fault",
    "VK_EXT_device_fault",
    "VK_EXT_device_address_binding_report",
    "VK_KHR_present_wait2",
    "VK_KHR_present_id2",
    "VK_EXT_present_timing",
    "VK_NV_low_latency2",
    "VK_EXT_swapchain_maintenance1",
    "VK_KHR_swapchain_maintenance1",
};

const char* type_name(VkPhysicalDeviceType t) {
    switch (t) {
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return "cpu";
    default: return "other";
    }
}

std::string mem_flags(VkMemoryPropertyFlags f) {
    std::string s;
    auto add = [&](VkMemoryPropertyFlags bit, const char* n) {
        if (f & bit) {
            if (!s.empty()) s += '|';
            s += n;
        }
    };
    add(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "DEVICE_LOCAL");
    add(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, "HOST_VISIBLE");
    add(VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "HOST_COHERENT");
    add(VK_MEMORY_PROPERTY_HOST_CACHED_BIT, "HOST_CACHED");
    add(VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT, "LAZY");
    return s.empty() ? "-" : s;
}

std::string stages(VkShaderStageFlags f) {
    std::string s;
    auto add = [&](VkShaderStageFlags bit, const char* n) {
        if (f & bit) {
            if (!s.empty()) s += '|';
            s += n;
        }
    };
    add(VK_SHADER_STAGE_VERTEX_BIT, "VS");
    add(VK_SHADER_STAGE_FRAGMENT_BIT, "FS");
    add(VK_SHADER_STAGE_COMPUTE_BIT, "CS");
    add(VK_SHADER_STAGE_TASK_BIT_EXT, "TS");
    add(VK_SHADER_STAGE_MESH_BIT_EXT, "MS");
    add(VK_SHADER_STAGE_RAYGEN_BIT_KHR, "RGEN");
    return s.empty() ? "-" : s;
}

void probe(VkPhysicalDevice pd) {
    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> exts(n);
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, exts.data());
    std::set<std::string> have;
    for (auto& e : exts) have.insert(e.extensionName);
    auto has = [&](const char* name) { return have.count(name) != 0; };

    // Properties chain: only structs whose extension is present.
    VkPhysicalDeviceVulkan11Properties p11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES};
    VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceVulkan13Properties p13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
    VkPhysicalDeviceDescriptorHeapPropertiesEXT heap{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT};
    VkPhysicalDeviceDescriptorBufferPropertiesEXT dbuf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT};
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT emh{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceMeshShaderPropertiesEXT mesh{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT};
    VkPhysicalDeviceRayTracingPipelinePropertiesKHR rt{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR};
    VkPhysicalDeviceDeviceGeneratedCommandsPropertiesEXT dgc{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEVICE_GENERATED_COMMANDS_PROPERTIES_EXT};
    VkPhysicalDeviceMapMemoryPlacedPropertiesEXT placedp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};

    void** tail = &p2.pNext;
    auto chain = [&](auto& s) {
        *tail = &s;
        tail = &s.pNext;
    };
    chain(p11);
    chain(p12);
    chain(p13);
    if (has("VK_EXT_descriptor_heap")) chain(heap);
    if (has("VK_EXT_descriptor_buffer")) chain(dbuf);
    if (has("VK_EXT_external_memory_host")) chain(emh);
    if (has("VK_EXT_mesh_shader")) chain(mesh);
    if (has("VK_KHR_ray_tracing_pipeline")) chain(rt);
    if (has("VK_EXT_device_generated_commands")) chain(dgc);
    if (has("VK_EXT_map_memory_placed")) chain(placedp);
    vkGetPhysicalDeviceProperties2(pd, &p2);

    // Features the design depends on.
    VkPhysicalDeviceMaintenance4Properties m4{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES};
    {
        VkPhysicalDeviceProperties2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        q.pNext = &m4;
        vkGetPhysicalDeviceProperties2(pd, &q);
    }
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT placedf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    if (has("VK_EXT_map_memory_placed")) f2.pNext = &placedf;
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    const auto& p = p2.properties;

    std::printf("## %s\n\n", p.deviceName);
    std::printf("- type: %s, vendor 0x%04x, device 0x%04x\n", type_name(p.deviceType), p.vendorID, p.deviceID);
    std::printf("- api: %u.%u.%u, driver: %s %s\n", VK_API_VERSION_MAJOR(p.apiVersion),
                VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion), p12.driverName,
                p12.driverInfo);

    std::printf("\n### Extensions\n\n");
    for (const char* e : kExtensions) std::printf("- [%c] %s\n", has(e) ? 'x' : ' ', e);

    std::printf("\n### Limits\n\n");
    std::printf("- maxPushConstantsSize: %u\n", p.limits.maxPushConstantsSize);
    std::printf("- maxComputeSharedMemorySize: %u\n", p.limits.maxComputeSharedMemorySize);
    std::printf("- maxComputeWorkGroupInvocations: %u\n", p.limits.maxComputeWorkGroupInvocations);
    std::printf("- maxBoundDescriptorSets: %u\n", p.limits.maxBoundDescriptorSets);
    std::printf("- maxStorageBufferRange: %u\n", p.limits.maxStorageBufferRange);
    std::printf("- minStorageBufferOffsetAlignment: %" PRIu64 "\n", p.limits.minStorageBufferOffsetAlignment);
    std::printf("- minTexelBufferOffsetAlignment: %" PRIu64 "\n", p.limits.minTexelBufferOffsetAlignment);
    std::printf("- maxTexelBufferElements: %u\n", p.limits.maxTexelBufferElements);
    std::printf("- maxImageDimension2D: %u, 3D: %u, arrayLayers: %u\n", p.limits.maxImageDimension2D,
                p.limits.maxImageDimension3D, p.limits.maxImageArrayLayers);
    std::printf("- maxSamplerAllocationCount: %u\n", p.limits.maxSamplerAllocationCount);
    std::printf("- sparseAddressSpaceSize: %" PRIu64 "\n", p.limits.sparseAddressSpaceSize);
    std::printf("- sparseBinding %u, sparseResidencyBuffer %u, residencyNonResidentStrict %u\n",
                f2.features.sparseBinding, f2.features.sparseResidencyBuffer,
                p.sparseProperties.residencyNonResidentStrict);
    std::printf("- maxMemoryAllocationCount: %u, maxBufferSize: %" PRIu64 "\n", p.limits.maxMemoryAllocationCount,
                uint64_t(m4.maxBufferSize));
    std::printf("- subgroupSize: %u, supported stages: %s\n", p11.subgroupSize, stages(p11.subgroupSupportedStages).c_str());
    std::printf("- subgroup size control: min %u, max %u, required-size stages: %s\n", p13.minSubgroupSize,
                p13.maxSubgroupSize, stages(p13.requiredSubgroupSizeStages).c_str());
    std::printf("- float controls: denormBehaviorIndependence %d, roundingModeIndependence %d\n",
                p12.denormBehaviorIndependence, p12.roundingModeIndependence);
    std::printf("- shaderDenormPreserveFloat32 %u, shaderDenormFlushToZeroFloat32 %u, "
                "shaderSignedZeroInfNanPreserveFloat32 %u, shaderRoundingModeRTEFloat32 %u\n",
                p12.shaderDenormPreserveFloat32, p12.shaderDenormFlushToZeroFloat32,
                p12.shaderSignedZeroInfNanPreserveFloat32, p12.shaderRoundingModeRTEFloat32);
    std::printf("- shaderDenormPreserveFloat16 %u, shaderDenormFlushToZeroFloat16 %u\n",
                p12.shaderDenormPreserveFloat16, p12.shaderDenormFlushToZeroFloat16);
    std::printf("- maxUpdateAfterBindDescriptorsInAllPools: %u\n", p12.maxUpdateAfterBindDescriptorsInAllPools);
    std::printf("- maxDescriptorSetUpdateAfterBindSampledImages: %u, StorageBuffers: %u, Samplers: %u\n",
                p12.maxDescriptorSetUpdateAfterBindSampledImages, p12.maxDescriptorSetUpdateAfterBindStorageBuffers,
                p12.maxDescriptorSetUpdateAfterBindSamplers);

    if (has("VK_EXT_descriptor_heap")) {
        std::printf("\n### VK_EXT_descriptor_heap\n\n");
        std::printf("- samplerHeapAlignment %" PRIu64 ", resourceHeapAlignment %" PRIu64 "\n",
                    heap.samplerHeapAlignment, heap.resourceHeapAlignment);
        std::printf("- maxSamplerHeapSize %" PRIu64 ", maxResourceHeapSize %" PRIu64 "\n", heap.maxSamplerHeapSize,
                    heap.maxResourceHeapSize);
        std::printf("- minSamplerHeapReservedRange %" PRIu64 ", WithEmbedded %" PRIu64
                    ", minResourceHeapReservedRange %" PRIu64 "\n",
                    heap.minSamplerHeapReservedRange, heap.minSamplerHeapReservedRangeWithEmbedded,
                    heap.minResourceHeapReservedRange);
        std::printf("- samplerDescriptorSize %" PRIu64 ", imageDescriptorSize %" PRIu64
                    ", bufferDescriptorSize %" PRIu64 "\n",
                    heap.samplerDescriptorSize, heap.imageDescriptorSize, heap.bufferDescriptorSize);
        std::printf("- samplerDescriptorAlignment %" PRIu64 ", imageDescriptorAlignment %" PRIu64
                    ", bufferDescriptorAlignment %" PRIu64 "\n",
                    heap.samplerDescriptorAlignment, heap.imageDescriptorAlignment, heap.bufferDescriptorAlignment);
        std::printf("- maxPushDataSize %" PRIu64 ", maxDescriptorHeapEmbeddedSamplers %u\n", heap.maxPushDataSize,
                    heap.maxDescriptorHeapEmbeddedSamplers);
        std::printf("- sparseDescriptorHeaps %u, protectedDescriptorHeaps %u\n", heap.sparseDescriptorHeaps,
                    heap.protectedDescriptorHeaps);
        static const struct {
            VkDescriptorType t;
            const char* n;
        } kTypes[] = {
            {VK_DESCRIPTOR_TYPE_SAMPLER, "SAMPLER"},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, "SAMPLED_IMAGE"},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, "STORAGE_IMAGE"},
            {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, "UNIFORM_TEXEL_BUFFER"},
            {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, "STORAGE_TEXEL_BUFFER"},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, "UNIFORM_BUFFER"},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, "STORAGE_BUFFER"},
            {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, "ACCELERATION_STRUCTURE"},
        };
        if (vkGetPhysicalDeviceDescriptorSizeEXT) {
            for (auto& t : kTypes)
                std::printf("  - size(%s) = %" PRIu64 "\n", t.n, vkGetPhysicalDeviceDescriptorSizeEXT(pd, t.t));
        }
    }

    if (has("VK_EXT_descriptor_buffer")) {
        std::printf("\n### VK_EXT_descriptor_buffer\n\n");
        std::printf("- descriptorBufferOffsetAlignment %" PRIu64 "\n", dbuf.descriptorBufferOffsetAlignment);
        std::printf("- sizes: sampler %zu, sampledImage %zu, storageImage %zu, uniformTexel %zu, storageTexel %zu, "
                    "robustUniformTexel %zu, robustStorageTexel %zu, ubo %zu, ssbo %zu, robustSsbo %zu, as %zu\n",
                    dbuf.samplerDescriptorSize, dbuf.sampledImageDescriptorSize, dbuf.storageImageDescriptorSize,
                    dbuf.uniformTexelBufferDescriptorSize, dbuf.storageTexelBufferDescriptorSize,
                    dbuf.robustUniformTexelBufferDescriptorSize, dbuf.robustStorageTexelBufferDescriptorSize,
                    dbuf.uniformBufferDescriptorSize, dbuf.storageBufferDescriptorSize,
                    dbuf.robustStorageBufferDescriptorSize, dbuf.accelerationStructureDescriptorSize);
        std::printf("- maxResourceDescriptorBufferRange %" PRIu64 ", maxSamplerDescriptorBufferRange %" PRIu64 "\n",
                    dbuf.maxResourceDescriptorBufferRange, dbuf.maxSamplerDescriptorBufferRange);
        std::printf("- maxDescriptorBufferBindings %u, maxResourceDescriptorBufferBindings %u, "
                    "maxSamplerDescriptorBufferBindings %u\n",
                    dbuf.maxDescriptorBufferBindings, dbuf.maxResourceDescriptorBufferBindings,
                    dbuf.maxSamplerDescriptorBufferBindings);
    }

    if (has("VK_EXT_map_memory_placed")) {
        std::printf("\n### VK_EXT_map_memory_placed\n\n- memoryMapPlaced %u, memoryMapRangePlaced %u, "
                    "memoryUnmapReserve %u, minPlacedMemoryMapAlignment %" PRIu64 "\n",
                    placedf.memoryMapPlaced, placedf.memoryMapRangePlaced, placedf.memoryUnmapReserve,
                    uint64_t(placedp.minPlacedMemoryMapAlignment));
    }
    if (has("VK_EXT_external_memory_host")) {
        std::printf("\n### VK_EXT_external_memory_host\n\n- minImportedHostPointerAlignment %" PRIu64 "\n",
                    emh.minImportedHostPointerAlignment);
    }
    if (has("VK_EXT_mesh_shader")) {
        std::printf("\n### VK_EXT_mesh_shader\n\n");
        std::printf("- maxMeshWorkGroupInvocations %u, maxMeshOutputVertices %u, maxMeshOutputPrimitives %u, "
                    "maxMeshSharedMemorySize %u, maxMeshPayloadAndSharedMemorySize %u\n",
                    mesh.maxMeshWorkGroupInvocations, mesh.maxMeshOutputVertices, mesh.maxMeshOutputPrimitives,
                    mesh.maxMeshSharedMemorySize, mesh.maxMeshPayloadAndSharedMemorySize);
        std::printf("- maxTaskWorkGroupInvocations %u, maxTaskPayloadSize %u, prefersLocalInvocationVertexOutput %u, "
                    "prefersCompactVertexOutput %u\n",
                    mesh.maxTaskWorkGroupInvocations, mesh.maxTaskPayloadSize,
                    mesh.prefersLocalInvocationVertexOutput, mesh.prefersCompactVertexOutput);
    }
    if (has("VK_KHR_ray_tracing_pipeline")) {
        std::printf("\n### VK_KHR_ray_tracing_pipeline\n\n- shaderGroupHandleSize %u, maxRayRecursionDepth %u\n",
                    rt.shaderGroupHandleSize, rt.maxRayRecursionDepth);
    }
    if (has("VK_EXT_device_generated_commands")) {
        std::printf("\n### VK_EXT_device_generated_commands\n\n");
        std::printf("- maxIndirectPipelineCount %u, maxIndirectSequenceCount %u, maxIndirectCommandsTokenCount %u, "
                    "supportedIndirectCommandsShaderStages %s\n",
                    dgc.maxIndirectPipelineCount, dgc.maxIndirectSequenceCount, dgc.maxIndirectCommandsTokenCount,
                    stages(dgc.supportedIndirectCommandsShaderStages).c_str());
    }

    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    std::printf("\n### Memory\n\n");
    for (uint32_t i = 0; i < mp.memoryHeapCount; ++i)
        std::printf("- heap %u: %.2f GiB%s\n", i, double(mp.memoryHeaps[i].size) / double(1ull << 30),
                    (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) ? " DEVICE_LOCAL" : "");
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        std::printf("- type %u: heap %u, %s\n", i, mp.memoryTypes[i].heapIndex,
                    mem_flags(mp.memoryTypes[i].propertyFlags).c_str());

    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> qf(qn);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qf.data());
    std::printf("\n### Queue families\n\n");
    for (uint32_t i = 0; i < qn; ++i) {
        auto f = qf[i].queueFlags;
        std::printf("- %u: count %u, %s%s%s%s, timestampValidBits %u\n", i, qf[i].queueCount,
                    (f & VK_QUEUE_GRAPHICS_BIT) ? "G" : "-", (f & VK_QUEUE_COMPUTE_BIT) ? "C" : "-",
                    (f & VK_QUEUE_TRANSFER_BIT) ? "T" : "-", (f & VK_QUEUE_SPARSE_BINDING_BIT) ? "S" : "-",
                    qf[i].timestampValidBits);
    }
    std::printf("\n");
}

} // namespace

int main() {
    if (volkInitialize() != VK_SUCCESS) {
        std::fprintf(stderr, "vkprobe: no Vulkan loader found\n");
        return 1;
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "vkprobe";
    app.apiVersion = VK_API_VERSION_1_4;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) {
        std::fprintf(stderr, "vkprobe: vkCreateInstance failed\n");
        return 1;
    }
    volkLoadInstance(instance);

    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance, &n, nullptr);
    std::vector<VkPhysicalDevice> devices(n);
    vkEnumeratePhysicalDevices(instance, &n, devices.data());
    std::printf("# vkprobe\n\nloader instance version: %u.%u.%u, %u device(s)\n\n",
                VK_API_VERSION_MAJOR(volkGetInstanceVersion()), VK_API_VERSION_MINOR(volkGetInstanceVersion()),
                VK_API_VERSION_PATCH(volkGetInstanceVersion()), n);
    for (auto pd : devices) probe(pd);

    vkDestroyInstance(instance, nullptr);
    return 0;
}
