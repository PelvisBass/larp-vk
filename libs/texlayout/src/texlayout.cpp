// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from larp crates/larp-formats/src/texture.rs @ 9135afc; see the
// header for what is ported and for AMD addrlib's MIT notice.
#include "larpvk/texlayout/texlayout.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

namespace larpvk::texlayout {

std::optional<uint32_t> Swizzle::block_log2() const {
    switch (mode) {
    case 0: return 0u;
    case 1: case 2: return 8u;
    case 5: case 6: case 21: case 22: case 23: return 12u;
    case 9: case 10: case 17: case 18: case 24: case 25: case 26: case 27: return 16u;
    default: return std::nullopt;
    }
}

bool Swizzle::standard() const {
    return mode == 1 || mode == 5 || mode == 9 || mode == 17 || mode == 21 || mode == 25;
}

bool Swizzle::display() const {
    return mode == 2 || mode == 6 || mode == 10 || mode == 18 || mode == 22 || mode == 26;
}

namespace {

constexpr uint32_t kMaxMips = 16;
// GFX10 image descriptors hold at most 16384 texels per side; the bound also
// keeps every size below within uint64_t.
constexpr uint32_t kMaxExtent = 1u << 14;

constexpr uint32_t div_ceil(uint32_t a, uint32_t b) { return a / b + (a % b != 0 ? 1u : 0u); }
constexpr uint32_t next_multiple(uint32_t a, uint32_t b) { return div_ceil(a, b) * b; }
constexpr bool pow2(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

// Elements along one side of mip `mip`, as data and copies see it.
uint32_t dim(uint32_t texels, uint32_t mip, uint32_t block) { return div_ceil(std::max(texels >> mip, 1u), block); }
// Elements along one side for placement: addrlib halves mip 0's elements
// rounding up, which can be one more than dim() for odd sizes.
uint32_t padded_dim(uint32_t texels, uint32_t mip, uint32_t block) {
    return div_ceil(div_ceil(std::max(texels, 1u), block), 1u << mip);
}

// Micro tile (256 bytes) patterns by log2 of the element size: for each
// address bit, the element coordinate bit it takes; "--" for the bits
// inside an element. Thin S, thin D, thick S (also the D 3D modes). From
// addrlib's GFX10_SW_256_S_RBPLUS, GFX10_SW_256_D_RBPLUS and
// GFX10_SW_4K_S3_RBPLUS; larger blocks add bits Y, X (thin) or Y, X, Z
// (thick) in turn.
constexpr const char* kMicro[3][5] = {
    {"x0x1x2x3y0y1y2y3", "--x0x1x2y0y1y2x3", "----x0x1y0y1y2x2", "------x0y0y1x1x2", "--------y0y1x0x1"},
    {"x0x1x2y1y0y2x3y3", "--x0x1x2y0y1y2x3", "----x0x1y0y1x2y2", "------x0y0x1x2y1", "--------x0y0x1y1"},
    {"x0x1z0y0z1y1x2z2", "--x0z0y0z1y1x1z2", "----x0y0z0y1x1z1", "------x0z0y0x1z1", "--------z0y0x0z1"},
};

constexpr uint32_t kBlock256_2d[5][2] = {{16, 16}, {16, 8}, {8, 8}, {8, 4}, {4, 4}};
constexpr uint32_t kBlock256_3d[5][3] = {{8, 4, 8}, {4, 4, 8}, {4, 4, 4}, {4, 2, 4}, {2, 2, 4}};
constexpr uint32_t kBlock1k_3d[5][3] = {{16, 8, 8}, {8, 8, 8}, {8, 8, 4}, {8, 4, 4}, {4, 4, 4}};

SwizzleTable build_table(uint32_t kind, uint32_t element_log2, uint32_t block_log2) {
    std::array<std::vector<uint32_t>, 3> bits;
    const char* micro = kMicro[kind][element_log2];
    for (uint32_t bit = 0; bit < 8; ++bit) {
        const char axis = micro[2 * bit], index_c = micro[2 * bit + 1];
        int a = axis == 'x' ? 0 : axis == 'y' ? 1 : axis == 'z' ? 2 : -1;
        if (a < 0) continue;
        const size_t index = size_t(index_c - '0');
        auto& to = bits[size_t(a)];
        if (to.size() <= index) to.resize(index + 1, 0);
        to[index] = bit;
    }
    const std::vector<size_t> order = kind == 2 ? std::vector<size_t>{1, 0, 2} : std::vector<size_t>{1, 0};
    size_t k = 0;
    for (uint32_t bit = 8; bit < block_log2; ++bit, ++k) bits[order[k % order.size()]].push_back(bit);
    SwizzleTable t;
    for (size_t a = 0; a < 3; ++a) {
        const size_t n = size_t(1) << bits[a].size();
        t.axes[a].resize(n);
        for (size_t c = 0; c < n; ++c) {
            uint32_t v = 0;
            for (size_t i = 0; i < bits[a].size(); ++i) v += uint32_t((c >> i) & 1u) << bits[a][i];
            t.axes[a][c] = v;
        }
    }
    return t;
}

// All 3 kinds x 5 element sizes x 3 block sizes (256 B, 4 KiB, 64 KiB).
const SwizzleTable* swizzle_table(uint32_t kind, uint32_t element_log2, uint32_t block_log2) {
    static const auto tables = [] {
        std::vector<SwizzleTable> v;
        for (uint32_t kd = 0; kd < 3; ++kd)
            for (uint32_t e = 0; e < 5; ++e)
                for (uint32_t b = 0; b < 3; ++b) v.push_back(build_table(kd, e, 8 + 4 * b));
        return v;
    }();
    return &tables[(kind * 5 + element_log2) * 3 + (block_log2 - 8) / 4];
}

uint8_t log2u(uint32_t v) { return uint8_t(std::countr_zero(v)); }

// HwlComputeSurfaceInfoLinear: rows aligned to 256 bytes, mips packed
// smallest first; a 3D texture's depth slices each hold the chain.
Layout linear(const Desc& d) {
    const uint64_t bpe = d.element_bytes;
    const uint32_t align = 256 / d.element_bytes;
    const bool three_d = d.dimension == Dimension::Tex3d;
    std::vector<Mip> mips;
    uint64_t offset = 0;
    for (uint32_t i = d.mips; i-- > 0;) {
        const uint32_t h = padded_dim(d.height, i, d.block);
        const uint32_t pitch = next_multiple(padded_dim(d.width, i, d.block), align);
        mips.push_back(Mip{dim(d.width, i, d.block), dim(d.height, i, d.block), three_d ? dim(d.depth, i, 1) : 1u,
                           pitch, h, three_d ? d.depth : 1u, offset, std::nullopt});
        offset += uint64_t(pitch) * uint64_t(h) * bpe;
    }
    std::reverse(mips.begin(), mips.end());
    Layout l;
    l.desc = d;
    l.block = {align, 1, 1};
    l.block_log2 = {log2u(align), 0, 0};
    l.thick = false;
    l.slices = d.depth;
    l.slice_size = offset;
    l.size = offset * uint64_t(d.depth);
    l.alignment = 256;
    l.first_tail_mip = d.mips;
    l.mips = std::move(mips);
    return l;
}

Layout tiled(const Desc& d, uint32_t block_log2) {
    const uint32_t element_log2 = uint32_t(std::countr_zero(d.element_bytes));
    const uint64_t bpe = d.element_bytes;
    const uint64_t block_bytes = uint64_t(1) << block_log2;
    const bool thick = d.dimension == Dimension::Tex3d && (d.swizzle.standard() || d.swizzle.display());
    std::array<uint32_t, 3> block;
    if (thick) { // ComputeThickBlockDimension
        const uint32_t amp = (block_log2 - 10) / 3, rest = (block_log2 - 10) % 3;
        const auto& b = kBlock1k_3d[element_log2];
        block = {b[0] << amp, b[1] << (amp + rest / 2), b[2] << (amp + (rest != 0 ? 1u : 0u))};
    } else { // ComputeThinBlockDimension
        const uint32_t samples_log2 = uint32_t(std::countr_zero(d.samples));
        const uint32_t elements_log2 = block_log2 - element_log2 - samples_log2;
        const bool wide = (samples_log2 & 1u) == 0 || (block_log2 & 1u) != 0;
        const uint32_t w = (elements_log2 + (wide ? 1u : 0u)) / 2;
        block = {1u << w, 1u << (elements_log2 - w), 1u};
    }
    uint32_t slices = next_multiple(d.depth, block[2]);
    const bool three_d = d.dimension == Dimension::Tex3d;
    auto mip_depth = [&](uint32_t i) { return thick ? padded_dim(d.depth, i, 1) : 1u; };
    auto depth_of = [&](uint32_t i) { return three_d ? dim(d.depth, i, 1) : 1u; };
    auto width = [&](uint32_t i) { return dim(d.width, i, d.block); };
    auto height = [&](uint32_t i) { return dim(d.height, i, d.block); };
    const bool addressable = !d.swizzle.xor_mode() && d.samples == 1;
    const SwizzleTable* table = nullptr;
    if (addressable) table = swizzle_table(thick ? 2u : (d.swizzle.display() ? 1u : 0u), element_log2, block_log2);

    std::vector<Mip> mips;
    mips.reserve(d.mips);
    uint32_t first_tail_mip = d.mips;
    uint64_t slice_size = 0;
    if (d.mips == 1) {
        const uint32_t pitch = next_multiple(width(0), block[0]);
        const uint32_t rows = next_multiple(height(0), block[1]);
        mips.push_back(Mip{width(0), height(0), depth_of(0), pitch, rows, three_d ? slices : 1u, 0, std::nullopt});
        slice_size = uint64_t(pitch) * uint64_t(rows) * (thick ? uint64_t(slices) : 1u) * bpe * uint64_t(d.samples);
    } else {
        // GetMipTailDim: the largest mip the tail takes.
        auto tail_max = block;
        if (thick) {
            switch (block_log2 % 3) {
            case 0: tail_max[1] >>= 1; break;
            case 1: tail_max[0] >>= 1; break;
            default: tail_max[2] >>= 1; break;
            }
        } else {
            tail_max[0] >>= 1;
        }
        // GetMaxNumMipsInTail; 256-byte blocks have no tail.
        const uint32_t effective = thick ? block_log2 - (block_log2 - 8) / 3 : block_log2;
        const uint32_t max_in_tail = effective == 8 ? 0u : effective <= 11 ? 1u + (1u << (effective - 9)) : effective - 4;
        // dsMipmapHtileFix: 8- and 16-bit depth enter the tail as 32-bit.
        auto fixed = tail_max;
        if (d.swizzle.z_order() && element_log2 <= 1) {
            const auto& b = kBlock256_2d[element_log2];
            fixed[0] /= b[0] / kBlock256_2d[2][0];
            fixed[1] /= b[1] / kBlock256_2d[2][1];
        }
        std::array<uint64_t, kMaxMips> sizes{};
        for (uint32_t i = 0; i < d.mips; ++i) {
            const uint32_t w = padded_dim(d.width, i, d.block), h = padded_dim(d.height, i, d.block);
            if (w <= fixed[0] && h <= fixed[1] && (!thick || mip_depth(i) <= fixed[2]) && d.mips - i <= max_in_tail) {
                first_tail_mip = i;
                slice_size += thick ? block_bytes : block_bytes / uint64_t(block[2]);
                break;
            }
            const uint32_t pitch = next_multiple(w, block[0]);
            const uint32_t rows = next_multiple(h, block[1]);
            const uint32_t depth = next_multiple(mip_depth(i), block[2]);
            const uint64_t one = uint64_t(pitch) * uint64_t(rows) * bpe;
            const uint64_t size = thick ? one * uint64_t(depth) : one;
            slice_size += size;
            sizes[i] = size;
            mips.push_back(Mip{width(i), height(i), depth_of(i), pitch, rows, three_d ? depth : 1u, 0, std::nullopt});
        }
        // Standard mips from the smallest up, after the tail block.
        uint64_t offset = first_tail_mip < d.mips ? block_bytes : 0;
        for (uint32_t i = first_tail_mip; i-- > 0;) {
            mips[i].offset = offset;
            offset += sizes[i];
        }
        uint32_t micro[2];
        if (thick) {
            micro[0] = kBlock256_3d[element_log2][0];
            micro[1] = kBlock256_3d[element_log2][1];
        } else {
            micro[0] = kBlock256_2d[element_log2][0];
            micro[1] = kBlock256_2d[element_log2][1];
        }
        uint32_t pitch = tail_max[0], rows = tail_max[1];
        for (uint32_t i = first_tail_mip; i < d.mips; ++i) {
            const uint32_t m = max_in_tail - 1 - (i - first_tail_mip);
            const uint32_t off = m > 6 ? 16u << m : m << 8;
            // Address bits 8.. of the offset, odd ones x, even ones y.
            auto bits = [&](uint32_t from) {
                uint32_t v = 0;
                for (uint32_t b = 0; b < 6; ++b) v += ((off >> (from + 2 * b)) & 1u) << b;
                return v;
            };
            uint32_t x = bits(9), y = bits(8);
            if ((block_log2 & 1u) != 0) {
                std::swap(x, y);
                if ((element_log2 & 1u) != 0) {
                    y = (y << 1) | (x & 1u);
                    x >>= 1;
                }
            }
            const uint32_t tx = x * micro[0], ty = y * micro[1], tz = 0;
            uint32_t tail_offset;
            if (thick) {
                if (table) {
                    tail_offset = table->axes[0][tx] | table->axes[1][ty] | table->axes[2][tz];
                } else {
                    tail_offset = 0;
                    for (uint32_t b = 0; b < 6; ++b)
                        tail_offset += (((y >> b) & 1u) << (8 + 3 * b)) | (((x >> b) & 1u) << (9 + 3 * b));
                }
            } else {
                tail_offset = off;
            }
            mips.push_back(Mip{width(i), height(i), depth_of(i), pitch, rows,
                               thick ? next_multiple(mip_depth(i), kBlock256_3d[element_log2][2]) : 1u, 0,
                               Tail{tail_offset, tx, ty, tz}});
            pitch = std::max(pitch >> 1, micro[0]);
            rows = std::max(rows >> 1, micro[1]);
        }
    }
    // Thick 3D layouts pack each mip's slabs contiguously: one logical slice.
    slices = thick ? 1u : slices / block[2];
    Layout l;
    l.desc = d;
    l.block = block;
    l.block_log2 = {log2u(block[0]), log2u(block[1]), log2u(block[2])};
    l.thick = thick;
    l.slices = slices;
    l.slice_size = slice_size;
    l.size = slice_size * uint64_t(slices);
    l.alignment = block_bytes;
    l.first_tail_mip = first_tail_mip;
    l.mips = std::move(mips);
    l.table = table;
    return l;
}

void set(Error* e, Error v) {
    if (e) *e = v;
}

} // namespace

std::optional<Layout> Layout::create(const Desc& d) {
    const auto block_log2 = d.swizzle.block_log2();
    if (!block_log2) return std::nullopt;
    auto in = [](uint32_t v, uint32_t lo, uint32_t hi) { return v >= lo && v <= hi; };
    const uint32_t m = d.swizzle.mode;
    const bool valid = in(d.width, 1, kMaxExtent) && in(d.height, 1, kMaxExtent) && in(d.depth, 1, kMaxExtent) &&
                       in(d.mips, 1, kMaxMips) && pow2(d.element_bytes) && d.element_bytes <= 16 &&
                       (d.block == 1 || d.block == 4) && pow2(d.samples) && d.samples <= 8 &&
                       (d.samples == 1 || (d.dimension == Dimension::Tex2d && d.mips == 1)) &&
                       (d.dimension != Dimension::Tex1d || d.height == 1) &&
                       (d.dimension != Dimension::Tex3d || m == 0 || m == 5 || m == 9 || m == 17 || m == 21 ||
                        (m >= 24 && m <= 27));
    if (!valid) return std::nullopt;
    return *block_log2 == 0 ? linear(d) : tiled(d, *block_log2);
}

bool Layout::offset(uint32_t mip, uint32_t x, uint32_t y, uint32_t z, uint64_t* out, Error* error) const {
    if (mip >= mips.size()) {
        set(error, Error::Invalid);
        return false;
    }
    const Mip& mp = mips[mip];
    const uint32_t depth = desc.dimension == Dimension::Tex3d ? mp.depth : slices;
    const bool inside = x < mp.width && y < mp.height && z < depth;
    if (!inside || !addressable()) {
        set(error, inside ? Error::Unsupported : Error::Invalid);
        return false;
    }
    uint32_t slice = z, zin = 0;
    if (thick) {
        slice = z >> block_log2[2];
        zin = z & ((1u << block_log2[2]) - 1u);
    }
    uint64_t base;
    if (thick) {
        const uint64_t slab = uint64_t(mp.pitch) * uint64_t(mp.rows) * uint64_t(block[2]) * uint64_t(desc.element_bytes);
        base = mp.offset + uint64_t(slice) * slab;
    } else {
        base = uint64_t(slice) * slice_size + mp.offset;
    }
    if (desc.swizzle.mode == Swizzle::kLinear) {
        *out = base + (uint64_t(y) * uint64_t(mp.pitch) + uint64_t(x)) * uint64_t(desc.element_bytes);
        return true;
    }
    const auto& axes = table->axes;
    const uint32_t log2 = uint32_t(std::countr_zero(alignment));
    const uint32_t ty = y + (mp.tail ? mp.tail->y : 0u), tz = zin + (mp.tail ? mp.tail->z : 0u);
    const uint32_t tx = x + (mp.tail ? mp.tail->x : 0u);
    const uint64_t blocks = uint64_t(ty >> block_log2[1]) * uint64_t(mp.pitch >> block_log2[0]);
    const uint64_t row = (blocks << log2) + uint64_t(axes[1][ty & ((1u << block_log2[1]) - 1u)] | axes[2][tz]);
    const uint64_t column = (uint64_t(tx >> block_log2[0]) << log2) + uint64_t(axes[0][tx & ((1u << block_log2[0]) - 1u)]);
    *out = base + row + column;
    return true;
}

uint64_t Layout::bytes_from(uint32_t first) const {
    const bool whole = first == 0 || slices != 1 || thick || desc.dimension == Dimension::Tex3d || desc.samples != 1 ||
                       first >= desc.mips;
    if (whole) return size;
    uint64_t best = 0;
    bool any = false;
    for (size_t i = first; i < mips.size(); ++i) {
        const Mip& m = mips[i];
        const uint64_t v = m.tail ? alignment
                                  : m.offset + uint64_t(m.pitch) * uint64_t(m.rows) * uint64_t(desc.element_bytes);
        best = any ? std::max(best, v) : v;
        any = true;
    }
    return std::min(any ? best : size, size);
}

namespace {

template <bool Detile, class Tiled, class Linear>
bool copy(const Layout& l, Tiled tiled, uint32_t mip, uint32_t slice, Linear linear, size_t row_pitch,
          size_t depth_pitch, Error* error) {
    if (mip >= l.mips.size()) {
        set(error, Error::Invalid);
        return false;
    }
    const Mip& m = l.mips[mip];
    const bool three_d = l.desc.dimension == Dimension::Tex3d;
    const uint32_t depth = three_d ? m.depth : 1u;
    if (!three_d && slice >= l.slices) {
        set(error, Error::Invalid);
        return false;
    }
    const size_t eb = l.desc.element_bytes;
    if (size_t(m.width) * eb > row_pitch) {
        set(error, Error::TooSmall);
        return false;
    }
    for (uint32_t z = 0; z < depth; ++z)
        for (uint32_t y = 0; y < m.height; ++y)
            for (uint32_t x = 0; x < m.width; ++x) {
                uint64_t at = 0;
                if (!l.offset(mip, x, y, three_d ? z : slice, &at, error)) return false;
                const size_t lin = size_t(z) * depth_pitch + size_t(y) * row_pitch + size_t(x) * eb;
                if (at + eb > tiled.size() || lin + eb > linear.size()) {
                    set(error, Error::TooSmall);
                    return false;
                }
                if constexpr (Detile)
                    std::memcpy(linear.data() + lin, tiled.data() + at, eb);
                else
                    std::memcpy(tiled.data() + at, linear.data() + lin, eb);
            }
    return true;
}

} // namespace

bool Layout::detile(std::span<const std::byte> tiled, uint32_t mip, uint32_t slice, std::span<std::byte> linear,
                    size_t row_pitch, size_t depth_pitch, Error* error) const {
    return copy<true>(*this, tiled, mip, slice, linear, row_pitch, depth_pitch, error);
}

bool Layout::tile(std::span<std::byte> tiled, uint32_t mip, uint32_t slice, std::span<const std::byte> linear,
                  size_t row_pitch, size_t depth_pitch, Error* error) const {
    return copy<false>(*this, tiled, mip, slice, linear, row_pitch, depth_pitch, error);
}

std::optional<Format> format(uint32_t dxgi) {
    auto in = [&](uint32_t a, uint32_t b) { return dxgi >= a && dxgi <= b; };
    if (in(1, 4)) return Format{16, 1, false};
    if (in(9, 18)) return Format{8, 1, false};
    if (in(19, 22) || in(44, 47)) return Format{4, 1, true};
    if (in(23, 43) || dxgi == 67 || in(87, 93) || dxgi == 116 || dxgi == 117) return Format{4, 1, false};
    if (in(48, 59) || dxgi == 85 || dxgi == 86 || dxgi == 115) return Format{2, 1, false};
    if (in(118, 120)) return Format{2, 1, true};
    if (in(60, 65)) return Format{1, 1, false};
    if (in(70, 72) || in(79, 81)) return Format{8, 4, false};
    if (in(73, 78) || in(82, 84) || in(94, 99)) return Format{16, 4, false};
    return std::nullopt;
}

std::optional<Texture> Texture::create(const TextureDesc& d) {
    const auto f = format(d.format);
    if (!f) return std::nullopt;
    const uint32_t depth3d = d.dimension == Dimension::Tex3d ? d.depth_or_array : 1;
    uint32_t mips = d.mips;
    if (mips == 0) mips = 32 - uint32_t(std::countl_zero(std::max({d.width, d.height, depth3d, 1u})));
    auto plane = [&](uint32_t bytes) {
        Desc p;
        p.dimension = d.dimension;
        p.width = d.width;
        p.height = d.height;
        p.depth = d.depth_or_array;
        p.mips = mips;
        p.element_bytes = bytes;
        p.block = f->block;
        p.samples = std::max(d.samples, 1u);
        p.swizzle = d.swizzle;
        return Layout::create(p);
    };
    Texture t;
    auto first = plane(f->bytes);
    if (!first) return std::nullopt;
    t.planes.push_back({0, false, std::move(*first)});
    if (f->stencil) {
        auto second = plane(1);
        if (!second) return std::nullopt;
        const uint64_t a = second->alignment;
        const uint64_t offset = (t.planes[0].layout.size + a - 1) / a * a;
        t.planes.push_back({offset, true, std::move(*second)});
    }
    const Plane& last = t.planes.back();
    t.size = last.offset + last.layout.size;
    t.alignment = 1;
    for (const auto& p : t.planes) t.alignment = std::max(t.alignment, p.layout.alignment);
    return t;
}

} // namespace larpvk::texlayout
