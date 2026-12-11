// SPDX-License-Identifier: GPL-3.0-or-later
//
// The rig's Vulkan context: one device, one compute queue, raw memory
// allocation by memory type, and a one-shot compute dispatch. Disposable by
// design (see docs/plan.md, W3): this is a test harness, not a backend.
#pragma once

#include <volk.h>

#include <cstdint>
#include <functional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace rig {

struct VkError : std::runtime_error {
    VkError(const char* what, VkResult r) : std::runtime_error(std::string(what) + " failed: " + std::to_string(r)) {}
};

inline void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw VkError(what, r);
}

struct Options {
    bool validation = false;
    int device_index = -1; // -1: first discrete GPU, else first device
};

/// A buffer with its own memory allocation, device address and (if host
/// visible) mapping.
struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    VkDeviceAddress address = 0;
    void* mapped = nullptr;
    uint32_t memory_type = 0;
};

class Context {
public:
    explicit Context(const Options& options);
    ~Context();
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    VkInstance instance() const { return instance_; }
    VkPhysicalDevice physical() const { return physical_; }
    VkDevice device() const { return device_; }
    const VkPhysicalDeviceProperties& properties() const { return props_; }
    const VkPhysicalDeviceMemoryProperties& memory_properties() const { return mem_props_; }
    bool has_extension(const char* name) const;
    bool placed_map_supported() const { return placed_map_; }
    bool descriptor_heap_supported() const { return descriptor_heap_; }
    /// VK_KHR_robustness2 nullDescriptor: null heap descriptors (S1 null slot).
    bool null_descriptor_supported() const { return null_descriptor_; }
    /// robustBufferAccess2 (with robustBufferAccess) is enabled.
    bool robust_buffer_access2() const { return robust_buffer_access2_; }
    /// VK_KHR_ray_query and VK_KHR_acceleration_structure enabled; buffers
    /// then also carry the acceleration-structure usages.
    bool ray_query_supported() const { return ray_query_; }
    bool image_int64_atomics() const { return image_int64_atomics_; }
    bool mesh_shader() const { return mesh_shader_; }
    bool shader_object() const { return shader_object_; }
    bool fragment_barycentric() const { return fragment_barycentric_; }
    bool maximal_reconvergence() const { return maximal_reconvergence_; }
    bool unified_image_layouts() const { return unified_image_layouts_; }
    /// sparseBinding and sparseResidencyBuffer enabled, and the queue can bind.
    bool sparse_supported() const { return sparse_binding_ && sparse_residency_ && sparse_queue_; }
    VkQueue queue() const { return queue_; }
    /// Valid when descriptor_heap_supported().
    const VkPhysicalDeviceDescriptorHeapPropertiesEXT& heap_properties() const { return heap_props_; }

    /// First memory type with all of `required` flags (and none of
    /// `forbidden`), or -1.
    int find_memory_type(VkMemoryPropertyFlags required, VkMemoryPropertyFlags forbidden = 0) const;

    /// A storage buffer with a device address, in `memory_type`. Mapped if
    /// the type is host visible, unless `map` is false.
    Buffer create_buffer(VkDeviceSize size, uint32_t memory_type, bool map = true);
    void destroy(Buffer& b);

