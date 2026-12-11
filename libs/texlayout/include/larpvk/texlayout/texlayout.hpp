// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Texture layouts of the console GPU (RDNA2, GFX10.3): a texture's size and
// alignment, where each mip and array slice starts, and the byte offset of
// each element in tiled memory. Under S5 design A this is the one copy left
// for title memory: the host GPU samples only its own tiled images, so a
// texture the title writes is detiled (S5 §3.5).
//
// Derived from larp crates/larp-formats/src/texture.rs @ 9135afc (the
// layout and addressing: Swizzle, Layout::new, offset, addressable,
// bytes_from). Not ported: the strip-coalesced copy plans and `walk`
// (CPU speed paths; tile/detile here go element by element) and
// Format/Texture (planes and DXGI formats).
//
// The fork's algorithm follows AMD's address library (addrlib), as shipped
// in Mesa under src/amd/addrlib (gfx10addrlib.cpp, addrlib2.cpp,
// gfx10SwizzlePattern.h). addrlib carries this notice:
//
// Copyright (C) 2007-2026 Advanced Micro Devices, Inc. All rights reserved.
// SPDX-License-Identifier: MIT
//
// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the
// "Software"), to deal in the Software without restriction, including
// without limitation the rights to use, copy, modify, merge, publish,
// distribute, sublicense, and/or sell copies of the Software, and to permit
// persons to whom the Software is furnished to do so, subject to the
// following conditions: the above copyright notice and this permission
// notice shall be included in all copies or substantial portions of the
// Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
// EXPRESS OR IMPLIED.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace larpvk::texlayout {

/// A swizzle mode, by its hardware number (addrlib's ADDR_SW_* order).
struct Swizzle {
    uint32_t mode = 0;
    static constexpr uint32_t kLinear = 0, k256B_S = 1, k256B_D = 2, k4KB_S = 5, k4KB_D = 6, k64KB_S = 9,
                              k64KB_D = 10, k64KB_S_T = 17, k64KB_D_T = 18, k4KB_S_X = 21, k4KB_D_X = 22,
                              k4KB_R_X = 23, k64KB_Z_X = 24, k64KB_S_X = 25, k64KB_D_X = 26, k64KB_R_X = 27;
    /// log2 of the block size in bytes (0 for linear); nullopt for modes
    /// GFX10 does not have.
    std::optional<uint32_t> block_log2() const;
    bool standard() const;
    bool display() const;
    bool z_order() const { return mode == 24; }
    /// Pipe and bank XOR modes (_T, _X): addresses depend on the GPU's pipe
    /// configuration.
    bool xor_mode() const { return mode >= 16; }
};

enum class Dimension { Tex1d, Tex2d, Tex3d };

enum class Error {
    Invalid,     ///< the description makes no texture, or a coordinate is outside
    Unsupported, ///< valid, but addressing is not implemented (XOR modes, MSAA)
    TooSmall,    ///< a buffer is smaller than the layout or rows need
};

/// One plane of a texture.
struct Desc {
    Dimension dimension = Dimension::Tex2d;
    uint32_t width = 1, height = 1;
    uint32_t depth = 1; ///< depth of a 3D texture, else the array size
    uint32_t mips = 1;
    uint32_t element_bytes = 4; ///< 1, 2, 4, 8 or 16
    uint32_t block = 1;         ///< texels per element side: 1, or 4 (block compression)
    uint32_t samples = 1;
    Swizzle swizzle{};
};

struct Tail {
    uint32_t offset, x, y, z;
};

/// Where one mip lives inside a slice.
struct Mip {
    uint32_t width, height, depth; ///< in elements
    uint32_t pitch, rows, depth_pitch;
    uint64_t offset; ///< of its first block in the slice (0 in the tail)
    std::optional<Tail> tail;
};

/// Byte offsets inside a block for each coordinate along X, Y and Z.
struct SwizzleTable {
    std::array<std::vector<uint32_t>, 3> axes;
};

struct Layout {
    Desc desc;
    std::array<uint32_t, 3> block{};
    std::array<uint8_t, 3> block_log2{};
    bool thick = false;
    uint32_t slices = 0;
    uint64_t slice_size = 0, size = 0, alignment = 0;
    uint32_t first_tail_mip = 0;
    std::vector<Mip> mips;
    const SwizzleTable* table = nullptr; ///< null for linear and unsupported modes

    /// The layout of `d`; nullopt when the description makes no texture
    /// (zero size, bad element size, a mode this dimension cannot use, too
    /// many mips): the fork's Error::Invalid.
    static std::optional<Layout> create(const Desc& d);

    /// Whether offset() works: linear, and the modes without XOR, single-sampled.
    bool addressable() const { return desc.swizzle.mode == Swizzle::kLinear || table != nullptr; }

    /// Byte offset of element (x, y) of mip `mip` in array slice or depth slice z.
    bool offset(uint32_t mip, uint32_t x, uint32_t y, uint32_t z, uint64_t* out, Error* error = nullptr) const;

    /// Depth slices a subresource of mip `mip` covers (3D), else 1.
    uint32_t subresource_depth(uint32_t mip) const { return mip < mips.size() ? mips[mip].depth : 0; }

    /// The bytes from the texture's start that mip `first` and the smaller
    /// ones take (streamed textures hold only the smaller mips).
    uint64_t bytes_from(uint32_t first) const;

    /// Element-by-element copies of one subresource between tiled memory
    /// and linear rows (`row_pitch` bytes apart, depth slices
    /// `depth_pitch`): mip `mip` of array slice `slice` (3D: every depth
    /// slice of the mip, `slice` 0).
    bool detile(std::span<const std::byte> tiled, uint32_t mip, uint32_t slice, std::span<std::byte> linear,
                size_t row_pitch, size_t depth_pitch, Error* error = nullptr) const;
    bool tile(std::span<std::byte> tiled, uint32_t mip, uint32_t slice, std::span<const std::byte> linear,
              size_t row_pitch, size_t depth_pitch, Error* error = nullptr) const;
};

/// What a DXGI format stores per element: bytes, texels per element side
/// (4 for block compression), and whether its stencil is a second plane
/// (the GPU keeps depth and stencil apart).
struct Format {
    uint32_t bytes = 0, block = 1;
    bool stencil = false;
};

/// By DXGI format number; nullopt for 96-bit, 1-bit, packed 4:2:2 and video
/// formats (the fork has no layout for them either).
std::optional<Format> format(uint32_t dxgi);

/// A texture as the console allocates it: a D3D12-style description with
/// a swizzle mode.
struct TextureDesc {
    Dimension dimension = Dimension::Tex2d;
    uint32_t width = 1, height = 1;
    uint32_t depth_or_array = 1; ///< depth of a 3D texture, else the array size
    uint32_t mips = 1;           ///< 0: the full chain
    uint32_t format = 0;         ///< DXGI format number
    uint32_t samples = 1;
    Swizzle swizzle{};
};

struct Plane {
    uint64_t offset = 0; ///< from the start of the texture
    bool stencil = false;
    Layout layout;
};

/// Every data plane of a texture (depth, then stencil), one after the
/// other. As in the fork, no compression metadata planes (HTILE, CMASK,
/// FMASK, DCC): only the host GPU renders those textures.
struct Texture {
    std::vector<Plane> planes;
    uint64_t size = 0, alignment = 1;
    static std::optional<Texture> create(const TextureDesc& d);
};

} // namespace larpvk::texlayout
