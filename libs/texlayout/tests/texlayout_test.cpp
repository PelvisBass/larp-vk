// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/texlayout/texlayout.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cinttypes>
#include <tuple>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <string>

using namespace larpvk::texlayout;

namespace {

void fnv(uint64_t& h, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        h ^= (v >> (8 * i)) & 0xffu;
        h *= 0x100000001b3ull;
    }
}

// The sampling rule of tools/texture-golden/gen.rs.
std::vector<uint32_t> samples(uint32_t n) {
    std::vector<uint32_t> v;
    if (n <= 48) {
        for (uint32_t i = 0; i < n; ++i) v.push_back(i);
    } else {
        for (uint64_t i = 0; i < 48; ++i) v.push_back(uint32_t(i * uint64_t(n - 1) / 47));
    }
    return v;
}

const char* error_name(Error e) {
    switch (e) {
    case Error::Invalid: return "Invalid";
    case Error::Unsupported: return "Unsupported";
    default: return "TooSmall";
    }
}

// One golden line, as gen.rs's emit() prints it.
std::string line_for(const Desc& d, uint32_t dim_id) {
    char buf[512];
    std::string s;
    std::snprintf(buf, sizeof buf, "%u %u %u %u %u %u %u %u %u", dim_id, d.width, d.height, d.depth, d.mips,
                  d.element_bytes, d.block, d.samples, d.swizzle.mode);
    s = buf;
    const auto l = Layout::create(d);
    if (!l) return s + " err Invalid";
    std::snprintf(buf, sizeof buf, " ok %u %u %u %u %u %" PRIu64 " %" PRIu64 " %" PRIu64 " %u %u %" PRIu64, l->block[0],
                  l->block[1], l->block[2], unsigned(l->thick), l->slices, l->slice_size, l->size, l->alignment,
                  l->first_tail_mip, unsigned(l->addressable()), l->bytes_from(1));
    s += buf;
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < l->mips.size(); ++i) {
        const Mip& m = l->mips[i];
        for (uint64_t v : {uint64_t(m.width), uint64_t(m.height), uint64_t(m.depth), uint64_t(m.pitch),
                           uint64_t(m.rows), uint64_t(m.depth_pitch), m.offset})
            fnv(h, v);
        if (m.tail) {
            fnv(h, 1);
            for (uint32_t v : {m.tail->offset, m.tail->x, m.tail->y, m.tail->z}) fnv(h, v);
        } else {
            fnv(h, 0);
        }
        const uint32_t depth = dim_id == 2 ? m.depth : l->slices;
        for (uint32_t z : samples(depth))
            for (uint32_t y : samples(m.height))
                for (uint32_t x : samples(m.width)) {
                    uint64_t o = 0;
                    Error e{};
                    if (!l->offset(i, x, y, z, &o, &e)) o = e == Error::Unsupported ? ~0ull - 1 : ~0ull;
                    fnv(h, o);
                }
    }
    std::snprintf(buf, sizeof buf, " %016" PRIx64, h);
    return s + buf;
}

} // namespace

// Every case of the fork's own implementation (texture.rs @ 9135afc), as
// digested by tools/texture-golden: layouts, mips, tails and offsets.
TEST(TexLayout, MatchesForkGoldens) {
    std::ifstream in(LARPVK_TEXLAYOUT_GOLDEN);
    ASSERT_TRUE(in) << LARPVK_TEXLAYOUT_GOLDEN;
    std::string want;
    int cases = 0, mismatches = 0;
    while (std::getline(in, want)) {
        std::istringstream f(want);
        uint32_t dim_id, w, h, dp, mips, eb, block, smp, sw;
        f >> dim_id >> w >> h >> dp >> mips >> eb >> block >> smp >> sw;
        Desc d;
        d.dimension = dim_id == 0 ? Dimension::Tex1d : dim_id == 1 ? Dimension::Tex2d : Dimension::Tex3d;
        d.width = w;
        d.height = h;
        d.depth = dp;
        d.mips = mips;
        d.element_bytes = eb;
        d.block = block;
        d.samples = smp;
        d.swizzle = Swizzle{sw};
        const std::string got = line_for(d, dim_id);
        ++cases;
        if (got != want && ++mismatches <= 5) ADD_FAILURE() << "want " << want << "\n got " << got;
    }
    EXPECT_EQ(mismatches, 0);
    EXPECT_GT(cases, 10000);
}

