// SPDX-License-Identifier: GPL-3.0-or-later
// Turns the controller into menu actions. No Windows types, so the tests can drive it.
#pragma once
#include "app.hpp"
#include "ui_state.hpp"
#include <array>
class Navigation {
public:
    // Call once per loop. True while the controller belongs to the game.
    bool update(const opennow::Snapshot&,const opennow::GamepadState&,std::uint64_t nowUs,opennow::App&);
    const UiState& ui() const noexcept {return ui_;}
    UiSound takeSound() noexcept {const auto s=sound_;sound_=UiSound::none;return s;}
    bool takeKeyboardRequest() noexcept {const bool w=ui_.wantKeyboard;ui_.wantKeyboard=false;return w;}
    void setKeyboardOpen(bool open) noexcept {ui_.keyboardOpen=open;}
    void onKeyboardText(const std::string& text) noexcept;
    void onKeyboardSubmit(const std::string& text,opennow::App&);
    void onKeyboardCancel() noexcept;
private:
    struct Input {std::uint16_t pressed=0;int dx=0,dy=0;bool previousPage=false,nextPage=false;};
    Input read(const opennow::GamepadState&,std::uint64_t now) noexcept;
    bool game(const opennow::Snapshot&,const Input&,std::uint16_t buttons,std::uint64_t now,opennow::App&);
    void menus(const opennow::Snapshot&,const Input&,opennow::App&);
    void dialog(const opennow::Snapshot&,const Input&,opennow::App&);
    void search(const opennow::Snapshot&,const Input&,opennow::App&);
    void grid(const opennow::Snapshot&,const Input&,opennow::App&,bool featured);
    void switchTab(ConsoleTab,opennow::App&,bool openKeyboard=false);
    void submit(opennow::App&);
    void forgetAccount();
    void cue(UiSound s) noexcept {if(s!=UiSound::none)sound_=s;}
    UiState ui_;
    UiSound sound_=UiSound::none;
    opennow::Screen lastScreen_=opennow::Screen::starting;
    std::array<unsigned,static_cast<std::size_t>(ConsoleTab::count)> kept_{}; // the selection each tab returns to
    ConsoleTab beforeSettings_=ConsoleTab::myLibrary;
    std::string submitted_;bool awaitingResults_=false;
    std::uint16_t previous_=0;bool left_=false,right_=false;
    int heldX_=0,heldY_=0;std::uint64_t repeatAt_=0,holdSince_=0;bool holdDone_=false;
};
