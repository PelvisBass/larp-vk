// SPDX-License-Identifier: GPL-3.0-or-later
#include "gamecase.hpp"

#ifdef LARPVK_HAVE_EMIT

#include "larpvk/emit/builder.hpp"
#include "larpvk/emit/skeleton.hpp"
#include "larpvk/spirv/module.hpp"
#include "larpvk/translate/barrier.hpp"
#include "larpvk/translate/format.hpp"
#include "larpvk/translate/pipeline_state.hpp"
#include "larpvk/translate/sampler.hpp"
#include "larpvk/translate/view.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace rig {

namespace {

std::vector<uint32_t> read_spirv(const std::string& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("cannot read " + path);
    const auto size = in.tellg();
    if (size < 0 || size % 4 != 0) throw std::runtime_error("bad SPIR-V size: " + path);
    std::vector<uint32_t> words(size_t(size) / 4);
    in.seekg(0);
    in.read(reinterpret_cast<char*>(words.data()), size);
    return words;
}

// A game draw (W2, graphics): a case from tools/game-case/extract_draw.py.
// Both programs are lowered by our emitter, the pixel program's inputs
// linked to the vertex program's outputs by semantic, the views placed
// behind their table positions as for compute cases, the immediate
// samplers made from the fork's static sampler values, and the draw run
// into targets of the game's formats with the game's viewport (D3D's: a
// negative height). The recorder has no copy of a target before the draw,
// so targets start as a sentinel (every byte 0xcd): pixels the draw leaves
// alone keep it, and the comparison counts those apart.
static int gamecase_draw(Context& ctx, const std::string& dir) {
    namespace e = larpvk::emit;
    namespace t = larpvk::translate;
    namespace fs = std::filesystem;
    auto slurp = [&](const std::string& name) {
        std::FILE* f = std::fopen((fs::path(dir) / name).string().c_str(), "rb");
        if (!f) throw std::runtime_error("gamecase: cannot read " + name);
        std::vector<uint8_t> v;
        uint8_t buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) v.insert(v.end(), buf, buf + n);
        std::fclose(f);
        return v;
    };
    auto text = [&](const std::string& name) {
        const auto v = slurp(name);
        std::string str(v.begin(), v.end());
        while (!str.empty() && (str.back() == '\n' || str.back() == '\r')) str.pop_back();
        return str;
    };
    struct Tex { uint32_t slot, dxgi, w, h, pitch; std::string file; uint32_t depth = 1, layers = 1; };
    struct Raw { uint32_t slot; std::string file; };
    struct Target { uint32_t k, dxgi, w, h, pitch; std::string file, before; };
    struct Samp { uint32_t n, filter, u, v, w; float bias; uint32_t aniso, cmp, border; float min_lod, max_lod; bool first = false; };
    // A depth target: its contents before (and after) the draw, and the test.
    struct Depth { uint32_t dxgi = 0, w = 0, h = 0, pitch = 0; std::string before, after; } depth;
    uint32_t depth_test = 0, depth_write = 0, depth_func = 8, depth_clip = 1;
    float depth_bias = 0, depth_clamp = 0, depth_slope = 0;
    bool mesh_draw = false;
    uint32_t groups[3] = {1, 1, 1};
    std::map<uint32_t, std::array<uint32_t, 8>> blends; // per target: enable, src, dst, op, src a, dst a, op a, mask
    std::map<uint32_t, uint32_t> user;
    std::vector<Tex> texs;
    struct TBuf { uint32_t slot, dxgi; std::string file; }; // a typed buffer view: direct heap slot (`tbuf`) or table position (`buf`)
    std::vector<TBuf> bufs, tbufs;
    std::vector<Raw> raws;
    std::vector<Target> targets;
    std::vector<Samp> samps;
    std::vector<std::pair<uint32_t, std::string>> roots; // root views t<reg>: their bytes
    uint32_t draw[4] = {3, 1, 0, 0}, cull = 1, front_ccw = 0, blend[5] = {0, 2, 1, 1, 15};
    float viewport[6] = {0, 0, 1, 1, 0, 1};
    int32_t scissor[4] = {0, 0, 1, 1};
    std::string program;
    {
        std::istringstream in(text("case.txt"));
        for (std::string line; std::getline(in, line);) {
            std::istringstream l(line);
            std::string k;
            l >> k;
            if (k == "program") l >> program;
            else if (k == "draw") {
                std::string first;
                l >> first;
                if (first == "mesh") { // draw mesh <x> <y> <z>: groups of the mesh program
                    mesh_draw = true;
                    l >> groups[0] >> groups[1] >> groups[2];
                } else {
                    draw[0] = uint32_t(std::stoul(first));
                    l >> draw[1] >> draw[2] >> draw[3];
                }
            } else if (k == "depth") l >> depth.dxgi >> depth.w >> depth.h >> depth.pitch >> depth.before >> depth.after;
            else if (k == "depthstate") l >> depth_test >> depth_write >> depth_func >> depth_bias >> depth_clamp >> depth_slope >> depth_clip;
            else if (k == "blendt") {
                uint32_t t_;
                l >> t_;
                auto& b = blends[t_];
                for (auto& v : b) l >> v;
            }
            else if (k == "viewport") for (auto& v : viewport) l >> v;
            else if (k == "scissor") for (auto& v : scissor) l >> v;
            else if (k == "raster") l >> cull >> front_ccw;
            else if (k == "blend") for (auto& v : blend) l >> v;
            else if (k == "user") {
                uint32_t i;
                std::string v;
                l >> i >> v;
                user[i] = uint32_t(std::stoul(v, nullptr, 16));
            } else if (k == "texture") {
                Tex x;
                l >> x.slot >> x.dxgi >> x.w >> x.h >> x.pitch >> x.file;
                for (std::string kw; l >> kw;) { // "depth <d>" (a volume) or "layers <n>" (an array), slices h rows apart
                    uint32_t n = 1;
                    l >> n;
                    (kw == "depth" ? x.depth : x.layers) = n;
                }
                texs.push_back(x);
            } else if (k == "raw") {
                Raw x;
                l >> x.slot >> x.file;
                raws.push_back(x);
            } else if (k == "buf") {
                TBuf x;
                l >> x.slot >> x.dxgi >> x.file;
                bufs.push_back(x);
            } else if (k == "tbuf") {
                TBuf x;
                l >> x.slot >> x.dxgi >> x.file;
                tbufs.push_back(x);
            } else if (k == "target") {
                Target x;
                l >> x.k >> x.dxgi >> x.w >> x.h >> x.pitch >> x.file >> x.before; // before: optional
                targets.push_back(x);
            } else if (k == "root") {
                std::string reg, file;
                l >> reg >> file;
                if (reg.size() < 2 || reg[0] != 't') throw std::runtime_error("gamecase: root view " + reg);
                roots.emplace_back(uint32_t(std::stoul(reg.substr(1))), file);
            } else if (k == "sampler" || k == "vsampler") { // the pixel program's; the first stage's
                Samp x;
                x.first = k == "vsampler";
                l >> x.n >> x.filter >> x.u >> x.v >> x.w >> x.bias >> x.aniso >> x.cmp >> x.border >> x.min_lod >> x.max_lod;
                samps.push_back(x);
            }
        }
    }
    std::sort(targets.begin(), targets.end(), [](const Target& a, const Target& b) { return a.k < b.k; });
    // The programs.
    auto lower = [&](const std::string& stage) {
        e::SkeletonProgram sp;
        std::string error;
        if (!e::parse_signature(text(stage + "-sig.txt"), sp, error) || !e::parse_skeleton(text(stage + "-skeleton.txt"), sp, error))
            throw std::runtime_error("gamecase: " + stage + ": " + error);
        e::Builder::Result r = e::lower_skeleton(sp);
        if (!r.ok) throw std::runtime_error("gamecase: " + stage + ": emitter: " + r.error);
        return r;
    };
    const std::string first_stage = fs::exists(fs::path(dir) / "mesh-skeleton.txt") ? "mesh" : "vertex";
    const bool has_pixel = fs::exists(fs::path(dir) / "pixel-skeleton.txt");
    if ((first_stage == "mesh") != mesh_draw) throw std::runtime_error("gamecase: a mesh program needs `draw mesh`, and only it");
    e::Builder::Result vr = lower(first_stage), pr;
    if (has_pixel) pr = lower("pixel");
    for (const auto& v : vr.varyings)
        if (first_stage == "vertex" && v.input && v.name.rfind("SV_", 0) != 0) {
            std::printf("game case %s: cannot replay: the vertex program reads %s%u from vertex buffers, which cases do not hold yet\n",
                        fs::path(dir).filename().string().c_str(), v.name.c_str(), v.index);
            return 3;
        }
    uint32_t linked = 0, inputs = 0;
    for (const auto& c : pr.varyings) {
        if (!c.input || c.name.rfind("SV_", 0) == 0) continue;
        ++inputs;
        for (const auto& p : vr.varyings)
            if (!p.input && c.name == p.name && c.index == p.index && e::Builder::relocate(pr.spirv, c.var, p.location, p.component)) {
                ++linked;
                break;
            }
    }
    if (linked != inputs) { std::printf("gamecase: %u of %u pixel inputs found among the vertex outputs\n", linked, inputs); return 1; }
    if (const char* d = std::getenv("LARPVK_CASE_SPIRV")) { // a prefix: both modules, as linked
        for (const auto* r : {&vr, &pr}) {
            std::FILE* f = std::fopen((std::string(d) + (r == &vr ? first_stage : std::string("pixel")) + ".spv").c_str(), "wb");
            if (f) { std::fwrite(r->spirv.data(), 4, r->spirv.size(), f); std::fclose(f); }
        }
    }
    if (const char* d = std::getenv("LARPVK_CASE_SPIRV_IN")) { // debugging: modules edited by hand, same prefix
        for (auto* r : {&vr, &pr}) {
            if (r->spirv.empty()) continue;
            std::FILE* f = std::fopen((std::string(d) + (r == &vr ? first_stage : std::string("pixel")) + ".spv").c_str(), "rb");
            if (!f) continue;
            std::vector<uint32_t> w;
            uint32_t x;
            while (std::fread(&x, 4, 1, f) == 1) w.push_back(x);
            std::fclose(f);
            r->spirv = std::move(w);
        }
    }
    VkDevice dev = ctx.device();
    const auto& hp = ctx.heap_properties();
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    // Heap, list (as for compute cases) and push data.
    uint32_t top = 0;
    for (const auto& x : texs) top = std::max(top, x.slot);
    for (const auto& x : raws) top = std::max(top, x.slot);
    for (const auto& x : bufs) top = std::max(top, x.slot);
    uint32_t max_direct = 0;
    for (const auto& x : tbufs) max_direct = std::max(max_direct, x.slot);
    const uint32_t table_slot_base = max_direct + 1;
    const uint32_t positions = top + 64;
    const uint32_t slots = table_slot_base + uint32_t(texs.size() + raws.size() + bufs.size()) + 64;
    auto heap_slot_of_tex = [&](size_t n) { return uint32_t(table_slot_base + n); };
    auto heap_slot_of_raw = [&](size_t n) { return uint32_t(table_slot_base + texs.size() + n); };
    auto heap_slot_of_buf = [&](size_t n) { return uint32_t(table_slot_base + texs.size() + raws.size() + n); };
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const VkDeviceSize heap_size = VkDeviceSize(slots) * stride + hp.minResourceHeapReservedRange;
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew =
        hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    Buffer list = ctx.create_buffer(VkDeviceSize(positions) * 4, uint32_t(host)),
           shifts = ctx.create_buffer(VkDeviceSize(slots) * 4, uint32_t(host)),
           strides = ctx.create_buffer(VkDeviceSize(slots) * 4, uint32_t(host));
    std::memset(list.mapped, 0, size_t(list.size));
    std::memset(shifts.mapped, 0, size_t(shifts.size));
    std::memset(strides.mapped, 0, size_t(strides.size));
    for (size_t n = 0; n < texs.size(); ++n) static_cast<uint32_t*>(list.mapped)[texs[n].slot] = heap_slot_of_tex(n);
    for (size_t n = 0; n < raws.size(); ++n) static_cast<uint32_t*>(list.mapped)[raws[n].slot] = heap_slot_of_raw(n);
    for (size_t n = 0; n < bufs.size(); ++n) static_cast<uint32_t*>(list.mapped)[bufs[n].slot] = heap_slot_of_buf(n);
    std::vector<uint8_t> push(e::Builder::kPushBytes, 0);
    for (auto [i, v] : user) std::memcpy(push.data() + 4 * i, &v, 4);
    if (std::getenv("RIG_DETAIL")) {
        for (const auto* r : {&vr, &pr}) {
            std::printf("  %s: user data %u bytes, root views", r == &vr ? first_stage.c_str() : "pixel", r->user_data_bytes);
            for (const auto& v : r->root_views) std::printf(" %s%u@%u", v.uav ? "u" : "t", v.reg, v.push_offset);
            std::printf(", samplers");
            for (uint32_t s_ : r->static_samplers) std::printf(" s%u", s_);
            std::printf(", varyings");
            for (const auto& v : r->varyings) std::printf(" %s%s%u@%u.%u", v.input ? "in:" : "out:", v.name.c_str(), v.index, v.location, v.component);
            std::printf("\n");
        }
    }
    uint32_t end = std::max(vr.user_data_bytes, pr.user_data_bytes);
    std::map<uint32_t, std::pair<bool, uint32_t>> placed; // push offset -> root view
    std::vector<Buffer> root_bufs;
    std::map<uint32_t, VkDeviceAddress> root_at;
    for (const auto& [reg, file] : roots) {
        const auto bytes_ = slurp(file);
        Buffer b = ctx.create_buffer(std::max<size_t>(bytes_.size(), 16), uint32_t(host));
        std::memset(b.mapped, 0, size_t(b.size));
        std::memcpy(b.mapped, bytes_.data(), bytes_.size());
        root_at[reg] = b.address;
        root_bufs.push_back(b);
    }
    for (const auto* r : {&vr, &pr})
        for (const auto& v : r->root_views) {
            const Buffer* b = !v.uav && v.reg == 252 ? &list : !v.uav && v.reg == 253 ? &shifts : !v.uav && v.reg == 255 ? &strides : nullptr;
            if (!b && !v.uav && root_at.count(v.reg)) {
                placed.emplace(v.push_offset, std::make_pair(v.uav, v.reg));
                std::memcpy(push.data() + v.push_offset, &root_at[v.reg], 8);
                end = std::max(end, v.push_offset + 8);
                continue;
            }
            if (!b) { std::printf("gamecase: root view %s%u not in cases yet\n", v.uav ? "u" : "t", v.reg); return 1; }
            const auto [it, fresh] = placed.emplace(v.push_offset, std::make_pair(v.uav, v.reg));
            if (!fresh && it->second != std::make_pair(v.uav, v.reg)) { std::printf("gamecase: the stages' push layouts differ\n"); return 1; }
            std::memcpy(push.data() + v.push_offset, &b->address, 8);
            end = std::max(end, v.push_offset + 8);
        }
    push.resize(std::max<uint32_t>(end, 4));
    // Constant blocks.
    std::vector<Buffer> raw_bufs;
    std::vector<VkDeviceAddressRangeEXT> ranges;
    for (size_t n = 0; n < raws.size(); ++n) {
        const auto bytes_ = slurp(raws[n].file);
        Buffer b = ctx.create_buffer(std::max<size_t>((bytes_.size() + 15) / 16 * 16, 16), uint32_t(host)) /* the view's range is whole 16-byte words */;
        std::memset(b.mapped, 0, size_t(b.size));
        std::memcpy(b.mapped, bytes_.data(), bytes_.size());
        static_cast<uint32_t*>(strides.mapped)[heap_slot_of_raw(n)] = 1;
        ranges.push_back({b.address, (bytes_.size() + 15) / 16 * 16});
        raw_bufs.push_back(b);
    }
    std::vector<Buffer> tbuf_bufs;
    std::vector<VkTexelBufferDescriptorInfoEXT> tbuf_infos;
    std::vector<VkDeviceAddressRangeEXT> tbuf_raw;
    std::vector<std::pair<uint32_t, bool>> tbuf_slots; // (heap_slot, is_raw)
    tbuf_infos.reserve(bufs.size() + tbufs.size());
    tbuf_raw.reserve(bufs.size() + tbufs.size());
    auto add_tbuf = [&](const TBuf& x, uint32_t heap_slot) {
        const auto bytes_ = slurp(x.file);
        if (x.dxgi == 0) { // a raw view: a storage buffer of whole 16-byte words
            const VkDeviceSize sz = std::max<size_t>((bytes_.size() + 15) / 16 * 16, 16);
            Buffer b = ctx.create_buffer(sz, uint32_t(host));
            std::memset(b.mapped, 0, size_t(b.size));
            std::memcpy(b.mapped, bytes_.data(), bytes_.size());
            tbuf_raw.push_back({b.address, sz});
            if (heap_slot < slots) static_cast<uint32_t*>(strides.mapped)[heap_slot] = 1;
            tbuf_infos.push_back({VK_STRUCTURE_TYPE_TEXEL_BUFFER_DESCRIPTOR_INFO_EXT});
            tbuf_bufs.push_back(b);
            tbuf_slots.push_back({heap_slot, true});
            return;
        }
        const t::Format f = t::format(x.dxgi);
        if (f.vk == VK_FORMAT_UNDEFINED || f.block != 1 || f.bytes == 0) throw std::runtime_error("gamecase: typed buffer format " + std::to_string(x.dxgi));
        Buffer b = ctx.create_buffer(std::max<size_t>(bytes_.size(), 16), uint32_t(host));
        std::memset(b.mapped, 0, size_t(b.size));
        std::memcpy(b.mapped, bytes_.data(), bytes_.size());
        if (heap_slot < slots) static_cast<uint32_t*>(strides.mapped)[heap_slot] = uint32_t(f.bytes) | t::view_kind_bits(x.dxgi);
        VkTexelBufferDescriptorInfoEXT ti{VK_STRUCTURE_TYPE_TEXEL_BUFFER_DESCRIPTOR_INFO_EXT};
        ti.format = f.vk;
        ti.addressRange = {b.address, bytes_.size() / f.bytes * f.bytes};
        tbuf_infos.push_back(ti);
        tbuf_raw.push_back({});
        tbuf_bufs.push_back(b);
        tbuf_slots.push_back({heap_slot, false});
    };
    for (size_t n = 0; n < bufs.size(); ++n) add_tbuf(bufs[n], heap_slot_of_buf(n));
    for (const auto& x : tbufs) add_tbuf(x, x.slot);
    auto is_depth_vk = [](VkFormat vk) {
        return vk == VK_FORMAT_D16_UNORM || vk == VK_FORMAT_D32_SFLOAT ||
               vk == VK_FORMAT_D24_UNORM_S8_UINT || vk == VK_FORMAT_D32_SFLOAT_S8_UINT;
    };
    auto has_stencil_vk = [](VkFormat vk) {
        return vk == VK_FORMAT_D24_UNORM_S8_UINT || vk == VK_FORMAT_D32_SFLOAT_S8_UINT;
    };
    auto barrier_aspect = [&](VkFormat vk) -> VkImageAspectFlags {
        if (!is_depth_vk(vk)) return VK_IMAGE_ASPECT_COLOR_BIT;
        return VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil_vk(vk) ? VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT) : 0u);
    };
    auto copy_texel_bytes = [&](const t::Format& f) -> uint32_t {
        if (f.vk == VK_FORMAT_D32_SFLOAT_S8_UINT) return 4;
        return f.bytes;
    };
    // Images: textures to sample, and targets.
    struct Img { VkImage image = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; VkImageViewCreateInfo vci{}; VkImageDescriptorInfoEXT info{}; VkFormat vk = VK_FORMAT_UNDEFINED; };
    auto make_image = [&](uint32_t dxgi, uint32_t w, uint32_t h, VkImageUsageFlags usage, uint32_t slices = 1, uint32_t layers = 1) {
        const t::Format f = t::format(dxgi);
        const bool allow_bc = (usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0 && !(usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        if (f.vk == VK_FORMAT_UNDEFINED || (f.block != 1 && !(allow_bc && f.block == 4)))
            throw std::runtime_error("gamecase: format " + std::to_string(dxgi));
        Img m;
        m.vk = f.vk;
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = slices > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        ici.format = f.vk;
        ici.extent = {w, h, slices};
        ici.mipLevels = 1;
        ici.arrayLayers = layers;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        rig::check(vkCreateImage(dev, &ici, nullptr, &m.image), "vkCreateImage");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, m.image, &req);
        int dl = -1;
        for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount && dl < 0; ++i)
            if ((req.memoryTypeBits & (1u << i)) && (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                dl = int(i);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(dl);
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &m.mem), "vkAllocateMemory");
        rig::check(vkBindImageMemory(dev, m.image, m.mem, 0), "vkBindImageMemory");
        m.vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        m.vci.image = m.image;
        m.vci.viewType = slices > 1 ? VK_IMAGE_VIEW_TYPE_3D : layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        m.vci.format = f.vk;
        m.vci.subresourceRange = {is_depth_vk(f.vk) ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),
                                  0, 1, 0, layers};
        return m;
    };
    std::vector<Img> timgs, rimgs;
    std::vector<Buffer> staging;
    for (const auto& x : texs) {
        Img m = make_image(x.dxgi, x.w, x.h, VK_IMAGE_USAGE_SAMPLED_BIT, x.depth, x.layers);
        m.info = {VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT};
        m.info.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        timgs.push_back(m);
        const auto data = slurp(x.file);
        Buffer b = ctx.create_buffer(data.size(), uint32_t(host));
        std::memcpy(b.mapped, data.data(), data.size());
        // Debugging: LARPVK_CASE_FILL=<byte> fills every texture with it.
        if (const char* fill = std::getenv("LARPVK_CASE_FILL")) std::memset(b.mapped, int(std::strtoul(fill, nullptr, 0)), data.size());
        staging.push_back(b);
    }
    for (auto& m : timgs) m.info.pView = &m.vci;
    std::vector<VkFormat> formats;
    for (const auto& x : targets) {
        Img m = make_image(x.dxgi, x.w, x.h, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        rig::check(vkCreateImageView(dev, &m.vci, nullptr, &m.view), "vkCreateImageView");
        rimgs.push_back(m);
        formats.push_back(t::format(x.dxgi).vk);
    }
    auto barrier = [](VkCommandBuffer cb, VkImage im, VkImageLayout from, VkImageLayout to,
                      VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = im;
        b.subresourceRange = {aspect, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb, &dep);
    };
    // Descriptors.
    std::vector<VkResourceDescriptorInfoEXT> infos;
    std::vector<VkHostAddressRangeEXT> dsts;
    auto size_of = [&](VkDescriptorType ty) { return size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), ty)); };
    for (size_t n = 0; n < texs.size(); ++n) {
        VkResourceDescriptorInfoEXT i{VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
        i.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        i.data.pImage = &timgs[n].info;
        infos.push_back(i);
        dsts.push_back({base + VkDeviceSize(heap_slot_of_tex(n)) * stride, size_of(i.type)});
    }
    for (size_t n = 0; n < raws.size(); ++n) {
        VkResourceDescriptorInfoEXT i{VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
        i.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        i.data.pAddressRange = &ranges[n];
        infos.push_back(i);
        dsts.push_back({base + VkDeviceSize(heap_slot_of_raw(n)) * stride, size_of(i.type)});
    }
    for (size_t n = 0; n < tbuf_slots.size(); ++n) {
        VkResourceDescriptorInfoEXT i{VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
        if (tbuf_slots[n].second) {
            i.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            i.data.pAddressRange = &tbuf_raw[n];
        } else {
            i.type = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
            i.data.pTexelBuffer = &tbuf_infos[n];
        }
        infos.push_back(i);
        dsts.push_back({base + VkDeviceSize(tbuf_slots[n].first) * stride, size_of(i.type)});
    }
    if (!infos.empty())
        rig::check(vkWriteResourceDescriptorsEXT(dev, uint32_t(infos.size()), infos.data(), dsts.data()), "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = VkDeviceSize(slots) * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;
    // Immediate samplers: embedded, from the fork's static sampler values.
    const t::SamplerLimits limits{ctx.properties().limits.maxSamplerLodBias, ctx.properties().limits.maxSamplerAnisotropy};
    std::vector<VkSamplerCreateInfo> sci(samps.size());
    std::vector<VkSamplerReductionModeCreateInfo> red(samps.size());
    for (size_t n = 0; n < samps.size(); ++n) {
        const Samp& x = samps[n];
        t::D3D12SamplerDesc d{};
        d.filter = x.filter;
        d.address_u = x.u;
        d.address_v = x.v;
        d.address_w = x.w;
        d.mip_lod_bias = x.bias;
        d.max_anisotropy = x.aniso;
        d.comparison_func = x.cmp;
        const float borders[3][4] = {{0, 0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1, 1}};
        for (int c = 0; c < 4; ++c) d.border_color[c] = borders[std::min<uint32_t>(x.border, 2)][c];
        d.min_lod = x.min_lod;
        d.max_lod = x.max_lod;
        const t::Sampler ts = t::sampler_from_d3d12(d, limits);
        sci[n] = ts.info;
        if (ts.reduction != VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE) {
            red[n] = {VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO};
            red[n].reductionMode = ts.reduction;
            sci[n].pNext = &red[n];
        }
        if (ts.custom_border) { std::printf("gamecase: sampler s%u has a custom border\n", x.n); return 1; }
    }
    auto mappings = [&](const e::Builder::Result& r, bool first) {
        std::vector<VkDescriptorSetAndBindingMappingEXT> maps;
        for (uint32_t reg : r.static_samplers) {
            size_t n = 0;
            while (n < samps.size() && (samps[n].n != reg || samps[n].first != first)) ++n;
            if (n == samps.size()) throw std::runtime_error("gamecase: the case has no sampler s" + std::to_string(reg));
            VkDescriptorSetAndBindingMappingEXT m{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT};
            m.descriptorSet = 0;
            m.firstBinding = reg;
            m.bindingCount = 1;
            m.resourceMask = VK_SPIRV_RESOURCE_TYPE_SAMPLER_BIT_EXT;
            m.source = VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT;
            m.sourceData.constantOffset.pEmbeddedSampler = &sci[n];
            maps.push_back(m);
        }
        return maps;
    };
    const auto vmaps = mappings(vr, true), pmaps = mappings(pr, false);
    const VkDeviceSize sreserved = hp.minSamplerHeapReservedRangeWithEmbedded;
    const VkDeviceSize sheap_size = 16 * hp.samplerDescriptorSize + sreserved;
    Buffer sheap_mem = ctx.create_buffer(sheap_size + hp.samplerHeapAlignment, uint32_t(host));
    const VkDeviceSize sskew =
        hp.samplerHeapAlignment ? (hp.samplerHeapAlignment - sheap_mem.address % hp.samplerHeapAlignment) % hp.samplerHeapAlignment : 0;
    VkBindHeapInfoEXT sbind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    sbind.heapRange = {sheap_mem.address + sskew, sheap_size};
    sbind.reservedRangeOffset = 16 * hp.samplerDescriptorSize;
    sbind.reservedRangeSize = sreserved;
    // The pipeline.
    VkPipelineColorBlendAttachmentState bs{};
    Context::GraphicsCaseExtra extra{};
    {
        t::D3D12Blend db{};
        db.independent_blend = blends.empty() ? 0 : 1;
        std::vector<uint32_t> fmts;
        for (size_t n = 0; n < targets.size() && n < 8; ++n) {
            auto& d = db.targets[n];
            const auto it = blends.find(targets[n].k);
            if (it != blends.end()) {
                const auto& b = it->second;
                d.blend_enable = int32_t(b[0]);
                d.src_blend = b[1], d.dest_blend = b[2], d.blend_op = b[3];
                d.src_blend_alpha = b[4], d.dest_blend_alpha = b[5], d.blend_op_alpha = b[6];
                d.write_mask = uint8_t(b[7]);
            } else {
                d.blend_enable = int32_t(blend[0]);
                d.src_blend = d.src_blend_alpha = blend[1];
                d.dest_blend = d.dest_blend_alpha = blend[2];
                d.blend_op = d.blend_op_alpha = blend[3];
                d.write_mask = uint8_t(blend[4]);
            }
            fmts.push_back(targets[n].dxgi);
        }
        if (!fmts.empty()) {
            const auto made = t::blend_state(db, fmts);
            bs = made.attachments[0];
            extra.blends.assign(made.attachments.begin(), made.attachments.begin() + std::ptrdiff_t(fmts.size()));
            if (made.needs_dual_source && !pr.spirv.empty())
                e::Builder::patch_dual_source_blend(pr.spirv);
        }
    }
    const VkCullModeFlags cm = cull == 2 ? VK_CULL_MODE_FRONT_BIT : cull == 3 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    const VkFrontFace ff = front_ccw ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    // The depth target: D3D's typeless and depth formats as Vulkan's depth formats.
    auto depth_vk = [](uint32_t dxgi) {
        switch (dxgi) {
        case 53: case 55: case 56: return VK_FORMAT_D16_UNORM;
        case 39: case 40: case 41: return VK_FORMAT_D32_SFLOAT;
        case 19: case 20: case 21: return VK_FORMAT_D32_SFLOAT_S8_UINT;
        default: return VK_FORMAT_UNDEFINED;
        }
    };
    const uint32_t depth_bytes = depth.dxgi == 53 || depth.dxgi == 55 || depth.dxgi == 56 ? 2 : 4;
    extra.mesh = mesh_draw;
    if (!depth.before.empty()) {
        extra.depth_format = depth_vk(depth.dxgi);
        if (extra.depth_format == VK_FORMAT_UNDEFINED) { std::printf("gamecase: depth format %u not taken yet\n", depth.dxgi); return 3; }
        extra.depth_test = depth_test != 0;
        extra.depth_write = depth_write != 0;
        extra.depth_op = VkCompareOp(std::clamp<uint32_t>(depth_func, 1, 8) - 1);
        extra.depth_bias = depth_bias;
        extra.depth_bias_clamp = depth_clamp;
        extra.depth_bias_slope = depth_slope;
        extra.depth_clip = depth_clip != 0;
    }
    auto pipe = ctx.create_graphics_case(vr.spirv, pr.spirv, vmaps, pmaps, formats, cm, ff, bs, extra);
    // The depth image.
    VkImage dimage = VK_NULL_HANDLE;
    VkDeviceMemory dmem = VK_NULL_HANDLE;
    VkImageView dview = VK_NULL_HANDLE;
    Buffer dback{};
    if (extra.depth_format != VK_FORMAT_UNDEFINED) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = extra.depth_format;
        ici.extent = {depth.w, depth.h, 1};
        ici.mipLevels = ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        rig::check(vkCreateImage(dev, &ici, nullptr, &dimage), "vkCreateImage (depth)");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, dimage, &req);
        int dl = -1;
        for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount && dl < 0; ++i)
            if ((req.memoryTypeBits & (1u << i)) && (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                dl = int(i);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(dl);
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &dmem), "vkAllocateMemory (depth)");
        rig::check(vkBindImageMemory(dev, dimage, dmem, 0), "vkBindImageMemory (depth)");
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = dimage;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = extra.depth_format;
        vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        rig::check(vkCreateImageView(dev, &vci, nullptr, &dview), "vkCreateImageView (depth)");
        dback = ctx.create_buffer(VkDeviceSize(depth.pitch) * depth.h, uint32_t(host));
        const auto before = slurp(depth.before);
        std::memcpy(dback.mapped, before.data(), std::min<size_t>(before.size(), size_t(dback.size)));
    }
    auto depth_barrier = [&](VkCommandBuffer cb, VkImageLayout from, VkImageLayout to) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = dimage;
        b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT | (extra.depth_format == VK_FORMAT_D32_SFLOAT_S8_UINT ? uint32_t(VK_IMAGE_ASPECT_STENCIL_BIT) : 0u), 0, 1, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb, &dep);
    };
    auto depth_region = [&] {
        VkBufferImageCopy region{};
        region.bufferRowLength = depth.pitch / depth_bytes;
        region.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        region.imageExtent = {depth.w, depth.h, 1};
        return region;
    };
    // Record: uploads, targets to the sentinel, the draw, readback.
    std::vector<Buffer> backs;
    for (const auto& x : targets) backs.push_back(ctx.create_buffer(VkDeviceSize(x.pitch) * x.h, uint32_t(host)));
    const auto t0 = std::chrono::steady_clock::now();
    ctx.submit([&](VkCommandBuffer cb) {
        for (size_t n = 0; n < texs.size(); ++n) {
            const t::Format f = t::format(texs[n].dxgi);
            const VkImageAspectFlags bar_asp = barrier_aspect(f.vk);
            const VkImageAspectFlags copy_asp = is_depth_vk(f.vk) ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)
                                                                  : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT);
            barrier(cb, timgs[n].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, bar_asp);
            VkBufferImageCopy region{};
            region.bufferRowLength = (texs[n].pitch / copy_texel_bytes(f)) * f.block;
            region.bufferImageHeight = f.block > 1 ? ((texs[n].h + f.block - 1) / f.block) * f.block : texs[n].h;
            region.imageSubresource = {copy_asp, 0, 0, texs[n].layers};
            region.imageExtent = {texs[n].w, texs[n].h, texs[n].depth};
            vkCmdCopyBufferToImage(cb, staging[n].buffer, timgs[n].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            barrier(cb, timgs[n].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, bar_asp);
        }
        std::vector<VkRenderingAttachmentInfo> atts;
        for (size_t n = 0; n < targets.size(); ++n) {
            barrier(cb, rimgs[n].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            std::memset(backs[n].mapped, 0xcd, size_t(backs[n].size));
            if (!targets[n].before.empty()) { // the target as the draw found it
                const auto before = slurp(targets[n].before);
                std::memcpy(backs[n].mapped, before.data(), std::min<size_t>(before.size(), size_t(backs[n].size)));
            }
            VkBufferImageCopy region{};
            region.bufferRowLength = targets[n].pitch / t::format(targets[n].dxgi).bytes;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {targets[n].w, targets[n].h, 1};
            vkCmdCopyBufferToImage(cb, backs[n].buffer, rimgs[n].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            barrier(cb, rimgs[n].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            a.imageView = rimgs[n].view;
            a.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            atts.push_back(a);
        }
        VkRenderingAttachmentInfo datt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        if (dimage) {
            depth_barrier(cb, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            const VkBufferImageCopy region = depth_region();
            vkCmdCopyBufferToImage(cb, dback.buffer, dimage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            depth_barrier(cb, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
            datt.imageView = dview;
            datt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            datt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            datt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        }
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = targets.empty() ? VkRect2D{{0, 0}, {depth.w, depth.h}} : VkRect2D{{0, 0}, {targets[0].w, targets[0].h}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = uint32_t(atts.size());
        ri.pColorAttachments = atts.data();
        if (dimage) ri.pDepthAttachment = &datt;
        vkCmdBeginRendering(cb, &ri);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe.pipeline);
        vkCmdBindResourceHeapEXT(cb, &bind);
        vkCmdBindSamplerHeapEXT(cb, &sbind);
        VkPushDataInfoEXT pd{VK_STRUCTURE_TYPE_PUSH_DATA_INFO_EXT};
        pd.data = {push.data(), push.size()};
        vkCmdPushDataEXT(cb, &pd);
        // D3D's viewport: y down, so a negative height from the bottom edge.
        const VkViewport vp{viewport[0], viewport[1] + viewport[3], viewport[2], -viewport[3], viewport[4], viewport[5]};
        vkCmdSetViewport(cb, 0, 1, &vp);
        const VkRect2D sc{{scissor[0], scissor[1]}, {uint32_t(scissor[2] - scissor[0]), uint32_t(scissor[3] - scissor[1])}};
        vkCmdSetScissor(cb, 0, 1, &sc);
        if (mesh_draw) vkCmdDrawMeshTasksEXT(cb, groups[0], groups[1], groups[2]);
        else vkCmdDraw(cb, draw[0], draw[1], draw[2], draw[3]);
        vkCmdEndRendering(cb);
        if (dimage) {
            depth_barrier(cb, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            const VkBufferImageCopy region = depth_region();
            vkCmdCopyImageToBuffer(cb, dimage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dback.buffer, 1, &region);
        }
        for (size_t n = 0; n < targets.size(); ++n) {
            barrier(cb, rimgs[n].image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region{};
            region.bufferRowLength = targets[n].pitch / t::format(targets[n].dxgi).bytes;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {targets[n].w, targets[n].h, 1};
            vkCmdCopyImageToBuffer(cb, rimgs[n].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, backs[n].buffer, 1, &region);
        }
    });
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    // Compare.
    uint32_t bad_total = 0, unwritten_total = 0;
    // What the game's draw changed, where the case has the outputs from before
    // it: a draw that changed nothing "matches" whatever we do.
    uint64_t changed_total = 0;
    bool changed_known = true;
    const char* save = std::getenv("LARPVK_CASE_SAVE"); // a prefix: our targets as raw files
    for (size_t n = 0; n < targets.size(); ++n) {
        const auto& x = targets[n];
        const auto want = slurp(x.file);
        const auto* got = static_cast<const uint8_t*>(backs[n].mapped);
        const uint32_t texel = t::format(x.dxgi).bytes;
        uint32_t bad = 0, unwritten = 0, maxdiff = 0;
        std::vector<uint8_t> sentinel(texel, 0xcd);
        for (uint32_t y = uint32_t(std::max(0, scissor[1])); y < std::min<uint32_t>(x.h, uint32_t(scissor[3])); ++y)
            for (uint32_t px = uint32_t(std::max(0, scissor[0])); px < std::min<uint32_t>(x.w, uint32_t(scissor[2])); ++px) {
                const size_t i = size_t(y) * x.pitch + size_t(px) * texel;
                if (std::memcmp(got + i, sentinel.data(), texel) == 0) ++unwritten;
                if (std::memcmp(got + i, want.data() + i, texel) != 0) {
                    for (uint32_t b = 0; b < texel; ++b) maxdiff = std::max<uint32_t>(maxdiff, uint32_t(std::abs(int(got[i + b]) - int(want[i + b]))));
                    if (bad++ < 3) {
                        std::printf("  target %u pixel %u,%u: got ", x.k, px, y);
                        for (uint32_t b = texel; b-- > 0;) std::printf("%02x", got[i + b]);
                        std::printf(", the game ");
                        for (uint32_t b = texel; b-- > 0;) std::printf("%02x", want[i + b]);
                        std::printf("\n");
                    }
                }
            }
        uint32_t game_changed = 0;
        if (x.before.empty()) {
            changed_known = false;
        } else {
            const auto was = slurp(x.before);
            for (uint32_t y = 0; y < x.h; ++y) // visible texels only: rows have padding up to the pitch
                for (uint32_t px = 0; px < x.w; ++px) {
                    const size_t i = size_t(y) * x.pitch + size_t(px) * texel;
                    if (i + texel <= std::min(was.size(), want.size()) && std::memcmp(was.data() + i, want.data() + i, texel) != 0) ++game_changed;
                }
            changed_total += game_changed;
        }
        std::printf("  target %u: %ux%u, format %u: %u pixels differ from the game's (largest byte difference %u), %u left unwritten",
                    x.k, x.w, x.h, x.dxgi, bad, maxdiff, unwritten);
        if (x.before.empty()) std::printf("\n");
        else std::printf("; the game's draw changed %u\n", game_changed);
        if (save) {
            std::FILE* f = std::fopen((std::string(save) + std::to_string(x.k) + ".bin").c_str(), "wb");
            if (f) { std::fwrite(got, 1, size_t(backs[n].size), f); std::fclose(f); }
        }
        bad_total += bad;
        unwritten_total += unwritten;
    }
    if (dimage) { // the depth target, compared as the game's bytes
        const auto want = slurp(depth.after);
        const auto* got = static_cast<const uint8_t*>(dback.mapped);
        uint32_t bad = 0, maxd = 0, changed = 0;
        const auto before = slurp(depth.before);
        for (uint32_t y = 0; y < depth.h; ++y)
            for (uint32_t x = 0; x < depth.w; ++x) {
                const size_t i = size_t(y) * depth.pitch + size_t(x) * depth_bytes;
                if (i + depth_bytes > want.size()) continue;
                if (i + depth_bytes <= before.size() && std::memcmp(want.data() + i, before.data() + i, depth_bytes) != 0) ++changed;
                if (std::memcmp(got + i, want.data() + i, depth_bytes) != 0) {
                    uint32_t g = 0, w_ = 0;
                    std::memcpy(&g, got + i, depth_bytes);
                    std::memcpy(&w_, want.data() + i, depth_bytes);
                    maxd = std::max(maxd, g > w_ ? g - w_ : w_ - g);
                    if (bad++ < 3) std::printf("  depth texel %u,%u: got %0*x, the game %0*x\n", x, y, int(2 * depth_bytes), g, int(2 * depth_bytes), w_);
                }
            }
        std::printf("  depth: %ux%u, format %u: %u texels differ from the game's (largest difference %u in the raw bits); the game's draw changed %u\n",
                    depth.w, depth.h, depth.dxgi, bad, maxd, changed);
        if (save) {
            std::FILE* fp = std::fopen((std::string(save) + "depth.bin").c_str(), "wb");
            if (fp) { std::fwrite(got, 1, size_t(dback.size), fp); std::fclose(fp); }
        }
        bad_total += bad;
        changed_total += changed;
    }
    std::printf("game case %s (draw %s, %u+%u words of SPIR-V, %u vertices, %.1f ms with uploads): %s\n",
                fs::path(dir).filename().string().c_str(), program.c_str(), unsigned(vr.spirv.size()), unsigned(pr.spirv.size()),
                draw[0] * draw[1], ms,
                bad_total                         ? "DIFFERS"
                : changed_known && !changed_total ? "checks nothing (the game's draw changed no output)"
                                                  : "matches the game bit for bit");
    if (dimage) {
        vkDestroyImageView(dev, dview, nullptr);
        vkDestroyImage(dev, dimage, nullptr);
        vkFreeMemory(dev, dmem, nullptr);
        ctx.destroy(dback);
    }
    ctx.destroy(pipe);
    for (auto& m : timgs) { vkDestroyImage(dev, m.image, nullptr); vkFreeMemory(dev, m.mem, nullptr); }
    for (auto& m : rimgs) { vkDestroyImageView(dev, m.view, nullptr); vkDestroyImage(dev, m.image, nullptr); vkFreeMemory(dev, m.mem, nullptr); }
    for (auto& b : staging) ctx.destroy(b);
    for (auto& b : backs) ctx.destroy(b);
    for (auto& b : raw_bufs) ctx.destroy(b);
    for (auto& b : tbuf_bufs) ctx.destroy(b);
    for (auto& b : root_bufs) ctx.destroy(b);
    ctx.destroy(list);
    ctx.destroy(shifts);
    ctx.destroy(strides);
    ctx.destroy(heap_mem);
    ctx.destroy(sheap_mem);
    (void)unwritten_total;
    return bad_total ? 1 : 0;
}


// W2, real programs: one execution of a game program, captured by the
// probe build of the fork and turned into a case folder by
// tools/game-case/extract.py (format there), replayed on our path. The
// skeleton is lowered by our emitter; user data and the fork's layer
// tables (t252 as the identity list, t253 shifts 0, t255 strides) go in
// push data where the emitter puts them; each captured view sits at its
// title slot in the heap (S1: title slot k is heap slot k). The result is
// compared bit for bit with what the game produced under the fork.
// LARPVK_CASE_MUTATE=1 changes every raw view's bytes first: the
// comparison must then fail.
} // namespace

int gamecase(Context& ctx, const std::string& dir) {
    if (std::filesystem::exists(std::filesystem::path(dir) / "pixel-skeleton.txt") ||
        std::filesystem::exists(std::filesystem::path(dir) / "mesh-skeleton.txt"))
        return gamecase_draw(ctx, dir);
    namespace e = larpvk::emit;
    namespace t = larpvk::translate;
    namespace fs = std::filesystem;
    auto slurp = [&](const std::string& name) {
        std::FILE* f = std::fopen((fs::path(dir) / name).string().c_str(), "rb");
        if (!f) throw std::runtime_error("gamecase: cannot read " + name);
        std::vector<uint8_t> v;
        uint8_t buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) v.insert(v.end(), buf, buf + n);
        std::fclose(f);
        return v;
    };
    auto text = [&](const std::string& name) {
        const auto v = slurp(name);
        std::string s(v.begin(), v.end());
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        return s;
    };
    if (!ctx.descriptor_heap_supported()) { std::printf("gamecase: needs descriptor heaps\n"); return 77; }
    // The case.
    struct Image { uint32_t slot, dxgi, w, h, pitch; std::string in, out; bool sampled; uint32_t d = 1, layers = 1; };
    struct Raw { uint32_t slot; std::string file; };
    struct TBuf { uint32_t slot, dxgi; std::string file; bool direct = false; };
    uint32_t groups[3] = {1, 1, 1};
    std::map<uint32_t, uint32_t> user;
    std::vector<Image> images;
    std::vector<Raw> raws;
    std::vector<TBuf> bufs;  // table-mapped typed buffer views (`buf <slot> <dxgi> <file>`)
    std::vector<TBuf> tbufs; // directly indexed heap buffer views (`tbuf <heap_slot> <dxgi> <file>`)
    std::vector<std::pair<uint32_t, std::string>> roots; // root SRVs (`root t<reg> <file>`)
    std::string program;
    {
        const std::string all = text("case.txt");
        size_t at = 0;
        while (at < all.size()) {
            size_t end = all.find('\n', at);
            if (end == std::string::npos) end = all.size();
            const std::string line = all.substr(at, end - at);
            at = end + 1;
            char word[32] = {}, a[256] = {}, b[256] = {};
            unsigned x = 0, y = 0, z = 0, w = 0;
            if (std::sscanf(line.c_str(), "%31s", word) != 1) continue;
            const std::string k = word;
            if (k == "program") program = line.substr(8);
            else if (k == "groups") std::sscanf(line.c_str(), "groups %u %u %u", &groups[0], &groups[1], &groups[2]);
            else if (k == "user") {
                std::sscanf(line.c_str(), "user %u %x", &x, &y);
                user[x] = y;
            } else if (k == "image" || k == "texture") {
                unsigned slot = 0, fmt = 0, iw = 0, ih = 0, pitch = 0;
                const int got = std::sscanf(line.c_str(), "%*s %u %u %u %u %u %255s %255s", &slot, &fmt, &iw, &ih, &pitch, a, b);
                if (got < (k == "image" ? 7 : 6)) { std::printf("gamecase: bad line: %s\n", line.c_str()); return 1; }
                images.push_back({slot, fmt, iw, ih, pitch, a, k == "image" ? b : "", k == "texture"});
                if (const char* dp = std::strstr(line.c_str(), " depth ")) images.back().d = unsigned(std::atoi(dp + 7));
                if (const char* lp = std::strstr(line.c_str(), " layers ")) images.back().layers = unsigned(std::atoi(lp + 8));
                (void)w;
                (void)z;
            } else if (k == "raw" && std::sscanf(line.c_str(), "raw %u %255s", &x, a) == 2) raws.push_back({x, a});
            else if (k == "buf" && std::sscanf(line.c_str(), "buf %u %u %255s", &x, &y, a) == 3) bufs.push_back({x, y, a, false});
            else if (k == "tbuf" && std::sscanf(line.c_str(), "tbuf %u %u %255s", &x, &y, a) == 3) tbufs.push_back({x, y, a, true});
            else if (k == "root" && std::sscanf(line.c_str(), "root t%u %255s", &x, a) == 2) roots.push_back({x, a});
        }
    }
    // Our module, with where the emitter put user data and root views.
    e::SkeletonProgram sp;
    std::string error;
    if (!e::parse_signature(text("sig.txt"), sp, error) || !e::parse_skeleton(text("skeleton.txt"), sp, error)) {
        std::printf("gamecase: %s\n", error.c_str());
        return 1;
    }
    const e::Builder::Result r = e::lower_skeleton(sp);
    if (!r.ok) { std::printf("gamecase: emitter: %s\n", r.error.c_str()); return 1; }
    if (!r.static_samplers.empty()) { std::printf("gamecase: immediate samplers not handled yet\n"); return 1; }
    VkDevice dev = ctx.device();
    const auto& hp = ctx.heap_properties();
    const int host = ctx.find_memory_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    uint32_t top = 0;
    for (const auto& i : images) top = std::max(top, i.slot);
    for (const auto& i : raws) top = std::max(top, i.slot);
    for (const auto& i : bufs) top = std::max(top, i.slot);
    uint32_t max_direct = 0;
    for (const auto& i : tbufs) max_direct = std::max(max_direct, i.slot);
    // The table's positions (`ud / 32 + entry`) index the fork's list,
    // t252, which names the heap slot of each. Positions run past a
    // million in play, beyond the 2^20 slots heaps give here, so the list
    // maps them to a few slots starting above any direct `tbuf` heap slot;
    // every other position maps to slot 0, left empty (null).
    const uint32_t table_slot_base = max_direct + 1;
    const uint32_t positions = top + 64;
    const uint32_t slots = table_slot_base + uint32_t(images.size() + raws.size() + bufs.size()) + 64;
    auto heap_slot_of_image = [&](size_t n) { return uint32_t(table_slot_base + n); };
    auto heap_slot_of_raw = [&](size_t n) { return uint32_t(table_slot_base + images.size() + n); };
    auto heap_slot_of_buf = [&](size_t n) { return uint32_t(table_slot_base + images.size() + raws.size() + n); };
    const VkDeviceSize stride = std::max(hp.imageDescriptorSize, hp.bufferDescriptorSize);
    const VkDeviceSize heap_size = VkDeviceSize(slots) * stride + hp.minResourceHeapReservedRange;
    Buffer heap_mem = ctx.create_buffer(heap_size + hp.resourceHeapAlignment, uint32_t(host));
    const VkDeviceSize skew =
        hp.resourceHeapAlignment ? (hp.resourceHeapAlignment - heap_mem.address % hp.resourceHeapAlignment) % hp.resourceHeapAlignment : 0;
    std::memset(heap_mem.mapped, 0, size_t(heap_mem.size));
    auto* base = static_cast<std::byte*>(heap_mem.mapped) + skew;
    // Layer tables: the list one dword per position, the others per slot.
    Buffer list = ctx.create_buffer(VkDeviceSize(positions) * 4, uint32_t(host)),
           shifts = ctx.create_buffer(VkDeviceSize(slots) * 4, uint32_t(host)),
           strides = ctx.create_buffer(VkDeviceSize(slots) * 4, uint32_t(host));
    std::memset(list.mapped, 0, size_t(list.size));
    for (size_t n = 0; n < images.size(); ++n) static_cast<uint32_t*>(list.mapped)[images[n].slot] = heap_slot_of_image(n);
    for (size_t n = 0; n < raws.size(); ++n) static_cast<uint32_t*>(list.mapped)[raws[n].slot] = heap_slot_of_raw(n);
    for (size_t n = 0; n < bufs.size(); ++n) static_cast<uint32_t*>(list.mapped)[bufs[n].slot] = heap_slot_of_buf(n);
    std::memset(shifts.mapped, 0, size_t(shifts.size));
    std::memset(strides.mapped, 0, size_t(strides.size));
    // Root buffer views (`root t<reg> <file>`).
    std::map<uint32_t, Buffer> root_bufs;
    for (const auto& [reg, file] : roots) {
        const auto bytes_ = slurp(file);
        Buffer b = ctx.create_buffer(std::max<size_t>(bytes_.size(), 16), uint32_t(host));
        std::memset(b.mapped, 0, size_t(b.size));
        std::memcpy(b.mapped, bytes_.data(), bytes_.size());
        root_bufs[reg] = b;
    }
    std::vector<uint8_t> push(e::Builder::kPushBytes, 0);
    for (auto [i, v] : user) {
        if (i >= e::Builder::kUserDataDwords) { std::printf("gamecase: user dword %u\n", i); return 1; }
        std::memcpy(push.data() + 4 * i, &v, 4);
    }
    uint32_t end = r.user_data_bytes;
    for (const auto& v : r.root_views) {
        const Buffer* b = !v.uav && v.reg == 252 ? &list : !v.uav && v.reg == 253 ? &shifts : !v.uav && v.reg == 255 ? &strides : nullptr;
        if (!b && !v.uav) {
            if (auto it = root_bufs.find(v.reg); it != root_bufs.end()) b = &it->second;
        }
        if (!b) {
            std::printf("gamecase: the program reads root view %s%u, which cases do not have yet\n", v.uav ? "u" : "t", v.reg);
            return 1;
        }
        std::memcpy(push.data() + v.push_offset, &b->address, 8);
        end = std::max(end, v.push_offset + 8);
    }
    push.resize(std::max<uint32_t>(end, 4));
    if (std::getenv("RIG_DETAIL")) {
        std::printf("  user data bytes %u, push bytes %zu, root views:", r.user_data_bytes, push.size());
        for (const auto& v : r.root_views) std::printf(" %s%u@%u", v.uav ? "u" : "t", v.reg, v.push_offset);
        std::printf("\n");
    }
    // Raw views: their bytes in a buffer each.
    std::vector<Buffer> raw_bufs;
    std::vector<VkDeviceAddressRangeEXT> ranges;
    // LARPVK_CASE_MUTATE=1: flip every dword's bit 23; =all: every bit;
    // =zero: zeros; =two: every dword the integer 2. (A size used only as
    // an upper clamp, UMin(x, size - 1), changes nothing when raised or
    // zeroed, since 0 - 1 wraps: 2 makes such clamps bind.)
    const char* mutate = std::getenv("LARPVK_CASE_MUTATE");
    for (const auto& rv : raws) {
        auto bytes_ = slurp(rv.file);
        if (mutate && std::string(mutate) == "all")
            for (auto& x : bytes_) x = uint8_t(~x);
        else if (mutate && std::string(mutate) == "zero")
            std::fill(bytes_.begin(), bytes_.end(), uint8_t(0));
        else if (mutate && std::string(mutate) == "two")
            for (size_t i = 0; i + 4 <= bytes_.size(); i += 4) { const uint32_t two = 2; std::memcpy(&bytes_[i], &two, 4); }
        else if (mutate)
            for (size_t i = 0; i + 4 <= bytes_.size(); i += 4) bytes_[i + 2] ^= 0x80; // every dword's bit 23
        Buffer b = ctx.create_buffer(std::max<size_t>((bytes_.size() + 15) / 16 * 16, 16), uint32_t(host)) /* the view's range is whole 16-byte words */;
        std::memset(b.mapped, 0, size_t(b.size));
        std::memcpy(b.mapped, bytes_.data(), bytes_.size());
        static_cast<uint32_t*>(strides.mapped)[heap_slot_of_raw(raw_bufs.size())] = 1;
        ranges.push_back({b.address, (bytes_.size() + 15) / 16 * 16});
        raw_bufs.push_back(b);
    }
    // Typed (and direct heap) buffer views (`buf` and `tbuf`).
    std::vector<Buffer> tbuf_bufs;
    std::vector<VkTexelBufferDescriptorInfoEXT> tbuf_infos;
    std::vector<VkDeviceAddressRangeEXT> tbuf_raw;
    std::vector<std::pair<uint32_t, bool>> tbuf_slots; // (heap_slot, is_raw)
    auto add_tbuf = [&](const TBuf& x, uint32_t heap_slot) {
        const auto bytes_ = slurp(x.file);
        if (x.dxgi == 0) {
            const VkDeviceSize sz = std::max<size_t>((bytes_.size() + 15) / 16 * 16, 16);
            Buffer b = ctx.create_buffer(sz, uint32_t(host));
            std::memset(b.mapped, 0, size_t(b.size));
            std::memcpy(b.mapped, bytes_.data(), bytes_.size());
            static_cast<uint32_t*>(strides.mapped)[heap_slot] = 1;
            tbuf_raw.push_back({b.address, sz});
            tbuf_infos.push_back({VK_STRUCTURE_TYPE_TEXEL_BUFFER_DESCRIPTOR_INFO_EXT});
            tbuf_bufs.push_back(b);
            tbuf_slots.push_back({heap_slot, true});
            return;
        }
        const t::Format f = t::format(x.dxgi);
        if (f.vk == VK_FORMAT_UNDEFINED || f.block != 1 || f.bytes == 0)
            throw std::runtime_error("gamecase: typed buffer format " + std::to_string(x.dxgi));
        Buffer b = ctx.create_buffer(std::max<size_t>(bytes_.size(), 16), uint32_t(host));
        std::memset(b.mapped, 0, size_t(b.size));
        std::memcpy(b.mapped, bytes_.data(), bytes_.size());
        static_cast<uint32_t*>(strides.mapped)[heap_slot] = uint32_t(f.bytes) | t::view_kind_bits(x.dxgi);
        VkTexelBufferDescriptorInfoEXT ti{VK_STRUCTURE_TYPE_TEXEL_BUFFER_DESCRIPTOR_INFO_EXT};
        ti.format = f.vk;
        ti.addressRange = {b.address, bytes_.size() / f.bytes * f.bytes};
        tbuf_infos.push_back(ti);
        tbuf_raw.push_back({});
        tbuf_bufs.push_back(b);
        tbuf_slots.push_back({heap_slot, false});
    };
    for (size_t n = 0; n < bufs.size(); ++n) add_tbuf(bufs[n], heap_slot_of_buf(n));
    for (const auto& x : tbufs) add_tbuf(x, x.slot);
    auto is_depth_vk = [](VkFormat vk) {
        return vk == VK_FORMAT_D16_UNORM || vk == VK_FORMAT_D32_SFLOAT ||
               vk == VK_FORMAT_D24_UNORM_S8_UINT || vk == VK_FORMAT_D32_SFLOAT_S8_UINT;
    };
    auto has_stencil_vk = [](VkFormat vk) {
        return vk == VK_FORMAT_D24_UNORM_S8_UINT || vk == VK_FORMAT_D32_SFLOAT_S8_UINT;
    };
    auto barrier_aspect = [&](VkFormat vk) -> VkImageAspectFlags {
        if (!is_depth_vk(vk)) return VK_IMAGE_ASPECT_COLOR_BIT;
        return VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil_vk(vk) ? VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT) : 0u);
    };
    auto copy_texel_bytes = [&](const t::Format& f) -> uint32_t {
        if (f.vk == VK_FORMAT_D32_SFLOAT_S8_UINT) return 4;
        return f.bytes;
    };
    // Images: storage images in GENERAL, filled with the "in" contents.
    struct Made {
        VkImage image;
        VkDeviceMemory mem;
        VkImageViewCreateInfo view;
        VkImageDescriptorInfoEXT info;
        Buffer staging;
        size_t bytes;
        std::vector<uint8_t> prefill; // what the image held before the dispatch
    };
    std::vector<Made> made(images.size());
    for (size_t n = 0; n < images.size(); ++n) {
        const auto& im = images[n];
        const t::Format f = t::format(im.dxgi);
        if (f.vk == VK_FORMAT_UNDEFINED || (f.block != 1 && !(im.sampled && f.block == 4))) {
            std::printf("gamecase: format %u\n", im.dxgi);
            return 1;
        }
        const uint32_t tb = copy_texel_bytes(f);
        const uint32_t w_blocks = (im.w + f.block - 1) / f.block;
        const uint32_t h_blocks = (im.h + f.block - 1) / f.block;
        // LARPVK_CASE_INPUTS=<case>: the texture contents before, from
        // another case of the same program (another execution).
        const char* other = std::getenv("LARPVK_CASE_INPUTS");
        const auto in = other ? [&] {
            std::FILE* g = std::fopen((fs::path(other) / im.in).string().c_str(), "rb");
            std::vector<uint8_t> v;
            if (!g) return v;
            uint8_t buf[65536];
            for (size_t k; (k = std::fread(buf, 1, sizeof buf, g)) > 0;) v.insert(v.end(), buf, buf + k);
            std::fclose(g);
            return v;
        }() : slurp(im.in);
        const uint32_t slices_all = im.d * im.layers;
        if (im.pitch % tb || im.pitch < w_blocks * tb || in.size() != size_t(im.pitch) * h_blocks * slices_all) {
            std::printf("gamecase: %s is %zu bytes (pitch %u)\n", im.in.c_str(), in.size(), im.pitch);
            return 1;
        }
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = im.d > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        ici.format = f.vk;
        ici.extent = {im.w, im.h, im.d};
        ici.mipLevels = 1;
        ici.arrayLayers = im.layers;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = ((is_depth_vk(f.vk) || f.block > 1) ? VkImageUsageFlags(VK_IMAGE_USAGE_SAMPLED_BIT)
                                                        : VkImageUsageFlags(VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        Made& m = made[n];
        m.prefill = in;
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
        m.bytes = in.size();
        m.staging = ctx.create_buffer(in.size(), uint32_t(host));
        std::memcpy(m.staging.mapped, in.data(), in.size());
        m.view = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        m.view.image = m.image;
        m.view.viewType = im.d > 1 ? VK_IMAGE_VIEW_TYPE_3D : im.layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        m.view.format = f.vk;
        m.view.subresourceRange = {is_depth_vk(f.vk) ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)
                                                     : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),
                                   0, 1, 0, im.layers};
        m.info = {VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT};
        m.info.pView = &m.view;
        m.info.layout = is_depth_vk(f.vk) ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    }
    auto barrier = [](VkCommandBuffer cb, VkImage im, VkImageLayout from, VkImageLayout to,
                      VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.srcAccessMask = b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = im;
        b.subresourceRange = {aspect, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cb, &dep);
    };
    ctx.submit([&](VkCommandBuffer cb) {
        for (size_t n = 0; n < images.size(); ++n) {
            const t::Format f = t::format(images[n].dxgi);
            const VkImageAspectFlags bar_asp = barrier_aspect(f.vk);
            const VkImageAspectFlags copy_asp = is_depth_vk(f.vk) ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)
                                                                  : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT);
            barrier(cb, made[n].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, bar_asp);
            VkBufferImageCopy region{};
            region.bufferRowLength = (images[n].pitch / copy_texel_bytes(f)) * f.block;
            region.imageSubresource = {copy_asp, 0, 0, images[n].layers};
            region.bufferImageHeight = f.block > 1 ? ((images[n].h + f.block - 1) / f.block) * f.block : images[n].h;
            region.imageExtent = {images[n].w, images[n].h, images[n].d};
            vkCmdCopyBufferToImage(cb, made[n].staging.buffer, made[n].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            barrier(cb, made[n].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, made[n].info.layout, bar_asp);
        }
    });
    // Descriptors at the title's slots.
    std::vector<VkResourceDescriptorInfoEXT> infos;
    std::vector<VkHostAddressRangeEXT> dsts;
    auto size_of = [&](VkDescriptorType ty) { return size_t(vkGetPhysicalDeviceDescriptorSizeEXT(ctx.physical(), ty)); };
    for (size_t n = 0; n < images.size(); ++n) {
        VkResourceDescriptorInfoEXT i{VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
        i.type = images[n].sampled ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        i.data.pImage = &made[n].info;
        infos.push_back(i);
        dsts.push_back({base + VkDeviceSize(heap_slot_of_image(n)) * stride, size_of(i.type)});
    }
    for (size_t n = 0; n < raws.size(); ++n) {
        VkResourceDescriptorInfoEXT i{VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
        i.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        i.data.pAddressRange = &ranges[n];
        infos.push_back(i);
        dsts.push_back({base + VkDeviceSize(heap_slot_of_raw(n)) * stride, size_of(i.type)});
    }
    for (size_t n = 0; n < tbuf_slots.size(); ++n) {
        VkResourceDescriptorInfoEXT i{VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT};
        if (tbuf_slots[n].second) {
            i.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            i.data.pAddressRange = &tbuf_raw[n];
        } else {
            i.type = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
            i.data.pTexelBuffer = &tbuf_infos[n];
        }
        infos.push_back(i);
        dsts.push_back({base + VkDeviceSize(tbuf_slots[n].first) * stride, size_of(i.type)});
    }
    if (!infos.empty())
        rig::check(vkWriteResourceDescriptorsEXT(dev, uint32_t(infos.size()), infos.data(), dsts.data()),
                   "vkWriteResourceDescriptorsEXT");
    VkBindHeapInfoEXT bind{VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT};
    bind.heapRange = {heap_mem.address + skew, heap_size};
    bind.reservedRangeOffset = VkDeviceSize(slots) * stride;
    bind.reservedRangeSize = hp.minResourceHeapReservedRange;
    auto pipe = ctx.create_compute_heap(r.spirv);
    const double ns = ctx.dispatch(pipe, std::as_bytes(std::span<const uint8_t>(push)), groups[0], groups[1], groups[2], &bind);
    // Read back and compare.
    uint32_t bad_total = 0, changed_total = 0;
    for (size_t n = 0; n < images.size(); ++n) {
        if (images[n].sampled) continue;
        Buffer back = ctx.create_buffer(made[n].bytes, uint32_t(host));
        ctx.submit([&](VkCommandBuffer cb) {
            barrier(cb, made[n].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region{};
            region.bufferRowLength = images[n].pitch / t::format(images[n].dxgi).bytes;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, images[n].layers};
            region.bufferImageHeight = images[n].h;
            region.imageExtent = {images[n].w, images[n].h, images[n].d};
            vkCmdCopyImageToBuffer(cb, made[n].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buffer, 1, &region);
        });
        const auto want = slurp(images[n].out);
        // "Changed" is against what the image held before the dispatch
        // here: an output the game left equal to that proves nothing.
        const auto& in = made[n].prefill;
        const auto* got = static_cast<const uint8_t*>(back.mapped);
        const uint32_t texel = t::format(images[n].dxgi).bytes;
        const uint32_t slices_all = images[n].d * images[n].layers;
        uint32_t bad = 0, changed = 0;
        for (size_t y = 0; y < size_t(images[n].h) * slices_all; ++y)
          for (size_t x = 0; x < images[n].w; ++x) {
            const size_t i = y * images[n].pitch + x * texel;
            if (std::memcmp(want.data() + i, in.data() + i, texel) != 0) ++changed;
            if (std::memcmp(got + i, want.data() + i, texel) != 0 && bad++ < 3) {
                std::printf("  slot %u texel %zu,%zu: got", images[n].slot, x, y);
                std::printf(" ");
                for (uint32_t b = texel; b-- > 0;) std::printf("%02x", got[i + b]);
                std::printf(", the game ");
                for (uint32_t b = texel; b-- > 0;) std::printf("%02x", want[i + b]);
                std::printf("\n");
            }
        }
        std::printf("  slot %u: %ux%u, format %u: %u of %u texels differ from the game's (the game changed %u)\n",
                    images[n].slot, images[n].w, images[n].h, images[n].dxgi, bad, images[n].w * images[n].h * slices_all, changed);
        bad_total += bad;
        changed_total += changed;
        ctx.destroy(back);
    }
    std::printf("game case %s (program %s, %u words of SPIR-V, %ux%ux%u groups, %.1f us): %s\n",
                fs::path(dir).filename().string().c_str(), program.c_str(), unsigned(r.spirv.size()), groups[0], groups[1],
                groups[2], ns / 1000.0, bad_total       ? "DIFFERS"
                : changed_total ? "matches the game bit for bit"
                                : "checks nothing: the game's outputs equal what the images held before");
    ctx.destroy(pipe);
    for (auto& m : made) {
        ctx.destroy(m.staging);
        vkDestroyImage(dev, m.image, nullptr);
        vkFreeMemory(dev, m.mem, nullptr);
    }
    for (auto& b : raw_bufs) ctx.destroy(b);
    for (auto& b : tbuf_bufs) ctx.destroy(b);
    for (auto& [_, b] : root_bufs) ctx.destroy(b);
    ctx.destroy(list);
    ctx.destroy(shifts);
    ctx.destroy(strides);
    ctx.destroy(heap_mem);
    return bad_total ? 1 : changed_total ? 0 : 2;
}


/// Compiles every module in a directory (the emitter's output for the
/// game: tools/game-probe LARPVK_EMIT_OUT, or the replay's) on the driver,
/// each stage alone as a shader object, so no pairing of stages is needed.
/// The stage comes from the module's entry point; immediate samplers
/// (set 0) become one generic embedded sampler. Prints a count per stage
/// and the first failures. LARPVK_THREADS: compile threads.
/// NVIDIA 620.85 corrupts its heap when shader objects are compiled on
/// several threads at once (pipelines are fine): for shader objects use
/// LARPVK_THREADS=1 and LARPVK_SHARD over several processes.
int gamecompile(Context& ctx, const std::string& dir) {
    if (!ctx.shader_object() || !ctx.descriptor_heap_supported()) {
        std::printf("gamecompile: needs VK_EXT_shader_object and VK_EXT_descriptor_heap\n");
        return 77;
    }
    std::vector<std::filesystem::path> files;
    for (const auto& e : std::filesystem::directory_iterator(dir))
        if (e.path().extension() == ".spv") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    // LARPVK_SHARD=<i>/<n>: every n-th module from the i-th (one process of n).
    if (const char* sh = std::getenv("LARPVK_SHARD")) {
        unsigned si = 0, sn = 1;
        if (std::sscanf(sh, "%u/%u", &si, &sn) == 2 && sn > 0) {
            std::vector<std::filesystem::path> mine;
            for (size_t f = si; f < files.size(); f += sn) mine.push_back(files[f]);
            files.swap(mine);
        }
    }
    static VkSamplerCreateInfo sampler = [] {
        VkSamplerCreateInfo c{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        c.magFilter = c.minFilter = VK_FILTER_LINEAR;
        c.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        c.maxLod = VK_LOD_CLAMP_NONE;
        return c;
    }();
    struct Tally {
        size_t ok = 0, failed = 0;
    };
    std::map<std::string, Tally> tally;
    std::map<int, size_t> failures; // by VkResult
    std::mutex lock, compile_lock;
    std::atomic<size_t> next{0};
    // LARPVK_SERIAL_COMPILE: one compile at a time (the rest still parallel);
    // LARPVK_TRACE: each module's start and end on stderr.
    // LARPVK_ONLY=<compute|pixel|vertex|mesh>: that stage alone;
    // LARPVK_COMPILE_PIPELINE: compute modules as pipelines, not shader objects.
    const bool serial = std::getenv("LARPVK_SERIAL_COMPILE") != nullptr, trace = std::getenv("LARPVK_TRACE") != nullptr;
    const bool pipelines = std::getenv("LARPVK_COMPILE_PIPELINE") != nullptr;
    const char* only = std::getenv("LARPVK_ONLY");
    const auto t0 = std::chrono::steady_clock::now();
    auto work = [&] {
        for (size_t i; (i = next++) < files.size();) {
            const auto words = read_spirv(files[i].string());
            // Entry point's execution model; set 0 bindings.
            uint32_t model = ~0u;
            std::map<uint32_t, uint32_t> set, binding;
            for (size_t w = 5; w < words.size();) {
                const uint32_t op = words[w] & 0xffff, n = words[w] >> 16;
                if (!n) break;
                if (op == 15 && model == ~0u) model = words[w + 1];
                if (op == 71 && words[w + 2] == 34) set[words[w + 1]] = words[w + 3];
                if (op == 71 && words[w + 2] == 33) binding[words[w + 1]] = words[w + 3];
                w += n;
            }
            std::vector<VkDescriptorSetAndBindingMappingEXT> maps;
            for (auto [var, b] : binding) {
                VkDescriptorSetAndBindingMappingEXT m{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT};
                m.descriptorSet = set[var];
                m.firstBinding = b;
                m.bindingCount = 1;
                m.resourceMask = VK_SPIRV_RESOURCE_TYPE_SAMPLER_BIT_EXT;
                m.source = VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT;
                m.sourceData.constantOffset.pEmbeddedSampler = &sampler;
                maps.push_back(m);
            }
            VkShaderStageFlagBits stage = VK_SHADER_STAGE_COMPUTE_BIT;
            const char* name = "compute";
            if (model == 0) { stage = VK_SHADER_STAGE_VERTEX_BIT; name = "vertex"; }
            else if (model == 4) { stage = VK_SHADER_STAGE_FRAGMENT_BIT; name = "pixel"; }
            else if (model == 5365) { stage = VK_SHADER_STAGE_MESH_BIT_EXT; name = "mesh"; }
            if (only && std::strcmp(only, name) != 0) continue;
            VkResult r = VK_ERROR_UNKNOWN;
            if (trace) std::fprintf(stderr, "start %s\n", files[i].filename().string().c_str());
            try {
                auto compile = [&] {
                    if (pipelines && stage == VK_SHADER_STAGE_COMPUTE_BIT) {
                        auto pipe = ctx.create_compute_heap(words, maps);
                        ctx.destroy(pipe);
                        return VK_SUCCESS;
                    }
                    return ctx.compile_shader(stage, words, maps);
                };
                if (serial) {
                    const std::lock_guard<std::mutex> g(compile_lock);
                    r = compile();
                } else {
                    r = compile();
                }
            } catch (const std::exception&) {
            }
            if (trace) std::fprintf(stderr, "done %s\n", files[i].filename().string().c_str());
            const std::lock_guard<std::mutex> g(lock);
            if (r == VK_SUCCESS) ++tally[name].ok;
            else {
                ++tally[name].failed;
                if (failures[int(r)]++ < 5)
                    std::printf("%s (%s): VkResult %d\n", files[i].filename().string().c_str(), name, int(r));
            }
        }
    };
    unsigned n = std::max(1u, std::thread::hardware_concurrency());
    if (const char* t = std::getenv("LARPVK_THREADS")) n = unsigned(std::max(1, std::atoi(t)));
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < n; ++t) threads.emplace_back(work);
    for (auto& t : threads) t.join();
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    size_t bad = 0;
    for (const auto& [name, t] : tally) {
        std::printf("%-8s %zu compiled, %zu failed\n", name.c_str(), t.ok, t.failed);
        bad += t.failed;
    }
    std::printf("%zu modules in %.1f s (%u threads)\n", files.size(), secs, n);
    return bad ? 1 : 0;
}

/// Parses every `title barriers:` record from a probe `frame-*-ops.txt` file
/// (or all `frame-*-ops.txt` files under a directory), translates every entry
/// through `vktranslate::global_barrier` / `texture_barrier`, and submits all
/// of them through real `vkCmdPipelineBarrier2` calls under Vulkan validation.
/// Proves S2 barrier translation against tens of thousands of real gameplay
/// barriers with zero game data checked into git.
int framebarrier(Context& ctx, const std::string& ops_path) {
    namespace t = larpvk::translate;
    namespace fs = std::filesystem;
    if (ops_path.empty()) {
        std::printf("framebarrier: pass a frame-*-ops.txt file or directory\n");
        return 2;
    }
    std::vector<fs::path> files;
    if (fs::is_directory(ops_path)) {
        for (const auto& entry : fs::recursive_directory_iterator(ops_path)) {
            if (!entry.is_regular_file()) continue;
            const std::string name = entry.path().filename().string();
            if (name.starts_with("frame-") && name.ends_with("-ops.txt")) files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end());
    } else {
        files.push_back(ops_path);
    }
    if (files.empty()) {
        std::printf("framebarrier: no frame-*-ops.txt found at %s\n", ops_path.c_str());
        return 1;
    }
    auto parse_sync = [](const std::string& s, uint32_t& out) -> bool {
        out = 0;
        size_t pos = 0;
        while (pos < s.size()) {
            size_t bar = s.find('|', pos);
            const std::string tok = s.substr(pos, bar == std::string::npos ? s.size() - pos : bar - pos);
            if (tok == "NONE") {}
            else if (tok == "ALL") out |= 0x1u;
            else if (tok == "DRAW") out |= 0x2u;
            else if (tok == "INDEX_INPUT") out |= 0x4u;
            else if (tok == "VERTEX_SHADING") out |= 0x8u;
            else if (tok == "PIXEL_SHADING") out |= 0x10u;
            else if (tok == "DEPTH_STENCIL") out |= 0x20u;
            else if (tok == "RENDER_TARGET") out |= 0x40u;
            else if (tok == "COMPUTE_SHADING") out |= 0x80u;
            else if (tok == "RAYTRACING") out |= 0x100u;
            else if (tok == "COPY") out |= 0x200u;
            else if (tok == "RESOLVE") out |= 0x400u;
            else if (tok == "EXECUTE_INDIRECT" || tok == "PREDICATION") out |= 0x800u;
            else if (tok == "ALL_SHADING") out |= 0x1000u;
            else if (tok == "NON_PIXEL_SHADING") out |= 0x2000u;
            else if (tok == "EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO") out |= 0x4000u;
            else if (tok == "CLEAR_UNORDERED_ACCESS_VIEW") out |= 0x8000u;
            else if (tok == "BUILD_RAYTRACING_ACCELERATION_STRUCTURE") out |= 0x800000u;
            else if (tok == "COPY_RAYTRACING_ACCELERATION_STRUCTURE") out |= 0x1000000u;
            else if (tok == "SPLIT") out |= 0x80000000u;
            else return false;
            if (bar == std::string::npos) break;
            pos = bar + 1;
        }
        return true;
    };
    auto parse_access = [](const std::string& s, uint32_t& out) -> bool {
        out = 0;
        size_t pos = 0;
        while (pos < s.size()) {
            size_t bar = s.find('|', pos);
            const std::string tok = s.substr(pos, bar == std::string::npos ? s.size() - pos : bar - pos);
            if (tok == "COMMON") {}
            else if (tok == "VERTEX_BUFFER") out |= 0x1u;
            else if (tok == "CONSTANT_BUFFER") out |= 0x2u;
            else if (tok == "INDEX_BUFFER") out |= 0x4u;
            else if (tok == "RENDER_TARGET") out |= 0x8u;
            else if (tok == "UNORDERED_ACCESS") out |= 0x10u;
            else if (tok == "DEPTH_STENCIL_WRITE") out |= 0x20u;
            else if (tok == "DEPTH_STENCIL_READ") out |= 0x40u;
            else if (tok == "SHADER_RESOURCE") out |= 0x80u;
            else if (tok == "STREAM_OUTPUT") out |= 0x100u;
            else if (tok == "INDIRECT_ARGUMENT" || tok == "PREDICATION") out |= 0x200u;
            else if (tok == "COPY_DEST") out |= 0x400u;
            else if (tok == "COPY_SOURCE") out |= 0x800u;
            else if (tok == "RESOLVE_DEST") out |= 0x1000u;
            else if (tok == "RESOLVE_SOURCE") out |= 0x2000u;
            else if (tok == "RAYTRACING_ACCELERATION_STRUCTURE_READ") out |= 0x4000u;
            else if (tok == "RAYTRACING_ACCELERATION_STRUCTURE_WRITE") out |= 0x8000u;
            else if (tok == "SHADING_RATE_SOURCE") out |= 0x10000u;
            else if (tok == "NO_ACCESS") out |= 0x80000000u;
            else return false;
            if (bar == std::string::npos) break;
            pos = bar + 1;
        }
        return true;
    };
    auto parse_layout = [](const std::string& s, int32_t& out) -> bool {
        if (s == "UNDEFINED") { out = -1; return true; }
        char* end = nullptr;
        const long v = std::strtol(s.c_str(), &end, 10);
        if (!end || *end != '\0') return false;
        out = int32_t(v);
        return true;
    };
    // Create one color image and one depth-stencil image to execute every real barrier on.
    VkDevice dev = ctx.device();
    auto make_dummy_img = [&](VkFormat fmt, VkImageUsageFlags usage) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = fmt;
        ici.extent = {4, 4, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        VkImage im = VK_NULL_HANDLE;
        rig::check(vkCreateImage(dev, &ici, nullptr, &im), "vkCreateImage (framebarrier)");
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
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &mem), "vkAllocateMemory (framebarrier)");
        rig::check(vkBindImageMemory(dev, im, mem, 0), "vkBindImageMemory (framebarrier)");
        return std::pair<VkImage, VkDeviceMemory>{im, mem};
    };
    auto [color_img, color_mem] =
        make_dummy_img(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                                     VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    auto [depth_img, depth_mem] =
        make_dummy_img(VK_FORMAT_D32_SFLOAT_S8_UINT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                                         VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    t::SyncStages stages{};
    stages.task = false;
    stages.mesh = ctx.mesh_shader();
    stages.acceleration_structures = ctx.ray_query_supported();

    size_t n_calls = 0, n_bufs = 0, n_texs = 0, n_dropped = 0, n_unknown = 0;
    struct CallBatch {
        std::vector<VkMemoryBarrier2> mem;
        std::vector<VkImageMemoryBarrier2> img;
    };
    std::vector<CallBatch> batches;
    auto flush_batches = [&]() {
        if (batches.empty()) return;
        ctx.submit([&](VkCommandBuffer cb) {
            for (const auto& b : batches) {
                if (b.mem.empty() && b.img.empty()) continue;
                VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                dep.memoryBarrierCount = uint32_t(b.mem.size());
                dep.pMemoryBarriers = b.mem.empty() ? nullptr : b.mem.data();
                dep.imageMemoryBarrierCount = uint32_t(b.img.size());
                dep.pImageMemoryBarriers = b.img.empty() ? nullptr : b.img.data();
                vkCmdPipelineBarrier2(cb, &dep);
            }
        });
        batches.clear();
    };
    // Initialize both dummy images into GENERAL once.
    ctx.submit([&](VkCommandBuffer cb) {
        VkImageMemoryBarrier2 init[2]{};
        for (int i = 0; i < 2; ++i) {
            init[i] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            init[i].srcStageMask = VK_PIPELINE_STAGE_2_NONE;
            init[i].dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            init[i].srcAccessMask = VK_ACCESS_2_NONE;
            init[i].dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            init[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            init[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            init[i].srcQueueFamilyIndex = init[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            init[i].image = i == 0 ? color_img : depth_img;
            init[i].subresourceRange = {
                i == 0 ? VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT)
                       : VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT),
                0, 1, 0, 1};
        }
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 2;
        dep.pImageMemoryBarriers = init;
        vkCmdPipelineBarrier2(cb, &dep);
    });

    for (const auto& fp : files) {
        std::ifstream in(fp);
        if (!in) throw std::runtime_error("framebarrier: cannot read " + fp.string());
        for (std::string line; std::getline(in, line);) {
            const size_t pos = line.find(" title barriers: ");
            if (pos == std::string::npos) continue;
            size_t end = line.find(" -> ", pos);
            const std::string body = line.substr(pos + 17, end == std::string::npos ? std::string::npos : end - (pos + 17));
            ++n_calls;
            CallBatch batch;
            size_t cur = 0;
            while (cur < body.size()) {
                size_t semi = body.find("; ", cur);
                const std::string ent = body.substr(cur, semi == std::string::npos ? body.size() - cur : semi - cur);
                cur = (semi == std::string::npos) ? body.size() : semi + 2;
                std::istringstream iss(ent);
                std::string kind, tok, sync_s, acc_s, lay_s, flags_s;
                iss >> kind;
                while (iss >> tok) {
                    if (tok == "sync") iss >> sync_s;
                    else if (tok == "access") iss >> acc_s;
                    else if (tok == "layout") iss >> lay_s;
                    else if (tok == "flags") iss >> flags_s;
                }
                const size_t sg = sync_s.find('>'), ag = acc_s.find('>');
                if (sg == std::string::npos || ag == std::string::npos) { ++n_unknown; continue; }
                uint32_t sb = 0, sa = 0, ab = 0, aa = 0;
                if (!parse_sync(sync_s.substr(0, sg), sb) || !parse_sync(sync_s.substr(sg + 1), sa) ||
                    !parse_access(acc_s.substr(0, ag), ab) || !parse_access(acc_s.substr(ag + 1), aa)) {
                    if (n_unknown++ < 5) std::printf("framebarrier: unknown token in: %s\n", ent.c_str());
                    continue;
                }
                uint32_t unk = 0;
                t::sync_stages(sb, stages, &unk); if (unk) ++n_unknown;
                t::sync_stages(sa, stages, &unk); if (unk) ++n_unknown;
                t::access_flags(ab, stages, &unk); if (unk) ++n_unknown;
                t::access_flags(aa, stages, &unk); if (unk) ++n_unknown;
                if (kind == "buffer" || kind == "global") {
                    ++n_bufs;
                    VkMemoryBarrier2 mb{};
                    if (t::global_barrier(sb, sa, ab, aa, mb, stages)) batch.mem.push_back(mb);
                    else ++n_dropped;
                } else if (kind == "texture") {
                    ++n_texs;
                    const size_t lg = lay_s.find('>');
                    int32_t lb = -1, la = -1;
                    if (lg == std::string::npos || !parse_layout(lay_s.substr(0, lg), lb) ||
                        !parse_layout(lay_s.substr(lg + 1), la)) {
                        ++n_unknown;
                        continue;
                    }
                    bool k1 = true, k2 = true;
                    t::image_layout(lb, true, &k1);
                    t::image_layout(la, true, &k2);
                    if (!k1 || !k2) ++n_unknown;
                    const bool discard = (!flags_s.empty() && (std::strtoul(flags_s.c_str(), nullptr, 0) & 1u) != 0);
                    VkImageMemoryBarrier2 ib = t::texture_barrier(sb, sa, ab, aa, lb, la, discard, true, stages);
                    const bool is_ds = (lb == 4 || lb == 5 || la == 4 || la == 5 || ((ab | aa) & (0x20u | 0x40u)) != 0);
                    ib.image = is_ds ? depth_img : color_img;
                    ib.subresourceRange = {
                        is_ds ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
                              : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),
                        0, 1, 0, 1};
                    batch.img.push_back(ib);
                }
            }
            batches.push_back(std::move(batch));
            if (batches.size() >= 1024) flush_batches();
        }
    }
    flush_batches();
    vkDestroyImage(dev, color_img, nullptr);
    vkFreeMemory(dev, color_mem, nullptr);
    vkDestroyImage(dev, depth_img, nullptr);
    vkFreeMemory(dev, depth_mem, nullptr);
    std::printf("framebarrier (%zu file(s)): %zu calls, %zu buffer + %zu texture entries (%zu NONE dropped, %zu unknown)\n",
                files.size(), n_calls, n_bufs, n_texs, n_dropped, n_unknown);
    return n_unknown ? 1 : 0;
}

/// Validates every immediate sampler recorded in a probe `samplers.txt`
/// (`LARPVK_SAMPLER_DUMP`, 26,242 programs) through `vktranslate::sampler_from_d3d12`
/// and real `vkCreateSampler` calls under Vulkan validation.
int gamesamplers(Context& ctx, const std::string& samplers_path) {
    namespace t = larpvk::translate;
    if (samplers_path.empty()) {
        std::printf("gamesamplers: pass a samplers.txt file\n");
        return 2;
    }
    std::ifstream in(samplers_path);
    if (!in) throw std::runtime_error("gamesamplers: cannot read " + samplers_path);
    std::set<std::string> unique;
    size_t n_progs = 0, n_total = 0;
    for (std::string line; std::getline(in, line);) {
        std::istringstream iss(line);
        std::string prog, count;
        if (!(iss >> prog >> count)) continue;
        ++n_progs;
        for (std::string tok; iss >> tok;) {
            if (!tok.empty() && tok[0] == 's') {
                const size_t eq = tok.find('=');
                if (eq != std::string::npos) {
                    unique.insert(tok.substr(eq + 1));
                    ++n_total;
                }
            }
        }
    }
    const t::SamplerLimits limits{ctx.properties().limits.maxSamplerLodBias, ctx.properties().limits.maxSamplerAnisotropy};
    VkDevice dev = ctx.device();
    size_t n_inexact = 0, n_custom = 0;
    for (const auto& cfg : unique) {
        // filter(hex),u,v,w,bias,aniso,cmp,border,min_lod,max_lod
        std::vector<std::string> parts;
        size_t pos = 0;
        while (pos <= cfg.size()) {
            size_t c = cfg.find(',', pos);
            parts.push_back(cfg.substr(pos, c == std::string::npos ? cfg.size() - pos : c - pos));
            if (c == std::string::npos) break;
            pos = c + 1;
        }
        if (parts.size() < 10) throw std::runtime_error("gamesamplers: malformed entry " + cfg);
        t::D3D12SamplerDesc d{};
        d.filter = uint32_t(std::stoul(parts[0], nullptr, 0));
        d.address_u = uint32_t(std::stoul(parts[1]));
        d.address_v = uint32_t(std::stoul(parts[2]));
        d.address_w = uint32_t(std::stoul(parts[3]));
        d.mip_lod_bias = std::stof(parts[4]);
        d.max_anisotropy = uint32_t(std::stoul(parts[5]));
        d.comparison_func = uint32_t(std::stoul(parts[6]));
        const uint32_t border = uint32_t(std::stoul(parts[7]));
        const float borders[3][4] = {{0, 0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1, 1}};
        for (int c = 0; c < 4; ++c) d.border_color[c] = borders[std::min<uint32_t>(border, 2)][c];
        d.min_lod = std::stof(parts[8]);
        d.max_lod = std::stof(parts[9]);
        const t::Sampler s = t::sampler_from_d3d12(d, limits);
        if (!s.exact) ++n_inexact;
        if (s.custom_border) ++n_custom;
        VkSamplerCreateInfo ci = s.info;
        VkSamplerReductionModeCreateInfo red{VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO};
        if (s.reduction != VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE) {
            red.reductionMode = s.reduction;
            ci.pNext = &red;
        }
        VkSampler samp = VK_NULL_HANDLE;
        rig::check(vkCreateSampler(dev, &ci, nullptr, &samp), "vkCreateSampler (gamesamplers)");
        vkDestroySampler(dev, samp, nullptr);
    }
    std::printf("gamesamplers: %zu programs, %zu immediate samplers (%zu unique): all created cleanly (%zu inexact, %zu custom border)\n",
                n_progs, n_total, unique.size(), n_inexact, n_custom);
    return 0;
}

/// Validates every draw's render targets, depth-stencil target, and fixed-function
/// pipeline state (`blend`, `raster`, `depth/stencil`, per-target `targets`) across
/// one or more probe `frame-*-ops.txt` files through `vktranslate` (`image_for`,
/// `rtv_view`, `dsv_view`, `blend_state`, `rasterizer_state`, `depth_stencil_state`),
/// real `vkCreateGraphicsPipelines`, and dynamic rendering (`vkCmdBeginRendering` /
/// `vkCmdEndRendering`) passes under Vulkan Validation + Sync Validation.
int framepasses(Context& ctx, const std::string& ops_path) {
    namespace t = larpvk::translate;
    namespace s = larpvk::spirv;
    namespace fs = std::filesystem;
    if (ops_path.empty()) {
        std::printf("framepasses: pass a frame-*-ops.txt file or directory\n");
        return 2;
    }
    std::vector<fs::path> files;
    if (fs::is_directory(ops_path)) {
        for (const auto& entry : fs::recursive_directory_iterator(ops_path)) {
            if (!entry.is_regular_file()) continue;
            const std::string name = entry.path().filename().string();
            if (name.starts_with("frame-") && name.ends_with("-ops.txt")) files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end());
    } else {
        files.push_back(ops_path);
    }
    if (files.empty()) {
        std::printf("framepasses: no frame-*-ops.txt found at %s\n", ops_path.c_str());
        return 1;
    }
    struct PipeKey {
        std::vector<uint32_t> rts;
        uint32_t ds = 0;
        uint32_t cull = 1;
        bool front_ccw = false;
        bool depth_enable = false;
        uint32_t depth_write = 0, depth_func = 8;
        bool stencil_enable = false;
        uint8_t stencil_read = 0xff, stencil_write = 0xff;
        std::array<uint32_t, 4> front_st{1, 1, 1, 8}, back_st{1, 1, 1, 8};
        bool depth_clip = true;
        int32_t bias = 0;
        int32_t bias_clamp_bits = 0, slope_bits = 0;
        bool has_per = false;
        std::array<std::array<uint32_t, 8>, 8> per{};
        auto operator<=>(const PipeKey&) const = default;
    };
    auto float_bits = [](float f) {
        int32_t bits = 0;
        std::memcpy(&bits, &f, 4);
        return bits;
    };
    std::set<PipeKey> unique_pipes;
    std::set<uint32_t> rt_dxgi_set, ds_dxgi_set;
    size_t n_draws = 0, n_with_state = 0, n_dual_src = 0, n_indep = 0, n_passes = 0;
    std::vector<std::pair<std::vector<uint32_t>, uint32_t>> pass_sequence;
    std::pair<std::vector<uint32_t>, uint32_t> cur_pass{};
    bool in_pass = false;

    for (const auto& fp : files) {
        std::ifstream in(fp);
        if (!in) throw std::runtime_error("framepasses: cannot read " + fp.string());
        in_pass = false;
        for (std::string line; std::getline(in, line);) {
            if (line.empty() || !std::isdigit(static_cast<unsigned char>(line[0]))) continue;
            if (line.find(" title barriers: ") != std::string::npos || line.find(" clear ") != std::string::npos) {
                in_pass = false;
                continue;
            }
            const size_t tp = line.find(" targets [");
            if (tp == std::string::npos) continue;
            const size_t te = line.find("] depth ", tp);
            if (te == std::string::npos) continue;
            ++n_draws;
            PipeKey pk;
            const std::string tstr = line.substr(tp + 10, te - (tp + 10));
            for (size_t p = 0; (p = tstr.find(" f", p)) != std::string::npos; p += 2) {
                char* e = nullptr;
                const unsigned long f = std::strtoul(tstr.c_str() + p + 2, &e, 10);
                if (e != tstr.c_str() + p + 2) {
                    pk.rts.push_back(uint32_t(f));
                    rt_dxgi_set.insert(uint32_t(f));
                }
            }
            const size_t dp = te + 8;
            if (line.compare(dp, 5, "Some(") == 0) {
                const size_t de = line.find(')', dp);
                const std::string dstr = line.substr(dp, de - dp);
                const size_t fp2 = dstr.find(" f");
                if (fp2 != std::string::npos) {
                    pk.ds = uint32_t(std::strtoul(dstr.c_str() + fp2 + 2, nullptr, 10));
                    ds_dxgi_set.insert(pk.ds);
                }
            }
            const auto key_pair = std::make_pair(pk.rts, pk.ds);
            if (!in_pass || cur_pass != key_pair) {
                cur_pass = key_pair;
                in_pass = true;
                ++n_passes;
                if (pass_sequence.size() < 256) pass_sequence.push_back(key_pair);
            }
            const size_t sp = line.find(" state [", te);
            if (sp == std::string::npos) continue;
            const size_t se = line.find("] scissor ", sp);
            if (se == std::string::npos || se <= sp + 8) continue;
            ++n_with_state;
            const std::string st = line.substr(sp + 8, se - (sp + 8));
            // depth <bool> write <u32> func <u32>
            if (size_t p = st.find("depth "); p != std::string::npos) {
                char b[16] = {};
                unsigned w = 0, fn = 8;
                if (std::sscanf(st.c_str() + p, "depth %15s write %u func %u", b, &w, &fn) == 3) {
                    pk.depth_enable = (std::strcmp(b, "true") == 0);
                    pk.depth_write = w;
                    pk.depth_func = fn;
                }
            }
            if (size_t p = st.find("stencil "); p != std::string::npos) {
                char b[16] = {};
                unsigned rd = 0xff, wr = 0xff, f1 = 1, f2 = 1, f3 = 1, f4 = 8, b1 = 1, b2 = 1, b3 = 1, b4 = 8;
                if (std::sscanf(st.c_str() + p,
                                "stencil %15s read 0x%x write 0x%x front [fail %u depth-fail %u pass %u func %u] back [fail %u depth-fail %u pass %u func %u]",
                                b, &rd, &wr, &f1, &f2, &f3, &f4, &b1, &b2, &b3, &b4) == 11) {
                    pk.stencil_enable = (std::strcmp(b, "true") == 0);
                    pk.stencil_read = uint8_t(rd);
                    pk.stencil_write = uint8_t(wr);
                    pk.front_st = {f1, f2, f3, f4};
                    pk.back_st = {b1, b2, b3, b4};
                }
            }
            if (size_t p = st.find("cull "); p != std::string::npos) {
                unsigned c = 1;
                char ccw[16] = {};
                if (std::sscanf(st.c_str() + p, "cull %u front-ccw %15s", &c, ccw) == 2) {
                    pk.cull = c;
                    pk.front_ccw = (std::strcmp(ccw, "true") == 0);
                }
            }
            if (size_t p = st.find("bias "); p != std::string::npos) {
                float bi = 0, cl = 0, sl = 0;
                char clip[16] = {};
                if (std::sscanf(st.c_str() + p, "bias %f clamp %f slope %f clip %15s", &bi, &cl, &sl, clip) == 4) {
                    pk.bias = int32_t(bi);
                    pk.bias_clamp_bits = float_bits(cl);
                    pk.slope_bits = float_bits(sl);
                    pk.depth_clip = (std::strcmp(clip, "true") == 0);
                }
            }
            if (size_t p = st.find("blend "); p != std::string::npos) {
                char en[16] = {};
                unsigned src = 2, dst = 1, op = 1, mask = 0xf;
                if (std::sscanf(st.c_str() + p, "blend %15s src %u dst %u op %u mask 0x%x", en, &src, &dst, &op, &mask) == 5) {
                    pk.per[0] = {uint32_t(std::strcmp(en, "true") == 0), src, dst, op, src, dst, op, mask};
                }
            }
            if (size_t p = st.find("targets ["); p != std::string::npos) {
                const size_t pe = st.find(']', p);
                if (pe != std::string::npos) {
                    pk.has_per = true;
                    const std::string pstr = st.substr(p + 9, pe - (p + 9));
                    size_t idx = 0, cur = 0;
                    while (cur < pstr.size() && idx < 8) {
                        size_t comma = pstr.find(", ", cur);
                        const std::string item = pstr.substr(cur, comma == std::string::npos ? pstr.size() - cur : comma - cur);
                        cur = comma == std::string::npos ? pstr.size() : comma + 2;
                        char en[16] = {};
                        unsigned s1 = 2, d1 = 1, o1 = 1, s2 = 2, d2 = 1, o2 = 1, mask = 0xf;
                        if (std::sscanf(item.c_str(), "%15s %u %u %u %u %u %u 0x%x", en, &s1, &d1, &o1, &s2, &d2, &o2, &mask) == 8)
                            pk.per[idx] = {uint32_t(std::strcmp(en, "true") == 0), s1, d1, o1, s2, d2, o2, mask};
                        ++idx;
                    }
                }
            }
            unique_pipes.insert(pk);
        }
    }

    // Create one 4x4 image + attachment view per unique RT and DS format via vktranslate.
    VkDevice dev = ctx.device();
    struct DummyAtt { VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; VkFormat vk = VK_FORMAT_UNDEFINED; };
    std::map<uint32_t, DummyAtt> rt_atts, ds_atts;
    auto make_att = [&](uint32_t dxgi, bool depth) -> DummyAtt {
        const t::Resource res{3, 4, 4, 1, 1, dxgi, 1, depth ? t::kAllowDepthStencil : t::kAllowRenderTarget};
        const t::Image im = t::image_for(res);
        if (!im.ok) throw std::runtime_error("framepasses: image_for failed for format " + std::to_string(dxgi));
        const t::ImageView iv = depth ? t::dsv_view(res, nullptr) : t::rtv_view(res, nullptr);
        if (!iv.ok) throw std::runtime_error("framepasses: attachment view failed for format " + std::to_string(dxgi));
        DummyAtt a;
        a.vk = im.info.format;
        rig::check(vkCreateImage(dev, &im.info, nullptr, &a.img), "vkCreateImage (framepasses)");
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, a.img, &req);
        int dl = -1;
        for (uint32_t i = 0; i < ctx.memory_properties().memoryTypeCount && dl < 0; ++i)
            if ((req.memoryTypeBits & (1u << i)) &&
                (ctx.memory_properties().memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                dl = int(i);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(dl);
        rig::check(vkAllocateMemory(dev, &mai, nullptr, &a.mem), "vkAllocateMemory (framepasses)");
        rig::check(vkBindImageMemory(dev, a.img, a.mem, 0), "vkBindImageMemory (framepasses)");
        VkImageViewCreateInfo vci = iv.info;
        vci.image = a.img;
        rig::check(vkCreateImageView(dev, &vci, nullptr, &a.view), "vkCreateImageView (framepasses)");
        return a;
    };
    for (uint32_t f : rt_dxgi_set) rt_atts[f] = make_att(f, false);
    for (uint32_t f : ds_dxgi_set) ds_atts[f] = make_att(f, true);

    // Transition all attachment images to GENERAL once (unified layouts).
    ctx.submit([&](VkCommandBuffer cb) {
        std::vector<VkImageMemoryBarrier2> bars;
        auto add = [&](const DummyAtt& a, bool depth) {
            VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
            b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.srcAccessMask = VK_ACCESS_2_NONE;
            b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = a.img;
            const bool has_s = a.vk == VK_FORMAT_D24_UNORM_S8_UINT || a.vk == VK_FORMAT_D32_SFLOAT_S8_UINT;
            b.subresourceRange = {
                depth ? (VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) | (has_s ? VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT) : 0u))
                      : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),
                0, 1, 0, 1};
            bars.push_back(b);
        };
        for (const auto& [_, a] : rt_atts) add(a, false);
        for (const auto& [_, a] : ds_atts) add(a, true);
        if (!bars.empty()) {
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.imageMemoryBarrierCount = uint32_t(bars.size());
            dep.pImageMemoryBarriers = bars.data();
            vkCmdPipelineBarrier2(cb, &dep);
        }
    });

    // Minimal valid vertex shader (gl_Position = vec4(0,0,0,1)) and fragment shader factory.
    auto make_vs = []() {
        s::Module m;
        m.capability(spv::Capability::Shader);
        m.memory_model(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
        const s::Id v = m.type_void(), f32 = m.type_float(32), v4 = m.type_vector(f32, 4);
        const s::Id p_out = m.type_pointer(spv::StorageClass::Output, v4);
        const s::Id pos = m.global_variable(p_out, spv::StorageClass::Output);
        m.decorate(pos, spv::Decoration::BuiltIn, {uint32_t(spv::BuiltIn::Position)});
        const s::Id fn = m.begin_function(v, m.type_function(v));
        m.label();
        const s::Id c0 = m.constant_f32(0.0f), c1 = m.constant_f32(1.0f);
        const s::Id parts[4] = {c0, c0, c0, c1};
        m.store(pos, m.constant_composite(v4, parts));
        m.return_void();
        m.end_function();
        const s::Id iface[1] = {pos};
        m.entry_point(spv::ExecutionModel::Vertex, fn, "main", iface);
        return m.finish();
    };
    auto make_fs = [](const std::vector<uint32_t>& rts, bool dual_src) {
        s::Module m;
        m.capability(spv::Capability::Shader);
        m.memory_model(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
        const s::Id v = m.type_void();
        std::vector<s::Id> vars, vals;
        for (size_t i = 0; i < rts.size(); ++i) {
            const t::Channels ch = t::format(rts[i]).channels;
            const s::Id elem = ch == t::Channels::Uint ? m.type_uint(32)
                             : ch == t::Channels::Sint ? m.type_sint(32)
                                                       : m.type_float(32);
            const s::Id v4 = m.type_vector(elem, 4);
            const s::Id var = m.global_variable(m.type_pointer(spv::StorageClass::Output, v4), spv::StorageClass::Output);
            m.decorate(var, spv::Decoration::Location, {uint32_t(i)});
            vars.push_back(var);
            vals.push_back(m.constant_null(v4));
            if (dual_src && i == 0) {
                m.decorate(var, spv::Decoration::Index, {0u});
                const s::Id var1 = m.global_variable(m.type_pointer(spv::StorageClass::Output, v4), spv::StorageClass::Output);
                m.decorate(var1, spv::Decoration::Location, {0u});
                m.decorate(var1, spv::Decoration::Index, {1u});
                vars.push_back(var1);
                vals.push_back(m.constant_null(v4));
            }
        }
        const s::Id fn = m.begin_function(v, m.type_function(v));
        m.label();
        for (size_t i = 0; i < vars.size(); ++i) m.store(vars[i], vals[i]);
        m.return_void();
        m.end_function();
        m.entry_point(spv::ExecutionModel::Fragment, fn, "main", vars);
        m.execution_mode(fn, spv::ExecutionMode::OriginUpperLeft);
        return m.finish();
    };

    const auto vs_words = make_vs();
    VkShaderModuleCreateInfo vsci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    vsci.codeSize = vs_words.size() * 4;
    vsci.pCode = vs_words.data();
    VkShaderModule vmod = VK_NULL_HANDLE;
    rig::check(vkCreateShaderModule(dev, &vsci, nullptr, &vmod), "vkCreateShaderModule (framepasses vs)");
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout = VK_NULL_HANDLE;
    rig::check(vkCreatePipelineLayout(dev, &plci, nullptr, &layout), "vkCreatePipelineLayout (framepasses)");

    // Build and execute a real graphics pipeline for every unique real state!
    size_t n_compiled = 0;
    std::vector<VkPipeline> built_pipes;
    std::vector<PipeKey> built_keys;
    for (const auto& pk : unique_pipes) {
        t::D3D12Blend db{};
        db.independent_blend = pk.has_per ? 1 : 0;
        for (size_t i = 0; i < 8; ++i) {
            db.targets[i].blend_enable = int32_t(pk.per[i][0]);
            db.targets[i].src_blend = pk.per[i][1];
            db.targets[i].dest_blend = pk.per[i][2];
            db.targets[i].blend_op = pk.per[i][3];
            db.targets[i].src_blend_alpha = pk.per[i][4];
            db.targets[i].dest_blend_alpha = pk.per[i][5];
            db.targets[i].blend_op_alpha = pk.per[i][6];
            db.targets[i].write_mask = uint8_t(pk.per[i][7]);
        }
        const t::BlendState bs = t::blend_state(db, pk.rts);
        if (bs.needs_dual_source) ++n_dual_src;
        if (bs.needs_independent_blend) ++n_indep;
        t::D3D12Rasterizer dr{};
        dr.cull_mode = pk.cull;
        dr.front_counter_clockwise = pk.front_ccw ? 1 : 0;
        dr.depth_bias = pk.bias;
        std::memcpy(&dr.depth_bias_clamp, &pk.bias_clamp_bits, 4);
        std::memcpy(&dr.slope_scaled_depth_bias, &pk.slope_bits, 4);
        dr.depth_clip_enable = pk.depth_clip ? 1 : 0;
        const t::RasterState rs = t::rasterizer_state(dr);
        t::D3D12DepthStencil dd{};
        dd.depth_enable = pk.depth_enable ? 1 : 0;
        dd.depth_write_mask = pk.depth_write;
        dd.depth_func = pk.depth_func;
        dd.stencil_enable = pk.stencil_enable ? 1 : 0;
        dd.stencil_read_mask = pk.stencil_read;
        dd.stencil_write_mask = pk.stencil_write;
        dd.front = {pk.front_st[0], pk.front_st[1], pk.front_st[2], pk.front_st[3]};
        dd.back = {pk.back_st[0], pk.back_st[1], pk.back_st[2], pk.back_st[3]};
        const VkPipelineDepthStencilStateCreateInfo ds = t::depth_stencil_state(dd, false);

        const auto fs_words = make_fs(pk.rts, bs.needs_dual_source);
        VkShaderModuleCreateInfo fsci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        fsci.codeSize = fs_words.size() * 4;
        fsci.pCode = fs_words.data();
        VkShaderModule fmod = VK_NULL_HANDLE;
        rig::check(vkCreateShaderModule(dev, &fsci, nullptr, &fmod), "vkCreateShaderModule (framepasses fs)");

        VkPipelineShaderStageCreateInfo stages_ci[2]{};
        stages_ci[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vmod, "main"};
        stages_ci[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fmod, "main"};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = bs.count;
        cb.pAttachments = bs.attachments.data();
        const VkDynamicState dyns[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dyn.dynamicStateCount = 2;
        dyn.pDynamicStates = dyns;
        std::vector<VkFormat> color_fmts;
        for (uint32_t f : pk.rts) color_fmts.push_back(rt_atts[f].vk);
        VkPipelineRenderingCreateInfo rend{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rend.colorAttachmentCount = uint32_t(color_fmts.size());
        rend.pColorAttachmentFormats = color_fmts.empty() ? nullptr : color_fmts.data();
        if (pk.ds) {
            const VkFormat df = ds_atts[pk.ds].vk;
            rend.depthAttachmentFormat = df;
            if (df == VK_FORMAT_D24_UNORM_S8_UINT || df == VK_FORMAT_D32_SFLOAT_S8_UINT)
                rend.stencilAttachmentFormat = df;
        }
        VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gp.pNext = &rend;
        gp.stageCount = 2;
        gp.pStages = stages_ci;
        gp.pVertexInputState = &vi;
        gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vp;
        gp.pRasterizationState = &rs.info;
        gp.pMultisampleState = &ms;
        gp.pDepthStencilState = &ds;
        gp.pColorBlendState = &cb;
        gp.pDynamicState = &dyn;
        gp.layout = layout;
        VkPipeline pipe = VK_NULL_HANDLE;
        rig::check(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &pipe), "vkCreateGraphicsPipelines (framepasses)");
        vkDestroyShaderModule(dev, fmod, nullptr);
        built_pipes.push_back(pipe);
        built_keys.push_back(pk);
        ++n_compiled;
    }

    // Execute every unique real pipeline inside a dynamic rendering pass with barriers between passes.
    ctx.submit([&](VkCommandBuffer cb) {
        const VkViewport vport{0, 4, 4, -4, 0, 1};
        const VkRect2D scis{{0, 0}, {4, 4}};
        for (size_t i = 0; i < built_pipes.size(); ++i) {
            const auto& pk = built_keys[i];
            std::vector<VkRenderingAttachmentInfo> catts;
            for (uint32_t f : pk.rts) {
                VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                a.imageView = rt_atts[f].view;
                a.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                catts.push_back(a);
            }
            VkRenderingAttachmentInfo datt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            VkRenderingAttachmentInfo satt{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            bool has_s = false;
            if (pk.ds) {
                datt.imageView = ds_atts[pk.ds].view;
                datt.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                datt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                datt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                const VkFormat df = ds_atts[pk.ds].vk;
                has_s = (df == VK_FORMAT_D24_UNORM_S8_UINT || df == VK_FORMAT_D32_SFLOAT_S8_UINT);
                if (has_s) satt = datt;
            }
            VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = scis;
            ri.layerCount = 1;
            ri.colorAttachmentCount = uint32_t(catts.size());
            ri.pColorAttachments = catts.empty() ? nullptr : catts.data();
            if (pk.ds) ri.pDepthAttachment = &datt;
            if (has_s) ri.pStencilAttachment = &satt;
            vkCmdBeginRendering(cb, &ri);
            vkCmdSetViewport(cb, 0, 1, &vport);
            vkCmdSetScissor(cb, 0, 1, &scis);
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, built_pipes[i]);
            vkCmdDraw(cb, 3, 1, 0, 0);
            vkCmdEndRendering(cb);
            // Inter-pass memory barrier separating attachment reuse across passes.
            VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            mb.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                              VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
            mb.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                               VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            mb.dstStageMask = mb.srcStageMask;
            mb.dstAccessMask = mb.srcAccessMask;
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.memoryBarrierCount = 1;
            dep.pMemoryBarriers = &mb;
            vkCmdPipelineBarrier2(cb, &dep);
        }
    });

    for (VkPipeline p : built_pipes) vkDestroyPipeline(dev, p, nullptr);
    vkDestroyPipelineLayout(dev, layout, nullptr);
    vkDestroyShaderModule(dev, vmod, nullptr);
    for (auto& [_, a] : rt_atts) { vkDestroyImageView(dev, a.view, nullptr); vkDestroyImage(dev, a.img, nullptr); vkFreeMemory(dev, a.mem, nullptr); }
    for (auto& [_, a] : ds_atts) { vkDestroyImageView(dev, a.view, nullptr); vkDestroyImage(dev, a.img, nullptr); vkFreeMemory(dev, a.mem, nullptr); }
    std::printf("framepasses (%zu file(s)): %zu draws (%zu with state, %zu dynamic passes), %zu RT + %zu DS formats, %zu unique pipeline states compiled & executed (%zu dual-source, %zu independent blend)\n",
                files.size(), n_draws, n_with_state, n_passes, rt_dxgi_set.size(), ds_dxgi_set.size(), n_compiled, n_dual_src, n_indep);
    return 0;
}


} // namespace rig
#endif
