// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <optional>
namespace opennow {
struct Rumble {
    std::uint8_t controllerId=0;
    std::uint16_t lowFrequency=0, highFrequency=0;
    std::uint32_t durationMs=1000;
};
using RumbleBatch=std::array<std::optional<Rumble>,4>;
}
