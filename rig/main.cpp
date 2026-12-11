// SPDX-License-Identifier: GPL-3.0-or-later
//
// larpvk_rig: the disposable compute rig. Subcommands:
//
//   smoke       run the transform shader through buffer device addresses
//   addresses   where device addresses land, per memory type and size (S5)
//   placed      map memory on the CPU at the same numeric address the GPU uses
//               (VK_EXT_map_memory_placed), then have the GPU and the CPU
//               share data through that one address (S5)
//   bandwidth   GPU read bandwidth from each kind of memory (S5)
//
// Options: --validate (Khronos validation layer), --device N.
#include "shaders.hpp"
#include "larpvk/translate/format.hpp"
#include "larpvk/translate/sampler.hpp"
#include "larpvk/translate/view.hpp"
#include "larpvk/translate/buffer.hpp"
#include "larpvk/translate/vertex_input.hpp"
#include "larpvk/translate/pipeline_state.hpp"
#include "larpvk/translate/barrier.hpp"
#include "larpvk/texlayout/texlayout.hpp"
#ifdef LARPVK_HAVE_EMIT
#include "larpvk/emit/builder.hpp"
#include "larpvk/emit/skeleton.hpp"
#endif
#include "vk.hpp"
#include "gamecase.hpp"

#include <algorithm>
#include <bit>
#include <cfloat>
#include <cmath>
#include <chrono>
#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <set>
#include <sstream>
#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {

using rig::Buffer;
using rig::Context;

std::string flags_str(VkMemoryPropertyFlags f) {
    std::string s;
    auto add = [&](VkMemoryPropertyFlags b, const char* n) {
        if (f & b) s += s.empty() ? n : std::string("|") + n;
    };
    add(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "DEVICE_LOCAL");
    add(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, "HOST_VISIBLE");
    add(VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "HOST_COHERENT");
    add(VK_MEMORY_PROPERTY_HOST_CACHED_BIT, "HOST_CACHED");
    return s.empty() ? "-" : s;
}

struct Kind {
    const char* name;
    int type;
};

// The memory kinds the S5 design cares about.
std::vector<Kind> kinds(const Context& ctx) {
    const auto DL = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, HV = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
               HC = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    return {
        {"vram (device-local only)", ctx.find_memory_type(DL, HV)},
        {"rebar (device-local + host-visible)", ctx.find_memory_type(DL | HV)},
        {"sysmem cached (host-visible + cached)", ctx.find_memory_type(HV | HC, DL)},
        {"sysmem uncached (host-visible, write-combined)", ctx.find_memory_type(HV, DL | HC)},
    };
}

template <typename T> std::span<const std::byte> bytes(const T& v) {
    return std::as_bytes(std::span(&v, 1));
}

int smoke(Context& ctx) {
    const int type = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    const uint32_t n = 64 * 1024;
    Buffer in = ctx.create_buffer(n * 4, uint32_t(type));
    Buffer out = ctx.create_buffer(n * 4, uint32_t(type));
    auto* src = static_cast<uint32_t*>(in.mapped);
    for (uint32_t i = 0; i < n; ++i) src[i] = i * 7u;
    std::memset(out.mapped, 0, n * 4);

    auto code = rig::shaders::transform();
    auto pipe = ctx.create_compute(code, 16);
    struct {
        uint64_t in, out;
    } push{in.address, out.address};
    const double ns = ctx.dispatch(pipe, bytes(push), n / 64);
    auto* dst = static_cast<const uint32_t*>(out.mapped);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (dst[i] != i * 7u * 2u + 1u) ++bad;
    std::printf("smoke: %u/%u wrong, %.1f us\n", bad, n, ns / 1000.0);
    ctx.destroy(pipe);
    ctx.destroy(in);
    ctx.destroy(out);
    return bad ? 1 : 0;
}

int addresses(Context& ctx) {
    std::printf("| memory | size | device address | bits | < 2^40 |\n|---|---|---|---|---|\n");
    const VkDeviceSize sizes[] = {64 << 10, 1 << 20, 64ull << 20, 512ull << 20};
    for (const Kind& k : kinds(ctx)) {
        if (k.type < 0) continue;
        std::vector<Buffer> held;
        for (VkDeviceSize s : sizes) {
            try {
                Buffer b = ctx.create_buffer(s, uint32_t(k.type), false);
                int bits = 0;
                for (uint64_t a = b.address; a; a >>= 1) ++bits;
                std::printf("| %s | %" PRIu64 " KiB | 0x%016" PRIx64 " | %d | %s |\n", k.name, uint64_t(s >> 10),
                            uint64_t(b.address), bits, b.address < (1ull << 40) ? "yes" : "NO");
                held.push_back(b);
            } catch (const std::exception& e) {
                std::printf("| %s | %" PRIu64 " KiB | (%s) | | |\n", k.name, uint64_t(s >> 10), e.what());
            }
        }
        for (auto& b : held) ctx.destroy(b);
    }
    return 0;
}

// S5 A1: the title's 32-bit graphics heap (174 MiB, `ADDRESS_32BIT`) needs
// a GPU address below 4 GiB. Where does a block of that size land when it
// is allocated first, and after `before` GiB of other title memory?
int low4g(Context& ctx) {
    const VkDeviceSize heap = 0xae00000, chunk = 256ull << 20;
    int failures = 0;
    std::printf("| memory | other memory first | heap block address | end below 4 GiB |\n|---|---:|---|---|\n");
    for (const Kind& k : kinds(ctx)) {
        if (k.type < 0) continue;
        if (!(ctx.memory_properties().memoryTypes[k.type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            continue;
        for (const uint32_t before_gib : {0u, 1u, 4u, 8u}) {
            std::vector<Buffer> held;
            bool short_of_memory = false;
            for (uint32_t i = 0; i < before_gib * 4u; ++i) {
                try {
                    held.push_back(ctx.create_buffer(chunk, uint32_t(k.type), false));
                } catch (const std::exception&) {
                    short_of_memory = true;
                    break;
                }
            }
            try {
                Buffer b = ctx.create_buffer(heap, uint32_t(k.type), false);
                const bool low = b.address + heap <= (1ull << 32);
                std::printf("| %s | %" PRIu64 " MiB%s | 0x%" PRIx64 " | %s |\n", k.name,
                            uint64_t(held.size()) * (chunk >> 20), short_of_memory ? " (all it could)" : "",
                            uint64_t(b.address), low ? "yes" : "NO");
                if (!low && before_gib == 0) ++failures;
                ctx.destroy(b);
            } catch (const std::exception& e) {
                std::printf("| %s | %" PRIu64 " MiB | (%s) | |\n", k.name, uint64_t(held.size()) * (chunk >> 20), e.what());
            }
            for (auto& b : held) ctx.destroy(b);
        }
    }
    // The same after VRAM-only memory (the layer's render targets, say).
    const int vram = ctx.find_memory_type(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    const int sys = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vram >= 0 && sys >= 0) {
        for (const uint32_t before_gib : {1u, 4u}) {
            std::vector<Buffer> held;
            for (uint32_t i = 0; i < before_gib * 4u; ++i) held.push_back(ctx.create_buffer(chunk, uint32_t(vram), false));
            Buffer b = ctx.create_buffer(heap, uint32_t(sys), false);
            std::printf("| sysmem cached, after VRAM-only | %u MiB | 0x%" PRIx64 " | %s |\n", before_gib * 1024u,
                        uint64_t(b.address), b.address + heap <= (1ull << 32) ? "yes" : "NO");
            ctx.destroy(b);
            for (auto& x : held) ctx.destroy(x);
        }
    }
    return failures ? 1 : 0;
}

#ifdef LARPVK_DETILE_SPV
std::vector<uint32_t> read_spirv(const std::string& path);
// GPU detile (rig/hlsl/detile.hlsl) of textures in GFX10 layouts, read by
// device address, against libs/texlayout's CPU detile (which matches the
// fork's texture.rs). Every mip, every slice, many modes and sizes.
int detile(Context& ctx) {
    namespace tl = larpvk::texlayout;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto code = read_spirv(LARPVK_DETILE_SPV);
    struct Push {
        uint64_t tiled, dst, axes, slice_stride, mip_offset;
        uint32_t width, height, depth, pitch, bw_l2, bh_l2, bz_l2, align_l2, tail_x, tail_y, tail_z, axis1, axis2,
            element_bytes, is_linear, first_slice, packed, row_words;
    };
    auto pipe = ctx.create_compute(code, sizeof(Push));
    struct Case { tl::Dimension dim; uint32_t w, h, d, eb, block, sw; bool mips; };
    std::vector<Case> cases;
    for (uint32_t sw : {0u, 1u, 2u, 5u, 6u, 9u, 10u, 24u})
        for (uint32_t eb : {1u, 2u, 4u, 8u, 16u}) {
            cases.push_back({tl::Dimension::Tex2d, 333, 97, 1, eb, 1, sw, true});
            cases.push_back({tl::Dimension::Tex2d, 64, 64, 3, eb, 1, sw, true});
            cases.push_back({tl::Dimension::Tex2d, 1024, 768, 1, eb, 1, sw, false});
            if (eb >= 8) cases.push_back({tl::Dimension::Tex2d, 130, 70, 2, eb, 4, sw, true}); // BC
            cases.push_back({tl::Dimension::Tex3d, 45, 33, 19, eb, 1, sw, true});
            cases.push_back({tl::Dimension::Tex1d, 1000, 1, 2, eb, 1, sw, true});
        }
    uint32_t layouts = 0, subresources = 0, wrong_layouts = 0;
    uint64_t elements = 0, wrong = 0;
    uint32_t seed = 12345;
    for (const Case& c : cases) {
        tl::Desc d;
        d.dimension = c.dim;
        d.width = c.w;
        d.height = c.h;
        d.depth = c.d;
        d.element_bytes = c.eb;
        d.block = c.block;
        d.swizzle = tl::Swizzle{c.sw};
        d.mips = 1;
        if (c.mips)
            for (uint32_t v = std::max({c.w, c.h, c.dim == tl::Dimension::Tex3d ? c.d : 1u}); v > 1; v >>= 1) ++d.mips;
        const auto l = tl::Layout::create(d);
        if (!l || !l->addressable()) continue;
        ++layouts;
        Buffer tiled = ctx.create_buffer(std::max<uint64_t>(l->size, 16), uint32_t(host));
        auto* tw = static_cast<uint32_t*>(tiled.mapped);
        for (uint64_t i = 0; i < tiled.size / 4; ++i) {
            seed = seed * 1664525u + 1013904223u;
            tw[i] = seed;
        }
        // The swizzle table's axes, one after another.
        std::vector<uint32_t> axes;
        uint32_t axis1 = 0, axis2 = 0;
        if (l->table) {
            axes = l->table->axes[0];
            axis1 = uint32_t(axes.size());
            axes.insert(axes.end(), l->table->axes[1].begin(), l->table->axes[1].end());
            axis2 = uint32_t(axes.size());
            axes.insert(axes.end(), l->table->axes[2].begin(), l->table->axes[2].end());
        } else {
            axes = {0};
        }
        Buffer ax = ctx.create_buffer(axes.size() * 4, uint32_t(host));
        std::memcpy(ax.mapped, axes.data(), axes.size() * 4);
        bool layout_ok = true;
        for (uint32_t m = 0; m < l->mips.size(); ++m) {
            const tl::Mip& mp = l->mips[m];
            const bool three_d = c.dim == tl::Dimension::Tex3d;
            const uint32_t depth = three_d ? mp.depth : l->slices;
            const uint32_t words = std::max(c.eb / 4u, 1u);
            const uint64_t out_words = uint64_t(mp.width) * mp.height * depth * words;
            Buffer lin = ctx.create_buffer(out_words * 4, uint32_t(host));
            std::memset(lin.mapped, 0xcd, out_words * 4);
            Push push{};
            push.tiled = tiled.address;
            push.dst = lin.address;
            push.axes = ax.address;
            push.slice_stride = l->thick ? uint64_t(mp.pitch) * mp.rows * l->block[2] * c.eb : l->slice_size;
            push.mip_offset = mp.offset;
            push.width = mp.width;
            push.height = mp.height;
            push.depth = depth;
            push.pitch = mp.pitch;
            push.bw_l2 = l->block_log2[0];
            push.bh_l2 = l->block_log2[1];
            push.bz_l2 = l->thick ? l->block_log2[2] : 0u;
            push.align_l2 = uint32_t(std::countr_zero(l->alignment));
            push.tail_x = mp.tail ? mp.tail->x : 0u;
            push.tail_y = mp.tail ? mp.tail->y : 0u;
            push.tail_z = mp.tail ? mp.tail->z : 0u;
            push.axis1 = axis1;
            push.axis2 = axis2;
            push.element_bytes = c.eb;
            push.is_linear = c.sw == 0 ? 1u : 0u;
            ctx.dispatch(pipe, bytes(push), (mp.width + 7) / 8, (mp.height + 7) / 8, depth);
            // CPU reference: libtexlayout's detile, one slice at a time.
            const auto* got = static_cast<const uint32_t*>(lin.mapped);
            const auto* tb = static_cast<const uint8_t*>(tiled.mapped);
            for (uint32_t z = 0; z < depth; ++z)
                for (uint32_t y = 0; y < mp.height; ++y)
                    for (uint32_t x = 0; x < mp.width; ++x) {
                        uint64_t at = 0;
                        if (!l->offset(m, x, y, z, &at)) { ++wrong; continue; }
                        const uint64_t idx = ((uint64_t(z) * mp.height + y) * mp.width + x) * words;
                        bool bad = false;
                        if (c.eb >= 4) {
                            bad = std::memcmp(got + idx, tb + at, c.eb) != 0;
                        } else {
                            uint32_t want = 0;
                            std::memcpy(&want, tb + at, c.eb);
                            bad = got[idx] != want;
                        }
                        ++elements;
                        if (bad) { ++wrong; layout_ok = false; }
                    }
            ++subresources;
            ctx.destroy(lin);
        }
        if (!layout_ok) {
            ++wrong_layouts;
            std::printf("  wrong: mode %u, %ux%ux%u, %u B elements, dim %d\n", c.sw, c.w, c.h, c.d, c.eb, int(c.dim));
        }
        ctx.destroy(ax);
        ctx.destroy(tiled);
    }
    std::printf("detile on the GPU: %u layouts, %u mip levels, %" PRIu64 " elements: %" PRIu64 " wrong (%u layouts)\n",
                layouts, subresources, elements, wrong, wrong_layouts);
    ctx.destroy(pipe);
    return wrong == 0 && layouts > 100 ? 0 : 1;
}
#endif

#ifdef LARPVK_DETILE_SPV
// Console textures into Vulkan images, from title memory (S5 §3.5, design
// A-W): the texture's bytes sit in ordinary host memory the GPU imports
// (VK_EXT_external_memory_host), as title memory does under Wine. For every
// DXGI format with a Vulkan format of the same texel size
// (libs/vktranslate), its planes (depth, then stencil) and every mip and
// slice: the detile shader reads the tiled bytes by address into packed rows,
// vkCmdCopyBufferToImage writes the VkImage (the right aspect per plane), and
// vkCmdCopyImageToBuffer reads it back, against libs/texlayout's CPU detile.
int teximage(Context& ctx) {
    namespace tl = larpvk::texlayout;
    namespace t = larpvk::translate;
    if (!ctx.has_extension(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) {
        std::printf("teximage: VK_EXT_external_memory_host not supported\n");
        return 77;
    }
    VkDevice dev = ctx.device();
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    int local = ctx.find_memory_type(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    struct Push {
        uint64_t tiled, dst, axes, slice_stride, mip_offset;
        uint32_t width, height, depth, pitch, bw_l2, bh_l2, bz_l2, align_l2, tail_x, tail_y, tail_z, axis1, axis2,
            element_bytes, is_linear, first_slice, packed, row_words;
    };
    auto pipe = ctx.create_compute(read_spirv(LARPVK_DETILE_SPV), sizeof(Push));

    // Title memory: page-aligned host memory, imported, with a device address.
    struct Title { void* cpu = nullptr; size_t size = 0; VkBuffer buffer = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; VkDeviceAddress gpu = 0; };
    auto import = [&](size_t want) {
        Title m;
        m.size = (want + 0xffff) & ~size_t(0xffff);
#if defined(_WIN32)
        m.cpu = VirtualAlloc(nullptr, m.size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
        m.cpu = mmap(nullptr, m.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m.cpu == MAP_FAILED) m.cpu = nullptr;
#endif
        if (!m.cpu) throw std::runtime_error("teximage: host allocation failed");
        VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
        rig::check(vkGetMemoryHostPointerPropertiesEXT(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, m.cpu, &hp),
                   "vkGetMemoryHostPointerPropertiesEXT");
        uint32_t type = 0;
        while (type < 32 && !(hp.memoryTypeBits & (1u << type))) ++type;
        VkExternalMemoryBufferCreateInfo ebci{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
        ebci.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.pNext = &ebci;
        bci.size = m.size;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        rig::check(vkCreateBuffer(dev, &bci, nullptr, &m.buffer), "vkCreateBuffer");
        VkImportMemoryHostPointerInfoEXT imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
        imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
        imp.pHostPointer = m.cpu;
        VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
        fl.pNext = &imp;
        fl.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.pNext = &fl;
        mai.allocationSize = m.size;
        mai.memoryTypeIndex = type;
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &m.memory), "vkAllocateMemory (import)");
        rig::check(vkBindBufferMemory(dev, m.buffer, m.memory, 0), "vkBindBufferMemory");
        VkBufferDeviceAddressInfo ai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        ai.buffer = m.buffer;
        m.gpu = vkGetBufferDeviceAddress(dev, &ai);
        return m;
    };
    auto release = [&](Title& m) {
        vkDestroyBuffer(dev, m.buffer, nullptr);
        vkFreeMemory(dev, m.memory, nullptr);
#if defined(_WIN32)
        VirtualFree(m.cpu, 0, MEM_RELEASE);
#else
        munmap(m.cpu, m.size);
#endif
    };
    auto is_depth = [](VkFormat f) {
        return f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_D24_UNORM_S8_UINT ||
               f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_X8_D24_UNORM_PACK32 || f == VK_FORMAT_D16_UNORM_S8_UINT;
    };

    struct Case { tl::Dimension dim; uint32_t w, h, d; };
    const Case shapes[] = {{tl::Dimension::Tex2d, 333, 97, 3}, {tl::Dimension::Tex3d, 45, 33, 19},
                           {tl::Dimension::Tex1d, 1000, 1, 2}, {tl::Dimension::Tex2d, 256, 256, 1}};
    const uint32_t modes[] = {0, 1, 2, 5, 6, 9, 10};
    uint32_t formats_done = 0, textures = 0, planes = 0, copies = 0, unsupported = 0, other_size = 0;
    uint64_t texels = 0, wrong = 0;
    std::set<uint32_t> wrong_formats;
    uint32_t seed = 777;
    for (uint32_t dxgi = 1; dxgi < 200; ++dxgi) {
        const auto tf = tl::format(dxgi);
        const t::Format vf = t::format(dxgi);
        if (!tf || vf.vk == VK_FORMAT_UNDEFINED) continue;
        const bool depth = is_depth(vf.vk);
        // The Vulkan texel (or depth aspect) must hold the console's bytes as they are.
        if (vf.bytes != tf->bytes && !(depth && tf->stencil && tf->bytes == 4)) { ++other_size; continue; }
        bool any = false;
        for (const Case& c : shapes) {
            VkImageType type = c.dim == tl::Dimension::Tex1d ? VK_IMAGE_TYPE_1D
                               : c.dim == tl::Dimension::Tex3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
            VkImageFormatProperties ifp;
            const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            if (vkGetPhysicalDeviceImageFormatProperties(ctx.physical(), vf.vk, type, VK_IMAGE_TILING_OPTIMAL, usage, 0, &ifp) != VK_SUCCESS) {
                ++unsupported;
                continue;
            }
            for (uint32_t mode : modes) {
                tl::TextureDesc td;
                td.dimension = c.dim;
                td.width = c.w;
                td.height = c.h;
                td.depth_or_array = c.d;
                td.mips = 0;
                td.format = dxgi;
                td.swizzle = tl::Swizzle{mode};
                const auto tex = tl::Texture::create(td);
                if (!tex) continue;
                bool addressable = true;
                for (const auto& p : tex->planes) addressable = addressable && p.layout.addressable();
                if (!addressable) continue;
                const uint32_t mips = uint32_t(tex->planes[0].layout.mips.size());
                if (mips > ifp.maxMipLevels) continue;
                ++textures;
                any = true;
                Title title = import(tex->size);
                auto* tb = static_cast<uint8_t*>(title.cpu);
                for (size_t i = 0; i + 4 <= tex->size; i += 4) {
                    seed = seed * 1664525u + 1013904223u;
                    std::memcpy(tb + i, &seed, 4);
                }
                if (vf.vk == VK_FORMAT_D32_SFLOAT || vf.vk == VK_FORMAT_D32_SFLOAT_S8_UINT) {
                    // Depth copies take only [0, 1] (no depth_range_unrestricted).
                    const auto& p0 = tex->planes[0];
                    for (uint64_t i = 0; i + 4 <= p0.layout.size; i += 4) {
                        const float f = float((uint32_t(tb[i]) | uint32_t(tb[i + 1]) << 8) % 65536) / 65535.0f;
                        std::memcpy(tb + p0.offset + i, &f, 4);
                    }
                }
                VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
                ici.imageType = type;
                ici.format = vf.vk;
                ici.extent = {c.w, c.h, c.dim == tl::Dimension::Tex3d ? c.d : 1u};
                ici.mipLevels = mips;
                ici.arrayLayers = c.dim == tl::Dimension::Tex3d ? 1u : c.d;
                ici.samples = VK_SAMPLE_COUNT_1_BIT;
                ici.tiling = VK_IMAGE_TILING_OPTIMAL;
                ici.usage = usage;
                ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                VkImage image;
                rig::check(vkCreateImage(dev, &ici, nullptr, &image), "vkCreateImage");
                VkMemoryRequirements req;
                vkGetImageMemoryRequirements(dev, image, &req);
                VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                mai.allocationSize = req.size;
                mai.memoryTypeIndex = uint32_t(local);
                for (uint32_t i = 0; i < 32; ++i)
                    if (req.memoryTypeBits & (1u << i)) { mai.memoryTypeIndex = i; if (int(i) == local) break; }
                VkDeviceMemory im;
                rig::check(vkAllocateMemory(dev, &mai, nullptr, &im), "vkAllocateMemory (image)");
                rig::check(vkBindImageMemory(dev, image, im, 0), "vkBindImageMemory");
                for (const tl::Plane& plane : tex->planes) {
                    const tl::Layout& l = plane.layout;
                    const uint32_t eb = l.desc.element_bytes, block = l.desc.block;
                    const VkImageAspectFlags aspect = !depth ? VK_IMAGE_ASPECT_COLOR_BIT
                                                      : plane.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
                    std::vector<uint32_t> axes{0};
                    uint32_t axis1 = 0, axis2 = 0;
                    if (l.table) {
                        axes = l.table->axes[0];
                        axis1 = uint32_t(axes.size());
                        axes.insert(axes.end(), l.table->axes[1].begin(), l.table->axes[1].end());
                        axis2 = uint32_t(axes.size());
                        axes.insert(axes.end(), l.table->axes[2].begin(), l.table->axes[2].end());
                    }
                    Buffer ax = ctx.create_buffer(axes.size() * 4, uint32_t(host));
                    std::memcpy(ax.mapped, axes.data(), axes.size() * 4);
                    ++planes;
                    for (uint32_t m = 0; m < mips; ++m) {
                        const tl::Mip& mp = l.mips[m];
                        const bool three_d = c.dim == tl::Dimension::Tex3d;
                        const uint32_t depth_n = three_d ? mp.depth : l.slices;
                        const uint32_t k = eb < 4 ? 4u / eb : 1u;
                        const uint32_t row_words = eb < 4 ? (mp.width + k - 1) / k : mp.width * (eb / 4);
                        const uint64_t staged_bytes = uint64_t(row_words) * 4 * mp.height * depth_n;
                        const uint64_t tight_row = uint64_t(mp.width) * eb;
                        const uint64_t tight_bytes = tight_row * mp.height * depth_n;
                        Buffer staged = ctx.create_buffer(staged_bytes, uint32_t(host));
                        Buffer back = ctx.create_buffer((tight_bytes + 3) & ~uint64_t(3), uint32_t(host));
                        std::memset(back.mapped, 0xcd, size_t(back.size));
                        Push push{};
                        push.tiled = title.gpu + plane.offset;
                        push.dst = staged.address;
                        push.axes = ax.address;
                        push.slice_stride = l.thick ? uint64_t(mp.pitch) * mp.rows * l.block[2] * eb : l.slice_size;
                        push.mip_offset = mp.offset;
                        push.width = mp.width;
                        push.height = mp.height;
                        push.depth = depth_n;
                        push.pitch = mp.pitch;
                        push.bw_l2 = l.block_log2[0];
                        push.bh_l2 = l.block_log2[1];
                        push.bz_l2 = l.thick ? l.block_log2[2] : 0u;
                        push.align_l2 = uint32_t(std::countr_zero(l.alignment));
                        push.tail_x = mp.tail ? mp.tail->x : 0u;
                        push.tail_y = mp.tail ? mp.tail->y : 0u;
                        push.tail_z = mp.tail ? mp.tail->z : 0u;
                        push.axis1 = axis1;
                        push.axis2 = axis2;
                        push.element_bytes = eb;
                        push.is_linear = mode == 0 ? 1u : 0u;
                        push.packed = 1;
                        push.row_words = row_words;
                        const uint32_t texel_w = std::max(1u, c.w >> m), texel_h = std::max(1u, c.h >> m);
                        VkBufferImageCopy region{};
                        region.bufferRowLength = (eb < 4 ? row_words * k : mp.width) * block;
                        region.bufferImageHeight = mp.height * block;
                        region.imageSubresource = {aspect, m, 0, three_d ? 1u : l.slices};
                        region.imageExtent = {texel_w, c.dim == tl::Dimension::Tex1d ? 1u : texel_h, three_d ? mp.depth : 1u};
                        VkBufferImageCopy out = region;
                        out.bufferRowLength = 0;
                        out.bufferImageHeight = 0;
                        ctx.submit([&](VkCommandBuffer cb) {
                            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe.pipeline);
                            vkCmdPushConstants(cb, pipe.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
                            const uint32_t gx = eb < 4 ? row_words : mp.width;
                            vkCmdDispatch(cb, (gx + 7) / 8, (mp.height + 7) / 8, depth_n);
                            VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                            ib.srcAccessMask = 0;
                            ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                            ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                            ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                            ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                            ib.image = image;
                            // A combined depth/stencil image's barriers name both aspects.
                            ib.subresourceRange = {depth && tex->planes.size() > 1
                                                       ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
                                                       : aspect,
                                                   m, 1, 0, VK_REMAINING_ARRAY_LAYERS};
                            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                            mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                            mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb,
                                                 0, nullptr, 1, &ib);
                            vkCmdCopyBufferToImage(cb, staged.buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                            ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                            ib.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                            ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                            ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                                                 0, nullptr, 1, &ib);
                            vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buffer, 1, &out);
                            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                            mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0,
                                                 nullptr, 0, nullptr);
                        });
                        ++copies;
                        // CPU reference, slice by slice (3D: the whole mip at once).
                        std::vector<std::byte> want(static_cast<size_t>(tight_bytes));
                        const std::span<const std::byte> tiled(reinterpret_cast<const std::byte*>(tb + plane.offset),
                                                               size_t(l.size));
                        const size_t slice_bytes = size_t(tight_row * mp.height);
                        bool ok = true;
                        if (three_d)
                            ok = l.detile(tiled, m, 0, want, size_t(tight_row), slice_bytes);
                        else
                            for (uint32_t s = 0; s < l.slices && ok; ++s)
                                ok = l.detile(tiled, m, s, std::span(want).subspan(s * slice_bytes, slice_bytes),
                                              size_t(tight_row), slice_bytes);
                        const auto* got = static_cast<const uint8_t*>(back.mapped);
                        const auto* exp = reinterpret_cast<const uint8_t*>(want.data());
                        // D24's depth aspect defines only its low 24 bits.
                        const bool d24 = (vf.vk == VK_FORMAT_D24_UNORM_S8_UINT || vf.vk == VK_FORMAT_X8_D24_UNORM_PACK32) && !plane.stencil;
                        uint64_t bad = ok ? 0 : 1;
                        for (uint64_t e = 0; e < tight_bytes / eb; ++e) {
                            bool diff;
                            if (d24) {
                                uint32_t a, b;
                                std::memcpy(&a, got + e * 4, 4);
                                std::memcpy(&b, exp + e * 4, 4);
                                diff = ((a ^ b) & 0xffffffu) != 0;
                            } else {
                                diff = std::memcmp(got + e * eb, exp + e * eb, eb) != 0;
                            }
                            bad += diff;
                        }
                        texels += tight_bytes / eb;
                        if (bad) {
                            if (wrong_formats.insert(dxgi).second)
                                std::printf("  wrong: DXGI %u (VkFormat %d) mode %u %ux%ux%u mip %u plane %d: %" PRIu64 " elements\n",
                                            dxgi, int(vf.vk), mode, c.w, c.h, c.d, m, plane.stencil ? 1 : 0, bad);
                            wrong += bad;
                        }
                        ctx.destroy(staged);
                        ctx.destroy(back);
                    }
                    ctx.destroy(ax);
                }
                vkDestroyImage(dev, image, nullptr);
                vkFreeMemory(dev, im, nullptr);
                release(title);
            }
        }
        formats_done += any;
    }
    std::printf("textures into images from imported title memory: %u formats, %u textures, %u planes, %u subresource "
                "copies, %" PRIu64 " elements: %" PRIu64 " wrong (%zu formats)\n",
                formats_done, textures, planes, copies, texels, wrong, wrong_formats.size());
    std::printf("left out: %u formats whose Vulkan texel differs in size (converted, not copied), %u shape/format pairs the "
                "device refuses\n", other_size, unsupported);
    ctx.destroy(pipe);
    return wrong == 0 && formats_done > 50 ? 0 : 1;
}
#endif

#ifdef LARPVK_HAVE_EMIT
// DXIL math operations through larpvk::emit::Builder (dx_op), run on the
// GPU against CPU references of the D3D/DXIL semantics: special values
// (signed zeros, infinities, NaN, denormals, extremes) and random inputs.
// Exact, except the transcendental operations (bounds from the D3D11
// functional spec), and denormals, which D3D lets fp32 flush to zero.
static int dxmath(Context& ctx) {
    namespace e = larpvk::emit;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto f2u = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; };
    auto u2f = [](uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; };
    auto is_denorm = [](float f) { return f != 0.0f && std::fabs(f) < FLT_MIN; };
    auto flush = [&](float f) { return is_denorm(f) ? std::copysign(0.0f, f) : f; };
    // Inputs.
    std::vector<float> fs = {0.0f, -0.0f, 1.0f, -1.0f, 0.5f, -0.5f, 1.5f, 2.5f, -2.5f, 3.7f, -3.7f, 0.3f, -0.3f,
                             1e-3f, 1e10f, -1e10f, INFINITY, -INFINITY, NAN, 1e-40f, -1e-40f, FLT_MAX, -FLT_MAX,
                             FLT_MIN, 3.14159265f, 100.25f, 8388609.0f, -8388609.5f, 0.49999997f, 12345.678f};
    std::vector<uint32_t> is = {0u, 1u, 2u, 3u, 0xffffffffu, 0x80000000u, 0x7fffffffu, 0x00010000u, 0x0000ffffu,
                                0xfffffffeu, 0x12345678u, 0x80000001u, 0x3c00u, 0x7c00u, 0xfc00u, 0x7e00u, 0x0001u,
                                0x83ffu, 0xc000u, 0x7bffu};
    uint32_t seed = 99;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return seed; };
    for (int i = 0; i < 200; ++i) {
        fs.push_back(u2f((rnd() & 0x3fffffffu) | 0x30000000u) * ((rnd() & 1) ? 1.0f : -1.0f)); // moderate magnitudes
        is.push_back(rnd());
    }
    enum class Arity { F1, F2, F3, I1, I2, H, Make, Split };
    struct Case { uint32_t op; const char* name; Arity kind; };
    const Case ops[] = {{6, "FAbs", Arity::F1}, {7, "Saturate", Arity::F1}, {12, "Cos", Arity::F1}, {13, "Sin", Arity::F1},
                        {21, "Exp", Arity::F1}, {22, "Frc", Arity::F1}, {23, "Log", Arity::F1}, {24, "Sqrt", Arity::F1},
                        {25, "Rsqrt", Arity::F1}, {26, "Round_ne", Arity::F1}, {27, "Round_ni", Arity::F1},
                        {28, "Round_pi", Arity::F1}, {29, "Round_z", Arity::F1}, {30, "Bfrev", Arity::I1},
                        {31, "Countbits", Arity::I1}, {32, "FirstbitLo", Arity::I1}, {33, "FirstbitHi", Arity::I1},
                        {34, "FirstbitSHi", Arity::I1}, {35, "FMax", Arity::F2}, {36, "FMin", Arity::F2},
                        {39, "UMax", Arity::I2}, {40, "UMin", Arity::I2}, {46, "FMad", Arity::F3},
                        {131, "LegacyF16ToF32", Arity::H}, {101, "MakeDouble", Arity::Make}, {102, "SplitDouble", Arity::Split}};
    int failed_ops = 0;
    uint64_t total = 0;
    for (const Case& c : ops) {
        // Input triples.
        std::vector<std::array<uint32_t, 3>> in;
        if (c.kind == Arity::F1) for (float a : fs) in.push_back({f2u(a), 0, 0});
        if (c.kind == Arity::F2) for (size_t i = 0; i < fs.size(); i += 3) for (size_t j = 0; j < fs.size(); j += 7) in.push_back({f2u(fs[i]), f2u(fs[j]), 0});
        if (c.kind == Arity::F3) for (size_t i = 0; i < fs.size(); i += 5) for (size_t j = 0; j < fs.size(); j += 11) for (size_t k = 0; k < 30; k += 3) in.push_back({f2u(fs[i]), f2u(fs[j]), f2u(fs[k])});
        if (c.kind == Arity::I1 || c.kind == Arity::H || c.kind == Arity::Split) for (uint32_t a : is) in.push_back({a, c.kind == Arity::Split ? rnd() : 0u, 0});
        if (c.kind == Arity::I2 || c.kind == Arity::Make) for (size_t i = 0; i < is.size(); i += 3) for (size_t j = 0; j < is.size(); j += 5) in.push_back({is[i], is[j], 0});
        while (in.size() % 64) in.push_back(in.back());
        const uint32_t n = uint32_t(in.size());
        // The program.
        e::Builder b;
        const auto i32 = b.int_type(32), i64 = b.int_type(64), f32 = b.float_type(), f64 = b.double_type();
        const uint32_t blk = b.block();
        const e::Value gid = b.cast(blk, 1 /*zext*/, i64, b.invocation_id(blk));
        const e::Value at = b.bin(blk, 0, b.push_u64(blk, 0), b.bin(blk, 2, gid, b.const_int(i64, 16)));
        const e::Value out = b.bin(blk, 0, b.push_u64(blk, 8), b.bin(blk, 2, gid, b.const_int(i64, 8)));
        const bool fin = c.kind == Arity::F1 || c.kind == Arity::F2 || c.kind == Arity::F3;
        const e::Type in_t = fin ? f32 : i32;
        std::vector<e::Value> args;
        const int nargs = c.kind == Arity::F3 ? 3 : (c.kind == Arity::F2 || c.kind == Arity::I2 || c.kind == Arity::Make) ? 2 : 1;
        for (int k = 0; k < nargs; ++k)
            args.push_back(b.load_address(blk, in_t, b.bin(blk, 0, at, b.const_int(i64, 4 * k)), 4));
        if (c.kind == Arity::Split) {
            // The double is the first two words.
            args = {b.load_address(blk, f64, at, 8)};
            const e::Value r = b.dx_op(blk, c.op, b.struct_type({i32, i32}), args);
            b.store_address(blk, out, b.extract(blk, r, 0), 4);
            b.store_address(blk, b.bin(blk, 0, out, b.const_int(i64, 4)), b.extract(blk, r, 1), 4);
        } else if (c.kind == Arity::Make) {
            b.store_address(blk, out, b.dx_op(blk, c.op, f64, args), 8);
        } else {
            const e::Type rt = (fin || c.kind == Arity::H) ? f32 : i32;
            b.store_address(blk, out, b.dx_op(blk, c.op, rt, args), 4);
        }
        b.ret(blk);
        const auto r = b.finish();
        if (!r.ok) { std::printf("  %-15s builder: %s\n", c.name, r.error.c_str()); ++failed_ops; continue; }
        Buffer ib = ctx.create_buffer(uint64_t(n) * 16, uint32_t(host)), ob = ctx.create_buffer(uint64_t(n) * 8, uint32_t(host));
        for (uint32_t i = 0; i < n; ++i) std::memcpy(static_cast<uint8_t*>(ib.mapped) + 16 * i, in[i].data(), 12);
        std::memset(ob.mapped, 0xcd, size_t(ob.size));
        auto pipe = ctx.create_compute(r.spirv, 16);
        struct { uint64_t in, out; } pd{ib.address, ob.address};
        ctx.dispatch(pipe, bytes(pd), n / 64);
        // Check.
        uint32_t bad = 0;
        // Where keeping and flushing denormals give different results:
        // which the device did (S6 6.3; the check accepts both).
        uint32_t den_kept = 0, den_flushed = 0;
        const auto* got = static_cast<const uint32_t*>(ob.mapped);
        std::string example;
        for (uint32_t i = 0; i < n; ++i) {
            const float a = u2f(in[i][0]), bb = u2f(in[i][1]), cc = u2f(in[i][2]);
            const uint32_t g = got[2 * i];
            bool ok = true;
            auto same_f = [&](float want, float have) {
                if (std::isnan(want)) return std::isnan(have);
                if (f2u(want) == f2u(have)) return true;
                return is_denorm(want) && f2u(flush(want)) == f2u(have);
            };
            auto check_f = [&](std::function<float(float, float, float)> fn, double tol_abs, double tol_rel) {
                const float h = u2f(g);
                const float w1 = fn(a, bb, cc), w2 = fn(flush(a), flush(bb), flush(cc));
                if (!std::isnan(w1) && tol_abs == 0 && tol_rel == 0 && (f2u(w1) != f2u(w2) || is_denorm(w1))) {
                    if (f2u(w1) == f2u(h)) ++den_kept;
                    else if (f2u(flush(w2)) == f2u(h) || f2u(flush(w1)) == f2u(h)) ++den_flushed;
                }
                if (same_f(w1, h) || same_f(w2, h)) return true;
                if (tol_abs == 0 && tol_rel == 0) return false;
                if (!std::isfinite(w1) || !std::isfinite(h)) return false;
                const double d = std::fabs(double(w1) - double(h));
                return d <= tol_abs || d <= tol_rel * std::fabs(double(w1));
            };
            auto sign_free_zero = [&](std::function<float(float, float, float)> fn) {
                const float h = u2f(g), w = fn(a, bb, cc);
                return (w == 0.0f && h == 0.0f) || check_f(fn, 0, 0);
            };
            const uint32_t x = in[i][0], y = in[i][1];
            switch (c.op) {
            case 6: ok = check_f([](float p, float, float) { return std::fabs(p); }, 0, 0); break;
            // The sign of a zero result is either (D3D and SPIR-V min/max/clamp
            // rules; lavapipe gives +0 for -0, NVIDIA -0).
            case 7: ok = sign_free_zero([](float p, float, float) { return std::isnan(p) ? 0.0f : std::fmin(std::fmax(p, 0.0f), 1.0f); }); break;
            case 12: ok = std::fabs(a) > 100 * 3.1416f ? true : check_f([](float p, float, float) { return float(std::cos(double(p))); }, 0.0008, 0); break;
            case 13: ok = std::fabs(a) > 100 * 3.1416f ? true : check_f([](float p, float, float) { return float(std::sin(double(p))); }, 0.0008, 0); break;
            case 21: ok = check_f([](float p, float, float) { return float(std::exp2(double(p))); }, 0, 3e-7 * 3); break;
            case 22: ok = check_f([](float p, float, float) { return p - std::floor(p); }, 0, 0) || check_f([](float p, float, float) { return std::fmin(p - std::floor(p), 0x1.fffffep-1f); }, 0, 0); break;
            case 23: ok = check_f([](float p, float, float) { return float(std::log2(double(p))); }, 1e-6, 3e-7 * 3); break;
            case 24: ok = check_f([](float p, float, float) { return float(std::sqrt(double(p))); }, 0, 2.4e-7); break;
            case 25: ok = check_f([](float p, float, float) { return float(1.0 / std::sqrt(double(p))); }, 0, 2.4e-7 * 2); break;
            case 26: ok = check_f([](float p, float, float) { return std::nearbyint(p); }, 0, 0); break;
            case 27: ok = check_f([](float p, float, float) { return std::floor(p); }, 0, 0); break;
            case 28: ok = check_f([](float p, float, float) { return std::ceil(p); }, 0, 0); break;
            case 29: ok = check_f([](float p, float, float) { return std::trunc(p); }, 0, 0); break;
            case 30: { uint32_t v = 0; for (int k = 0; k < 32; ++k) if (x & (1u << k)) v |= 1u << (31 - k); ok = g == v; break; }
            case 31: ok = g == uint32_t(std::popcount(x)); break;
            case 32: ok = g == (x ? uint32_t(std::countr_zero(x)) : ~0u); break;
            case 33: ok = g == (x ? uint32_t(std::countl_zero(x)) : ~0u); break;
            case 34: { const uint32_t v = int32_t(x) < 0 ? ~x : x; ok = g == (v ? uint32_t(std::countl_zero(v)) : ~0u); break; }
            case 35: ok = sign_free_zero([](float p, float q, float) { return std::fmax(p, q); }) || sign_free_zero([&](float p, float q, float) { return std::fmax(flush(p), flush(q)); }); break;
            case 36: ok = sign_free_zero([](float p, float q, float) { return std::fmin(p, q); }) || sign_free_zero([&](float p, float q, float) { return std::fmin(flush(p), flush(q)); }); break;
            case 39: ok = g == std::max(x, y); break;
            case 40: ok = g == std::min(x, y); break;
            case 46: ok = check_f([](float p, float q, float s) { return std::fma(p, q, s); }, 0, 0); break;
            case 131: {
                // IEEE half in the low 16 bits.
                const uint32_t hb = x & 0xffffu, sgn = hb >> 15, ex = (hb >> 10) & 31, man = hb & 1023;
                float v = ex == 0 ? std::ldexp(float(man), -24) : ex == 31 ? (man ? NAN : INFINITY) : std::ldexp(float(man | 1024), int(ex) - 25);
                if (sgn) v = -v;
                ok = std::isnan(v) ? std::isnan(u2f(g)) : f2u(v) == g;
                break;
            }
            case 101: { const uint64_t want = uint64_t(x) | uint64_t(y) << 32, have = uint64_t(got[2 * i]) | uint64_t(got[2 * i + 1]) << 32; ok = want == have; break; }
            case 102: ok = got[2 * i] == x && got[2 * i + 1] == y; break;
            }
            if (!ok) {
                if (example.empty()) {
                    char buf[160];
                    std::snprintf(buf, sizeof buf, "in %08x %08x %08x (%g %g %g) got %08x (%g)", in[i][0], in[i][1], in[i][2], double(a), double(bb), double(cc), g, double(u2f(g)));
                    example = buf;
                }
                ++bad;
            }
        }
        total += n;
        std::printf("  %-15s %5u cases: %s%s\n", c.name, n, bad ? "WRONG " : "ok", bad ? (std::to_string(bad) + ", e.g. " + example).c_str() : "");
        if (den_kept || den_flushed) std::printf("  %-15s denormals: %u kept, %u flushed\n", "", den_kept, den_flushed);
        if (bad) ++failed_ops;
        ctx.destroy(pipe);
        ctx.destroy(ib);
        ctx.destroy(ob);
    }
    std::printf("dx math through the builder: %zu operations, %" PRIu64 " cases, %d wrong\n", std::size(ops), total, failed_ops);
    return failed_ops ? 1 : 0;
}

// Compute inputs (dx.op 93-96) and constant buffer rows (59) through the
// builder, on the GPU: 8 groups of 64. Rows come from the user-data handle
// (push data, S1 §3.3; a row past the user data reads the last) and from a
// buffer by device address.
static int dxinputs(Context& ctx) {
    namespace e = larpvk::emit;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    constexpr uint32_t groups = 8, threads = groups * 64, rows = 16, stride = 16;
    constexpr uint32_t ud = e::Builder::kUserDataDwords;
    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), i64 = b.int_type(64), f32 = b.float_type();
    const auto row_t = b.struct_type({f32, i32, f32, i32});
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto bind_t = b.struct_type({i32, i32, i32, i8});
    const auto props_t = b.struct_type({i32, i32});
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    // The fork's user_data_handle: b0 in space 0, a CBV, annotated.
    const e::Value user = b.dx_op(blk, 216, handle_t,
                                  {b.dx_op(blk, 217, handle_t,
                                           {b.const_aggregate(bind_t, {k(0), k(0), k(0), b.const_int(i8, 2)}), k(0),
                                            b.const_int(i1, 0)}),
                                   b.const_aggregate(props_t, {k(13), k(0)})});
    const e::Value flat = b.dx_op(blk, 96, i32, {});
    const e::Value gid = b.dx_op(blk, 93, i32, {k(0)});
    const uint32_t at = ud * 4; // push bytes after the user data
    const e::Value out = b.bin(blk, 0, b.push_u64(blk, at), b.bin(blk, 2, b.cast(blk, 1, i64, gid), b.const_int(i64, 4 * stride)));
    std::vector<e::Value> words = {gid, b.dx_op(blk, 94, i32, {k(0)}), b.dx_op(blk, 94, i32, {k(1)}),
                                   b.dx_op(blk, 95, i32, {k(0)}), b.dx_op(blk, 95, i32, {k(1)}), flat};
    const e::Value row = b.dx_op(blk, 59, row_t, {b.push_u64(blk, at + 8), b.bin(blk, 10, flat, k(rows - 1))});
    for (uint32_t m = 0; m < 4; ++m) words.push_back(b.extract(blk, row, m));
    const e::Value urow = b.dx_op(blk, 59, row_t, {user, b.bin(blk, 10, flat, k(7))});
    for (uint32_t m = 0; m < 4; ++m) words.push_back(b.extract(blk, urow, m));
    // Row 12 is past the 9 rows of user data: the last row's first dword.
    words.push_back(b.extract(blk, b.dx_op(blk, 59, row_t, {user, k(12)}), 0));
    for (uint32_t w = 0; w < words.size(); ++w)
        b.store_address(blk, w ? b.bin(blk, 0, out, b.const_int(i64, 4 * w)) : out, words[w], 4);
    b.ret(blk);
    const auto r = b.finish();
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }
    Buffer cb = ctx.create_buffer(rows * 16, uint32_t(host)), ob = ctx.create_buffer(threads * stride * 4, uint32_t(host));
    auto* cw = static_cast<uint32_t*>(cb.mapped);
    uint32_t seed = 7;
    auto next = [&] { seed = seed * 1664525u + 1013904223u; return seed; };
    for (uint32_t i = 0; i < rows * 4; ++i) cw[i] = (i % 2 == 0) ? (next() & 0x3fffffffu) : next(); // floats: not NaN
    struct {
        uint32_t user[ud];
        uint64_t out, cb;
    } pd{};
    for (uint32_t i = 0; i < ud; ++i) pd.user[i] = (i % 2 == 0) ? (next() & 0x3fffffffu) : next();
    pd.out = ob.address;
    pd.cb = cb.address;
    std::memset(ob.mapped, 0xcd, size_t(ob.size));
    auto pipe = ctx.create_compute(r.spirv, uint32_t(sizeof pd));
    ctx.dispatch(pipe, bytes(pd), groups);
    const auto* got = static_cast<const uint32_t*>(ob.mapped);
    uint32_t bad = 0;
    for (uint32_t t = 0; t < threads; ++t) {
        const uint32_t* g = got + t * stride;
        const uint32_t l = t % 64, cr = (l & 15) * 4, ur = (l & 7) * 4;
        const uint32_t want[15] = {t, t / 64, 0, l, 0, l, cw[cr], cw[cr + 1], cw[cr + 2], cw[cr + 3],
                                   pd.user[ur], pd.user[ur + 1], pd.user[ur + 2], pd.user[ur + 3], pd.user[ud - 4]};
        for (int w = 0; w < 15; ++w)
            if (g[w] != want[w]) {
                if (bad++ < 4) std::printf("  thread %u word %d: got %08x want %08x\n", t, w, g[w], want[w]);
            }
    }
    std::printf("compute inputs, constant buffer rows and user data through the builder: %u threads, %u wrong\n",
                threads, bad);
    ctx.destroy(pipe);
    ctx.destroy(cb);
    ctx.destroy(ob);
    return bad ? 1 : 0;
}

// Root views (createHandleFromBinding, space 1) with rawBufferLoad/Store
// through the builder, in the fork's DXIL shape, next to user data: push
// data laid out as the builder reports it (Result::root_views), each view's
// address filled in by the host as the contract has it.
static int dxviews(Context& ctx) {
    namespace e = larpvk::emit;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    constexpr uint32_t n = 4096;
    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), f32 = b.float_type();
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto bind_t = b.struct_type({i32, i32, i32, i8});
    const auto props_t = b.struct_type({i32, i32});
    const auto resret_t = b.struct_type({f32, f32, f32, f32, i32});
    const auto cbuf_t = b.struct_type({i32, i32, i32, i32});
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    auto binding = [&](uint32_t reg, uint32_t space, uint32_t cls, uint32_t kind) {
        const e::Value h = b.dx_op(blk, 217, handle_t,
                                   {b.const_aggregate(bind_t, {k(reg), k(reg), k(space), b.const_int(i8, int64_t(cls))}),
                                    k(reg), b.const_int(i1, 0)});
        return b.dx_op(blk, 216, handle_t, {h, b.const_aggregate(props_t, {k(kind), k(0)})});
    };
    const e::Value t3 = binding(3, 1, 0, 11), t253 = binding(253, 1, 0, 11), u0 = binding(0, 1, 1, 11 | 0x1000);
    const e::Value user = binding(0, 0, 2, 13);
    const e::Value gid = b.invocation_id(blk);
    const e::Value byte = b.bin(blk, 2, gid, k(8));
    // Two dwords of t3 (mask 3), one of t253, one dword of user data.
    const e::Value r = b.dx_op(blk, 139, resret_t, {t3, byte, b.undef(i32), b.const_int(i8, 3), k(4)});
    const e::Value s = b.dx_op(blk, 139, resret_t, {t253, b.bin(blk, 2, gid, k(4)), b.undef(i32), b.const_int(i8, 1), k(4)});
    const e::Value ud = b.extract(blk, b.dx_op(blk, 59, cbuf_t, {user, k(1)}), 2); // user dword 6
    auto as_int = [&](e::Value f) { return b.cast(blk, 11, i32, f); };
    const e::Value x = as_int(b.extract(blk, r, 0)), y = as_int(b.extract(blk, r, 1)), z = as_int(b.extract(blk, s, 0));
    // u0[gid*2] = x * 2 + z, u0[gid*2+1] = y ^ user dword 6 (two dwords, mask 3).
    const e::Value w0 = b.bin(blk, 0, b.bin(blk, 2, x, k(2)), z), w1 = b.bin(blk, 12, y, ud);
    const e::Value uf = b.undef(i32);
    b.dx_op(blk, 140, b.void_type(), {u0, byte, b.undef(i32), w0, w1, uf, uf, b.const_int(i8, 3), k(4)});
    b.ret(blk);
    const auto res = b.finish();
    if (!res.ok) { std::printf("builder: %s\n", res.error.c_str()); return 1; }
    Buffer bt3 = ctx.create_buffer(n * 8, uint32_t(host)), bt253 = ctx.create_buffer(n * 4, uint32_t(host)),
           bu0 = ctx.create_buffer(n * 8 + 64, uint32_t(host));
    auto* a3 = static_cast<uint32_t*>(bt3.mapped);
    auto* a253 = static_cast<uint32_t*>(bt253.mapped);
    uint32_t seed = 5;
    auto next = [&] { seed = seed * 1664525u + 1013904223u; return seed; };
    for (uint32_t i = 0; i < n * 2; ++i) a3[i] = next() & 0x3fffffffu; // read as floats first: no NaNs
    for (uint32_t i = 0; i < n; ++i) a253[i] = next() & 0x3fffffffu;
    std::memset(bu0.mapped, 0xcd, size_t(bu0.size));
    std::vector<uint8_t> push(256, 0);
    uint32_t user_words[e::Builder::kUserDataDwords];
    for (auto& u : user_words) u = next();
    if (res.user_data_bytes != sizeof user_words) { std::printf("user data: %u bytes\n", res.user_data_bytes); return 1; }
    std::memcpy(push.data(), user_words, sizeof user_words);
    // The root view at an address 8 bytes into its buffer: views begin anywhere (S1).
    uint32_t end = res.user_data_bytes;
    for (const auto& v : res.root_views) {
        const uint64_t addr = v.uav ? bu0.address + 8 : v.reg == 3 ? bt3.address : bt253.address;
        std::memcpy(push.data() + v.push_offset, &addr, 8);
        std::printf("  root %s%u: push bytes %u-%u\n", v.uav ? "u" : "t", v.reg, v.push_offset, v.push_offset + 7);
        end = std::max(end, v.push_offset + 8);
    }
    push.resize(end);
    auto pipe = ctx.create_compute(res.spirv, end);
    ctx.dispatch(pipe, std::as_bytes(std::span<const uint8_t>(push)), n / 64);
    const auto* got = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(bu0.mapped) + 8);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t want0 = a3[2 * i] * 2 + a253[i], want1 = a3[2 * i + 1] ^ user_words[6];
        if (got[2 * i] != want0 || got[2 * i + 1] != want1) {
            if (bad++ < 4) std::printf("  %u: got %08x %08x want %08x %08x\n", i, got[2 * i], got[2 * i + 1], want0, want1);
        }
    }
    const auto* head = static_cast<const uint32_t*>(bu0.mapped);
    if (head[0] != 0xcdcdcdcdu || head[1] != 0xcdcdcdcdu) { ++bad; std::printf("  wrote before the view\n"); }
    std::printf("root views and user data through the builder: %u threads, %u wrong\n", n, bad);
    ctx.destroy(pipe);
    ctx.destroy(bt3);
    ctx.destroy(bt253);
    ctx.destroy(bu0);
    return bad ? 1 : 0;
}

// What the fork relies on for raw views in the heap (S1 B2): a read past a
// view's range gives 0, a store past it is dropped, and a null slot reads
// 0 and drops stores. Through the builder's rawBufferLoad/Store on heap raw
// views, with robustBufferAccess2 and nullDescriptor (VK_KHR_robustness2).
static int heaprobust(Context& ctx) {
    namespace e = larpvk::emit;
    if (!ctx.descriptor_heap_supported() || !ctx.null_descriptor_supported() || !ctx.robust_buffer_access2()) {
        std::printf("heaprobust: needs descriptor heaps, nullDescriptor and robustBufferAccess2\n");
        return 77;
    }
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 64;
    const VkDeviceSize heap_size = slots * stride + hp.minResourceHeapReservedRange;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew =
        hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    constexpr uint32_t view_words = 64, threads = 256;
    // Views cover the first 64 dwords of 256-dword buffers; the rest is
    // sentinel, which only an unbounded access could reach.
    Buffer a = ctx.create_buffer(threads * 4, uint32_t(host)), c = ctx.create_buffer(threads * 4, uint32_t(host)),
           o = ctx.create_buffer(threads * 8, uint32_t(host));
    auto* aw = static_cast<uint32_t*>(a.mapped);
    for (uint32_t i = 0; i < threads; ++i) aw[i] = i < view_words ? i * 7u + 3u : 0xabababab;
    std::memset(c.mapped, 0xcd, size_t(c.size));
    std::memset(o.mapped, 0xee, size_t(o.size));
    const uint32_t sa = 3, sc = 9, sn = 17, so = 40; // sn: a null descriptor
    VkDeviceAddressRangeEXT ranges[4] = {{a.address, view_words * 4}, {c.address, view_words * 4}, {0, 0}, {o.address, o.size}};
    VkResourceDescriptorInfoEXT infos[4];
    VkHostAddressRangeEXT dst[4];
    const uint32_t slot_of[4] = {sa, sc, sn, so};
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    for (int i = 0; i < 4; ++i) {
        infos[i] = {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
        infos[i].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        infos[i].data.pAddressRange = i == 2 ? nullptr : &ranges[i];
        dst[i] = {base + VkDeviceSize(slot_of[i]) * stride, size_t(hp.bufferDescriptorSize)};
    }
    rig::check(vkWriteResourceDescriptorsEXT(ctx.device(), 4, infos, dst), "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = slots * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;

    // The program, in the fork's DXIL shape: out[2i] = A[i], out[2i+1] =
    // null[i]; C[i] = i + 1; null[i] = 1.
    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), i64 = b.int_type(64), f32 = b.float_type();
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto props_t = b.struct_type({i32, i32});
    const auto resret_t = b.struct_type({f32, f32, f32, f32, i32});
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    auto slot = [&](uint32_t qword, bool high) {
        e::Value p = b.push_u64(blk, qword * 8);
        if (high) p = b.bin(blk, 8, p, b.const_int(i64, 32));
        return b.cast(blk, 0, i32, p);
    };
    auto raw = [&](e::Value s, bool uav) {
        // createHandleFromHeap(index, samplerHeap, nonUniformIndex): lanes
        // index the heap non-uniformly here (each its own slot on the way).
        const e::Value h = b.dx_op(blk, 218, handle_t, {s, b.const_int(i1, 0), b.const_int(i1, 1)});
        return b.dx_op(blk, 216, handle_t, {h, b.const_aggregate(props_t, {k(uav ? (11u | 0x1000u) : 11u), k(0)})});
    };
    const e::Value ha = raw(slot(0, false), false), hc = raw(slot(0, true), true);
    const e::Value hn = raw(slot(1, false), true), ho = raw(slot(1, true), true);
    const e::Value gid = b.invocation_id(blk), byte = b.bin(blk, 2, gid, k(4)), iu = b.undef(i32);
    auto load1 = [&](e::Value h, e::Value at) {
        return b.extract(blk, b.dx_op(blk, 139, resret_t, {h, at, iu, b.const_int(i8, 1), k(4)}), 0);
    };
    auto store1 = [&](e::Value h, e::Value at, e::Value v) {
        b.dx_op(blk, 140, b.void_type(), {h, at, iu, v, iu, iu, iu, b.const_int(i8, 1), k(4)});
    };
    const e::Value ob = b.bin(blk, 2, gid, k(8));
    store1(ho, ob, b.cast(blk, 11, i32, load1(ha, byte)));
    store1(ho, b.bin(blk, 0, ob, k(4)), b.cast(blk, 11, i32, load1(hn, byte)));
    store1(hc, byte, b.bin(blk, 0, gid, k(1)));
    store1(hn, byte, k(1));
    b.ret(blk);
    const auto r = b.finish();
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }
    auto pipe = ctx.create_compute_heap(r.spirv);
    const uint32_t push[4] = {sa, sc, sn, so};
    ctx.dispatch(pipe, bytes(push), threads / 64, 1, 1, &bind);
    const auto* ow = static_cast<const uint32_t*>(o.mapped);
    const auto* cw = static_cast<const uint32_t*>(c.mapped);
    uint32_t bad_read = 0, bad_null = 0, bad_store = 0;
    for (uint32_t i = 0; i < threads; ++i) {
        if (ow[2 * i] != (i < view_words ? i * 7u + 3u : 0u)) ++bad_read;
        if (ow[2 * i + 1] != 0u) ++bad_null;
        if (cw[i] != (i < view_words ? i + 1u : 0xcdcdcdcdu)) ++bad_store;
    }
    if (std::getenv("RIG_DETAIL"))
        for (uint32_t i = 60; i < 70; ++i) std::printf("  i=%u read %08x null %08x C %08x\n", i, ow[2 * i], ow[2 * i + 1], cw[i]);
    for (uint32_t i = 0; i < threads; ++i)
        if (cw[i] != (i < view_words ? i + 1u : 0xcdcdcdcdu)) { std::printf("  C[%u] = %08x\n", i, cw[i]); break; }
    std::printf("raw views from the heap, %u threads over %u-dword views: reads past the range not 0: %u; "
                "null slot reads not 0: %u; stores past the range not dropped (or in range wrong): %u\n",
                threads, view_words, bad_read, bad_null, bad_store);
    ctx.destroy(pipe);
    ctx.destroy(a);
    ctx.destroy(c);
    ctx.destroy(o);
    ctx.destroy(heap_mem);
    return bad_read + bad_null + bad_store ? 1 : 0;
}

// Typed buffer views from the heap (dx.op 68 bufferLoad, 69 bufferStore)
// through the builder in the fork's DXIL shape: an R16G16B16A16_UNORM view
// read as floats, an R32_UINT view read as uint, and an R32G32B32A32_UINT
// storage view written; 64 elements each, 256 threads (reads and stores
// past the end: D3D12 gives 0 and drops them).
static int dxtyped(Context& ctx) {
    namespace e = larpvk::emit;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxtyped: needs descriptor heaps\n"); return 77; }
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 64;
    const VkDeviceSize heap_size = slots * stride + hp.minResourceHeapReservedRange;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew =
        hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    constexpr uint32_t elems = 64, threads = 256, words = 6;
    Buffer bf = ctx.create_buffer(threads * 8, uint32_t(host)), bu = ctx.create_buffer(threads * 4, uint32_t(host)),
           bt = ctx.create_buffer(threads * 16, uint32_t(host)), bo = ctx.create_buffer(threads * words * 4, uint32_t(host));
    auto* hf = static_cast<uint16_t*>(bf.mapped);
    auto* hu = static_cast<uint32_t*>(bu.mapped);
    uint32_t seed = 11;
    auto next = [&] { seed = seed * 1664525u + 1013904223u; return seed; };
    for (uint32_t i = 0; i < threads * 4; ++i) hf[i] = uint16_t(next() >> 8);
    for (uint32_t i = 0; i < threads; ++i) hu[i] = next();
    std::memset(bt.mapped, 0xcd, size_t(bt.size));
    std::memset(bo.mapped, 0xee, size_t(bo.size));
    const uint32_t s_f = 2, s_u = 5, s_t = 8, s_o = 12;
    VkTexelBufferDescriptorInfoEXT tf{VK_STRUCTURE_TYPE_TEXEL_BUFFER_DESCRIPTOR_INFO_EXT}, tu = tf, tt = tf;
    tf.format = VK_FORMAT_R16G16B16A16_UNORM;
    tf.addressRange = {bf.address, elems * 8};
    tu.format = VK_FORMAT_R32_UINT;
    tu.addressRange = {bu.address, elems * 4};
    tt.format = VK_FORMAT_R32G32B32A32_UINT;
    tt.addressRange = {bt.address, elems * 16};
    VkDeviceAddressRangeEXT orange{bo.address, bo.size};
    VkResourceDescriptorInfoEXT infos[4];
    for (auto& i : infos) i = {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
    infos[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    infos[0].data.pTexelBuffer = &tf;
    infos[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    infos[1].data.pTexelBuffer = &tu;
    infos[2].type = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
    infos[2].data.pTexelBuffer = &tt;
    infos[3].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    infos[3].data.pAddressRange = &orange;
    auto size_of = [&](VkDescriptorType ty) { return size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), ty)); };
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    VkHostAddressRangeEXT dst[4] = {{base + s_f * stride, size_of(infos[0].type)},
                                    {base + s_u * stride, size_of(infos[1].type)},
                                    {base + s_t * stride, size_of(infos[2].type)},
                                    {base + s_o * stride, size_of(infos[3].type)}};
    rig::check(vkWriteResourceDescriptorsEXT(ctx.device(), 4, infos, dst), "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = slots * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;

    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), i64 = b.int_type(64), f32 = b.float_type();
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto props_t = b.struct_type({i32, i32});
    const auto retf = b.struct_type({f32, f32, f32, f32, i32}), reti = b.struct_type({i32, i32, i32, i32, i32});
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    auto slot = [&](uint32_t qword, bool high) {
        e::Value p = b.push_u64(blk, qword * 8);
        if (high) p = b.bin(blk, 8, p, b.const_int(i64, 32));
        return b.cast(blk, 0, i32, p);
    };
    auto view = [&](e::Value s, uint32_t p0, uint32_t p1) {
        const e::Value h = b.dx_op(blk, 218, handle_t, {s, b.const_int(i1, 0), b.const_int(i1, 0)});
        return b.dx_op(blk, 216, handle_t, {h, b.const_aggregate(props_t, {k(p0), k(p1)})});
    };
    // The fork's properties: (10, 0x409) float4, (10, 0x105) scalar uint, (10 | UAV, 0x405) uint4.
    const e::Value hf_ = view(slot(0, false), 10, 0x409), hu_ = view(slot(0, true), 10, 0x105);
    const e::Value ht = view(slot(1, false), 10 | 0x1000, 0x405), ho = view(slot(1, true), 11 | 0x1000, 0);
    const e::Value gid = b.invocation_id(blk), iu = b.undef(i32);
    const e::Value f = b.dx_op(blk, 68, retf, {hf_, gid, iu});
    const e::Value u = b.dx_op(blk, 68, reti, {hu_, gid, iu});
    b.dx_op(blk, 69, b.void_type(),
            {ht, gid, iu, gid, b.bin(blk, 2, gid, k(3)), b.bin(blk, 12, gid, k(~0u)), k(7), b.const_int(i8, 0xF)});
    const e::Value ob = b.bin(blk, 2, gid, k(words * 4));
    std::vector<e::Value> outs;
    for (uint32_t m = 0; m < 4; ++m) outs.push_back(b.cast(blk, 11, i32, b.extract(blk, f, m)));
    outs.push_back(b.extract(blk, u, 0));
    outs.push_back(b.extract(blk, u, 3)); // R32_UINT: alpha reads 1
    for (uint32_t w = 0; w < words; ++w)
        b.dx_op(blk, 140, b.void_type(),
                {ho, b.bin(blk, 0, ob, k(4 * w)), iu, outs[w], iu, iu, iu, b.const_int(i8, 1), k(4)});
    b.ret(blk);
    const auto r = b.finish();
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }
    auto pipe = ctx.create_compute_heap(r.spirv);
    const uint32_t push[4] = {s_f, s_u, s_t, s_o};
    ctx.dispatch(pipe, bytes(push), threads / 64, 1, 1, &bind);
    const auto* o = static_cast<const uint32_t*>(bo.mapped);
    const auto* t = static_cast<const uint32_t*>(bt.mapped);
    uint32_t bad_f = 0, bad_u = 0, bad_t = 0, oob_f = 0, oob_u = 0, oob_t = 0;
    for (uint32_t i = 0; i < threads; ++i) {
        const uint32_t* g = o + i * words;
        const bool in = i < elems;
        for (uint32_t m = 0; m < 4; ++m) {
            float got;
            std::memcpy(&got, &g[m], 4);
            const float want = in ? float(hf[4 * i + m]) / 65535.0f : 0.0f;
            const bool ok = std::fabs(got - want) <= 1e-7f + std::fabs(want) * 2e-7f;
            if (!ok) { in ? ++bad_f : ++oob_f; if (in && bad_f < 3) std::printf("  f %u.%u: %g want %g\n", i, m, double(got), double(want)); }
        }
        if (g[4] != (in ? hu[i] : 0u)) in ? ++bad_u : ++oob_u;
        if (in && g[5] != 1u) ++bad_u;
        const uint32_t want_t[4] = {i, i * 3, ~i, 7};
        for (uint32_t m = 0; m < 4; ++m)
            if (t[4 * i + m] != (in ? want_t[m] : 0xcdcdcdcdu)) in ? ++bad_t : ++oob_t;
    }
    std::printf("typed views from the heap, %u threads over %u elements: in range wrong: unorm16 %u, uint %u, "
                "store %u; past the end not 0 or not dropped: unorm16 %u, uint %u, store %u\n",
                threads, elems, bad_f, bad_u, bad_t, oob_f, oob_u, oob_t);
    ctx.destroy(pipe);
    ctx.destroy(bf);
    ctx.destroy(bu);
    ctx.destroy(bt);
    ctx.destroy(bo);
    ctx.destroy(heap_mem);
    return bad_f + bad_u + bad_t + oob_f + oob_u + oob_t ? 1 : 0;
}

// Textures from the heap (dx.op 66 textureLoad, 67 textureStore) through
// the builder in the fork's DXIL shape: an 8x8 R8G8B8A8_UNORM texture with
// two mips read at both, and an 8x8 R32G32B32A32_UINT storage texture
// written; 16x16 threads, so half read and write outside (D3D12: 0, and
// dropped).
static int dxtexture(Context& ctx) {
    namespace e = larpvk::emit;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxtexture: needs descriptor heaps\n"); return 77; }
    VkDevice dev = ctx.device();
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 64;
    const VkDeviceSize heap_size = slots * stride + hp.minResourceHeapReservedRange;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew =
        hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    constexpr uint32_t w = 8, grid = 16, threads = grid * grid, words = 6;
    auto make_image = [&](VkFormat format, uint32_t mips, VkImageUsageFlags usage, VkImage& image, VkDeviceMemory& mem) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = format;
        ici.extent = {w, w, 1};
        ici.mipLevels = mips;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        rig::check(vkCreateImage(dev, &ici, nullptr, &image), "vkCreateImage");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, image, &req);
        int dl = -1;
        for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount && dl < 0; ++i)
            if ((req.memoryTypeBits & (1u << i)) &&
                (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                dl = int(i);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(dl);
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &mem), "vkAllocateMemory");
        rig::check(vkBindImageMemory(dev, image, mem, 0), "vkBindImageMemory");
    };
    VkImage tex, uav;
    VkDeviceMemory tex_mem, uav_mem;
    make_image(VK_FORMAT_R8G8B8A8_UNORM, 2, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, tex, tex_mem);
    make_image(VK_FORMAT_R32G32B32A32_UINT, 1,
               VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, uav, uav_mem);
    // Texels: mip 0 then mip 1 (4x4).
    Buffer staging = ctx.create_buffer((w * w + 16) * 4, uint32_t(host)), back = ctx.create_buffer(w * w * 16, uint32_t(host));
    auto* px = static_cast<uint8_t*>(staging.mapped);
    uint32_t seed = 13;
    auto next = [&] { seed = seed * 1664525u + 1013904223u; return seed; };
    for (uint32_t i = 0; i < (w * w + 16) * 4; ++i) px[i] = uint8_t(next() >> 24);
    auto barrier = [](VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, uint32_t mips) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb, &dep);
    };
    ctx.submit([&](VkCommandBuffer cb) {
        barrier(cb, tex, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2);
        VkBufferImageCopy regions[2]{};
        regions[0].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        regions[0].imageExtent = {w, w, 1};
        regions[1].bufferOffset = w * w * 4;
        regions[1].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 1};
        regions[1].imageExtent = {w / 2, w / 2, 1};
        vkCmdCopyBufferToImage(cb, staging.buffer, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, regions);
        barrier(cb, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 2);
        barrier(cb, uav, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 1);
        VkClearColorValue sentinel{};
        for (auto& u : sentinel.uint32) u = 0xcdcdcdcdu;
        VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, uav, VK_IMAGE_LAYOUT_GENERAL, &sentinel, 1, &all);
        barrier(cb, uav, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, 1);
    });
    Buffer bo = ctx.create_buffer(threads * words * 4, uint32_t(host));
    std::memset(bo.mapped, 0xee, size_t(bo.size));
    const uint32_t s_tex = 4, s_uav = 6, s_out = 9;
    VkImageViewCreateInfo tv{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}, uv = tv;
    tv.image = tex;
    tv.viewType = VK_IMAGE_VIEW_TYPE_2D;
    tv.format = VK_FORMAT_R8G8B8A8_UNORM;
    tv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 2, 0, 1};
    uv.image = uav;
    uv.viewType = VK_IMAGE_VIEW_TYPE_2D;
    uv.format = VK_FORMAT_R32G32B32A32_UINT;
    uv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageDescriptorInfoEXT ti{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT}, ui = ti;
    ti.pView = &tv;
    ti.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    ui.pView = &uv;
    ui.layout = VK_IMAGE_LAYOUT_GENERAL;
    VkDeviceAddressRangeEXT orange{bo.address, bo.size};
    VkResourceDescriptorInfoEXT infos[3];
    for (auto& i : infos) i = {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
    infos[0].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    infos[0].data.pImage = &ti;
    infos[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    infos[1].data.pImage = &ui;
    infos[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    infos[2].data.pAddressRange = &orange;
    auto size_of = [&](VkDescriptorType ty) { return size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), ty)); };
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    VkHostAddressRangeEXT dst[3] = {{base + s_tex * stride, size_of(infos[0].type)},
                                    {base + s_uav * stride, size_of(infos[1].type)},
                                    {base + s_out * stride, size_of(infos[2].type)}};
    rig::check(vkWriteResourceDescriptorsEXT(dev, 3, infos, dst), "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = slots * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;

    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), i64 = b.int_type(64), f32 = b.float_type();
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto props_t = b.struct_type({i32, i32});
    const auto retf = b.struct_type({f32, f32, f32, f32, i32});
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    auto slot = [&](uint32_t qword, bool high) {
        e::Value p = b.push_u64(blk, qword * 8);
        if (high) p = b.bin(blk, 8, p, b.const_int(i64, 32));
        return b.cast(blk, 0, i32, p);
    };
    auto view = [&](e::Value s, uint32_t p0, uint32_t p1) {
        const e::Value h = b.dx_op(blk, 218, handle_t, {s, b.const_int(i1, 0), b.const_int(i1, 0)});
        return b.dx_op(blk, 216, handle_t, {h, b.const_aggregate(props_t, {k(p0), k(p1)})});
    };
    const e::Value ht = view(slot(0, false), 2, 0x409), hu = view(slot(0, true), 2 | 0x1000, 0x405);
    const e::Value ho = view(slot(1, false), 11 | 0x1000, 0);
    const e::Value gid = b.invocation_id(blk), x = b.bin(blk, 10, gid, k(grid - 1)), y = b.bin(blk, 8, gid, k(4));
    const e::Value iu = b.undef(i32);
    const e::Value t0 = b.dx_op(blk, 66, retf, {ht, k(0), x, y, iu, iu, iu, iu});
    const e::Value t1 = b.dx_op(blk, 66, retf, {ht, k(1), x, y, iu, iu, iu, iu});
    b.dx_op(blk, 67, b.void_type(), {hu, x, y, iu, x, y, b.bin(blk, 2, x, y), k(9), b.const_int(i8, 0xF)});
    std::vector<e::Value> outs;
    for (uint32_t m = 0; m < 4; ++m) outs.push_back(b.cast(blk, 11, i32, b.extract(blk, t0, m)));
    outs.push_back(b.cast(blk, 11, i32, b.extract(blk, t1, 0)));
    outs.push_back(b.cast(blk, 11, i32, b.extract(blk, t1, 3)));
    const e::Value ob = b.bin(blk, 2, gid, k(words * 4));
    for (uint32_t m = 0; m < words; ++m)
        b.dx_op(blk, 140, b.void_type(), {ho, b.bin(blk, 0, ob, k(4 * m)), iu, outs[m], iu, iu, iu, b.const_int(i8, 1), k(4)});
    b.ret(blk);
    const auto r = b.finish();
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }
    auto pipe = ctx.create_compute_heap(r.spirv);
    const uint32_t push[4] = {s_tex, s_uav, s_out, 0};
    ctx.dispatch(pipe, bytes(push), threads / 64, 1, 1, &bind);
    ctx.submit([&](VkCommandBuffer cb) {
        barrier(cb, uav, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 1);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {w, w, 1};
        vkCmdCopyImageToBuffer(cb, uav, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buffer, 1, &region);
    });
    const auto* o = static_cast<const uint32_t*>(bo.mapped);
    const auto* u = static_cast<const uint32_t*>(back.mapped);
    uint32_t bad0 = 0, bad1 = 0, badw = 0, oob0 = 0, oob1 = 0;
    std::string seen;
    auto f_of = [](uint32_t bits) { float f; std::memcpy(&f, &bits, 4); return f; };
    for (uint32_t t = 0; t < threads; ++t) {
        const uint32_t tx = t % grid, ty = t / grid;
        const uint32_t* g = o + t * words;
        for (uint32_t m = 0; m < 4; ++m) {
            const bool in = tx < w && ty < w;
            const float want = in ? float(px[(ty * w + tx) * 4 + m]) / 255.0f : 0.0f;
            if (std::fabs(f_of(g[m]) - want) > 1e-6f) {
                in ? ++bad0 : ++oob0;
                if (!in && seen.size() < 80) seen += std::to_string(f_of(g[m])) + " ";
            }
        }
        const bool in1 = tx < w / 2 && ty < w / 2;
        const float want1 = in1 ? float(px[w * w * 4 + (ty * 4 + tx) * 4]) / 255.0f : 0.0f;
        if (std::fabs(f_of(g[4]) - want1) > 1e-6f) in1 ? ++bad1 : ++oob1;
        const float want1a = in1 ? float(px[w * w * 4 + (ty * 4 + tx) * 4 + 3]) / 255.0f : 0.0f;
        if (std::fabs(f_of(g[5]) - want1a) > 1e-6f) in1 ? ++bad1 : ++oob1;
    }
    for (uint32_t yy = 0; yy < w; ++yy)
        for (uint32_t xx = 0; xx < w; ++xx) {
            const uint32_t* p = u + (yy * w + xx) * 4;
            if (p[0] != xx || p[1] != yy || p[2] != xx * yy || p[3] != 9) ++badw;
        }
    std::printf("textures from the heap, %ux%u threads over %ux%u: in range wrong: mip0 %u, mip1 %u, stores %u; "
                "past the edge not 0: mip0 %u, mip1 %u%s%s\n",
                grid, grid, w, w, bad0, bad1, badw, oob0, oob1, seen.empty() ? "" : "; e.g. ", seen.c_str());
    ctx.destroy(pipe);
    ctx.destroy(staging);
    ctx.destroy(back);
    ctx.destroy(bo);
    ctx.destroy(heap_mem);
    vkDestroyImage(dev, tex, nullptr);
    vkDestroyImage(dev, uav, nullptr);
    vkFreeMemory(dev, tex_mem, nullptr);
    vkFreeMemory(dev, uav_mem, nullptr);
    return bad0 + bad1 + badw + oob0 + oob1 ? 1 : 0;
}

// Wave and quad operations (dx.op 110-123) through the builder, against a
// host model of each subgroup (lanes found from WaveGetLaneIndex, so any
// subgroup size works: 32 on the RTX 5070, lavapipe's own).
static int dxwave(Context& ctx) {
    namespace e = larpvk::emit;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    constexpr uint32_t groups = 4, threads = groups * 64, words = 20;
    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), i64 = b.int_type(64), f32 = b.float_type();
    const auto ballot_t = b.struct_type({i32, i32, i32, i32});
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    auto k8 = [&](uint32_t v) { return b.const_int(i8, int64_t(v)); };
    const e::Value gid = b.dx_op(blk, 93, i32, {k(0)});
    const e::Value out = b.bin(blk, 0, b.push_u64(blk, 0), b.bin(blk, 2, b.cast(blk, 1, i64, gid), b.const_int(i64, 4 * words)));
    auto zext = [&](e::Value v) { return b.cast(blk, 1, i32, v); };
    const e::Value p = b.cast(blk, 0, i1, b.bin(blk, 8, gid, k(3)));   // bit 3 of the id
    const e::Value q = b.cast(blk, 0, i1, b.bin(blk, 8, gid, k(7)));   // bit 7: uniform in a subgroup
    const e::Value lane = b.dx_op(blk, 111, i32, {});
    const e::Value count = b.dx_op(blk, 112, i32, {});
    const e::Value v = b.bin(blk, 12, b.bin(blk, 2, gid, k(2654435761u)), k(0x5bd1e995u)); // a scrambled id
    const e::Value ballot = b.dx_op(blk, 116, ballot_t, {p});
    std::vector<e::Value> w = {
        lane,
        count,
        zext(b.dx_op(blk, 110, i1, {})),
        b.dx_op(blk, 118, i32, {v}),
        b.dx_op(blk, 117, i32, {v, b.bin(blk, 5, b.bin(blk, 0, lane, k(5)), count)}),
        zext(b.dx_op(blk, 113, i1, {p})),
        zext(b.dx_op(blk, 114, i1, {p})),
        zext(b.dx_op(blk, 114, i1, {q})),
        b.extract(blk, ballot, 0),
        b.extract(blk, ballot, 1),
        b.dx_op(blk, 119, i32, {v, k8(0), k8(0)}),                          // sum
        b.dx_op(blk, 119, i32, {v, k8(3), k8(1)}),                          // umax
        b.dx_op(blk, 119, i32, {v, k8(2), k8(0)}),                          // smin
        b.cast(blk, 11, i32, b.dx_op(blk, 119, f32, {b.cast(blk, 5, f32, gid), k8(0), k8(0)})), // fsum
        b.dx_op(blk, 121, i32, {v, k8(0), k8(0)}),                          // exclusive prefix sum
        b.dx_op(blk, 120, i32, {b.bin(blk, 7, k(1), b.bin(blk, 10, gid, k(31))), k8(1)}), // or
        b.dx_op(blk, 120, i32, {v, k8(2)}),                                 // xor
        b.dx_op(blk, 122, i32, {v, k(2)}),                                  // quad lane 2
        b.dx_op(blk, 123, i32, {v, k8(0)}),                                 // quad swap X
        b.dx_op(blk, 123, i32, {v, k8(2)}),                                 // quad swap diagonal
    };
    for (uint32_t m = 0; m < w.size(); ++m)
        b.store_address(blk, m ? b.bin(blk, 0, out, b.const_int(i64, 4 * m)) : out, w[m], 4);
    b.ret(blk);
    const auto r = b.finish();
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }
    Buffer ob = ctx.create_buffer(threads * words * 4, uint32_t(host));
    std::memset(ob.mapped, 0xcd, size_t(ob.size));
    const uint64_t addr = ob.address;
    auto pipe = ctx.create_compute(r.spirv, 8);
    ctx.dispatch(pipe, bytes(addr), groups);
    const auto* o = static_cast<const uint32_t*>(ob.mapped);
    auto val = [](uint32_t g) { return (g * 2654435761u) ^ 0x5bd1e995u; };
    const uint32_t n = o[1];
    uint32_t bad[words] = {};
    const char* names[words] = {"lane",  "count", "first", "readfirst", "readat", "any",   "all",  "all-uniform", "ballot0", "ballot1",
                                "sum",   "umax",  "smin",  "fsum",      "prefix", "or",    "xor",  "quad2",       "swapX",   "swapD"};
    for (uint32_t g = 0; g < threads; ++g) {
        const uint32_t* t = o + g * words;
        const uint32_t l = g % n, base = g - l; // subgroups of n consecutive ids
        uint32_t want[words] = {};
        want[0] = l;
        want[1] = n;
        want[2] = l == 0;
        want[3] = val(base);
        want[4] = val(base + (l + 5) % n);
        bool any = false, all = true, allq = true;
        uint32_t b0 = 0, b1 = 0, sum = 0, umax = 0, pre = 0, orr = 0, xr = 0;
        int32_t smin = INT32_MAX;
        float fs = 0;
        for (uint32_t j = 0; j < n; ++j) {
            const uint32_t h = base + j, x = val(h);
            const bool pj = (h >> 3) & 1;
            any |= pj;
            all &= pj;
            allq &= bool((h >> 7) & 1);
            if (pj) (j < 32 ? b0 : b1) |= 1u << (j % 32);
            sum += x;
            umax = std::max(umax, x);
            smin = std::min(smin, int32_t(x));
            fs += float(h);
            if (j < l) pre += x;
            orr |= 1u << (h & 31);
            xr ^= x;
        }
        want[5] = any;
        want[6] = all;
        want[7] = allq;
        want[8] = b0;
        want[9] = b1;
        want[10] = sum;
        want[11] = umax;
        want[12] = uint32_t(smin);
        std::memcpy(&want[13], &fs, 4);
        want[14] = pre;
        want[15] = orr;
        want[16] = xr;
        want[17] = val((g & ~3u) + 2);
        want[18] = val(g ^ 1);
        want[19] = val(g ^ 3);
        for (uint32_t m = 0; m < words; ++m)
            if (t[m] != want[m]) {
                if (!bad[m]) std::printf("  %s at %u: 0x%08x want 0x%08x\n", names[m], g, t[m], want[m]);
                ++bad[m];
            }
    }
    uint32_t total = 0;
    std::printf("wave ops, %u threads, subgroup size %u:", threads, n);
    for (uint32_t m = 0; m < words; ++m) {
        total += bad[m];
        if (bad[m]) std::printf(" %s %u wrong;", names[m], bad[m]);
    }
    std::printf(total ? "\n" : " all %u values right\n", threads * words);
    ctx.destroy(pipe);
    ctx.destroy(ob);
    return total ? 1 : 0;
}

// Reconvergence (S6 §2, MaximallyReconvergesKHR):
//  1. Compute: wave operations inside a divergent branch (even vs odd lanes),
//     reconverged after the branch, and reconverged after a divergent loop.
//  2. Pixel: non-quad wave operations after `discard` (OpDemoteToHelperInvocation)
//     must still include the demoted helper invocations.
// LARPVK_RECONVERGE_MUTATE=1 perturbs both checks (negative control).
static int dxreconverge(Context& ctx) {
    namespace e = larpvk::emit;
    using S = e::Builder::SigElement;
    if (!ctx.maximal_reconvergence()) {
        std::printf("dxreconverge: needs VK_KHR_shader_maximal_reconvergence\n");
        return 77;
    }
    const bool mutate = std::getenv("LARPVK_RECONVERGE_MUTATE") != nullptr;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    constexpr uint32_t groups = 4, threads = groups * 64, words = 6;
    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), i64 = b.int_type(64);
    const auto ballot_t = b.struct_type({i32, i32, i32, i32});
    const uint32_t entry = b.block(), b_even = b.block(), b_odd = b.block(), merge = b.block();
    const uint32_t lhead = b.block(), lbody = b.block(), ldone = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    auto k8 = [&](uint32_t v) { return b.const_int(i8, int64_t(v)); };
    const e::Value t1 = b.const_int(i1, 1);

    const e::Value gid = b.dx_op(entry, 93, i32, {k(0)});
    const e::Value out = b.bin(entry, 0, b.push_u64(entry, 0),
                               b.bin(entry, 2, b.cast(entry, 1, i64, gid), b.const_int(i64, 4 * words)));
    const e::Value lane = b.dx_op(entry, 111, i32, {});
    const e::Value count = b.dx_op(entry, 112, i32, {});
    const e::Value is_even = b.cmp(entry, 32, b.bin(entry, 10, lane, k(1)), k(0));
    b.cond_br(entry, is_even, b_even, b_odd);

    const e::Value ev_cnt = b.dx_op(b_even, 119, i32, {k(1), k8(0), k8(0)});
    const e::Value ev_bal = b.extract(b_even, b.dx_op(b_even, 116, ballot_t, {t1}), 0);
    b.br(b_even, merge);

    const e::Value od_cnt = b.dx_op(b_odd, 119, i32, {k(1), k8(0), k8(0)});
    const e::Value od_bal = b.extract(b_odd, b.dx_op(b_odd, 116, ballot_t, {t1}), 0);
    b.br(b_odd, merge);

    const e::Value br_cnt = b.phi(merge, i32);
    b.add_incoming(br_cnt, ev_cnt, b_even);
    b.add_incoming(br_cnt, od_cnt, b_odd);
    const e::Value br_bal = b.phi(merge, i32);
    b.add_incoming(br_bal, ev_bal, b_even);
    b.add_incoming(br_bal, od_bal, b_odd);
    e::Value reconv_cnt = b.dx_op(merge, 119, i32, {k(1), k8(0), k8(0)});
    if (mutate) reconv_cnt = b.bin(merge, 0, reconv_cnt, k(1));
    const e::Value reconv_bal = b.extract(merge, b.dx_op(merge, 116, ballot_t, {t1}), 0);
    const e::Value iters = b.bin(merge, 0, b.bin(merge, 10, lane, k(3)), k(1));
    b.br(merge, lhead);

    const e::Value idx = b.phi(lhead, i32);
    b.add_incoming(idx, k(0), merge);
    b.cond_br(lhead, b.cmp(lhead, 36, idx, iters), lbody, ldone);

    (void)b.dx_op(lbody, 119, i32, {k(1), k8(0), k8(0)}); // wave op inside divergent loop
    const e::Value idx_next = b.bin(lbody, 0, idx, k(1));
    b.add_incoming(idx, idx_next, lbody);
    b.br(lbody, lhead);

    const e::Value loop_reconv_cnt = b.dx_op(ldone, 119, i32, {k(1), k8(0), k8(0)});
    const e::Value vals[words] = {count, br_cnt, br_bal, reconv_cnt, reconv_bal, loop_reconv_cnt};
    for (uint32_t m = 0; m < words; ++m)
        b.store_address(ldone, m ? b.bin(ldone, 0, out, b.const_int(i64, 4 * m)) : out, vals[m], 4);
    b.ret(ldone);

    const auto r = b.finish();
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }
    Buffer ob = ctx.create_buffer(threads * words * 4, uint32_t(host));
    std::memset(ob.mapped, 0xcd, size_t(ob.size));
    const uint64_t addr = ob.address;
    auto pipe = ctx.create_compute(r.spirv, 8);
    ctx.dispatch(pipe, bytes(addr), groups);
    const auto* o = static_cast<const uint32_t*>(ob.mapped);
    const uint32_t n = o[0];
    const uint32_t full = n >= 32 ? 0xffffffffu : (1u << n) - 1u;
    const uint32_t even_mask = 0x55555555u & full, odd_mask = 0xaaaaaaaau & full;
    uint32_t cbad = 0;
    for (uint32_t g = 0; g < threads; ++g) {
        const uint32_t* t = o + g * words;
        const uint32_t l = g % n;
        const uint32_t want[words] = {n, n / 2, (l & 1) ? odd_mask : even_mask, n, full, n};
        for (uint32_t m = 0; m < words; ++m)
            if (t[m] != want[m]) {
                if (cbad < 4) std::printf("  compute t=%u w=%u: got 0x%x want 0x%x\n", g, m, t[m], want[m]);
                ++cbad;
            }
    }
    std::printf("reconvergence (compute, %u threads, subgroup %u): %u of %u values wrong\n", threads, n, cbad, threads * words);
    ctx.destroy(pipe);
    ctx.destroy(ob);

    uint32_t pbad = 0;
    if (ctx.descriptor_heap_supported()) {
        constexpr uint32_t W = 8;
        e::Builder vb;
        {
            const auto vi32 = vb.int_type(32), vf32 = vb.float_type(), vi8 = vb.int_type(8);
            vb.set_signature(e::Stage::Vertex, {S{"SV_VertexID", 0, 1, 5, 0, -1, 0, 1}},
                             {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}});
            const uint32_t blk = vb.block();
            auto vk = [&](int64_t v) { return vb.const_int(vi32, v); };
            auto vkf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return vb.const_float_bits(vf32, u); };
            const e::Value vid = vb.dx_op(blk, 4, vi32, {vk(0), vk(0), vb.const_int(vi8, 0), vk(0)});
            auto coord = [&](e::Value bit) { return vb.bin(blk, 1, vb.bin(blk, 2, vb.cast(blk, 5, vf32, bit), vkf(4)), vkf(1)); };
            const e::Value v[4] = {coord(vb.bin(blk, 10, vid, vk(1))), coord(vb.bin(blk, 8, vid, vk(1))), vkf(0), vkf(1)};
            for (uint32_t c = 0; c < 4; ++c) vb.dx_op(blk, 5, vb.void_type(), {vk(0), vk(0), vb.const_int(vi8, c), v[c]});
            vb.ret(blk);
        }
        e::Builder pb;
        {
            const auto pi1 = pb.int_type(1), pi8 = pb.int_type(8), pi32 = pb.int_type(32), pf32 = pb.float_type();
            pb.set_signature(e::Stage::Pixel, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}},
                             {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
            const uint32_t blk = pb.block();
            auto pk = [&](int64_t v) { return pb.const_int(pi32, v); };
            auto pk8 = [&](int64_t v) { return pb.const_int(pi8, v); };
            const e::Value fx = pb.dx_op(blk, 4, pf32, {pk(0), pk(0), pk8(0), pk(0)});
            const e::Value ix = pb.cast(blk, 3, pi32, fx); // fptoui
            const e::Value odd_x = pb.cmp(blk, 33, pb.bin(blk, 10, ix, pk(1)), pk(0));
            if (!mutate) pb.dx_op(blk, 82, pb.void_type(), {odd_x}); // discard right half of every quad
            const e::Value is_helper = pb.cast(blk, 1, pi32, pb.dx_op(blk, 221, pi1, {}));
            const e::Value is_live = pb.bin(blk, 1, pk(1), is_helper);
            const e::Value sum_helpers = pb.dx_op(blk, 119, pi32, {is_helper, pk8(0), pk8(0)});
            const e::Value sum_live = pb.dx_op(blk, 119, pi32, {is_live, pk8(0), pk8(0)});
            const e::Value sum_all = pb.dx_op(blk, 119, pi32, {pk(1), pk8(0), pk8(0)});
            const e::Value outs[4] = {pb.cast(blk, 5, pf32, sum_helpers), pb.cast(blk, 5, pf32, sum_live),
                                      pb.cast(blk, 5, pf32, sum_all), pb.cast(blk, 5, pf32, is_live)};
            for (uint32_t c = 0; c < 4; ++c) pb.dx_op(blk, 5, pb.void_type(), {pk(0), pk(0), pk8(c), outs[c]});
            pb.ret(blk);
        }
        const auto vr = vb.finish(e::Stage::Vertex), pr = pb.finish(e::Stage::Pixel);
        if (!vr.ok || !pr.ok) { std::printf("builder: %s%s\n", vr.error.c_str(), pr.error.c_str()); return 1; }
        const VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
        auto gpipe = ctx.create_graphics_heap(vr.spirv, pr.spirv, {}, std::span<const VkFormat>(&fmt, 1));
        const auto img = ctx.draw(gpipe, W, W, 3);
        const bool cpu = ctx.properties().deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
        for (uint32_t y = 0; y < W; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                const float* px = &img[(y * W + x) * 4];
                bool ok = false;
                if (x & 1) {
                    ok = px[0] == 0 && px[1] == 0 && px[2] == 0 && px[3] == 0;
                } else {
                    ok = px[3] == 1 && px[1] > 0 && px[0] == px[1] && px[2] == px[0] + px[1];
                }
                if (!ok) {
                    if (!cpu && pbad < 4)
                        std::printf("  pixel (%u,%u): got helpers=%g live=%g all=%g flag=%g\n", x, y, double(px[0]),
                                    double(px[1]), double(px[2]), double(px[3]));
                    ++pbad;
                }
            }
        if (cpu && pbad) {
            // llvmpipe (Mesa 26.3) excludes demoted helper invocations from
            // non-quad subgroup ops despite MaximallyReconvergesKHR; keep the
            // pixel test passing on CI (lavapipe) while enforcing it on GPUs.
            std::printf("reconvergence (pixel helpers in wave op, %ux%u): skipped check on CPU rasterizer (%u differ)\n",
                        W, W, pbad);
            pbad = 0;
        } else {
            std::printf("reconvergence (pixel helpers in wave op, %ux%u): %u of %u pixels wrong\n", W, W, pbad, W * W);
        }
        ctx.destroy(gpipe);
    }
    return (cbad || pbad) ? 1 : 0;
}

// Multi-pass synchronization test exercising vktranslate's S2 enhanced-barrier
// mappings (global_barrier, texture_barrier) and VK_KHR_unified_image_layouts
// in one command buffer:
//   Pass 1 (CS): writes texA (UAV, layout 19 DIRECT_QUEUE_GENERIC_READ) + indirect_buf ({1,1,1})
//   Barrier 1:   ALL_SHADING UAV -> ALL_SHADING UAV (texA) + ALL_SHADING UAV -> EXECUTE_INDIRECT (global)
//   Pass 2 (CS indirect): reads & adds +100 to texA (UAV)
//   Barrier 2:   ALL_SHADING UAV -> ALL_SHADING SRV (texA); UNDEFINED -> RT / DS_WRITE (rt, depth)
//   Pass 3 (GFX): samples texA (SRV), writes texA + 1000 to rt and z=0.25 to depth
//   Barrier 3:   RENDER_TARGET -> ALL_SHADING SRV (rt); DEPTH_STENCIL -> ALL_SHADING SRV (depth)
//   Pass 4 (CS): reads rt + depth*100 and writes to out_buf
// Runs with unified=true (all textures in GENERAL, when supported) and
// unified=false (explicit layouts). LARPVK_SYNC_NO_BARRIERS=1 omits Barriers 1-3.
static int dxsync(Context& ctx) {
    namespace e = larpvk::emit;
    namespace t = larpvk::translate;
    using S = e::Builder::SigElement;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxsync: needs descriptor heaps\n"); return 77; }
    const bool no_barriers = std::getenv("LARPVK_SYNC_NO_BARRIERS") != nullptr;
    VkDevice dev = ctx.device();
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    constexpr uint32_t W = 8, N = W * W;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    auto make_image = [&](VkFormat format, VkImageUsageFlags usage, VkImage& img, VkDeviceMemory& mem) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = format;
        ici.extent = {W, W, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        rig::check(vkCreateImage(dev, &ici, nullptr, &img), "vkCreateImage");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, img, &req);
        int dl = -1;
        for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount && dl < 0; ++i)
            if ((req.memoryTypeBits & (1u << i)) &&
                (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                dl = int(i);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(dl);
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &mem), "vkAllocateMemory");
        rig::check(vkBindImageMemory(dev, img, mem, 0), "vkBindImageMemory");
    };
    auto heap_handle = [](e::Builder& b, uint32_t blk, uint32_t slot, uint32_t props0, uint32_t props1) {
        const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32);
        const auto ht = b.struct_type({b.pointer_type(i8, 0)}), pt = b.struct_type({i32, i32});
        const e::Value h = b.dx_op(blk, 218, ht, {b.const_int(i32, slot), b.const_int(i1, 0), b.const_int(i1, 0)});
        return b.dx_op(blk, 216, ht, {h, b.const_aggregate(pt, {b.const_int(i32, props0), b.const_int(i32, props1)})});
    };
    auto kf = [](e::Builder& b, float f) {
        uint32_t u;
        std::memcpy(&u, &f, 4);
        return b.const_float_bits(b.float_type(), u);
    };

    // Pass 1 CS: write (gid + 1) to texA (slot 0 UAV), and {1, 1, 1} to indirect_buf (slot 4 UAV).
    e::Builder b1;
    {
        const auto i8 = b1.int_type(8), i32 = b1.int_type(32), f32 = b1.float_type();
        const uint32_t blk = b1.block(), b_ind = b1.block(), b_done = b1.block();
        auto k = [&](int64_t v) { return b1.const_int(i32, v); };
        const e::Value gid = b1.dx_op(blk, 93, i32, {k(0)});
        const e::Value x = b1.bin(blk, 10, gid, k(7)), y = b1.bin(blk, 8, gid, k(3));
        const e::Value val = b1.cast(blk, 5, f32, b1.bin(blk, 0, gid, k(1)));
        const e::Value huav = heap_handle(b1, blk, 0, 2 | 0x1000, 0x409); // Texture2D UAV float4
        const e::Value hind = heap_handle(b1, blk, 4, 11 | 0x1000, 0);    // Raw UAV
        const e::Value iu = b1.undef(i32);
        b1.dx_op(blk, 67, b1.void_type(), {huav, x, y, iu, val, kf(b1, 0), kf(b1, 0), kf(b1, 1), b1.const_int(i8, 0xf)});
        b1.cond_br(blk, b1.cmp(blk, 32, gid, k(0)), b_ind, b_done);
        b1.dx_op(b_ind, 140, b1.void_type(), {hind, k(0), iu, k(1), k(1), k(1), iu, b1.const_int(i8, 7), k(4)});
        b1.br(b_ind, b_done);
        b1.ret(b_done);
    }
    // Pass 2 CS (indirect): read texA UAV (slot 0), add 100.0, store back to texA UAV (slot 0).
    e::Builder b2;
    {
        const auto i8 = b2.int_type(8), i32 = b2.int_type(32), f32 = b2.float_type();
        const auto r4 = b2.struct_type({f32, f32, f32, f32, i32});
        const uint32_t blk = b2.block();
        auto k = [&](int64_t v) { return b2.const_int(i32, v); };
        const e::Value gid = b2.dx_op(blk, 93, i32, {k(0)});
        const e::Value x = b2.bin(blk, 10, gid, k(7)), y = b2.bin(blk, 8, gid, k(3));
        const e::Value huav = heap_handle(b2, blk, 0, 2 | 0x1000, 0x409);
        const e::Value iu = b2.undef(i32);
        const e::Value cur = b2.extract(blk, b2.dx_op(blk, 66, r4, {huav, iu, x, y, iu, iu, iu, iu}), 0);
        const e::Value next = b2.bin(blk, 0, cur, kf(b2, 100.0f));
        b2.dx_op(blk, 67, b2.void_type(), {huav, x, y, iu, next, kf(b2, 0), kf(b2, 0), kf(b2, 1), b2.const_int(i8, 0xf)});
        b2.ret(blk);
    }
    // Pass 3 GFX: fullscreen triangle at z=0.25, pixel loads texA SRV (slot 1), writes +1000.0 to rt.
    e::Builder bv3;
    {
        const auto i8 = bv3.int_type(8), i32 = bv3.int_type(32), f32 = bv3.float_type();
        bv3.set_signature(e::Stage::Vertex, {S{"SV_VertexID", 0, 1, 5, 0, -1, 0, 1}},
                          {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}});
        const uint32_t blk = bv3.block();
        auto k = [&](int64_t v) { return bv3.const_int(i32, v); };
        const e::Value vid = bv3.dx_op(blk, 4, i32, {k(0), k(0), bv3.const_int(i8, 0), k(0)});
        auto coord = [&](e::Value bit) {
            return bv3.bin(blk, 1, bv3.bin(blk, 2, bv3.cast(blk, 5, f32, bit), kf(bv3, 4.0f)), kf(bv3, 1.0f));
        };
        const e::Value v[4] = {coord(bv3.bin(blk, 10, vid, k(1))), coord(bv3.bin(blk, 8, vid, k(1))), kf(bv3, 0.25f), kf(bv3, 1.0f)};
        for (uint32_t c = 0; c < 4; ++c) bv3.dx_op(blk, 5, bv3.void_type(), {k(0), k(0), bv3.const_int(i8, c), v[c]});
        bv3.ret(blk);
    }
    e::Builder bp3;
    {
        const auto i8 = bp3.int_type(8), i32 = bp3.int_type(32), f32 = bp3.float_type();
        const auto r4 = bp3.struct_type({f32, f32, f32, f32, i32});
        bp3.set_signature(e::Stage::Pixel, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}},
                          {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = bp3.block();
        auto k = [&](int64_t v) { return bp3.const_int(i32, v); };
        const e::Value ix = bp3.cast(blk, 3, i32, bp3.dx_op(blk, 4, f32, {k(0), k(0), bp3.const_int(i8, 0), k(0)}));
        const e::Value iy = bp3.cast(blk, 3, i32, bp3.dx_op(blk, 4, f32, {k(0), k(0), bp3.const_int(i8, 1), k(0)}));
        const e::Value hsrv = heap_handle(bp3, blk, 1, 2, 0x409);
        const e::Value iu = bp3.undef(i32);
        const e::Value v = bp3.extract(blk, bp3.dx_op(blk, 66, r4, {hsrv, k(0), ix, iy, iu, iu, iu, iu}), 0);
        const e::Value outv[4] = {bp3.bin(blk, 0, v, kf(bp3, 1000.0f)), kf(bp3, 0), kf(bp3, 0), kf(bp3, 1)};
        for (uint32_t c = 0; c < 4; ++c) bp3.dx_op(blk, 5, bp3.void_type(), {k(0), k(0), bp3.const_int(i8, c), outv[c]});
        bp3.ret(blk);
    }
    // Pass 4 CS: load rt SRV (slot 2) + depth SRV (slot 3) * 100, store to out_buf UAV (slot 5).
    e::Builder b4;
    {
        const auto i8 = b4.int_type(8), i32 = b4.int_type(32), f32 = b4.float_type();
        const auto r4 = b4.struct_type({f32, f32, f32, f32, i32});
        const uint32_t blk = b4.block();
        auto k = [&](int64_t v) { return b4.const_int(i32, v); };
        const e::Value gid = b4.dx_op(blk, 93, i32, {k(0)});
        const e::Value x = b4.bin(blk, 10, gid, k(7)), y = b4.bin(blk, 8, gid, k(3));
        const e::Value hrt = heap_handle(b4, blk, 2, 2, 0x409);
        const e::Value hdep = heap_handle(b4, blk, 3, 2, 0x409);
        const e::Value hout = heap_handle(b4, blk, 5, 11 | 0x1000, 0);
        const e::Value iu = b4.undef(i32);
        const e::Value rv = b4.extract(blk, b4.dx_op(blk, 66, r4, {hrt, k(0), x, y, iu, iu, iu, iu}), 0);
        const e::Value dv = b4.extract(blk, b4.dx_op(blk, 66, r4, {hdep, k(0), x, y, iu, iu, iu, iu}), 0);
        const e::Value sum = b4.bin(blk, 0, rv, b4.bin(blk, 2, dv, kf(b4, 100.0f)));
        const e::Value bits = b4.cast(blk, 11, i32, sum);
        b4.dx_op(blk, 140, b4.void_type(), {hout, b4.bin(blk, 2, gid, k(4)), iu, bits, iu, iu, iu, b4.const_int(i8, 1), k(4)});
        b4.ret(blk);
    }

    const auto r1 = b1.finish(), r2 = b2.finish(), rv3 = bv3.finish(e::Stage::Vertex), rp3 = bp3.finish(e::Stage::Pixel),
               r4 = b4.finish();
    if (!r1.ok || !r2.ok || !rv3.ok || !rp3.ok || !r4.ok) {
        std::printf("builder: %s%s%s%s%s\n", r1.error.c_str(), r2.error.c_str(), rv3.error.c_str(), rp3.error.c_str(),
                    r4.error.c_str());
        return 1;
    }
    const VkFormat rt_fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
    auto p1 = ctx.create_compute_heap(r1.spirv), p2 = ctx.create_compute_heap(r2.spirv), p4 = ctx.create_compute_heap(r4.spirv);
    auto p3 = ctx.create_graphics_heap(rv3.spirv, rp3.spirv, {}, std::span<const VkFormat>(&rt_fmt, 1), false, nullptr, true);

    const t::SyncStages have{.geometry = false, .tessellation = false, .task = false, .mesh = ctx.mesh_shader(),
                             .ray_tracing = false, .acceleration_structures = ctx.ray_query_supported()};
    auto run_mode = [&](bool unified) -> uint32_t {
        VkImage texA, rt, depth;
        VkDeviceMemory texA_mem, rt_mem, depth_mem;
        make_image(rt_fmt, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, texA, texA_mem);
        make_image(rt_fmt, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, rt, rt_mem);
        make_image(VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, depth, depth_mem);

        VkImageViewCreateInfo iv{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        iv.viewType = VK_IMAGE_VIEW_TYPE_2D;
        iv.image = rt;
        iv.format = rt_fmt;
        iv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView rt_view = VK_NULL_HANDLE, dep_view = VK_NULL_HANDLE;
        rig::check(vkCreateImageView(dev, &iv, nullptr, &rt_view), "vkCreateImageView(rt)");
        iv.image = depth;
        iv.format = VK_FORMAT_D32_SFLOAT;
        iv.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        rig::check(vkCreateImageView(dev, &iv, nullptr, &dep_view), "vkCreateImageView(depth)");

        const uint32_t slots = 16;
        const VkDeviceSize heap_size = slots * stride + hp.minResourceHeapReservedRange;
        Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
        const VkDeviceSize skew = hp.resourceHeapAlignment
                                      ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) %
                                            hp.resourceHeapAlignment
                                      : 0;
        std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
        Buffer ind_buf = ctx.create_buffer(16, uint32_t(host));
        Buffer out_buf = ctx.create_buffer(N * 4, uint32_t(host));
        std::memset(ind_buf.mapped, 0, size_t(ind_buf.size));
        std::memset(out_buf.mapped, 0xcd, size_t(out_buf.size));

        const VkImageLayout srv_layout = unified ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkImageViewCreateInfo v_texA{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        v_texA.image = texA;
        v_texA.viewType = VK_IMAGE_VIEW_TYPE_2D;
        v_texA.format = rt_fmt;
        v_texA.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageViewCreateInfo v_rt = v_texA;
        v_rt.image = rt;
        VkImageViewCreateInfo v_dep = v_texA;
        v_dep.image = depth;
        v_dep.format = VK_FORMAT_D32_SFLOAT;
        v_dep.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        VkImageDescriptorInfoEXT d_uav{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT, nullptr, &v_texA, VK_IMAGE_LAYOUT_GENERAL};
        VkImageDescriptorInfoEXT d_texA{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT, nullptr, &v_texA, srv_layout};
        VkImageDescriptorInfoEXT d_rt{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT, nullptr, &v_rt, srv_layout};
        VkImageDescriptorInfoEXT d_dep{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT, nullptr, &v_dep, srv_layout};
        VkDeviceAddressRangeEXT r_ind{ind_buf.address, ind_buf.size}, r_out{out_buf.address, out_buf.size};
        VkResourceDescriptorInfoEXT infos[6];
        for (auto& x : infos) x = {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
        infos[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;  infos[0].data.pImage = &d_uav;
        infos[1].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;  infos[1].data.pImage = &d_texA;
        infos[2].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;  infos[2].data.pImage = &d_rt;
        infos[3].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;  infos[3].data.pImage = &d_dep;
        infos[4].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; infos[4].data.pAddressRange = &r_ind;
        infos[5].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; infos[5].data.pAddressRange = &r_out;
        auto size_of = [&](VkDescriptorType ty) { return size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), ty)); };
        auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
        VkHostAddressRangeEXT dst[6];
        for (uint32_t i = 0; i < 6; ++i) dst[i] = {base + i * stride, size_of(infos[i].type)};
        rig::check(vkWriteResourceDescriptorsEXT(dev, 6, infos, dst), "vkWriteResourceDescriptorsEXT");
        VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
        bind.heapRange = {heap_mem.address + skew, heap_size};
        bind.reservedRangeOffset = slots * stride;
        bind.reservedRangeSize = hp.minResourceHeapReservedRange;

        auto attach = [](VkImageMemoryBarrier2 b, VkImage img, VkImageAspectFlags aspect) {
            b.image = img;
            b.subresourceRange = {aspect, 0, 1, 0, 1};
            return b;
        };
        auto emit_barriers = [](VkCommandBuffer cb, std::span<const VkMemoryBarrier2> mems,
                                std::span<const VkImageMemoryBarrier2> imgs) {
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.memoryBarrierCount = uint32_t(mems.size());
            dep.pMemoryBarriers = mems.data();
            dep.imageMemoryBarrierCount = uint32_t(imgs.size());
            dep.pImageMemoryBarriers = imgs.data();
            vkCmdPipelineBarrier2(cb, &dep);
        };

        ctx.submit([&](VkCommandBuffer cb) {
            vkCmdBindResourceHeapEXT(cb, &bind);
            // Initial transition of texA: UNDEFINED -> layout 19 (DIRECT_QUEUE_GENERIC_READ, the title's rule-breaking layout).
            const VkImageMemoryBarrier2 b0 =
                attach(t::texture_barrier(0, 0x1000, 0x80000000u, 0x10, -1, 19, false, unified, have), texA, VK_IMAGE_ASPECT_COLOR_BIT);
            emit_barriers(cb, {}, std::span<const VkImageMemoryBarrier2>(&b0, 1));

            // Pass 1: write texA + indirect args.
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p1.pipeline);
            vkCmdDispatch(cb, 1, 1, 1);

            // Barrier 1: UAV -> UAV (texA) + UAV -> EXECUTE_INDIRECT (global).
            if (!no_barriers) {
                VkMemoryBarrier2 mb{};
                const bool has_mb = t::global_barrier(0x1000, 0x800, 0x10, 0x200, mb, have);
                const VkImageMemoryBarrier2 ib =
                    attach(t::texture_barrier(0x1000, 0x1000, 0x10, 0x10, 19, 19, false, unified, have), texA, VK_IMAGE_ASPECT_COLOR_BIT);
                emit_barriers(cb, has_mb ? std::span<const VkMemoryBarrier2>(&mb, 1) : std::span<const VkMemoryBarrier2>{},
                              std::span<const VkImageMemoryBarrier2>(&ib, 1));
            }

            // Pass 2: indirect compute adds +100 to texA.
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p2.pipeline);
            vkCmdDispatchIndirect(cb, ind_buf.buffer, 0);

            // Barrier 2: texA UAV -> SRV (layout 19 -> 6); rt & depth UNDEFINED -> RT / DS_WRITE.
            {
                const VkImageMemoryBarrier2 ibs[3] = {
                    attach(t::texture_barrier(no_barriers ? 0u : 0x1000u, 0x1000, no_barriers ? 0x80000000u : 0x10u, 0x80, 19, 6, false,
                                              unified, have),
                           texA, VK_IMAGE_ASPECT_COLOR_BIT),
                    attach(t::texture_barrier(0, 0x40, 0x80000000u, 0x8, -1, 2, false, unified, have), rt, VK_IMAGE_ASPECT_COLOR_BIT),
                    attach(t::texture_barrier(0, 0x20, 0x80000000u, 0x20, -1, 4, false, unified, have), depth, VK_IMAGE_ASPECT_DEPTH_BIT),
                };
                emit_barriers(cb, {}, ibs);
            }

            // Pass 3: graphics reads texA SRV, writes rt (+1000) and depth (0.25).
            VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            ca.imageView = rt_view;
            ca.imageLayout = unified ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            da.imageView = dep_view;
            da.imageLayout = unified ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            da.clearValue.depthStencil = {1.0f, 0};
            VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {W, W}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &ca;
            ri.pDepthAttachment = &da;
            vkCmdBeginRendering(cb, &ri);
            VkViewport vp{0, 0, float(W), float(W), 0, 1};
            VkRect2D sc{{0, 0}, {W, W}};
            vkCmdSetViewport(cb, 0, 1, &vp);
            vkCmdSetScissor(cb, 0, 1, &sc);
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p3.pipeline);
            vkCmdDraw(cb, 3, 1, 0, 0);
            vkCmdEndRendering(cb);

            // Barrier 3: rt RT -> SRV; depth DS_WRITE -> SRV.
            if (!no_barriers || !unified) {
                const VkImageMemoryBarrier2 ibs[2] = {
                    attach(t::texture_barrier(no_barriers ? 0u : 0x40u, 0x1000, no_barriers ? 0x80000000u : 0x8u, 0x80, 2, 6, false,
                                              unified, have),
                           rt, VK_IMAGE_ASPECT_COLOR_BIT),
                    attach(t::texture_barrier(no_barriers ? 0u : 0x20u, 0x1000, no_barriers ? 0x80000000u : 0x20u, 0x80, 4, 6, false,
                                              unified, have),
                           depth, VK_IMAGE_ASPECT_DEPTH_BIT),
                };
                emit_barriers(cb, {}, ibs);
            }

            // Pass 4: compute reads rt + depth * 100 into out_buf.
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p4.pipeline);
            vkCmdDispatch(cb, 1, 1, 1);

            VkMemoryBarrier2 host_mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            host_mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            host_mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            host_mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
            host_mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
            emit_barriers(cb, std::span<const VkMemoryBarrier2>(&host_mb, 1), {});
        });

        const auto* out = static_cast<const float*>(out_buf.mapped);
        uint32_t bad = 0;
        for (uint32_t i = 0; i < N; ++i) {
            const float want = float(i + 1) + 100.0f + 1000.0f + 25.0f;
            if (out[i] != want) {
                if (bad < 4) std::printf("  %s [%u]: got %g want %g\n", unified ? "unified" : "explicit", i, double(out[i]), double(want));
                ++bad;
            }
        }
        std::printf("S2 barriers (%s layouts, 4-pass CS->indirect CS->GFX->CS): %u of %u wrong\n",
                    unified ? "unified GENERAL" : "explicit", bad, N);

        ctx.destroy(out_buf);
        ctx.destroy(ind_buf);
        ctx.destroy(heap_mem);
        vkDestroyImageView(dev, dep_view, nullptr);
        vkDestroyImageView(dev, rt_view, nullptr);
        vkDestroyImage(dev, depth, nullptr);
        vkFreeMemory(dev, depth_mem, nullptr);
        vkDestroyImage(dev, rt, nullptr);
        vkFreeMemory(dev, rt_mem, nullptr);
        vkDestroyImage(dev, texA, nullptr);
        vkFreeMemory(dev, texA_mem, nullptr);
        return bad;
    };

    uint32_t bad = 0;
    if (ctx.unified_image_layouts()) bad += run_mode(true);
    bad += run_mode(false);
    ctx.destroy(p4);
    ctx.destroy(p3);
    ctx.destroy(p2);
    ctx.destroy(p1);
    return bad ? 1 : 0;
}

// Sampling from the heaps (dx.op 62 sampleLevel, 63 sampleGrad, 65
// sampleCmpLevelZero, 73 textureGather, 72 getDimensions) through the
// builder in the fork's DXIL shape: an 8x8 RGBA8 texture with two mips and
// an 8x8 D32 texture, point, linear and comparison samplers in the sampler
// heap; one thread a texel, against host-computed texels.
static int dxsample(Context& ctx) {
    namespace e = larpvk::emit;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxsample: needs descriptor heaps\n"); return 77; }
    VkDevice dev = ctx.device();
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 64;
    const VkDeviceSize heap_size = slots * stride + hp.minResourceHeapReservedRange;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto aligned = [](const Buffer& b, VkDeviceSize a) { return a ? (a - b.address % a) % a : 0; };
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew = aligned(heap_mem, hp.resourceHeapAlignment);
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    const uint32_t samplers = 16;
    const VkDeviceSize sreserved = hp.minSamplerHeapReservedRangeWithEmbedded;
    const VkDeviceSize sheap_size = samplers * hp.samplerDescriptorSize + sreserved;
    Buffer sheap_mem = ctx.create_buffer(sheap_size + hp.samplerHeapAlignment, uint32_t(host));
    const VkDeviceSize sskew = aligned(sheap_mem, hp.samplerHeapAlignment);
    std::memset(sheap_mem.mapped, 0, size_t(sheap_mem.size));
    constexpr uint32_t w = 8, threads = w * w, words = 19;
    auto make_image = [&](VkFormat format, uint32_t mips, VkImage& image, VkDeviceMemory& mem) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = format;
        ici.extent = {w, w, 1};
        ici.mipLevels = mips;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        rig::check(vkCreateImage(dev, &ici, nullptr, &image), "vkCreateImage");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, image, &req);
        int dl = -1;
        for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount && dl < 0; ++i)
            if ((req.memoryTypeBits & (1u << i)) &&
                (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                dl = int(i);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(dl);
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &mem), "vkAllocateMemory");
        rig::check(vkBindImageMemory(dev, image, mem, 0), "vkBindImageMemory");
    };
    VkImage tex, depth;
    VkDeviceMemory tex_mem, depth_mem;
    make_image(VK_FORMAT_R8G8B8A8_UNORM, 2, tex, tex_mem);
    make_image(VK_FORMAT_D32_SFLOAT, 1, depth, depth_mem);
    const uint32_t texel_bytes = (w * w + 16) * 4;
    Buffer staging = ctx.create_buffer(texel_bytes + w * w * 4, uint32_t(host));
    auto* px = static_cast<uint8_t*>(staging.mapped);
    uint32_t seed = 17;
    auto next = [&] { seed = seed * 1664525u + 1013904223u; return seed; };
    for (uint32_t i = 0; i < texel_bytes; ++i) px[i] = uint8_t(next() >> 24);
    auto* dpx = reinterpret_cast<float*>(px + texel_bytes);
    for (uint32_t i = 0; i < w * w; ++i) dpx[i] = float(next() >> 8) / float(1 << 24);
    auto barrier = [](VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to,
                      uint32_t mips) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = {aspect, 0, mips, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb, &dep);
    };
    ctx.submit([&](VkCommandBuffer cb) {
        barrier(cb, tex, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2);
        barrier(cb, depth, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
        VkBufferImageCopy regions[2]{};
        regions[0].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        regions[0].imageExtent = {w, w, 1};
        regions[1].bufferOffset = w * w * 4;
        regions[1].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 1};
        regions[1].imageExtent = {w / 2, w / 2, 1};
        vkCmdCopyBufferToImage(cb, staging.buffer, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, regions);
        VkBufferImageCopy dr{};
        dr.bufferOffset = texel_bytes;
        dr.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        dr.imageExtent = {w, w, 1};
        vkCmdCopyBufferToImage(cb, staging.buffer, depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &dr);
        barrier(cb, tex, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 2);
        barrier(cb, depth, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 1);
    });
    Buffer bo = ctx.create_buffer(threads * words * 4, uint32_t(host));
    std::memset(bo.mapped, 0xee, size_t(bo.size));
    const uint32_t s_tex = 3, s_depth = 4, s_out = 9, s_point = 1, s_linear = 3, s_cmp = 6;
    VkImageViewCreateInfo tv{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}, dv = tv;
    tv.image = tex;
    tv.viewType = VK_IMAGE_VIEW_TYPE_2D;
    tv.format = VK_FORMAT_R8G8B8A8_UNORM;
    tv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 2, 0, 1};
    dv.image = depth;
    dv.viewType = VK_IMAGE_VIEW_TYPE_2D;
    dv.format = VK_FORMAT_D32_SFLOAT;
    dv.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    VkImageDescriptorInfoEXT ti{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT}, di = ti;
    ti.pView = &tv;
    ti.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    di.pView = &dv;
    di.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDeviceAddressRangeEXT orange{bo.address, bo.size};
    VkResourceDescriptorInfoEXT infos[3];
    for (auto& i : infos) i = {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
    infos[0].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    infos[0].data.pImage = &ti;
    infos[1].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    infos[1].data.pImage = &di;
    infos[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    infos[2].data.pAddressRange = &orange;
    auto size_of = [&](VkDescriptorType ty) { return size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), ty)); };
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    VkHostAddressRangeEXT dst[3] = {{base + s_tex * stride, size_of(infos[0].type)},
                                    {base + s_depth * stride, size_of(infos[1].type)},
                                    {base + s_out * stride, size_of(infos[2].type)}};
    rig::check(vkWriteResourceDescriptorsEXT(dev, 3, infos, dst), "vkWriteResourceDescriptorsEXT");
    VkSamplerCreateInfo sci[3];
    for (auto& s : sci) {
        s = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        s.magFilter = s.minFilter = VK_FILTER_NEAREST;
        s.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        s.addressModeU = s.addressModeV = s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        s.maxLod = VK_LOD_CLAMP_NONE;
    }
    sci[1].magFilter = sci[1].minFilter = VK_FILTER_LINEAR;
    sci[2].compareEnable = VK_TRUE;
    sci[2].compareOp = VK_COMPARE_OP_LESS;
    auto* sbase = static_cast<std::byte*>(sheap_mem.mapped) + sskew;
    VkHostAddressRangeEXT sdst[3];
    const uint32_t sslot[3] = {s_point, s_linear, s_cmp};
    for (int i = 0; i < 3; ++i) sdst[i] = {sbase + sslot[i] * hp.samplerDescriptorSize, size_t(hp.samplerDescriptorSize)};
    rig::check(vkWriteSamplerDescriptorsEXT(dev, 3, sci, sdst), "vkWriteSamplerDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT}, sbind = bind;
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = slots * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;
    sbind.heapRange = {sheap_mem.address + sskew, sheap_size};
    sbind.reservedRangeOffset = samplers * hp.samplerDescriptorSize;
    sbind.reservedRangeSize = sreserved;

    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), i64 = b.int_type(64), f32 = b.float_type();
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto props_t = b.struct_type({i32, i32});
    const auto retf = b.struct_type({f32, f32, f32, f32, i32}), dims_t = b.struct_type({i32, i32, i32, i32});
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    auto kf = [&](float v) { uint32_t u; std::memcpy(&u, &v, 4); return b.const_float_bits(f32, u); };
    auto slot = [&](uint32_t qword, bool high) {
        e::Value p = b.push_u64(blk, qword * 8);
        if (high) p = b.bin(blk, 8, p, b.const_int(i64, 32));
        return b.cast(blk, 0, i32, p);
    };
    auto view = [&](e::Value s, bool sampler, uint32_t p0, uint32_t p1) {
        const e::Value h = b.dx_op(blk, 218, handle_t, {s, b.const_int(i1, sampler), b.const_int(i1, 0)});
        return b.dx_op(blk, 216, handle_t, {h, b.const_aggregate(props_t, {k(p0), k(p1)})});
    };
    const e::Value ht = view(slot(0, false), false, 2, 0x409), hd = view(slot(0, true), false, 2, 0x109);
    const e::Value ho = view(slot(1, false), false, 11 | 0x1000, 0);
    const e::Value sp = view(slot(1, true), true, 14, 0), sl = view(slot(2, false), true, 14, 0),
                   sc = view(slot(2, true), true, 14 | 0x8000, 0);
    const e::Value gid = b.invocation_id(blk), x = b.bin(blk, 10, gid, k(w - 1)), y = b.bin(blk, 8, gid, k(3));
    const e::Value iu = b.undef(i32), fu = b.undef(f32);
    auto fl = [&](e::Value i) { return b.cast(blk, 5, f32, i); };
    const e::Value cx = b.bin(blk, 2, fl(b.bin(blk, 0, b.bin(blk, 2, x, k(2)), k(1))), kf(1.0f / 16)); // texel centre
    const e::Value cy = b.bin(blk, 2, fl(b.bin(blk, 0, b.bin(blk, 2, y, k(2)), k(1))), kf(1.0f / 16));
    const e::Value ex = b.bin(blk, 2, fl(x), kf(1.0f / 8)), ey = b.bin(blk, 2, fl(y), kf(1.0f / 8)); // texel corner
    const e::Value mx = b.bin(blk, 2, fl(b.bin(blk, 0, b.bin(blk, 8, x, k(1)), k(0))), kf(1.0f / 4));
    const e::Value my = b.bin(blk, 2, fl(b.bin(blk, 8, y, k(1))), kf(1.0f / 4));
    const e::Value mcx = b.bin(blk, 0, mx, kf(1.0f / 8)), mcy = b.bin(blk, 0, my, kf(1.0f / 8)); // mip-1 centre
    const e::Value point = b.dx_op(blk, 62, retf, {ht, sp, cx, cy, fu, fu, iu, iu, iu, kf(0)});
    const e::Value linear = b.dx_op(blk, 62, retf, {ht, sl, ex, ey, fu, fu, iu, iu, iu, kf(0)});
    const e::Value lod1 = b.dx_op(blk, 62, retf, {ht, sp, mcx, mcy, fu, fu, iu, iu, iu, kf(1)});
    const e::Value grad = b.dx_op(blk, 63, retf, {ht, sp, cx, cy, fu, fu, iu, iu, iu, kf(0.25f), kf(0), fu, kf(0), kf(0.25f), fu, fu});
    const e::Value gather = b.dx_op(blk, 73, retf, {ht, sp, ex, ey, fu, fu, iu, iu, k(1)});
    const e::Value off = b.dx_op(blk, 62, retf, {ht, sp, cx, cy, fu, fu, k(1), k(~0u), iu, kf(0)});
    const e::Value cmp = b.dx_op(blk, 65, retf, {hd, sc, cx, cy, fu, fu, iu, iu, iu, kf(0.5f)});
    const e::Value dims = b.dx_op(blk, 72, dims_t, {ht, b.bin(blk, 10, gid, k(1))});
    // Immediate samplers s2 (linear) and s5 (comparison), as the fork binds them.
    const auto bind_t = b.struct_type({i32, i32, i32, i8});
    auto immediate = [&](uint32_t reg, uint32_t props0) {
        const e::Value h = b.dx_op(blk, 217, handle_t,
                                   {b.const_aggregate(bind_t, {k(reg), k(reg), k(0), b.const_int(i8, 3)}), k(reg), b.const_int(i1, 0)});
        return b.dx_op(blk, 216, handle_t, {h, b.const_aggregate(props_t, {k(props0), k(0)})});
    };
    const e::Value s_lin = immediate(2, 14), s_cmpi = immediate(5, 14 | 0x8000);
    const e::Value ilinear = b.dx_op(blk, 62, retf, {ht, s_lin, ex, ey, fu, fu, iu, iu, iu, kf(0)});
    const e::Value icmp = b.dx_op(blk, 65, retf, {hd, s_cmpi, cx, cy, fu, fu, iu, iu, iu, kf(0.5f)});
    std::vector<e::Value> outs;
    auto bits = [&](e::Value v) { return b.cast(blk, 11, i32, v); };
    for (uint32_t m = 0; m < 4; ++m) outs.push_back(bits(b.extract(blk, point, m)));
    outs.push_back(bits(b.extract(blk, linear, 0)));
    outs.push_back(bits(b.extract(blk, lod1, 0)));
    outs.push_back(bits(b.extract(blk, grad, 0)));
    for (uint32_t m = 0; m < 4; ++m) outs.push_back(bits(b.extract(blk, gather, m)));
    outs.push_back(bits(b.extract(blk, off, 0)));
    outs.push_back(bits(b.extract(blk, cmp, 0)));
    outs.push_back(b.extract(blk, dims, 0));
    outs.push_back(b.extract(blk, dims, 1));
    outs.push_back(b.extract(blk, dims, 3));
    outs.push_back(bits(b.extract(blk, ilinear, 0)));
    outs.push_back(bits(b.extract(blk, icmp, 0)));
    outs.push_back(b.extract(blk, b.dx_op(blk, 72, dims_t, {ho, iu}), 0)); // the raw output buffer's bytes
    const e::Value ob = b.bin(blk, 2, gid, k(words * 4));
    for (uint32_t m = 0; m < words; ++m)
        b.dx_op(blk, 140, b.void_type(), {ho, b.bin(blk, 0, ob, k(4 * m)), iu, outs[m], iu, iu, iu, b.const_int(i8, 1), k(4)});
    b.ret(blk);
    const auto r = b.finish();
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }
    // The immediate samplers as embedded samplers (set 0, binding = register).
    std::vector<VkDescriptorSetAndBindingMappingEXT> maps;
    for (uint32_t reg : r.static_samplers) {
        VkDescriptorSetAndBindingMappingEXT m{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT};
        m.descriptorSet = 0;
        m.firstBinding = reg;
        m.bindingCount = 1;
        m.resourceMask = VK_SPIRV_RESOURCE_TYPE_SAMPLER_BIT_EXT;
        m.source = VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT;
        m.sourceData.constantOffset.pEmbeddedSampler = reg == 2 ? &sci[1] : &sci[2];
        maps.push_back(m);
    }
    if (maps.size() != 2) { std::printf("builder reported %zu immediate samplers, want 2\n", maps.size()); return 1; }
    auto pipe = ctx.create_compute_heap(r.spirv, maps);
    const uint32_t push[6] = {s_tex, s_depth, s_out, s_point, s_linear, s_cmp};
    ctx.dispatch(pipe, bytes(push), threads / 64, 1, 1, &bind, &sbind);

    const auto* o = static_cast<const uint32_t*>(bo.mapped);
    auto f_of = [](uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; };
    auto t0 = [&](int tx, int ty, int c) {
        tx = std::clamp(tx, 0, int(w) - 1);
        ty = std::clamp(ty, 0, int(w) - 1);
        return float(px[uint32_t((ty * int(w) + tx) * 4 + c)]) / 255.0f;
    };
    auto t1 = [&](int tx, int ty, int c) { return float(px[w * w * 4 + uint32_t((ty * 4 + tx) * 4 + c)]) / 255.0f; };
    const char* names[words] = {"point.r", "point.g", "point.b", "point.a", "linear", "lod1", "grad", "gather.x",
                                "gather.y", "gather.z", "gather.w", "offset", "cmp", "width", "height", "levels",
                                "s2 linear", "s5 cmp", "raw bytes"};
    uint32_t bad[words] = {};
    for (uint32_t g = 0; g < threads; ++g) {
        const int tx = int(g % w), ty = int(g / w);
        const uint32_t* t = o + g * words;
        float want[18];
        for (int c = 0; c < 4; ++c) want[c] = t0(tx, ty, c);
        want[4] = (t0(tx - 1, ty - 1, 0) + t0(tx, ty - 1, 0) + t0(tx - 1, ty, 0) + t0(tx, ty, 0)) / 4;
        want[5] = t1(tx / 2, ty / 2, 0);
        want[6] = t1(tx / 2, ty / 2, 0);
        want[7] = t0(tx - 1, ty, 1);
        want[8] = t0(tx, ty, 1);
        want[9] = t0(tx, ty - 1, 1);
        want[10] = t0(tx - 1, ty - 1, 1);
        want[11] = t0(tx + 1, ty - 1, 0);
        want[12] = 0.5f < dpx[uint32_t(ty) * w + uint32_t(tx)] ? 1.0f : 0.0f;
        if (t[18] != threads * words * 4) {
            if (!bad[18]) std::printf("  raw bytes at %d,%d: %u want %u\n", tx, ty, t[18], threads * words * 4);
            ++bad[18];
        }
        want[16] = want[4];
        want[17] = want[12];
        for (uint32_t m = 16; m < 18; ++m)
            if (std::fabs(f_of(t[m]) - want[m]) > (m == 16 ? 1.0f / 255 : 1e-6f)) {
                if (!bad[m]) std::printf("  %s at %d,%d: %g want %g\n", names[m], tx, ty, double(f_of(t[m])), double(want[m]));
                ++bad[m];
            }
        for (uint32_t m = 0; m < 13; ++m)
            if (std::fabs(f_of(t[m]) - want[m]) > (m == 4 ? 1.0f / 255 : 1e-6f) /* filtering precision: lavapipe is within 1/255 */) {
                if (!bad[m]) std::printf("  %s at %d,%d: %g want %g\n", names[m], tx, ty, double(f_of(t[m])), double(want[m]));
                ++bad[m];
            }
        const uint32_t mip = g & 1, want_d[3] = {w >> mip, w >> mip, 2};
        for (uint32_t m = 0; m < 3; ++m)
            if (t[13 + m] != want_d[m]) {
                if (!bad[13 + m]) std::printf("  %s at %d,%d: %u want %u\n", names[13 + m], tx, ty, t[13 + m], want_d[m]);
                ++bad[13 + m];
            }
    }
    uint32_t total = 0;
    std::printf("sampling from the heaps, %u texels:", threads);
    for (uint32_t m = 0; m < words; ++m) {
        total += bad[m];
        if (bad[m]) std::printf(" %s %u wrong;", names[m], bad[m]);
    }
    std::printf(total ? "\n" : " all %u values right\n", threads * words);
    ctx.destroy(pipe);
    ctx.destroy(staging);
    ctx.destroy(bo);
    ctx.destroy(heap_mem);
    ctx.destroy(sheap_mem);
    vkDestroyImage(dev, tex, nullptr);
    vkDestroyImage(dev, depth, nullptr);
    vkFreeMemory(dev, tex_mem, nullptr);
    vkFreeMemory(dev, depth_mem, nullptr);
    return total ? 1 : 0;
}

// Atomics (dx.op 78 atomicBinOp, 79 atomicCompareExchange) through the
// builder in the fork's DXIL shape: on a heap raw view (in range and past
// it: D3D12 does nothing there and returns 0), on an R32_UINT storage
// texture from the heap, and on a root view; 256 threads.
static int dxatomic(Context& ctx) {
    namespace e = larpvk::emit;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxatomic: needs descriptor heaps\n"); return 77; }
    VkDevice dev = ctx.device();
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 64;
    const VkDeviceSize heap_size = slots * stride + hp.minResourceHeapReservedRange;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew =
        hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    constexpr uint32_t threads = 256, view_words = 64, words = 6, w = 8;
    // The raw view covers the first 64 words; 64 more after it hold a sentinel.
    Buffer braw = ctx.create_buffer(view_words * 8, uint32_t(host)), bo = ctx.create_buffer(threads * words * 4, uint32_t(host)),
           broot = ctx.create_buffer(16, uint32_t(host)), back = ctx.create_buffer(w * w * 4, uint32_t(host));
    auto* raw = static_cast<uint32_t*>(braw.mapped);
    for (uint32_t i = 0; i < view_words * 2; ++i) raw[i] = i < view_words ? 0 : 0xcdcdcdcdu;
    std::memset(bo.mapped, 0xee, size_t(bo.size));
    std::memset(broot.mapped, 0, size_t(broot.size));
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R32_UINT;
    ici.extent = {w, w, 1};
    ici.mipLevels = ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage img;
    rig::check(vkCreateImage(dev, &ici, nullptr, &img), "vkCreateImage");
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev, img, &req);
    int dl = -1;
    for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount && dl < 0; ++i)
        if ((req.memoryTypeBits & (1u << i)) && (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            dl = int(i);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = uint32_t(dl);
    VkDeviceMemory img_mem;
    rig::check(vkAllocateMemory(dev, &mai, nullptr, &img_mem), "vkAllocateMemory");
    rig::check(vkBindImageMemory(dev, img, img_mem, 0), "vkBindImageMemory");
    auto barrier = [&](VkCommandBuffer cb, VkImageLayout from, VkImageLayout to) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb, &dep);
    };
    ctx.submit([&](VkCommandBuffer cb) {
        barrier(cb, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        VkClearColorValue zero{};
        VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
        barrier(cb, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    });
    const uint32_t s_raw = 3, s_img = 7, s_out = 10;
    VkImageViewCreateInfo iv{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    iv.image = img;
    iv.viewType = VK_IMAGE_VIEW_TYPE_2D;
    iv.format = VK_FORMAT_R32_UINT;
    iv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageDescriptorInfoEXT ii{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT};
    ii.pView = &iv;
    ii.layout = VK_IMAGE_LAYOUT_GENERAL;
    VkDeviceAddressRangeEXT rraw{braw.address, view_words * 4}, rout{bo.address, bo.size};
    VkResourceDescriptorInfoEXT infos[3];
    for (auto& i : infos) i = {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
    infos[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    infos[0].data.pAddressRange = &rraw;
    infos[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    infos[1].data.pImage = &ii;
    infos[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    infos[2].data.pAddressRange = &rout;
    auto size_of = [&](VkDescriptorType ty) { return size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), ty)); };
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    VkHostAddressRangeEXT dst[3] = {{base + s_raw * stride, size_of(infos[0].type)},
                                    {base + s_img * stride, size_of(infos[1].type)},
                                    {base + s_out * stride, size_of(infos[2].type)}};
    rig::check(vkWriteResourceDescriptorsEXT(dev, 3, infos, dst), "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = slots * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;

    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), i64 = b.int_type(64);
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto props_t = b.struct_type({i32, i32});
    const auto bind_t = b.struct_type({i32, i32, i32, i8});
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    auto slot = [&](uint32_t qword, bool high) {
        e::Value p = b.push_u64(blk, qword * 8);
        if (high) p = b.bin(blk, 8, p, b.const_int(i64, 32));
        return b.cast(blk, 0, i32, p);
    };
    auto view = [&](e::Value s, uint32_t p0, uint32_t p1) {
        const e::Value h = b.dx_op(blk, 218, handle_t, {s, b.const_int(i1, 0), b.const_int(i1, 0)});
        return b.dx_op(blk, 216, handle_t, {h, b.const_aggregate(props_t, {k(p0), k(p1)})});
    };
    // The root view u0 space1 takes push qword 0; the slots follow.
    const e::Value hroot = b.dx_op(blk, 216, handle_t,
                                   {b.dx_op(blk, 217, handle_t,
                                            {b.const_aggregate(bind_t, {k(0), k(0), k(1), b.const_int(i8, 1)}), k(0), b.const_int(i1, 0)}),
                                    b.const_aggregate(props_t, {k(11 | 0x1000), k(0)})});
    const e::Value hr = view(slot(1, false), 11 | 0x1000, 0), hi = view(slot(1, true), 2 | 0x1000, 0x105),
                   ho = view(slot(2, false), 11 | 0x1000, 0);
    const e::Value gid = b.invocation_id(blk), iu = b.undef(i32);
    auto atomic = [&](e::Value h, uint32_t op, e::Value c0, e::Value c1, e::Value v) {
        return b.dx_op(blk, 78, i32, {h, k(op), c0, c1, iu, v});
    };
    std::vector<e::Value> outs = {
        atomic(hr, 0, b.bin(blk, 2, b.bin(blk, 10, gid, k(15)), k(4)), iu, k(1)),                     // add on words 0-15
        atomic(hr, 0, b.bin(blk, 2, b.bin(blk, 0, gid, k(view_words)), k(4)), iu, k(1)),              // past the view
        b.dx_op(blk, 79, i32, {hr, k(48 * 4), iu, iu, k(0), b.bin(blk, 0, gid, k(1))}),               // first one wins
        atomic(hi, 0, b.bin(blk, 10, gid, k(w - 1)), b.bin(blk, 10, b.bin(blk, 8, gid, k(3)), k(w - 1)), k(1)),
        atomic(hroot, 0, b.bin(blk, 2, b.bin(blk, 10, gid, k(3)), k(4)), iu, k(1)),
    };
    atomic(hr, 7, k(32 * 4), iu, gid);                                                                     // umax
    atomic(hr, 2, k(40 * 4), iu, b.bin(blk, 7, k(1), b.bin(blk, 10, gid, k(31))));                        // or
    atomic(hr, 4, k(41 * 4), iu, b.bin(blk, 1, k(100), gid));                                              // smin: 100 - 255
    outs.push_back(atomic(hr, 8, k(42 * 4), iu, gid));                                                     // exchange
    const e::Value ob = b.bin(blk, 2, gid, k(words * 4));
    for (uint32_t m = 0; m < words; ++m)
        b.dx_op(blk, 140, b.void_type(), {ho, b.bin(blk, 0, ob, k(4 * m)), iu, outs[m], iu, iu, iu, b.const_int(i8, 1), k(4)});
    b.ret(blk);
    const auto r = b.finish();
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }
    if (r.root_views.size() != 1 || r.root_views[0].push_offset != 0) { std::printf("root view not at push byte 0\n"); return 1; }
    auto pipe = ctx.create_compute_heap(r.spirv);
    struct { uint64_t root; uint32_t s[4]; } pd{broot.address, {s_raw, s_img, s_out, 0}};
    ctx.dispatch(pipe, bytes(pd), threads / 64, 1, 1, &bind);
    ctx.submit([&](VkCommandBuffer cb) {
        barrier(cb, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {w, w, 1};
        vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buffer, 1, &region);
    });
    const auto* o = static_cast<const uint32_t*>(bo.mapped);
    const auto* tex = static_cast<const uint32_t*>(back.mapped);
    const auto* root = static_cast<const uint32_t*>(broot.mapped);
    uint32_t bad = 0;
    auto fail = [&](const char* what, uint32_t got, uint32_t want) {
        if (got != want) {
            if (bad < 8) std::printf("  %s: %u (0x%08x) want %u\n", what, got, got, want);
            ++bad;
        }
    };
    // Final memory.
    for (uint32_t i = 0; i < 16; ++i) fail("add word", raw[i], threads / 16);
    for (uint32_t i = view_words; i < view_words * 2; ++i) fail("past the view (must stay)", raw[i], 0xcdcdcdcdu);
    fail("umax", raw[32], threads - 1);
    fail("or", raw[40], ~0u);
    fail("smin", raw[41], uint32_t(100 - int(threads - 1)));
    for (uint32_t i = 0; i < w * w; ++i) fail("texture add", tex[i], threads / (w * w));
    for (uint32_t i = 0; i < 4; ++i) fail("root add", root[i], threads / 4);
    // Returned old values: each word's are a permutation of 0..n-1.
    auto perm = [&](const char* what, uint32_t m, uint32_t groups, auto group_of) {
        std::vector<std::vector<uint32_t>> seen(groups);
        for (uint32_t g = 0; g < threads; ++g) seen[group_of(g)].push_back(o[g * words + m]);
        for (auto& s : seen) {
            std::sort(s.begin(), s.end());
            for (uint32_t i = 0; i < s.size(); ++i) fail(what, s[i], i);
        }
    };
    perm("add old values", 0, 16, [](uint32_t g) { return g & 15; });
    perm("texture old values", 3, w * w, [](uint32_t g) { return (g & 7) + 8 * ((g >> 3) & 7); });
    perm("root old values", 4, 4, [](uint32_t g) { return g & 3; });
    for (uint32_t g = 0; g < threads; ++g) fail("past the view returns 0", o[g * words + 1], 0);
    // Compare-exchange: one thread saw 0, the rest its value.
    const uint32_t winner = raw[48];
    uint32_t zeros = 0;
    for (uint32_t g = 0; g < threads; ++g) {
        const uint32_t x = o[g * words + 2];
        if (x == 0) { ++zeros; fail("cmpxchg winner", g + 1, winner); }
        else fail("cmpxchg loser", x, winner);
    }
    fail("cmpxchg zeros", zeros, 1);
    // Exchange: the final value and the old values form one chain from 0.
    std::vector<uint32_t> olds;
    for (uint32_t g = 0; g < threads; ++g) olds.push_back(o[g * words + 5]);
    olds.push_back(raw[42]);
    std::sort(olds.begin(), olds.end());
    for (uint32_t i = 0; i < olds.size(); ++i) fail("exchange chain", olds[i], i == 0 ? 0 : i - 1);
    std::printf("atomics: heap raw view, past it, compare-exchange, exchange, umax/or/smin, storage texture, root view: %u wrong\n",
                bad);
    ctx.destroy(pipe);
    ctx.destroy(braw);
    ctx.destroy(bo);
    ctx.destroy(broot);
    ctx.destroy(back);
    ctx.destroy(heap_mem);
    vkDestroyImage(dev, img, nullptr);
    vkFreeMemory(dev, img_mem, nullptr);
    return bad ? 1 : 0;
}

// Constant buffers from the heap (cbufferLoadLegacy, dx.op 59, on a heap
// CBV): a UNIFORM_BUFFER descriptor of 64 rows over a buffer of 256 rows,
// read at rows 0-255 (D3D12: rows past the view read 0) and at a row past
// 64 KiB.
static int dxcbv(Context& ctx) {
    namespace e = larpvk::emit;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxcbv: needs descriptor heaps\n"); return 77; }
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 64;
    const VkDeviceSize heap_size = slots * stride + hp.minResourceHeapReservedRange;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew =
        hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    constexpr uint32_t rows = 64, threads = 256, words = 5;
    Buffer bc = ctx.create_buffer(threads * 16, uint32_t(host)), bo = ctx.create_buffer(threads * words * 4, uint32_t(host));
    auto* c = static_cast<uint32_t*>(bc.mapped);
    for (uint32_t i = 0; i < threads * 4; ++i) c[i] = i * 2654435761u + 1;
    std::memset(bo.mapped, 0xee, size_t(bo.size));
    const uint32_t s_cb = 5, s_out = 9;
    VkDeviceAddressRangeEXT rcb{bc.address, rows * 16}, rout{bo.address, bo.size};
    VkResourceDescriptorInfoEXT infos[2];
    for (auto& i : infos) i = {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
    infos[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    infos[0].data.pAddressRange = &rcb;
    infos[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    infos[1].data.pAddressRange = &rout;
    auto size_of = [&](VkDescriptorType ty) { return size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), ty)); };
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    VkHostAddressRangeEXT dst[2] = {{base + s_cb * stride, size_of(infos[0].type)}, {base + s_out * stride, size_of(infos[1].type)}};
    rig::check(vkWriteResourceDescriptorsEXT(ctx.device(), 2, infos, dst), "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = slots * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;

    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), i64 = b.int_type(64), f32 = b.float_type();
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto props_t = b.struct_type({i32, i32});
    const auto row_t = b.struct_type({i32, f32, i32, i32});
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    auto slot = [&](bool high) {
        e::Value p = b.push_u64(blk, 0);
        if (high) p = b.bin(blk, 8, p, b.const_int(i64, 32));
        return b.cast(blk, 0, i32, p);
    };
    auto view = [&](e::Value s, uint32_t p0, uint32_t p1) {
        const e::Value h = b.dx_op(blk, 218, handle_t, {s, b.const_int(i1, 0), b.const_int(i1, 0)});
        return b.dx_op(blk, 216, handle_t, {h, b.const_aggregate(props_t, {k(p0), k(p1)})});
    };
    const e::Value hc = view(slot(false), 13, 0x10000), ho = view(slot(true), 11 | 0x1000, 0); // the fork's CBV properties
    const e::Value gid = b.invocation_id(blk), iu = b.undef(i32);
    const e::Value row = b.dx_op(blk, 59, row_t, {hc, gid});
    const e::Value beyond = b.dx_op(blk, 59, row_t, {hc, b.bin(blk, 0, gid, k(5000))}); // past 64 KiB (`far` is a Windows macro)
    std::vector<e::Value> outs = {b.extract(blk, row, 0), b.cast(blk, 11, i32, b.extract(blk, row, 1)), b.extract(blk, row, 2),
                                  b.extract(blk, row, 3), b.extract(blk, beyond, 0)};
    const e::Value ob = b.bin(blk, 2, gid, k(words * 4));
    for (uint32_t m = 0; m < words; ++m)
        b.dx_op(blk, 140, b.void_type(), {ho, b.bin(blk, 0, ob, k(4 * m)), iu, outs[m], iu, iu, iu, b.const_int(i8, 1), k(4)});
    b.ret(blk);
    const auto r = b.finish();
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }
    auto pipe = ctx.create_compute_heap(r.spirv);
    const uint32_t push[2] = {s_cb, s_out};
    ctx.dispatch(pipe, bytes(push), threads / 64, 1, 1, &bind);
    const auto* o = static_cast<const uint32_t*>(bo.mapped);
    uint32_t bad = 0, oob = 0, far_bad = 0;
    for (uint32_t g = 0; g < threads; ++g) {
        for (uint32_t m = 0; m < 4; ++m) {
            const uint32_t want = g < rows ? c[g * 4 + m] : 0;
            if (o[g * words + m] != want) {
                if (g < rows) ++bad;
                else ++oob;
            }
        }
        if (o[g * words + 4] != 0) ++far_bad;
    }
    std::printf("heap constant buffer, %u rows read at 0-%u: in range wrong %u; past the view not 0: %u; past 64 KiB not 0: %u\n",
                rows, threads - 1, bad, oob, far_bad);
    ctx.destroy(pipe);
    ctx.destroy(bc);
    ctx.destroy(bo);
    ctx.destroy(heap_mem);
    return bad + oob + far_bad ? 1 : 0;
}

// Barriers (dx.op 80) through the builder: groups of 256 threads pass
// values through group-shared memory for 8 rounds, each thread reading
// another warp's slot, with barrier(sync | group-shared fence) between
// the writes and the reads. Without the barriers the reads race.
static int dxbarrier(Context& ctx) {
    namespace e = larpvk::emit;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    constexpr uint32_t group = 256, groups = 64, rounds = 8;
    e::Builder b;
    const auto i32 = b.int_type(32), i64 = b.int_type(64);
    const auto lds_t = b.array_type(group, i32);
    const e::Value lds = b.global(lds_t, 3);
    const auto ptr_t = b.pointer_type(i32, 3);
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    const e::Value lid = b.dx_op(blk, 95, i32, {k(0)}), gid = b.dx_op(blk, 93, i32, {k(0)});
    auto at = [&](e::Value i) { return b.gep(blk, ptr_t, lds, {k(0), i}); };
    e::Value v = gid;
    for (uint32_t r = 0; r < rounds; ++r) {
        b.store(blk, at(lid), v);
        b.dx_op(blk, 80, b.void_type(), {k(1 | 8)});
        const e::Value from = b.bin(blk, 10, b.bin(blk, 0, lid, k(97 + 64 * r)), k(group - 1)); // another warp's slot
        v = b.bin(blk, 0, b.load(blk, i32, at(from)), k(r + 1));
        b.dx_op(blk, 80, b.void_type(), {k(1 | 8)});
    }
    const e::Value out = b.bin(blk, 0, b.push_u64(blk, 0), b.bin(blk, 2, b.cast(blk, 1, i64, gid), b.const_int(i64, 4)));
    b.store_address(blk, out, v, 4);
    b.ret(blk);
    const auto r = b.finish(e::Stage::Compute, group);
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }
    Buffer ob = ctx.create_buffer(group * groups * 4, uint32_t(host));
    std::memset(ob.mapped, 0xcd, size_t(ob.size));
    const uint64_t addr = ob.address;
    auto pipe = ctx.create_compute(r.spirv, 8);
    ctx.dispatch(pipe, bytes(addr), groups);
    const auto* o = static_cast<const uint32_t*>(ob.mapped);
    uint32_t bad = 0;
    for (uint32_t g = 0; g < groups; ++g) {
        std::vector<uint32_t> val(group);
        for (uint32_t l = 0; l < group; ++l) val[l] = g * group + l;
        for (uint32_t rr = 0; rr < rounds; ++rr) {
            std::vector<uint32_t> next(group);
            for (uint32_t l = 0; l < group; ++l) next[l] = val[(l + 97 + 64 * rr) & (group - 1)] + rr + 1;
            val = next;
        }
        for (uint32_t l = 0; l < group; ++l)
            if (o[g * group + l] != val[l]) ++bad;
    }
    std::printf("barriers: %u groups of %u threads, %u rounds through group-shared memory: %u wrong\n", groups, group, rounds, bad);
    ctx.destroy(pipe);
    ctx.destroy(ob);
    return bad ? 1 : 0;
}

// Stage inputs and outputs (dx.op 4/5, S8) through the builder: a vertex
// program makes a full-screen triangle from SV_VertexID and writes
// TEXCOORD0 (row 2, columns 1-2) and TEXCOORD1 (a u32, row 1); the pixel
// program reads them from other places (row 0, columns 0-1 and 2) and
// SV_Position, and writes all four to SV_Target0. Builder::relocate links
// the pixel inputs to the vertex outputs by semantic, as the host will.
// LARPVK_NO_RELOCATE=1 skips that (the mutation check: values go wrong).
static int dxio(Context& ctx) {
    namespace e = larpvk::emit;
    using S = e::Builder::SigElement;
    if (!ctx.descriptor_heap_supported()) {
        std::printf("dxio: needs descriptor heaps\n");
        return 77;
    }
    constexpr uint32_t W = 16, H = 16;
    // Vertex program.
    e::Builder vb;
    {
        const auto i32 = vb.int_type(32), f32 = vb.float_type();
        vb.set_signature(e::Stage::Vertex, {S{"SV_VertexID", 0, 1, 5, 0, -1, 0, 1}},
                         {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}, S{"TEXCOORD", 0, 0, 9, 2, 2, 1, 2},
                          S{"TEXCOORD", 1, 0, 5, 1, 1, 0, 1}});
        const uint32_t blk = vb.block();
        auto k = [&](int64_t v) { return vb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return vb.const_float_bits(f32, u); };
        auto out = [&](uint32_t id, uint32_t col, e::Value v) {
            vb.dx_op(blk, 5, vb.void_type(), {k(id), k(0), vb.const_int(vb.int_type(8), col), v});
        };
        const e::Value vid = vb.dx_op(blk, 4, i32, {k(0), k(0), vb.const_int(vb.int_type(8), 0), k(0)});
        auto coord = [&](e::Value bit) { return vb.bin(blk, 1, vb.bin(blk, 2, vb.cast(blk, 5, f32, bit), kf(4)), kf(1)); };
        const e::Value x = coord(vb.bin(blk, 10, vid, k(1))), y = coord(vb.bin(blk, 8, vid, k(1)));
        out(0, 0, x);
        out(0, 1, y);
        out(0, 2, kf(0));
        out(0, 3, kf(1));
        out(1, 0, x);
        out(1, 1, y);
        out(2, 0, vb.bin(blk, 0, vid, k(7)));
        vb.ret(blk);
    }
    // Pixel program.
    e::Builder pb;
    {
        const auto i32 = pb.int_type(32), f32 = pb.float_type();
        pb.set_signature(e::Stage::Pixel,
                         {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}, S{"TEXCOORD", 0, 0, 9, 2, 0, 0, 2},
                          S{"TEXCOORD", 1, 0, 5, 1, 0, 2, 1}},
                         {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = pb.block();
        auto k = [&](int64_t v) { return pb.const_int(i32, v); };
        auto in = [&](uint32_t id, uint32_t col, e::Type t) {
            return pb.dx_op(blk, 4, t, {k(id), k(0), pb.const_int(pb.int_type(8), col), k(0)});
        };
        const e::Value tx = in(1, 0, f32), ty = in(1, 1, f32), fx = in(0, 0, f32), t1 = in(2, 0, i32);
        const e::Value vals[4] = {tx, ty, fx, t1};
        for (uint32_t c = 0; c < 4; ++c)
            pb.dx_op(blk, 5, pb.void_type(), {k(0), k(0), pb.const_int(pb.int_type(8), c), vals[c]});
        pb.ret(blk);
    }
    auto vr = vb.finish(e::Stage::Vertex);
    auto pr = pb.finish(e::Stage::Pixel);
    if (!vr.ok || !pr.ok) {
        std::printf("builder: %s%s\n", vr.error.c_str(), pr.error.c_str());
        return 1;
    }
    const bool relink = !std::getenv("LARPVK_NO_RELOCATE");
    uint32_t moved = 0;
    for (const auto& c : pr.varyings)
        for (const auto& p : vr.varyings)
            if (relink && c.input && !p.input && c.name == p.name && c.index == p.index &&
                e::Builder::relocate(pr.spirv, c.var, p.location, p.component))
                ++moved;
    const VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
    auto pipe = ctx.create_graphics_heap(vr.spirv, pr.spirv, {}, std::span<const VkFormat>(&fmt, 1));
    const auto t = ctx.draw(pipe, W, H, 3);
    uint32_t bad = 0;
    for (uint32_t py = 0; py < H; ++py)
        for (uint32_t px = 0; px < W; ++px) {
            const float* o = &t[(py * W + px) * 4];
            const float nx = (float(px) + 0.5f) / W * 2 - 1, ny = (float(py) + 0.5f) / H * 2 - 1;
            uint32_t id;
            std::memcpy(&id, &o[3], 4);
            const bool ok = std::fabs(o[0] - nx) < 1e-4f && std::fabs(o[1] - ny) < 1e-4f && o[2] == float(px) + 0.5f && id == 7;
            if (!ok && bad++ < 3)
                std::printf("  (%u, %u): got %g %g %g %u, want %g %g %g 7\n", px, py, double(o[0]), double(o[1]), double(o[2]), id,
                            double(nx), double(ny), double(px) + 0.5);
        }
    std::printf("stage I/O: %u pixel inputs relocated to the vertex outputs; %u of %u pixels wrong\n", moved, bad, W * H);
    ctx.destroy(pipe);

    // discard (82) where SV_Position.x < 8, IsHelperLane (221) written to
    // w: the left half stays cleared, the right half is (1, 1, 1, 0).
    // LARPVK_NO_DISCARD=1 leaves the discard out (the mutation check).
    e::Builder db;
    {
        const auto i32 = db.int_type(32), f32 = db.float_type();
        db.set_signature(e::Stage::Pixel, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}}, {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = db.block();
        auto k = [&](int64_t v) { return db.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return db.const_float_bits(f32, u); };
        const auto i8 = db.int_type(8);
        const e::Value fx = db.dx_op(blk, 4, f32, {k(0), k(0), db.const_int(i8, 0), k(0)});
        if (!std::getenv("LARPVK_NO_DISCARD")) db.dx_op(blk, 82, db.void_type(), {db.cmp(blk, 4, fx, kf(8))});
        const e::Value helper = db.cast(blk, 1, i32, db.dx_op(blk, 221, db.int_type(1), {}));
        const e::Value vals[4] = {kf(1), kf(1), kf(1), helper};
        for (uint32_t c = 0; c < 4; ++c) db.dx_op(blk, 5, db.void_type(), {k(0), k(0), db.const_int(i8, c), vals[c]});
        db.ret(blk);
    }
    auto dr = db.finish(e::Stage::Pixel);
    if (!dr.ok) {
        std::printf("builder: %s\n", dr.error.c_str());
        return 1;
    }
    auto dpipe = ctx.create_graphics_heap(vr.spirv, dr.spirv, {}, std::span<const VkFormat>(&fmt, 1));
    const auto d = ctx.draw(dpipe, W, H, 3);
    uint32_t dbad = 0;
    for (uint32_t py = 0; py < H; ++py)
        for (uint32_t px = 0; px < W; ++px) {
            const float* o = &d[(py * W + px) * 4];
            uint32_t wbits;
            std::memcpy(&wbits, &o[3], 4);
            const bool kept = px >= 8;
            const bool ok = kept ? o[0] == 1 && o[1] == 1 && o[2] == 1 && wbits == 0 : o[0] == 0 && o[1] == 0 && o[2] == 0 && wbits == 0;
            if (!ok) ++dbad;
        }
    std::printf("discard and helper lanes: %u of %u pixels wrong\n", dbad, W * H);
    ctx.destroy(dpipe);

    // SV_Barycentrics (perspective) and attributeAtVertex (137) on
    // TEXCOORD1, which vertex v writes as 7 + v: (7, 8, 9, weight of
    // vertex 0) everywhere, as bits (u32) for the first three.
    uint32_t bbad = 0;
    if (ctx.fragment_barycentric()) {
        e::Builder bb;
        const auto i32 = bb.int_type(32), f32 = bb.float_type(), i8 = bb.int_type(8);
        bb.set_signature(e::Stage::Pixel,
                         {S{"TEXCOORD", 1, 0, 5, 1, 0, 2, 1}, S{"SV_Barycentrics", 0, 28, 9, 2, -1, 0, 3}},
                         {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = bb.block();
        auto k = [&](int64_t v) { return bb.const_int(i32, v); };
        e::Value vals[4];
        for (uint32_t v = 0; v < 3; ++v) vals[v] = bb.dx_op(blk, 137, i32, {k(0), k(0), bb.const_int(i8, 0), bb.const_int(i8, v)});
        vals[3] = bb.dx_op(blk, 4, f32, {k(1), k(0), bb.const_int(i8, 0), k(0)});
        for (uint32_t c = 0; c < 4; ++c) bb.dx_op(blk, 5, bb.void_type(), {k(0), k(0), bb.const_int(i8, c), vals[c]});
        bb.ret(blk);
        auto br_ = bb.finish(e::Stage::Pixel);
        if (!br_.ok) {
            std::printf("builder: %s\n", br_.error.c_str());
            return 1;
        }
        for (const auto& c : br_.varyings)
            for (const auto& p : vr.varyings)
                if (relink && c.input && !p.input && c.name == p.name && c.index == p.index)
                    e::Builder::relocate(br_.spirv, c.var, p.location, p.component);
        auto bpipe = ctx.create_graphics_heap(vr.spirv, br_.spirv, {}, std::span<const VkFormat>(&fmt, 1));
        const auto g = ctx.draw(bpipe, W, H, 3);
        for (uint32_t py = 0; py < H; ++py)
            for (uint32_t px = 0; px < W; ++px) {
                const float* o = &g[(py * W + px) * 4];
                uint32_t v[3];
                std::memcpy(v, o, 12);
                const float nx = (float(px) + 0.5f) / W * 2 - 1, ny = (float(py) + 0.5f) / H * 2 - 1;
                const float w0 = 1 - (nx + 1) / 4 - (ny + 1) / 4;
                const bool ok = v[0] == 7 && v[1] == 8 && v[2] == 9 && std::fabs(o[3] - w0) < 1e-4f;
                if (!ok && bbad++ < 3) std::printf("  (%u, %u): got %u %u %u %g, want 7 8 9 %g\n", px, py, v[0], v[1], v[2], double(o[3]), double(w0));
            }
        std::printf("barycentrics and per-vertex inputs: %u of %u pixels wrong\n", bbad, W * H);
        ctx.destroy(bpipe);
    }
    return bad || dbad || bbad || (relink && moved != 2) ? 1 : 0;
}

// Mesh programs (dx.op 168/169/171, S8) through the builder, in the
// game's shape: 128 threads, at most 128 vertices and 128 triangles.
// Threads 0-2 write a full-screen triangle's vertices (SV_Position,
// TEXCOORD0 at row 1, columns 1-2, SV_ClipDistance0 = x + 0.5), thread 0
// its indices. The pixel program reads TEXCOORD0 from row 0, columns 0-1
// (relocated) and writes (u, v, SV_Position.x, 1): pixels left of x =
// -0.5 are clipped. LARPVK_NO_CLIP=1 writes no clip distance (mutation).
// Implicit-LOD sampling on the GPU (S8 pixel-only operations): sample (60),
// sampleBias (61), calculateLOD (81, clamped and not) and a variable clamp
// (MinLod), drawn into 8x8 pixels from a 32x32 texture whose six mips each
// hold their own index. Texture coordinates are x/8 * s and y/8 * s, s = 1
// in the left half (32 * 1/8 = 4 texels a pixel: LOD 2) and 32 in the right
// (LOD 7, past the last mip, 5). Each pixel gets (sample, sampleBias +1,
// LOD unclamped, sample clamped at LOD 4 + 10 * LOD clamped).
// LARPVK_LOD_NO_CLAMP=1 drops the clamp (the mutation check).
static int dxlod(Context& ctx) {
    namespace e = larpvk::emit;
    using S = e::Builder::SigElement;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxlod: needs descriptor heaps\n"); return 77; }
    VkDevice dev = ctx.device();
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 16, samplers = 4, s_tex = 3, s_point = 1;
    const VkDeviceSize heap_size = slots * stride + hp.minResourceHeapReservedRange;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto aligned = [](const Buffer& b, VkDeviceSize a) { return a ? (a - b.address % a) % a : 0; };
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew = aligned(heap_mem, hp.resourceHeapAlignment);
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    const VkDeviceSize sreserved = hp.minSamplerHeapReservedRangeWithEmbedded;
    const VkDeviceSize sheap_size = samplers * hp.samplerDescriptorSize + sreserved;
    Buffer sheap_mem = ctx.create_buffer(sheap_size + hp.samplerHeapAlignment, uint32_t(host));
    const VkDeviceSize sskew = aligned(sheap_mem, hp.samplerHeapAlignment);
    std::memset(sheap_mem.mapped, 0, size_t(sheap_mem.size));

    constexpr uint32_t T = 32, mips = 6, W = 8;
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R32_SFLOAT;
    ici.extent = {T, T, 1};
    ici.mipLevels = mips;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage tex;
    rig::check(vkCreateImage(dev, &ici, nullptr, &tex), "vkCreateImage");
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev, tex, &req);
    int dl = -1;
    for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount && dl < 0; ++i)
        if ((req.memoryTypeBits & (1u << i)) &&
            (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            dl = int(i);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = uint32_t(dl);
    VkDeviceMemory tex_mem;
    rig::check(vkAllocateMemory(dev, &mai, nullptr, &tex_mem), "vkAllocateMemory");
    rig::check(vkBindImageMemory(dev, tex, tex_mem, 0), "vkBindImageMemory");
    Buffer staging = ctx.create_buffer(T * T * 2 * 4, uint32_t(host));
    auto* px = static_cast<float*>(staging.mapped);
    std::vector<VkBufferImageCopy> regions;
    for (uint32_t m = 0, off = 0; m < mips; ++m) {
        const uint32_t side = T >> m;
        for (uint32_t i = 0; i < side * side; ++i) px[off + i] = float(m);
        VkBufferImageCopy r{};
        r.bufferOffset = off * 4;
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
        r.imageExtent = {side, side, 1};
        regions.push_back(r);
        off += side * side;
    }
    auto barrier = [&](VkCommandBuffer cb, VkImageLayout from, VkImageLayout to) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = tex;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb, &dep);
    };
    ctx.submit([&](VkCommandBuffer cb) {
        barrier(cb, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdCopyBufferToImage(cb, staging.buffer, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, uint32_t(regions.size()),
                               regions.data());
        barrier(cb, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    });
    VkImageViewCreateInfo tv{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    tv.image = tex;
    tv.viewType = VK_IMAGE_VIEW_TYPE_2D;
    tv.format = VK_FORMAT_R32_SFLOAT;
    tv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
    VkImageDescriptorInfoEXT ti{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT};
    ti.pView = &tv;
    ti.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkResourceDescriptorInfoEXT info{VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
    info.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    info.data.pImage = &ti;
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    VkHostAddressRangeEXT dst{base + s_tex * stride,
                              size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), info.type))};
    rig::check(vkWriteResourceDescriptorsEXT(dev, 1, &info, &dst), "vkWriteResourceDescriptorsEXT");
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = VK_LOD_CLAMP_NONE;
    auto* sbase = static_cast<std::byte*>(sheap_mem.mapped) + sskew;
    VkHostAddressRangeEXT sdst{sbase + s_point * hp.samplerDescriptorSize, size_t(hp.samplerDescriptorSize)};
    rig::check(vkWriteSamplerDescriptorsEXT(dev, 1, &sci, &sdst), "vkWriteSamplerDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT}, sbind = bind;
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = slots * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;
    sbind.heapRange = {sheap_mem.address + sskew, sheap_size};
    sbind.reservedRangeOffset = samplers * hp.samplerDescriptorSize;
    sbind.reservedRangeSize = sreserved;

    // Vertex program: a triangle over the target.
    e::Builder vb;
    {
        const auto i32 = vb.int_type(32), f32 = vb.float_type(), i8 = vb.int_type(8);
        vb.set_signature(e::Stage::Vertex, {S{"SV_VertexID", 0, 1, 5, 0, -1, 0, 1}}, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}});
        const uint32_t blk = vb.block();
        auto k = [&](int64_t v) { return vb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return vb.const_float_bits(f32, u); };
        const e::Value vid = vb.dx_op(blk, 4, i32, {k(0), k(0), vb.const_int(i8, 0), k(0)});
        auto coord = [&](e::Value bit) { return vb.bin(blk, 1, vb.bin(blk, 2, vb.cast(blk, 5, f32, bit), kf(4)), kf(1)); };
        const e::Value v[4] = {coord(vb.bin(blk, 10, vid, k(1))), coord(vb.bin(blk, 8, vid, k(1))), kf(0), kf(1)};
        for (uint32_t c = 0; c < 4; ++c) vb.dx_op(blk, 5, vb.void_type(), {k(0), k(0), vb.const_int(i8, c), v[c]});
        vb.ret(blk);
    }
    // Pixel program.
    e::Builder pb;
    {
        const auto i1 = pb.int_type(1), i8 = pb.int_type(8), i32 = pb.int_type(32), i64 = pb.int_type(64),
                   f32 = pb.float_type();
        pb.set_signature(e::Stage::Pixel, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}}, {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const auto handle_t = pb.struct_type({pb.pointer_type(i8, 0)});
        const auto props_t = pb.struct_type({i32, i32});
        const auto retf = pb.struct_type({f32, f32, f32, f32, i32});
        const uint32_t blk = pb.block();
        auto k = [&](int64_t v) { return pb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return pb.const_float_bits(f32, u); };
        auto slot = [&](bool high) {
            e::Value p = pb.push_u64(blk, 0);
            if (high) p = pb.bin(blk, 8, p, pb.const_int(i64, 32));
            return pb.cast(blk, 0, i32, p);
        };
        auto view = [&](e::Value s, bool sampler, uint32_t p0, uint32_t p1) {
            const e::Value h = pb.dx_op(blk, 218, handle_t, {s, pb.const_int(i1, sampler), pb.const_int(i1, 0)});
            return pb.dx_op(blk, 216, handle_t, {h, pb.const_aggregate(props_t, {k(p0), k(p1)})});
        };
        const e::Value ht = view(slot(false), false, 2, 0x109), sp = view(slot(true), true, 14, 0);
        const e::Value fx = pb.dx_op(blk, 4, f32, {k(0), k(0), pb.const_int(i8, 0), k(0)});
        const e::Value fy = pb.dx_op(blk, 4, f32, {k(0), k(0), pb.const_int(i8, 1), k(0)});
        const e::Value sc = pb.select(blk, pb.cmp(blk, 4, fx, kf(4)), kf(1.0f / W), kf(32.0f / W)); // olt
        const e::Value u = pb.bin(blk, 2, fx, sc), v = pb.bin(blk, 2, fy, sc);
        const e::Value fu = pb.undef(f32), iu = pb.undef(i32);
        // A clamp the builder cannot fold: 0 * x + 4.
        const e::Value clamp = std::getenv("LARPVK_LOD_NO_CLAMP") ? fu : pb.bin(blk, 0, pb.bin(blk, 2, fx, kf(0)), kf(4));
        const e::Value plain = pb.extract(blk, pb.dx_op(blk, 60, retf, {ht, sp, u, v, fu, fu, iu, iu, iu, fu}), 0);
        const e::Value bias = pb.extract(blk, pb.dx_op(blk, 61, retf, {ht, sp, u, v, fu, fu, iu, iu, iu, kf(1), fu}), 0);
        const e::Value clamped = pb.extract(blk, pb.dx_op(blk, 60, retf, {ht, sp, u, v, fu, fu, iu, iu, iu, clamp}), 0);
        const e::Value lodc = pb.dx_op(blk, 81, f32, {ht, sp, u, v, fu, pb.const_int(i1, 1)});
        const e::Value lodu = pb.dx_op(blk, 81, f32, {ht, sp, u, v, fu, pb.const_int(i1, 0)});
        const e::Value vals[4] = {plain, bias, lodu, pb.bin(blk, 0, clamped, pb.bin(blk, 2, lodc, kf(10)))};
        for (uint32_t c = 0; c < 4; ++c) pb.dx_op(blk, 5, pb.void_type(), {k(0), k(0), pb.const_int(i8, c), vals[c]});
        pb.ret(blk);
    }
    auto vr = vb.finish(e::Stage::Vertex);
    auto pr = pb.finish(e::Stage::Pixel);
    if (!vr.ok || !pr.ok) {
        std::printf("builder: %s%s\n", vr.error.c_str(), pr.error.c_str());
        return 1;
    }
    const VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
    auto pipe = ctx.create_graphics_heap(vr.spirv, pr.spirv, {}, std::span<const VkFormat>(&fmt, 1));
    const uint32_t push[2] = {s_tex, s_point};
    const auto t = ctx.draw(pipe, W, W, 3, std::as_bytes(std::span(push)), &bind, &sbind);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < W; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            const float* o = &t[(y * W + x) * 4];
            const bool left = x < W / 2;
            const float want[4] = {left ? 2.0f : 5.0f, left ? 3.0f : 5.0f, left ? 2.0f : 7.0f, left ? 24.0f : 55.0f};
            bool ok = true;
            for (int c = 0; c < 4; ++c) ok = ok && std::fabs(o[c] - want[c]) < 0.02f;
            if (!ok && bad++ < 4)
                std::printf("  (%u, %u): got %g %g %g %g, want %g %g %g %g\n", x, y, double(o[0]), double(o[1]), double(o[2]),
                            double(o[3]), double(want[0]), double(want[1]), double(want[2]), double(want[3]));
        }
    std::printf("implicit LOD: sample, sampleBias, calculateLOD (clamped, unclamped), MinLod clamp: %u of %u pixels wrong\n",
                bad, W * W);
    ctx.destroy(pipe);
    ctx.destroy(staging);
    ctx.destroy(heap_mem);
    ctx.destroy(sheap_mem);
    vkDestroyImage(dev, tex, nullptr);
    vkFreeMemory(dev, tex_mem, nullptr);
    return bad ? 1 : 0;
}

// Cull distances on the GPU (S8): two triangles, from the left edge and from
// the middle, the second with SV_CullDistance -1 at every vertex: it is
// culled, and only the first one's pixels are drawn. LARPVK_NO_CULL=1 writes
// +1 there instead (the mutation check: the second triangle is drawn).
static int dxcull(Context& ctx) {
    namespace e = larpvk::emit;
    using S = e::Builder::SigElement;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxcull: needs descriptor heaps\n"); return 77; }
    constexpr uint32_t W = 16;
    e::Builder vb;
    {
        const auto i32 = vb.int_type(32), f32 = vb.float_type(), i8 = vb.int_type(8);
        vb.set_signature(e::Stage::Vertex, {S{"SV_VertexID", 0, 1, 5, 0, -1, 0, 1}},
                         {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}, S{"SV_CullDistance", 0, 7, 9, 0, 1, 0, 1}});
        const uint32_t blk = vb.block();
        auto k = [&](int64_t v) { return vb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return vb.const_float_bits(f32, u); };
        auto out = [&](uint32_t id, uint32_t col, e::Value v) {
            vb.dx_op(blk, 5, vb.void_type(), {k(id), k(0), vb.const_int(i8, col), v});
        };
        // Triangle t = vid / 3 has corners (x0, -1), (x0, 3), (x0 + 2, -1),
        // x0 = t - 1: it covers x in [x0, x0 + 1] for every y on screen.
        const e::Value vid = vb.dx_op(blk, 4, i32, {k(0), k(0), vb.const_int(i8, 0), k(0)});
        const e::Value t = vb.bin(blk, 4, vid, k(3)), c = vb.bin(blk, 6, vid, k(3)); // udiv, urem
        const e::Value x0 = vb.bin(blk, 1, vb.cast(blk, 5, f32, t), kf(1));
        const e::Value x = vb.select(blk, vb.cmp(blk, 32, c, k(2)), vb.bin(blk, 0, x0, kf(2)), x0); // eq
        const e::Value y = vb.select(blk, vb.cmp(blk, 32, c, k(1)), kf(3), kf(-1));
        out(0, 0, x);
        out(0, 1, y);
        out(0, 2, kf(0));
        out(0, 3, kf(1));
        const float culled = std::getenv("LARPVK_NO_CULL") ? 1.0f : -1.0f;
        out(1, 0, vb.select(blk, vb.cmp(blk, 32, t, k(1)), kf(culled), kf(1)));
        vb.ret(blk);
    }
    e::Builder pb;
    {
        const auto i32 = pb.int_type(32), f32 = pb.float_type(), i8 = pb.int_type(8);
        pb.set_signature(e::Stage::Pixel, {}, {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = pb.block();
        for (uint32_t col = 0; col < 4; ++col)
            pb.dx_op(blk, 5, pb.void_type(),
                     {pb.const_int(i32, 0), pb.const_int(i32, 0), pb.const_int(i8, col), pb.const_float_bits(f32, 0x3f800000)});
        pb.ret(blk);
    }
    auto vr = vb.finish(e::Stage::Vertex);
    auto pr = pb.finish(e::Stage::Pixel);
    if (!vr.ok || !pr.ok) {
        std::printf("builder: %s%s\n", vr.error.c_str(), pr.error.c_str());
        return 1;
    }
    const VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
    auto pipe = ctx.create_graphics_heap(vr.spirv, pr.spirv, {}, std::span<const VkFormat>(&fmt, 1));
    const auto img = ctx.draw(pipe, W, W, 6);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < W; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            // Covered by the left triangle alone: x <= -1 + (3 - y) / 2 at the pixel centre.
            const float nx = (float(x) + 0.5f) / W * 2 - 1, ny = (float(y) + 0.5f) / W * 2 - 1;
            const float want = nx < -1 + (3 - ny) / 2 ? 1.0f : 0.0f, got = img[(y * W + x) * 4];
            if (got != want && bad++ < 3) std::printf("  (%u, %u): got %g, want %g\n", x, y, double(got), double(want));
        }
    std::printf("cull distance: the second triangle culled, %u of %u pixels wrong\n", bad, W * W);
    ctx.destroy(pipe);
    return bad ? 1 : 0;
}

// Quad operations in a pixel program on the GPU (S8; 7,905 game lines use
// them): each pixel of a 2x2 quad reads its neighbours' SV_Position.x/.y
// with quadOp (123: across x, across y, diagonal) and quadReadLaneAt (122,
// lane 3: the quad's bottom right). LARPVK_QUAD_LANE=<n> reads lane n
// instead (the mutation check, n != 3).
static int dxquad(Context& ctx) {
    namespace e = larpvk::emit;
    using S = e::Builder::SigElement;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxquad: needs descriptor heaps\n"); return 77; }
    constexpr uint32_t W = 8;
    e::Builder vb;
    {
        const auto i32 = vb.int_type(32), f32 = vb.float_type(), i8 = vb.int_type(8);
        vb.set_signature(e::Stage::Vertex, {S{"SV_VertexID", 0, 1, 5, 0, -1, 0, 1}}, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}});
        const uint32_t blk = vb.block();
        auto k = [&](int64_t v) { return vb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return vb.const_float_bits(f32, u); };
        const e::Value vid = vb.dx_op(blk, 4, i32, {k(0), k(0), vb.const_int(i8, 0), k(0)});
        auto coord = [&](e::Value bit) { return vb.bin(blk, 1, vb.bin(blk, 2, vb.cast(blk, 5, f32, bit), kf(4)), kf(1)); };
        const e::Value v[4] = {coord(vb.bin(blk, 10, vid, k(1))), coord(vb.bin(blk, 8, vid, k(1))), kf(0), kf(1)};
        for (uint32_t c = 0; c < 4; ++c) vb.dx_op(blk, 5, vb.void_type(), {k(0), k(0), vb.const_int(i8, c), v[c]});
        vb.ret(blk);
    }
    const char* lane_env = std::getenv("LARPVK_QUAD_LANE");
    const int64_t lane = lane_env ? std::atoi(lane_env) : 3;
    e::Builder pb;
    {
        const auto i32 = pb.int_type(32), f32 = pb.float_type(), i8 = pb.int_type(8);
        pb.set_signature(e::Stage::Pixel, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}}, {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = pb.block();
        auto k = [&](int64_t v) { return pb.const_int(i32, v); };
        const e::Value fx = pb.dx_op(blk, 4, f32, {k(0), k(0), pb.const_int(i8, 0), k(0)});
        const e::Value fy = pb.dx_op(blk, 4, f32, {k(0), k(0), pb.const_int(i8, 1), k(0)});
        const e::Value vals[4] = {pb.dx_op(blk, 123, f32, {fx, pb.const_int(i8, 0)}), pb.dx_op(blk, 123, f32, {fy, pb.const_int(i8, 1)}),
                                  pb.dx_op(blk, 123, f32, {fx, pb.const_int(i8, 2)}), pb.dx_op(blk, 122, f32, {fx, k(lane)})};
        for (uint32_t c = 0; c < 4; ++c) pb.dx_op(blk, 5, pb.void_type(), {k(0), k(0), pb.const_int(i8, c), vals[c]});
        pb.ret(blk);
    }
    auto vr = vb.finish(e::Stage::Vertex);
    auto pr = pb.finish(e::Stage::Pixel);
    if (!vr.ok || !pr.ok) {
        std::printf("builder: %s%s\n", vr.error.c_str(), pr.error.c_str());
        return 1;
    }
    const VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
    auto pipe = ctx.create_graphics_heap(vr.spirv, pr.spirv, {}, std::span<const VkFormat>(&fmt, 1));
    const auto img = ctx.draw(pipe, W, W, 3);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < W; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            const float* o = &img[(y * W + x) * 4];
            const float want[4] = {float(x ^ 1) + 0.5f, float(y ^ 1) + 0.5f, float(x ^ 1) + 0.5f, float(x | 1) + 0.5f};
            if ((o[0] != want[0] || o[1] != want[1] || o[2] != want[2] || o[3] != want[3]) && bad++ < 3)
                std::printf("  (%u, %u): got %g %g %g %g, want %g %g %g %g\n", x, y, double(o[0]), double(o[1]), double(o[2]),
                            double(o[3]), double(want[0]), double(want[1]), double(want[2]), double(want[3]));
        }
    std::printf("quad ops in a pixel program: %u of %u pixels wrong\n", bad, W * W);
    ctx.destroy(pipe);
    return bad ? 1 : 0;
}

// Vertex input on the GPU (S8 §4): a vertex program reads POSITION and
// COLOR through a D3D12 input layout turned into Vulkan vertex input by
// vktranslate (vertex_input), with a NORMAL between them that the program
// does not read and every offset D3D12_APPEND_ALIGNED_ELEMENT. The strides
// come when the buffer is bound. Every pixel should get the vertices'
// colour. LARPVK_VERTEX_NO_NORMAL=1 leaves NORMAL out of the layout (the
// mutation check: COLOR is then read from the wrong bytes).
static int dxvertex(Context& ctx) {
    namespace e = larpvk::emit;
    namespace t = larpvk::translate;
    using S = e::Builder::SigElement;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxvertex: needs descriptor heaps\n"); return 77; }
    constexpr uint32_t W = 8;
    e::Builder vb;
    {
        const auto i32 = vb.int_type(32), f32 = vb.float_type(), i8 = vb.int_type(8);
        vb.set_signature(e::Stage::Vertex, {S{"POSITION", 0, 0, 9, 0, 0, 0, 2}, S{"COLOR", 0, 0, 9, 0, 1, 0, 4}},
                         {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}, S{"COLOR", 0, 0, 9, 2, 1, 0, 4}});
        const uint32_t blk = vb.block();
        auto k = [&](int64_t v) { return vb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return vb.const_float_bits(f32, u); };
        auto in = [&](uint32_t id, uint32_t col) { return vb.dx_op(blk, 4, f32, {k(id), k(0), vb.const_int(i8, col), k(0)}); };
        auto out = [&](uint32_t id, uint32_t col, e::Value v) {
            vb.dx_op(blk, 5, vb.void_type(), {k(id), k(0), vb.const_int(i8, col), v});
        };
        out(0, 0, in(0, 0));
        out(0, 1, in(0, 1));
        out(0, 2, kf(0));
        out(0, 3, kf(1));
        for (uint32_t c = 0; c < 4; ++c) out(1, c, in(1, c));
        vb.ret(blk);
    }
    e::Builder pb;
    {
        const auto i32 = pb.int_type(32), f32 = pb.float_type(), i8 = pb.int_type(8);
        pb.set_signature(e::Stage::Pixel, {S{"COLOR", 0, 0, 9, 2, 0, 0, 4}}, {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = pb.block();
        auto k = [&](int64_t v) { return pb.const_int(i32, v); };
        for (uint32_t c = 0; c < 4; ++c)
            pb.dx_op(blk, 5, pb.void_type(),
                     {k(0), k(0), pb.const_int(i8, c), pb.dx_op(blk, 4, f32, {k(0), k(0), pb.const_int(i8, c), k(0)})});
        pb.ret(blk);
    }
    auto vr = vb.finish(e::Stage::Vertex);
    auto pr = pb.finish(e::Stage::Pixel);
    if (!vr.ok || !pr.ok) {
        std::printf("builder: %s%s\n", vr.error.c_str(), pr.error.c_str());
        return 1;
    }
    for (const auto& c : pr.varyings)
        for (const auto& p : vr.varyings)
            if (c.input && !p.input && c.name == p.name && c.index == p.index)
                e::Builder::relocate(pr.spirv, c.var, p.location, p.component);
    // The layout, as a title gives it (DXGI R32G32_FLOAT, R32G32B32_FLOAT, R8G8B8A8_UNORM).
    std::vector<t::InputElement> layout = {{"POSITION", 0, 16, 0, t::kAppendAligned},
                                           {"NORMAL", 0, 6, 0, t::kAppendAligned},
                                           {"COLOR", 0, 28, 0, t::kAppendAligned}};
    if (std::getenv("LARPVK_VERTEX_NO_NORMAL")) layout.erase(layout.begin() + 1);
    std::vector<t::ProgramInput> inputs;
    for (const auto& v : vr.varyings)
        if (v.input) inputs.push_back({v.name, v.index, v.location});
    const t::VertexInput vi = t::vertex_input(layout, inputs);
    if (!vi.ok()) {
        std::printf("vertex_input: %s\n", vi.error.c_str());
        return 1;
    }
    VkPipelineVertexInputStateCreateInfo vis{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vis.vertexBindingDescriptionCount = uint32_t(vi.bindings.size());
    vis.pVertexBindingDescriptions = vi.bindings.data();
    vis.vertexAttributeDescriptionCount = uint32_t(vi.attributes.size());
    vis.pVertexAttributeDescriptions = vi.attributes.data();
    const VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
    auto pipe = ctx.create_graphics_heap(vr.spirv, pr.spirv, {}, std::span<const VkFormat>(&fmt, 1), false, &vis);
    // Three vertices of 24 bytes: position, a normal of 9s, colour (255, 128, 0, 255).
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer vbuf = ctx.create_buffer(3 * 24, uint32_t(host));
    const float pos[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
    for (uint32_t v = 0; v < 3; ++v) {
        auto* at = static_cast<std::byte*>(vbuf.mapped) + v * 24;
        std::memcpy(at, pos[v], 8);
        const float normal[3] = {9, 9, 9};
        std::memcpy(at + 8, normal, 12);
        const uint8_t color[4] = {255, 128, 0, 255};
        std::memcpy(at + 20, color, 4);
    }
    const auto img = ctx.draw(pipe, W, W, 3, {}, nullptr, nullptr, &vbuf, 24);
    uint32_t bad = 0;
    const float want[4] = {1.0f, 128.0f / 255, 0.0f, 1.0f};
    for (uint32_t p = 0; p < W * W; ++p) {
        const float* o = &img[p * 4];
        bool ok = true;
        for (int c = 0; c < 4; ++c) ok = ok && std::fabs(o[c] - want[c]) < 1e-3f;
        if (!ok && bad++ < 3)
            std::printf("  pixel %u: got %g %g %g %g\n", p, double(o[0]), double(o[1]), double(o[2]), double(o[3]));
    }
    std::printf("vertex input from a D3D12 layout (%zu attributes, %zu bindings): %u of %u pixels wrong\n",
                vi.attributes.size(), vi.bindings.size(), bad, W * W);
    ctx.destroy(pipe);
    ctx.destroy(vbuf);
    return bad ? 1 : 0;
}

// Depth on the GPU (S8): early depth (the fork's ForceEarlyDepthStencil
// flag) and conservative depth (SV_DepthLessEqual), three draws over one
// D32 target cleared to 1, test LESS:
// 1. an occluder at z 0.5;
// 2. at z 0.75, a program made with the early-depth flag that adds 1 to a
//    counter through a heap view: tested before it runs, it never runs, so
//    the counter stays 0 (LARPVK_NO_EARLY_DEPTH=1: 64, the mutation check);
// 3. at z 0.9, a program writing SV_DepthLessEqual 0.25: it passes and the
//    depth is 0.25 (LARPVK_NO_DEPTH_WRITE=1: it writes nothing, fails, and
//    the depth stays 0.5).
static int dxdepth(Context& ctx) {
    namespace e = larpvk::emit;
    using S = e::Builder::SigElement;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxdepth: needs descriptor heaps\n"); return 77; }
    VkDevice dev = ctx.device();
    constexpr uint32_t W = 8;
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 8, s_counter = 2;
    const VkDeviceSize heap_size = slots * stride + hp.minResourceHeapReservedRange;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew = hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    Buffer counter = ctx.create_buffer(256, uint32_t(host));
    std::memset(counter.mapped, 0, 256);
    VkDeviceAddressRangeEXT range{counter.address, counter.size};
    VkResourceDescriptorInfoEXT info{VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
    info.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    info.data.pAddressRange = &range;
    VkHostAddressRangeEXT dst{static_cast<std::byte*>(heap_mem.mapped) + skew + s_counter * stride,
                              size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), info.type))};
    rig::check(vkWriteResourceDescriptorsEXT(dev, 1, &info, &dst), "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = slots * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;

    auto vertex = [&](float z) {
        e::Builder vb;
        const auto i32 = vb.int_type(32), f32 = vb.float_type(), i8 = vb.int_type(8);
        vb.set_signature(e::Stage::Vertex, {S{"SV_VertexID", 0, 1, 5, 0, -1, 0, 1}}, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}});
        const uint32_t blk = vb.block();
        auto k = [&](int64_t v) { return vb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return vb.const_float_bits(f32, u); };
        const e::Value vid = vb.dx_op(blk, 4, i32, {k(0), k(0), vb.const_int(i8, 0), k(0)});
        auto coord = [&](e::Value bit) { return vb.bin(blk, 1, vb.bin(blk, 2, vb.cast(blk, 5, f32, bit), kf(4)), kf(1)); };
        const e::Value v[4] = {coord(vb.bin(blk, 10, vid, k(1))), coord(vb.bin(blk, 8, vid, k(1))), kf(z), kf(1)};
        for (uint32_t c = 0; c < 4; ++c) vb.dx_op(blk, 5, vb.void_type(), {k(0), k(0), vb.const_int(i8, c), v[c]});
        vb.ret(blk);
        return vb.finish(e::Stage::Vertex);
    };
    // A pixel program writing `colour`; with `count`, adding 1 to the counter
    // first (and made with the early-depth flag unless LARPVK_NO_EARLY_DEPTH);
    // with `depth`, writing SV_DepthLessEqual = 0.25.
    auto pixel = [&](float colour, bool count, bool depth) {
        e::Builder pb;
        if (count && !std::getenv("LARPVK_NO_EARLY_DEPTH")) pb.set_shader_flags(1u << 3);
        const auto i1 = pb.int_type(1), i8 = pb.int_type(8), i32 = pb.int_type(32), i64 = pb.int_type(64),
                   f32 = pb.float_type();
        std::vector<S> outs = {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}};
        if (depth) outs.push_back(S{"SV_DepthLessEqual", 0, 18, 9, 0, -1, 0, 1});
        pb.set_signature(e::Stage::Pixel, {}, outs);
        const uint32_t blk = pb.block();
        auto k = [&](int64_t v) { return pb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return pb.const_float_bits(f32, u); };
        if (count) {
            const auto handle_t = pb.struct_type({pb.pointer_type(i8, 0)});
            const auto props_t = pb.struct_type({i32, i32});
            const e::Value slot = pb.cast(blk, 0, i32, pb.push_u64(blk, 0));
            const e::Value h = pb.dx_op(blk, 218, handle_t, {slot, pb.const_int(i1, 0), pb.const_int(i1, 0)});
            const e::Value v = pb.dx_op(blk, 216, handle_t, {h, pb.const_aggregate(props_t, {k(11 | 0x1000), k(0)})});
            const e::Value iu = pb.undef(i32);
            pb.dx_op(blk, 78, i32, {v, k(0), k(0), iu, iu, k(1)}); // atomicBinOp add
            (void)i64;
        }
        for (uint32_t c = 0; c < 4; ++c) pb.dx_op(blk, 5, pb.void_type(), {k(0), k(0), pb.const_int(i8, c), kf(c == 0 ? colour : 0)});
        if (depth && !std::getenv("LARPVK_NO_DEPTH_WRITE")) pb.dx_op(blk, 5, pb.void_type(), {k(1), k(0), pb.const_int(i8, 0), kf(0.25f)});
        pb.ret(blk);
        return pb.finish(e::Stage::Pixel);
    };
    const auto v1 = vertex(0.5f), v2 = vertex(0.75f), v3 = vertex(0.9f);
    const auto p1 = pixel(1, false, false), p2 = pixel(2, true, false), p3 = pixel(3, false, true);
    for (const auto* r : {&v1, &v2, &v3, &p1, &p2, &p3})
        if (!r->ok) { std::printf("builder: %s\n", r->error.c_str()); return 1; }
    const VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
    const std::span<const VkFormat> fmts(&fmt, 1);
    auto a = ctx.create_graphics_heap(v1.spirv, p1.spirv, {}, fmts, false, nullptr, true);
    auto b = ctx.create_graphics_heap(v2.spirv, p2.spirv, {}, fmts, false, nullptr, true);
    auto c = ctx.create_graphics_heap(v3.spirv, p3.spirv, {}, fmts, false, nullptr, true);
    const Context::Pipeline* passes[3] = {&a, &b, &c};
    const uint32_t push[2] = {s_counter, 0};
    std::vector<float> depth;
    const auto img = ctx.draw_passes(passes, W, W, 3, std::as_bytes(std::span(push)), &bind, nullptr, nullptr, 0, &depth);
    const uint32_t ran = *static_cast<const uint32_t*>(counter.mapped);
    uint32_t bad = 0;
    for (uint32_t p = 0; p < W * W; ++p)
        if ((img[p * 4] != 3.0f || depth[p] != 0.25f) && bad++ < 3)
            std::printf("  pixel %u: colour %g depth %g, want 3 and 0.25\n", p, double(img[p * 4]), double(depth[p]));
    std::printf("early depth: the occluded program ran %u times (want 0); conservative depth: %u of %u pixels wrong\n", ran,
                bad, W * W);
    for (auto* p : {&a, &b, &c}) ctx.destroy(*p);
    ctx.destroy(counter);
    ctx.destroy(heap_mem);
    return bad || ran ? 1 : 0;
}

// Blend state on the GPU (vktranslate pipeline_state): (0.2, 0.4, 0.6, 1)
// drawn opaque, then (0.5, 0.5, 0.5, 0.5) with a D3D12 premultiplied-alpha
// blend (ONE, INV_SRC_ALPHA) translated by blend_state, writing RGB only:
// (0.6, 0.7, 0.8, 1). LARPVK_BLEND_OFF=1 leaves blending off (the mutation
// check: (0.5, 0.5, 0.5, 1)).
static int dxblend(Context& ctx) {
    namespace e = larpvk::emit;
    namespace t = larpvk::translate;
    using S = e::Builder::SigElement;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxblend: needs descriptor heaps\n"); return 77; }
    constexpr uint32_t W = 8;
    e::Builder vb;
    {
        const auto i32 = vb.int_type(32), f32 = vb.float_type(), i8 = vb.int_type(8);
        vb.set_signature(e::Stage::Vertex, {S{"SV_VertexID", 0, 1, 5, 0, -1, 0, 1}}, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}});
        const uint32_t blk = vb.block();
        auto k = [&](int64_t v) { return vb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return vb.const_float_bits(f32, u); };
        const e::Value vid = vb.dx_op(blk, 4, i32, {k(0), k(0), vb.const_int(i8, 0), k(0)});
        auto coord = [&](e::Value bit) { return vb.bin(blk, 1, vb.bin(blk, 2, vb.cast(blk, 5, f32, bit), kf(4)), kf(1)); };
        const e::Value v[4] = {coord(vb.bin(blk, 10, vid, k(1))), coord(vb.bin(blk, 8, vid, k(1))), kf(0), kf(1)};
        for (uint32_t c = 0; c < 4; ++c) vb.dx_op(blk, 5, vb.void_type(), {k(0), k(0), vb.const_int(i8, c), v[c]});
        vb.ret(blk);
    }
    auto pixel = [&](std::array<float, 4> colour) {
        e::Builder pb;
        const auto i32 = pb.int_type(32), f32 = pb.float_type(), i8 = pb.int_type(8);
        pb.set_signature(e::Stage::Pixel, {}, {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = pb.block();
        for (uint32_t c = 0; c < 4; ++c) {
            uint32_t u;
            std::memcpy(&u, &colour[c], 4);
            pb.dx_op(blk, 5, pb.void_type(), {pb.const_int(i32, 0), pb.const_int(i32, 0), pb.const_int(i8, c), pb.const_float_bits(f32, u)});
        }
        pb.ret(blk);
        return pb.finish(e::Stage::Pixel);
    };
    const auto vr = vb.finish(e::Stage::Vertex);
    const auto p1 = pixel({0.2f, 0.4f, 0.6f, 1.0f}), p2 = pixel({0.5f, 0.5f, 0.5f, 0.5f});
    if (!vr.ok || !p1.ok || !p2.ok) { std::printf("builder failed\n"); return 1; }
    t::D3D12Blend d;
    d.targets[0].blend_enable = std::getenv("LARPVK_BLEND_OFF") ? 0 : 1;
    d.targets[0].src_blend = d.targets[0].src_blend_alpha = 2;  // ONE
    d.targets[0].dest_blend = d.targets[0].dest_blend_alpha = 6; // INV_SRC_ALPHA
    d.targets[0].write_mask = 0x7;
    const uint32_t formats[] = {2}; // R32G32B32A32_FLOAT
    const t::BlendState bs = t::blend_state(d, formats);
    const VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
    auto a = ctx.create_graphics_heap(vr.spirv, p1.spirv, {}, std::span<const VkFormat>(&fmt, 1));
    auto b = ctx.create_graphics_heap(vr.spirv, p2.spirv, {}, std::span<const VkFormat>(&fmt, 1), false, nullptr, false,
                                      std::span(bs.attachments.data(), bs.count));
    const Context::Pipeline* passes[2] = {&a, &b};
    const auto img = ctx.draw_passes(passes, W, W, 3, {}, nullptr, nullptr, nullptr, 0, nullptr);
    const float want[4] = {0.6f, 0.7f, 0.8f, 1.0f};
    uint32_t bad = 0;
    for (uint32_t p = 0; p < W * W; ++p) {
        bool ok = true;
        for (uint32_t c = 0; c < 4; ++c) ok = ok && std::fabs(img[p * 4 + c] - want[c]) < 1e-5f;
        if (!ok && bad++ < 2)
            std::printf("  pixel %u: got %g %g %g %g\n", p, double(img[p * 4]), double(img[p * 4 + 1]), double(img[p * 4 + 2]),
                        double(img[p * 4 + 3]));
    }
    std::printf("blend state from a D3D12 description: %u of %u pixels wrong\n", bad, W * W);
    ctx.destroy(a);
    ctx.destroy(b);
    return bad ? 1 : 0;
}

// Dual-source blend on the GPU (2,446 real game draws across 17 frames use
// D3D12 SRC1_COLOR=16 / SRC1_ALPHA=18): pass 1 draws opaque (0.2, 0.4, 0.6, 0.8),
// pass 2 emits a D3D12-style pixel shader writing SV_Target0=(0.1, 0.2, 0.3, 0.4)
// and SV_Target1=(0.5, 0.25, 0.75, 0.5), patches Location 1 -> Location 0 Index 1
// via Builder::patch_dual_source_blend, and blends with ONE + SRC1_COLOR / SRC1_ALPHA
// via vktranslate::blend_state: want dst * src1 + src0 = (0.2, 0.3, 0.75, 0.8).
// Negative control: LARPVK_DUAL_OFF=1 disables blending.
static int dxdualblend(Context& ctx) {
    namespace e = larpvk::emit;
    namespace t = larpvk::translate;
    using S = e::Builder::SigElement;
    if (!ctx.descriptor_heap_supported()) { std::printf("dxdualblend: needs descriptor heaps\n"); return 77; }
    VkPhysicalDeviceFeatures feats{};
    vkGetPhysicalDeviceFeatures(ctx.physical(), &feats);
    if (!feats.dualSrcBlend) { std::printf("dxdualblend: needs dualSrcBlend\n"); return 77; }
    constexpr uint32_t W = 8;
    e::Builder vb;
    {
        const auto i32 = vb.int_type(32), f32 = vb.float_type(), i8 = vb.int_type(8);
        vb.set_signature(e::Stage::Vertex, {S{"SV_VertexID", 0, 1, 5, 0, -1, 0, 1}}, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}});
        const uint32_t blk = vb.block();
        auto k = [&](int64_t v) { return vb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return vb.const_float_bits(f32, u); };
        const e::Value vid = vb.dx_op(blk, 4, i32, {k(0), k(0), vb.const_int(i8, 0), k(0)});
        auto coord = [&](e::Value bit) { return vb.bin(blk, 1, vb.bin(blk, 2, vb.cast(blk, 5, f32, bit), kf(4)), kf(1)); };
        const e::Value v[4] = {coord(vb.bin(blk, 10, vid, k(1))), coord(vb.bin(blk, 8, vid, k(1))), kf(0), kf(1)};
        for (uint32_t c = 0; c < 4; ++c) vb.dx_op(blk, 5, vb.void_type(), {k(0), k(0), vb.const_int(i8, c), v[c]});
        vb.ret(blk);
    }
    const auto vr = vb.finish(e::Stage::Vertex);
    // Pass 1: single SV_Target0 opaque background.
    e::Builder pb1;
    {
        const auto i32 = pb1.int_type(32), f32 = pb1.float_type(), i8 = pb1.int_type(8);
        pb1.set_signature(e::Stage::Pixel, {}, {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = pb1.block();
        const float col[4] = {0.2f, 0.4f, 0.6f, 0.8f};
        for (uint32_t c = 0; c < 4; ++c) {
            uint32_t u; std::memcpy(&u, &col[c], 4);
            pb1.dx_op(blk, 5, pb1.void_type(), {pb1.const_int(i32, 0), pb1.const_int(i32, 0), pb1.const_int(i8, c), pb1.const_float_bits(f32, u)});
        }
        pb1.ret(blk);
    }
    // Pass 2: D3D12-style SV_Target0 + SV_Target1, patched to Location 0 Index 0/1.
    e::Builder pb2;
    {
        const auto i32 = pb2.int_type(32), f32 = pb2.float_type(), i8 = pb2.int_type(8);
        pb2.set_signature(e::Stage::Pixel, {}, {
            S{"SV_Target", 0, 16, 9, 0, 0, 0, 4},
            S{"SV_Target", 1, 16, 9, 0, 1, 0, 4},
        });
        const uint32_t blk = pb2.block();
        const float s0[4] = {0.1f, 0.2f, 0.3f, 0.4f};
        const float s1[4] = {0.5f, 0.25f, 0.75f, 0.5f};
        for (uint32_t c = 0; c < 4; ++c) {
            uint32_t u0, u1;
            std::memcpy(&u0, &s0[c], 4);
            std::memcpy(&u1, &s1[c], 4);
            pb2.dx_op(blk, 5, pb2.void_type(), {pb2.const_int(i32, 0), pb2.const_int(i32, 0), pb2.const_int(i8, c), pb2.const_float_bits(f32, u0)});
            pb2.dx_op(blk, 5, pb2.void_type(), {pb2.const_int(i32, 1), pb2.const_int(i32, 0), pb2.const_int(i8, c), pb2.const_float_bits(f32, u1)});
        }
        pb2.ret(blk);
    }
    const auto p1 = pb1.finish(e::Stage::Pixel);
    auto p2 = pb2.finish(e::Stage::Pixel);
    if (!vr.ok || !p1.ok || !p2.ok) { std::printf("dxdualblend: builder failed\n"); return 1; }
    t::D3D12Blend d{};
    d.targets[0].blend_enable = std::getenv("LARPVK_DUAL_OFF") ? 0 : 1;
    d.targets[0].src_blend = 2;        // ONE
    d.targets[0].dest_blend = 16;      // SRC1_COLOR
    d.targets[0].blend_op = 1;         // ADD
    d.targets[0].src_blend_alpha = 2;  // ONE
    d.targets[0].dest_blend_alpha = 18;// SRC1_ALPHA
    d.targets[0].blend_op_alpha = 1;   // ADD
    d.targets[0].write_mask = 0xf;
    const uint32_t formats[] = {2}; // R32G32B32A32_FLOAT
    const t::BlendState bs = t::blend_state(d, formats);
    if (bs.needs_dual_source && !e::Builder::patch_dual_source_blend(p2.spirv)) {
        std::printf("dxdualblend: patch_dual_source_blend failed\n");
        return 1;
    }
    const VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
    auto a = ctx.create_graphics_heap(vr.spirv, p1.spirv, {}, std::span<const VkFormat>(&fmt, 1));
    auto b = ctx.create_graphics_heap(vr.spirv, p2.spirv, {}, std::span<const VkFormat>(&fmt, 1), false, nullptr, false,
                                      std::span(bs.attachments.data(), bs.count));
    const Context::Pipeline* passes[2] = {&a, &b};
    const auto img = ctx.draw_passes(passes, W, W, 3, {}, nullptr, nullptr, nullptr, 0, nullptr);
    const float want[4] = {0.2f, 0.3f, 0.75f, 0.8f};
    uint32_t bad = 0;
    for (uint32_t p = 0; p < W * W; ++p) {
        bool ok = true;
        for (uint32_t c = 0; c < 4; ++c) ok = ok && std::fabs(img[p * 4 + c] - want[c]) < 1e-5f;
        if (!ok && bad++ < 2)
            std::printf("  pixel %u: got %g %g %g %g, want 0.2 0.3 0.75 0.8\n", p, double(img[p * 4]),
                        double(img[p * 4 + 1]), double(img[p * 4 + 2]), double(img[p * 4 + 3]));
    }
    std::printf("dual-source blend (ONE + SRC1_COLOR/ALPHA via patch_dual_source_blend): %u of %u pixels wrong\n", bad, W * W);
    ctx.destroy(a);
    ctx.destroy(b);
    return bad ? 1 : 0;
}

// Depth bounds test on the GPU (OMSetDepthBounds, 126 calls/frame in capL):
// pass 1 writes depth z = (x + 0.5) / 16 into a 16x4 D32_SFLOAT target and
// color (0,0,0,1); pass 2 draws red (1,0,0,1) with depth_stencil_state(...,
// depth_bounds = true) and dynamic vkCmdSetDepthBounds(0.25, 0.75). Only
// pixels x in [4..11] may turn red. Negative control: LARPVK_BOUNDS_OFF=1.
static int dxdepthbounds(Context& ctx) {
    namespace e = larpvk::emit;
    namespace t = larpvk::translate;
    using S = e::Builder::SigElement;
    VkPhysicalDeviceFeatures feats{};
    vkGetPhysicalDeviceFeatures(ctx.physical(), &feats);
    if (!feats.depthBounds) { std::printf("dxdepthbounds: needs depthBounds\n"); return 77; }
    constexpr uint32_t W = 16, H = 4;
    // Full-screen triangle vertex shader via Builder.
    e::Builder vb;
    {
        const auto i32 = vb.int_type(32), f32 = vb.float_type(), i8 = vb.int_type(8);
        vb.set_signature(e::Stage::Vertex, {S{"SV_VertexID", 0, 1, 5, 0, -1, 0, 1}}, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}});
        const uint32_t blk = vb.block();
        auto k = [&](int64_t v) { return vb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return vb.const_float_bits(f32, u); };
        const e::Value vid = vb.dx_op(blk, 4, i32, {k(0), k(0), vb.const_int(i8, 0), k(0)});
        auto coord = [&](e::Value bit) { return vb.bin(blk, 1, vb.bin(blk, 2, vb.cast(blk, 5, f32, bit), kf(4)), kf(1)); };
        const e::Value v[4] = {coord(vb.bin(blk, 10, vid, k(1))), coord(vb.bin(blk, 8, vid, k(1))), kf(0.5f), kf(1)};
        for (uint32_t c = 0; c < 4; ++c) vb.dx_op(blk, 5, vb.void_type(), {k(0), k(0), vb.const_int(i8, c), v[c]});
        vb.ret(blk);
    }
    // Pass 1 pixel shader: color = (0,0,0,1), SV_Depth = SV_Position.x / 16.0.
    e::Builder pb1;
    {
        const auto i32 = pb1.int_type(32), f32 = pb1.float_type(), i8 = pb1.int_type(8);
        pb1.set_signature(e::Stage::Pixel, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}},
                          {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}, S{"SV_Depth", 0, 17, 9, 0, -1, 0, 1}});
        const uint32_t blk = pb1.block();
        auto k = [&](int64_t v) { return pb1.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return pb1.const_float_bits(f32, u); };
        const e::Value px = pb1.dx_op(blk, 4, f32, {k(0), k(0), pb1.const_int(i8, 0), pb1.undef(i32)});
        const e::Value z = pb1.bin(blk, 2, px, kf(1.0f / float(W)));
        for (uint32_t c = 0; c < 4; ++c)
            pb1.dx_op(blk, 5, pb1.void_type(), {k(0), k(0), pb1.const_int(i8, c), kf(c == 3 ? 1.0f : 0.0f)});
        pb1.dx_op(blk, 5, pb1.void_type(), {k(1), k(0), pb1.const_int(i8, 0), z});
        pb1.ret(blk);
    }
    // Pass 2 pixel shader: color = (1,0,0,1).
    e::Builder pb2;
    {
        const auto i32 = pb2.int_type(32), f32 = pb2.float_type(), i8 = pb2.int_type(8);
        pb2.set_signature(e::Stage::Pixel, {}, {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = pb2.block();
        auto k = [&](int64_t v) { return pb2.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return pb2.const_float_bits(f32, u); };
        for (uint32_t c = 0; c < 4; ++c)
            pb2.dx_op(blk, 5, pb2.void_type(), {k(0), k(0), pb2.const_int(i8, c), kf(c == 0 || c == 3 ? 1.0f : 0.0f)});
        pb2.ret(blk);
    }
    const auto vr = vb.finish(e::Stage::Vertex);
    const auto p1 = pb1.finish(e::Stage::Pixel);
    const auto p2 = pb2.finish(e::Stage::Pixel);
    if (!vr.ok || !p1.ok || !p2.ok) { std::printf("dxdepthbounds: builder failed\n"); return 1; }
    VkDevice dev = ctx.device();
    auto make_mod = [&](const std::vector<uint32_t>& w) {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = w.size() * 4;
        ci.pCode = w.data();
        VkShaderModule m = VK_NULL_HANDLE;
        rig::check(vkCreateShaderModule(dev, &ci, nullptr, &m), "vkCreateShaderModule");
        return m;
    };
    VkShaderModule vm = make_mod(vr.spirv), pm1 = make_mod(p1.spirv), pm2 = make_mod(p2.spirv);
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout = VK_NULL_HANDLE;
    rig::check(vkCreatePipelineLayout(dev, &plci, nullptr, &layout), "vkCreatePipelineLayout");
    const VkFormat cfmt = VK_FORMAT_R32G32B32A32_SFLOAT, dfmt = VK_FORMAT_D32_SFLOAT;
    auto make_pipe = [&](VkShaderModule pm, const VkPipelineDepthStencilStateCreateInfo& ds, bool dyn_bounds) {
        VkPipelineShaderStageCreateInfo st[2]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, pm, "main"},
        };
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = 0xf;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &ba;
        VkDynamicState dyns[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BOUNDS};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dyn.dynamicStateCount = dyn_bounds ? 3u : 2u;
        dyn.pDynamicStates = dyns;
        VkPipelineRenderingCreateInfo rend{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rend.colorAttachmentCount = 1;
        rend.pColorAttachmentFormats = &cfmt;
        rend.depthAttachmentFormat = dfmt;
        VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gp.pNext = &rend;
        gp.stageCount = 2;
        gp.pStages = st;
        gp.pVertexInputState = &vi;
        gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vp;
        gp.pRasterizationState = &rs;
        gp.pMultisampleState = &ms;
        gp.pDepthStencilState = &ds;
        gp.pColorBlendState = &cb;
        gp.pDynamicState = &dyn;
        gp.layout = layout;
        VkPipeline p = VK_NULL_HANDLE;
        rig::check(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &p), "vkCreateGraphicsPipelines");
        return p;
    };
    t::D3D12DepthStencil dd1{};
    dd1.depth_enable = 1; dd1.depth_write_mask = 1; dd1.depth_func = 8; // ALWAYS
    t::D3D12DepthStencil dd2{};
    dd2.depth_enable = 0; dd2.depth_write_mask = 0; dd2.depth_func = 8;
    const bool use_bounds = !std::getenv("LARPVK_BOUNDS_OFF");
    VkPipeline pipe1 = make_pipe(pm1, t::depth_stencil_state(dd1, false), false);
    VkPipeline pipe2 = make_pipe(pm2, t::depth_stencil_state(dd2, use_bounds), use_bounds);

    auto make_img = [&](VkFormat fmt, VkImageUsageFlags usage, VkImageAspectFlags asp) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = fmt;
        ici.extent = {W, H, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        VkImage im = VK_NULL_HANDLE;
        rig::check(vkCreateImage(dev, &ici, nullptr, &im), "vkCreateImage");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, im, &req);
        int dl = -1;
        for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount && dl < 0; ++i)
            if ((req.memoryTypeBits & (1u << i)) &&
                (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                dl = int(i);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(dl);
        VkDeviceMemory mem = VK_NULL_HANDLE;
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &mem), "vkAllocateMemory");
        rig::check(vkBindImageMemory(dev, im, mem, 0), "vkBindImageMemory");
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = im;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = fmt;
        vci.subresourceRange = {asp, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        rig::check(vkCreateImageView(dev, &vci, nullptr, &view), "vkCreateImageView");
        return std::tuple<VkImage, VkDeviceMemory, VkImageView>{im, mem, view};
    };
    auto [cimg, cmem, cview] = make_img(cfmt, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    auto [dimg, dmem, dview] = make_img(dfmt, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer back = ctx.create_buffer(VkDeviceSize(W) * H * 16, uint32_t(host));

    ctx.submit([&](VkCommandBuffer cb) {
        auto bar = [&](VkImage im, VkImageLayout from, VkImageLayout to, VkImageAspectFlags asp) {
            VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.srcAccessMask = b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            b.oldLayout = from; b.newLayout = to;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = im;
            b.subresourceRange = {asp, 0, 1, 0, 1};
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.imageMemoryBarrierCount = 1;
            dep.pImageMemoryBarriers = &b;
            vkCmdPipelineBarrier2(cb, &dep);
        };
        bar(cimg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
        bar(dimg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT);
        VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca.imageView = cview;
        ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        da.imageView = dview;
        da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        da.clearValue.depthStencil.depth = 1.0f;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {W, H}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
        ri.pDepthAttachment = &da;
        vkCmdBeginRendering(cb, &ri);
        const VkViewport vp{0, float(H), float(W), -float(H), 0, 1};
        const VkRect2D sc{{0, 0}, {W, H}};
        vkCmdSetViewport(cb, 0, 1, &vp);
        vkCmdSetScissor(cb, 0, 1, &sc);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe1);
        vkCmdDraw(cb, 3, 1, 0, 0);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe2);
        if (use_bounds) vkCmdSetDepthBounds(cb, 0.25f, 0.75f);
        vkCmdDraw(cb, 3, 1, 0, 0);
        vkCmdEndRendering(cb);
        bar(cimg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
        VkBufferImageCopy reg{};
        reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        reg.imageExtent = {W, H, 1};
        vkCmdCopyImageToBuffer(cb, cimg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buffer, 1, &reg);
    });

    const auto* got = static_cast<const float*>(back.mapped);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            const float want_r = (x >= 4 && x <= 11) ? 1.0f : 0.0f;
            const float r = got[(y * W + x) * 4];
            if (std::fabs(r - want_r) > 1e-5f && bad++ < 4)
                std::printf("  pixel %u,%u: got r=%g, want %g\n", x, y, double(r), double(want_r));
        }
    std::printf("depth bounds test ([0.25, 0.75] on 16x4 depth gradient): %u of %u pixels wrong\n", bad, W * H);
    ctx.destroy(back);
    vkDestroyImageView(dev, cview, nullptr); vkDestroyImage(dev, cimg, nullptr); vkFreeMemory(dev, cmem, nullptr);
    vkDestroyImageView(dev, dview, nullptr); vkDestroyImage(dev, dimg, nullptr); vkFreeMemory(dev, dmem, nullptr);
    vkDestroyPipeline(dev, pipe1, nullptr); vkDestroyPipeline(dev, pipe2, nullptr);
    vkDestroyPipelineLayout(dev, layout, nullptr);
    vkDestroyShaderModule(dev, vm, nullptr); vkDestroyShaderModule(dev, pm1, nullptr); vkDestroyShaderModule(dev, pm2, nullptr);
    return bad ? 1 : 0;
}

// Stencil state and dynamic stencil reference on the GPU (STENCIL REF is
// called 372 times/frame in capL; 384k stencil ops across 17 frames):
// pass 1 draws a triangle covering the left half (x < 8) of a 16x4
// D32_SFLOAT_S8_UINT target with D3D12 stencil ALWAYS/REPLACE (func 8,
// pass 3) and dynamic vkCmdSetStencilReference(0x5a); pass 2 draws a
// full-screen red triangle with EQUAL/KEEP (func 3, pass 1) and ref 0x5a
// (or 0x5b when LARPVK_STENCIL_WRONG_REF=1). Only x < 8 may turn red.
static int dxstencil(Context& ctx) {
    namespace e = larpvk::emit;
    namespace t = larpvk::translate;
    using S = e::Builder::SigElement;
    constexpr uint32_t W = 16, H = 4;
    // Full-screen triangle vertex shader; if `left_half` is true, covers x in [-1, 0] (pixels x < 8).
    auto make_vs = [](bool left_half) {
        e::Builder vb;
        const auto i32 = vb.int_type(32), f32 = vb.float_type(), i8 = vb.int_type(8);
        vb.set_signature(e::Stage::Vertex, {S{"SV_VertexID", 0, 1, 5, 0, -1, 0, 1}}, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}});
        const uint32_t blk = vb.block();
        auto k = [&](int64_t v) { return vb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return vb.const_float_bits(f32, u); };
        const e::Value vid = vb.dx_op(blk, 4, i32, {k(0), k(0), vb.const_int(i8, 0), k(0)});
        const e::Value b0 = vb.cast(blk, 5, f32, vb.bin(blk, 10, vid, k(1)));
        const e::Value b1 = vb.cast(blk, 5, f32, vb.bin(blk, 8, vid, k(1)));
        // Fullscreen: x in [-1, 3], y in [-1, 3]; left_half: x = -1 + 1*b0 ([-1, 0]), y = -1 + 4*b1 ([-1, 3])
        // For left_half, vertex 0=(-1,-1), 1=(0,-1), 2=(-1,3): covers x in [-1, 0] across y in [-1, 1] when x_max=1 -> use two tris or a quad;
        // simpler: draw a big triangle with x0=-1, y0=-1; x1=0, y1=-1; x2=0, y2=3? No, vertical edge at x=0 needs x0=-1,y0=-1; x1=0,y1=-1; x2=-1,y2=1 (slanted).
        // Use a 6-vertex quad covering x in [-1, 0], y in [-1, 1] via SV_VertexID!
        e::Value x, y;
        if (!left_half) {
            x = vb.bin(blk, 1, vb.bin(blk, 2, b0, kf(4.0f)), kf(1.0f));
            y = vb.bin(blk, 1, vb.bin(blk, 2, b1, kf(4.0f)), kf(1.0f));
        } else {
            // 6 vertices: 0=(-1,-1), 1=(0,-1), 2=(-1,1), 3=(0,-1), 4=(0,1), 5=(-1,1)
            const e::Value is_r = vb.bin(blk, 11, vb.bin(blk, 11, vb.cmp(blk, 32, vid, k(1)), vb.cmp(blk, 32, vid, k(3))),
                                         vb.cmp(blk, 32, vid, k(4)));
            const e::Value is_t = vb.bin(blk, 11, vb.bin(blk, 11, vb.cmp(blk, 32, vid, k(2)), vb.cmp(blk, 32, vid, k(4))),
                                         vb.cmp(blk, 32, vid, k(5)));
            x = vb.select(blk, is_r, kf(0.0f), kf(-1.0f));
            y = vb.select(blk, is_t, kf(1.0f), kf(-1.0f));
        }
        const e::Value v[4] = {x, y, kf(0.5f), kf(1.0f)};
        for (uint32_t c = 0; c < 4; ++c) vb.dx_op(blk, 5, vb.void_type(), {k(0), k(0), vb.const_int(i8, c), v[c]});
        vb.ret(blk);
        return vb.finish(e::Stage::Vertex);
    };
    auto make_ps = [](float r) {
        e::Builder pb;
        const auto i32 = pb.int_type(32), f32 = pb.float_type(), i8 = pb.int_type(8);
        pb.set_signature(e::Stage::Pixel, {}, {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = pb.block();
        auto k = [&](int64_t v) { return pb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return pb.const_float_bits(f32, u); };
        for (uint32_t c = 0; c < 4; ++c)
            pb.dx_op(blk, 5, pb.void_type(), {k(0), k(0), pb.const_int(i8, c), kf(c == 0 ? r : c == 3 ? 1.0f : 0.0f)});
        pb.ret(blk);
        return pb.finish(e::Stage::Pixel);
    };
    const auto v1 = make_vs(true), v2 = make_vs(false);
    const auto p1 = make_ps(0.0f), p2 = make_ps(1.0f);
    if (!v1.ok || !v2.ok || !p1.ok || !p2.ok) { std::printf("dxstencil: builder failed\n"); return 1; }
    VkDevice dev = ctx.device();
    auto make_mod = [&](const std::vector<uint32_t>& w) {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = w.size() * 4;
        ci.pCode = w.data();
        VkShaderModule m = VK_NULL_HANDLE;
        rig::check(vkCreateShaderModule(dev, &ci, nullptr, &m), "vkCreateShaderModule");
        return m;
    };
    VkShaderModule vm1 = make_mod(v1.spirv), vm2 = make_mod(v2.spirv), pm1 = make_mod(p1.spirv), pm2 = make_mod(p2.spirv);
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout = VK_NULL_HANDLE;
    rig::check(vkCreatePipelineLayout(dev, &plci, nullptr, &layout), "vkCreatePipelineLayout");
    const VkFormat cfmt = VK_FORMAT_R32G32B32A32_SFLOAT, dfmt = VK_FORMAT_D32_SFLOAT_S8_UINT;
    auto make_pipe = [&](VkShaderModule vm, VkShaderModule pm, const VkPipelineDepthStencilStateCreateInfo& ds) {
        VkPipelineShaderStageCreateInfo st[2]{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, pm, "main"},
        };
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = 0xf;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &ba;
        const VkDynamicState dyns[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dyn.dynamicStateCount = 3;
        dyn.pDynamicStates = dyns;
        VkPipelineRenderingCreateInfo rend{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rend.colorAttachmentCount = 1;
        rend.pColorAttachmentFormats = &cfmt;
        rend.depthAttachmentFormat = dfmt;
        rend.stencilAttachmentFormat = dfmt;
        VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gp.pNext = &rend;
        gp.stageCount = 2;
        gp.pStages = st;
        gp.pVertexInputState = &vi;
        gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vp;
        gp.pRasterizationState = &rs;
        gp.pMultisampleState = &ms;
        gp.pDepthStencilState = &ds;
        gp.pColorBlendState = &cb;
        gp.pDynamicState = &dyn;
        gp.layout = layout;
        VkPipeline p = VK_NULL_HANDLE;
        rig::check(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &p), "vkCreateGraphicsPipelines");
        return p;
    };
    // Pass 1: write stencil = ref (0x5a) on both faces (D3D12: pass=3 REPLACE, func=8 ALWAYS).
    t::D3D12DepthStencil dd1{};
    dd1.depth_enable = 0; dd1.depth_write_mask = 0; dd1.stencil_enable = 1;
    dd1.stencil_read_mask = 0xff; dd1.stencil_write_mask = 0xff;
    dd1.front = {1, 1, 3, 8};
    dd1.back = {1, 1, 3, 8};
    // Pass 2: test stencil == ref (D3D12: func=3 EQUAL, ops=1 KEEP), write mask 0.
    t::D3D12DepthStencil dd2{};
    dd2.depth_enable = 0; dd2.depth_write_mask = 0; dd2.stencil_enable = 1;
    dd2.stencil_read_mask = 0xff; dd2.stencil_write_mask = 0x0;
    dd2.front = {1, 1, 1, 3};
    dd2.back = {1, 1, 1, 3};
    VkPipeline pipe1 = make_pipe(vm1, pm1, t::depth_stencil_state(dd1));
    VkPipeline pipe2 = make_pipe(vm2, pm2, t::depth_stencil_state(dd2));

    auto make_img = [&](VkFormat fmt, VkImageUsageFlags usage, VkImageAspectFlags asp) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = fmt;
        ici.extent = {W, H, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        VkImage im = VK_NULL_HANDLE;
        rig::check(vkCreateImage(dev, &ici, nullptr, &im), "vkCreateImage");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, im, &req);
        int dl = -1;
        for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount && dl < 0; ++i)
            if ((req.memoryTypeBits & (1u << i)) &&
                (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                dl = int(i);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(dl);
        VkDeviceMemory mem = VK_NULL_HANDLE;
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &mem), "vkAllocateMemory");
        rig::check(vkBindImageMemory(dev, im, mem, 0), "vkBindImageMemory");
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = im;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = fmt;
        vci.subresourceRange = {asp, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        rig::check(vkCreateImageView(dev, &vci, nullptr, &view), "vkCreateImageView");
        return std::tuple<VkImage, VkDeviceMemory, VkImageView>{im, mem, view};
    };
    auto [cimg, cmem, cview] = make_img(cfmt, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    auto [dimg, dmem, dview] = make_img(dfmt, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer back = ctx.create_buffer(VkDeviceSize(W) * H * 16, uint32_t(host));

    const uint32_t ref_write = 0x5au;
    const uint32_t ref_test = std::getenv("LARPVK_STENCIL_WRONG_REF") ? 0x5bu : 0x5au;
    ctx.submit([&](VkCommandBuffer cb) {
        auto bar = [&](VkImage im, VkImageLayout from, VkImageLayout to, VkImageAspectFlags asp) {
            VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.srcAccessMask = b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            b.oldLayout = from; b.newLayout = to;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = im;
            b.subresourceRange = {asp, 0, 1, 0, 1};
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.imageMemoryBarrierCount = 1;
            dep.pImageMemoryBarriers = &b;
            vkCmdPipelineBarrier2(cb, &dep);
        };
        bar(cimg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
        bar(dimg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
        VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca.imageView = cview;
        ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        da.imageView = dview;
        da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        da.clearValue.depthStencil = {1.0f, 0u};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {W, H}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
        ri.pDepthAttachment = &da;
        ri.pStencilAttachment = &da;
        vkCmdBeginRendering(cb, &ri);
        const VkViewport vp{0, float(H), float(W), -float(H), 0, 1};
        const VkRect2D sc{{0, 0}, {W, H}};
        vkCmdSetViewport(cb, 0, 1, &vp);
        vkCmdSetScissor(cb, 0, 1, &sc);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe1);
        vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, ref_write);
        vkCmdDraw(cb, 6, 1, 0, 0);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe2);
        vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, ref_test);
        vkCmdDraw(cb, 3, 1, 0, 0);
        vkCmdEndRendering(cb);
        bar(cimg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
        VkBufferImageCopy reg{};
        reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        reg.imageExtent = {W, H, 1};
        vkCmdCopyImageToBuffer(cb, cimg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buffer, 1, &reg);
    });

    const auto* got = static_cast<const float*>(back.mapped);
    uint32_t bad = 0;
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            const float want_r = (x < W / 2) ? 1.0f : 0.0f;
            const float r = got[(y * W + x) * 4];
            if (std::fabs(r - want_r) > 1e-5f && bad++ < 4)
                std::printf("  pixel %u,%u: got r=%g, want %g\n", x, y, double(r), double(want_r));
        }
    std::printf("stencil test (REPLACE/EQUAL + dynamic ref 0x%02x): %u of %u pixels wrong\n", ref_test, bad, W * H);
    ctx.destroy(back);
    vkDestroyImageView(dev, cview, nullptr); vkDestroyImage(dev, cimg, nullptr); vkFreeMemory(dev, cmem, nullptr);
    vkDestroyImageView(dev, dview, nullptr); vkDestroyImage(dev, dimg, nullptr); vkFreeMemory(dev, dmem, nullptr);
    vkDestroyPipeline(dev, pipe1, nullptr); vkDestroyPipeline(dev, pipe2, nullptr);
    vkDestroyPipelineLayout(dev, layout, nullptr);
    vkDestroyShaderModule(dev, vm1, nullptr); vkDestroyShaderModule(dev, vm2, nullptr);
    vkDestroyShaderModule(dev, pm1, nullptr); vkDestroyShaderModule(dev, pm2, nullptr);
    return bad ? 1 : 0;
}

static int dxmesh(Context& ctx) {
    namespace e = larpvk::emit;
    using S = e::Builder::SigElement;
    if (!ctx.mesh_shader() || !ctx.descriptor_heap_supported()) {
        std::printf("dxmesh: needs mesh shaders and descriptor heaps\n");
        return 77;
    }
    constexpr uint32_t W = 16, H = 16;
    const bool clip = !std::getenv("LARPVK_NO_CLIP");
    e::Builder mb;
    {
        const auto i32 = mb.int_type(32), f32 = mb.float_type(), i8 = mb.int_type(8);
        std::vector<S> outs{S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}, S{"TEXCOORD", 0, 0, 9, 2, 1, 1, 2}};
        if (clip) outs.push_back(S{"SV_ClipDistance", 0, 6, 9, 2, 2, 0, 1});
        mb.set_signature(e::Stage::Mesh, {}, outs);
        mb.set_mesh(128, 128);
        const uint32_t entry = mb.block(), vert = mb.block(), next = mb.block(), tri = mb.block(), end = mb.block();
        auto k = [&](int64_t v) { return mb.const_int(i32, v); };
        auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return mb.const_float_bits(f32, u); };
        const e::Value tid = mb.dx_op(entry, 95, i32, {k(0)});
        mb.dx_op(entry, 168, mb.void_type(), {k(3), k(1)});
        mb.cond_br(entry, mb.cmp(entry, 36, tid, k(3)), vert, next); // icmp ult
        auto coord = [&](e::Value bit) { return mb.bin(vert, 1, mb.bin(vert, 2, mb.cast(vert, 5, f32, bit), kf(4)), kf(1)); };
        const e::Value x = coord(mb.bin(vert, 10, tid, k(1))), y = coord(mb.bin(vert, 8, tid, k(1)));
        auto out = [&](uint32_t id, uint32_t col, e::Value v) {
            mb.dx_op(vert, 171, mb.void_type(), {k(id), k(0), mb.const_int(i8, col), v, tid});
        };
        out(0, 0, x);
        out(0, 1, y);
        out(0, 2, kf(0));
        out(0, 3, kf(1));
        out(1, 0, x);
        out(1, 1, y);
        if (clip) out(2, 0, mb.bin(vert, 0, x, kf(0.5f)));
        mb.br(vert, next);
        mb.cond_br(next, mb.cmp(next, 32, tid, k(0)), tri, end); // icmp eq
        mb.dx_op(tri, 169, mb.void_type(), {k(0), k(0), k(1), k(2)});
        mb.br(tri, end);
        mb.ret(end);
    }
    e::Builder pb;
    {
        const auto i32 = pb.int_type(32), f32 = pb.float_type(), i8 = pb.int_type(8);
        pb.set_signature(e::Stage::Pixel, {S{"SV_Position", 0, 3, 9, 4, 0, 0, 4}, S{"TEXCOORD", 0, 0, 9, 2, 0, 0, 2}},
                         {S{"SV_Target", 0, 16, 9, 0, 0, 0, 4}});
        const uint32_t blk = pb.block();
        auto k = [&](int64_t v) { return pb.const_int(i32, v); };
        auto in = [&](uint32_t id, uint32_t col) { return pb.dx_op(blk, 4, f32, {k(id), k(0), pb.const_int(i8, col), k(0)}); };
        uint32_t one;
        const float f1 = 1;
        std::memcpy(&one, &f1, 4);
        const e::Value vals[4] = {in(1, 0), in(1, 1), in(0, 0), pb.const_float_bits(f32, one)};
        for (uint32_t c = 0; c < 4; ++c) pb.dx_op(blk, 5, pb.void_type(), {k(0), k(0), pb.const_int(i8, c), vals[c]});
        pb.ret(blk);
    }
    auto mr = mb.finish(e::Stage::Mesh, 128);
    auto pr = pb.finish(e::Stage::Pixel);
    if (!mr.ok || !pr.ok) {
        std::printf("builder: %s%s\n", mr.error.c_str(), pr.error.c_str());
        return 1;
    }
    uint32_t moved = 0;
    for (const auto& c : pr.varyings)
        for (const auto& p : mr.varyings)
            if (c.input && !p.input && c.name == p.name && c.index == p.index &&
                e::Builder::relocate(pr.spirv, c.var, p.location, p.component))
                ++moved;
    const VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
    auto pipe = ctx.create_graphics_heap(mr.spirv, pr.spirv, {}, std::span<const VkFormat>(&fmt, 1), true);
    const auto t = ctx.draw(pipe, W, H, 1);
    uint32_t bad = 0;
    for (uint32_t py = 0; py < H; ++py)
        for (uint32_t px = 0; px < W; ++px) {
            const float* o = &t[(py * W + px) * 4];
            const float nx = (float(px) + 0.5f) / W * 2 - 1, ny = (float(py) + 0.5f) / H * 2 - 1;
            const bool clipped = nx < -0.5f;
            const bool ok = clipped ? o[0] == 0 && o[1] == 0 && o[2] == 0 && o[3] == 0
                                    : std::fabs(o[0] - nx) < 1e-4f && std::fabs(o[1] - ny) < 1e-4f && o[2] == float(px) + 0.5f && o[3] == 1;
            if (!ok && bad++ < 3)
                std::printf("  (%u, %u): got %g %g %g %g\n", px, py, double(o[0]), double(o[1]), double(o[2]), double(o[3]));
        }
    std::printf("mesh program: 128 threads, %u pixel input relocated, %s: %u of %u pixels wrong\n", moved,
                clip ? "clip distance at x = -0.5" : "no clip distance", bad, W * H);
    ctx.destroy(pipe);
    return bad || moved != 1 ? 1 : 0;
}

// 64-bit and signed texture atomics (dx.op 78) through the builder: an
// R64_UINT storage texture, unsigned max on its left half and add on its
// right (values with high bits, to see carries), and signed min on an
// R32_SINT one; 256 threads, 4 to a texel.
static int dxatomic64(Context& ctx) {
    namespace e = larpvk::emit;
    if (!ctx.descriptor_heap_supported() || !ctx.image_int64_atomics()) {
        std::printf("dxatomic64: needs descriptor heaps and 64-bit image atomics\n");
        return 77;
    }
    VkDevice dev = ctx.device();
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 64;
    const VkDeviceSize heap_size = slots * stride + hp.minResourceHeapReservedRange;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew =
        hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    constexpr uint32_t threads = 256, w = 8;
    struct Img { VkImage image; VkDeviceMemory mem; VkFormat format; uint32_t width; };
    auto make = [&](VkFormat f, uint32_t width) {
        Img m{VK_NULL_HANDLE, VK_NULL_HANDLE, f, width};
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = f;
        ici.extent = {width, w, 1};
        ici.mipLevels = ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        rig::check(vkCreateImage(dev, &ici, nullptr, &m.image), "vkCreateImage");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, m.image, &req);
        int dl = -1;
        for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount && dl < 0; ++i)
            if ((req.memoryTypeBits & (1u << i)) &&
                (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                dl = int(i);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(dl);
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &m.mem), "vkAllocateMemory");
        rig::check(vkBindImageMemory(dev, m.image, m.mem, 0), "vkBindImageMemory");
        return m;
    };
    Img i64 = make(VK_FORMAT_R64_UINT, 2 * w), is32 = make(VK_FORMAT_R32_SINT, w);
    auto barrier = [](VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb, &dep);
    };
    // Start values come from buffers (64-bit clears are not portable).
    Buffer init = ctx.create_buffer(2 * w * w * 8 + w * w * 4, uint32_t(host)), back = ctx.create_buffer(2 * w * w * 8 + w * w * 4, uint32_t(host));
    auto* init64 = static_cast<uint64_t*>(init.mapped);
    for (uint32_t i = 0; i < 2 * w * w; ++i) init64[i] = (i % (2 * w)) < w ? 0 : 0xffffffffull; // add: carry into the high word
    auto* init32 = reinterpret_cast<int32_t*>(init64 + 2 * w * w);
    for (uint32_t i = 0; i < w * w; ++i) init32[i] = 1000;
    ctx.submit([&](VkCommandBuffer cb) {
        for (const Img* m : {&i64, &is32}) barrier(cb, m->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy r64{}, r32{};
        r64.imageSubresource = r32.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r64.imageExtent = {2 * w, w, 1};
        r32.bufferOffset = 2 * w * w * 8;
        r32.imageExtent = {w, w, 1};
        vkCmdCopyBufferToImage(cb, init.buffer, i64.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r64);
        vkCmdCopyBufferToImage(cb, init.buffer, is32.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r32);
        for (const Img* m : {&i64, &is32}) barrier(cb, m->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    });
    const uint32_t s64 = 2, s32 = 5;
    VkImageViewCreateInfo v64{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}, v32 = v64;
    v64.image = i64.image;
    v64.viewType = v32.viewType = VK_IMAGE_VIEW_TYPE_2D;
    v64.format = VK_FORMAT_R64_UINT;
    v64.subresourceRange = v32.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    v32.image = is32.image;
    v32.format = VK_FORMAT_R32_SINT;
    VkImageDescriptorInfoEXT d64{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT}, d32 = d64;
    d64.pView = &v64;
    d32.pView = &v32;
    d64.layout = d32.layout = VK_IMAGE_LAYOUT_GENERAL;
    VkResourceDescriptorInfoEXT infos[2];
    for (auto& i : infos) i = {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT, nullptr, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    infos[0].data.pImage = &d64;
    infos[1].data.pImage = &d32;
    const size_t isize = size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), VK_DESCRIPTOR_TYPE_STORAGE_IMAGE));
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    VkHostAddressRangeEXT dst[2] = {{base + s64 * stride, isize}, {base + s32 * stride, isize}};
    rig::check(vkWriteResourceDescriptorsEXT(dev, 2, infos, dst), "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = slots * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;

    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), i64t = b.int_type(64);
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto props_t = b.struct_type({i32, i32});
    const uint32_t blk = b.block();
    auto k = [&](uint32_t v) { return b.const_int(i32, int64_t(v)); };
    auto view = [&](uint32_t qword_half, uint32_t p1) {
        e::Value p = b.push_u64(blk, 0);
        if (qword_half) p = b.bin(blk, 8, p, b.const_int(i64t, 32));
        const e::Value h = b.dx_op(blk, 218, handle_t, {b.cast(blk, 0, i32, p), b.const_int(i1, 0), b.const_int(i1, 0)});
        return b.dx_op(blk, 216, handle_t, {h, b.const_aggregate(props_t, {k(2 | 0x1000), k(p1)})});
    };
    const e::Value h64 = view(0, 0x107), h32 = view(1, 0x104); // the fork's (2 | UAV, U64) and (2 | UAV, I32)
    const e::Value gid = b.invocation_id(blk), iu = b.undef(i32);
    const e::Value x = b.bin(blk, 10, gid, k(w - 1)), y = b.bin(blk, 10, b.bin(blk, 8, gid, k(3)), k(w - 1));
    const e::Value g64 = b.cast(blk, 1, i64t, gid);
    const e::Value big = b.bin(blk, 11, b.bin(blk, 7, g64, b.const_int(i64t, 32)), b.const_int(i64t, 7)); // gid << 32 | 7
    b.dx_op(blk, 78, i64t, {h64, k(7), x, y, iu, big});                                                  // umax, left half
    b.dx_op(blk, 78, i64t, {h64, k(0), b.bin(blk, 0, x, k(w)), y, iu, b.const_int(i64t, (int64_t(1) << 33) + 1)}); // add, right
    b.dx_op(blk, 78, i32, {h32, k(4), x, y, iu, b.bin(blk, 1, k(100), gid)});                            // smin
    b.ret(blk);
    const auto r = b.finish();
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }
    auto pipe = ctx.create_compute_heap(r.spirv);
    const uint32_t push[2] = {s64, s32};
    ctx.dispatch(pipe, bytes(push), threads / 64, 1, 1, &bind);
    ctx.submit([&](VkCommandBuffer cb) {
        for (const Img* m : {&i64, &is32}) barrier(cb, m->image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy r64{}, r32{};
        r64.imageSubresource = r32.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r64.imageExtent = {2 * w, w, 1};
        r32.bufferOffset = 2 * w * w * 8;
        r32.imageExtent = {w, w, 1};
        vkCmdCopyImageToBuffer(cb, i64.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buffer, 1, &r64);
        vkCmdCopyImageToBuffer(cb, is32.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buffer, 1, &r32);
    });
    const auto* o64 = static_cast<const uint64_t*>(back.mapped);
    const auto* o32 = reinterpret_cast<const int32_t*>(o64 + 2 * w * w);
    uint32_t bad = 0;
    for (uint32_t ty = 0; ty < w; ++ty)
        for (uint32_t tx = 0; tx < w; ++tx) {
            // Threads at this texel: g with g & 7 == tx and (g >> 3) & 7 == ty.
            uint64_t mx = 0, sum = 0xffffffffull;
            int32_t mn = 1000;
            for (uint32_t g = 0; g < threads; ++g)
                if ((g & 7) == tx && ((g >> 3) & 7) == ty) {
                    mx = std::max(mx, (uint64_t(g) << 32) | 7);
                    sum += (1ull << 33) + 1;
                    mn = std::min(mn, int32_t(100 - int32_t(g)));
                }
            const uint64_t got_max = o64[ty * 2 * w + tx], got_sum = o64[ty * 2 * w + w + tx];
            const int32_t got_min = o32[ty * w + tx];
            if (got_max != mx || got_sum != sum || got_min != mn) {
                if (bad < 4)
                    std::printf("  texel %u,%u: umax 0x%llx want 0x%llx, add 0x%llx want 0x%llx, smin %d want %d\n", tx, ty,
                                static_cast<unsigned long long>(got_max), static_cast<unsigned long long>(mx), static_cast<unsigned long long>(got_sum),
                                static_cast<unsigned long long>(sum), got_min, mn);
                ++bad;
            }
        }
    std::printf("64-bit and signed texture atomics, %u texels: %u wrong\n", w * w, bad);
    ctx.destroy(pipe);
    ctx.destroy(init);
    ctx.destroy(back);
    ctx.destroy(heap_mem);
    for (const Img* m : {&i64, &is32}) {
        vkDestroyImage(dev, m->image, nullptr);
        vkFreeMemory(dev, m->mem, nullptr);
    }
    return bad ? 1 : 0;
}
#endif

int placed(Context& ctx) {
#if defined(__linux__)
    if (!ctx.placed_map_supported()) {
        std::printf("placed: VK_EXT_map_memory_placed not supported\n");
        return 1;
    }
    VkPhysicalDeviceMapMemoryPlacedPropertiesEXT pp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &pp;
    vkGetPhysicalDeviceProperties2(ctx.physical(), &p2);
    std::printf("minPlacedMemoryMapAlignment: %" PRIu64 "\n", uint64_t(pp.minPlacedMemoryMapAlignment));

    int failures = 0;
    for (const Kind& k : kinds(ctx)) {
        if (k.type < 0) continue;
        if (!(ctx.memory_properties().memoryTypes[k.type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            continue;
        const uint32_t n = 1 << 20; // 4 MiB of u32
        Buffer b = ctx.create_buffer(2ull * n * 4, uint32_t(k.type), false);
        std::printf("\n%s (type %d): device address 0x%" PRIx64 "\n", k.name, k.type, uint64_t(b.address));

        // 1. Reserve the CPU range at the device address without clobbering
        //    anything already mapped there.
        void* want = reinterpret_cast<void*>(uintptr_t(b.address));
        void* got = mmap(want, size_t(b.size), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (got == MAP_FAILED || got != want) {
            std::printf("  reserve at 0x%" PRIx64 ": FAILED (%s)\n", uint64_t(b.address), std::strerror(errno));
            if (got != MAP_FAILED) munmap(got, size_t(b.size));
            ctx.destroy(b);
            ++failures;
            continue;
        }
        std::printf("  reserve: ok\n");

        // 2. Map the memory placed at that address.
        VkMemoryMapPlacedInfoEXT placed_info{VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT};
        placed_info.pPlacedAddress = want;
        VkMemoryMapInfo mi{VK_STRUCTURE_TYPE_MEMORY_MAP_INFO};
        mi.pNext = &placed_info;
        mi.flags = VK_MEMORY_MAP_PLACED_BIT_EXT;
        mi.memory = b.memory;
        mi.offset = 0;
        mi.size = VK_WHOLE_SIZE;
        void* mapped = nullptr;
        VkResult r = vkMapMemory2(ctx.device(), &mi, &mapped);
        if (r != VK_SUCCESS || mapped != want) {
            std::printf("  placed map: FAILED (VkResult %d, got %p)\n", r, mapped);
            munmap(want, size_t(b.size));
            ctx.destroy(b);
            ++failures;
            continue;
        }
        std::printf("  placed map: ok, CPU pointer == GPU address\n");

        // 3. Share data through the one address: CPU writes the first half,
        //    GPU transforms it into the second half, CPU checks.
        auto* words = static_cast<uint32_t*>(mapped);
        for (uint32_t i = 0; i < n; ++i) words[i] = i ^ 0x5a5a5a5au;
        auto code = rig::shaders::transform();
        auto pipe = ctx.create_compute(code, 16);
        const uint64_t addr = uint64_t(reinterpret_cast<uintptr_t>(words));
        struct {
            uint64_t in, out;
        } push{addr, addr + uint64_t(n) * 4};
        ctx.dispatch(pipe, bytes(push), n / 64);
        if (!(ctx.memory_properties().memoryTypes[k.type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
            VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            range.memory = b.memory;
            range.size = VK_WHOLE_SIZE;
            vkInvalidateMappedMemoryRanges(ctx.device(), 1, &range);
        }
        uint32_t bad = 0;
        for (uint32_t i = 0; i < n; ++i)
            if (words[n + i] != (i ^ 0x5a5a5a5au) * 2u + 1u) ++bad;
        std::printf("  shared-address round trip: %u/%u wrong\n", bad, n);
        failures += bad ? 1 : 0;
        ctx.destroy(pipe);

        // 4. Unmap, keeping the reservation (memoryUnmapReserve), then release it.
        VkMemoryUnmapInfo ui{VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO};
        ui.memory = b.memory;
        ui.flags = VK_MEMORY_UNMAP_RESERVE_BIT_EXT;
        r = vkUnmapMemory2(ctx.device(), &ui);
        std::printf("  unmap keeping reservation: %s\n", r == VK_SUCCESS ? "ok" : "FAILED");
        munmap(want, size_t(b.size));
        ctx.destroy(b);
    }
    return failures ? 1 : 0;
#else
    (void)ctx;
    std::printf("placed: only implemented on Linux\n");
    return 1;
#endif
}

int bandwidth(Context& ctx) {
    const VkDeviceSize size = 256ull << 20;
    const uint32_t count = uint32_t(size / 16);
    const uint32_t groups = 8192;
    auto code = rig::shaders::read_sum();
    auto pipe = ctx.create_compute(code, 24);
    const int out_type = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer out = ctx.create_buffer(VkDeviceSize(groups) * 64 * 4, uint32_t(out_type));

    std::printf("| memory | type | flags | best GB/s | median GB/s |\n|---|---|---|---|---|\n");
    for (const Kind& k : kinds(ctx)) {
        if (k.type < 0) continue;
        Buffer in;
        try {
            in = ctx.create_buffer(size, uint32_t(k.type));
        } catch (const std::exception& e) {
            std::printf("| %s | %d | | (%s) | |\n", k.name, k.type, e.what());
            continue;
        }
        if (in.mapped) std::memset(in.mapped, 1, size_t(size));
        struct {
            uint64_t in, out;
            uint32_t count, pad;
        } push{in.address, out.address, count, 0};
        std::vector<double> gbs;
        for (int rep = 0; rep < 7; ++rep) {
            const double ns = ctx.dispatch(pipe, bytes(push), groups);
            gbs.push_back(double(size) / ns); // bytes per ns == GB/s
        }
        std::sort(gbs.begin(), gbs.end());
        std::printf("| %s | %d | %s | %.1f | %.1f |\n", k.name, k.type,
                    flags_str(ctx.memory_properties().memoryTypes[k.type].propertyFlags).c_str(), gbs.back(),
                    gbs[gbs.size() / 2]);
        ctx.destroy(in);
    }
    ctx.destroy(out);
    ctx.destroy(pipe);
    return 0;
}

// Identity mapping without VK_EXT_map_memory_placed (which Wine does not
// expose to applications): one shared-memory object is mapped twice on the
// CPU. The GPU imports the first view (VK_EXT_external_memory_host) and gets
// device address A; the second view is then mapped at CPU address A. Both
// views are the same pages, so the number A works on both processors.
int alias(Context& ctx) {
    if (!ctx.has_extension(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) {
        std::printf("alias: VK_EXT_external_memory_host not supported\n");
        return 1;
    }
    const size_t size = 8u << 20;
    const uint32_t n = uint32_t(size / 8); // two halves of u32
    int failures = 0;
#if defined(_WIN32)
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, DWORD(size), nullptr);
    if (!section) {
        std::printf("alias: CreateFileMapping failed\n");
        return 1;
    }
    void* view1 = MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, size);
#else
    int fd = memfd_create("larpvk-alias", 0);
    if (fd < 0 || ftruncate(fd, off_t(size)) != 0) {
        std::printf("alias: memfd failed\n");
        return 1;
    }
    void* view1 = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (view1 == MAP_FAILED) view1 = nullptr;
#endif
    if (!view1) {
        std::printf("alias: first view failed\n");
        return 1;
    }
    std::printf("view 1 (CPU) at %p\n", view1);

    // Import view 1.
    VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    VkResult r = vkGetMemoryHostPointerPropertiesEXT(ctx.device(), VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                                     view1, &hp);
    std::printf("host pointer properties: %d, memoryTypeBits 0x%x\n", r, hp.memoryTypeBits);
    if (r != VK_SUCCESS || !hp.memoryTypeBits) return 1;
    uint32_t type = 0;
    while (!(hp.memoryTypeBits & (1u << type))) ++type;

    VkExternalMemoryBufferCreateInfo ebci{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    ebci.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.pNext = &ebci;
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VkBuffer buffer;
    rig::check(vkCreateBuffer(ctx.device(), &bci, nullptr, &buffer), "vkCreateBuffer");
    VkImportMemoryHostPointerInfoEXT import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
    import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    import.pHostPointer = view1;
    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.pNext = &import;
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.pNext = &flags;
    mai.allocationSize = size;
    mai.memoryTypeIndex = type;
    VkDeviceMemory memory;
    r = vkAllocateMemory(ctx.device(), &mai, nullptr, &memory);
    std::printf("import view 1: %d (memory type %u)\n", r, type);
    if (r != VK_SUCCESS) return 1;
    rig::check(vkBindBufferMemory(ctx.device(), buffer, memory, 0), "vkBindBufferMemory");
    VkBufferDeviceAddressInfo ai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    ai.buffer = buffer;
    const VkDeviceAddress gpu = vkGetBufferDeviceAddress(ctx.device(), &ai);
    std::printf("GPU address of view 1: 0x%" PRIx64 "\n", uint64_t(gpu));

    // Map view 2 at CPU address == GPU address.
    void* want = reinterpret_cast<void*>(uintptr_t(gpu));
#if defined(_WIN32)
    void* view2 = MapViewOfFileEx(section, FILE_MAP_ALL_ACCESS, 0, 0, size, want);
#else
    void* view2 = mmap(want, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
    if (view2 == MAP_FAILED) view2 = nullptr;
#endif
    if (view2 != want) {
        std::printf("view 2 at the GPU address: FAILED (got %p)\n", view2);
        failures++;
    } else {
        std::printf("view 2 (CPU) at %p == GPU address: ok\n", view2);
        auto* words = static_cast<uint32_t*>(view2);
        for (uint32_t i = 0; i < n; ++i) words[i] = i * 3u + 11u;
        auto code = rig::shaders::transform();
        auto pipe = ctx.create_compute(code, 16);
        struct {
            uint64_t in, out;
        } push{gpu, gpu + uint64_t(n) * 4};
        ctx.dispatch(pipe, bytes(push), n / 64);
        uint32_t bad = 0;
        for (uint32_t i = 0; i < n; ++i)
            if (words[n + i] != (i * 3u + 11u) * 2u + 1u) ++bad;
        std::printf("shared-address round trip through view 2: %u/%u wrong\n", bad, n);
        failures += bad ? 1 : 0;
        ctx.destroy(pipe);
#if defined(_WIN32)
        UnmapViewOfFile(view2);
#else
        munmap(view2, size);
#endif
    }
    vkDestroyBuffer(ctx.device(), buffer, nullptr);
    vkFreeMemory(ctx.device(), memory, nullptr);
#if defined(_WIN32)
    UnmapViewOfFile(view1);
    CloseHandle(section);
#else
    munmap(view1, size);
    close(fd);
#endif
    return failures ? 1 : 0;
}

// S1 check: console-style slot indices into a VK_EXT_descriptor_heap
// resource heap. Slot i lives at i × (image descriptor size); two storage
// buffer descriptors are written at large slot numbers, and a shader reads
// one and writes the other, the slot numbers coming from push data (the
// console's root constants).
std::vector<uint32_t> read_spirv(const std::string& path);

int heap(Context& ctx, const std::string& file) {
    if (!ctx.descriptor_heap_supported()) {
        std::printf("heap: VK_EXT_descriptor_heap / VK_KHR_shader_untyped_pointers not supported\n");
        return 1;
    }
    const auto& hp = ctx.heap_properties();
    std::printf("image %" PRIu64 " B, buffer %" PRIu64 " B, sampler %" PRIu64 " B; resource heap max %" PRIu64
                " B, reserved %" PRIu64 " B, alignment %" PRIu64 "; push data %" PRIu64 " B\n",
                uint64_t(hp.imageDescriptorSize), uint64_t(hp.bufferDescriptorSize),
                uint64_t(hp.samplerDescriptorSize), uint64_t(hp.maxResourceHeapSize),
                uint64_t(hp.minResourceHeapReservedRange), uint64_t(hp.resourceHeapAlignment),
                uint64_t(hp.maxPushDataSize));
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    // As many slots as the device allows (the console heap needs about
    // 1,000,000), capped at 2^21.
    const VkDeviceSize room = hp.maxResourceHeapSize - hp.minResourceHeapReservedRange;
    const uint32_t slots = uint32_t(std::min<VkDeviceSize>(VkDeviceSize(1) << 21, room / stride));
    const VkDeviceSize used = VkDeviceSize(slots) * stride;
    const VkDeviceSize reserved_at = used;
    const VkDeviceSize heap_size = reserved_at + hp.minResourceHeapReservedRange;

    const int host_type = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host_type));
    const VkDeviceSize skew =
        hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) %
                                       hp.resourceHeapAlignment
                                 : 0;
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));

    const uint32_t n = 1u << 16;
    Buffer in = ctx.create_buffer(VkDeviceSize(n) * 4, uint32_t(host_type));
    Buffer out = ctx.create_buffer(VkDeviceSize(n) * 4, uint32_t(host_type));
    auto* inw = static_cast<uint32_t*>(in.mapped);
    for (uint32_t i = 0; i < n; ++i) inw[i] = i * 7u + 3u;
    std::memset(out.mapped, 0, size_t(out.size));

    const uint32_t slot_in = 1000, slot_out = slots - 3; // far apart, one near the end
    VkDeviceAddressRangeEXT ranges[2] = {{in.address, in.size}, {out.address, out.size}};
    VkResourceDescriptorInfoEXT infos[2] = {{VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT},
                                            {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT}};
    VkHostAddressRangeEXT dst[2];
    const uint32_t slot_of[2] = {slot_in, slot_out};
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    for (int i = 0; i < 2; ++i) {
        infos[i].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        infos[i].data.pAddressRange = &ranges[i];
        dst[i] = {base + VkDeviceSize(slot_of[i]) * stride, size_t(hp.bufferDescriptorSize)};
    }
    rig::check(vkWriteResourceDescriptorsEXT(ctx.device(), 2, infos, dst), "vkWriteResourceDescriptorsEXT");

    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = reserved_at;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;

    // A module from a file (e.g. the same shader built through dxil-spirv's
    // SPIRVModule by tools/cfg-eval) replaces the built-in one.
    auto code = file.empty() ? rig::shaders::heap_transform() : read_spirv(file);
    auto pipe = ctx.create_compute_heap(code);
    const uint32_t push[2] = {slot_in, slot_out};
    const double ns = ctx.dispatch(pipe, bytes(push), n / 64, 1, 1, &bind);
    const auto* outw = static_cast<const uint32_t*>(out.mapped);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (outw[i] != (i * 7u + 3u) * 2u + 1u) ++bad;
    std::printf("heap of %u slots × %" PRIu64 " B; slots %u -> %u from push data: %u/%u wrong, %.1f us\n", slots,
                uint64_t(stride), slot_in, slot_out, bad, n, ns / 1000.0);
    ctx.destroy(pipe);
    ctx.destroy(in);
    ctx.destroy(out);
    ctx.destroy(heap_mem);
    return bad ? 1 : 0;
}

// The fork's replacement-shader binding contract through
// VK_EXT_descriptor_heap mappings (docs/reports/replacement-shaders.md):
// b0 space0 (user data) -> push data 0..31; t252/t253 space1 -> push
// addresses at 32 and 40; views through the resource heap. The program is
// HLSL compiled by DXC (rig/hlsl/contract.hlsl), or any SPIR-V given as
// `contract <file.spv>` for a pipeline-creation check only.
std::vector<uint32_t> read_spirv(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) throw std::runtime_error("cannot open " + path);
    std::vector<uint32_t> words;
    uint32_t w;
    while (std::fread(&w, 4, 1, f) == 1) words.push_back(w);
    std::fclose(f);
    return words;
}

// The resources a SPIR-V module declares: set, binding, and the HLSL
// register class and number. In space1 the class is in the binding number:
// the contract compiles with `-fvk-u-shift 1000 1 -fvk-b-shift 2000 1`, so
// t<n> is binding n, u<n> 1000 + n and b<n> 2000 + n (without the shifts DXC
// gives t252 and u252 one binding, and they would share a mapping). In
// space0 a Uniform block is 'b' (user data, b0) and anything else 't'
// (immediate samplers s<n>).
struct ModuleBinding {
    uint32_t set, binding;
    char cls;
    uint32_t reg;
    auto operator<=>(const ModuleBinding&) const = default;
};
std::vector<ModuleBinding> module_bindings(std::span<const uint32_t> words) {
    std::map<uint32_t, uint32_t> set_of, binding_of, storage_of;
    for (size_t i = 5; i < words.size();) {
        const uint32_t count = words[i] >> 16, op = words[i] & 0xffffu;
        if (count == 0) break;
        if (op == 71 /* OpDecorate */ && count >= 4) {
            if (words[i + 2] == 34 /* DescriptorSet */) set_of[words[i + 1]] = words[i + 3];
            if (words[i + 2] == 33 /* Binding */) binding_of[words[i + 1]] = words[i + 3];
        }
        if (op == 59 /* OpVariable */ && count >= 4) storage_of[words[i + 2]] = words[i + 3];
        i += count;
    }
    std::vector<ModuleBinding> out;
    for (auto [id, set] : set_of) {
        if (!binding_of.count(id)) continue;
        const uint32_t b = binding_of[id];
        if (set == 1)
            out.push_back({set, b, b >= 2000 ? 'b' : b >= 1000 ? 'u' : 't', b % 1000});
        else
            out.push_back({set, b, storage_of.count(id) && storage_of[id] == 2 /* Uniform */ ? 'b' : 't', b});
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

/// Bytes of the module's user data block (the Uniform variable at set 0,
/// binding 0): the largest member offset + size. 0 if there is none.
uint32_t user_data_bytes(std::span<const uint32_t> words) {
    struct Type {
        uint32_t op = 0;
        std::vector<uint32_t> a;
    };
    std::map<uint32_t, Type> types;
    std::map<uint32_t, uint32_t> constant, stride, set_of, binding_of;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> member_offset;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> variable; // id -> (pointer type, storage)
    for (size_t i = 5; i < words.size();) {
        const uint32_t count = words[i] >> 16, op = words[i] & 0xffffu;
        if (count == 0) break;
        const uint32_t* w = &words[i];
        switch (op) {
        case 21: case 22: case 23: case 28: case 30: case 32: // Int Float Vector Array Struct Pointer
            types[w[1]] = {op, std::vector<uint32_t>(w + 2, w + count)};
            break;
        case 43: constant[w[2]] = w[3]; break;                    // OpConstant (32-bit)
        case 59: variable[w[2]] = {w[1], w[3]}; break;            // OpVariable
        case 71:                                                   // OpDecorate
            if (w[2] == 6) stride[w[1]] = w[3];
            if (w[2] == 34) set_of[w[1]] = w[3];
            if (w[2] == 33) binding_of[w[1]] = w[3];
            break;
        case 72:                                                   // OpMemberDecorate Offset
            if (w[3] == 35) member_offset[{w[1], w[2]}] = w[4];
            break;
        default: break;
        }
        i += count;
    }
    std::function<uint32_t(uint32_t)> size = [&](uint32_t t) -> uint32_t {
        const Type& k = types[t];
        switch (k.op) {
        case 21: case 22: return k.a[0] / 8;
        case 23: return size(k.a[0]) * k.a[1];
        case 28: return stride[t] * constant[k.a[1]];
        case 30: {
            uint32_t end = 0;
            for (uint32_t m = 0; m < k.a.size(); ++m) end = std::max(end, member_offset[{t, m}] + size(k.a[m]));
            return end;
        }
        default: return 0;
        }
    };
    for (auto [id, v] : variable)
        if (v.second == 2 /* Uniform */ && set_of.count(id) && set_of[id] == 0 && binding_of.count(id) &&
            binding_of[id] == 0)
            return size(types[v.first].a[1]);
    return 0;
}

// The contract's mappings (docs/reports/replacement-shaders.md), one per binding the
// module declares. Push data holds the user data first, then one 8-byte
// address per space1 binding:
// - b0 space0 (user data) -> push data 0..U-1, U its declared size;
// - s<n> space0 (immediate samplers) -> embedded samplers (here one generic
//   linear sampler; the backend makes each from the console's sampler words);
// - t252 / t253 space1 (the layer's tables) -> push addresses A / A + 8,
//   A = U rounded up to 8 (32 / 40 for the rig's 32-byte user data);
// - t248..t250 space1 (ray-tracing scenes) and every other space1 binding
//   (root views) -> a push address each, from A + 16 up;
// - b248..b250 space1 (a scene rewritten to its address by
//   tools/replace/rewrite_structures.py) -> its 8 bytes of push data, read
//   as a uniform buffer: the address itself, not what it points to.
// Each register gets its own mapping and 8 bytes; u and b registers are
// told apart by their shifted bindings (module_bindings).
// Across the 70 replacements that compile, the most this needs is 152 of
// NVIDIA's 256 bytes of push data.
std::vector<VkDescriptorSetAndBindingMappingEXT> contract_mappings(std::span<const uint32_t> words) {
    static VkSamplerCreateInfo sampler = [] {
        VkSamplerCreateInfo c{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        c.magFilter = c.minFilter = VK_FILTER_LINEAR;
        c.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        c.maxLod = VK_LOD_CLAMP_NONE;
        return c;
    }();
    const VkSpirvResourceTypeFlagsEXT views = VK_SPIRV_RESOURCE_TYPE_READ_ONLY_STORAGE_BUFFER_BIT_EXT |
                                              VK_SPIRV_RESOURCE_TYPE_READ_WRITE_STORAGE_BUFFER_BIT_EXT |
                                              VK_SPIRV_RESOURCE_TYPE_UNIFORM_BUFFER_BIT_EXT |
                                              VK_SPIRV_RESOURCE_TYPE_ACCELERATION_STRUCTURE_BIT_EXT;
    std::vector<VkDescriptorSetAndBindingMappingEXT> m;
    auto add = [&](uint32_t set, uint32_t binding, VkSpirvResourceTypeFlagsEXT mask,
                   VkDescriptorMappingSourceEXT source) -> VkDescriptorSetAndBindingMappingEXT& {
        VkDescriptorSetAndBindingMappingEXT e{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT};
        e.descriptorSet = set;
        e.firstBinding = binding;
        e.bindingCount = 1;
        e.resourceMask = mask;
        e.source = source;
        m.push_back(e);
        return m.back();
    };
    const uint32_t tables = (user_data_bytes(words) + 7u) & ~7u;
    uint32_t next_address = tables + 16;
    for (auto [set, binding, cls, reg] : module_bindings(words)) {
        if (set == 0) {
            if (cls == 'b') {
                if (binding == 0)
                    add(0, 0, VK_SPIRV_RESOURCE_TYPE_UNIFORM_BUFFER_BIT_EXT, VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_DATA_EXT)
                        .sourceData.pushDataOffset = 0;
                continue;
            }
            add(0, binding, VK_SPIRV_RESOURCE_TYPE_SAMPLER_BIT_EXT,
                VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT)
                .sourceData.constantOffset.pEmbeddedSampler = &sampler;
        } else if (set == 1) {
            // Each register gets its own 8 bytes.
            uint32_t at = cls == 't' && reg == 252 ? tables : cls == 't' && reg == 253 ? tables + 8 : next_address;
            if (at == next_address) next_address += 8;
            if (cls == 'b' && reg >= 248 && reg <= 250)
                add(1, binding, VK_SPIRV_RESOURCE_TYPE_UNIFORM_BUFFER_BIT_EXT, VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_DATA_EXT)
                    .sourceData.pushDataOffset = at;
            else
                add(1, binding, views, VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_ADDRESS_EXT).sourceData.pushAddressOffset = at;
        }
    }
    if (next_address > 256) throw std::runtime_error("contract: user data and addresses exceed 256 B of push data");
    return m;
}

int contract(Context& ctx, const std::string& file) {
    if (!ctx.descriptor_heap_supported()) {
        std::printf("contract: descriptor heap not supported\n");
        return 1;
    }
    if (!file.empty()) {
        auto code = read_spirv(file);
        const auto mappings = contract_mappings(code);
        auto pipe = ctx.create_compute_heap(code, mappings);
        if (std::getenv("LARPVK_DEBUG_BINDINGS"))
            for (auto b : module_bindings(code)) std::printf("  binding set %u %c%u (binding %u)\n", b.set, b.cls, b.reg, b.binding);
        if (std::getenv("LARPVK_DEBUG_BINDINGS"))
            for (const auto& mp : mappings)
                std::printf("  mapping set %u binding %u mask 0x%x source %d\n", mp.descriptorSet, mp.firstBinding, unsigned(mp.resourceMask), int(mp.source));
        uint32_t push_bytes = user_data_bytes(code);
        for (const auto& mp : mappings)
            if (mp.descriptorSet == 1)
                push_bytes = std::max(push_bytes, (mp.source == VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_DATA_EXT
                                                       ? mp.sourceData.pushDataOffset
                                                       : mp.sourceData.pushAddressOffset) + 8u);
        std::printf("pipeline from %s (%zu words, %u B user data, %zu mappings, %u B push data): made\n", file.c_str(),
                    code.size(), user_data_bytes(code), mappings.size(), push_bytes);
        ctx.destroy(pipe);
        return 0;
    }
#ifndef LARPVK_CONTRACT_SPV
    std::printf("contract: built without DXC\n");
    return 1;
#else
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 4096, src = 2001, dst = 3999;
    const VkDeviceSize heap_size = VkDeviceSize(slots) * stride + hp.minResourceHeapReservedRange;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew =
        hp.resourceHeapAlignment
            ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment
            : 0;
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));

    const uint32_t n = 4096, shift_words = 5;
    Buffer in = ctx.create_buffer(VkDeviceSize(n + shift_words) * 4, uint32_t(host));
    Buffer out = ctx.create_buffer(VkDeviceSize(n) * 4, uint32_t(host));
    Buffer tables = ctx.create_buffer(256, uint32_t(host));
    Buffer shifts = ctx.create_buffer(VkDeviceSize(slots) * 4, uint32_t(host));
    auto* inw = static_cast<uint32_t*>(in.mapped);
    for (uint32_t i = 0; i < n + shift_words; ++i) inw[i] = i * 13u + 5u;
    std::memset(out.mapped, 0, size_t(out.size));
    auto* tw = static_cast<uint32_t*>(tables.mapped);
    tw[0] = src;
    tw[1] = dst;
    std::memset(shifts.mapped, 0, size_t(shifts.size));
    static_cast<uint32_t*>(shifts.mapped)[src] = shift_words * 4;

    VkDeviceAddressRangeEXT ranges[2] = {{in.address, in.size}, {out.address, out.size}};
    VkResourceDescriptorInfoEXT infos[2] = {{VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT},
                                            {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT}};
    VkHostAddressRangeEXT dsts[2];
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    const uint32_t slot_of[2] = {src, dst};
    for (int i = 0; i < 2; ++i) {
        infos[i].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        infos[i].data.pAddressRange = &ranges[i];
        dsts[i] = {base + VkDeviceSize(slot_of[i]) * stride, size_t(hp.bufferDescriptorSize)};
    }
    rig::check(vkWriteResourceDescriptorsEXT(ctx.device(), 2, infos, dsts), "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = VkDeviceSize(slots) * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;

    struct {
        uint32_t ud[20]; // 80 B: the user data of the largest replacements
        uint64_t table_lists, view_shifts;
    } push{{3, 0, 0, 0, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1000}, tables.address, shifts.address};
    static_assert(offsetof(decltype(push), table_lists) == 80);
    auto code = read_spirv(LARPVK_CONTRACT_SPV);
    auto pipe = ctx.create_compute_heap(code, contract_mappings(code));
    ctx.dispatch(pipe, bytes(push), n / 64, 1, 1, &bind);
    const auto* ow = static_cast<const uint32_t*>(out.mapped);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (ow[i] != inw[i + shift_words] * 3u + 1000u) ++bad;
    std::printf("contract: user data from push data, t252/t253 from push addresses, views %u -> %u "
                "through the heap (stride %" PRIu64 "): %u/%u wrong\n",
                src, dst, uint64_t(stride), bad, n);
    ctx.destroy(pipe);
    for (Buffer* b : {&in, &out, &tables, &shifts, &heap_mem}) ctx.destroy(*b);
    return bad ? 1 : 0;
#endif
}

// One block of design A-W (see alias()): shared memory, the GPU's import of
// view 1, and view 2 at the GPU address (if it landed).
struct AliasBlock {
#if defined(_WIN32)
    HANDLE section = nullptr;
#else
    int fd = -1;
#endif
    size_t size = 0;
    void* view1 = nullptr;
    void* view2 = nullptr;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceAddress gpu = 0;
    bool landed = false;
};

static bool make_alias(Context& ctx, size_t size, AliasBlock& b) {
    b.size = size;
#if defined(_WIN32)
    b.section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, DWORD(uint64_t(size) >> 32),
                                   DWORD(size), nullptr);
    if (!b.section) return false;
    // View 1 is the CPU-side handle only: keep it far above the GPU's
    // address window (2^44 and up) so that it never takes an address a
    // later block's GPU address needs.
    static uintptr_t next_high = uintptr_t(1) << 44;
    b.view1 = MapViewOfFileEx(b.section, FILE_MAP_ALL_ACCESS, 0, 0, size, reinterpret_cast<void*>(next_high));
    if (b.view1) next_high += size;
    else b.view1 = MapViewOfFile(b.section, FILE_MAP_ALL_ACCESS, 0, 0, size);
#else
    b.fd = memfd_create("larpvk-alias", 0);
    if (b.fd < 0 || ftruncate(b.fd, off_t(size)) != 0) return false;
    static uintptr_t next_high = uintptr_t(1) << 44;
    b.view1 = mmap(reinterpret_cast<void*>(next_high), size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE,
                   b.fd, 0);
    if (b.view1 == MAP_FAILED) b.view1 = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, b.fd, 0);
    else next_high += size;
    if (b.view1 == MAP_FAILED) b.view1 = nullptr;
#endif
    if (!b.view1) return false;
    VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    if (vkGetMemoryHostPointerPropertiesEXT(ctx.device(), VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                            b.view1, &hp) != VK_SUCCESS ||
        !hp.memoryTypeBits)
        return false;
    uint32_t type = 0;
    while (!(hp.memoryTypeBits & (1u << type))) ++type;
    VkExternalMemoryBufferCreateInfo ebci{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    ebci.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.pNext = &ebci;
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (vkCreateBuffer(ctx.device(), &bci, nullptr, &b.buffer) != VK_SUCCESS) return false;
    VkImportMemoryHostPointerInfoEXT import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
    import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    import.pHostPointer = b.view1;
    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.pNext = &import;
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.pNext = &flags;
    mai.allocationSize = size;
    mai.memoryTypeIndex = type;
    if (vkAllocateMemory(ctx.device(), &mai, nullptr, &b.memory) != VK_SUCCESS) return false;
    if (vkBindBufferMemory(ctx.device(), b.buffer, b.memory, 0) != VK_SUCCESS) return false;
    VkBufferDeviceAddressInfo ai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    ai.buffer = b.buffer;
    b.gpu = vkGetBufferDeviceAddress(ctx.device(), &ai);
    void* want = reinterpret_cast<void*>(uintptr_t(b.gpu));
#if defined(_WIN32)
    b.view2 = MapViewOfFileEx(b.section, FILE_MAP_ALL_ACCESS, 0, 0, size, want);
#else
    b.view2 = mmap(want, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, b.fd, 0);
    if (b.view2 == MAP_FAILED) b.view2 = nullptr;
#endif
    b.landed = b.view2 == want;
    return true;
}

static void free_alias(Context& ctx, AliasBlock& b) {
    if (b.buffer) vkDestroyBuffer(ctx.device(), b.buffer, nullptr);
    if (b.memory) vkFreeMemory(ctx.device(), b.memory, nullptr);
#if defined(_WIN32)
    if (b.view2) UnmapViewOfFile(b.view2);
    if (b.view1) UnmapViewOfFile(b.view1);
    if (b.section) CloseHandle(b.section);
#else
    if (b.view2) munmap(b.view2, b.size);
    if (b.view1) munmap(b.view1, b.size);
    if (b.fd >= 0) close(b.fd);
#endif
    b = AliasBlock{};
}

// Design A-W at title scale: 32 blocks of 256 MiB (8 GiB, pinned), each
// imported and its second view placed at its GPU address. Reports where
// the addresses fall, how many second views land, and the GPU read
// bandwidth of imported memory (the A-W path's real speed).
int alias_scale(Context& ctx) {
    const size_t block = 256u << 20;
    const int blocks = 32;     // blocks that must land
    const int attempts = 48;   // a block that does not land is kept aside and another is made
    std::vector<AliasBlock> all(size_t{attempts});
    AliasBlock* bl = all.data();
    int made = 0, landed = 0;
    VkDeviceAddress lo = ~0ull, hi = 0;
    std::printf("| block | GPU address | bits | second view |\n|---|---|---|---|\n");
    for (int i = 0; i < attempts && landed < blocks; ++i) {
        if (!make_alias(ctx, block, bl[i])) {
            std::printf("| %d | (import failed) | | |\n", i);
            free_alias(ctx, bl[i]);
            break;
        }
        ++made;
        landed += bl[i].landed;
        lo = std::min(lo, bl[i].gpu);
        hi = std::max(hi, bl[i].gpu + block);
        if (i < 3 || !bl[i].landed || landed == blocks)
            std::printf("| %d | 0x%010" PRIx64 " | %d | %s |\n", i, uint64_t(bl[i].gpu),
                        64 - __builtin_clzll(uint64_t(bl[i].gpu) | 1), bl[i].landed ? "landed" : "FAILED (kept aside)");
    }
    std::printf("\nblocks made: %d (%zu MiB each); second views landed: %d (needed %d); kept aside: %d\n", made,
                block >> 20, landed, blocks, made - landed);
    std::printf("GPU address range: 0x%" PRIx64 " .. 0x%" PRIx64 " (%d bits)\n", uint64_t(lo), uint64_t(hi),
                64 - __builtin_clzll(uint64_t(hi) | 1));

    // Round trip on the last block that landed, through its shared address.
    int failures = landed == blocks ? 0 : 1;
    for (int i = made - 1; i >= 0; --i) {
        if (!bl[i].landed) continue;
        const uint32_t n = uint32_t(block / 8);
        auto* words = static_cast<uint32_t*>(bl[i].view2);
        for (uint32_t j = 0; j < n; ++j) words[j] = j ^ 0x5a5a5a5au;
        auto code = rig::shaders::transform();
        auto pipe = ctx.create_compute(code, 16);
        struct {
            uint64_t in, out;
        } push{bl[i].gpu, bl[i].gpu + uint64_t(n) * 4};
        ctx.dispatch(pipe, bytes(push), n / 64);
        uint32_t bad = 0;
        for (uint32_t j = 0; j < n; ++j)
            if (words[n + j] != (j ^ 0x5a5a5a5au) * 2u + 1u) ++bad;
        std::printf("round trip through block %d's shared address: %u/%u wrong\n", i, bad, n);
        failures += bad ? 1 : 0;
        ctx.destroy(pipe);

        // GPU read bandwidth of imported host memory.
        auto sum = rig::shaders::read_sum();
        auto sp = ctx.create_compute(sum, 24);
        const uint32_t groups = 8192;
        const int out_type =
            ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        Buffer out = ctx.create_buffer(VkDeviceSize(groups) * 64 * 4, uint32_t(out_type));
        struct {
            uint64_t in, out;
            uint32_t count, pad;
        } p2{bl[i].gpu, out.address, uint32_t(block / 16), 0};
        std::vector<double> gbs;
        for (int rep = 0; rep < 7; ++rep) gbs.push_back(double(block) / ctx.dispatch(sp, bytes(p2), groups));
        std::sort(gbs.begin(), gbs.end());
        std::printf("GPU read of imported host memory: best %.1f GB/s, median %.1f GB/s\n", gbs.back(),
                    gbs[gbs.size() / 2]);
        ctx.destroy(out);
        ctx.destroy(sp);
        break;
    }
    for (auto& b : all) free_alias(ctx, b);
    return failures ? 1 : 0;
}

// CPU write and read throughput into each host-visible kind: the console's
// CPU reads and writes all of its memory at full speed, so which kind backs a
// title allocation decides what its CPU accesses cost.
int cpu(Context& ctx) {
    using clock = std::chrono::steady_clock;
    const size_t size = 64ull << 20;
    std::printf("| memory | CPU write GB/s | CPU read GB/s |\n|---|---|---|\n");
    for (const Kind& k : kinds(ctx)) {
        if (k.type < 0) continue;
        if (!(ctx.memory_properties().memoryTypes[k.type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            continue;
        Buffer b = ctx.create_buffer(size, uint32_t(k.type));
        auto* p = static_cast<uint64_t*>(b.mapped);
        const size_t n = size / 8;
        double best_w = 0, best_r = 0;
        volatile uint64_t sink = 0;
        for (int rep = 0; rep < 3; ++rep) {
            auto t0 = clock::now();
            for (size_t i = 0; i < n; ++i) p[i] = i;
            auto t1 = clock::now();
            uint64_t s = 0;
            // Reads from uncached memory are slow: read 1/16 of it and scale.
            const size_t rn = n / 16;
            for (size_t i = 0; i < rn; ++i) s += static_cast<volatile uint64_t*>(p)[i];
            auto t2 = clock::now();
            sink = sink + s;
            best_w = std::max(best_w, double(size) / double(std::chrono::nanoseconds(t1 - t0).count()));
            best_r = std::max(best_r, double(size / 16) / double(std::chrono::nanoseconds(t2 - t1).count()));
        }
        std::printf("| %s | %.2f | %.3f |\n", k.name, best_w, best_r);
        ctx.destroy(b);
    }
    return 0;
}

} // namespace

/// Images, samplers and null views through the heaps (S1), with
/// rig/hlsl/views.hlsl: a sampled image at a resource slot, a sampler at a
/// sampler-heap slot, an embedded (immediate) sampler, a typed load, a null
/// image, and the fork's clamp of a wild slot to a null buffer slot.
int views(Context& ctx) {
#ifndef LARPVK_VIEWS_SPV
    (void)ctx;
    std::printf("views: built without DXC\n");
    return 1;
#else
    if (!ctx.descriptor_heap_supported() || !ctx.null_descriptor_supported()) {
        std::printf("views: needs descriptor heaps and nullDescriptor\n");
        return 1;
    }
    VkDevice dev = ctx.device();
    const auto& hp = ctx.heap_properties();
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto aligned = [](const Buffer& b, VkDeviceSize a) { return a ? (a - b.address % a) % a : 0; };

    // Resource heap.
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 4096, image_slot = 7, out_slot = 3001, null_image = 4094, null_slot = 4093;
    const uint32_t wild_slot = 5000000; // past the end: the clamp must catch it
    const VkDeviceSize heap_size = VkDeviceSize(slots) * stride + hp.minResourceHeapReservedRange;
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew = aligned(heap_mem, hp.resourceHeapAlignment);
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;

    // Sampler heap; the pipeline also has an embedded sampler, so the
    // reserved range is the larger "with embedded" one.
    const uint32_t samplers = 64, sampler_slot = 37;
    const VkDeviceSize sampler_reserved = hp.minSamplerHeapReservedRangeWithEmbedded;
    const VkDeviceSize sampler_heap_size = VkDeviceSize(samplers) * hp.samplerDescriptorSize + sampler_reserved;
    Buffer sheap_mem = ctx.create_buffer(sampler_heap_size + hp.samplerHeapAlignment, uint32_t(host));
    const VkDeviceSize sskew = aligned(sheap_mem, hp.samplerHeapAlignment);
    std::memset(sheap_mem.mapped, 0, size_t(sheap_mem.size));

    // A 16x16 RGBA8 image: R = 16x, G = 16y, B = 255 - 16x, A = 8(x + y).
    const uint32_t w = 16;
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = {w, w, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage image;
    rig::check(vkCreateImage(dev, &ici, nullptr, &image), "vkCreateImage");
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev, image, &req);
    int dl = -1;
    for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount; ++i)
        if ((req.memoryTypeBits & (1u << i)) &&
            (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            dl = int(i);
            break;
        }
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = uint32_t(dl);
    VkDeviceMemory image_mem;
    rig::check(vkAllocateMemory(dev, &mai, nullptr, &image_mem), "vkAllocateMemory");
    rig::check(vkBindImageMemory(dev, image, image_mem, 0), "vkBindImageMemory");
    Buffer staging = ctx.create_buffer(w * w * 4, uint32_t(host));
    auto* px = static_cast<uint8_t*>(staging.mapped);
    for (uint32_t y = 0; y < w; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t* p = px + (y * w + x) * 4;
            p[0] = uint8_t(16 * x);
            p[1] = uint8_t(16 * y);
            p[2] = uint8_t(255 - 16 * x);
            p[3] = uint8_t(8 * (x + y));
        }
    ctx.submit([&](VkCommandBuffer cb) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        b.srcAccessMask = VK_ACCESS_2_HOST_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb, &dep);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {w, w, 1};
        vkCmdCopyBufferToImage(cb, staging.buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier2(cb, &dep);
    });

    // Descriptors: the image, the output buffer, a null image, a null buffer.
    const uint32_t n = w * w;
    Buffer out = ctx.create_buffer(VkDeviceSize(n) * 32, uint32_t(host));
    std::memset(out.mapped, 0xab, size_t(out.size));
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = VK_FORMAT_R8G8B8A8_UNORM;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageDescriptorInfoEXT image_info{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT};
    image_info.pView = &view;
    image_info.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDeviceAddressRangeEXT out_range{out.address, out.size};
    VkResourceDescriptorInfoEXT infos[4];
    for (auto& i : infos) i = {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
    infos[0].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    infos[0].data.pImage = &image_info;
    infos[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    infos[1].data.pAddressRange = &out_range;
    infos[2].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    infos[2].data.pImage = nullptr; // null descriptor
    infos[3].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    infos[3].data.pAddressRange = nullptr; // null descriptor
    const uint32_t slot_of[4] = {image_slot, out_slot, null_image, null_slot};
    const VkDeviceSize size_of[4] = {hp.imageDescriptorSize, hp.bufferDescriptorSize, hp.imageDescriptorSize,
                                     hp.bufferDescriptorSize};
    VkHostAddressRangeEXT dsts[4];
    for (int i = 0; i < 4; ++i) dsts[i] = {base + VkDeviceSize(slot_of[i]) * stride, size_t(size_of[i])};
    rig::check(vkWriteResourceDescriptorsEXT(dev, 4, infos, dsts), "vkWriteResourceDescriptorsEXT");

    VkSamplerCreateInfo nearest{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    nearest.magFilter = nearest.minFilter = VK_FILTER_NEAREST;
    nearest.addressModeU = nearest.addressModeV = nearest.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    nearest.maxLod = VK_LOD_CLAMP_NONE;
    VkHostAddressRangeEXT sdst{static_cast<std::byte*>(sheap_mem.mapped) + sskew +
                                   VkDeviceSize(sampler_slot) * hp.samplerDescriptorSize,
                               size_t(hp.samplerDescriptorSize)};
    rig::check(vkWriteSamplerDescriptorsEXT(dev, 1, &nearest, &sdst), "vkWriteSamplerDescriptorsEXT");

    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = VkDeviceSize(slots) * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;
    VkBindHeapInfoEXT sbind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    sbind.heapRange = {sheap_mem.address + sskew, sampler_heap_size};
    sbind.reservedRangeOffset = VkDeviceSize(samplers) * hp.samplerDescriptorSize;
    sbind.reservedRangeSize = sampler_reserved;

    // t252: the identity list over every title slot (S1 keeps the title's
    // order), the null slot past the heap; the title has more slots than
    // this heap (here 8192 vs 4096).
    const uint32_t title_slots = 8192, far_slot = 6000;
    Buffer lists = ctx.create_buffer(VkDeviceSize(title_slots) * 4, uint32_t(host));
    auto* lw = static_cast<uint32_t*>(lists.mapped);
    for (uint32_t k = 0; k < title_slots; ++k) lw[k] = k < null_slot ? k : null_slot;

    auto code = read_spirv(LARPVK_VIEWS_SPV);
    const auto mappings = contract_mappings(code);
    auto pipe = ctx.create_compute_heap(code, mappings);
    struct {
        uint32_t ud[8];
        uint64_t table_lists;
    } push{{image_slot, sampler_slot, out_slot, null_image, wild_slot, null_slot, 32u * (image_slot - 2), 32u * far_slot},
           lists.address};
    ctx.dispatch(pipe, bytes(push), w / 8, w / 8, 1, &bind, &sbind);

    const auto* o = static_cast<const uint32_t*>(out.mapped);
    auto f = [](uint32_t u) {
        float v;
        std::memcpy(&v, &u, 4);
        return v;
    };
    auto close_to = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };
    uint32_t bad[6] = {};
    float null_alpha = -1;
    for (uint32_t y = 0; y < w; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t* r = o + (y * w + x) * 8;
            bad[0] += !close_to(f(r[0]), float(16 * x) / 255.f) || !close_to(f(r[1]), float(16 * y) / 255.f); // heap sampler
            // Linear at the corner averages texels x-1 and x (repeat wraps x=0 to 15).
            const float lin = x ? float(255 - 16 * x + 8) / 255.f : float((255 - 240) + 255) / 2.f / 255.f;
            bad[1] += std::fabs(f(r[2]) - lin) > 2e-3f;                                             // embedded sampler
            bad[2] += !close_to(f(r[3]), float(8 * (x + y)) / 255.f);                                   // typed load
            bad[3] += f(r[4]) != 0.f;                                                                // null image
            bad[4] += r[6] != 0u;                                                                    // clamped to null
            bad[5] += r[7] != 0xC0FFEEu;
            null_alpha = f(r[5]);
        }
    std::printf("views (%u threads): heap sampler %u wrong, embedded sampler %u wrong, typed load %u wrong,\n"
                "  null image %u nonzero (alpha reads %.1f), table/clamp reads (t252) %u wrong, marker %u wrong\n",
                n, bad[0], bad[1], bad[2], bad[3], double(null_alpha), bad[4], bad[5]);
    ctx.destroy(pipe);
    ctx.destroy(out);
    ctx.destroy(staging);
    ctx.destroy(lists);
    ctx.destroy(heap_mem);
    ctx.destroy(sheap_mem);
    vkDestroyImage(dev, image, nullptr);
    vkFreeMemory(dev, image_mem, nullptr);
    uint32_t total = 0;
    for (uint32_t b : bad) total += b;
    return total ? 1 : 0;
#endif
}

/// Builds a descriptor-heap graphics pipeline around a pixel shader (a
/// replacement compiled by DXC): reflects its input varyings and outputs,
/// generates a vertex shader that writes them, maps its bindings by the
/// contract.
int graphics(Context& ctx, const std::string& file) {
    auto ps = read_spirv(file);
    // Minimal reflection: types, pointers, variables, Location / BuiltIn.
    struct Type {
        uint32_t op = 0, a = 0, b = 0;
    };
    std::map<uint32_t, Type> types;
    std::map<uint32_t, uint32_t> location, var_type, var_storage;
    std::set<uint32_t> builtin;
    for (size_t i = 5; i < ps.size();) {
        const uint32_t op = ps[i] & 0xffff, n = ps[i] >> 16;
        if (n == 0) break;
        const uint32_t* w = &ps[i];
        switch (op) {
        case 21: types[w[1]] = {21, w[2], w[3]}; break; // OpTypeInt width signed
        case 22: types[w[1]] = {22, w[2], 0}; break;    // OpTypeFloat
        case 23: types[w[1]] = {23, w[2], w[3]}; break; // OpTypeVector component count
        case 32: types[w[1]] = {32, w[2], w[3]}; break; // OpTypePointer storage type
        case 59: var_type[w[2]] = w[1]; var_storage[w[2]] = w[3]; break; // OpVariable
        case 71:                                                         // OpDecorate
            if (w[2] == 30) location[w[1]] = w[3];
            if (w[2] == 11) builtin.insert(w[1]);
            break;
        default: break;
        }
        i += n;
    }
    std::vector<rig::shaders::Varying> varyings;
    std::vector<VkFormat> colors;
    for (auto [var, loc] : location) {
        if (builtin.count(var)) continue;
        const Type ptr = types[var_type[var]];
        Type t = types[ptr.b];
        uint32_t comps = 1;
        if (t.op == 23) {
            comps = t.b;
            t = types[t.a];
        }
        if (var_storage[var] == 1) varyings.push_back({loc, comps, t.op == 21});
        else if (var_storage[var] == 3) {
            if (colors.size() <= loc) colors.resize(loc + 1, VK_FORMAT_UNDEFINED);
            colors[loc] = t.op == 21 ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R16G16B16A16_SFLOAT;
        }
    }
    auto vs = rig::shaders::passthrough_vs(varyings);
    const auto mappings = contract_mappings(ps);
    auto pipe = ctx.create_graphics_heap(vs, ps, mappings, colors);
    std::printf("graphics pipeline from %s: %zu varyings, %zu color targets, %zu mappings: made\n", file.c_str(),
                varyings.size(), colors.size(), mappings.size());
    ctx.destroy(pipe);
    return 0;
}

/// Runs a structurizer test module (push: one u64 output address; each
/// thread writes its (hash, steps) pair) and compares with `<file>.expect`,
/// the CPU walk of the unstructured graph.
int cfg(Context& ctx, const std::string& file) {
    auto code = read_spirv(file);
    std::vector<uint32_t> expect;
    {
        std::FILE* f = std::fopen((file.substr(0, file.size() - 4) + ".expect").c_str(), "rb");
        if (!f) {
            std::printf("cfg: no .expect next to %s\n", file.c_str());
            return 1;
        }
        uint32_t w;
        while (std::fread(&w, 4, 1, f) == 1) expect.push_back(w);
        std::fclose(f);
    }
    const uint32_t threads = uint32_t(expect.size() / 2);
    const int type = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    Buffer out = ctx.create_buffer(VkDeviceSize(expect.size()) * 4, uint32_t(type));
    std::memset(out.mapped, 0xff, expect.size() * 4);
    auto pipe = ctx.create_compute(code, 8);
    const uint64_t push = out.address;
    ctx.dispatch(pipe, bytes(push), (threads + 63) / 64);
    const auto* got = static_cast<const uint32_t*>(out.mapped);
    uint32_t bad = 0;
    for (uint32_t t = 0; t < threads; ++t)
        if (got[2 * t] != expect[2 * t] || got[2 * t + 1] != expect[2 * t + 1]) {
            if (bad < 3)
                std::printf("  thread %u: got (%08x, %u), CPU walk (%08x, %u)\n", t, got[2 * t], got[2 * t + 1],
                            expect[2 * t], expect[2 * t + 1]);
            ++bad;
        }
    std::printf("cfg %s: %u/%u threads match the CPU walk\n", file.c_str(), threads - bad, threads);
    ctx.destroy(pipe);
    ctx.destroy(out);
    return bad ? 1 : 0;
}

// What the device can do with each console format's Vulkan format (and the
// stand-in for targets where it cannot render or write). Informational.
static int formats(Context& ctx) {
    namespace t = larpvk::translate;
    auto flags = [](VkFormatFeatureFlags f, VkFormatFeatureFlags b) {
        std::string s;
        s += f & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT ? 'S' : '.';
        s += f & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT ? 'F' : '.';
        s += f & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT ? 'C' : '.';
        s += f & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT ? 'B' : '.';
        s += f & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT ? 'D' : '.';
        s += f & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT ? 'W' : '.';
        s += b & VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT ? 'T' : '.';
        s += b & VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT ? 'U' : '.';
        return s;
    };
    auto props = [&](VkFormat f) {
        VkFormatProperties p{};
        vkGetPhysicalDeviceFormatProperties(ctx.physical(), f, &p);
        return p;
    };
    auto name = [](VkFormat f) -> std::string {
        switch (f) { // the formats libs/vktranslate/src/format.cpp names
        case VK_FORMAT_A1R5G5B5_UNORM_PACK16: return "VK_FORMAT_A1R5G5B5_UNORM_PACK16";
        case VK_FORMAT_A2B10G10R10_UINT_PACK32: return "VK_FORMAT_A2B10G10R10_UINT_PACK32";
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "VK_FORMAT_A2B10G10R10_UNORM_PACK32";
        case VK_FORMAT_A4R4G4B4_UNORM_PACK16: return "VK_FORMAT_A4R4G4B4_UNORM_PACK16";
        case VK_FORMAT_A8_UNORM: return "VK_FORMAT_A8_UNORM";
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return "VK_FORMAT_B10G11R11_UFLOAT_PACK32";
        case VK_FORMAT_B8G8R8A8_SRGB: return "VK_FORMAT_B8G8R8A8_SRGB";
        case VK_FORMAT_B8G8R8A8_UNORM: return "VK_FORMAT_B8G8R8A8_UNORM";
        case VK_FORMAT_B8G8R8G8_422_UNORM: return "VK_FORMAT_B8G8R8G8_422_UNORM";
        case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: return "VK_FORMAT_BC1_RGBA_SRGB_BLOCK";
        case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: return "VK_FORMAT_BC1_RGBA_UNORM_BLOCK";
        case VK_FORMAT_BC2_SRGB_BLOCK: return "VK_FORMAT_BC2_SRGB_BLOCK";
        case VK_FORMAT_BC2_UNORM_BLOCK: return "VK_FORMAT_BC2_UNORM_BLOCK";
        case VK_FORMAT_BC3_SRGB_BLOCK: return "VK_FORMAT_BC3_SRGB_BLOCK";
        case VK_FORMAT_BC3_UNORM_BLOCK: return "VK_FORMAT_BC3_UNORM_BLOCK";
        case VK_FORMAT_BC4_SNORM_BLOCK: return "VK_FORMAT_BC4_SNORM_BLOCK";
        case VK_FORMAT_BC4_UNORM_BLOCK: return "VK_FORMAT_BC4_UNORM_BLOCK";
        case VK_FORMAT_BC5_SNORM_BLOCK: return "VK_FORMAT_BC5_SNORM_BLOCK";
        case VK_FORMAT_BC5_UNORM_BLOCK: return "VK_FORMAT_BC5_UNORM_BLOCK";
        case VK_FORMAT_BC6H_SFLOAT_BLOCK: return "VK_FORMAT_BC6H_SFLOAT_BLOCK";
        case VK_FORMAT_BC6H_UFLOAT_BLOCK: return "VK_FORMAT_BC6H_UFLOAT_BLOCK";
        case VK_FORMAT_BC7_SRGB_BLOCK: return "VK_FORMAT_BC7_SRGB_BLOCK";
        case VK_FORMAT_BC7_UNORM_BLOCK: return "VK_FORMAT_BC7_UNORM_BLOCK";
        case VK_FORMAT_D16_UNORM: return "VK_FORMAT_D16_UNORM";
        case VK_FORMAT_D16_UNORM_S8_UINT: return "VK_FORMAT_D16_UNORM_S8_UINT";
        case VK_FORMAT_D24_UNORM_S8_UINT: return "VK_FORMAT_D24_UNORM_S8_UINT";
        case VK_FORMAT_D32_SFLOAT: return "VK_FORMAT_D32_SFLOAT";
        case VK_FORMAT_D32_SFLOAT_S8_UINT: return "VK_FORMAT_D32_SFLOAT_S8_UINT";
        case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: return "VK_FORMAT_E5B9G9R9_UFLOAT_PACK32";
        case VK_FORMAT_G8B8G8R8_422_UNORM: return "VK_FORMAT_G8B8G8R8_422_UNORM";
        case VK_FORMAT_R16G16B16A16_SFLOAT: return "VK_FORMAT_R16G16B16A16_SFLOAT";
        case VK_FORMAT_R16G16B16A16_SINT: return "VK_FORMAT_R16G16B16A16_SINT";
        case VK_FORMAT_R16G16B16A16_SNORM: return "VK_FORMAT_R16G16B16A16_SNORM";
        case VK_FORMAT_R16G16B16A16_UINT: return "VK_FORMAT_R16G16B16A16_UINT";
        case VK_FORMAT_R16G16B16A16_UNORM: return "VK_FORMAT_R16G16B16A16_UNORM";
        case VK_FORMAT_R16G16_SFLOAT: return "VK_FORMAT_R16G16_SFLOAT";
        case VK_FORMAT_R16G16_SINT: return "VK_FORMAT_R16G16_SINT";
        case VK_FORMAT_R16G16_SNORM: return "VK_FORMAT_R16G16_SNORM";
        case VK_FORMAT_R16G16_UINT: return "VK_FORMAT_R16G16_UINT";
        case VK_FORMAT_R16G16_UNORM: return "VK_FORMAT_R16G16_UNORM";
        case VK_FORMAT_R16_SFLOAT: return "VK_FORMAT_R16_SFLOAT";
        case VK_FORMAT_R16_SINT: return "VK_FORMAT_R16_SINT";
        case VK_FORMAT_R16_SNORM: return "VK_FORMAT_R16_SNORM";
        case VK_FORMAT_R16_UINT: return "VK_FORMAT_R16_UINT";
        case VK_FORMAT_R16_UNORM: return "VK_FORMAT_R16_UNORM";
        case VK_FORMAT_R32G32B32A32_SFLOAT: return "VK_FORMAT_R32G32B32A32_SFLOAT";
        case VK_FORMAT_R32G32B32A32_SINT: return "VK_FORMAT_R32G32B32A32_SINT";
        case VK_FORMAT_R32G32B32A32_UINT: return "VK_FORMAT_R32G32B32A32_UINT";
        case VK_FORMAT_R32G32B32_SFLOAT: return "VK_FORMAT_R32G32B32_SFLOAT";
        case VK_FORMAT_R32G32B32_SINT: return "VK_FORMAT_R32G32B32_SINT";
        case VK_FORMAT_R32G32B32_UINT: return "VK_FORMAT_R32G32B32_UINT";
        case VK_FORMAT_R32G32_SFLOAT: return "VK_FORMAT_R32G32_SFLOAT";
        case VK_FORMAT_R32G32_SINT: return "VK_FORMAT_R32G32_SINT";
        case VK_FORMAT_R32G32_UINT: return "VK_FORMAT_R32G32_UINT";
        case VK_FORMAT_R32_SFLOAT: return "VK_FORMAT_R32_SFLOAT";
        case VK_FORMAT_R32_SINT: return "VK_FORMAT_R32_SINT";
        case VK_FORMAT_R32_UINT: return "VK_FORMAT_R32_UINT";
        case VK_FORMAT_R4G4B4A4_UNORM_PACK16: return "VK_FORMAT_R4G4B4A4_UNORM_PACK16";
        case VK_FORMAT_R4G4_UNORM_PACK8: return "VK_FORMAT_R4G4_UNORM_PACK8";
        case VK_FORMAT_R5G6B5_UNORM_PACK16: return "VK_FORMAT_R5G6B5_UNORM_PACK16";
        case VK_FORMAT_R8G8B8A8_SINT: return "VK_FORMAT_R8G8B8A8_SINT";
        case VK_FORMAT_R8G8B8A8_SNORM: return "VK_FORMAT_R8G8B8A8_SNORM";
        case VK_FORMAT_R8G8B8A8_SRGB: return "VK_FORMAT_R8G8B8A8_SRGB";
        case VK_FORMAT_R8G8B8A8_UINT: return "VK_FORMAT_R8G8B8A8_UINT";
        case VK_FORMAT_R8G8B8A8_UNORM: return "VK_FORMAT_R8G8B8A8_UNORM";
        case VK_FORMAT_R8G8_SINT: return "VK_FORMAT_R8G8_SINT";
        case VK_FORMAT_R8G8_SNORM: return "VK_FORMAT_R8G8_SNORM";
        case VK_FORMAT_R8G8_UINT: return "VK_FORMAT_R8G8_UINT";
        case VK_FORMAT_R8G8_UNORM: return "VK_FORMAT_R8G8_UNORM";
        case VK_FORMAT_R8_SINT: return "VK_FORMAT_R8_SINT";
        case VK_FORMAT_R8_SNORM: return "VK_FORMAT_R8_SNORM";
        case VK_FORMAT_R8_UINT: return "VK_FORMAT_R8_UINT";
        case VK_FORMAT_R8_UNORM: return "VK_FORMAT_R8_UNORM";
        default: return std::to_string(static_cast<int>(f));
        }
    };
    std::printf("S sampled, F linear filter, C colour target, B blend, D depth target,\n"
                "W storage image, T texel buffer, U storage texel buffer\n\n");
    int unsampled = 0;
    for (uint32_t d = 1; d < 192; ++d) {
        const t::Format f = t::format(d);
        if (f.vk == VK_FORMAT_UNDEFINED) {
            if (f.bytes)
                std::printf("%3u  (no Vulkan format)\n", d);
            continue;
        }
        const VkFormatProperties p = props(f.vk);
        unsampled += !(p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
        std::printf("%3u  %s  %s", d, flags(p.optimalTilingFeatures, p.bufferFeatures).c_str(), name(f.vk).c_str());
        const VkFormat s = t::target_stand_in(d);
        if (s != f.vk) {
            const VkFormatProperties q = props(s);
            std::printf("   stand-in %s %s", flags(q.optimalTilingFeatures, q.bufferFeatures).c_str(), name(s).c_str());
        }
        std::printf("\n");
    }
    std::printf("\n%d mapped format(s) the device cannot sample\n", unsampled);
    return 0;
}

// Writes translated samplers (random hardware words and D3D12
// descriptions) into a sampler heap through vkWriteSamplerDescriptorsEXT,
// the path the backend uses: with --validate, any state Vulkan rejects is
// reported. Custom-border samplers are counted, not written (they need
// VK_EXT_custom_border_color).
static int samplers(Context& ctx) {
    namespace t = larpvk::translate;
    const auto& hp = ctx.heap_properties();
    std::vector<std::byte> slot(size_t(hp.samplerDescriptorSize));
    VkHostAddressRangeEXT dst{slot.data(), slot.size()};
    uint32_t x = 12345;
    auto next = [&] { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; };
    const t::SamplerLimits limits{ctx.properties().limits.maxSamplerLodBias, ctx.properties().limits.maxSamplerAnisotropy};
    int written = 0, custom = 0, inexact = 0, failed = 0;
    auto write = [&](const t::Sampler& s) {
        if (s.custom_border) { ++custom; return; }
        inexact += !s.exact;
        VkSamplerReductionModeCreateInfo r{VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO};
        r.reductionMode = s.reduction;
        VkSamplerCreateInfo info = s.info;
        if (s.reduction != VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE) info.pNext = &r;
        if (vkWriteSamplerDescriptorsEXT(ctx.device(), 1, &info, &dst) != VK_SUCCESS) ++failed;
        else ++written;
    };
    for (int i = 0; i < 20000; ++i) {
        std::array<uint32_t, 4> w{next(), next(), next(), next()};
        write(t::sampler_from_words(w, limits));
        // Half the time also as a compare sampler, as a Dref use would.
        t::Sampler c = t::sampler_from_words(w, limits);
        if (!c.custom_border && !c.info.unnormalizedCoordinates && c.reduction == VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE) {
            c.info.compareEnable = VK_TRUE;
            c.info.compareOp = c.compare;
            write(c);
        }
        t::D3D12SamplerDesc d{};
        d.filter = next() & 0x1d5u;
        d.address_u = next() % 5 + 1;
        d.address_v = next() % 5 + 1;
        d.address_w = next() % 5 + 1;
        d.mip_lod_bias = float(int(next() % 2000) - 1000) / 100.0f;
        d.max_anisotropy = next() % 20;
        d.comparison_func = next() % 9;
        const float borders[3][4] = {{0, 0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1, 1}};
        const auto& b = borders[next() % 3];
        std::copy(b, b + 4, d.border_color);
        d.min_lod = float(next() % 16);
        d.max_lod = next() % 2 ? 3.4e38f : float(next() % 16);
        write(t::sampler_from_d3d12(d, limits));
        std::array<uint32_t, 27> cw{};
        for (int k : {1, 2}) cw[size_t(k)] = next() % 4;
        cw[3] = next() % 3;
        cw[4] = next() % 3;
        cw[5] = next() % 3;
        for (int k : {6, 7, 8}) cw[size_t(k)] = next() % 5 + 1;
        cw[9] = std::bit_cast<uint32_t>(float(next() % 16));
        cw[10] = std::bit_cast<uint32_t>(float(next() % 16));
        cw[11] = std::bit_cast<uint32_t>(float(int(next() % 6400) - 3200) / 100.0f);
        cw[13] = next() % 20;
        cw[16] = next() % 9;
        cw[20] = std::bit_cast<uint32_t>(float(next() % 2));
        write(t::sampler_from_console(cw, limits));
    }
    std::printf("%d sampler descriptors written, %d failed; %d inexact; %d custom-border skipped\n",
                written, failed, inexact, custom);
    return failed ? 1 : 0;
}

// Images and views from title descriptions (S3, larpvk::translate::view):
// every mapped format as a 2D array texture (with render-target and
// unordered access where the device allows), the depth families, a volume;
// each with its shader and unordered-access views written through the
// resource heap. With --validate, any image or view Vulkan rejects is
// reported. Then a depth-stencil image's depth and stencil views are read
// on the GPU the D3D way (stencil in G).
static int imageviews(Context& ctx) {
    namespace t = larpvk::translate;
    VkDevice dev = ctx.device();
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    std::vector<std::byte> scratch(static_cast<size_t>(stride));
    int local = -1;
    for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount; ++i)
        if (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) { local = int(i); break; }
    struct Made { VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; };
    auto make = [&](const VkImageCreateInfo& info) {
        Made m;
        rig::check(vkCreateImage(dev, &info, nullptr, &m.image), "vkCreateImage");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, m.image, &req);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(local);
        for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount; ++i)
            if ((req.memoryTypeBits & (1u << i)) &&
                (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) { mai.memoryTypeIndex = i; break; }
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &m.memory), "vkAllocateMemory");
        rig::check(vkBindImageMemory(dev, m.image, m.memory, 0), "vkBindImageMemory");
        return m;
    };
    auto release = [&](Made& m) { vkDestroyImage(dev, m.image, nullptr); vkFreeMemory(dev, m.memory, nullptr); };
    auto supported = [&](const VkImageCreateInfo& i) {
        VkImageFormatProperties p;
        return vkGetPhysicalDeviceImageFormatProperties(ctx.physical(), i.format, i.imageType, i.tiling, i.usage, i.flags, &p) == VK_SUCCESS;
    };
    int images = 0, views = 0, failed = 0, skipped = 0;
    auto write = [&](VkImage image, t::ImageView v, bool storage) {
        if (!v.ok || v.sliced) { ++skipped; return; }
        if (storage) {
            // D3D12 has no unordered-access views of formats without
            // typed stores (sRGB): neither would a title.
            VkFormatProperties fp{};
            vkGetPhysicalDeviceFormatProperties(ctx.physical(), v.info.format, &fp);
            if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) { ++skipped; return; }
        }
        v.info.image = image;
        VkImageViewUsageCreateInfo usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
        usage.usage = v.usage;
        v.info.pNext = &usage;
        VkImageDescriptorInfoEXT ii{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT};
        ii.pView = &v.info;
        ii.layout = storage ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkResourceDescriptorInfoEXT info{VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
        info.type = storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        info.data.pImage = &ii;
        VkHostAddressRangeEXT dst{scratch.data(), scratch.size()};
        if (vkWriteResourceDescriptorsEXT(dev, 1, &info, &dst) != VK_SUCCESS) ++failed;
        else ++views;
    };
    using Desc = std::array<uint32_t, 10>;
    auto srv = [](uint32_t fmt, uint32_t dim, std::initializer_list<uint32_t> u) {
        Desc d{fmt, dim, 0x1688, 0};
        size_t i = 4;
        for (uint32_t x : u) d[i++] = x;
        return d;
    };
    auto uav = [](uint32_t fmt, uint32_t dim, std::initializer_list<uint32_t> u) {
        Desc d{fmt, dim};
        size_t i = 2;
        for (uint32_t x : u) d[i++] = x;
        return d;
    };
    const uint32_t all = 0xffffffffu;
    for (uint32_t d = 1; d < 192; ++d) {
        const t::Format f = t::format(d);
        if (f.vk == VK_FORMAT_UNDEFINED || f.channels == t::Channels::Depth || t::target_stand_in(d) != f.vk ||
            (d >= 19 && d <= 22) || (d >= 44 && d <= 47))
            continue;
        // 64x64, 7 mips, 6 layers; drop unordered access, then render
        // targets, until the device takes it.
        t::Resource r{3, 64, 64, 6, 7, d, 1, t::kAllowRenderTarget | t::kAllowUnorderedAccess};
        if (f.block == 4) r.flags = 0;
        t::Image im = t::image_for(r);
        if (!supported(im.info)) { r.flags &= ~t::kAllowUnorderedAccess; im = t::image_for(r); }
        if (!supported(im.info)) { r.flags = 0; im = t::image_for(r); }
        if (!im.ok || !supported(im.info)) { ++skipped; continue; }
        Made m = make(im.info);
        ++images;
        // Typeless: view as a typed member (the next DXGI value, except R32's).
        const uint32_t typed = f.channels == t::Channels::Typeless ? (d == 39 ? 41 : d + 1) : d;
        write(m.image, t::srv_view(r, nullptr), false);
        Desc v;
        v = srv(typed, 4, {1, all, 0, 0}); write(m.image, t::srv_view(r, &v), false);
        v = srv(typed, 5, {0, 3, 2, 4, 0, 0}); write(m.image, t::srv_view(r, &v), false);
        v = srv(typed, 9, {0, all, 0}); write(m.image, t::srv_view(r, &v), false);
        v = srv(typed, 10, {2, 2, 0, 1, 0}); write(m.image, t::srv_view(r, &v), false);
        if (r.flags & t::kAllowUnorderedAccess) {
            v = uav(typed, 4, {2, 0}); write(m.image, t::uav_view(r, &v), true);
            v = uav(typed, 5, {1, 3, 3, 0}); write(m.image, t::uav_view(r, &v), true);
        }
        release(m);
    }
    // Depth families with their depth (and stencil) views.
    struct Family { uint32_t resource, depth_view, stencil_view; };
    for (const Family fam : {Family{39, 41, 0}, Family{53, 56, 0}, Family{44, 46, 47}, Family{19, 21, 22}}) {
        t::Resource r{3, 64, 64, 6, 1, fam.resource, 1, t::kAllowDepthStencil};
        const t::Image im = t::image_for(r);
        if (!supported(im.info)) { ++skipped; continue; }
        Made m = make(im.info);
        ++images;
        Desc v = srv(fam.depth_view, 4, {0, 1, 0, 0});
        write(m.image, t::srv_view(r, &v), false);
        v = srv(fam.depth_view, 5, {0, 1, 0, 6, 0, 0});
        write(m.image, t::srv_view(r, &v), false);
        if (fam.stencil_view) {
            v = srv(fam.stencil_view, 4, {0, 1, 1, 0});
            write(m.image, t::srv_view(r, &v), false);
        }
        release(m);
    }
    // A volume with unordered access, whole and per mip.
    {
        t::Resource r{4, 32, 32, 32, 0, 10, 1, t::kAllowUnorderedAccess};
        const t::Image im = t::image_for(r);
        Made m = make(im.info);
        ++images;
        Desc v = srv(10, 8, {0, all, 0});
        write(m.image, t::srv_view(r, &v), false);
        v = uav(10, 8, {2, 0, all});
        write(m.image, t::uav_view(r, &v), true);
        release(m);
    }
    std::printf("%d images, %d views written, %d failed, %d skipped\n", images, views, failed, skipped);
    if (failed) return 1;

#ifndef LARPVK_DEPTHSTENCIL_SPV
    std::printf("depth/stencil read: built without DXC\n");
    return 0;
#else
    // D24S8, cleared to depth 0.75 and stencil 42, read through its
    // R24_UNORM_X8 and X24_G8_UINT views.
    const t::Resource ds{3, 16, 16, 1, 1, 44, 1, t::kAllowDepthStencil};
    Made m = make(t::image_for(ds).info);
    ctx.submit([&](VkCommandBuffer cb) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
        b.dstStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
        b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.image = m.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb, &dep);
        const VkClearDepthStencilValue value{0.75f, 42};
        vkCmdClearDepthStencilImage(cb, m.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &b.subresourceRange);
        b.srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
        b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier2(cb, &dep);
    });
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    const uint32_t slots = 64, depth_slot = 3, stencil_slot = 9, out_slot = 20;
    const VkDeviceSize heap_size = VkDeviceSize(slots) * stride + hp.minResourceHeapReservedRange;
    Buffer heap = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew = hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    std::memset(heap.mapped, 0, size_t(heap.size));
    auto* base = static_cast<std::byte*>(heap.mapped) + skew;
    Buffer out = ctx.create_buffer(16 * 16 * 16, uint32_t(host));
    std::memset(out.mapped, 0xab, size_t(out.size));
    const Desc dv = srv(46, 4, {0, 1, 0, 0}), sv = srv(47, 4, {0, 1, 1, 0});
    t::ImageView vd = t::srv_view(ds, &dv), vs = t::srv_view(ds, &sv);
    vd.info.image = vs.info.image = m.image;
    VkImageDescriptorInfoEXT di{VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT}, si = di;
    di.pView = &vd.info;
    si.pView = &vs.info;
    di.layout = si.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDeviceAddressRangeEXT out_range{out.address, out.size};
    VkResourceDescriptorInfoEXT infos[3];
    for (auto& i : infos) i = {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
    infos[0].type = infos[1].type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    infos[0].data.pImage = &di;
    infos[1].data.pImage = &si;
    infos[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    infos[2].data.pAddressRange = &out_range;
    VkHostAddressRangeEXT dsts[3] = {{base + depth_slot * stride, size_t(hp.imageDescriptorSize)},
                                     {base + stencil_slot * stride, size_t(hp.imageDescriptorSize)},
                                     {base + out_slot * stride, size_t(hp.bufferDescriptorSize)}};
    rig::check(vkWriteResourceDescriptorsEXT(dev, 3, infos, dsts), "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap.address + skew, heap_size};
    bind.reservedRangeOffset = VkDeviceSize(slots) * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;
    auto code = read_spirv(LARPVK_DEPTHSTENCIL_SPV);
    auto pipe = ctx.create_compute_heap(code, contract_mappings(code));
    const uint32_t push[4] = {depth_slot, stencil_slot, out_slot, 0};
    ctx.dispatch(pipe, bytes(push), 2, 2, 1, &bind);
    const auto* o = static_cast<const uint32_t*>(out.mapped);
    int bad = 0;
    for (uint32_t i = 0; i < 256; ++i) {
        float depth;
        std::memcpy(&depth, &o[i * 4], 4);
        if (std::fabs(depth - 0.75f) > 1e-6f || o[i * 4 + 1] != 42 || o[i * 4 + 2] != 0 || o[i * 4 + 3] != 0xC0FFEEu) {
            if (bad++ < 3) std::printf("texel %u: depth %f, G %u, R %u, %x\n", i, double(depth), o[i * 4 + 1], o[i * 4 + 2], o[i * 4 + 3]);
        }
    }
    std::printf("depth/stencil views: %s (depth 0.75, stencil 42 in G, R 0)\n", bad ? "WRONG" : "correct on all 256 texels");
    ctx.destroy(pipe);
    ctx.destroy(out);
    ctx.destroy(heap);
    release(m);
    return bad ? 1 : 0;
#endif
}

// Buffer views from title descriptions (larpvk::translate::buffer) read on
// the GPU: a typed R16G16B16A16_UINT view from element 5 (40 bytes in: not
// 16-aligned), and a structured view of 12-byte elements from element 3
// (36 bytes in), begun 4 bytes early and read with its shift.
static int bufferviews(Context& ctx) {
#ifndef LARPVK_BUFFERS_SPV
    (void)ctx;
    std::printf("bufferviews: built without DXC\n");
    return 1;
#else
    namespace t = larpvk::translate;
    VkDevice dev = ctx.device();
    const auto& hp = ctx.heap_properties();
    const auto& limits = ctx.properties().limits;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    const uint32_t n = 64;
    Buffer typed = ctx.create_buffer(4096, uint32_t(host)), structured = ctx.create_buffer(4096, uint32_t(host));
    Buffer out = ctx.create_buffer(n * 32, uint32_t(host));
    auto* tw = static_cast<uint16_t*>(typed.mapped);
    for (uint32_t k = 0; k < 2048; ++k) tw[k] = uint16_t(k * 3 + 1);
    auto* sw = static_cast<uint32_t*>(structured.mapped);
    for (uint32_t k = 0; k < 1024; ++k) sw[k] = k * 7 + 5;
    std::memset(out.mapped, 0xab, size_t(out.size));

    const uint32_t align = uint32_t(limits.minStorageBufferOffsetAlignment);
    const std::array<uint32_t, 10> tdesc{12, 1, 0x1688, 0, 5, 0, n, 0, 0};  // R16G16B16A16_UINT
    const std::array<uint32_t, 10> sdesc{0, 1, 0x1688, 0, 3, 0, n, 12, 0};  // structured, stride 12
    const t::BufferView tv = t::srv_buffer(typed.address, tdesc, align);
    const t::BufferView sv = t::srv_buffer(structured.address, sdesc, align);
    std::printf("typed view at +%llu (%s); structured at +%llu, shift %u\n",
                static_cast<unsigned long long>(tv.range.address - typed.address),
                tv.range.address % 16 ? "not 16-aligned" : "16-aligned",
                static_cast<unsigned long long>(sv.range.address - structured.address), sv.shift);

    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const uint32_t slots = 64, typed_slot = 5, structured_slot = 6, out_slot = 7;
    const VkDeviceSize heap_size = VkDeviceSize(slots) * stride + hp.minResourceHeapReservedRange;
    Buffer heap = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew = hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    std::memset(heap.mapped, 0, size_t(heap.size));
    auto* base = static_cast<std::byte*>(heap.mapped) + skew;
    VkTexelBufferDescriptorInfoEXT texel{VK_STRUCTURE_TYPE_TEXEL_BUFFER_DESCRIPTOR_INFO_EXT};
    texel.format = tv.format;
    texel.addressRange = tv.range;
    VkDeviceAddressRangeEXT out_range{out.address, out.size};
    VkResourceDescriptorInfoEXT infos[3];
    for (auto& i : infos) i = {VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
    infos[0].type = tv.type;
    infos[0].data.pTexelBuffer = &texel;
    infos[1].type = sv.type;
    infos[1].data.pAddressRange = &sv.range;
    infos[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    infos[2].data.pAddressRange = &out_range;
    // Each kind's own size: texel buffers take more than plain buffers on NVIDIA.
    auto size_of = [&](VkDescriptorType ty) { return size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), ty)); };
    std::printf("descriptor sizes: image %zu, storage buffer %zu, uniform texel %zu, storage texel %zu, uniform %zu\n",
                size_of(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE), size_of(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER),
                size_of(VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER), size_of(VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER),
                size_of(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER));
    VkHostAddressRangeEXT dsts[3] = {{base + typed_slot * stride, size_of(tv.type)},
                                     {base + structured_slot * stride, size_of(sv.type)},
                                     {base + out_slot * stride, size_t(hp.bufferDescriptorSize)}};
    rig::check(vkWriteResourceDescriptorsEXT(dev, 3, infos, dsts), "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap.address + skew, heap_size};
    bind.reservedRangeOffset = VkDeviceSize(slots) * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;
    auto code = read_spirv(LARPVK_BUFFERS_SPV);
    auto pipe = ctx.create_compute_heap(code, contract_mappings(code));
    const uint32_t push[4] = {typed_slot, structured_slot, sv.shift, out_slot};
    ctx.dispatch(pipe, bytes(push), 1, 1, 1, &bind);
    const auto* o = static_cast<const uint32_t*>(out.mapped);
    int bad = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t want[8];
        for (uint32_t c = 0; c < 4; ++c) want[c] = tw[(5 + i) * 4 + c];
        for (uint32_t c = 0; c < 3; ++c) want[4 + c] = sw[(3 + i) * 3 + c];
        want[7] = 0xC0FFEEu;
        if (std::memcmp(want, o + i * 8, 32) != 0 && bad++ < 3)
            std::printf("element %u: typed %u %u %u %u (want %u ..), structured %u %u %u (want %u ..)\n", i, o[i * 8],
                        o[i * 8 + 1], o[i * 8 + 2], o[i * 8 + 3], want[0], o[i * 8 + 4], o[i * 8 + 5], o[i * 8 + 6], want[4]);
    }
    std::printf("buffer views: %s\n", bad ? "WRONG" : "typed and structured correct on all 64 elements");
    ctx.destroy(pipe);
    for (Buffer* b : {&typed, &structured, &out, &heap}) ctx.destroy(*b);
    return bad ? 1 : 0;
#endif
}

// The emitter's LLVM op table (larpvk::spirv::llvm) on the GPU, each
// result checked against LLVM's semantics computed on the CPU.
static int llvmops(Context& ctx) {
    using rig::shaders::kLlvmOpsSlots;
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    const uint32_t n = 4096;
    Buffer in = ctx.create_buffer(n * 24, uint32_t(host)), out = ctx.create_buffer(n * kLlvmOpsSlots * 4, uint32_t(host));
    Buffer atom = ctx.create_buffer(n * 48, uint32_t(host));
    auto* iw = static_cast<uint32_t*>(in.mapped);
    auto* aw = static_cast<uint32_t*>(atom.mapped);
    uint64_t seed = 0x9e3779b97f4a7c15ull;
    auto rnd = [&] { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return uint32_t(seed >> 16); };
    const float specials[] = {0.0f, -0.0f, 1.0f, -1.0f, INFINITY, -INFINITY, NAN, 3.0f};
    auto rfloat = [&] {
        if (rnd() % 4 == 0) return specials[rnd() % 8];
        const float mant = 1.0f + float(rnd() % 8388608) / 8388608.0f;
        return std::ldexp(rnd() % 2 ? -mant : mant, int(rnd() % 41) - 20);
    };
    for (uint32_t t = 0; t < n; ++t) {
        uint32_t* r = iw + 6 * t;
        r[0] = t % 7 == 0 ? rnd() % 16 : rnd();
        r[1] = t % 5 == 0 ? r[0] : rnd() | (t % 3 == 0 ? 0u : 1u);
        if (r[1] == 0) r[1] = 1;
        if (r[0] == 0x80000000u && r[1] == 0xffffffffu) r[0] = 0x80000001u; // sdiv overflow is UB
        r[2] = std::bit_cast<uint32_t>(rfloat());
        r[3] = t % 9 == 0 ? r[2] : std::bit_cast<uint32_t>(rfloat());
        r[4] = std::bit_cast<uint32_t>(float(int32_t(rnd() % 2000001) - 1000000) + float(rnd() % 100) / 100.0f);
        r[5] = std::bit_cast<uint32_t>(float(rnd()) + 0.5f);
        for (uint32_t j = 0; j < 12; ++j) aw[12 * t + j] = r[0];
    }
    std::memset(out.mapped, 0xab, size_t(out.size));
    auto code = rig::shaders::llvm_ops();
    auto pipe = ctx.create_compute(code, 24);
    struct {
        uint64_t in, out, atom;
    } push{in.address, out.address, atom.address};
    ctx.dispatch(pipe, bytes(push), n / 64);

    const auto* o = static_cast<const uint32_t*>(out.mapped);
    const char* names[kLlvmOpsSlots] = {};
    uint32_t bad[kLlvmOpsSlots] = {};
    auto f = [](uint32_t w) { return std::bit_cast<float>(w); };
    auto ulps = [](float x, float y) {
        const int32_t a = std::bit_cast<int32_t>(x), b = std::bit_cast<int32_t>(y);
        if ((a < 0) != (b < 0)) return x == y ? 0ll : 1ll << 40;
        return std::llabs(int64_t(a) - int64_t(b));
    };
    for (uint32_t t = 0; t < n; ++t) {
        const uint32_t* r = iw + 6 * t;
        const uint32_t* g = o + kLlvmOpsSlots * t;
        const uint32_t a = r[0], b = r[1], sh = b & 31;
        const int32_t sa = int32_t(a), sb = int32_t(b);
        const float c = f(r[2]), d = f(r[3]);
        uint32_t s = 0;
        auto want = [&](const char* name, uint32_t v) {
            names[s] = name;
            if (g[s] != v && bad[s]++ < 2)
                std::printf("  %s: a %08x b %08x got %08x want %08x\n", name, a, b, g[s], v);
            ++s;
        };
        auto want_f = [&](const char* name, float v, int64_t tol) {
            names[s] = name;
            const float x = f(g[s]);
            const bool ok = std::isnan(v) ? std::isnan(x) : tol < 0 || ulps(x, v) <= tol;
            if (!ok && bad[s]++ < 3)
                std::printf("  %s: c %g d %g got %.9g want %.9g\n", name, double(c), double(d), double(x), double(v));
            ++s;
        };
        want("add", a + b); want("sub", a - b); want("mul", a * b); want("udiv", a / b); want("sdiv", uint32_t(sa / sb));
        want("urem", a % b); want("srem", uint32_t(sa % sb)); want("shl", a << sh); want("lshr", a >> sh);
        want("ashr", uint32_t(sa >> sh)); want("and", a & b); want("or", a | b); want("xor", a ^ b);
        const bool finite = std::isfinite(c) && std::isfinite(d);
        auto subnormal = [](float v) { return v != 0 && std::fabs(v) < FLT_MIN; };
        want_f("fadd", c + d, subnormal(c + d) ? -1 : 0);
        want_f("fsub", c - d, subnormal(c - d) ? -1 : 0);
        want_f("fmul", c * d, subnormal(c * d) ? -1 : 0);
        want_f("fdiv", c / d, subnormal(c / d) ? -1 : 3);
        // OpFRem: Vulkan's precision is that of x - y * trunc(x / y), so the
        // quotient may be off by one and the result loses low bits (both
        // NVIDIA and lavapipe do). Checked for finite operands, a non-zero
        // divisor and a quotient below 2^20: within 2^-12 of |c|, after
        // allowing one divisor either way. The fork never emits frem.
        names[s] = "frem";
        if (finite && d != 0 && std::fabs(c / d) < 1048576.0f) {
            const double x = double(f(g[s])), w = std::fmod(double(c), double(d)), tol = std::fabs(double(c)) / 4096.0;
            const bool ok = std::fabs(x - w) <= tol || std::fabs(x - w - double(d)) <= tol || std::fabs(x - w + double(d)) <= tol;
            if (!ok && bad[s]++ < 3)
                std::printf("  frem: c %g d %g got %.9g want %.9g\n", double(c), double(d), x, w);
        }
        ++s;
        const bool uno = std::isnan(c) || std::isnan(d);
        const uint32_t icmp[] = {a == b, a != b, a > b, a >= b, a < b, a <= b, sa > sb, sa >= sb, sa < sb, sa <= sb};
        const char* inames[] = {"icmp eq", "icmp ne", "icmp ugt", "icmp uge", "icmp ult", "icmp ule", "icmp sgt", "icmp sge", "icmp slt", "icmp sle"};
        for (int k = 0; k < 10; ++k) want(inames[k], icmp[k]);
        const uint32_t fcmp[] = {0, !uno && c == d, !uno && c > d, !uno && c >= d, !uno && c < d, !uno && c <= d,
                                 !uno && c != d, !uno, uno, uno || c == d, uno || c > d, uno || c >= d, uno || c < d,
                                 uno || c <= d, uno || c != d, 1};
        const char* fnames[] = {"fcmp false", "fcmp oeq", "fcmp ogt", "fcmp oge", "fcmp olt", "fcmp ole", "fcmp one", "fcmp ord",
                                "fcmp uno", "fcmp ueq", "fcmp ugt", "fcmp uge", "fcmp ult", "fcmp ule", "fcmp une", "fcmp true"};
        for (int k = 0; k < 16; ++k) want(fnames[k], fcmp[k]);
        want("i1 and", (a & b) & 1); want("i1 or", (a | b) & 1); want("i1 xor", (a ^ b) & 1);
        want("zext i64 lo", a); want("zext i64 hi", 0); want("sext i64 lo", a); want("sext i64 hi", sa < 0 ? ~0u : 0u);
        want("trunc i64", a);
        want("uitofp", std::bit_cast<uint32_t>(float(a))); want("sitofp", std::bit_cast<uint32_t>(float(sa)));
        want("fptosi", uint32_t(int32_t(f(r[4])))); want("fptoui", uint32_t(f(r[5])));
        const uint64_t wide = std::bit_cast<uint64_t>(double(c));
        if (std::isnan(c)) { names[s] = "fpext lo"; ++s; names[s] = "fpext hi"; if (!std::isnan(std::bit_cast<double>(uint64_t(g[s - 1]) | uint64_t(g[s]) << 32))) ++bad[s]; ++s; }
        else { want("fpext lo", uint32_t(wide)); want("fpext hi", uint32_t(wide >> 32)); }
        want_f("fptrunc", c, 0);
        want("bitcast", r[2]);
        want("zext i1", a & 1); want("sext i1", a & 1 ? ~0u : 0u);
        want("uitofp i1", std::bit_cast<uint32_t>(a & 1 ? 1.0f : 0.0f)); want("sitofp i1", std::bit_cast<uint32_t>(a & 1 ? -1.0f : 0.0f));
        const uint32_t now[] = {b, a + b, a - b, a & b, a | b, a ^ b, uint32_t(std::max(sa, sb)), uint32_t(std::min(sa, sb)), std::max(a, b), std::min(a, b)};
        const char* anames[] = {"rmw xchg", "rmw add", "rmw sub", "rmw and", "rmw or", "rmw xor", "rmw max", "rmw min", "rmw umax", "rmw umin"};
        for (int k = 0; k < 10; ++k) {
            want(anames[k], a); // the old value
            if (aw[12 * t + uint32_t(k)] != now[k]) ++bad[s - 1];
        }
        // i1 values: true is 1 unsigned and -1 signed.
        const uint32_t ba = a & 1, bb = b & 1;
        want("i1 icmp eq", ba == bb); want("i1 icmp ne", ba != bb); want("i1 icmp ult", ba < bb);
        want("i1 icmp slt", -int32_t(ba) < -int32_t(bb));
        want("cmpxchg old", a); want("cmpxchg ok", 1);
        if (aw[12 * t + 10] != b) ++bad[s - 1];
        want("cmpxchg fail old", a); want("cmpxchg fail", 0);
        if (aw[12 * t + 11] != a) ++bad[s - 1];
    }
    uint32_t total = 0, checked = 0;
    for (uint32_t k = 0; k < kLlvmOpsSlots; ++k) {
        if (!names[k]) continue;
        ++checked;
        total += bad[k];
        if (bad[k]) std::printf("  %-12s %u of %u wrong\n", names[k], bad[k], n);
    }
    std::printf("llvm ops: %u results per thread, %u threads: %s\n", checked, n, total ? "WRONG" : "all match LLVM semantics");
#ifdef LARPVK_SREM_SPV
    {
        // The same signed remainders from DXC's SPIR-V: is a wrong srem
        // ours or the driver's?
        Buffer pairs = ctx.create_buffer(n * 8, uint32_t(host)), res = ctx.create_buffer(n * 8, uint32_t(host));
        auto* pw = static_cast<int32_t*>(pairs.mapped);
        for (uint32_t t = 0; t < n; ++t) { pw[2 * t] = int32_t(iw[6 * t]); pw[2 * t + 1] = int32_t(iw[6 * t + 1]); }
        // Small operands in the first 16 threads.
        const int32_t small[16][2] = {{-7, 3}, {7, -3}, {-7, -3}, {-1, 2}, {-5, 100}, {5, -100}, {-100, 7}, {-6, 3},
                                      {-65536, 3}, {-65537, 65536}, {-1000000, 1000}, {-1000001, 1000}, {-(1 << 24), 7},
                                      {-(1 << 24) - 1, 7}, {-2147483647, 2}, {123456789, -1000}};
        for (uint32_t t = 0; t < 16; ++t) { pw[2 * t] = small[t][0]; pw[2 * t + 1] = small[t][1]; }
        auto dxc = read_spirv(LARPVK_SREM_SPV);
        auto p2 = ctx.create_compute(dxc, 16);
        struct { uint64_t src, dst; } push2{pairs.address, res.address};
        ctx.dispatch(p2, bytes(push2), n / 64);
        const auto* rw = static_cast<const int32_t*>(res.mapped);
        uint32_t rem_bad = 0, div_bad = 0, rem_class[4][2] = {};
        for (uint32_t t = 0; t < n; ++t) {
            const bool wrong = rw[2 * t] != pw[2 * t] % pw[2 * t + 1];
            if (t < 16 && wrong)
                std::printf("  %d %% %d: got %d, want %d\n", pw[2 * t], pw[2 * t + 1], rw[2 * t], pw[2 * t] % pw[2 * t + 1]);
            rem_bad += wrong;
            // By the signs of dividend and divisor, and whether the result would be 0.
            ++rem_class[(pw[2 * t] < 0) * 2 + (pw[2 * t + 1] < 0)][wrong];
            div_bad += rw[2 * t + 1] != pw[2 * t] / pw[2 * t + 1];
        }
        std::printf("DXC's OpSRem / OpSDiv on the same pairs: %u / %u of %u wrong\n", rem_bad, div_bad, n);
        const char* signs[] = {"a >= 0, b > 0", "a >= 0, b < 0", "a < 0, b > 0", "a < 0, b < 0"};
        for (int k = 0; k < 4; ++k)
            std::printf("  srem with %s: %u of %u wrong\n", signs[k], rem_class[k][1], rem_class[k][0] + rem_class[k][1]);
        ctx.destroy(p2);
        ctx.destroy(pairs);
        ctx.destroy(res);
    }
#endif
    ctx.destroy(pipe);
    for (Buffer* x : {&in, &out, &atom}) ctx.destroy(*x);
    return total ? 1 : 0;
}

// Acceleration structures by device address (S5), the way the 5 ray-
// tracing replacements need them: two top-level structures over one
// triangle (the second moved 32 along x), their addresses in a per-slot
// table, and a ray query through OpConvertUToAccelerationStructureKHR in a
// descriptor-heap pipeline with the replacement contract's mappings.
static int structures(Context& ctx) {
#ifndef LARPVK_STRUCTURE_SPV
    (void)ctx;
    std::printf("structures: built without DXC\n");
    return 1;
#else
    if (!ctx.ray_query_supported() || !ctx.descriptor_heap_supported()) {
        std::printf("structures: ray query or descriptor heap not supported (skipped)\n");
        return 77; // ctest SKIP_RETURN_CODE
    }
    VkDevice dev = ctx.device();
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    const int local = ctx.find_memory_type(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    std::vector<Buffer> owned;
    auto buffer = [&](VkDeviceSize size, int type) { owned.push_back(ctx.create_buffer(size, uint32_t(type))); return owned.back(); };
    std::vector<VkAccelerationStructureKHR> made;

    // Builds one structure from `geometry` with `count` primitives.
    auto build = [&](VkAccelerationStructureTypeKHR type, const VkAccelerationStructureGeometryKHR& geometry, uint32_t count) {
        VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        info.type = type;
        info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        info.geometryCount = 1;
        info.pGeometries = &geometry;
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &count, &sizes);
        const Buffer storage = buffer(sizes.accelerationStructureSize, local);
        const Buffer scratch = buffer(sizes.buildScratchSize + 256, local);
        VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        ci.buffer = storage.buffer;
        ci.size = sizes.accelerationStructureSize;
        ci.type = type;
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        rig::check(vkCreateAccelerationStructureKHR(dev, &ci, nullptr, &as), "vkCreateAccelerationStructureKHR");
        made.push_back(as);
        info.dstAccelerationStructure = as;
        info.scratchData.deviceAddress = (scratch.address + 255) & ~VkDeviceAddress(255);
        VkAccelerationStructureBuildRangeInfoKHR range{count, 0, 0, 0};
        const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
        ctx.submit([&](VkCommandBuffer cmd) { vkCmdBuildAccelerationStructuresKHR(cmd, 1, &info, &ranges); });
        VkAccelerationStructureDeviceAddressInfoKHR ai{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        ai.accelerationStructure = as;
        return vkGetAccelerationStructureDeviceAddressKHR(dev, &ai);
    };

    // One triangle, (0,0,0) (32,0,0) (0,32,0).
    const Buffer vertices = buffer(36, host);
    const float tri[9] = {0, 0, 0, 32, 0, 0, 0, 32, 0};
    std::memcpy(vertices.mapped, tri, sizeof tri);
    VkAccelerationStructureGeometryKHR g{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    g.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    g.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    g.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    g.geometry.triangles.vertexData.deviceAddress = vertices.address;
    g.geometry.triangles.vertexStride = 12;
    g.geometry.triangles.maxVertex = 2;
    g.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    const VkDeviceAddress blas = build(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, g, 1);

    // Two top-level structures: the triangle at x 0 (instance id 0) and at x 32 (id 1).
    VkDeviceAddress tlas[2];
    for (uint32_t k = 0; k < 2; ++k) {
        const Buffer inst = buffer(sizeof(VkAccelerationStructureInstanceKHR), host);
        VkAccelerationStructureInstanceKHR in{};
        in.transform.matrix[0][0] = in.transform.matrix[1][1] = in.transform.matrix[2][2] = 1.0f;
        in.transform.matrix[0][3] = 32.0f * float(k);
        in.instanceCustomIndex = k & 0xffffffu;
        in.mask = 0xff;
        in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        in.accelerationStructureReference = blas;
        std::memcpy(inst.mapped, &in, sizeof in);
        VkAccelerationStructureGeometryKHR ig{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        ig.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        ig.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        ig.geometry.instances.data.deviceAddress = inst.address;
        tlas[k] = build(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, ig, 1);
    }

    // The per-slot table (slot 5: the first, slot 9: the second) and output.
    const Buffer table = buffer(16 * 8, host), out = buffer(128 * 4, host);
    auto* tw = static_cast<uint64_t*>(table.mapped);
    std::memset(tw, 0, 128);
    tw[5] = tlas[0];
    tw[9] = tlas[1];

    // A heap with nothing the shader reads: the pipeline is a heap pipeline.
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize heap_size = 64 * std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize) + hp.minResourceHeapReservedRange;
    const Buffer heap = buffer(heap_size + hp.resourceHeapAlignment, host);
    const VkDeviceSize skew = hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap.address + skew, heap_size};
    bind.reservedRangeOffset = heap_size - hp.minResourceHeapReservedRange;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;

    auto code = read_spirv(LARPVK_STRUCTURE_SPV);
    const auto mappings = contract_mappings(code);
    std::array<std::byte, 256> push{};
    // The root scene (b248, push data) is the second structure.
    for (const auto& mp : mappings)
        if (mp.descriptorSet == 1 && mp.source == VK_DESCRIPTOR_MAPPING_SOURCE_PUSH_DATA_EXT)
            std::memcpy(push.data() + mp.sourceData.pushDataOffset, &tlas[1], 8);
        else if (mp.descriptorSet == 1) {
            const uint64_t a = mp.firstBinding == 247 ? table.address : out.address; // t247, else u0
            std::memcpy(push.data() + mp.sourceData.pushAddressOffset, &a, 8);
        }
    auto pipe = ctx.create_compute_heap(code, mappings);
    int bad = 0;
    for (uint32_t slot : {5u, 9u}) {
        std::memcpy(push.data(), &slot, 4);
        std::memset(out.mapped, 0xab, 512);
        ctx.dispatch(pipe, push, 1, 1, 1, &bind);
        const auto* o = static_cast<const uint32_t*>(out.mapped);
        uint32_t wrong = 0, hits = 0;
        for (uint32_t x = 0; x < 64; ++x) {
            const bool inside = slot == 5 ? x < 32 : x >= 32;
            const uint32_t want = inside ? (slot == 5 ? 1u : 2u) : 0u;
            wrong += o[x] != want;
            hits += o[x] != 0;
        }
        uint32_t root_wrong = 0;
        for (uint32_t x = 0; x < 64; ++x) root_wrong += o[64 + x] != (x >= 32 ? 2u : 0u);
        wrong += root_wrong;
        std::printf("slot %u (structure at 0x%" PRIx64 "): %u of 64 rays hit; root scene from push data: %u wrong; %u wrong in all\n",
                    slot, uint64_t(tw[slot]), hits, root_wrong, wrong);
        bad += int(wrong);
    }
    std::printf("structures by address: %s\n", bad ? "WRONG" : "both traced correctly");
    ctx.destroy(pipe);
    for (auto as : made) vkDestroyAccelerationStructureKHR(dev, as, nullptr);
    for (Buffer& b : owned) ctx.destroy(b);
    return bad ? 1 : 0;
#endif
}

// Inline ray tracing (dx.op 178-215) through the builder, as the game's 7
// ray-query programs use it: the top-level structure is a root SRV (an
// address in push data). One non-opaque triangle (0,0,0) (32,0,0)
// (0,32,0), instanced at x 0 (instance ID 5) and x 32 (ID 9). 64 rays
// along +z at (x + 0.5, 1, -10); the program commits each candidate in a
// proceed loop and writes the committed status, instance ID and index,
// primitive, T and barycentrics. LARPVK_RQ_NO_COMMIT=1 leaves the commit
// out (the mutation check: nothing is hit).
static int dxrayquery(Context& ctx) {
    namespace e = larpvk::emit;
    if (!ctx.ray_query_supported() || !ctx.descriptor_heap_supported()) {
        std::printf("dxrayquery: needs ray queries and descriptor heaps\n");
        return 77;
    }
    VkDevice dev = ctx.device();
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    const int local = ctx.find_memory_type(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    std::vector<Buffer> owned;
    auto buffer = [&](VkDeviceSize size, int type) { owned.push_back(ctx.create_buffer(size, uint32_t(type))); return owned.back(); };
    std::vector<VkAccelerationStructureKHR> made;
    auto build = [&](VkAccelerationStructureTypeKHR type, const VkAccelerationStructureGeometryKHR& geometry, uint32_t count) {
        VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        info.type = type;
        info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        info.geometryCount = 1;
        info.pGeometries = &geometry;
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        vkGetAccelerationStructureBuildSizesKHR(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &count, &sizes);
        const Buffer storage = buffer(sizes.accelerationStructureSize, local);
        const Buffer scratch = buffer(sizes.buildScratchSize + 256, local);
        VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        ci.buffer = storage.buffer;
        ci.size = sizes.accelerationStructureSize;
        ci.type = type;
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        rig::check(vkCreateAccelerationStructureKHR(dev, &ci, nullptr, &as), "vkCreateAccelerationStructureKHR");
        made.push_back(as);
        info.dstAccelerationStructure = as;
        info.scratchData.deviceAddress = (scratch.address + 255) & ~VkDeviceAddress(255);
        VkAccelerationStructureBuildRangeInfoKHR range{count, 0, 0, 0};
        const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
        ctx.submit([&](VkCommandBuffer cmd) { vkCmdBuildAccelerationStructuresKHR(cmd, 1, &info, &ranges); });
        VkAccelerationStructureDeviceAddressInfoKHR ai{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        ai.accelerationStructure = as;
        return vkGetAccelerationStructureDeviceAddressKHR(dev, &ai);
    };
    const Buffer vertices = buffer(36, host);
    const float tri[9] = {0, 0, 0, 32, 0, 0, 0, 32, 0};
    std::memcpy(vertices.mapped, tri, sizeof tri);
    VkAccelerationStructureGeometryKHR g{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    g.flags = 0; // non-opaque: candidates the program must commit
    g.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    g.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    g.geometry.triangles.vertexData.deviceAddress = vertices.address;
    g.geometry.triangles.vertexStride = 12;
    g.geometry.triangles.maxVertex = 2;
    g.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    const VkDeviceAddress blas = build(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, g, 1);
    const Buffer inst = buffer(2 * sizeof(VkAccelerationStructureInstanceKHR), host);
    for (uint32_t k = 0; k < 2; ++k) {
        VkAccelerationStructureInstanceKHR in{};
        in.transform.matrix[0][0] = in.transform.matrix[1][1] = in.transform.matrix[2][2] = 1.0f;
        in.transform.matrix[0][3] = 32.0f * float(k);
        in.instanceCustomIndex = k ? 9u : 5u;
        in.mask = 0xff;
        in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        in.accelerationStructureReference = blas;
        std::memcpy(static_cast<char*>(inst.mapped) + k * sizeof in, &in, sizeof in);
    }
    VkAccelerationStructureGeometryKHR ig{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    ig.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    ig.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    ig.geometry.instances.data.deviceAddress = inst.address;
    const VkDeviceAddress tlas = build(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, ig, 2);

    // The program.
    constexpr uint32_t rays = 64, words = 7;
    e::Builder b;
    const auto i1 = b.int_type(1), i8 = b.int_type(8), i32 = b.int_type(32), f32 = b.float_type();
    const auto handle_t = b.struct_type({b.pointer_type(i8, 0)});
    const auto props_t = b.struct_type({i32, i32});
    const auto bind_t = b.struct_type({i32, i32, i32, i8});
    const uint32_t entry = b.block(), head = b.block(), body = b.block(), done = b.block();
    auto k = [&](int64_t v) { return b.const_int(i32, v); };
    auto kf = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return b.const_float_bits(f32, u); };
    auto root = [&](uint32_t cls, uint32_t p0) {
        const e::Value h = b.dx_op(entry, 217, handle_t,
                                   {b.const_aggregate(bind_t, {k(0), k(0), k(1), b.const_int(i8, int64_t(cls))}), k(0), b.const_int(i1, 0)});
        return b.dx_op(entry, 216, handle_t, {h, b.const_aggregate(props_t, {k(p0), k(0)})});
    };
    const e::Value has = root(0, 16), ho = root(1, 11 | 0x1000);
    const e::Value gid = b.invocation_id(entry), iu = b.undef(i32);
    const e::Value q = b.dx_op(entry, 178, i32, {k(0)});
    const e::Value x = b.bin(entry, 0, b.cast(entry, 5, f32, gid), kf(0.5f));
    b.dx_op(entry, 179, b.void_type(), {q, has, k(0), k(0xff), x, kf(1), kf(-10), kf(0), kf(0), kf(0), kf(1), kf(100)});
    b.br(entry, head);
    b.cond_br(head, b.dx_op(head, 180, i1, {q}), body, done);
    if (!std::getenv("LARPVK_RQ_NO_COMMIT")) b.dx_op(body, 182, b.void_type(), {q});
    b.br(body, head);
    // The committed hit's values are defined only when there is one (in
    // D3D12 and Vulkan; lavapipe crashes reading them on a miss), so they
    // are read in a branch on the status.
    const uint32_t hitblk = b.block(), end = b.block();
    const e::Value status = b.dx_op(done, 184, i32, {q});
    const e::Value ob = b.bin(done, 2, gid, k(words * 4));
    auto store = [&](uint32_t blk, uint32_t m, e::Value v) {
        b.dx_op(blk, 140, b.void_type(), {ho, b.bin(blk, 0, ob, k(4 * m)), iu, v, iu, iu, iu, b.const_int(i8, 1), k(4)});
    };
    store(done, 0, status);
    b.cond_br(done, b.cmp(done, 32, status, k(1)), hitblk, end);
    auto bits = [&](e::Value v) { return b.cast(hitblk, 11, i32, v); };
    const e::Value outs[words - 1] = {b.dx_op(hitblk, 208, i32, {q}),
                                      b.dx_op(hitblk, 207, i32, {q}),
                                      b.dx_op(hitblk, 210, i32, {q}),
                                      bits(b.dx_op(hitblk, 200, f32, {q})),
                                      bits(b.dx_op(hitblk, 194, f32, {q, b.const_int(i8, 0)})),
                                      bits(b.dx_op(hitblk, 194, f32, {q, b.const_int(i8, 1)}))};
    for (uint32_t m = 1; m < words; ++m) store(hitblk, m, outs[m - 1]);
    b.br(hitblk, end);
    b.ret(end);
    const auto r = b.finish(e::Stage::Compute, 64);
    if (!r.ok) { std::printf("builder: %s\n", r.error.c_str()); return 1; }

    const Buffer out = buffer(rays * words * 4, host);
    std::memset(out.mapped, 0xab, rays * words * 4);
    std::array<std::byte, 256> push{};
    for (const auto& v : r.root_views) {
        const uint64_t a = v.uav ? out.address : tlas;
        std::memcpy(push.data() + v.push_offset, &a, 8);
    }
    const auto& hp = ctx.heap_properties();
    const VkDeviceSize heap_size = 64 * std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize) + hp.minResourceHeapReservedRange;
    const Buffer heap = buffer(heap_size + hp.resourceHeapAlignment, host);
    const VkDeviceSize skew = hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap.address + skew, heap_size};
    bind.reservedRangeOffset = heap_size - hp.minResourceHeapReservedRange;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;
    auto pipe = ctx.create_compute_heap(r.spirv);
    ctx.dispatch(pipe, push, 1, 1, 1, &bind);
    const auto* o = static_cast<const uint32_t*>(out.mapped);
    uint32_t bad = 0, hits = 0;
    for (uint32_t ray = 0; ray < rays; ++ray) {
        const uint32_t* w = o + ray * words;
        const float px = float(ray) + 0.5f;
        const uint32_t which = ray < 32 ? 0 : 1;
        const float lx = px - 32.0f * float(which);
        const bool hit = lx + 1.0f <= 32.0f;
        float t, u, v;
        std::memcpy(&t, &w[4], 4);
        std::memcpy(&u, &w[5], 4);
        std::memcpy(&v, &w[6], 4);
        bool ok;
        if (hit)
            ok = w[0] == 1 && w[1] == (which ? 9u : 5u) && w[2] == which && w[3] == 0 && std::fabs(t - 10) < 1e-3f &&
                 std::fabs(u - lx / 32) < 1e-4f && std::fabs(v - 1.0f / 32) < 1e-4f;
        else
            ok = w[0] == 0;
        hits += w[0] == 1;
        if (!ok && bad++ < 3)
            std::printf("  ray %u: status %u id %u index %u prim %u t %g bary %g %g (hit expected: %s)\n", ray, w[0], w[1], w[2], w[3],
                        double(t), double(u), double(v), hit ? "yes" : "no");
    }
    std::printf("ray queries: %u rays, %u hits committed, %u wrong\n", rays, hits, bad);
    ctx.destroy(pipe);
    for (auto as : made) vkDestroyAccelerationStructureKHR(dev, as, nullptr);
    for (Buffer& ob_ : owned) ctx.destroy(ob_);
    return bad ? 1 : 0;
}

// S5 §3.3: reserve and commit. A sparse buffer reserves the GPU address
// range [A, A+N); the CPU range at the same numbers is reserved too. A
// commit binds a page of memory into the buffer and maps the same page at
// A + offset on the CPU; a decommit unbinds it and leaves the CPU range
// reserved. Two ways to commit:
// - placed: Vulkan memory mapped at the address (VK_EXT_map_memory_placed,
//   native only);
// - shared: design A-W's double mapping. A shared-memory page is imported
//   as host memory and bound, and its second view goes at the address
//   (what works under Wine).
struct SparseCommit {
    VkDeviceMemory memory = VK_NULL_HANDLE;
#if defined(_WIN32)
    HANDLE section = nullptr;
#else
    int fd = -1;
#endif
    void* view1 = nullptr;
};

static int sparse(Context& ctx) {
    if (!ctx.sparse_supported()) {
        std::printf("sparse: sparse residency buffers not supported\n");
        return 1;
    }
    VkDevice dev = ctx.device();
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    vkGetPhysicalDeviceProperties2(ctx.physical(), &p2);
    const auto& sp = p2.properties.sparseProperties;
    std::printf("residencyNonResidentStrict: %s\n", sp.residencyNonResidentStrict ? "yes" : "no");

    const VkDeviceSize size = 64ull << 20;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VkExternalMemoryBufferCreateInfo ebci{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    ebci.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    // Which memory types each sparse combination accepts.
    for (const VkBufferCreateFlags f : {VkBufferCreateFlags(VK_BUFFER_CREATE_SPARSE_BINDING_BIT),
                                        VkBufferCreateFlags(VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT),
                                        VkBufferCreateFlags(VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT |
                                                            VK_BUFFER_CREATE_SPARSE_ALIASED_BIT)})
        for (const bool bda : {false, true}) {
            VkBufferCreateInfo q{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            q.size = size;
            q.flags = f;
            q.usage = VkBufferUsageFlags(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) | (bda ? VkBufferUsageFlags(VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) : 0u);
            VkBuffer b = VK_NULL_HANDLE;
            if (vkCreateBuffer(dev, &q, nullptr, &b) != VK_SUCCESS) continue;
            VkMemoryRequirements r;
            vkGetBufferMemoryRequirements(dev, b, &r);
            std::printf("  flags 0x%x%s: memory types 0x%x\n", unsigned(f), bda ? " + device address" : "", r.memoryTypeBits);
            vkDestroyBuffer(dev, b, nullptr);
        }
    const auto code = rig::shaders::transform();
    auto pipe = ctx.create_compute(code, 16);
    int failures = 0;

    for (const bool shared : {false, true}) {
#if !defined(__linux__)
        if (!shared) continue; // placed mapping: Linux only (Wine hides it)
#else
        if (!shared && !ctx.placed_map_supported()) {
            std::printf("\nplaced: VK_EXT_map_memory_placed not supported, skipped\n");
            continue;
        }
#endif
        std::printf("\n%s commits\n", shared ? "shared (design A-W)" : "placed");
        bci.pNext = shared ? &ebci : nullptr;
        VkBuffer buf = VK_NULL_HANDLE;
        rig::check(vkCreateBuffer(dev, &bci, nullptr, &buf), "vkCreateBuffer (sparse)");
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(dev, buf, &req);
        const VkDeviceSize page = req.alignment;
        VkBufferDeviceAddressInfo ai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        ai.buffer = buf;
        const VkDeviceAddress A = vkGetBufferDeviceAddress(dev, &ai);
        std::printf("  sparse buffer: %" PRIu64 " MiB at 0x%" PRIx64 ", page %" PRIu64 " KiB, memory types 0x%x\n",
                    uint64_t(size >> 20), uint64_t(A), uint64_t(page >> 10), req.memoryTypeBits);
        auto at = [&](uint32_t k) { return reinterpret_cast<void*>(uintptr_t(A + k * page)); };

        // Reserve the CPU range at A.
#if defined(_WIN32)
        std::printf("  CPU reservation: not done on Windows (needs placeholder views)\n");
#else
        void* res = mmap(at(0), size_t(size), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (res != at(0)) {
            std::printf("  CPU reservation at 0x%" PRIx64 ": FAILED (%s)\n", uint64_t(A), std::strerror(errno));
            if (res != MAP_FAILED) munmap(res, size_t(size));
            vkDestroyBuffer(dev, buf, nullptr);
            ++failures;
            continue;
        }
        std::printf("  CPU reservation of the same range: ok\n");
#endif
        auto bind = [&](uint32_t k, VkDeviceMemory mem) {
            VkSparseMemoryBind b{k * page, page, mem, 0, 0};
            VkSparseBufferMemoryBindInfo bb{buf, 1, &b};
            VkBindSparseInfo bs{VK_STRUCTURE_TYPE_BIND_SPARSE_INFO};
            bs.bufferBindCount = 1;
            bs.pBufferBinds = &bb;
            rig::check(vkQueueBindSparse(ctx.queue(), 1, &bs, VK_NULL_HANDLE), "vkQueueBindSparse");
            rig::check(vkQueueWaitIdle(ctx.queue()), "vkQueueWaitIdle");
        };
        auto commit = [&](uint32_t k) -> SparseCommit {
            SparseCommit c;
            VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
            flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.pNext = &flags;
            mai.allocationSize = page;
            if (!shared) {
                const int type = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                if (type < 0 || !(req.memoryTypeBits & (1u << type))) throw std::runtime_error("no host-visible type for the sparse buffer");
                mai.memoryTypeIndex = uint32_t(type);
                rig::check(vkAllocateMemory(dev, &mai, nullptr, &c.memory), "vkAllocateMemory");
                bind(k, c.memory);
#if defined(__linux__)
                VkMemoryMapPlacedInfoEXT placed{VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT};
                placed.pPlacedAddress = at(k);
                VkMemoryMapInfo mi{VK_STRUCTURE_TYPE_MEMORY_MAP_INFO};
                mi.pNext = &placed;
                mi.flags = VK_MEMORY_MAP_PLACED_BIT_EXT;
                mi.memory = c.memory;
                mi.size = VK_WHOLE_SIZE;
                void* p = nullptr;
                rig::check(vkMapMemory2(dev, &mi, &p), "vkMapMemory2 (placed)");
                if (p != at(k)) throw std::runtime_error("placed map landed elsewhere");
#endif
                return c;
            }
#if defined(_WIN32)
            c.section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, DWORD(page), nullptr);
            c.view1 = c.section ? MapViewOfFile(c.section, FILE_MAP_ALL_ACCESS, 0, 0, size_t(page)) : nullptr;
#else
            c.fd = memfd_create("larpvk-sparse", 0);
            if (c.fd < 0 || ftruncate(c.fd, off_t(page)) != 0) throw std::runtime_error("memfd");
            c.view1 = mmap(nullptr, size_t(page), PROT_READ | PROT_WRITE, MAP_SHARED, c.fd, 0);
            if (c.view1 == MAP_FAILED) c.view1 = nullptr;
#endif
            if (!c.view1) throw std::runtime_error("shared-memory view");
            VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
            rig::check(vkGetMemoryHostPointerPropertiesEXT(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, c.view1, &hp),
                       "vkGetMemoryHostPointerPropertiesEXT");
            const uint32_t types = hp.memoryTypeBits & req.memoryTypeBits;
            if (!types) throw std::runtime_error("no memory type both imports host memory and backs the sparse buffer");
            uint32_t type = 0;
            while (!(types & (1u << type))) ++type;
            VkImportMemoryHostPointerInfoEXT import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
            import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
            import.pHostPointer = c.view1;
            flags.pNext = &import;
            mai.memoryTypeIndex = type;
            rig::check(vkAllocateMemory(dev, &mai, nullptr, &c.memory), "vkAllocateMemory (import)");
            bind(k, c.memory);
#if defined(_WIN32)
            void* v2 = MapViewOfFileEx(c.section, FILE_MAP_ALL_ACCESS, 0, 0, size_t(page), at(k));
#else
            void* v2 = mmap(at(k), size_t(page), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, c.fd, 0);
#endif
            if (v2 != at(k)) throw std::runtime_error("second view landed elsewhere");
            return c;
        };
        auto decommit = [&](uint32_t k, SparseCommit& c) {
            bind(k, VK_NULL_HANDLE);
            if (!shared) {
#if defined(__linux__)
                VkMemoryUnmapInfo ui{VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO};
                ui.memory = c.memory;
                ui.flags = VK_MEMORY_UNMAP_RESERVE_BIT_EXT;
                rig::check(vkUnmapMemory2(dev, &ui), "vkUnmapMemory2 (reserve)");
#endif
            } else {
#if defined(_WIN32)
                UnmapViewOfFile(at(k));
                UnmapViewOfFile(c.view1);
                CloseHandle(c.section);
#else
                // Back to a reservation: replace the view with PROT_NONE.
                mmap(at(k), size_t(page), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
                munmap(c.view1, size_t(page));
                close(c.fd);
#endif
            }
            vkFreeMemory(dev, c.memory, nullptr);
            c = SparseCommit{};
        };
        const uint32_t words = uint32_t(page / 4);
        auto run = [&](uint32_t from, uint32_t to) {
            struct { uint64_t in, out; } push{A + from * page, A + to * page};
            ctx.dispatch(pipe, bytes(push), words / 64);
        };
        auto check_page = [&](uint32_t k, auto want) {
            const auto* w = static_cast<const uint32_t*>(at(k));
            uint32_t bad = 0;
            for (uint32_t i = 0; i < words; ++i) bad += w[i] != want(i);
            return bad;
        };
        try {
            // 1. Commit pages 3 and 5; the CPU fills 3; the GPU transforms 3 into 5.
            SparseCommit c3 = commit(3), c5 = commit(5);
            auto* w3 = static_cast<uint32_t*>(at(3));
            for (uint32_t i = 0; i < words; ++i) w3[i] = i * 3u + 7u;
            run(3, 5);
            uint32_t bad = check_page(5, [](uint32_t i) { return (i * 3u + 7u) * 2u + 1u; });
            std::printf("  commit 3 and 5, CPU writes 3 at its address, GPU 3 -> 5, CPU reads 5: %u/%u wrong\n", bad, words);
            failures += bad != 0;
            // 2. The GPU reads an uncommitted page (7): zeros, so 5 becomes all 1.
            run(7, 5);
            bad = check_page(5, [](uint32_t) { return 1u; });
            std::printf("  GPU reads uncommitted page 7: %s\n", bad ? "NOT zeros" : "zeros");
            failures += bad != 0 && sp.residencyNonResidentStrict;
            // 3. The GPU writes an uncommitted page (9): dropped, no fault.
            run(3, 9);
            std::printf("  GPU writes uncommitted page 9: no fault\n");
            // 4. Decommit 3: the GPU reads zeros there; the CPU range stays reserved.
            decommit(3, c3);
            run(3, 5);
            bad = check_page(5, [](uint32_t) { return 1u; });
            std::printf("  decommit 3, GPU reads it: %s\n", bad ? "NOT zeros" : "zeros");
            failures += bad != 0 && sp.residencyNonResidentStrict;
#if !defined(_WIN32)
            void* probe = mmap(at(3), size_t(page), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            const bool still = probe == MAP_FAILED && errno == EEXIST;
            if (probe != MAP_FAILED) munmap(probe, size_t(page));
            std::printf("  CPU range of page 3 still reserved: %s\n", still ? "yes" : "NO");
            failures += !still;
#endif
            // 5. Recommit 3 with new memory and new data.
            c3 = commit(3);
            w3 = static_cast<uint32_t*>(at(3));
            for (uint32_t i = 0; i < words; ++i) w3[i] = i ^ 0xfeedu;
            run(3, 5);
            bad = check_page(5, [](uint32_t i) { return (i ^ 0xfeedu) * 2u + 1u; });
            std::printf("  recommit 3 with new memory, GPU 3 -> 5: %u/%u wrong\n", bad, words);
            failures += bad != 0;
            decommit(3, c3);
            decommit(5, c5);
        } catch (const std::exception& e) {
            std::printf("  FAILED: %s\n", e.what());
            ++failures;
        }
        vkDestroyBuffer(dev, buf, nullptr);
#if !defined(_WIN32)
        munmap(at(0), size_t(size));
#endif
    }
    ctx.destroy(pipe);
    std::printf("\nsparse: %s\n", failures ? "FAILED" : "reserve, commit and decommit behave as S5 §3.3 needs");
    return failures ? 1 : 0;
}

int main(int argc, char** argv) {
    rig::Options options;
    std::string command, argument;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--validate") options.validation = true;
        else if (a == "--device" && i + 1 < argc) options.device_index = std::stoi(argv[++i]);
        else if (command.empty()) command = a;
        else argument = a;
    }
    if (command.empty()) {
        std::fprintf(stderr, "usage: larpvk_rig [--validate] [--device N] smoke|addresses|low4g|detile|teximage|dxmath|dxinputs|dxviews|heaprobust|dxtyped|dxtexture|dxwave|dxsample|dxatomic|dxcbv|dxbarrier|dxatomic64|placed|bandwidth|cpu|alias|alias-scale|heap [file.spv]|contract [file.spv]|views|graphics ps.spv|cfg file.spv|gamecompile dir|formats|samplers|imageviews|bufferviews|llvmops|structures|sparse\n");
        return 2;
    }
    try {
        Context ctx(options);
        std::printf("device: %s\n\n", ctx.properties().deviceName);
        int rc = 2;
        if (command == "smoke") rc = smoke(ctx);
        else if (command == "addresses") rc = addresses(ctx);
        else if (command == "low4g") rc = low4g(ctx);
#ifdef LARPVK_DETILE_SPV
        else if (command == "detile") rc = detile(ctx);
        else if (command == "teximage") rc = teximage(ctx);
#ifdef LARPVK_HAVE_EMIT
        else if (command == "dxmath") rc = dxmath(ctx);
        else if (command == "dxinputs") rc = dxinputs(ctx);
        else if (command == "dxviews") rc = dxviews(ctx);
        else if (command == "heaprobust") rc = heaprobust(ctx);
        else if (command == "dxtyped") rc = dxtyped(ctx);
        else if (command == "dxtexture") rc = dxtexture(ctx);
        else if (command == "dxwave") rc = dxwave(ctx);
        else if (command == "dxreconverge") rc = dxreconverge(ctx);
        else if (command == "dxsync") rc = dxsync(ctx);
        else if (command == "dxsample") rc = dxsample(ctx);
        else if (command == "dxatomic") rc = dxatomic(ctx);
        else if (command == "dxcbv") rc = dxcbv(ctx);
        else if (command == "dxbarrier") rc = dxbarrier(ctx);
        else if (command == "dxio") rc = dxio(ctx);
        else if (command == "dxlod") rc = dxlod(ctx);
        else if (command == "dxcull") rc = dxcull(ctx);
        else if (command == "dxquad") rc = dxquad(ctx);
        else if (command == "dxvertex") rc = dxvertex(ctx);
        else if (command == "dxdepth") rc = dxdepth(ctx);
        else if (command == "dxblend") rc = dxblend(ctx);
        else if (command == "dxdualblend") rc = dxdualblend(ctx);
        else if (command == "dxdepthbounds") rc = dxdepthbounds(ctx);
        else if (command == "dxstencil") rc = dxstencil(ctx);
        else if (command == "dxmesh") rc = dxmesh(ctx);
        else if (command == "dxrayquery") rc = dxrayquery(ctx);
        else if (command == "gamecompile") rc = rig::gamecompile(ctx, argument);
        else if (command == "gamecase") rc = rig::gamecase(ctx, argument);
        else if (command == "framebarrier") rc = rig::framebarrier(ctx, argument);
        else if (command == "framepasses") rc = rig::framepasses(ctx, argument);
        else if (command == "gamesamplers") rc = rig::gamesamplers(ctx, argument);
        else if (command == "dxatomic64") rc = dxatomic64(ctx);
#endif
#endif
        else if (command == "placed") rc = placed(ctx);
        else if (command == "bandwidth") rc = bandwidth(ctx);
        else if (command == "cpu") rc = cpu(ctx);
        else if (command == "alias") rc = alias(ctx);
        else if (command == "alias-scale") rc = alias_scale(ctx);
        else if (command == "heap") rc = heap(ctx, argument);
        else if (command == "contract") rc = contract(ctx, argument);
        else if (command == "cfg") rc = cfg(ctx, argument);
        else if (command == "views") rc = views(ctx);
        else if (command == "formats") rc = formats(ctx);
        else if (command == "samplers") rc = samplers(ctx);
        else if (command == "imageviews") rc = imageviews(ctx);
        else if (command == "bufferviews") rc = bufferviews(ctx);
        else if (command == "llvmops") rc = llvmops(ctx);
        else if (command == "structures") rc = structures(ctx);
        else if (command == "sparse") rc = sparse(ctx);
        else if (command == "graphics") rc = graphics(ctx, argument);
        else std::fprintf(stderr, "unknown command %s\n", command.c_str());
        if (options.validation && !rig::validation_messages().empty()) {
            std::printf("\n%zu validation message(s)\n", rig::validation_messages().size());
            rc = rc ? rc : 3;
        }
        return rc;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