// Independent of the fork: in every addressable layout, offsets are
// distinct, element-aligned and inside the texture.
TEST(TexLayout, OffsetsDistinctAlignedInside) {
    int layouts = 0;
    for (uint32_t sw : {0u, 1u, 2u, 5u, 6u, 9u, 10u})
        for (uint32_t el = 0; el < 5; ++el)
            for (auto [w, h, d, dimn] : std::initializer_list<std::tuple<uint32_t, uint32_t, uint32_t, int>>{
                     {37, 21, 3, 1}, {64, 64, 1, 1}, {300, 7, 2, 1}, {19, 23, 11, 2}, {130, 1, 1, 0}}) {
                Desc desc;
                desc.dimension = dimn == 0 ? Dimension::Tex1d : dimn == 1 ? Dimension::Tex2d : Dimension::Tex3d;
                desc.width = w;
                desc.height = h;
                desc.depth = d;
                desc.element_bytes = 1u << el;
                desc.swizzle = Swizzle{sw};
                desc.mips = 1;
                for (uint32_t v = std::max({w, h, dimn == 2 ? d : 1u}); v > 1; v >>= 1) ++desc.mips;
                const auto l = Layout::create(desc);
                if (!l || !l->addressable()) continue;
                ++layouts;
                std::set<uint64_t> seen;
                for (uint32_t m = 0; m < l->mips.size(); ++m) {
                    const uint32_t depth = dimn == 2 ? l->mips[m].depth : l->slices;
                    for (uint32_t z = 0; z < depth; ++z)
                        for (uint32_t y = 0; y < l->mips[m].height; ++y)
                            for (uint32_t x = 0; x < l->mips[m].width; ++x) {
                                uint64_t o = 0;
                                ASSERT_TRUE(l->offset(m, x, y, z, &o));
                                ASSERT_EQ(o % desc.element_bytes, 0u);
                                ASSERT_LE(o + desc.element_bytes, l->size);
                                ASSERT_TRUE(seen.insert(o).second) << "sw " << sw << " mip " << m;
                            }
                }
            }
    EXPECT_GT(layouts, 100);
}

TEST(TexLayout, TileDetileRoundTrip) {
    Desc d;
    d.width = 100;
    d.height = 37;
    d.mips = 7;
    d.element_bytes = 4;
    d.swizzle = Swizzle{Swizzle::k64KB_D};
    const auto l = Layout::create(d);
    ASSERT_TRUE(l);
    std::vector<std::byte> tiled(size_t(l->size));
    for (uint32_t m = 0; m < l->mips.size(); ++m) {
        const auto& mp = l->mips[m];
        const size_t pitch = mp.width * 4u;
        std::vector<std::byte> lin(pitch * mp.height), back(lin.size());
        for (size_t i = 0; i < lin.size(); ++i) lin[i] = std::byte(uint8_t(i * 7 + m));
        ASSERT_TRUE(l->tile(tiled, m, 0, lin, pitch, 0));
        ASSERT_TRUE(l->detile(tiled, m, 0, back, pitch, 0));
        EXPECT_EQ(lin, back) << "mip " << m;
    }
}

TEST(TexLayout, XorModesAreLaidOutButNotAddressed) {
    Desc d;
    d.width = d.height = 256;
    d.swizzle = Swizzle{Swizzle::k64KB_R_X};
    const auto l = Layout::create(d);
    ASSERT_TRUE(l);
    EXPECT_FALSE(l->addressable());
    uint64_t o = 0;
    Error e{};
    EXPECT_FALSE(l->offset(0, 0, 0, 0, &o, &e));
    EXPECT_EQ(e, Error::Unsupported);
    d.swizzle = Swizzle{3}; // not a GFX10 mode
    EXPECT_FALSE(Layout::create(d));
    (void)error_name;
}

// Texture::create against the fork's Texture::new over every DXGI value
// 0-199 (tools/texture-golden: `gen textures`): sizes, alignments, planes.
TEST(TexLayout, TexturesMatchForkGoldens) {
    std::ifstream in(LARPVK_TEXLAYOUT_TEXTURES);
    ASSERT_TRUE(in.good());
    std::string line;
    int lines = 0, ok = 0, bad = 0;
    while (std::getline(in, line)) {
        std::istringstream is(line);
        uint32_t dxgi, dim, w, h, d, mips, samples, sw;
        std::string status;
        is >> dxgi >> dim >> w >> h >> d >> mips >> samples >> sw >> status;
        larpvk::texlayout::TextureDesc td;
        td.dimension = dim == 0 ? larpvk::texlayout::Dimension::Tex1d
                       : dim == 1 ? larpvk::texlayout::Dimension::Tex2d
                                  : larpvk::texlayout::Dimension::Tex3d;
        td.width = w;
        td.height = h;
        td.depth_or_array = d;
        td.mips = mips;
        td.format = dxgi;
        td.samples = samples;
        td.swizzle = larpvk::texlayout::Swizzle{sw};
        const auto t = larpvk::texlayout::Texture::create(td);
        ++lines;
        std::string got;
        if (!t) {
            got = "err";
        } else {
            got = "ok " + std::to_string(t->size) + " " + std::to_string(t->alignment);
            for (const auto& p : t->planes)
                got += " " + std::to_string(p.offset) + " " + std::to_string(p.stencil ? 1 : 0) + " " +
                       std::to_string(p.layout.size) + " " + std::to_string(p.layout.alignment);
            ++ok;
        }
        std::string want = status;
        if (status == "ok") {
            std::string rest;
            std::getline(is, rest);
            want += rest;
        }
        if (got != want) {
            if (++bad < 10) ADD_FAILURE() << line << "\n  got " << got;
        }
    }
    EXPECT_EQ(lines, 12600);
    EXPECT_EQ(bad, 0);
    EXPECT_GT(ok, 5000);
}
