// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
enum class ConsoleTab : unsigned { favorites, myLibrary, allGames, search, settings, count };
enum class Dialog { none, details, account, endGame };
enum class QuickRow : unsigned { resume, stats, sync, remoteInput, endGame, count };
enum class UiSound : unsigned { none, focusMove, tabSwitch, select, back, toggle, quickMenu, launchGame, errorSoft };
// What the controller has selected. Everything else on screen comes from opennow::Snapshot.
struct UiState {
    ConsoleTab tab=ConsoleTab::myLibrary;
    unsigned selected=0;                 // game, on every tab but Settings
    unsigned settingRow=0;
    std::string searchInput;
    bool searchOnResults=false;
    bool keyboardOpen=false;             // true while Xbox OS native virtual keyboard is showing
    bool wantKeyboard=false;             // latched request for host to open the native keyboard
    Dialog dialog=Dialog::none;
    unsigned dialogFocus=0;              // 0 is always the choice that changes nothing
    bool quickMenu=false;
    unsigned quickRow=0;
    float exitHold=0;                    // 0 to 1 while View and Menu are held in a game
    bool operator==(const UiState&) const=default;
};