    /// A compute pipeline from SPIR-V words; entry point "main"; push
    /// constant range of `push_bytes` (layout: one range, compute stage).
    struct Pipeline {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkShaderModule module = VK_NULL_HANDLE;
        VkShaderModule module2 = VK_NULL_HANDLE; // graphics: the pixel shader
        bool heap = false; // made with VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT, no layout
        bool mesh = false; // graphics: a mesh program instead of a vertex program
    };
    Pipeline create_compute(std::span<const uint32_t> spirv, uint32_t push_bytes);
    /// A compute pipeline that uses descriptor heaps (no layout; push data
    /// instead of push constants).
    Pipeline create_compute_heap(std::span<const uint32_t> spirv,
                                 std::span<const VkDescriptorSetAndBindingMappingEXT> mappings = {});
    /// A graphics pipeline that uses descriptor heaps: vertex + pixel shader,
    /// dynamic rendering into `color_formats`, mappings for the pixel shader.
    Pipeline create_graphics_heap(std::span<const uint32_t> vs, std::span<const uint32_t> ps,
                                  std::span<const VkDescriptorSetAndBindingMappingEXT> mappings,
                                  std::span<const VkFormat> color_formats, bool mesh = false,
                                  const VkPipelineVertexInputStateCreateInfo* vertex_input = nullptr,
                                  bool depth_test = false,
                                  std::span<const VkPipelineColorBlendAttachmentState> blend = {});
    /// What a game draw has beyond a vertex + pixel pair with no depth: a
    /// mesh stage in the vertex one's place, no pixel stage (`ps` empty), a
    /// depth target and its test.
    struct GraphicsCaseExtra {
        bool mesh = false;
        VkFormat depth_format = VK_FORMAT_UNDEFINED;
        bool depth_test = false, depth_write = false;
        VkCompareOp depth_op = VK_COMPARE_OP_ALWAYS;
        float depth_bias = 0, depth_bias_clamp = 0, depth_bias_slope = 0;
        bool depth_clip = true;
        /// One blend state a target (empty: `blend` for every target).
        std::vector<VkPipelineColorBlendAttachmentState> blends;
    };
    /// A graphics pipeline for a game draw (`rig gamecase`): vertex + pixel
    /// with their own mappings (immediate samplers), triangle lists, the
    /// draw's cull mode and winding, one blend state for every target, no
    /// depth target. Viewport and scissor are dynamic.
    Pipeline create_graphics_case(std::span<const uint32_t> vs, std::span<const uint32_t> ps,
                                  std::span<const VkDescriptorSetAndBindingMappingEXT> vs_mappings,
                                  std::span<const VkDescriptorSetAndBindingMappingEXT> ps_mappings,
                                  std::span<const VkFormat> color_formats, VkCullModeFlags cull, VkFrontFace front,
                                  const VkPipelineColorBlendAttachmentState& blend, const GraphicsCaseExtra& extra);
    void destroy(Pipeline& p);
    /// Compiles one stage alone as a shader object (descriptor heap; mesh
    /// without a task stage) and destroys it: does the driver take it?
    /// Thread-safe.
    VkResult compile_shader(VkShaderStageFlagBits stage, std::span<const uint32_t> spirv,
                            std::span<const VkDescriptorSetAndBindingMappingEXT> mappings);

    /// Record and run one dispatch, wait for it, and return its GPU time in
    /// nanoseconds (timestamp queries).
    double dispatch(const Pipeline& p, std::span<const std::byte> push, uint32_t groups_x, uint32_t groups_y = 1,
                    uint32_t groups_z = 1, const VkBindHeapInfoEXT* resource_heap = nullptr,
                    const VkBindHeapInfoEXT* sampler_heap = nullptr);

    /// Draws `vertices` vertices (a triangle list, no vertex buffers; mesh
    /// pipelines: that many groups) into a
    /// width x height R32G32B32A32_SFLOAT target cleared to 0 and returns
    /// its texels. The pipeline must be made for that one format.
    std::vector<float> draw(const Pipeline& p, uint32_t width, uint32_t height, uint32_t vertices,
                            std::span<const std::byte> push = {}, const VkBindHeapInfoEXT* resource_heap = nullptr,
                            const VkBindHeapInfoEXT* sampler_heap = nullptr, const Buffer* vertices_buffer = nullptr,
                            VkDeviceSize vertex_stride = 0);

    /// Like draw, with each pipeline drawn in turn in one render pass; with
    /// `depth_out`, a D32 target (cleared to 1) too, its values returned
    /// there (pipelines made with `depth_test`).
    std::vector<float> draw_passes(std::span<const Pipeline* const> passes, uint32_t width, uint32_t height,
                                   uint32_t vertices, std::span<const std::byte> push,
                                   const VkBindHeapInfoEXT* resource_heap, const VkBindHeapInfoEXT* sampler_heap,
                                   const Buffer* vertices_buffer, VkDeviceSize vertex_stride,
                                   std::vector<float>* depth_out);

    /// Record commands into a one-time command buffer, submit, and wait.
    void submit(const std::function<void(VkCommandBuffer)>& record);

private:
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkBool32 anisotropy_ = VK_FALSE;
    VkBool32 float64_ = VK_FALSE;
    VkBool32 sparse_binding_ = VK_FALSE;
    VkBool32 sparse_residency_ = VK_FALSE;
    VkBool32 cube_array_ = VK_FALSE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkQueryPool queries_ = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props_{};
    VkPhysicalDeviceMemoryProperties mem_props_{};
    std::vector<std::string> extensions_;
    bool placed_map_ = false;
    bool descriptor_heap_ = false;
    bool null_descriptor_ = false;
    bool robust_buffer_access2_ = false;
    bool pipeline_robustness_ = false;
    bool supported_robust_buffer_access_ = false;
    bool ray_query_ = false;
    bool image_int64_atomics_ = false;
    bool mesh_shader_ = false;
    bool shader_object_ = false;
    bool fragment_barycentric_ = false;
    bool maximal_reconvergence_ = false;
    bool unified_image_layouts_ = false;
    bool sparse_queue_ = false;
    VkPhysicalDeviceDescriptorHeapPropertiesEXT heap_props_{};
};

/// The validation messages seen so far (errors and warnings), for tests.
std::vector<std::string>& validation_messages();

} // namespace rig
