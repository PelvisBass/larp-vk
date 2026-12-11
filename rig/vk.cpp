// SPDX-License-Identifier: GPL-3.0-or-later
#include "vk.hpp"

#include <cstdlib>
#include <algorithm>
#include <cstdio>
#include <cstring>

#include <mutex>

namespace rig {

std::vector<std::string>& validation_messages() {
    static std::vector<std::string> messages;
    return messages;
}

namespace {

VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                          VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data,
                                          void*) {
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        static std::mutex lock;
        const std::lock_guard<std::mutex> g(lock);
        std::fprintf(stderr, "[validation] %s\n", data->pMessage);
        validation_messages().emplace_back(data->pMessage);
    }
    return VK_FALSE;
}

} // namespace

Context::Context(const Options& options) {
    check(volkInitialize(), "volkInitialize");

    std::vector<const char*> layers;
    std::vector<const char*> inst_exts;
    if (options.validation) {
        layers.push_back("VK_LAYER_KHRONOS_validation");
        inst_exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "larpvk_rig";
    app.apiVersion = VK_API_VERSION_1_4;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledLayerCount = uint32_t(layers.size());
    ici.ppEnabledLayerNames = layers.data();
    ici.enabledExtensionCount = uint32_t(inst_exts.size());
    ici.ppEnabledExtensionNames = inst_exts.data();
    check(vkCreateInstance(&ici, nullptr, &instance_), "vkCreateInstance");
    volkLoadInstance(instance_);

    if (options.validation) {
        VkDebugUtilsMessengerCreateInfoEXT mci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        mci.pfnUserCallback = on_message;
        check(vkCreateDebugUtilsMessengerEXT(instance_, &mci, nullptr, &messenger_), "vkCreateDebugUtilsMessengerEXT");
    }

    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    if (n == 0) throw std::runtime_error("no Vulkan devices");
    std::vector<VkPhysicalDevice> devices(n);
    vkEnumeratePhysicalDevices(instance_, &n, devices.data());
    if (options.device_index >= 0) {
        if (uint32_t(options.device_index) >= n) throw std::runtime_error("device index out of range");
        physical_ = devices[size_t(options.device_index)];
    } else {
        physical_ = devices[0];
        for (auto d : devices) {
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(d, &p);
            if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                physical_ = d;
                break;
            }
        }
    }
    vkGetPhysicalDeviceProperties(physical_, &props_);
    vkGetPhysicalDeviceMemoryProperties(physical_, &mem_props_);

    vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> exts(n);
    vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n, exts.data());
    for (auto& e : exts) extensions_.emplace_back(e.extensionName);

    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> qf(qn);
    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &qn, qf.data());
    queue_family_ = UINT32_MAX;
    for (uint32_t i = 0; i < qn; ++i)
        if (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
            queue_family_ = i;
            break;
        }
    if (queue_family_ == UINT32_MAX) throw std::runtime_error("no compute queue");
    sparse_queue_ = (qf[queue_family_].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) != 0;

    // Features: the baseline subset the rig needs.
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.bufferDeviceAddress = VK_TRUE;
    f12.timelineSemaphore = VK_TRUE;
    f12.vulkanMemoryModel = VK_TRUE;
    f12.vulkanMemoryModelDeviceScope = VK_TRUE;
    f12.scalarBlockLayout = VK_TRUE;
    f12.shaderInt8 = VK_TRUE;
    f12.storageBuffer8BitAccess = VK_TRUE;
    {
        // Non-uniform indexing, as the replacement shaders use it, when supported.
        VkPhysicalDeviceVulkan12Features s12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        q.pNext = &s12;
        vkGetPhysicalDeviceFeatures2(physical_, &q);
        f12.runtimeDescriptorArray = s12.runtimeDescriptorArray;
        f12.shaderUniformTexelBufferArrayNonUniformIndexing = s12.shaderUniformTexelBufferArrayNonUniformIndexing;
        f12.shaderStorageTexelBufferArrayNonUniformIndexing = s12.shaderStorageTexelBufferArrayNonUniformIndexing;
        f12.shaderSampledImageArrayNonUniformIndexing = s12.shaderSampledImageArrayNonUniformIndexing;
        f12.shaderStorageBufferArrayNonUniformIndexing = s12.shaderStorageBufferArrayNonUniformIndexing;
        f12.shaderStorageImageArrayNonUniformIndexing = s12.shaderStorageImageArrayNonUniformIndexing;
        f12.shaderUniformBufferArrayNonUniformIndexing = s12.shaderUniformBufferArrayNonUniformIndexing;
        f12.shaderFloat16 = s12.shaderFloat16;
        // Sampler state the console's samplers use (S4).
        f12.samplerMirrorClampToEdge = s12.samplerMirrorClampToEdge;
        f12.samplerFilterMinmax = s12.samplerFilterMinmax;
        anisotropy_ = q.features.samplerAnisotropy;
        float64_ = q.features.shaderFloat64;
        cube_array_ = q.features.imageCubeArray;
        sparse_binding_ = q.features.sparseBinding;
        sparse_residency_ = q.features.sparseResidencyBuffer;
        supported_robust_buffer_access_ = q.features.robustBufferAccess;
    }
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.synchronization2 = VK_TRUE;
    f13.dynamicRendering = VK_TRUE;
    f13.shaderDemoteToHelperInvocation = VK_TRUE; // discard (S8)
    f13.maintenance4 = VK_TRUE;
    f13.subgroupSizeControl = VK_TRUE;
    f13.computeFullSubgroups = VK_TRUE;
    f12.pNext = &f13;
    // Per-pipeline robustness (core 1.4), when the device has it.
    VkPhysicalDeviceVulkan14Features f14{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
    {
        VkPhysicalDeviceVulkan14Features q14{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
        VkPhysicalDeviceFeatures2 q2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        q2.pNext = &q14;
        vkGetPhysicalDeviceFeatures2(physical_, &q2);
        if (q14.pipelineRobustness) {
            f14.pipelineRobustness = VK_TRUE;
            f13.pNext = &f14;
            pipeline_robustness_ = true;
        }
    }
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.features.shaderInt64 = VK_TRUE;
    f2.features.samplerAnisotropy = anisotropy_;
    f2.features.shaderFloat64 = float64_;
    f2.features.sparseBinding = sparse_binding_;
    f2.features.sparseResidencyBuffer = sparse_residency_;
    f2.features.imageCubeArray = cube_array_;
    {
        VkPhysicalDeviceFeatures core{};
        vkGetPhysicalDeviceFeatures(physical_, &core);
        f2.features.shaderClipDistance = core.shaderClipDistance; // SV_ClipDistance (S8)
        f2.features.shaderCullDistance = core.shaderCullDistance; // SV_CullDistance
        f2.features.shaderResourceMinLod = core.shaderResourceMinLod; // MinLod clamps (S0)
        // DepthClipEnable false (depth clamp instead) and a depth bias clamp,
        // as the game's shadow pipelines have them.
        f2.features.depthClamp = core.depthClamp;
        f2.features.depthBiasClamp = core.depthBiasClamp;
        f2.features.depthBounds = core.depthBounds;           // OMSetDepthBounds (126/frame in capL)
        f2.features.independentBlend = core.independentBlend; // per-target blend (D3D12 IndependentBlendEnable)
        f2.features.dualSrcBlend = core.dualSrcBlend;         // SRC1_COLOR/ALPHA (2,446 draws across 17 frames)
        f2.features.logicOp = core.logicOp;
        f2.features.fillModeNonSolid = core.fillModeNonSolid;
    }
    // Draw parameters: SV_VertexID / SV_InstanceID start at 0 (S8).
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    {
        VkPhysicalDeviceVulkan11Features q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
        VkPhysicalDeviceFeatures2 qi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        qi.pNext = &q;
        vkGetPhysicalDeviceFeatures2(physical_, &qi);
        f11.shaderDrawParameters = q.shaderDrawParameters;
    }
    f11.pNext = &f12;
    f2.pNext = &f11;

    std::vector<const char*> dev_exts;
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT placed{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
    void** tail = pipeline_robustness_ ? &f14.pNext : &f13.pNext;
    if (has_extension(VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME)) {
        VkPhysicalDeviceMapMemoryPlacedFeaturesEXT q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 qf2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        qf2.pNext = &q;
        vkGetPhysicalDeviceFeatures2(physical_, &qf2);
        if (q.memoryMapPlaced) {
            placed.memoryMapPlaced = VK_TRUE;
            placed.memoryUnmapReserve = q.memoryUnmapReserve;
            dev_exts.push_back(VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME);
            *tail = &placed;
            tail = &placed.pNext;
            placed_map_ = true;
        }
    }
    // Ray query and compute derivatives (the title's programs use both).
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asf{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR rqf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    if (has_extension(VK_KHR_RAY_QUERY_EXTENSION_NAME) && has_extension(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
        has_extension(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME)) {
        asf.accelerationStructure = VK_TRUE;
        rqf.rayQuery = VK_TRUE;
        ray_query_ = true;
        asf.pNext = &rqf;
        *tail = &asf;
        tail = &rqf.pNext;
        dev_exts.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        dev_exts.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        dev_exts.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    }
    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR cdf{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
    if (has_extension(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME)) {
        VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR q{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
        VkPhysicalDeviceFeatures2 qd{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        qd.pNext = &q;
        vkGetPhysicalDeviceFeatures2(physical_, &qd);
        cdf.computeDerivativeGroupLinear = q.computeDerivativeGroupLinear;
        cdf.computeDerivativeGroupQuads = q.computeDerivativeGroupQuads;
        *tail = &cdf;
        tail = &cdf.pNext;
        dev_exts.push_back(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);
    }
    // 64-bit image atomics (the title's R64 storage textures).
    VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT i64f{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT};
    if (has_extension(VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME)) {
        VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT q{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 qi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        qi.pNext = &q;
        vkGetPhysicalDeviceFeatures2(physical_, &qi);
        if (q.shaderImageInt64Atomics) {
            i64f.shaderImageInt64Atomics = VK_TRUE;
            *tail = &i64f;
            tail = &i64f.pNext;
            dev_exts.push_back(VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME);
            image_int64_atomics_ = true;
        }
    }
    // Mesh shaders (8,765 of the title's programs, S8).
    VkPhysicalDeviceMeshShaderFeaturesEXT meshf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT};
    if (has_extension(VK_EXT_MESH_SHADER_EXTENSION_NAME)) {
        VkPhysicalDeviceMeshShaderFeaturesEXT q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 qi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        qi.pNext = &q;
        vkGetPhysicalDeviceFeatures2(physical_, &qi);
        if (q.meshShader) {
            meshf.meshShader = VK_TRUE;
            *tail = &meshf;
            tail = &meshf.pNext;
            dev_exts.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
            mesh_shader_ = true;
        }
    }
    // Shader objects: one stage compiled alone (rig gamecompile).
    VkPhysicalDeviceShaderObjectFeaturesEXT objf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_FEATURES_EXT};
    if (has_extension(VK_EXT_SHADER_OBJECT_EXTENSION_NAME)) {
        VkPhysicalDeviceShaderObjectFeaturesEXT q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 qi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        qi.pNext = &q;
        vkGetPhysicalDeviceFeatures2(physical_, &qi);
        if (q.shaderObject) {
            objf.shaderObject = VK_TRUE;
            *tail = &objf;
            tail = &objf.pNext;
            dev_exts.push_back(VK_EXT_SHADER_OBJECT_EXTENSION_NAME);
            shader_object_ = true;
        }
    }
    // Pixel interlock (rasterizer-ordered views; S8).
    VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT lockf{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
    if (has_extension(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME)) {
        VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT q{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 qi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        qi.pNext = &q;
        vkGetPhysicalDeviceFeatures2(physical_, &qi);
        if (q.fragmentShaderPixelInterlock) {
            lockf.fragmentShaderPixelInterlock = VK_TRUE;
            *tail = &lockf;
            tail = &lockf.pNext;
            dev_exts.push_back(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
        }
    }
    // Barycentrics (SV_Barycentrics, attributeAtVertex; S8).
    VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR baryf{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_BARYCENTRIC_FEATURES_KHR};
    if (has_extension(VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME)) {
        VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR q{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_BARYCENTRIC_FEATURES_KHR};
        VkPhysicalDeviceFeatures2 qi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        qi.pNext = &q;
        vkGetPhysicalDeviceFeatures2(physical_, &qi);
        if (q.fragmentShaderBarycentric) {
            baryf.fragmentShaderBarycentric = VK_TRUE;
            *tail = &baryf;
            tail = &baryf.pNext;
            dev_exts.push_back(VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME);
            fragment_barycentric_ = true;
        }
    }
    VkPhysicalDeviceDescriptorHeapFeaturesEXT heapf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_FEATURES_EXT};
    VkPhysicalDeviceShaderUntypedPointersFeaturesKHR untyped{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_UNTYPED_POINTERS_FEATURES_KHR};
    if (has_extension(VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME) &&
        has_extension(VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME)) {
        heapf.descriptorHeap = VK_TRUE;
        untyped.shaderUntypedPointers = VK_TRUE;
        heapf.pNext = &untyped;
        *tail = &heapf;
        tail = &untyped.pNext;
        dev_exts.push_back(VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME);
        dev_exts.push_back(VK_KHR_SHADER_UNTYPED_POINTERS_EXTENSION_NAME);
        descriptor_heap_ = true;
        heap_props_.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT;
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &heap_props_;
        vkGetPhysicalDeviceProperties2(physical_, &p2);
        heap_props_.pNext = nullptr;
    }
    VkPhysicalDeviceRobustness2FeaturesKHR rob2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_KHR};
    if (has_extension(VK_KHR_ROBUSTNESS_2_EXTENSION_NAME)) {
        VkPhysicalDeviceRobustness2FeaturesKHR q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_KHR};
        VkPhysicalDeviceFeatures2 qr{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        qr.pNext = &q;
        vkGetPhysicalDeviceFeatures2(physical_, &qr);
        if (q.nullDescriptor || q.robustBufferAccess2) {
            rob2.nullDescriptor = q.nullDescriptor;
            // Out-of-range raw view reads give 0 and writes are dropped, as
            // D3D12 has it (S1 B2); it needs robustBufferAccess as well.
            if (q.robustBufferAccess2 && supported_robust_buffer_access_) {
                rob2.robustBufferAccess2 = VK_TRUE;
                f2.features.robustBufferAccess = VK_TRUE;
                robust_buffer_access2_ = true;
            }
            *tail = &rob2;
            tail = &rob2.pNext;
            dev_exts.push_back(VK_KHR_ROBUSTNESS_2_EXTENSION_NAME);
            null_descriptor_ = q.nullDescriptor;
        }
    }
    // Maximal reconvergence (S6 §2): wave operations after divergence and in pixel programs with helper lanes.
    VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR recf{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR};
    if (has_extension(VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME)) {
        VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR q{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR};
        VkPhysicalDeviceFeatures2 qi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        qi.pNext = &q;
        vkGetPhysicalDeviceFeatures2(physical_, &qi);
        if (q.shaderMaximalReconvergence) {
            recf.shaderMaximalReconvergence = VK_TRUE;
            *tail = &recf;
            tail = &recf.pNext;
            dev_exts.push_back(VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME);
            maximal_reconvergence_ = true;
        }
    }
    // Unified image layouts (S2 §5): every title texture lives in GENERAL.
    VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR uif{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR};
    if (has_extension(VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME)) {
        VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR q{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR};
        VkPhysicalDeviceFeatures2 qi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        qi.pNext = &q;
        vkGetPhysicalDeviceFeatures2(physical_, &qi);
        if (q.unifiedImageLayouts) {
            uif.unifiedImageLayouts = VK_TRUE;
            *tail = &uif;
            tail = &uif.pNext;
            dev_exts.push_back(VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
            unified_image_layouts_ = true;
        }
    }
    if (has_extension(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME))
        dev_exts.push_back(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);

    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = queue_family_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &f2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = uint32_t(dev_exts.size());
    dci.ppEnabledExtensionNames = dev_exts.data();
    check(vkCreateDevice(physical_, &dci, nullptr, &device_), "vkCreateDevice");
    volkLoadDevice(device_);
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = queue_family_;
    check(vkCreateCommandPool(device_, &pci, nullptr, &pool_), "vkCreateCommandPool");

    VkQueryPoolCreateInfo qpci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qpci.queryCount = 2;
    check(vkCreateQueryPool(device_, &qpci, nullptr, &queries_), "vkCreateQueryPool");
}

Context::~Context() {
    if (device_) {
        vkDeviceWaitIdle(device_);
        vkDestroyQueryPool(device_, queries_, nullptr);
        vkDestroyCommandPool(device_, pool_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (messenger_) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
    if (instance_) vkDestroyInstance(instance_, nullptr);
}

bool Context::has_extension(const char* name) const {
    return std::find(extensions_.begin(), extensions_.end(), name) != extensions_.end();
}

int Context::find_memory_type(VkMemoryPropertyFlags required, VkMemoryPropertyFlags forbidden) const {
    for (uint32_t i = 0; i < mem_props_.memoryTypeCount; ++i) {
        const auto f = mem_props_.memoryTypes[i].propertyFlags;
        if ((f & required) == required && (f & forbidden) == 0) return int(i);
    }
    return -1;
}

Buffer Context::create_buffer(VkDeviceSize size, uint32_t memory_type, bool map) {
    Buffer b;
    b.size = size;
    b.memory_type = memory_type;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    // Every buffer view kind may point into title memory (S1, S5): storage,
    // uniform, and both texel-buffer kinds.
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
                VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    // Buffers may hold the host's acceleration structures and their inputs.
    if (ray_query_)
        bci.usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                     VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    // Any buffer may also hold a descriptor heap.
    VkBufferUsageFlags2CreateInfo usage2{VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO};
    if (descriptor_heap_) {
        usage2.usage = VkBufferUsageFlags2(bci.usage) | VK_BUFFER_USAGE_2_DESCRIPTOR_HEAP_BIT_EXT;
        bci.pNext = &usage2;
    }
    check(vkCreateBuffer(device_, &bci, nullptr, &b.buffer), "vkCreateBuffer");
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device_, b.buffer, &req);
    if (!(req.memoryTypeBits & (1u << memory_type))) throw std::runtime_error("memory type not allowed for buffer");

    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.pNext = &flags;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memory_type;
    check(vkAllocateMemory(device_, &mai, nullptr, &b.memory), "vkAllocateMemory");
    check(vkBindBufferMemory(device_, b.buffer, b.memory, 0), "vkBindBufferMemory");

    VkBufferDeviceAddressInfo ai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    ai.buffer = b.buffer;
    b.address = vkGetBufferDeviceAddress(device_, &ai);

    if (map && (mem_props_.memoryTypes[memory_type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
        check(vkMapMemory(device_, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped), "vkMapMemory");
    return b;
}

void Context::destroy(Buffer& b) {
    if (b.buffer) vkDestroyBuffer(device_, b.buffer, nullptr);
    if (b.memory) vkFreeMemory(device_, b.memory, nullptr);
    b = Buffer{};
}

Context::Pipeline Context::create_compute(std::span<const uint32_t> spirv, uint32_t push_bytes) {
    Pipeline p;
    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = spirv.size_bytes();
    smci.pCode = spirv.data();
    check(vkCreateShaderModule(device_, &smci, nullptr, &p.module), "vkCreateShaderModule");

    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.pushConstantRangeCount = push_bytes ? 1 : 0;
    plci.pPushConstantRanges = &range;
    check(vkCreatePipelineLayout(device_, &plci, nullptr, &p.layout), "vkCreatePipelineLayout");

    VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = p.module;
    cpci.stage.pName = "main";
    cpci.layout = p.layout;
    check(vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &cpci, nullptr, &p.pipeline),
          "vkCreateComputePipelines");
    return p;
}

Context::Pipeline Context::create_compute_heap(std::span<const uint32_t> spirv,
                                               std::span<const VkDescriptorSetAndBindingMappingEXT> mappings) {
    Pipeline p;
    p.heap = true;
    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = spirv.size_bytes();
    smci.pCode = spirv.data();
    check(vkCreateShaderModule(device_, &smci, nullptr, &p.module), "vkCreateShaderModule");
    VkPipelineCreateFlags2CreateInfo flags{VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO};
    flags.flags = VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
    VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpci.pNext = &flags;
    // Experiment: ask for robustBufferAccess2 per pipeline too.
    VkPipelineRobustnessCreateInfo rob{VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO};
    if (std::getenv("RIG_PIPE_ROBUST")) {
        rob.storageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2;
        rob.uniformBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2;
        rob.vertexInputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DEVICE_DEFAULT;
        rob.images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DEVICE_DEFAULT;
        flags.pNext = &rob;
    }
    cpci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = p.module;
    cpci.stage.pName = "main";
    VkShaderDescriptorSetAndBindingMappingInfoEXT map{
        VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT};
    if (!mappings.empty()) {
        map.mappingCount = uint32_t(mappings.size());
        map.pMappings = mappings.data();
        cpci.stage.pNext = &map;
    }
    cpci.layout = VK_NULL_HANDLE;
    check(vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &cpci, nullptr, &p.pipeline),
          "vkCreateComputePipelines (descriptor heap)");
    return p;
}

Context::Pipeline Context::create_graphics_heap(std::span<const uint32_t> vs, std::span<const uint32_t> ps,
                                                std::span<const VkDescriptorSetAndBindingMappingEXT> mappings,
                                                std::span<const VkFormat> color_formats, bool mesh,
                                                const VkPipelineVertexInputStateCreateInfo* vertex_input,
                                                bool depth_test,
                                                std::span<const VkPipelineColorBlendAttachmentState> blend_states) {
    Pipeline p;
    p.mesh = mesh;
    p.heap = true;
    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = vs.size_bytes();
    smci.pCode = vs.data();
    check(vkCreateShaderModule(device_, &smci, nullptr, &p.module), "vkCreateShaderModule (vertex)");
    smci.codeSize = ps.size_bytes();
    smci.pCode = ps.data();
    check(vkCreateShaderModule(device_, &smci, nullptr, &p.module2), "vkCreateShaderModule (pixel)");

    VkShaderDescriptorSetAndBindingMappingInfoEXT map{
        VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT};
    map.mappingCount = uint32_t(mappings.size());
    map.pMappings = mappings.data();
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = mesh ? VK_SHADER_STAGE_MESH_BIT_EXT : VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = p.module;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = p.module2;
    stages[1].pName = "main";
    if (!mappings.empty()) stages[1].pNext = &map;

    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    std::vector<VkPipelineColorBlendAttachmentState> blend(color_formats.size());
    for (size_t i = 0; i < blend.size(); ++i) {
        if (i < blend_states.size()) blend[i] = blend_states[i];
        else blend[i].colorWriteMask = 0xf;
    }
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = uint32_t(blend.size());
    cb.pAttachments = blend.data();
    // With vertex input, strides come when the buffers are bound (S8).
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                  VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = vertex_input && vertex_input->vertexBindingDescriptionCount ? 3 : 2;
    ds.pDynamicStates = dyn;
    // Depth: a D32 target, test LESS, written.
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = dss.depthWriteEnable = VK_TRUE;
    dss.depthCompareOp = VK_COMPARE_OP_LESS;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    if (depth_test) rendering.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
    rendering.colorAttachmentCount = uint32_t(color_formats.size());
    rendering.pColorAttachmentFormats = color_formats.data();
    VkPipelineCreateFlags2CreateInfo flags{VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO};
    flags.flags = VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
    flags.pNext = &rendering;

    VkGraphicsPipelineCreateInfo gpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gpci.pNext = &flags;
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = mesh ? nullptr : vertex_input ? vertex_input : &vi;
    gpci.pInputAssemblyState = mesh ? nullptr : &ia;
    gpci.pViewportState = &vp;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms;
    gpci.pColorBlendState = &cb;
    if (depth_test) gpci.pDepthStencilState = &dss;
    gpci.pDynamicState = &ds;
    gpci.layout = VK_NULL_HANDLE;
    check(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gpci, nullptr, &p.pipeline),
          "vkCreateGraphicsPipelines (descriptor heap)");
    return p;
}

Context::Pipeline Context::create_graphics_case(std::span<const uint32_t> vs, std::span<const uint32_t> ps,
                                                std::span<const VkDescriptorSetAndBindingMappingEXT> vs_mappings,
                                                std::span<const VkDescriptorSetAndBindingMappingEXT> ps_mappings,
                                                std::span<const VkFormat> color_formats, VkCullModeFlags cull,
                                                VkFrontFace front, const VkPipelineColorBlendAttachmentState& blend,
                                                const GraphicsCaseExtra& extra) {
    Pipeline p;
    p.heap = true;
    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = vs.size_bytes();
    smci.pCode = vs.data();
    check(vkCreateShaderModule(device_, &smci, nullptr, &p.module), "vkCreateShaderModule (vertex)");
    if (!ps.empty()) {
        smci.codeSize = ps.size_bytes();
        smci.pCode = ps.data();
        check(vkCreateShaderModule(device_, &smci, nullptr, &p.module2), "vkCreateShaderModule (pixel)");
    }
    p.mesh = extra.mesh;
    VkShaderDescriptorSetAndBindingMappingInfoEXT vmap{VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT},
        pmap = vmap;
    vmap.mappingCount = uint32_t(vs_mappings.size());
    vmap.pMappings = vs_mappings.data();
    pmap.mappingCount = uint32_t(ps_mappings.size());
    pmap.pMappings = ps_mappings.data();
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = extra.mesh ? VK_SHADER_STAGE_MESH_BIT_EXT : VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = p.module;
    stages[0].pName = "main";
    if (!vs_mappings.empty()) stages[0].pNext = &vmap;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = p.module2;
    stages[1].pName = "main";
    if (!ps_mappings.empty()) stages[1].pNext = &pmap;
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = cull;
    rs.frontFace = front;
    rs.lineWidth = 1.0f;
    rs.depthBiasEnable = extra.depth_bias != 0 || extra.depth_bias_slope != 0;
    rs.depthBiasConstantFactor = extra.depth_bias;
    rs.depthBiasClamp = extra.depth_bias_clamp;
    rs.depthBiasSlopeFactor = extra.depth_bias_slope;
    rs.depthClampEnable = !extra.depth_clip;
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = extra.depth_test;
    dss.depthWriteEnable = extra.depth_write;
    dss.depthCompareOp = extra.depth_op;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    std::vector<VkPipelineColorBlendAttachmentState> blends(color_formats.size(), blend);
    if (extra.blends.size() == color_formats.size()) blends = extra.blends;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = uint32_t(blends.size());
    cb.pAttachments = blends.data();
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = uint32_t(color_formats.size());
    rendering.pColorAttachmentFormats = color_formats.data();
    rendering.depthAttachmentFormat = extra.depth_format;
    VkPipelineCreateFlags2CreateInfo flags{VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO};
    flags.flags = VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT;
    flags.pNext = &rendering;
    VkGraphicsPipelineCreateInfo gpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gpci.pNext = &flags;
    gpci.stageCount = ps.empty() ? 1 : 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = extra.mesh ? nullptr : &vi;
    gpci.pInputAssemblyState = extra.mesh ? nullptr : &ia;
    if (extra.depth_format != VK_FORMAT_UNDEFINED) gpci.pDepthStencilState = &dss;
    gpci.pViewportState = &vp;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms;
    gpci.pColorBlendState = &cb;
    gpci.pDynamicState = &ds;
    check(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gpci, nullptr, &p.pipeline),
          "vkCreateGraphicsPipelines (game draw)");
    return p;
}

VkResult Context::compile_shader(VkShaderStageFlagBits stage, std::span<const uint32_t> spirv,
                                 std::span<const VkDescriptorSetAndBindingMappingEXT> mappings) {
    VkShaderDescriptorSetAndBindingMappingInfoEXT map{
        VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT};
    map.mappingCount = uint32_t(mappings.size());
    map.pMappings = mappings.data();
    VkShaderCreateInfoEXT ci{VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT};
    if (!mappings.empty()) ci.pNext = &map;
    ci.flags = VK_SHADER_CREATE_DESCRIPTOR_HEAP_BIT_EXT;
    if (stage == VK_SHADER_STAGE_MESH_BIT_EXT) ci.flags |= VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT;
    ci.stage = stage;
    if (stage == VK_SHADER_STAGE_VERTEX_BIT || stage == VK_SHADER_STAGE_MESH_BIT_EXT)
        ci.nextStage = VK_SHADER_STAGE_FRAGMENT_BIT;
    ci.codeType = VK_SHADER_CODE_TYPE_SPIRV_EXT;
    ci.codeSize = spirv.size_bytes();
    ci.pCode = spirv.data();
    ci.pName = "main";
    static const auto create =
        reinterpret_cast<PFN_vkCreateShadersEXT>(vkGetDeviceProcAddr(device_, "vkCreateShadersEXT"));
    static const auto destroy =
        reinterpret_cast<PFN_vkDestroyShaderEXT>(vkGetDeviceProcAddr(device_, "vkDestroyShaderEXT"));
    VkShaderEXT shader = VK_NULL_HANDLE;
    const VkResult r = create(device_, 1, &ci, nullptr, &shader);
    if (shader) destroy(device_, shader, nullptr);
    return r;
}

std::vector<float> Context::draw(const Pipeline& p, uint32_t width, uint32_t height, uint32_t vertices,
                                 std::span<const std::byte> push, const VkBindHeapInfoEXT* resource_heap,
                                 const VkBindHeapInfoEXT* sampler_heap, const Buffer* vertices_buffer,
                                 VkDeviceSize vertex_stride) {
    const Pipeline* one = &p;
    return draw_passes(std::span<const Pipeline* const>(&one, 1), width, height, vertices, push, resource_heap,
                       sampler_heap, vertices_buffer, vertex_stride, nullptr);
}

std::vector<float> Context::draw_passes(std::span<const Pipeline* const> passes, uint32_t width, uint32_t height,
                                        uint32_t vertices, std::span<const std::byte> push,
                                        const VkBindHeapInfoEXT* resource_heap, const VkBindHeapInfoEXT* sampler_heap,
                                        const Buffer* vertices_buffer, VkDeviceSize vertex_stride,
                                        std::vector<float>* depth_out) {
    struct Target {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    auto make = [&](VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect) {
        Target t;
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = format;
        ici.extent = {width, height, 1};
        ici.mipLevels = ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        check(vkCreateImage(device_, &ici, nullptr, &t.image), "vkCreateImage (draw target)");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(device_, t.image, &req);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        for (uint32_t i = 0; i < mem_props_.memoryTypeCount; ++i)
            if (req.memoryTypeBits & (1u << i)) { mai.memoryTypeIndex = i; break; }
        check(vkAllocateMemory(device_, &mai, nullptr, &t.mem), "vkAllocateMemory (draw target)");
        check(vkBindImageMemory(device_, t.image, t.mem, 0), "vkBindImageMemory");
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = t.image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = format;
        vci.subresourceRange = {aspect, 0, 1, 0, 1};
        check(vkCreateImageView(device_, &vci, nullptr, &t.view), "vkCreateImageView (draw target)");
        return t;
    };
    const Target color = make(VK_FORMAT_R32G32B32A32_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    const Target depth = depth_out ? make(VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                          VK_IMAGE_ASPECT_DEPTH_BIT)
                                   : Target{};
    const VkDeviceSize bytes = VkDeviceSize(width) * height * 16, depth_bytes = VkDeviceSize(width) * height * 4;
    Buffer out = create_buffer(bytes + depth_bytes, uint32_t(find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)));
    submit([&](VkCommandBuffer cb) {
        VkImageMemoryBarrier2 to[2] = {{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}, {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}};
        to[0].dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        to[0].dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        to[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        to[0].image = color.image;
        to[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        to[1].dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        to[1].dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        to[1].newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        to[1].image = depth.image;
        to[1].subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = depth_out ? 2 : 1;
        dep.pImageMemoryBarriers = to;
        vkCmdPipelineBarrier2(cb, &dep);
        VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, datt = att;
        att.imageView = color.view;
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        datt.imageView = depth.view;
        datt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        datt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        datt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        datt.clearValue.depthStencil = {1.0f, 0};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {width, height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &att;
        if (depth_out) ri.pDepthAttachment = &datt;
        vkCmdBeginRendering(cb, &ri);
        for (const Pipeline* p : passes) {
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pipeline);
            if (resource_heap) vkCmdBindResourceHeapEXT(cb, resource_heap);
            if (sampler_heap) vkCmdBindSamplerHeapEXT(cb, sampler_heap);
            if (!push.empty()) {
                VkPushDataInfoEXT pd{VK_STRUCTURE_TYPE_PUSH_DATA_INFO_EXT};
                pd.data = {push.data(), push.size()};
                vkCmdPushDataEXT(cb, &pd);
            }
            const VkViewport vp{0, 0, float(width), float(height), 0, 1};
            vkCmdSetViewport(cb, 0, 1, &vp);
            vkCmdSetScissor(cb, 0, 1, &ri.renderArea);
            if (vertices_buffer) {
                const VkDeviceSize zero = 0;
                vkCmdBindVertexBuffers2(cb, 0, 1, &vertices_buffer->buffer, &zero, nullptr, &vertex_stride);
            }
            if (p->mesh) vkCmdDrawMeshTasksEXT(cb, vertices, 1, 1);
            else vkCmdDraw(cb, vertices, 1, 0, 0);
        }
        vkCmdEndRendering(cb);
        VkImageMemoryBarrier2 from[2] = {to[0], to[1]};
        from[0].srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        from[0].srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        from[0].oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        from[1].srcStageMask = VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        from[1].srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        from[1].oldLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        for (auto& f : from) {
            f.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
            f.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
            f.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        }
        dep.pImageMemoryBarriers = from;
        vkCmdPipelineBarrier2(cb, &dep);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {width, height, 1};
        vkCmdCopyImageToBuffer(cb, color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.buffer, 1, &copy);
        if (depth_out) {
            copy.bufferOffset = bytes;
            copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            vkCmdCopyImageToBuffer(cb, depth.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.buffer, 1, &copy);
        }
        VkMemoryBarrier2 host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo hd{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        hd.memoryBarrierCount = 1;
        hd.pMemoryBarriers = &host;
        vkCmdPipelineBarrier2(cb, &hd);
    });
    std::vector<float> texels(size_t(width) * height * 4);
    std::memcpy(texels.data(), out.mapped, size_t(bytes));
    // LARPVK_DUMP_DRAWS=<prefix>: each draw's target as <prefix><n>.ppm,
    // 32x enlarged; a channel outside [0, 1] is stretched to it (debugging).
    if (const char* prefix = std::getenv("LARPVK_DUMP_DRAWS")) {
        static int n = 0;
        float lo[4], hi[4];
        for (int c = 0; c < 4; ++c) {
            lo[c] = 0.0f;
            hi[c] = 1.0f;
            float mn = texels[size_t(c)], mx = mn;
            for (size_t i = size_t(c); i < texels.size(); i += 4) {
                mn = std::min(mn, texels[i]);
                mx = std::max(mx, texels[i]);
            }
            if ((mn < 0.0f || mx > 1.0f) && mx > mn) {
                lo[c] = mn;
                hi[c] = mx;
            }
        }
        const uint32_t s = 32;
        const std::string path = std::string(prefix) + std::to_string(n++) + ".ppm";
        if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fprintf(f, "P6 %u %u 255\n", width * s, height * s);
            for (uint32_t y = 0; y < height * s; ++y)
                for (uint32_t x = 0; x < width * s; ++x)
                    for (int c = 0; c < 3; ++c) {
                        const float v = texels[(size_t(y / s) * width + x / s) * 4 + size_t(c)];
                        const float t = std::clamp((v - lo[c]) / (hi[c] - lo[c]), 0.0f, 1.0f);
                        std::fputc(int(t * 255.0f + 0.5f), f);
                    }
            std::fclose(f);
        }
        // and alpha alone, grey, as <prefix><n>-alpha.pgm
        if (std::FILE* f = std::fopen((path.substr(0, path.size() - 4) + "-alpha.pgm").c_str(), "wb")) {
            std::fprintf(f, "P5 %u %u 255\n", width * s, height * s);
            for (uint32_t y = 0; y < height * s; ++y)
                for (uint32_t x = 0; x < width * s; ++x) {
                    const float v = texels[(size_t(y / s) * width + x / s) * 4 + 3];
                    std::fputc(int(std::clamp((v - lo[3]) / (hi[3] - lo[3]), 0.0f, 1.0f) * 255.0f + 0.5f), f);
                }
            std::fclose(f);
        }
    }
    if (depth_out) {
        depth_out->resize(size_t(width) * height);
        std::memcpy(depth_out->data(), static_cast<const std::byte*>(out.mapped) + bytes, size_t(depth_bytes));
    }
    destroy(out);
    for (const Target* t : {&color, &depth}) {
        if (t->view) vkDestroyImageView(device_, t->view, nullptr);
        if (t->image) vkDestroyImage(device_, t->image, nullptr);
        if (t->mem) vkFreeMemory(device_, t->mem, nullptr);
    }
    return texels;
}

void Context::destroy(Pipeline& p) {
    if (p.pipeline) vkDestroyPipeline(device_, p.pipeline, nullptr);
    if (p.layout) vkDestroyPipelineLayout(device_, p.layout, nullptr);
    if (p.module) vkDestroyShaderModule(device_, p.module, nullptr);
    if (p.module2) vkDestroyShaderModule(device_, p.module2, nullptr);
    p = Pipeline{};
}

double Context::dispatch(const Pipeline& p, std::span<const std::byte> push, uint32_t gx, uint32_t gy, uint32_t gz,
                         const VkBindHeapInfoEXT* resource_heap, const VkBindHeapInfoEXT* sampler_heap) {
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = pool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cb;
    check(vkAllocateCommandBuffers(device_, &cbai, &cb), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cb, &bi), "vkBeginCommandBuffer");

    // Make host writes visible to the shader, and shader writes to the host.
    VkMemoryBarrier2 before{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    before.srcStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    before.srcAccessMask = VK_ACCESS_2_HOST_WRITE_BIT;
    before.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    before.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &before;
    vkCmdPipelineBarrier2(cb, &dep);

    vkCmdResetQueryPool(cb, queries_, 0, 2);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    if (resource_heap) vkCmdBindResourceHeapEXT(cb, resource_heap);
    if (sampler_heap) vkCmdBindSamplerHeapEXT(cb, sampler_heap);
    if (!push.empty() && p.heap) {
        VkPushDataInfoEXT pd{VK_STRUCTURE_TYPE_PUSH_DATA_INFO_EXT};
        pd.data = {push.data(), push.size()};
        vkCmdPushDataEXT(cb, &pd);
    } else if (!push.empty()) {
        vkCmdPushConstants(cb, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, uint32_t(push.size()), push.data());
    }
    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_NONE, queries_, 0);
    vkCmdDispatch(cb, gx, gy, gz);
    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, queries_, 1);

    VkMemoryBarrier2 after{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    after.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    after.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
    after.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    after.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    dep.pMemoryBarriers = &after;
    vkCmdPipelineBarrier2(cb, &dep);
    check(vkEndCommandBuffer(cb), "vkEndCommandBuffer");

    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    check(vkCreateFence(device_, &fci, nullptr, &fence), "vkCreateFence");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    check(vkQueueSubmit(queue_, 1, &si, fence), "vkQueueSubmit");
    check(vkWaitForFences(device_, 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
    vkDestroyFence(device_, fence, nullptr);

    uint64_t ts[2] = {};
    check(vkGetQueryPoolResults(device_, queries_, 0, 2, sizeof ts, ts, sizeof(uint64_t),
                                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
          "vkGetQueryPoolResults");
    vkFreeCommandBuffers(device_, pool_, 1, &cb);
    return double(ts[1] - ts[0]) * double(props_.limits.timestampPeriod);
}

void Context::submit(const std::function<void(VkCommandBuffer)>& record) {
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = pool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cb;
    check(vkAllocateCommandBuffers(device_, &cbai, &cb), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cb, &bi), "vkBeginCommandBuffer");
    record(cb);
    check(vkEndCommandBuffer(cb), "vkEndCommandBuffer");
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    check(vkCreateFence(device_, &fci, nullptr, &fence), "vkCreateFence");
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    check(vkQueueSubmit(queue_, 1, &si, fence), "vkQueueSubmit");
    check(vkWaitForFences(device_, 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
    vkDestroyFence(device_, fence, nullptr);
    vkFreeCommandBuffers(device_, pool_, 1, &cb);
}

} // namespace rig
