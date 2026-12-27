// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "preferences.hpp"
#include <cstdint>
struct DisplaySize { std::uint32_t width=1920,height=1080; };
// UI thread only. Recheck after startup, in Settings and during mode switches.
opennow::Device detectDevice();
void refreshDisplay(opennow::Device&);
DisplaySize displaySize(const opennow::Device&);
void matchDisplay(int fps,int height,bool hdr=false); // (0,0,false) restores the user's mode
