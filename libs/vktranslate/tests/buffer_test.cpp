// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/buffer.hpp"

#include <gtest/gtest.h>

using namespace larpvk::translate;

TEST(BufferView, StructuredUnalignedIsShifted) {
    // 100 elements of 12 bytes from element 3: begins 36 bytes in.
    const std::array<uint32_t, 10> d{0, 1, 0x1688, 0, 3, 0, 100, 12, 0};
    const BufferView v = srv_buffer(0x10000, d, 16);
    EXPECT_EQ(v.type, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    EXPECT_EQ(v.range.address, 0x10020u);
    EXPECT_EQ(v.shift, 4u);
    EXPECT_EQ(v.range.size, 4u + 1200u);
    EXPECT_EQ(v.stride_word, 12u);
    EXPECT_TRUE(v.ok);
}

TEST(BufferView, RawCountsDwords) {
    const std::array<uint32_t, 10> d{39, 1, 0x1688, 0, 2, 0, 64, 0, 1};
    const BufferView v = srv_buffer(0x20000, d, 16);
    EXPECT_EQ(v.range.address, 0x20000u);
    EXPECT_EQ(v.shift, 8u);
    EXPECT_EQ(v.range.size, 8u + 256u);
    EXPECT_EQ(v.stride_word, 1u);
}

TEST(BufferView, TypedIntegerUav) {
    // R16G16B16A16_UINT (12), from element 5, 10 elements; counter at +256.
    const std::array<uint32_t, 10> d{12, 1, 5, 0, 10, 0, 256, 0, 0};
    const BufferView v = uav_buffer(0x30000, 0x40000, d, 16);
    EXPECT_EQ(v.type, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER);
    EXPECT_EQ(v.format, VK_FORMAT_R16G16B16A16_UINT);
    EXPECT_EQ(v.range.address, 0x30000u + 40u);
    EXPECT_EQ(v.range.size, 80u);
    EXPECT_EQ(v.shift, 0u);
    EXPECT_EQ(v.stride_word, 8u | 1u << 31);
    EXPECT_EQ(v.counter, 0x40100u);
}

TEST(BufferView, NotABuffer) {
    const std::array<uint32_t, 10> tex{28, 4};
    EXPECT_FALSE(srv_buffer(0x1000, tex, 16).ok);
}

TEST(BufferView, Constant) {
    const BufferView v = cbv(0x50000, 256);
    EXPECT_EQ(v.type, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    EXPECT_TRUE(v.ok);
    EXPECT_FALSE(cbv(0x50000, 65536 + 256).ok);
}
