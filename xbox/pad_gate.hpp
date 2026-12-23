// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "input/gamepad.hpp"
// Decides what the game sees of the controller. A button pressed for this app's menu never reaches the game,
// but sticks and triggers do from the first reading, so a stick held through a menu cannot stick in the game.
class PadGate {
public:
    static constexpr std::uint16_t chord=opennow::padView|opennow::padMenu;
    void open(std::uint16_t buttonsDown) noexcept {open_=true;held_=buttonsDown;}
    void close() noexcept {open_=false;}
    bool isOpen() const noexcept {return open_;}
    opennow::GamepadState filter(opennow::GamepadState pad) noexcept {
        held_&=pad.buttons;
        if((pad.buttons&chord)==chord)held_|=chord;
        pad.buttons&=static_cast<std::uint16_t>(~held_);
        return pad;
    }
private:
    bool open_=false;std::uint16_t held_=0;
};
