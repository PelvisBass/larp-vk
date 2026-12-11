// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace larpvk::translate {

/// Version of the translation tables. Bump the minor number whenever any
/// table's output changes, so caches keyed on it are invalidated.
struct Version {
    uint32_t major;
    uint32_t minor;
};

Version version() noexcept;

} // namespace larpvk::translate
