// SPDX-License-Identifier: GPL-3.0-or-later
// Which console this is, what the display can do, and switching it to 120 Hz for a game. UI thread only.
#pragma once
#include "preferences.hpp"
#include <cstdint>
struct DisplaySize { std::uint32_t width=1920,height=1080; };
opennow::Device detectDevice();
DisplaySize displaySize();
// fps above 60 asks for a 120 Hz mode, preferring one at least as tall as the stream. Anything else, or 0,
// returns to the user's own mode if this app changed it.
void matchDisplay(int fps,int height);
