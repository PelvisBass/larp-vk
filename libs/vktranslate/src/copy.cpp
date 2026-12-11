// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/copy.hpp"

#include <algorithm>

#include "larpvk/translate/format.hpp"

namespace larpvk::translate {

namespace {

uint32_t at_least_1(uint32_t v) noexcept {
    return v ? v : 1u;
}

struct Region {
    uint32_t x, y, z, w, h, d;
};

// The box (or the whole `full` extent) clamped to `full`; empty if it
// starts outside.
Region boxed(const CopyBox* box, VkExtent3D full) noexcept {
    Region r{0, 0, 0, full.width, full.height, full.depth};
    if (box) {
        if (box->right <= box->left || box->bottom <= box->top || box->back <= box->front) return {};
        r = {box->left, box->top, box->front, box->right - box->left, box->bottom - box->top, box->back - box->front};
    }
    if (r.x >= full.width || r.y >= full.height || r.z >= full.depth) return {};
    r.w = std::min(r.w, full.width - r.x);
    r.h = std::min(r.h, full.height - r.y);
    r.d = std::min(r.d, full.depth - r.z);
    return r;
}

// Fills the buffer half of the plan for an element at (x, y, z) of the
// footprint and an extent of w x h x d texels.
bool place_in_footprint(BufferImageCopyPlan& p, const PlacedFootprint& fp, uint32_t x, uint32_t y, uint32_t z,
                        uint32_t w, uint32_t h, uint32_t d) noexcept {
    const Format f = format(fp.format);
    const uint32_t bpe = f.bytes, blk = at_least_1(f.block);
    if (bpe == 0 || fp.row_pitch == 0 || fp.row_pitch % bpe != 0) return false;
    if (x % blk || y % blk) return false;
    const uint32_t blocks_w = (w + blk - 1) / blk, rows = (h + blk - 1) / blk;
    if (uint64_t(blocks_w) * bpe > fp.row_pitch) return false;
    const uint32_t rows_per_slice = (at_least_1(fp.height) + blk - 1) / blk;
    const uint64_t slice_pitch = uint64_t(fp.row_pitch) * rows_per_slice;

    p.region.bufferOffset = fp.offset + z * slice_pitch + uint64_t(y / blk) * fp.row_pitch + uint64_t(x / blk) * bpe;
    p.region.bufferRowLength = fp.row_pitch / bpe * blk;
    p.region.bufferImageHeight = rows_per_slice * blk;
    p.bytes = uint64_t(d - 1) * slice_pitch + uint64_t(rows - 1) * fp.row_pitch + uint64_t(blocks_w) * bpe;
    return true;
}

VkExtent3D footprint_extent(const PlacedFootprint& fp) noexcept {
    return {fp.width, at_least_1(fp.height), at_least_1(fp.depth)};
}

} // namespace

Subresource split_subresource(const TextureShape& t, uint32_t index) noexcept {
    const uint32_t mips = at_least_1(t.mip_levels);
    const uint32_t layers = t.tex3d ? 1u : at_least_1(t.depth_or_array_size);
    return {index % mips, (index / mips) % layers, index / (mips * layers)};
}

VkExtent3D mip_extent(const TextureShape& t, uint32_t mip) noexcept {
    auto at = [mip](uint32_t v) { return mip >= 32 ? 1u : std::max(v >> mip, 1u); };
    return {at(t.width), at(at_least_1(t.height)), t.tex3d ? at(at_least_1(t.depth_or_array_size)) : 1u};
}

BufferImageCopyPlan buffer_to_image(const PlacedFootprint& src, const CopyBox* src_box, const TextureShape& dst,
                                    uint32_t dst_subresource, uint32_t dst_x, uint32_t dst_y, uint32_t dst_z) noexcept {
    BufferImageCopyPlan p;
    p.sub = split_subresource(dst, dst_subresource);
    const VkExtent3D m = mip_extent(dst, p.sub.mip);
    Region r = boxed(src_box, footprint_extent(src));
    if (r.w == 0 || dst_x >= m.width || dst_y >= m.height || dst_z >= m.depth) return p;
    r.w = std::min(r.w, m.width - dst_x);
    r.h = std::min(r.h, m.height - dst_y);
    r.d = std::min(r.d, m.depth - dst_z);
    const uint32_t blk = at_least_1(format(src.format).block);
    if (dst_x % blk || dst_y % blk) return p;
    if (!place_in_footprint(p, src, r.x, r.y, r.z, r.w, r.h, r.d)) return p;

    p.region.imageSubresource = {0, p.sub.mip, p.sub.layer, 1};
    p.region.imageOffset = {int32_t(dst_x), int32_t(dst_y), int32_t(dst_z)};
    p.region.imageExtent = {r.w, r.h, r.d};
    p.ok = true;
    return p;
}

BufferImageCopyPlan image_to_buffer(const TextureShape& src, uint32_t src_subresource, const CopyBox* src_box,
                                    const PlacedFootprint& dst, uint32_t dst_x, uint32_t dst_y,
                                    uint32_t dst_z) noexcept {
    BufferImageCopyPlan p;
    p.sub = split_subresource(src, src_subresource);
    Region r = boxed(src_box, mip_extent(src, p.sub.mip));
    const VkExtent3D f = footprint_extent(dst);
    if (r.w == 0 || dst_x >= f.width || dst_y >= f.height || dst_z >= f.depth) return p;
    r.w = std::min(r.w, f.width - dst_x);
    r.h = std::min(r.h, f.height - dst_y);
    r.d = std::min(r.d, f.depth - dst_z);
    const uint32_t blk = at_least_1(format(dst.format).block);
    if (r.x % blk || r.y % blk) return p;
    if (!place_in_footprint(p, dst, dst_x, dst_y, dst_z, r.w, r.h, r.d)) return p;

    p.region.imageSubresource = {0, p.sub.mip, p.sub.layer, 1};
    p.region.imageOffset = {int32_t(r.x), int32_t(r.y), int32_t(r.z)};
    p.region.imageExtent = {r.w, r.h, r.d};
    p.ok = true;
    return p;
}

} // namespace larpvk::translate
