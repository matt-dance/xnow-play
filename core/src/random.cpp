// SPDX-License-Identifier: GPL-3.0-or-later
#include "random.hpp"
#include "platform.h"
namespace opennow {
bool randomBytes(void* output, std::size_t length) noexcept {
    if (!length) return true;
    return output && opennow_entropy(output, length) == 0;
}
}
