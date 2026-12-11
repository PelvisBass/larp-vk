// SPDX-License-Identifier: GPL-3.0-or-later
#include "larpvk/translate/version.hpp"

#include <gtest/gtest.h>

TEST(Version, IsPreRelease) {
    EXPECT_EQ(larpvk::translate::version().major, 0u);
}
