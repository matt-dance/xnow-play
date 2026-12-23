// SPDX-License-Identifier: GPL-3.0-or-later
// Dead zone curve adapted from OpenNOW ControllerInput.cpp, MIT, Copyright (c) 2025 Zortos (licenses/OpenNOW-Android.txt).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
namespace opennow {
// XInput button bits, which are also GeForce NOW's wire format.
enum PadButton : std::uint16_t { padUp=1, padDown=2, padLeft=4, padRight=8, padMenu=16, padView=32,
    padL3=64, padR3=128, padLB=256, padRB=512, padA=4096, padB=8192, padX=16384, padY=32768 };
struct GamepadState {
    std::uint16_t buttons=0, triggers=0; // triggers: left in the low byte, right in the high byte
    std::int16_t lx=0, ly=0, rx=0, ry=0; // up and right are positive
    bool connected=false;
    std::uint8_t neutral() const noexcept {return (lx==0&&ly==0?1:0)|(rx==0&&ry==0?2:0);}
    bool operator==(const GamepadState&) const noexcept=default;
};
// x and y in [-1, 1], up positive. Radial dead zone, rescaled so motion starts from zero.
inline std::pair<std::int16_t,std::int16_t> stick(double x,double y,int deadzonePercent) noexcept {
    const double magnitude=std::hypot(x,y),deadzone=deadzonePercent/100.0;
    if(!(magnitude>deadzone))return {};
    const double factor=(magnitude-deadzone)/((1.0-deadzone)*magnitude);
    const auto wire=[factor](double v){return static_cast<std::int16_t>(std::lround(std::clamp(v*factor,-1.0,1.0)*32767.0));};
    return {wire(x),wire(y)};
}
inline std::uint8_t trigger(double value) noexcept {return static_cast<std::uint8_t>(std::lround(std::clamp(value,0.0,1.0)*255.0));}
}
