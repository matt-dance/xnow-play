// SPDX-License-Identifier: GPL-3.0-or-later
#include "navigation.hpp"
#include "library_grid.hpp"
#include "pad_gate.hpp"
#include <algorithm>
#include <cstdlib>
#include <string_view>
using namespace opennow;
namespace {
constexpr std::uint64_t firstRepeatUs=260000,repeatUs=85000,endHoldUs=1500000;
constexpr std::size_t searchLimit=48;
unsigned step(unsigned at,int direction,unsigned count) noexcept {return (at+count+static_cast<unsigned>(direction>0)-static_cast<unsigned>(direction<0))%count;}
}
Navigation::Input Navigation::read(const GamepadState& pad,std::uint64_t now) noexcept {
    Input in;in.pressed=static_cast<std::uint16_t>(pad.buttons&~previous_);previous_=pad.buttons;
    const bool left=(pad.triggers&0xff)>=128,right=(pad.triggers>>8)>=128;
    in.previousPage=left&&!left_;in.nextPage=right&&!right_;left_=left;right_=right;
    int x=((pad.buttons&padRight)?1:0)-((pad.buttons&padLeft)?1:0),y=((pad.buttons&padDown)?1:0)-((pad.buttons&padUp)?1:0);
    if(!x&&!y) { // the stick moves along the axis it leans to most
        const int lx=std::abs(static_cast<int>(pad.lx)),ly=std::abs(static_cast<int>(pad.ly));
        if(lx>16000&&lx>=ly)x=pad.lx>0?1:-1;
        else if(ly>16000)y=pad.ly>0?-1:1;
    }
    if((x||y)&&(x!=heldX_||y!=heldY_)){in.dx=x;in.dy=y;repeatAt_=now+firstRepeatUs;}
    else if((x||y)&&now>=repeatAt_){in.dx=x;in.dy=y;repeatAt_=now+repeatUs;}
    heldX_=x;heldY_=y;
    return in;
}
bool Navigation::update(const Snapshot& view,const GamepadState& pad,std::uint64_t now,App& app) {
    const auto in=read(pad,now);
    if(view.screen==Screen::streaming)return game(view,in,pad.buttons,now,app);
    ui_.quickMenu=false;ui_.exitHold=0;holdSince_=0;holdDone_=false;
    if(ui_.dialog==Dialog::endGame)ui_.dialog=Dialog::none;
    menus(view,in,app);
    return false;
}
// View and Menu together: a tap opens the Quick Menu, holding them ends the game.
bool Navigation::game(const Snapshot& view,const Input& in,std::uint16_t buttons,std::uint64_t now,App& app) {
    if(ui_.dialog!=Dialog::endGame)ui_.dialog=Dialog::none;
    if((buttons&PadGate::chord)==PadGate::chord) {
        if(!holdSince_)holdSince_=now;
        const auto held=now-holdSince_;
        ui_.exitHold=holdDone_?0:std::min(1.f,static_cast<float>(held)/endHoldUs);
        if(!holdDone_&&held>=endHoldUs){holdDone_=true;ui_.exitHold=0;ui_.quickMenu=false;ui_.dialog=Dialog::none;app.back();return false;}
        return !ui_.quickMenu&&!holdDone_;
    }
    if(holdSince_) {
        const bool tapped=!holdDone_;holdSince_=0;holdDone_=false;ui_.exitHold=0;
        if(tapped){ui_.quickMenu=!ui_.quickMenu;ui_.quickRow=0;ui_.dialog=Dialog::none;return !ui_.quickMenu;}
    }
    if(!ui_.quickMenu)return true;
    if(ui_.dialog==Dialog::endGame) {
        if(in.dy)ui_.dialogFocus^=1;
        if((in.pressed&padB)||((in.pressed&padA)&&!ui_.dialogFocus))ui_.dialog=Dialog::none;
        else if(in.pressed&padA){ui_.dialog=Dialog::none;ui_.quickMenu=false;app.back();return false;}
        return false;
    }
    ui_.quickRow=step(ui_.quickRow,in.dy,static_cast<unsigned>(QuickRow::count));
    const auto row=static_cast<QuickRow>(ui_.quickRow);const bool choose=in.pressed&padA;
    if((in.pressed&padB)||(choose&&row==QuickRow::resume)){ui_.quickMenu=false;return true;}
    if(choose&&row==QuickRow::endGame){ui_.dialog=Dialog::endGame;ui_.dialogFocus=0;}
    else if((choose||in.dx)&&(row==QuickRow::stats||row==QuickRow::sync)) {
        auto p=view.preferences;
        change(p,row==QuickRow::stats?Setting::stats:Setting::sync,in.dx?in.dx:1,view.limits,view.regions);
        if(!(p==view.preferences))app.setPreferences(p);
    }
    return false;
}
void Navigation::switchTab(ConsoleTab tab,App& app) {
    if(ui_.tab==tab)return;
    kept_[static_cast<unsigned>(ui_.tab)]=ui_.selected;
    if(tab==ConsoleTab::settings)beforeSettings_=ui_.tab;
    ui_.tab=tab;ui_.selected=kept_[static_cast<unsigned>(tab)];awaitingResults_=false;
    if(tab==ConsoleTab::myGames)app.setCatalogMode(CatalogMode::library);
    else if(tab==ConsoleTab::allGames)app.setCatalogMode(CatalogMode::browse);
    else if(tab==ConsoleTab::search) {
        // All games replaces the results, so ask again unless they are still there.
        if(!submitted_.empty()&&app.snapshot().searchQuery!=submitted_)app.search(submitted_);
        else app.setCatalogMode(CatalogMode::search);
    }
}
void Navigation::submit(App& app) {
    const auto first=ui_.searchInput.find_first_not_of(' ');
    submitted_=first==std::string::npos?"":ui_.searchInput.substr(first,ui_.searchInput.find_last_not_of(' ')-first+1);
    ui_.selected=0;awaitingResults_=!submitted_.empty();app.search(submitted_);
}
void Navigation::forgetAccount() {
    ui_={};kept_={};beforeSettings_=ConsoleTab::myGames;submitted_.clear();awaitingResults_=false;
}
void Navigation::menus(const Snapshot& view,const Input& in,App& app) {
    if(!view.signedIn)forgetAccount();
    if(view.screen!=Screen::library) {
        ui_.dialog=Dialog::none;
        const bool a=in.pressed&padA,b=in.pressed&padB;
        if(view.screen==Screen::error?(a||b):(b&&view.screen==Screen::launching))app.back();
        else if(b&&view.canSignOut&&view.screen!=Screen::ending)app.signOut();
        else if(a&&view.screen==Screen::signIn&&view.code.empty())app.signIn();
        return;
    }
    const auto count=static_cast<unsigned>(view.games.size());
    if(!view.catalogLoading&&ui_.tab!=ConsoleTab::settings&&ui_.selected>=count)ui_.selected=count?count-1:0;
    if(!count&&ui_.dialog==Dialog::details)ui_.dialog=Dialog::none;
    if(ui_.dialog!=Dialog::none){dialog(view,in,app);return;}
    if(in.pressed&(padLB|padRB)){switchTab(static_cast<ConsoleTab>(step(static_cast<unsigned>(ui_.tab),in.pressed&padRB?1:-1,4)),app);return;}
    if(in.pressed&padMenu){switchTab(ui_.tab==ConsoleTab::settings?beforeSettings_:ConsoleTab::settings,app);return;}
    if(in.pressed&padView){ui_.dialog=Dialog::account;ui_.dialogFocus=0;return;}
    if(ui_.tab==ConsoleTab::settings) {
        ui_.settingRow=step(ui_.settingRow,in.dy,static_cast<unsigned>(Setting::count));
        const int direction=in.dx?in.dx:(in.pressed&padA)?1:0;
        if(direction) {
            auto p=view.preferences;change(p,static_cast<Setting>(ui_.settingRow),direction,view.limits,view.regions);
            if(!(p==view.preferences))app.setPreferences(p);
        }
        if((in.pressed&padX)&&!view.measuring)app.measureRegions();
        if(in.pressed&padB)switchTab(beforeSettings_,app);
        return;
    }
    if(ui_.tab==ConsoleTab::search){search(view,in,app);return;}
    if(view.catalogFailed&&(in.pressed&padA)){app.refresh();return;}
    if(ui_.tab==ConsoleTab::myGames&&!count&&!view.catalogLoading&&(in.pressed&padA)){switchTab(ConsoleTab::allGames,app);return;}
    if(in.pressed&padY){switchTab(ConsoleTab::search,app);return;}
    grid(view,in,app,view.page==0);
}
void Navigation::dialog(const Snapshot& view,const Input& in,App& app) {
    if(ui_.dialog==Dialog::details) {
        if(ui_.selected>=view.games.size()){ui_.dialog=Dialog::none;ui_.dialogFocus=0;return;}
        const auto& game=view.games[ui_.selected];
        const unsigned storeCount=std::max<unsigned>(1,static_cast<unsigned>(game.stores.size()));
        if(ui_.dialogFocus>=storeCount)ui_.dialogFocus=0;
        if(in.dx&&storeCount>1)ui_.dialogFocus=step(ui_.dialogFocus,in.dx,storeCount);
        if(in.pressed&(padB|padX)){ui_.dialog=Dialog::none;ui_.dialogFocus=0;}
        else if(in.pressed&padA){const unsigned store=ui_.dialogFocus;ui_.dialog=Dialog::none;ui_.dialogFocus=0;app.launch(ui_.selected,game,store);}
        return;
    }
    if(in.dx)ui_.dialogFocus^=1;
    if(in.pressed&(padB|padView))ui_.dialog=Dialog::none;
    else if(in.pressed&padA){ui_.dialog=Dialog::none;if(ui_.dialogFocus)app.signOut();}
}
void Navigation::grid(const Snapshot& view,const Input& in,App& app,bool featured) {
    const auto count=static_cast<unsigned>(view.games.size());
    if(!count)return;
    ui_.selected=consoleGrid::move(ui_.selected,count,in.dx,in.dy,featured);
    if(in.pressed&(padA|padX)){ui_.dialog=Dialog::details;ui_.dialogFocus=0;}
    else if(in.nextPage&&view.hasNext){app.page(1);ui_.selected=0;}
    else if(in.previousPage&&view.page){app.page(-1);ui_.selected=0;}
}
void Navigation::search(const Snapshot& view,const Input& in,App& app) {
    const auto count=static_cast<unsigned>(view.games.size());
    if(awaitingResults_&&!view.catalogLoading){awaitingResults_=false;ui_.searchOnResults=count!=0;ui_.selected=0;}
    if(!count&&!view.catalogLoading)ui_.searchOnResults=false;
    if(ui_.searchOnResults) {
        if((in.pressed&padB)||(in.dy<0&&ui_.selected<consoleGrid::columns))ui_.searchOnResults=false;
        else if(in.pressed&padY)ui_.searchOnResults=false;
        else grid(view,in,app,false);
        return;
    }
    if(in.dx||in.dy||in.pressed)awaitingResults_=false; // the user is still typing
    if(in.dy>0&&ui_.keyRow+1==consoleKeyboard::rows){if(count){ui_.searchOnResults=true;ui_.selected=0;}return;}
    ui_.keyCol=step(ui_.keyCol,in.dx,consoleKeyboard::cols);
    ui_.keyRow=static_cast<unsigned>(std::clamp(static_cast<int>(ui_.keyRow)+in.dy,0,static_cast<int>(consoleKeyboard::rows)-1));
    auto& text=ui_.searchInput;
    if(in.pressed&padA) {
        const std::string_view key=consoleKeyboard::label(ui_.keyRow,ui_.keyCol);
        if(key=="Delete"){if(!text.empty())text.pop_back();}
        else if(key=="Space"){if(!text.empty()&&text.size()<searchLimit)text+=' ';}
        else if(key=="Clear"){text.clear();submit(app);}
        else if(key=="Search")submit(app);
        else if(text.size()<searchLimit)text+=key;
    } else if(in.pressed&padX){if(!text.empty())text.pop_back();}
    else if(in.pressed&padY)submit(app);
    else if(in.pressed&padB)switchTab(ConsoleTab::myGames,app);
}
